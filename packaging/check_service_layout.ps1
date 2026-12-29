#requires -Version 5.1
param(
    [Parameter(Mandatory)][string]$Path,
    [Parameter(Mandatory)][string]$Version,
    [switch]$LocalBuild
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
# Inspect the actual installer tables before signing and again after verifying the signed payload.
# This check only opens the database read-only. It never uses an administrative installation.
$upgrade = '{0835AA54-F37B-4A26-99E1-F3CE5382AFD5}'
$component = '{6EF25D18-1000-45F8-A5F1-6C3D0C50E462}'
function Release-InstallerObject($object) {
    if ($null -ne $object) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($object) }
}

function Read-InstallerRows([string]$table, [string[]]$fields) {
    $columns = ($fields | ForEach-Object { "``$_``" }) -join ','
    $view = $database.OpenView("SELECT $columns FROM ``$table``")
    try {
        [void]$view.Execute()
        while ($record = $view.Fetch()) {
            try {
                $values = @{}
                for ([int]$i = 1; $i -le $fields.Count; ++$i) {
                    $values[$fields[$i - 1]] = $record.StringData($i)
                }
                [pscustomobject]$values
            } finally { Release-InstallerObject $record }
        }
        [void]$view.Close()
    } finally { Release-InstallerObject $view }
}

function Read-OnlyRow([string]$table, [string[]]$fields) {
    $rows = @(Read-InstallerRows $table $fields)
    if ($rows.Count -ne 1) { throw "Expected a single entry in the service MSI $table table." }
    return $rows[0]
}

