# Continuous integration

This guide describes the checked-in workflow definitions. Actual GitHub runs and server-side branch rules must be inspected separately when assessing a particular PR.

## Events and coverage

The [CI workflow](../.github/workflows/ci.yml) runs for pull requests targeting `main`, `merge_group` and manual `workflow_dispatch`. It does not run on push, so merging a checked PR does not trigger a duplicate push build. Draft PRs are checked. A newer run cancels an older run for the same workflow/event/PR or ref; PR, manual and merge-queue runs have separate concurrency keys.

PR events are the default `opened`, `synchronize` and `reopened`. Title/description edits do not trigger a run. If an existing PR's base is changed to main, reopen it or add a commit to trigger checks. Merge queue checks the combined source tree before merging.

## Stages

1. Run clang-format alongside actionlint, Python and PowerShell syntax checks, preset validation and JSON parsing.
2. Build Linux GCC Debug with the browser extension off. Run CTest, plugin isolation and startup checks.
3. Run the four remaining Linux configurations and all five Windows configurations in parallel. Each matrix collects all failures.
4. Build AppImage and DEB after both matrices pass. Install and test the resulting DEB in a fresh container.

A failed stage skips downstream builds and packaging. The required `linux-AppImage-and-DEB` check
reports failure unless both matrices, packaging and the Debian runtime check all pass. It runs even when
a prerequisite fails, because a skipped required check can otherwise allow merging. Manual CI runs use the same dependencies. Release workflows remain separate.
Every CTest invocation uses `--no-tests=error`, including the filtered plugin isolation check.

