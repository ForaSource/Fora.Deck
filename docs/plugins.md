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

The details pane identifies isolated JavaScript packages, unisolated C++ API v1 packages, and original
unisolated C++ UI modules separately. The label comes from the declared package kind as interpreted by Fora.Deck,
not from the display name or a claim in the package. Enable the package from **Plugins**. JavaScript starts or stops immediately. Native module changes take effect
after restarting Fora.Deck. A changed package requires approval again.

A JavaScript plugin can change presentation without reading personal data. Open **Permissions…** for an approved
plugin. **Presets** offers no catalog access, basic read access, and basic read access with permission to propose
additions and edits. **Manual** lets you select a collection and adjust its permissions individually, including
sensitive data, launch targets and removal where available. Changes take effect when you choose **Save**.
Fora.Deck previews and confirms each proposed edit. A JavaScript plugin starts only with OS isolation available. Linux requires
bubblewrap and permitted user namespaces. The default build looks for a system launcher under
`/usr/bin` or `/bin`, not the user's `PATH`. Custom builds can specify a trusted absolute launcher path with
`-DFORADECK_BWRAP_EXECUTABLE=/absolute/path/to/bwrap`; this does not override the isolation requirement or add
support for a different runtime layout. Linux worker isolation is implemented on x86-64 and AArch64; the published
Linux packages are x86-64 on the Debian 13 baseline. NixOS and Flatpak are not verified plugin environments. Windows uses a Less Privileged AppContainer with the system registry
read capability required to initialize Qt. This capability is in the worker's OS token and is unavailable to scripts.

Native code runs inside Fora.Deck with access to the profile, files and system. Enable a native plugin only if
you trust its author. Its compiler, architecture, Qt and runtime ABI must be compatible with Fora.Deck.

## Authoring API v1 packages

Start from the [JavaScript example](../examples/plugins/javascript) or the
[C++ example](../examples/plugins/native). The manifest contains `id`, `name`, `version`, `api_version: 1`
and `kind: "js"` or `kind: "cpp"`. Identifiers use lowercase ASCII letters, digits, dots and hyphens.
Use `name` for the default plugin name and optionally add `name_ru` for Russian. For a package that publishes a
theme, `theme_name` and `theme_name_ru` supply labels for the theme selector. Russian uses `theme_name_ru` if
present. Either language falls back to `theme_name` and then to the plugin's display name in the current
interface language.
A package should contain its own entry file. Build the C++ example using CMake and the same Qt/toolchain as Fora.Deck.
Copy the resulting module and its **generated** manifest together. The [manifest schema](../examples/plugins/manifest.schema.json)
documents the trust distinction and requires `abi` for `kind: "cpp"`. API v1 native packages are rejected before
loading if the label does not match the host build (OS, architecture, pointer size, compiler family/version,
Qt Core version, and debug/release). This is a compatibility check, not a proof of ABI or safety. Use the same
toolchain, C++ runtime, build mode and Qt build as the application:

| Application build | Native SDK build |
| --- | --- |
| Published Windows x64 packages | Matching MinGW x64 toolchain and Qt used by the release; Release configuration. |
| Published Debian 13 x86-64 packages | Matching Debian 13 GCC, Qt 6.8.2 and Release configuration. |
| Locally built Fora.Deck (e.g. MSVC or Clang) | Same compiler, Qt build, architecture and configuration as that local build. |

Find the exact release build details in the metadata shipped with the release; do not interchange MinGW and
MSVC binaries or assume identical `api_version` implies binary compatibility. Its public interface is in the [SDK header](../sdk/foradeck/plugin_v1.h).

JavaScript receives `foradeck`. Collections are `catalog.applications`, `catalog.tags`, `catalog.savedFilters`,
`workspaces` and `scenarios`. Use `list({limit, cursor})` for pages with `items` and `nextCursor`
and `get(id)` for one record. Numeric IDs are decimal strings, and tag IDs are names.
`onChanged(handler)` signals that the collection should be reread and returns a function to unsubscribe.

`proposeCreate(draft)`, `proposeUpdate(target, patch)` and `proposeRemove(target)` submit proposals.
From JavaScript, submit a proposal after an interaction with one of your panel's buttons.
Updating or removing an existing record also requires the collection's basic read permission.
Each proposal resolves once, with `status: "applied"` after persistence or `status: "cancelled"` on cancellation.
Errors carry a machine-readable `code`. JavaScript permits up to 32 outstanding requests and the worker channel
allows up to 64 messages per second in each direction (requests, replies, and events also share byte budgets within
their direction). Submitting too many concurrent requests can return `resource_limit`; sustained excess traffic can
stop the session. Read large collections one page at a time, processing each response before requesting the next:

