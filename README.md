<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/github_header_dark.png">
    <source media="(prefers-color-scheme: light)" srcset="assets/github_header_light.png">
    <img src="assets/github_header_light.png" alt="Fora.Deck — Application launcher and organizer for Windows and Linux" width="100%">
  </picture>
</p>

<p align="center"><strong>Your apps, organized your way.</strong></p>

<p align="center">
  <a href="https://github.com/ForaSource/Fora.Deck/actions/workflows/ci.yml"><img src="https://github.com/ForaSource/Fora.Deck/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-68717C" alt="License: MIT"></a>
  <img src="https://img.shields.io/badge/platform-Windows%20%2F%20Linux-68717C" alt="Platform: Windows and Linux">
</p>

<p align="center">
  <a href="#features">Features</a> ·
  <a href="#get-foradeck">Download</a> ·
  <a href="https://youtu.be/V-z24bTVl7s">Watch the 32-second demo</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="docs/README.md">Documentation</a> ·
  <a href="CONTRIBUTING.md">Contributing</a> ·
  <a href="SECURITY.md">Security</a>
</p>

# Fora.Deck

Fora.Deck by **ForaSource** brings your everyday tools, games, and portable apps into one library on Windows and Linux.
Organize them with tags, find them from a compact launcher, and open everything you need for a project with a launch scenario.

Give your browser both `#work` and `#personal`, keep development tools under `#dev`, and find a document without leaving search.
Fora.Deck stores your library and settings locally. [Optional AI features](docs/assistant.md) let you choose
what to share with an assistant. The interface supports English and Russian.

<table align="center">
  <tr>
    <th width="50%">App library</th>
    <th width="50%">Launch scenarios</th>
  </tr>
  <tr>
    <td align="center">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="assets/screenshots/library_dark.png">
        <source media="(prefers-color-scheme: light)" srcset="assets/screenshots/library_light.png">
        <img src="assets/screenshots/library_light.png" alt="App cards with favorites, tags and launch options" width="300">
      </picture>
    </td>
    <td align="center">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="assets/screenshots/scenarios_dark.png">
        <source media="(prefers-color-scheme: light)" srcset="assets/screenshots/scenarios_light.png">
        <img src="assets/screenshots/scenarios_light.png" alt="Four apps set to launch in order with delays" width="300">
      </picture>
    </td>
  </tr>
  <tr>
    <th width="50%">Quick search</th>
    <th width="50%">Workspaces</th>
  </tr>
  <tr>
    <td align="center">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="assets/screenshots/quick_search_dark.png">
        <source media="(prefers-color-scheme: light)" srcset="assets/screenshots/quick_search_light.png">
        <img src="assets/screenshots/quick_search_light.png" alt="Quick search results for the #design tag" width="300">
      </picture>
    </td>
    <td align="center">
      <picture>
        <source media="(prefers-color-scheme: dark)" srcset="assets/screenshots/workspaces_dark.png">
        <source media="(prefers-color-scheme: light)" srcset="assets/screenshots/workspaces_light.png">
        <img src="assets/screenshots/workspaces_light.png" alt="Website workspace with three apps, a folder, a PDF and a link" width="300">
      </picture>
    </td>
  </tr>
</table>

## Features

