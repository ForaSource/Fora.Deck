#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$PackageDirectory,
    [Parameter(Mandatory)][string]$Version,
    [string]$LegacyInstaller,
    [string]$ForaDeckInstaller,
    [string]$ScratchRoot = [IO.Path]::GetTempPath(),
    [string]$BuildPath = 'build/release-mingw'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted') {
    throw 'Run this installer and uninstall check on a disposable GitHub-hosted Windows runner.'
}
$installed_profile_root = (Resolve-Path -LiteralPath ([Environment]::GetFolderPath('LocalApplicationData'))).Path
$programs = [Environment]::GetFolderPath('Programs', 'DoNotVerify')
$desktop = [Environment]::GetFolderPath('DesktopDirectory', 'DoNotVerify')
$menu_link = Join-Path $programs 'Fora.Deck/Fora.Deck.lnk'
$desktop_link = Join-Path $desktop 'Fora.Deck.lnk'
$legacy_links = @(
    (Join-Path $programs 'XLibrary/XLibrary.lnk')
    (Join-Path $programs 'XLibrary/Fora.Deck.lnk')
    (Join-Path $desktop 'XLibrary.lnk')
)
$installer_links = @($menu_link, $desktop_link) + $legacy_links
$profile_names = @('XLibrary', 'Fora.Deck')
function require_unused_profile_root {
    foreach ($name in $profile_names) {
        $path = Join-Path $installed_profile_root $name
        if (Test-Path -LiteralPath $path) { throw "The runner already has a profile at '$path'." }
    }
}
require_unused_profile_root

function require_absent_shortcuts([string[]]$paths) {
    foreach ($path in $paths) {
        if (Test-Path -LiteralPath $path) { throw "Unexpected shortcut: '$path'." }
    }
}

# WScript's TargetPath can lose characters outside the runner's ANSI code page.
# Read the filesystem path from the shortcut's stored shell item ID instead.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;

public static class ReleaseShortcut
{
    [ComImport, Guid("000214F9-0000-0000-C000-000000000046")]
    [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IShellLinkW
    {
        // Keep GetPath in its vtable slot before GetIDList.
        void GetPath(IntPtr buffer, int size, IntPtr findData, uint flags);
        void GetIDList(out IntPtr target);
    }

    [DllImport("shell32.dll", ExactSpelling = true)]
    private static extern int SHGetNameFromIDList(IntPtr item, uint nameType, out IntPtr name);

    public static string ReadTarget(string path)
    {
        const uint FileSystemPath = 0x80058000; // SIGDN_FILESYSPATH
        var shellLink = Activator.CreateInstance(Type.GetTypeFromCLSID(
            new Guid("00021401-0000-0000-C000-000000000046")));
        IntPtr item = IntPtr.Zero;
        IntPtr name = IntPtr.Zero;
        try
        {
            ((IPersistFile)shellLink).Load(path, 0); // STGM_READ
            ((IShellLinkW)shellLink).GetIDList(out item);
            if (item == IntPtr.Zero)
                throw new InvalidOperationException("Shortcut has no target shell item: " + path);
            Marshal.ThrowExceptionForHR(SHGetNameFromIDList(item, FileSystemPath, out name));
            return Marshal.PtrToStringUni(name);
        }
        finally
        {
            Marshal.FreeCoTaskMem(name);
            Marshal.FreeCoTaskMem(item);
            Marshal.ReleaseComObject(shellLink);
        }
    }
}
'@

function check_shortcut([string]$path, [string]$target) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing shortcut: '$path'." }
    $actual = [ReleaseShortcut]::ReadTarget($path)
    if ($actual -ine $target) { throw "Shortcut '$path' points to '$actual' instead of '$target'." }
}

require_absent_shortcuts $installer_links

