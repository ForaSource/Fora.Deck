<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/github_header_dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/github_header_light.png">
    <img src="assets/github_header_light.png" alt="Fora.Deck — Application launcher and organizer for Windows and Linux" width="100%">
  </picture>
</p>

<p align="center"><strong>Your apps, organized your way.</strong></p>

<p align="center">
  <a href="https://github.com/ForaSource/Fora.Deck/actions/workflows/windows-build.yml"><img src="https://github.com/ForaSource/Fora.Deck/actions/workflows/windows-build.yml/badge.svg" alt="Windows build"></a>
  <a href="https://github.com/ForaSource/Fora.Deck/actions/workflows/linux-build.yml"><img src="https://github.com/ForaSource/Fora.Deck/actions/workflows/linux-build.yml/badge.svg" alt="Linux build"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-68717C" alt="License: MIT"></a>
  <img src="https://img.shields.io/badge/platform-Windows%20%2F%20Linux-68717C" alt="Platform: Windows and Linux">
</p>

<p align="center">
  <a href="#features">Features</a> ·
  <a href="#get-foradeck">Download</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="#contributing">Contributing</a>
</p>

# Fora.Deck

Fora.Deck by **ForaSource** brings your everyday tools, games, and portable apps into one library on Windows and Linux.
Organize them with tags, find them from a compact launcher, and open everything you need for a project with a launch scenario.

Give your browser both `#work` and `#personal`, keep development tools under `#dev`, and find a document without leaving search.
Your catalog and settings stay on your computer. The interface supports English and Russian.

> **Under active development.** Features and interfaces are still evolving. Feedback and contributions are welcome.

## Features

| | What you can do |
| --- | --- |
| **One library** | Discover installed applications and Steam games, or add your own launch configurations. |
| **Tags and favorites** | Organize apps your way and combine text search with tag filters and exclusions. |
| **Quick search** | Find apps by name, filename, or alias, with typo and English/Russian keyboard layout correction. |
| **Files and calculations** | Search supported documents and media by filename, save them to My files, browse folders, or calculate an expression. |
| **Launch scenarios** | Open a group of apps in a defined order, with optional delays and browser profiles. |
| **Desktop integration** | Assign shortcuts, switch to running apps where supported, or launch a new instance. |
| **Make it yours** | Choose a light, dark, or system theme, adjust text size, and use English or Russian. |
| **Keep your library** | Transfer application entries as JSON or create a complete profile backup. |

<a id="get-foradeck"></a>

## Get Fora.Deck

Download a package from [GitHub Releases](https://github.com/ForaSource/Fora.Deck/releases).
Pre-releases are development builds; read the release notes before upgrading.

New profile backups use `.foradeckprofile`. Existing profiles and backups are supported when upgrading.
See [profiles](docs/profile.md#storage-modes).

| Platform | Package |
| --- | --- |
| **Windows 10/11 x64** | Use the installer, or extract the portable ZIP into a writable folder and run `foradeck.exe`. |
| **Linux x86_64** | Use the DEB on Debian 13, or the AppImage on a compatible system. See [Linux setup](docs/usage.md#linux-setup). |

For a portable upgrade, keep the existing profile data. See [profiles and backups](docs/profile.md) and [updates](docs/updates.md).
To build from source, start with [BUILDING.md](BUILDING.md).

Standard packages can import saved browser sessions and connect to supported running browsers through DevTools.
Live tab sharing through a browser extension requires a [development build with the optional native host](docs/workspaces.md#browser-set-import).

## Quick start

1. Take or dismiss the [quick tour](docs/usage.md#first-launch), then drag an app or shortcut into the library.
2. Add tags and favorites to the apps you use most.
3. Open quick search with <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Space</kbd>, type a name, and press <kbd>Enter</kbd>.
   On Wayland, configure a shortcut first; see [Linux setup](docs/usage.md#linux-setup).

Try `code`, `#dev code`, or `#work -#games`. Enable file search in Settings to find `*.pdf`, or enter `(2 + 3) * 4` to calculate and copy a result.
The full library opens with <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>Space</kbd>.
Shortcuts can be changed in settings, and Fora.Deck must be running for its built-in global shortcuts.

See the [user guide](docs/usage.md) for search, file indexing, shortcuts, and scenarios, or [catalog management](docs/catalog.md) for discovery and import.

## Contributing

Bug reports, interface feedback, documentation improvements, and focused pull requests are welcome.

- [Report a bug](https://github.com/ForaSource/Fora.Deck/issues/new) with reproduction steps, your OS and desktop session, and relevant screenshots.
- [Suggest an improvement](https://github.com/ForaSource/Fora.Deck/issues) and describe the workflow it would help with. Discuss larger changes before implementing them.
- For code contributions, read the [architecture](docs/architecture.md), [build instructions](BUILDING.md), and [verification guide](docs/testing.md).

Fora.Deck is built with C++23, Qt 6 Widgets, and SQLite. See the [documentation index](docs/README.md) for technical guides.

## License

Fora.Deck is released under the [MIT License](LICENSE). The bundled Inter font uses the
[SIL Open Font License 1.1](assets/fonts/OFL.txt); other components retain their own licenses.
See [distribution notices](docs/releasing.md#dependency-materials).
