# Interface design

Fora.Deck uses a quiet desktop interface with neutral graphite or soft light
surfaces, restrained coral accents and original application icons. This guide records the
design direction and its current implementation boundaries. It is not a claim
that every screen has passed visual acceptance on every desktop environment.

## Layout and hierarchy

The full library places navigation and tags on the left, search above the main
list or compact cards, and details for the selected application on the right. On small screens with
large text, the navigation button switches between the sidebar and the current page. The saved
pane widths apply again when both fit. The list and card views share the same model,
filtering, sorting and selection. Cards divide the available width into equal columns
and leave room for the scrollbar. A subtle edge separates adjacent cards. The accent
marker stays short even on tall cards. Related rows share a surface. Spacing and thin
dividers separate groups. Primary launch actions use
coral and placement for emphasis. In the inspector, launch precedes tags and technical details;
browser launch-profile controls stay next to it. Removal is separated from the other actions.
The search toolbar keeps the add command next to search. Discovery is in the library actions menu.
The current workspace determines whether the command opens the application editor or the My files form.
Opens via Fora.Deck and the last opening share one row in the inspector. The full selectable launch target
sits above quick actions with their configured shortcuts. Local paths emphasize the final component.
Status color belongs to a small indicator or
message, with text describing the state.

When file search is enabled and selected, the main Files workspace replaces the application
list with a file-only workspace that fills the available height. Files reuse the application row/card delegate,
header spacing, tag chips and selection treatment. The count, sort order, view switch and file menu
sit above the results. Actions for the selection appear below. When space permits, the list also
shows tags, the date each file was added and the containing folder. The filename includes the extension.
The details pane keeps its width when switching between applications and files, preserving the search layout.
Selected files show their type, size, modification date, tags, path and default opening application, with a small
application icon when available. The same inspector covers saved files; **Details** opens it in a dialog on narrow windows.
An empty selection collapses the inspector. On narrow windows file actions stay near the results.
The first line of a text match gives the highlighted context and its location when space allows.
The secondary line preserves the file extension, parent folder and any location that did not fit above.
**F3** opens a preview and returns focus to the same search.
Favorites and sidebar tags apply to the selected result type. An empty file query shows ranked indexed files. File metadata remains separate from
application metadata and from the saved-file collection.
With indexing enabled, the library offers **Applications** and **Files**. Quick search starts
in **All** and exposes those two choices under **Search options → Search scope and filters**.
The selected segment moves over 160 ms while keyboard focus has a separate outline.
A clean profile offers a one-folder setup with separate opt-ins for recognizing screenshots and reading documents.
Changing result type fades between snapshots with a small directional slide over 220 ms. Rapid reversals capture
the displayed frame; resizing cancels the transition. Disabled interface or system animations switch immediately.

The built-in sidebar links are **Overview**, **Library** (the default), **Running**, **My files**,
**Workspaces** and **Plugins**. Overview shows used and free space in a ring for each drive.
Quick access links to saved files, workspaces and backups are available even without recent activity.
Up to five recent previews switch from a single row of cards to a vertical list when space is tight.
**My files** keeps the **Saved**, **Smart folders**, **Drives** and **Backup and restore** tabs above a centered content column.
**Backup and restore** starts with a choice of tasks. Each task shows the folders and options it needs.
**All tasks** returns to the list. **Folder protection** is separate from one-time checks.
Direct links select the matching tab. **Saved** offers shortcuts to add or find a file when empty.
The **Add** button moves beside the title when the tabs need the full row. Once files are saved,
a local filter sits above the names and containing folders. **Workspaces** offers three ways to get
started. With a saved workspace, its name and run controls share a panel above the contents and run report.
The library menu offers **Favorites only** independently of the favorites-first sorting shortcut.
Tag search appears once there are tags. Settings and help sit at the bottom.
**Running** keeps the system charts above the list. Its search field filters the active view.
The application list shares the library row design and inspector. **All processes** shows window controls.
Sidebar tag icons use a per-tag color and the selected text color on highlighted rows.
The library header has a favorites-first shortcut, the sort menu and a library actions menu containing the view choices.
Removal appears in the inspector, application menu and bulk footer instead of the permanent header.
The ordinary footer shows keyboard hints and details; selecting several applications replaces it with bulk actions.
Toolbars wrap controls when the available width or text scale no longer permits one row.
The central workspace and inspector have rounded corners without a surrounding decorative border.
Their transition surfaces use the content background so headers and footers do not form dark rectangular blocks.
On Windows 11, native title bars follow the selected theme in the main window and child dialogs.
Dialog captions match their content surface; the main caption matches the shell.
Native window buttons and window-management behavior are retained. Native frames are refreshed when
windows open, native handles change or the palette changes.

