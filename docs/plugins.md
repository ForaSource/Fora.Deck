# Plugins

[Documentation index](README.md) · [Architecture](architecture.md) · [Profile backups](profile.md)

## Installing and enabling packages

A package consists of a JSON manifest and one entry file beside it: `main.js` for JavaScript, `plugin.dll` on
Windows or `plugin.so` on Linux for C++.

- Open **Plugins** in the sidebar, choose **Add plugin manifest…**, and select the JSON file from any directory.
  Fora.Deck remembers the absolute path in the active profile and reads the package from that location on each start.
  If you move the files, use **Remove manifest from list** and add the manifest from its new location.
  Removing a manifest from the list leaves the package files on disk.
- For automatic discovery, place each package in its own directory under `addons/` in the active profile and
  name the manifest `manifest.json`.

Enable the package from **Plugins**. JavaScript starts or stops immediately. Native module changes take effect
after restarting Fora.Deck. A changed package requires approval again.

A JavaScript plugin can change presentation without reading personal data. The user can grant basic or sensitive
read access, additions and edits, changes to launch targets, and removal separately. Fora.Deck previews and
confirms each proposed edit. A JavaScript plugin starts only with OS isolation available. Linux requires
bubblewrap and permitted user namespaces. Windows uses a Less Privileged AppContainer with the system registry
read capability required to initialize Qt. This capability is in the worker's OS token and is unavailable to scripts.

Native code runs inside Fora.Deck with access to the profile, files and system. Enable a native plugin only if
you trust its author. Its compiler, architecture, Qt and runtime ABI must be compatible with Fora.Deck.

## Authoring API v1 packages

Start from the [JavaScript example](../examples/plugins/javascript) or the
[C++ example](../examples/plugins/native). The manifest contains `id`, `name`, `version`, `api_version: 1`
and `kind: "js"` or `kind: "cpp"`. Identifiers use lowercase ASCII letters, digits, dots and hyphens.
A package should contain its own entry file. Build the C++ example using CMake and the same Qt/toolchain as Fora.Deck.
Copy the resulting module and manifest together. Its public interface is in the [SDK header](../sdk/foradeck/plugin_v1.h).

JavaScript receives `foradeck`. Collections are `catalog.applications`, `catalog.tags`, `catalog.savedFilters`,
`workspaces` and `scenarios`. Use `list({limit, cursor})` for pages with `items` and `nextCursor`
and `get(id)` for one record. Numeric IDs are decimal strings, and tag IDs are names.
`onChanged(handler)` signals that the collection should be reread and returns a function to unsubscribe.

`proposeCreate(draft)`, `proposeUpdate(target, patch)` and `proposeRemove(target)` submit proposals.
From JavaScript, submit a proposal after an interaction with one of your panel's buttons.
Updating or removing an existing record also requires the collection's basic read permission.
Each proposal resolves once, with `status: "applied"` after persistence or `status: "cancelled"` on cancellation.
Errors carry a machine-readable `code`. The C++ SDK returns a `QFuture<QJsonObject>` containing either
`result` or `error`. C++ uses the corresponding snake_case method names.

`ui.panels.publish({title, elements})` publishes text labels and buttons. Buttons have an `id`, and
`ui.panels.onInteraction(handler)` receives that ID on a click. `ui.themes.publish(theme)` provides bounded
palette and font roles. `ui.regions.publishLayout(region, layout)` provides margins, spacing and the order
of supported built-in slots. Select the theme and region providers on the Plugins page.
The [JavaScript theme example](../examples/plugins/javascript-red-theme) applies a red window background and
black text across the built-in color schemes. Enable the example and select it as the theme provider.
Fora.Deck renders the built-in widgets, supplies their data and owns all confirmations and plugin controls.

## Original native UI modules

Place a compatible native module in `plugins/` beside the executable, then explicitly enable it from the sidebar's **Plugins** page.
Enable/disable changes take effect after restarting Fora.Deck. Settings shows available modules, metadata, and compatibility or load errors.
Reading embedded metadata does not execute disabled modules.

Plugins run native code inside Fora.Deck with the application's access to the profile and system. There is no sandbox.
Enable modules from trusted sources and keep profile backups. A native crash, invalid callback, or undefined behavior can still terminate or corrupt the process.
Plugin binaries are not included in profile backups.

## Compatibility and interface contract

The contract is defined by [UiRegistry.h](../desktop/UiRegistry.h). Modules implement `UiPlugin::configure(UiRegistry &)`
to replace registered widget factories or append styles. Build against matching Fora.Deck headers, architecture, compiler, and runtime ABI.
Qt also applies its own platform/build checks.

Before instantiation, Fora.Deck accepts Qt's embedded IID `io.github.ForaSource.ForaDeck.UiPlugin/1.0` or the XLibrary IID
`org.xlibrary.desktop.UiPlugin/1.0`. The Qt major version must match and the required Qt minor version must be no newer
than the running application's. These checks cannot prove binary compatibility.
Existing IID 1.0 modules do not need custom metadata. Optional custom `MetaData` strings `name`, `version`, and `author`
(also accepted as `Name`, `Version`, and `Author`) appear in settings; absent names fall back to filenames.

`configure()` receives the live registry at a stable address so callbacks can retain its reference.
A C++ exception during configuration restores the registry's prior factories and styles and allows startup to continue.
This rollback cannot undo a module's other side effects or recover from a native crash.
Loaded libraries remain mapped while their callbacks may exist.

## Safe mode

Start `foradeck --safe-mode` to use the built-in interface without loading user modules.
Open **Plugins**, disable the faulty module, and restart normally.
Safe mode lists saved enabled modules so they can be disabled without loading them.