$database = $null
$summary = $null
$installer = New-Object -ComObject WindowsInstaller.Installer
try {
    $database = $installer.OpenDatabase((Resolve-Path -LiteralPath $Path).Path, 0)
    $summary = $database.SummaryInformation(0)
    $properties = @{}
    foreach ($row in Read-InstallerRows Property Property,Value) { $properties[$row.Property] = $row.Value }
    if ($summary.Property(7) -cnotmatch '^x64;' -or $properties.ProductName -cne 'Fora.Service' -or
        $properties.ProductVersion -cne $Version -or $properties.UpgradeCode -ine $upgrade -or
        $properties.Manufacturer -cne 'ForaSource' -or $properties.ALLUSERS -ne '1') {
        throw 'Expected a matching per-machine x64 Fora.Service package.'
    }
    # Windows Installer compares the first three version fields. Only local rebuilds include
    # the upper bound in the replacement range. Higher versions must always be detect-only.
    $rules = @(Read-InstallerRows Upgrade UpgradeCode,VersionMin,VersionMax,Language,Attributes,Remove,ActionProperty)
    $replace = @($rules | Where-Object { $_.ActionProperty -ceq 'WIX_UPGRADE_DETECTED' })
    $block = @($rules | Where-Object { $_.ActionProperty -ceq 'WIX_DOWNGRADE_DETECTED' })
    $replaceFlags = if ($LocalBuild) { 1 -bor 0x200 } else { 1 }
    if ($rules.Count -ne 2 -or $replace.Count -ne 1 -or $block.Count -ne 1 -or
        $replace[0].UpgradeCode -ine $upgrade -or $replace[0].VersionMin -or $replace[0].VersionMax -cne $Version -or
        $replace[0].Language -or $replace[0].Remove -or [int]$replace[0].Attributes -ne $replaceFlags -or
        $block[0].UpgradeCode -ine $upgrade -or $block[0].VersionMin -cne $Version -or $block[0].VersionMax -or
        $block[0].Language -or $block[0].Remove -or [int]$block[0].Attributes -ne 2) {
        throw 'Unexpected service upgrade range or downgrade protection.'
    }
    $folder = @(Read-InstallerRows Directory Directory,Directory_Parent,DefaultDir |
        Where-Object { $_.Directory -ceq 'ServiceFolder' })
    $creation = Read-OnlyRow CreateFolder Directory_,Component_
    $provider = Read-OnlyRow Component Component,ComponentId,Directory_,Attributes,KeyPath
    $file = Read-OnlyRow File File,Component_,FileName,Version
    $media = Read-OnlyRow Media Cabinet
    if ($folder.Count -ne 1 -or $folder[0].Directory_Parent -cne 'ProgramFiles64Folder' -or
        $folder[0].DefaultDir.Split('|')[-1] -cne 'Fora.Service' -or
        $creation.Directory_ -cne 'ServiceFolder' -or $creation.Component_ -cne 'MetadataProvider' -or
        $provider.Component -cne 'MetadataProvider' -or $provider.ComponentId -ine $component -or
        $provider.Directory_ -cne 'ServiceFolder' -or $provider.Attributes -ne '256' -or
        $provider.KeyPath -cne 'ServiceImage' -or $file.File -cne 'ServiceImage' -or
        $file.Component_ -cne 'MetadataProvider' -or $file.FileName.Split('|')[-1] -cne 'Fora.Service.exe' -or
        $file.Version -cne "$Version.0" -or $media.Cabinet -notmatch '^#.+') {
        throw 'Expected one embedded service image under the protected Program Files directory.'
    }
    $service = Read-OnlyRow ServiceInstall ServiceInstall,Name,ServiceType,StartType,StartName,Arguments,Component_
    $control = Read-OnlyRow ServiceControl Name,Event,Wait,Component_
    if ($service.ServiceInstall -cne 'MetadataService' -or $service.Name -cne 'Fora.Service' -or
        $service.ServiceType -ne '16' -or $service.StartType -ne '3' -or $service.StartName -or
        $service.Arguments -or $service.Component_ -cne 'MetadataProvider' -or $control.Name -cne 'Fora.Service' -or
        $control.Event -ne '162' -or $control.Wait -ne '1' -or $control.Component_ -cne 'MetadataProvider') {
        throw 'Expected one on-demand service with a stop/remove action and no automatic start.'
    }
    $permissions = @{
        'CreateFolder/ServiceFolder' = 'D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)'
        'File/ServiceImage' = 'D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFX;;;BU)'
        'ServiceInstall/MetadataService' = 'D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00000015;;;IU)'
    }
    foreach ($row in Read-InstallerRows MsiLockPermissionsEx Table,LockObject,SDDLText,Condition) {
        $key = "$($row.Table)/$($row.LockObject)"
        if ($row.Condition -or $permissions[$key] -cne $row.SDDLText) { throw "Unexpected service ACL on $key." }
        $permissions.Remove($key)
    }
    if ($permissions.Count) { throw 'Missing folder, image or service ACL.' }
    $directory = Read-OnlyRow DrLocator Signature_,Path,Depth
    $registered = Read-OnlyRow CompLocator Signature_,ComponentId,Type
    $searches = @{}
    foreach ($row in Read-InstallerRows AppSearch Property,Signature_) { $searches[$row.Property] = $row.Signature_ }
    $conditions = @(Read-InstallerRows LaunchCondition Condition)
    $required = 'Installed OR NOT FORA_SERVICE_DIRECTORY OR (WIX_UPGRADE_DETECTED AND FORA_SERVICE_COMPONENT)'
    if ($directory.Path -cne '[ProgramFiles64Folder]Fora.Service' -or $directory.Depth -ne '0' -or
        $registered.ComponentId -ine $component -or $registered.Type -ne '1' -or
        $searches.FORA_SERVICE_DIRECTORY -cne $directory.Signature_ -or
        $searches.FORA_SERVICE_COMPONENT -cne $registered.Signature_ -or
        $required -cnotin $conditions.Condition -or 'NOT WIX_DOWNGRADE_DETECTED' -cnotin $conditions.Condition) {
        throw 'Missing service folder collision or downgrade protection.'
    }
    $order = @{}
    foreach ($row in Read-InstallerRows InstallExecuteSequence Action,Sequence) { $order[$row.Action] = [int]$row.Sequence }
    if ($order.AppSearch -ge $order.LaunchConditions -or $order.FindRelatedProducts -ge $order.LaunchConditions -or
        $order.LaunchConditions -ge $order.InstallInitialize -or
        $order.InstallInitialize -ge $order.RemoveExistingProducts -or
        $order.RemoveExistingProducts -ge $order.CreateFolders -or $order.CreateFolders -ge $order.InstallFiles -or
        $order.InstallFiles -ge $order.InstallServices -or $order.InstallServices -ge $order.InstallFinalize) {
        throw 'The service MSI must check for collisions before a rollback-safe upgrade.'
    }
} finally {
    Release-InstallerObject $summary
    Release-InstallerObject $database
    Release-InstallerObject $installer
}