The [compact launcher](usage.md#quick-search-and-keyboard-shortcuts) opens with a single
search field, a three-dot menu and the results. With no query, favorites appear first.
Rows use a second line for relevant details such as an application's running state, a file's
size and parent folder, image dimensions when available or a workspace's contents.
Hovering reveals the full path. The first ten results show their **Alt** shortcuts on the right.
**Tab** opens actions for the selected application or file. The panel height follows the
configured row count and available space. More matches remain reachable by scrolling.

Settings, editors, workspaces, menus and onboarding share the library's
typography, icons and control styles. Tabs pair accent text with a tinted background
for the current page. A separate outline shows keyboard focus. Disabled commands
use muted text in menus as well as on buttons. Headings and spacing
provide hierarchy without introducing large decorative cards. The workspace run report shows
the status of each resource. Confirmations use dialogs.

Settings opens at 980 × 700 logical pixels before text scaling and screen limits, and remembers the last window size.
The category list filters by section name and topic without loading unvisited pages. It reserves space
for the longest label and switches to icons with tooltips on narrow windows.
Fields can move below their labels and action rows wrap. Each section scrolls independently while Save and Cancel
stay visible. The Update section puts the installed version and update actions first. During a download, the
transferred size, percentage and cancellation control appear above a thin progress bar.

The empty library search field shortens its prompt to **Search** when space is tight.
The configured focus shortcut appears in spare space without moving adjacent actions.
The **Add** dialog, application editor and document draft share a drop surface that highlights local file drags.
The application editor uses a turning chevron for its additional options, and the quick-search
row-count slider keeps its value visible while dragging. A successful addition to favorites from
the inspector briefly highlights the star. Each control reflects its state with animations disabled.

The **Plugins** page has two tabs. **My plugins** shows a marketplace shortcut and a short comparison when empty.
Once packages are present, rows show their type and status. The details pane separates activation and access
from file location and removal. **Plugin market** keeps search and type filters above the results.
The market badge identifies the source. A separate text label explains whether a plugin runs in isolation.

## Shared implementation

| Owner | Design responsibility |
| --- | --- |
| [`appearance`](../desktop/appearance.h) | Theme palettes, style sheet, icon painting, shared selection painting and scaled dimensions. |
| [`UiHelpers`](../desktop/UiHelpers.h) | Shared UI helpers, animated reveal and page transitions. |
| [`SelectionButton`](../desktop/SelectionButton.h) | Consistent selectable navigation/category controls. |
| [`LibrarySplitter`](../desktop/LibrarySplitter.h) | Library pane layout. |
| [`NotificationBanner`](../desktop/NotificationBanner.h) | In-window messages with optional action, dismissal and automatic countdown. |
| [`SearchOverlay`](../desktop/SearchOverlay.h) | Compact search surface, placement and reveal/height animation. |
| [`PlatformIntegration`](../desktop/PlatformIntegration.h) | Platform appearance, composition and system animation preferences. |

[`appearance.cpp`](../desktop/appearance.cpp) owns the shared palette and styles;
that code is the source of truth. The current values include:

| Role | Dark | Light |
| --- | --- | --- |
| Shell and navigation | `#191B20` | `#F4F5F7` |
| Main work surface and dialogs | `#22262D` | `#FFFFFF` |
| Inspector | `#242930` | `#F7F8FA` |
| Fields | `#2C323B` | `#E9EDF2` |
| Neutral hover | `#2B313A` | `#E7EBF0` |
| Selection | `#3B2B28` | `#FBE8E2` |
| Decorative separators | `#353D48` | `#DCE2E9` |
| Field borders | `#768190` | `#7A8595` |
| Main text | `#F2F4F7` | `#1E242C` |
| Secondary text | `#AEB7C4` | `#566170` |
| Small accent text and focus | `#F16647` | `#B63F2B` |

Primary buttons use coral `#F16647` with dark `#181A1D` text and icons;
hover uses `#FF795C`, press uses `#E45E40`, and unavailable controls use neutral colors.
Selection is flat, with a short accent marker and a separate two-pixel keyboard focus border. Borders reserve
space so receiving focus does not move the control. Green, amber and red describe
status alongside text, rather than identifying ordinary navigation sections.

The application loads local Inter Regular/Medium/SemiBold (400/500/600), including
Cyrillic, from embedded resources. If loading fails, Qt's sans-serif fallback is used.
The base text is 14 logical pixels, captions 12, page headings 24 and group headings 16.
Application rows retain their 52-pixel base height. Use `appearance::scaled` for dimensions
affected by the text-scale preference; larger fonts and stored pane widths must remain usable.
Preserve original application icon colors and use the existing 24×24 vector icon system,
with rounded 1.75-pixel strokes, for Fora.Deck controls.

The product mark is a geometric D with a displaced panel; the wordmark keeps `Fora` and
`Deck` in the same color and weight, with a coral dot. Ordinary titles and accessible
names use the exact text `Fora.Deck`. [Brand assets](../assets/README.md) document the
vector originals, raster exports and unchanged technical filenames. The public author
name is ForaSource; this does not rename the executable, profile, IPC or plugin identifiers.

## Interaction and feedback

- Keep keyboard focus distinguishable from hover and selection. A selected row
  should retain its appearance when it receives focus.
- Button hover changes the background without adding an outline. The selected search segment has a border;
  a separate focus outline appears when navigating buttons by keyboard, rather than after a mouse click.
- Preserve readable names and paths. Use wrapping or elision with access to the
  complete value; do not shrink individual long labels below the common scale.
- Keep loading, unavailable, empty and error states explicit. A filtered-out
  selection must not leave unrelated details visible.
- Use the common `NotificationBanner` for new in-window notifications. Its
  default duration is seven seconds, with a text action when needed, a close
  control and a time bar. Its surface is quiet, with an information icon, accent link
  and thin coral countdown. Longer intervals need a specific reason.
- Reserve dialogs for confirmation, input and details. Field errors should stay
  near the field and remain understandable without relying on color alone.
- Keep motion brief and tied to a state change. Both the application animation
  preference and supported system preferences must be respected.

The current overlay uses a 200 ms reveal and a separate 140 ms height transition.
These are implementation values, not the earlier mockup's timing targets. Text
and icons remain sharp while the surrounding surface changes.

## Material and responsive design goals

Quick search clips its tinted surface and edge highlights to its rounded outline. Only
the shadow extends into the transparent margins. Text and icons stay sharp. The setting
in [Appearance](usage.md#quick-search-and-keyboard-shortcuts) controls the effect.
The launcher blends the background in 16 bits per channel and uses a fixed dither pattern
when reducing it to 8 bits. The pattern stays still while typing. A translucent hover tint
keeps the background visible and leaves the keyboard selection unchanged.

The [theme](plugins.md#visual-customization) can override the popup palette for
`regions.quick_search`. This palette controls the glass tint, highlights and results.
Menus and tooltips keep their own surface settings.

On Windows the launcher samples the area behind the panel once, just before opening.
Windows scales the colors directly into a grid of at most 40 × 40 cells. The launcher
averages these colors again and interpolates them inside the panel. Repainting, typing
and resizing reuse the same colors. The grid stays in memory until the launcher closes.
Remote sessions, high contrast, reduced transparency or a failed read use the opaque
theme background. On X11 the launcher requests native blur if KWin advertises it.
Wayland and desktops without a supported effect use the opaque background.

Use a compact spacing rhythm, generally based on four and eight logical pixels.
Additional window width should primarily benefit content rather than inflate
padding. At smaller widths or larger text scales, allow forms to wrap or scroll
and keep actions reachable. Do not scale an entire window as an image.

When changing a screen, inspect long names and tags, empty and populated states,
keyboard focus, light/dark themes, disabled animations and increased text/display
scales. Material changes also need light, dark and detailed backgrounds. These
are acceptance goals for the affected change, not a record of checks already
performed.

## Earlier concepts

The original visual specification contains precise mockup sizes, a more elaborate
Liquid Glass material, possible narrow-window layouts and additional component
states. Those ideas remain design references, not automatically implemented
features. In particular, dedicated glass-density controls, an accessibility
contrast mode and every proposed responsive breakpoint must not be advertised
without checking the corresponding implementation.

Current behavior is documented in the [user guide](usage.md), and ownership in the
[architecture guide](architecture.md).
