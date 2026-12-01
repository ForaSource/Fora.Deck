#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$PackageDirectory,
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$SourceCommit,
    [string]$LegacyInstaller
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$directory = (Resolve-Path -LiteralPath $PackageDirectory).Path
$base = "Fora.Deck-$Version-windows-x64-mingw"
$scratch = Join-Path ([IO.Path]::GetTempPath()) "Fora.Deck release $([guid]::NewGuid().ToString('N'))"
$installed = Join-Path $scratch 'Установка с пробелами'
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

function check_legacy_upgrade([string]$setup) {
    $legacy_installer = $LegacyInstaller
    if (-not $legacy_installer) {
        $asset = 'XLibrary-0.8.1-windows-x64-mingw-setup.exe'
        $legacy_installer = Join-Path $scratch $asset
        Invoke-WebRequest -Uri "https://github.com/ForaSource/Fora.Deck/releases/download/v0.8.1-pre-release/$asset" `
            -OutFile $legacy_installer -TimeoutSec 120
    }
    $legacy_installer = (Resolve-Path -LiteralPath $legacy_installer).Path
    if ((Get-FileHash -LiteralPath $legacy_installer -Algorithm SHA256).Hash -ine
        '90701bc96f7866437f049e20689d5e846ba38ee72bd224edff962df1e04b61f0') {
        throw 'XLibrary 0.8.1 installer checksum mismatch.'
    }
    $legacy_install = Join-Path $scratch 'Установка XLibrary'
    $silent = '/VERYSILENT /SUPPRESSMSGBOXES /SP- /NORESTART'
    invoke_installer $legacy_installer "$silent /DIR=`"$legacy_install`" /LOG=`"$scratch/legacy-install.log`""
    if (-not (Test-Path -LiteralPath "$legacy_install/XLibrary.exe" -PathType Leaf)) {
        throw 'The legacy installer did not install XLibrary.exe.'
    }

    $profile_root = Join-Path $scratch 'profile-data'
    $legacy_profile = Join-Path $profile_root 'XLibrary'
    $legacy_settings_dir = Join-Path $legacy_profile 'XLibrary'
    New-Item -ItemType Directory -Path $legacy_settings_dir | Out-Null
    $legacy_settings = Join-Path $legacy_settings_dir 'settings.ini'
    @('[appearance]', 'text_scale=115') | Set-Content -LiteralPath $legacy_settings -Encoding utf8
    $settings_hash = (Get-FileHash -LiteralPath $legacy_settings).Hash
    $legacy_database = Join-Path $legacy_profile 'xlibrary.db'
    $legacy_sql = @'
CREATE TABLE applications(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, path TEXT);
CREATE TABLE tags(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE);
CREATE TABLE application_tags(application_id INTEGER NOT NULL REFERENCES applications(id) ON DELETE CASCADE,
    tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE, PRIMARY KEY(application_id, tag_id));
INSERT INTO applications(id, name, path) VALUES (42, 'Legacy catalog entry', 'C:/Windows/System32/notepad.exe');
'@
    & python -c 'import sqlite3, sys; db = sqlite3.connect(sys.argv[1]); db.executescript(sys.argv[2]); db.close()' `
        $legacy_database $legacy_sql
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the legacy catalog fixture.' }
    $database_hash = (Get-FileHash -LiteralPath $legacy_database).Hash

    # Omitting /DIR exercises Inno Setup's reuse of the previous installation directory.
    invoke_installer $setup "$silent /LOG=`"$scratch/upgrade.log`""
    if (Test-Path -LiteralPath "$legacy_install/XLibrary.exe") { throw 'Upgrade left XLibrary.exe installed.' }
    & "$PSScriptRoot/check_install.ps1" -InstallPath $legacy_install

    $start_info = [Diagnostics.ProcessStartInfo]::new()
    $start_info.FileName = Join-Path $legacy_install 'foradeck.exe'
    $start_info.Arguments = '--background'
    $start_info.WorkingDirectory = $scratch
    $start_info.UseShellExecute = $false
    $start_info.Environment['LOCALAPPDATA'] = $profile_root
    $start_info.Environment['PATH'] = "$env:SystemRoot/System32;$env:SystemRoot"
    foreach ($name in @($start_info.Environment.Keys)) {
        if ($name -match '^(QT_|QML|QTDIR$)') { $start_info.Environment.Remove($name) | Out-Null }
    }
    $app = [Diagnostics.Process]::Start($start_info)
    try {
        $profile = Join-Path $profile_root 'Fora.Deck'
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while (-not (Test-Path -LiteralPath "$profile/foradeck.db" -PathType Leaf)) {
            if ($app.HasExited) { throw "Fora.Deck exited during upgrade startup: $($app.ExitCode)" }
            if ($timer.Elapsed.TotalSeconds -ge 30) { throw 'Fora.Deck did not create its installed profile.' }
            Start-Sleep -Milliseconds 100
        }
        $catalog_entry = & python -m sqlite3 "$profile/foradeck.db" 'SELECT name FROM applications WHERE id=42;'
        if ($LASTEXITCODE -ne 0 -or $catalog_entry -cne "('Legacy catalog entry',)") {
            throw 'Fora.Deck did not preserve the legacy catalog entry.'
        }
        if (-not (Select-String -LiteralPath "$profile/settings.ini" -Pattern '^text_scale=115$' -Quiet) -or
            (Get-FileHash -LiteralPath $legacy_settings).Hash -cne $settings_hash -or
            (Get-FileHash -LiteralPath $legacy_database).Hash -cne $database_hash) {
            throw 'Fora.Deck did not preserve the legacy profile files.'
        }
    } finally {
        if (-not $app.HasExited) {
            $app.Kill($true)
            $app.WaitForExit()
        }
        $app.Dispose()
    }
    invoke_installer "$legacy_install/unins000.exe" '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
    if (Test-Path -LiteralPath "$legacy_install/foradeck.exe") { throw 'Uninstall did not remove the upgrade.' }
    Write-Output 'Upgrade from XLibrary 0.8.1, profile data and installed startup verified.'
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
    & "$PSScriptRoot/check_package.ps1" -PackagePath $portable -Compiler mingw
    $metadata = Get-Content -LiteralPath "$portable/build-info.json" -Raw | ConvertFrom-Json
    if ($metadata.version -cne $Version -or $metadata.source_commit -cne $SourceCommit -or
        $metadata.source_dirty -isnot [bool] -or $metadata.source_dirty -or $metadata.qt_version -cne '6.8.3') {
        $actual_metadata = $metadata | ConvertTo-Json -Depth 4 -Compress
        throw "Windows package version/source does not match the validated checkout. Expected version=$Version, source_commit=$SourceCommit, source_dirty=false, qt_version=6.8.3. Actual metadata: $actual_metadata"
    }
    $setup = "$directory/$base-setup.exe"
    # Inno Setup pads the textual PE version field with spaces.
    $installer_product_version = ([string](Get-Item -LiteralPath $setup).VersionInfo.ProductVersion).TrimEnd(' ')
    if ($installer_product_version -cne $Version) {
        throw "Installer product version mismatch. Expected '$Version', actual '$installer_product_version'."
    }
    invoke_installer $setup "/VERYSILENT /SUPPRESSMSGBOXES /SP- /NORESTART /DIR=`"$installed`" /LOG=`"$scratch/install.log`""
    if (Test-Path -LiteralPath "$installed/portable.flag") { throw 'Installer enabled portable mode.' }
    if ((Get-FileHash -LiteralPath "$installed/build-info.json").Hash -cne
        (Get-FileHash -LiteralPath "$portable/build-info.json").Hash) {
        throw 'Installer and portable contain different build metadata.'
    }
    & "$PSScriptRoot/check_install.ps1" -InstallPath $installed
    invoke_installer "$installed/unins000.exe" '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
    if (Test-Path -LiteralPath "$installed/foradeck.exe") { throw 'Uninstall did not remove Fora.Deck.' }
    check_legacy_upgrade $setup
    Copy-Item -LiteralPath "$portable/build-info.json" -Destination "$directory/build-info.json"
    Write-Output 'Windows ZIP, installer, metadata, checksums, startup and uninstall verified.'
} finally {
    # Preserve logs and the test install after failure for diagnosis on the runner.
    Write-Output "Windows release check directory: $scratch"
}