| Check | Coverage |
| --- | --- |
| Windows Build | Windows 2022 x64, Qt 6.8.3. MSVC Debug/Release and MinGW 13.1 Debug/Release with the browser extension `OFF`, plus MSVC Release with it `ON`. CTest runs in each configuration. |
| Windows MSVC Debug | Checks the standalone clang-tidy version for LLVM 20 before configuring Ninja with the MSVC environment. |
| Windows MSVC Release | CMake install, Qt DLL/plugin checks and isolated startup in both jobs. The `ON` job exercises the installed native host from the Unicode/space install path. |
| [Windows Release Packages](../.github/workflows/windows-release-packages.yml) | Checks the MinGW ZIP and installed setup, profile upgrades from schemas 9, 10 and 12, restart and uninstall on a disposable Windows 2022 runner. Runs manually for the selected ref and also gates Draft assembly. |
| Linux Build | Ubuntu 24.04 with Qt SDK 6.8.3. GCC/Clang Debug/Release with the extension `OFF`, plus GCC Debug with it `ON`. CTest, X11/Xvfb startup and installed offscreen startup run in each configuration. The `ON` job exercises the installed native host. |
| Linux Clang Debug | Clang-Tidy 20 during compilation |
| Linux package job | Debian 13 build container with system Qt 6.8.2. Builds AppImage and DEB, checks package checksums and starts the AppImage offscreen and on X11/Xvfb. |
| [Debian runtime](../.github/workflows/deb-runtime.yml) | Fresh Debian 13 container installs the packaged DEB with its runtime dependencies, starts it offscreen and then on X11/Xvfb and Wayland/Weston, and verifies removal. Runs for ordinary CI and gates Draft assembly. |
| Workflow Lint | Hash-verified actionlint, Python syntax in `packaging/` and `.github/scripts/`, PowerShell syntax, CMake presets and tracked JSON parsing |
| Clang Format | All tracked C/C++ files with clang-format 18.1.8 |
| [Prepare Release Draft](../.github/workflows/release.yml) | Separate manual main-only release packaging, metadata/hash checks and unpublished Draft; see [releasing](releasing.md#github-release-draft) |

Ordinary CI creates no tags, release Drafts or deployments. Its Linux packages are retained for **14 days** as `Fora.Deck-linux-x86_64` artifacts.

For builds with smart search, the Windows checks and Linux packager compare ONNX Runtime and PDFium
against the SHA256 hashes of the configured inputs and require their notices and the miniz license.
The Debian runtime job also compares installed files with the verified DEB payload.

## Diagnostics and limits

MSVC Debug has a **50-minute** timeout for the build with clang-tidy and the serial Qt Debug tests.
Both MSVC Release jobs have **25 minutes** and MinGW jobs have **22 minutes**.
Linux builds and packaging have **18 minutes** each. Debian runtime verification has **10 minutes**.
The final status check has **2 minutes**.
Lint and format jobs have **5 minutes**. Release workflow limits are 5 minutes for validation, 45 for each platform
and 15 for Draft assembly.

Qt SDK downloads are cached. Linux builds use ccache, capped at 200 MiB per configuration, with keys based on preset, Qt and CMake inputs. Install trees are not cached. Linux build jobs use available runner cores; Windows and packagers use up to four parallel build tasks. Release Windows jobs cache verified Qt source archives, rechecking hashes after restoration.

External startup checks normally have a **45-second** timeout; Linux packager startup checks use **60 seconds**. The Windows MSVC Release install step is limited to two minutes. Failed ordinary builds upload CMake cache/configuration logs and CTest `LastTest.log` for **7 days**. Windows builds also retain individual Qt Test logs under `build/tests/` on failure and print failed assertions and the last ten lines of incomplete Qt Test logs in the workflow log. Windows install diagnostics include stdout/stderr and Qt plugin logging under `build/install-check/`. Local Windows packager output is saved in `<BuildPath>/packaging-release.log`; local package checks use `build/package-check/`.

The Windows packaging workflow uploads logs from both check directories on failure. If Linux packaging
fails, the packager copies CPack's `PreinstallOutput.log`, when available, from the staging directory
to the build directory for the CI and release diagnostic artifacts.

Successful compilation, CTest and `--check-startup` establish different things. Startup uses a temporary profile.
Xvfb and Weston confirm that the installed DEB can start with the respective Qt platform plugin. Interactive desktop behavior,
including hotkeys and profile preservation after upgrades, needs separate checks. The native host tests use fixtures.
MSVC's ordinary install check uses the runner's CRT. Standalone packaging checks app-local CRT separately. See [testing](testing.md).

## Branch rules template

[.github/rulesets/main.json](../.github/rulesets/main.json) is an import template, not an automatically applied workflow or evidence of current server settings. It defines `main-ci` with PR review, one code-owner approval, dismissal of stale approvals, resolved review threads, strict up-to-date checks and these **11** contexts:

| Group | Contexts |
| --- | --- |
| Lint | `clang-format`, `actionlint` |
| Windows | `windows-msvc-Release`, `windows-msvc-Debug`, `windows-mingw-Release`, `windows-mingw-Debug` |
| Linux | `linux-debug`, `linux-release`, `linux-clang-debug`, `linux-clang-release`, `linux-AppImage-and-DEB` |

The template retains an always-on bypass for the Repository admin role. [CODEOWNERS](../.github/CODEOWNERS) assigns `@lappland-open` to all paths, including CI and the ownership file. This is the author's technical GitHub account; the public author name is ForaSource. GitHub uses CODEOWNERS from the target branch. A PR author cannot approve their own PR; delegating code-owner review requires another maintainer with write access in CODEOWNERS.

An administrator applies/updates rules through **Settings → Rules → Rulesets** or the GitHub API. Verify successful hosted runs with the intended names before requiring new checks. When renaming jobs, update both the template and server settings. Remove obsolete required contexts from the server before merging their workflow removal, or GitHub may wait indefinitely for them.

Workflows use minimal permissions, checkout without persisted credentials and actions pinned to commit SHAs. Only the release Draft job gets `contents: write`. [Dependabot](../.github/dependabot.yml) groups weekly GitHub Actions updates. No workflow executes PR code through `pull_request_target`.