$directory = (Resolve-Path -LiteralPath $PackageDirectory).Path
$base = "Fora.Deck-$Version-windows-x64-mingw"
$scratch = Join-Path (Resolve-Path -LiteralPath $ScratchRoot).Path "Fora.Deck release $([guid]::NewGuid().ToString('N'))"
$installed = Join-Path $scratch 'Установка с пробелами'
$profile_check = Join-Path $PSScriptRoot 'check_windows_profile.py'
$schema_header = Get-Content -LiteralPath "$PSScriptRoot/../../src/ProfileSchema.h" -Raw
if ($schema_header -notmatch 'profile_schema_version\s*=\s*(\d+)') { throw 'Profile schema version is missing.' }
$expected_schema = [int]$Matches[1]
New-Item -ItemType Directory -Path $scratch | Out-Null
function invoke_installer([string]$executable, [string]$arguments) {
    $process = Start-Process -FilePath $executable -ArgumentList $arguments -WindowStyle Hidden -PassThru
    try {
        if (-not $process.WaitForExit(120000)) {
            $process.Kill($true)
            throw 'Installer timed out.'
        }
        if ($process.ExitCode -ne 0) { throw "Installer failed: $($process.ExitCode)" }
    } finally { $process.Dispose() }
}

function check_installed_profile_startup([string]$install_path, [string]$profile_root, [string]$label) {
    $database = Join-Path $profile_root 'Fora.Deck/foradeck.db'
    $start_info = [Diagnostics.ProcessStartInfo]::new()
    $start_info.FileName = Join-Path $install_path 'foradeck.exe'
    $start_info.ArgumentList.Add('--check-installed-startup')
    $start_info.ArgumentList.Add($profile_root)
    $start_info.WorkingDirectory = $scratch
    $start_info.UseShellExecute = $false
    $start_info.RedirectStandardOutput = $true
    $start_info.RedirectStandardError = $true
    $start_info.Environment['LOCALAPPDATA'] = $profile_root
    $start_info.Environment['PATH'] = "$env:SystemRoot/System32;$env:SystemRoot"
    foreach ($name in @($start_info.Environment.Keys)) {
        if ($name -match '^(QT_|QML|QTDIR$)') { $start_info.Environment.Remove($name) | Out-Null }
    }
    $start_info.Environment['QT_FORCE_STDERR_LOGGING'] = '1'
    $app = [Diagnostics.Process]::Start($start_info)
    try {
        $stdout = $app.StandardOutput.ReadToEndAsync()
        $stderr = $app.StandardError.ReadToEndAsync()
        $finished = $app.WaitForExit(35000)
        if ($finished -and $app.ExitCode -eq 0) { return }
        $status = if (-not $finished -or $app.ExitCode -eq 3) {
            'Fora.Deck startup timed out.'
        } else {
            "Fora.Deck exited before readiness (exit $($app.ExitCode))."
        }
        if (Test-Path -LiteralPath $database -PathType Leaf) {
            $schema = & python $profile_check schema $database
            if ($LASTEXITCODE -eq 0 -and [int]$schema -lt $expected_schema) {
                $status += " The profile remains at old schema $schema (expected $expected_schema)."
            }
        }
        throw "${label}: $status"
    } finally {
        if (-not $app.HasExited) {
            $app.Kill()
            if (-not $app.WaitForExit(5000)) { throw "${label}: Fora.Deck did not exit after termination." }
        }
        $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath "$scratch/$label.stdout.log" -Encoding utf8
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath "$scratch/$label.stderr.log" -Encoding utf8
        $app.Dispose()
    }
}

function check_profile_data([string]$profile_root, [hashtable]$original_hashes, [switch]$Workspace) {
    $arguments = @(if ($Workspace) { '--workspace' })
    & python $profile_check verify "$profile_root/Fora.Deck/foradeck.db" $expected_schema `
        "$env:SystemRoot/System32/cmd.exe" $scratch @arguments
    if ($LASTEXITCODE -ne 0) { throw "Migrated profile verification failed for '$profile_root'." }
    if (-not (Select-String -LiteralPath "$profile_root/Fora.Deck/settings.ini" -Pattern '^text_scale=115$' -Quiet)) {
        throw "Fora.Deck did not migrate the legacy setting into '$profile_root'."
    }
    foreach ($path in $original_hashes.Keys) {
        if ((Get-FileHash -LiteralPath $path).Hash -cne $original_hashes[$path]) {
            throw "The legacy profile file changed: $path"
        }
    }
}

function get_previous_installer([string]$path, [string]$tag, [string]$asset, [string]$sha256) {
    if (-not $path) {
        $path = Join-Path $scratch $asset
        Invoke-WebRequest -Uri "https://github.com/ForaSource/Fora.Deck/releases/download/$tag/$asset" `
            -OutFile $path -TimeoutSec 120
    }
    $path = (Resolve-Path -LiteralPath $path).Path
    if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ine $sha256) {
        throw "Previous installer checksum mismatch for '$asset'."
    }
    return $path
}

