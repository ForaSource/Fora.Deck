# Packaging and releases

Run commands from the repository root after [configuring a Release build](building.md). Build directories hold CMake files and binaries; output directories hold transferable packages. The packagers accept absolute paths or paths relative to the repository. Quote paths with spaces. Output directories must not already exist; choose a new output path when rebuilding.

## Stable release checklist

- Check that [VERSION](../VERSION) on the intended commit contains the final version without the release
  candidate suffix. For 1.0.0, the expected tag is `v1.0.0` and the GitHub **Pre-release** option must be clear.
- Run the [release acceptance checks](workspaces.md#release-acceptance) on packages from that commit.
  Include the [workspace pilot](workspaces.md#five-person-opt-in-pilot) and [plugin checks](testing.md#plugin-release-checks).
- Follow the [Draft workflow](#github-release-draft). Review the generated notes against the last stable
  release and the actual assets. Include [upgrade instructions](updates.md#upgrading-to-100) for users on a release candidate.

## Versions and metadata

[VERSION](../VERSION) is the single source of the full SemVer string: `major.minor.patch[-prerelease][+build]`. It is retained in the application and Windows/AppImage names. Windows numeric resources and Inno Setup use `major.minor.patch.0`, with each component at most 65535, plus a full product version string. Rebuilding after a version change reconfigures CMake.

DEB uses a SemVer-to-Debian conversion from [cmake/version.cmake](../cmake/version.cmake): prereleases sort before the final release and build metadata does not affect ordering. Use `debian_version` in the build directory’s `linux-packaging-config.json` to find the exact DEB filename; it may differ from the SemVer string.

Release jobs verify the source commit, clean working tree and CMake configuration before uploading packages. Leave `FORADECK_NATIVE_CPU=OFF` for distributed binaries.

Default builds omit the browser extension and its native host. For a development build of this integration,
configure with `-DFORADECK_ENABLE_BROWSER_EXTENSION=ON`.
To bundle a one-click Firefox install in that build, place the Mozilla-signed XPI for `browser-extension/` at
`packaging/foradeck.xpi` before configuring the build or running the packager. CMake also accepts
`-DFORADECK_FIREFOX_ADDON=/path/to/signed.xpi` to use an explicit package. The build and install
steps place it alongside the development extension as `foradeck.xpi`. Verify installation from
**Connect to browser** in a clean Firefox profile.

Before shipping a build with plugins, complete the [plugin release checks](testing.md#plugin-release-checks)
on the actual binaries. A skipped namespace-dependent test or the regular startup check is not a substitute
for this verification.

## Combined packaging from Windows

Use PowerShell 7, a configured Windows Release build, Inno Setup 6.3+, and Docker Desktop running Linux x86_64 containers:

```powershell
pwsh -File ./packaging/package_project.ps1
pwsh -File ./packaging/package_project.ps1 -WhatIf
```

The default Windows build directory is `cmake-build-release`; set `-WindowsBuildPath` to select another. `-Platform Windows` or `-Platform Linux` builds one platform. `-OutputRoot release/rebuild` chooses a different root without changing the version. `-ReleaseNotes path.md` includes supplied notes as `RELEASE_NOTES.md`.

The result is `release/v<VERSION>/`, with `windows-mingw/` (or `windows-msvc/`), `linux-x86_64/` and one root `SHA256SUMS.txt`. This manifest replaces platform manifests and covers every output file, including supplied notes, using relative `/` paths. From the release directory on Linux, verify it with `sha256sum --check SHA256SUMS.txt`.

Linux packaging builds the `linux-packaging` target in [Dockerfile](../Dockerfile) as `foradeck-linux-packaging:debian13`. The source mount `/src` is read-only, `/build` is fresh inside the container, and `/output` receives packages. Tools and Qt sources persist in volume `foradeck-linux-packaging-cache-debian13`. Docker readiness/image preparation precedes Windows packaging. Successful containers are removed; failed containers remain with `/build` and `/tmp` for `docker logs`/`docker cp`. After diagnosis, remove only that named container with `docker container rm <name>`.

An explicitly configured Debian 13 WSL environment is an alternative:

```powershell
pwsh -File ./packaging/package_project.ps1 -Platform Linux `
  -LinuxEnvironment WSL -WslDistribution Debian
```

WSL requires a configured Release build with system Qt 6.8.2, `pkg-config` and libsecret development files. Only WSL mode accepts `-WslDistribution` and `-LinuxBuildPath` (default `cmake-build-linux-release`); the latter may be an absolute Linux path or a path relative to the repository. The script validates the selected distribution and configured Qt before Windows packaging. `-WhatIf` reports the intended output without checking toolchain readiness or creating files.

## Windows packages

The existing [Windows packager](../packaging/build_release.ps1) builds Release, installs into staging, adds compiler runtime/licenses, checks startup and writes a portable ZIP. Add `-Installer` for Inno Setup:

```powershell
./packaging/build_release.ps1 -BuildPath cmake-build-release
# Alternatively, create ZIP and installer in one invocation:
./packaging/build_release.ps1 -BuildPath cmake-build-release -Installer `
  -InnoCompiler 'C:/Program Files (x86)/Inno Setup 6/ISCC.exe' `
  -OutputPath release/windows-installer
```

Choose one command per output directory. The default is `release/v<VERSION>-<compiler>/`, containing `Fora.Deck-<VERSION>-windows-x64-<compiler>-portable.zip`, optional `*-setup.exe` and `SHA256SUMS.txt`. The release workflow builds Windows assets with **MinGW**, preserving the toolchain-specific installer selection used by existing clients. MSVC packaging remains supported locally.

Close Fora.Deck if it is running from the selected build directory, including its tray process, before packaging: Windows locks that executable. A copy running from a different directory does not block rebuilding. Configure/build/install output is saved to `<BuildPath>/packaging-release.log`; failed staging remains under `build/release-<id>`.

MSVC needs an x64 developer shell or `-MsvcRuntimePath <CRT directory>`; the default CRT path is `VCToolsRedistDir/x64/Microsoft.VC143.CRT`. MinGW runtime DLLs are located using the configured `g++.exe`; licenses are searched in its installation. Use `-CompilerLicensePath` for a nonstandard layout. Missing mandatory runtime/license files stop packaging.

`cmake --install <build> --config Release --prefix <staging>` alone deploys the executable, Qt and license; compiler runtime and distribution materials are added by the packager. For validation on Windows without development paths, use [package checks and manual scenarios](testing.md#windows-distribution-and-profile).

### Optional Windows service package

The Windows release workflow and `build_release.ps1` disable local service signing in the
distribution build directory. Without an approved MSI the desktop packages contain no service.
A [local development signature](building.md#windows-service-in-development-builds) is never
a release credential. Keep any flagged build out of distribution pending investigation.

The per-user installer and portable ZIP work without a service. To distribute the optional NTFS provider,
use a clean x64 Release build, WiX 5 and a trusted code-signing certificate. Keep signing credentials
outside the project. Build `fora_service` first. Sign and verify `service/Fora.Service.exe`
(`service/Release/Fora.Service.exe` with a multi-configuration generator) using the release signing process.
The executable statically links its runtime and must import only Windows system libraries.

```powershell
cmake --build cmake-build-release --config Release --target fora_service
# Sign the service executable before this step.
./packaging/build_service.ps1 -BuildPath cmake-build-release
# Sign service/Fora.Service.msi, verify its signer and obtain its approved SHA256 from the signing job.
cmake -S . -B cmake-build-release `
  "-DFORADECK_SERVICE_MSI=$PWD/cmake-build-release/service/Fora.Service.msi" `
  "-DFORADECK_SERVICE_MSI_SHA256=$approved_hash"
```

The [WiX source](../packaging/fora_service.wxs) embeds the executable in a single per-machine MSI.
Use **Settings → File search** for installation, updates and removal. Do not launch the service MSI
separately. The desktop client verifies the destination before invoking Windows Installer.
An unrelated folder at that destination blocks the first install. The MSI restricts writes to
the service directory and image to administrators and LocalSystem. It leaves the parent ACL intact.
The installer registers a demand-start service in `Program Files\Fora.Service`. Its interactive users
can query and start it. An upgrade removes the previous version inside Windows Installer's rollback
transaction. Advance the numeric product version for each release upgrade. Only local development
packages allow replacing a different product at the same version. The app verifies the pinned MSI,
Authenticode and product version before requesting installation. Windows Installer handles administrator
approval. No elevated process loads the desktop application or its Qt or plugin directories.

Run the normal Windows or combined packaging command with this build directory. Both commands honor
`CMAKE_BUILD_PARALLEL_LEVEL` and default to four build jobs. The ZIP and Setup carry
the same MSI as an optional payload. They never install the service automatically. Clear both service
cache variables to build without the payload. Before distribution follow the
[Windows checks](testing.md#windows-distribution-and-profile).

## Linux compatibility baseline

Public Linux packages target **Debian 13 x86_64**, its system **Qt 6.8.2** and **glibc 2.41**.
The CPack DEB generator verifies the native x86_64 build and the packaging environment, including Debian release, glibc and
distribution-managed shared Qt. An SDK Qt build can be packaged separately as AppImage.

Do not lower generated DEB dependencies: `dpkg-shlibdeps` derives them from the actual linked symbols. A DEB requiring newer Qt must be rebuilt with the baseline system Qt in a clean directory. Changing Qt or the base distribution always requires a clean build directory. Windows CI's Qt 6.8.3 is not the DEB baseline.

AppImage includes Qt, its X11/Wayland plugins and the C++ runtime; DEB uses system dependencies and installs `/usr/bin/foradeck`, a desktop entry and icon. Both inherit ABI requirements from the build system. AppImage does not replace glibc, graphics drivers or the window server. Compatibility with older distributions or other DEB-based systems needs separate verification. A baseline change must update packaging, CI and this guide together.

## Linux packages

For native Debian 13 packaging, install the [build dependencies](building.md#linux) plus Python **3.11+**, `curl`, `file`, `dpkg-dev`, `desktop-file-utils` and `qt6-svg-plugins`. Enable matching `deb-src` repositories for exact system Qt source packages. The Docker target already supplies these requirements.

```sh
sudo apt-get install python3 curl file dpkg-dev desktop-file-utils qt6-svg-plugins
# For the standard Debian 13 deb822 sources file:
sudo sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/debian.sources
sudo apt-get update
cmake --preset linux-release -DCMAKE_PREFIX_PATH=/usr
python3 packaging/build_release.py
```

The [Linux packager](../packaging/build_release.py) uses `cmake-build-linux-release` and writes `release/v<VERSION>-linux/` by default. Use `--build-path` and `--output-path` for custom directories, or `--format appimage` / `--format deb` for one format. It builds Release, verifies native x86_64 and portable CPU settings, validates the extracted DEB and AppImage startup, and writes packages and SHA256 sums. Staging uses Linux `/tmp` to preserve permissions and links, even with sources on a WSL Windows mount; failed staging remains for diagnosis.

The tool/source cache is `$XDG_CACHE_HOME/Fora.Deck/packaging`, falling back to `~/.cache/Fora.Deck/packaging`; `--cache-path` overrides it. Keep it on a Linux filesystem in WSL so tools can be marked executable.

Find the generated names in the output directory, then run or install the selected file:

```sh
./Fora.Deck-<VERSION>-linux-x86_64.AppImage
# If FUSE is unavailable:
./Fora.Deck-<VERSION>-linux-x86_64.AppImage --appimage-extract-and-run
sudo apt install ./foradeck_<debian_version>_amd64.deb
foradeck
sudo apt remove foradeck
```

Replace placeholders with the actual filenames. AppImage's writable profile is `<AppImage filename>.data`; move it with the unchanged filename. DEB uses the normal XDG profile. See [profile handling](profile.md).

The release workflow verifies installation, offscreen startup, X11/Xvfb startup, Wayland/Weston startup and removal of
the DEB in a **clean Debian 13 without Qt SDK or build packages** before Draft assembly. Apply the same
[runtime checks](testing.md#linux-packages-and-desktop) when creating packages locally.

## Dependency materials

The application is MIT licensed; dependencies retain their own licenses. Do not remove distribution `licenses/`, `sources/` or `THIRD_PARTY_NOTICES.txt` from bundled packages. Qt stays dynamically replaceable. Check applicable redistribution terms, including the compiler runtime and QtKeychain notices.

Inter Regular/Medium/SemiBold are embedded font resources under SIL OFL 1.1. CMake installs the
original [font license](../assets/fonts/OFL.txt) as `licenses/inter/OFL.txt` on Windows and
`share/licenses/Fora.Deck/inter/OFL.txt` on Linux. The Debian copyright file also includes its full
text. Keep these notices in ZIP, installer, AppImage and DEB distributions; see the
[font provenance](../assets/fonts/README.md). Product and author labels are Fora.Deck and ForaSource;
the executable and CMake target are `foradeck`, and Windows installer upgrades use the existing installer AppId.

[qt_sources.json](../packaging/qt_sources.json) pins hashes for supported official Qt source archives; unknown versions/modules require verified manifest entries matching the binaries. Windows accepts `-QtSourceManifest` and `-QtSourceCache` (default `build/windows-packaging-cache`), including through the combined packager. Cached archives are verified again. Windows source downloads use `curl.exe`, at most three attempts of 300 seconds; license extraction uses the configured `cmake -E tar`, with a 120-second limit per archive and diagnostics in the packaging log. SBOM files are included when the Qt installation supplies them.

Linux system Qt sources, including distribution patches, come from matching `apt-get source --download-only` packages; official SDK Qt uses the source manifest. AppImage tools are pinned and hashed in [appimage_tools.json](../packaging/appimage_tools.json). Custom Qt builds need corresponding sources and a description of changes.

## GitHub release Draft

[Prepare Release Draft](../.github/workflows/release.yml) runs manually from **main**. It reads `VERSION`, requires an unused `v<full-version>` tag and builds both platforms at one immutable source SHA. A prerelease suffix sets GitHub's prerelease flag; build metadata alone does not.

Windows uses MinGW 13.1, Qt 6.8.3 and Inno Setup 6.3.3. Linux uses Debian 13 system Qt. Platform jobs check packages, startup and installation/removal.
Run [Windows Release Packages](../.github/workflows/windows-release-packages.yml) manually on a candidate ref
to verify its Windows assets independently of the Draft. The same workflow gates Draft assembly.
It upgrades verified XLibrary 0.8.1 and Fora.Deck 0.9.0 installers and checks that `XLibrary.exe` is removed.
It verifies the Start menu and desktop shortcut targets through upgrade and removal, including preservation
of an existing desktop shortcut when the upgrade's desktop icon task is unchecked.
The installed app checks catalog readiness after migration and restart in a disposable profile. The job checks
schema, SQLite integrity, application, scenario and workspace links, and profile preservation through uninstall.
Windows checks that the installed executable matches the portable copy after installation and upgrade. Draft assembly checks package names, hashes, ZIP contents and DEB control fields.

Only after both platforms pass does it create the tag and an **unpublished Draft**, containing five assets:

- MinGW portable ZIP and setup EXE;
- Linux AppImage and DEB;
- one `SHA256SUMS.txt` covering those four packages.

To prepare a release:

1. Merge the intended version/source changes through the normal review process and obtain successful CI checks.
2. In Actions → **Prepare Release Draft** → **Run workflow**, select **main**. Record the run and source SHA. The workflow does not change `VERSION`.
3. After all jobs pass, inspect the Draft's tag/SHA, prerelease flag, notes and five assets. Download the assets and verify `sha256sum --check SHA256SUMS.txt` from their directory (or compare `Get-FileHash` on Windows).
4. Complete the [manual distribution checks](testing.md), including clean Windows/Debian installation, profile preservation and update from an older MinGW installation. Review notes for personal data before publication.
5. The owner publishes explicitly with **Publish release** after verification. A successful Draft job does not publish.

Release preparations share a concurrency group; the active run is not automatically cancelled. Artifacts are retained for 14 days. Ordinary CI does not create tags or releases.

### Recovery after a failure

A build failure before Draft creation leaves no tag from that run. A failure after tag creation can leave a tag without a Draft, or a partial Draft. Nothing is automatically deleted, overwritten or published. A full rerun rejects an existing tag; rerunning only Draft also rejects recreating it.

Inspect the actual GitHub state, tag SHA and assets. The owner can finish and verify the unpublished Draft from the original run's artifacts, or explicitly remove that unpublished Draft and its tag as separate operations before starting again. Do not publish partial output or delete published/other people's tags.

**Re-run jobs** uses the old run's source commit. After fixing a workflow/packager on main, use a new **Run workflow**. If main has moved, that new run builds the new SHA: verify the version and decide whether to finish the original Draft or prepare a new version.