```js
async function listWorkspaceNames() {
    const names = [];
    let cursor;
    do {
        const page = await foradeck.workspaces.list({limit: 20, ...(cursor ? {cursor} : {})});
        for (const item of page.items) names.push(item.name);
        cursor = page.nextCursor;
    } while (cursor);
    return names;
}
```

If a request reports `resource_limit`, reduce concurrency and avoid an immediate retry loop. The C++ SDK returns a `QFuture<QJsonObject>` containing either
`result` or `error`. C++ uses the corresponding snake_case method names.

`ui.panels.publish({title, elements})` publishes text labels and buttons. Buttons have an `id`, and
`ui.panels.onInteraction(handler)` receives that ID on a click. `ui.themes.publish(theme)` provides bounded
palette and font roles. `ui.regions.publishLayout(region, layout)` provides margins, spacing and the order
of supported built-in slots. Select a published theme in **Settings → Appearance → Theme**. Select region
providers on the Plugins page.
The host uses `background` around the rounded panes, `surface` for the library pane, and both roles for controls
and notification banners. The accent colors identify selections and the notification countdown.

Two optional palette colors use the same `#RRGGBB` format as the required colors:

- `selectionMarker` colors the stripe on the selected navigation button. It must contrast with `accent`
  by at least 3:1.
- `favorite` colors filled stars in the library and inspector. It must contrast with both `background`
  and `surface` by at least 3:1. Selected library rows and cards use `accentText` for their stars.

Omitting either color preserves its previous appearance. File drop zones use `surface` and `text` at rest
and `accent` and `accentText` while a valid drag is over the zone.

A theme can set `icons.color` for built-in glyphs that use the default icon color and for inactive
navigation icons. `icons.selectedColor` colors the active navigation icon. `icons.colors` can override
individual built-in glyphs by name, such as `library`, `favorite`, `running`, `scenarios`, `workspaces`,
`saved_file` and `plugin`. The selected navigation color takes precedence when present. Catalog icons
from applications, files and websites keep their original artwork.

`branding.mark` selects the bundled `fora-deck` or `forasource` SVG. `branding.color` tints the mark,
including the title bar, Quick Search, and system tray. `branding.wordmarkDotColor` and
`branding.wordmarkTextColor` separately color the dot and text in the sidebar wordmark.
All color fields accept `#RRGGBB`. Each field is optional. On Windows, shortcuts created by the current
installer use a multi-resolution ICO regenerated when the app identity changes. The executable's embedded
icon and the installed Linux launcher icon are supplied by the package.

A theme can also provide `surfaces`. Each entry accepts its own `palette` and `font`. A supplied palette must
include the five required color roles (`background`, `surface`, `text`, `accent`, `accentText`) and pass the same
contrast checks as the default palette. A missing `palette` or `font` inherits the corresponding top-level setting.
An empty entry, such as `menus: {}`, opts into styling that surface with the top-level defaults.

| Entry | Applies to |
| --- | --- |
| `main` | The main window and its regions. |
| `popups` | Ordinary Fora.Deck dialogs and the Quick Search window. |
| `menus` | Context menus, submenus, and Qt dropdown lists. |
| `tooltips` | Qt tooltips shown from Fora.Deck controls. |

Themes without `surfaces` use the shared palette and font on registered areas. System dialogs, plugin trust and catalog proposal
confirmations, and protected controls retain their built-in or system appearance.
The Plugins page and the Profile, Local Data, and Update pages use the theme colors with host-controlled
typography and layout. Secret inputs and profile-restore confirmations retain their built-in appearance.
The [Midnight Tide JavaScript example](../examples/plugins/javascript-red-theme) uses deep blue-green
surfaces, pale text, mint accents, a dark green selection stripe, and amber favorite stars. It uses lighter
shades for dialogs, menus, and tooltips. Enable the example and select its theme under **Settings → Appearance → Theme**
in a disposable test profile. The [Violet Mark JavaScript example](../examples/plugins/javascript-violet-theme)
pairs a violet Fora.Deck mark with dark plum surfaces, lavender selections, and warm gold favorite stars.
Its dialogs, menus, and tooltips use lighter plum shades. Both examples are source-tree fixtures available
through their manifests.
Fora.Deck renders the built-in widgets, supplies their data and owns all confirmations and plugin controls.

## Original native UI modules

The original `UiPlugin` interface remains supported alongside `PluginV1`. For a new theme, panel or arrangement of
built-in controls, use the equivalent API v1 theme, panel or region API; start with JavaScript unless native code is
necessary. A custom Qt widget factory has no equivalent in API v1, so keep such modules on `UiPlugin`. Do not
rename the binary or add a manifest and expect the interfaces to be interchangeable.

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