function install_upgrade([string]$previous_setup, [string]$setup, [string]$install_path, [string]$label,
    [string]$previous_link_name) {
    $silent = '/VERYSILENT /SUPPRESSMSGBOXES /SP- /NORESTART'
    invoke_installer $previous_setup "$silent /TASKS=desktopicon /DIR=`"$install_path`" /LOG=`"$scratch/$label-install.log`""
    $previous_target = Join-Path $install_path 'XLibrary.exe'
    if (-not (Test-Path -LiteralPath $previous_target -PathType Leaf)) {
        throw "${label}: Previous installer did not install the application."
    }
    check_shortcut (Join-Path $programs "XLibrary/$previous_link_name.lnk") $previous_target
    check_shortcut (Join-Path $desktop "$previous_link_name.lnk") $previous_target

    # Omitting /DIR exercises Inno Setup's reuse of the previous installation directory.
    # Clear the task selection so a desktop shortcut must be preserved by the upgrade itself.
    invoke_installer $setup "$silent /MERGETASKS=!desktopicon /LOG=`"$scratch/$label-upgrade.log`""
    if (Test-Path -LiteralPath "$install_path/XLibrary.exe") { throw "${label}: Upgrade left XLibrary.exe installed." }
    if (Test-Path -LiteralPath "$install_path/build-info.json") { throw "Stale build-info.json after upgrade." }
    if ((Get-FileHash -LiteralPath "$install_path/foradeck.exe").Hash -cne $candidate_exe_hash) {
        throw "${label}: Upgraded installation does not match the candidate package."
    }
    $target = Join-Path $install_path 'foradeck.exe'
    check_shortcut $menu_link $target
    check_shortcut $desktop_link $target
    require_absent_shortcuts $legacy_links
    & "$PSScriptRoot/check_install.ps1" -InstallPath $install_path -BuildPath $BuildPath -Distribution
}

function uninstall_candidate([string]$install_path, [string]$label) {
    $uninstaller = Join-Path $install_path 'unins000.exe'
    invoke_installer $uninstaller `
        "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /LOG=`"$scratch/$label-uninstall.log`""
    # Inno Setup's second process deletes the original executable after it exits.
    $cleanup = [Diagnostics.Stopwatch]::StartNew()
    while ($cleanup.Elapsed.TotalSeconds -lt 10 -and (Test-Path -LiteralPath $uninstaller)) {
        Start-Sleep -Milliseconds 100
    }
    foreach ($file in @('foradeck.exe', 'XLibrary.exe', 'unins000.exe', 'Fora.Service.msi', 'Fora.Service.exe')) {
        if (Test-Path -LiteralPath "$install_path/$file") { throw "${label}: Uninstall left '$file' installed." }
    }
    require_absent_shortcuts $installer_links
}

function prepare_catalog_fixture {
    $profile_root = Join-Path $scratch 'Профиль для подготовки'
    $legacy_settings_dir = Join-Path $profile_root 'XLibrary/XLibrary'
    New-Item -ItemType Directory -Path $legacy_settings_dir | Out-Null
    $legacy_settings = Join-Path $legacy_settings_dir 'settings.ini'
    @('[appearance]', 'text_scale=115') | Set-Content -LiteralPath $legacy_settings -Encoding utf8
    $legacy_database = Join-Path $profile_root 'XLibrary/xlibrary.db'
    & python $profile_check seed-legacy $legacy_database "$env:SystemRoot/System32/cmd.exe" $scratch
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the unversioned catalog fixture.' }
    $legacy_hashes = @{
        $legacy_settings = (Get-FileHash -LiteralPath $legacy_settings).Hash
        $legacy_database = (Get-FileHash -LiteralPath $legacy_database).Hash
    }
    check_installed_profile_startup $installed $profile_root 'prepare-catalog'
    check_profile_data $profile_root $legacy_hashes
    return (Join-Path $profile_root 'Fora.Deck/foradeck.db')
}

function check_schema_12_upgrade([string]$catalog_fixture) {
    # Exercise the v12 -> v13 boundary in an existing Fora.Deck profile, independently of Inno upgrades.
    $profile_root = Join-Path $scratch 'Профиль v12'
    $profile = Join-Path $profile_root 'Fora.Deck'
    New-Item -ItemType Directory -Path $profile | Out-Null
    @('[appearance]', 'text_scale=115') | Set-Content -LiteralPath "$profile/settings.ini" -Encoding utf8
    & python $profile_check seed-release "$profile/foradeck.db" $catalog_fixture 12
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the schema 12 fixture.' }
    foreach ($phase in @('start', 'restart')) {
        check_installed_profile_startup $installed $profile_root "schema-12-$phase"
        check_profile_data $profile_root @{} -Workspace
    }
}

function check_legacy_upgrade([string]$setup, [string]$catalog_fixture) {
    $legacy_installer = get_previous_installer $LegacyInstaller 'v0.8.1-pre-release' `
        'XLibrary-0.8.1-windows-x64-mingw-setup.exe' '90701bc96f7866437f049e20689d5e846ba38ee72bd224edff962df1e04b61f0'
    $foradeck_installer = get_previous_installer $ForaDeckInstaller 'v0.9.0' `
        'ForaDeck-0.9.0-windows-x64-mingw-setup.exe' 'faee2be178f705731d44eba2cc013e56ea542bd5e3af4b303bf3437c7830a838'

    $baselines = @(
        @{ installer = $legacy_installer; label = 'xlibrary-0.8.1'; schema = 9; link_name = 'XLibrary' }
        @{ installer = $foradeck_installer; label = 'foradeck-0.9.0'; schema = 10; link_name = 'Fora.Deck' }
    )
    foreach ($baseline in $baselines) {
        require_unused_profile_root
        $label = $baseline.label
        $with_workspace = $baseline.schema -eq 10
        $install_path = Join-Path $scratch "Установка $label"
        # Inno Setup resolves {localappdata} through the Windows known folder, independently of LOCALAPPDATA.
        $legacy_settings_dir = Join-Path $installed_profile_root 'XLibrary/XLibrary'
        New-Item -ItemType Directory -Path $legacy_settings_dir | Out-Null
        $legacy_settings = Join-Path $legacy_settings_dir 'settings.ini'
        @('[appearance]', 'text_scale=115') | Set-Content -LiteralPath $legacy_settings -Encoding utf8
        $legacy_database = Join-Path $installed_profile_root 'XLibrary/xlibrary.db'
        & python $profile_check seed-release $legacy_database $catalog_fixture $baseline.schema
        if ($LASTEXITCODE -ne 0) { throw "Could not create the schema $($baseline.schema) fixture." }
        $legacy_hashes = @{
            $legacy_settings = (Get-FileHash -LiteralPath $legacy_settings).Hash
            $legacy_database = (Get-FileHash -LiteralPath $legacy_database).Hash
        }
        install_upgrade $baseline.installer $setup $install_path $label $baseline.link_name
        check_installed_profile_startup $install_path $installed_profile_root "$label-start"
        check_profile_data $installed_profile_root $legacy_hashes -Workspace:$with_workspace
        check_installed_profile_startup $install_path $installed_profile_root "$label-restart"
        check_profile_data $installed_profile_root $legacy_hashes -Workspace:$with_workspace
        uninstall_candidate $install_path $label
        check_profile_data $installed_profile_root $legacy_hashes -Workspace:$with_workspace

        # Archive only these verified fixtures. Keep them on the known folder's volume.
        $archive = Join-Path $installed_profile_root "Fora.Deck fixtures $label $([guid]::NewGuid().ToString('N'))"
        New-Item -ItemType Directory -Path $archive | Out-Null
        foreach ($name in $profile_names) {
            $path = Join-Path $installed_profile_root $name
            $item = Get-Item -LiteralPath $path
            if ($item.FullName -ine $path -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Unexpected path for generated profile '$path'."
            }
            Move-Item -LiteralPath $path -Destination $archive
        }
    }
    Write-Output 'XLibrary 0.8.1 and Fora.Deck 0.9.0 upgrades, shortcuts, profile migration, restart and uninstall verified.'
}

try {
    $expected = @("$base-portable.zip", "$base-setup.exe")
    $seen = @()
    foreach ($line in Get-Content -LiteralPath "$directory/SHA256SUMS.txt") {
        if ($line -cnotmatch '^([0-9a-f]{64})  ([^/\\]+)$') { throw 'Invalid SHA256SUMS.txt.' }
        $hash = $Matches[1]
        $name = $Matches[2]
        if ($name -cnotin $expected -or $name -cin $seen) { throw "Unexpected checksum entry: $name" }
        if ((Get-FileHash -LiteralPath (Join-Path $directory $name) -Algorithm SHA256).Hash.ToLowerInvariant() -cne $hash) {
            throw "Checksum mismatch: $name"
        }
        $seen += $name
    }
    if ($seen.Count -ne 2) { throw 'Both Windows packages are required.' }
    Expand-Archive -LiteralPath "$directory/$base-portable.zip" -DestinationPath "$scratch/portable"
    $portable = "$scratch/portable/$base-portable"
    & "$PSScriptRoot/check_package.ps1" -PackagePath $portable -Compiler mingw -BuildPath $BuildPath
    $setup = "$directory/$base-setup.exe"
    # Inno Setup pads the textual PE version field with spaces.
    $installer_product_version = ([string](Get-Item -LiteralPath $setup).VersionInfo.ProductVersion).TrimEnd(' ')
    if ($installer_product_version -cne $Version) {
        throw "Installer product version mismatch. Expected '$Version', actual '$installer_product_version'."
    }
    invoke_installer $setup "/VERYSILENT /SUPPRESSMSGBOXES /SP- /NORESTART /MERGETASKS=!desktopicon /DIR=`"$installed`" /LOG=`"$scratch/install.log`""
    if (Test-Path -LiteralPath "$installed/portable.flag") { throw 'Installer enabled portable mode.' }
    if ((Test-Path -LiteralPath "$portable/Fora.Service.msi") -ne
        (Test-Path -LiteralPath "$installed/Fora.Service.msi")) {
        throw 'Setup and portable must include the same optional service package.'
    }
    check_shortcut $menu_link (Join-Path $installed 'foradeck.exe')
    require_absent_shortcuts (@($desktop_link) + $legacy_links)
    if (Test-Path -LiteralPath "$installed/build-info.json") { throw 'Unexpected build-info.json in setup.' }
    $candidate_exe_hash = (Get-FileHash -LiteralPath "$portable/foradeck.exe").Hash
    if ((Get-FileHash -LiteralPath "$installed/foradeck.exe").Hash -cne $candidate_exe_hash) {
        throw 'Installer and portable contain different executables.'
    }
    $manual_name = 'AI-PLUGIN-GENERATION-MANUAL.md'
    $manual_hash = (Get-FileHash -LiteralPath "$PSScriptRoot/../../docs/plugin-authoring.md").Hash
    foreach ($package_root in @($portable, $installed)) {
        $manual_path = Join-Path $package_root $manual_name
        if ((Get-FileHash -LiteralPath $manual_path).Hash -cne $manual_hash) {
            throw "Packaged plugin authoring guide differs from the source: $manual_path"
        }
    }
    & "$PSScriptRoot/check_install.ps1" -InstallPath $installed -BuildPath $BuildPath -Distribution
    $catalog_fixture = prepare_catalog_fixture
    check_schema_12_upgrade $catalog_fixture
    uninstall_candidate $installed 'fresh'
    check_legacy_upgrade $setup $catalog_fixture
    Write-Output 'Windows ZIP, installer, executables, checksums, startup and uninstall verified.'
} finally {
    # Preserve logs and the test install after failure for diagnosis on the runner.
    Write-Output "Windows release check directory: $scratch"
}
