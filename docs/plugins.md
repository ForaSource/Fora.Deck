# Plugins

[Documentation index](README.md) · [Architecture](architecture.md) · [Profile backups](profile.md)

## Installing and enabling packages

A package consists of a JSON manifest and one entry file beside it: `main.js` for JavaScript, `plugin.dll` on
Windows or `plugin.so` on Linux for C++.

### Plugin market

Open **Plugins → Plugin market** to browse the [Fora.Deck.Plugins registry](https://github.com/ForaSource/Fora.Deck.Plugins/tree/main/plugins).
Search by name, ID or author, filter by type, and use **GitHub** to inspect the source and permissions.
**Refresh** reloads the catalog. Browsing uses public GitHub requests without the update checker's token.
If GitHub cannot supply a valid index, manifest or README, Fora.Deck tries the
[ForaSource website](https://forasource.github.io/plugins/catalog.json). If that also fails, it keeps
the last verified online catalog in this session or opens the bundled catalog for offline browsing.
A valid empty GitHub index stays empty. An invalid index, failed metadata verification or timeout
leaves the previous list read-only when the website cannot supply a replacement.
The refresh has a one-minute deadline and a 15-second inactivity timeout per transfer.

Website and bundled catalogs may be out of date. Installation requires access to the registry’s
`main` branch on GitHub. Fora.Deck checks the manifest, README, entry file and license against
the catalog hashes. Refresh the catalog if a package has changed.

Choose **Install** to download a package to the active profile and select it under **My plugins**.
Fora.Deck checks the files against the Git tree, validates the package and moves it into
`addons/<id>/` with its README and license. Existing IDs and directories are never overwritten.
Enable the plugin separately. For a theme, select it in **Settings → Appearance** after enabling it.
**Uninstall** removes a market package after confirmation. If you have added files to its directory,
move them elsewhere first.

The market reads `plugins/<id>/manifest.json` or the C++ source template `manifest.json.in`.
For native plugins the registry currently accepts source code only. A source-only listing links to GitHub and needs a
compatible build before it can be added manually. Fora.Deck does not run build scripts from the registry.

The **Plugin market** badge identifies a registry listing, not a verified author or a code review.
**Listed author** comes from the manifest or the README's **Author** row. The execution label explains
whether the plugin runs in isolation. Neither label grants permissions or replaces native consent.
Local imports receive no market label. Changing an installed manifest or entry invalidates its label.

### Local packages

- Open **Plugins → My plugins**, choose **Add manifest…**, and select the JSON file from any directory.
  Fora.Deck remembers the absolute path in the active profile and reads the package from that location on each start.
  If you move the files, use **Remove manifest from list** and add the manifest from its new location.
  Removing a manifest from the list leaves the package files on disk.
- For automatic discovery, place each package in its own directory under `addons/` in the active profile and
  name the manifest `manifest.json`.

### Activation and permissions

The details pane labels JavaScript packages as isolated and C++ API v1 packages as unisolated.
Enable the package from **Plugins**. JavaScript starts or stops immediately. C++ changes take effect
after restarting Fora.Deck. A changed package requires approval again.

If the plugin publishes [sidebar pages](plugin-authoring.md#sidebar-pages), their titles appear below
**Plugins** and above **My tags**. Select a title to open its page in the main window. The plugin's
details and permissions remain under **Plugins**. Stopping the plugin removes its pages. If the page
you were viewing disappears, Fora.Deck returns to **Plugins**.

Pages can group cards and statistics in grids that adapt as you resize the window. Use a card's
button to run its action. A page can also display instructions or status messages alongside its controls.

The plugin market, **My plugins** list and details card can show the plugin's icon even when it is
disabled. Each sidebar page can have a different icon. Pages without one use the plugin's icon or,
if the plugin has none, the built-in plugin symbol.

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

Open **Plugins → Create with AI… → Save guide…** and attach the resulting
`AI-PLUGIN-GENERATION-MANUAL.md` to a chat. The [standalone guide](plugin-authoring.md) includes
the API reference, visual recipes, complete examples and native SDK. The file is also next to
`foradeck.exe` on Windows and under `share/foradeck/` in a standard Linux installation.
Use the guide from the target build. API v1 remains compatible with older plugins, but earlier
hosts may lack newer methods and fields. For example, check `typeof foradeck.describe === "function"`
before requesting the capabilities, language and permission keys of the current session.

Try the [session counter](../examples/plugins/javascript-pages) for a sidebar page that needs no
catalog access. For a workspace list in the plugin's details, see the [JavaScript example](../examples/plugins/javascript)
or the [C++ example](../examples/plugins/native). The manifest contains `id`, `name`, `version`, `api_version: 1`
and `kind: "js"` or `kind: "cpp"`. Identifiers use lowercase ASCII letters, digits, dots and hyphens.
Use `name` for the default plugin name and optionally add `name_ru` for Russian. For a package that publishes a
theme, `theme_name` and `theme_name_ru` supply labels for the theme selector. Russian uses `theme_name_ru` if
present. Either language falls back to `theme_name` and then to the plugin's display name in the current
interface language. JavaScript and C++ packages can embed a static PNG in the optional manifest
field [`icon`](plugin-authoring.md#plugin-and-page-icons).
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
`workspaces` and `scenarios`. Use `list({limit, cursor})` for pages with `items` and `nextCursor`,
`count()` for the number of matches and `get(id)` for one record. Both list and count accept
`query` to match visible names and application aliases. Applications also accept the boolean
`favorite` filter. Keep filters unchanged across pages. All three methods require basic read.
Numeric IDs are decimal strings, and tag IDs are names.
`onChanged(handler)` signals that the collection should be reread and returns a function to unsubscribe.

`proposeCreate(draft)`, `proposeUpdate(target, patch)` and `proposeRemove(target)` submit proposals.
From JavaScript, submit one proposal within five seconds of a button click in your panel or sidebar page.
Changing a setting or receiving a collection event cannot authorize a proposal.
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

## Visual customization

The [presentation recipes](plugin-authoring.md#5-presentation-recipes) specify all fields and limits.
No catalog permission is needed for presentation. Start with `foradeck.describe()` for the region and
slot names supported by this build. Check a proposal with `ui.validate({theme, panel, pages, layouts})`.
`ui.publish` accepts the same object and applies all changes together. An error includes a code
and, for descriptor errors, the location and reason. A failed request preserves the last working UI.
Omit unchanged descriptions and use `null` to withdraw your own theme, panel, individual page or region layout.

`ui.panels.publish({title, elements})` supports labels, headings, separators, progress indicators,
buttons, checkboxes, bounded numbers and single-choice lists. `ui.panels.onInteraction(handler)`
receives a `click` with a button ID or a `change` with the control ID and value. Use
[`ui.panels.update`](plugin-authoring.md#update-controls-in-place) to change values, text or enabled
state in place by ID. Panel values live in the current session. A complete replacement supplies its own values.

`ui.pages.publish(id, {title, elements})` creates a [sidebar page](plugin-authoring.md#sidebar-pages)
with the same controls. Supply an optional `icon` alongside `title` to override the manifest icon for
that page. Republish the page to change the icon. Use `ui.pages.update(id, patch)` for control changes and
`ui.pages.onInteraction(handler)` for events. The event includes both the page ID (`page`) and the control ID (`id`).

For [page layouts and controls](plugin-authoring.md#page-layout-and-controls), check for `ui.pages.layout`
in `features` from `foradeck.describe()`. Its `pageLayout` object lists supported options and limits.
Add a `subtitle`, `badge` or `layout` to a page. Mix `card`, `stat` and `notice` elements with the
standard controls. Buttons can use built-in icons and variants, and you can align headings and labels.
These settings apply directly to the page and require no region provider selection.

`ui.themes.publish(theme)` provides bounded
palette and font roles. `ui.regions.publishLayout(region, layout)` provides margins, spacing and the order
of supported built-in slots. Select a published theme in **Settings → Appearance → Theme**. Select region
providers on the Plugins page.
The host uses `background` around the rounded panes, `surface` for the library pane, and both roles for controls
and notification banners. The accent colors identify selections and the notification countdown.

Optional palette colors use the same `#RRGGBB` format as the required colors.

- `selectionMarker` colors the stripe on the selected navigation button. It must contrast with `accent`
  by at least 3:1.
- `favorite` colors filled stars in the library and inspector. It must contrast with both `background`
  and `surface` by at least 3:1. Selected library rows and cards use `accentText` for their stars.
- `mutedText` controls secondary labels and needs 4.5:1 contrast against both background colors.
  `outline` and `focus` control borders and focus indicators and need at least 3:1 against both.

Omitting optional roles keeps the previous defaults. File drop zones use `surface` and `text` at rest
and `accent` and `accentText` while a valid drag is over the zone.

A theme can set `icons.color` for built-in glyphs that use the default icon color and for inactive
navigation icons. `icons.selectedColor` colors the active navigation icon. `icons.colors` can override
individual built-in glyphs by name, such as `library`, `favorite`, `running`, `activity`, `scenarios`, `workspaces`,
`saved_file` and `plugin`. The selected navigation color takes precedence when present. Catalog icons
from applications, files and websites keep their original artwork.

`branding.mark` selects the bundled `fora-deck` or `forasource` SVG. `branding.color` tints the mark,
including the title bar, Quick Search, and system tray. `branding.wordmarkDotColor` and
`branding.wordmarkTextColor` separately color the dot and text in the sidebar wordmark.
All color fields accept `#RRGGBB`. Each field is optional. On Windows, shortcuts created by the current
installer use a multi-resolution ICO regenerated when the app identity changes. The executable's embedded
icon and the installed Linux launcher icon are supplied by the package.

A theme can also provide `surfaces`. Each entry accepts its own `palette`, `font` and `corners`. A supplied palette must
include the five required color roles (`background`, `surface`, `text`, `accent`, `accentText`) and pass the same
contrast checks as the default palette. A missing `palette` or `font` inherits the corresponding top-level setting.
An empty entry, such as `menus: {}`, opts into styling that surface with the top-level defaults.

| Entry | Applies to |
| --- | --- |
| `main` | The main window and its regions. |
| `popups` | Fora.Deck dialogs, including **Plugins → Create with AI…**, routine confirmation and input dialogs, and the Quick Search window. |
| `menus` | Context menus, submenus, and Qt dropdown lists. |
| `tooltips` | Qt tooltips shown from Fora.Deck controls. |

Within a surface, `theme.regions` can override style groups per registered region. For example,
`regions.navigation.font` changes the sidebar font. Each override replaces a whole group. Layout
providers can set independent `margins` for individual sides or one uniform `margin`.

Themes without `surfaces` use the shared palette and font on registered areas. System dialogs, plugin trust and catalog proposal
confirmations, and protected controls retain their built-in or system appearance.
The Plugins page, including plugin panels, and the Profile, Local Data, and Update pages use theme colors
with host-controlled typography and layout. The plugin permissions editor uses `surfaces.popups.palette`
when supplied and falls back to the shared palette. The GitHub token field uses the theme colors and
continues to mask typed characters.
Profile-restore confirmations retain their built-in appearance.
The [Midnight Tide JavaScript example](../examples/plugins/javascript-red-theme) uses deep blue-green
surfaces, pale text, mint accents, a dark green selection stripe, and amber favorite stars. It uses lighter
shades for dialogs, menus, and tooltips. Enable the example and select its theme under **Settings → Appearance → Theme**
in a disposable test profile. The [Violet Mark JavaScript example](../examples/plugins/javascript-violet-theme)
pairs a violet Fora.Deck mark with dark plum surfaces, lavender selections, and warm gold favorite stars.
Its dialogs, menus, and tooltips use lighter plum shades. Both examples are source-tree fixtures available
through their manifests.
Fora.Deck renders the built-in widgets, supplies their data and owns all confirmations and plugin controls.

### Personal backgrounds

An enabled theme can publish a [wallpaper](plugin-authoring.md#backgrounds) for the application
library, navigation or both. A gradient works without a picture. For themes with an image slot,
open **Plugins → My plugins**, select the plugin and choose **Choose picture…**. Select the theme
in **Settings → Appearance**. **Change picture…** replaces the local copy. **Remove copy** restores
the gradient or the ordinary background and leaves the original picture intact.

The plugin controls placement and requested opacity. Fora.Deck reduces opacity when needed to
preserve text contrast. Only the host chooses and decodes the PNG or JPEG. The picture, its path
and the action of selecting it are unavailable to JavaScript. A normalized copy is stored under
`plugin-backgrounds/` in this profile. Each ID has one slot bound to the approved package digest.
Changing the manifest or entry requires selecting the picture again. You can still remove or
replace a previous version's copy. Uninstalling a market package asks to remove its copy too.
The [native trust model](#native-binaries-and-dependencies) still applies.

## Local MCP server

This section covers the isolated plugin authoring server. For explicitly approved desktop operations, follow
the separate [connected MCP setup](assistant.md#connect-a-local-mcp-client). Existing configurations keep their
current scope.

Use **Plugins → Create with AI… → Copy configuration** for clients that accept a JSON `mcpServers`
object. Merge the `foradeck` entry with your existing servers. Keep this configuration local as it
contains the application path. For other clients choose the stdio transport, the absolute path to
the Fora.Deck executable as the command and `--mcp` as its only argument. With an AppImage use the
image path. Restart the client if needed and call `foradeck_describe` to check the connection.

With `--mcp` alone, the client starts a separate process. The server opens no network listener, loads no plugin,
does not open a profile or contact the desktop instance, and cannot install packages, read catalog
records, inspect arbitrary files or execute supplied code. Only send public plugin descriptors.
The connected assistant may still transmit the text it receives to its provider.

| Tool | Input and result |
| --- | --- |
| `foradeck_describe` | No arguments. Returns supported features, region slots, control types and limits. |
| `foradeck_guide` | No arguments. Returns the complete standalone guide. |
| `foradeck_validate_manifest` | Supply a `manifest` object. Checks the manifest against this build, including the native ABI. Does not verify entry bytes. |
| `foradeck_validate_ui` | Supply a `changes` object as for `ui.publish`. Returns validation results without applying changes. |
| `foradeck_create_plugin` | Supply `manifest` and `changes`. Returns static JS starter files as text. Interactive behavior still needs handlers. Nothing is written to disk. |

Clients can also read the fixed resources `foradeck://plugins/guide`, `foradeck://plugins/sdk`
and `foradeck://plugins/api`. The process accepts a single UTF-8 JSON-RPC message per line up to
512 KiB, flushes replies on stdout and exits on EOF. It supports
[per-request MCP metadata](https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning)
for `2026-07-28` and the [initialize handshake](https://modelcontextprotocol.io/specification/2025-11-25/basic/lifecycle)
for `2025-11-25` and `2025-06-18`.

## Native binaries and dependencies

Fora.Deck loads the approved C++ entry bytes from a new private directory in the operating system's
temporary location. Linux checks directory ownership and permissions along the path. Windows requires
a local fixed volume with ACL support and checks that the staging directory and file grant access only
to the current user. Fora.Deck skips the plugin and reports an error if it cannot prepare the directory
and file safely. The error distinguishes unsupported TEMP drives, folder access, private folder
creation, and file preparation. Check the indicated setting or disk space without relaxing permissions.
Staging protects against other accounts that can write to the profile. Fora.Deck
trusts its own account and runtime environment.

The package contains one native binary. Bundle private dependencies into that binary at build time,
or use trusted dependencies supplied by the operating system or the Fora.Deck installation.
On Windows, initial imports use the application and System32 directories and the Windows loader's
built-in resolution rules, including already-loaded modules. On Linux, imports use the process's normal
dynamic linker configuration. Keep its environment and library search paths trusted. In particular,
avoid plugin runpaths or explicit dependency paths that point into a profile, package directory, or
other writable location. Fora.Deck approves the manifest and entry binary. Approval of native code
assumes trust in the author's dependency choices and in the runtime dependencies available to the process.

## Safe mode

Start `foradeck --safe-mode` to use the built-in interface without loading user modules.
Open **Plugins**, disable the faulty module, and restart normally.
Safe mode lists enabled packages so they can be disabled without loading them.