| | What you can do |
| --- | --- |
| **One library** | Discover installed applications and Steam games, or add your own launch configurations. |
| **Tags and favorites** | Organize apps your way and combine text search with tag filters and exclusions. |
| **Quick search** | Find apps by name, filename, or alias, with typo and English/Russian keyboard layout correction. |
| **Files and calculations** | Find files by name, save them to My files, browse folders, or calculate an expression. [Smart search](docs/usage.md#smart-search) also finds document text and scenes in indexed photos and videos. |
| **[Recent files](docs/file-search.md) and [attachments](docs/attachments.md)** | Find a new screenshot by the words in it, check the preview and drag the file into a draft. |
| **[Organizer](docs/organizer.md)** | Save a search as a smart folder or check the documents requested in a message. |
| **[Archives](docs/archives.md)** | Compare a folder with an existing archive, copy missing files and verify a restore. |
| **[Storage](docs/storage.md)** | Measure disk usage and compare snapshots before reviewing [cleanup candidates](docs/storage-cleanup.md). |
| **Launch scenarios** | Open a group of apps in a defined order, with optional delays and browser profiles. |
| **[Workspaces](docs/usage.md#workspaces)** | Open apps, files, folders and browser tabs together. Restore window positions on Windows and compatible X11 desktops. |
| **[Recorded actions](docs/automation.md)** | Wait for a client to connect before opening selected resources. Use accessible controls on Windows or confirm readiness yourself. |
| **[System activity](docs/monitoring.md)** | Find busy apps outside your library, inspect recent peaks if enabled and switch to a specific window. |
| **[AI controls](docs/assistant.md)** | Choose what a local MCP client can do, or ask OpenAI or Claude directly with your own API key. Both connections start disabled. |
| **[Plugins](docs/plugins.md)** | Add sidebar pages, customize themes, layouts and panels, choose a personal background for a compatible theme and control JavaScript access to the catalog. |
| **[Create with AI](docs/plugin-authoring.md)** | Save a standalone API guide or connect a [local MCP client](docs/plugins.md#local-mcp-server) to check a plugin design. |
| **Desktop integration** | Assign shortcuts, switch to running apps where supported, or launch a new instance. |
| **Make it yours** | Choose a light, dark, or system theme, adjust text size, and use English or Russian. |
| **Keep your library** | Transfer application entries as JSON or create a complete profile backup. |

<a id="get-foradeck"></a>

## Get Fora.Deck

Choose a stable build from [GitHub Releases](https://github.com/ForaSource/Fora.Deck/releases).
Builds marked **Pre-release** are for testing.

| Platform | Package |
| --- | --- |
| **Windows 10/11 x64** | Use the installer, or extract the portable ZIP into a writable folder and run `foradeck.exe`. |
| **Linux x86_64** | Use the DEB on Debian 13, or the AppImage on a compatible system. See [Linux setup](docs/usage.md#linux-setup). |

Already using Fora.Deck? Open **Settings → Update → Check for updates**.
See [upgrading to 1.0.0](docs/updates.md#upgrading-to-100) for release candidates and portable profiles.
To build from source, start with [BUILDING.md](BUILDING.md).

Standard packages can import saved browser sessions and connect to supported running browsers through DevTools.
Live tab sharing through a browser extension requires a [development build with the optional native host](docs/workspaces.md#browser-set-import).

## Quick start

Choose **Find a file** in the [quick tour](docs/usage.md#first-launch) to search one folder.
For screenshots, enable text recognition and [check a match before attaching it](docs/attachments.md).
To start with applications instead, follow these steps.

1. Choose **Skip tour**, then drag an app or shortcut into the library.
2. Add tags and favorites to the apps you use most.
3. Open quick search with <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Space</kbd>, type a name, and press <kbd>Enter</kbd>.
   On Wayland, configure a shortcut first; see [Linux setup](docs/usage.md#linux-setup).

Try `code`, `#dev code`, or `#work -#games`. Enable file search in Settings to find `*.pdf`, or enter `(2 + 3) * 4` to calculate and copy a result.
The full library opens with <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>Shift</kbd> + <kbd>Space</kbd>.
Shortcuts can be changed in settings, and Fora.Deck must be running for its built-in global shortcuts.

See the [user guide](docs/usage.md) for search, file indexing, shortcuts, and scenarios, or [catalog management](docs/catalog.md) for discovery and import.

## Contributing

Read the [contribution guide](CONTRIBUTING.md) to report a bug, suggest an improvement or submit a pull request.
For suspected vulnerabilities, use the [private reporting instructions](SECURITY.md).

Fora.Deck is built with C++23, Qt 6 Widgets, and SQLite. See the [documentation index](docs/README.md) for technical guides.

## License

Fora.Deck is released under the [MIT License](LICENSE). The bundled Inter font uses the
[SIL Open Font License 1.1](assets/fonts/OFL.txt); other components retain their own licenses.
See [distribution notices](docs/releasing.md#dependency-materials).
