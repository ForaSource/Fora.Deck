# AI and connected MCP

Fora.Deck can answer a question about a run, propose changes to selected applications, or accept commands
from a local MCP client. All three are optional. [Workspaces](usage.md#workspaces),
[recording and playback](automation.md) and [system activity](monitoring.md) work without a key or a client.

## Choose access first

1. In **Library**, click the sparkle icon beside the favorites star, or choose **Artificial intelligence**
   from the tray menu. Both open the same window. Turn on **Enable AI**.
2. Choose **Ask OpenAI or Claude from Fora.Deck**, **Connect an assistant from another app**, or both.
   Each connection has its own access menu. Choose **Explain launches and system activity** to get help
   with a run, or **View apps and manage tags** to organize your library.
3. Keep **Confirm each change** to review suggestions first. For finer control, open **Choose individual
   permissions**. Type to filter the list. Use the arrow keys to select a column and Space to toggle a permission.
4. For cloud access, first select a provider and model. Choose **Apply AI settings** to save changes
   without closing the window. Key management and turning off AI take effect immediately.

A denied permission takes precedence over automatic approval. The global rule applies to MCP, including unknown
models. A client-supplied name cannot establish model identity. A direct connection can override the default for
one provider and model on the **Provider** tab. Changing the model selects its own saved rule, if any.

Automatic approval applies to ordinary permitted changes. Removing records, setting launch targets, supplying
one-time arguments, changing a shortcut, installing or enabling a plugin and other sensitive operations still
require local review. A recorded action, native plugin or force quit retains its own confirmation. Expand **Details** to review
arguments and links carefully. The target application decides how to interpret them.

Turning off AI closes the local link and cancels outstanding requests where possible. Already transmitted data,
committed edits and external launches cannot be recalled. **Activity** retains the last 100 operation summaries
for this session. **Show what was sent** reveals the latest direct request without the authentication header. Avoid putting
private information into names, tags, arguments, URLs or the prompt. Automatic detection of secret-like strings
cannot recognize every secret. Safe mode disables connected access. Review access again after
[profile recovery](profile.md#restoring-a-profile).

## Connect a local MCP client

Use a client that starts a local [stdio server](https://modelcontextprotocol.io/specification/2026-07-28/basic/transports).
Fora.Deck must already be running with the desired profile. On the **Connection** tab, choose
**Copy connection settings** and paste the configuration into your assistant's MCP settings. Keep the
configuration private. It contains a local path. For manual setup, choose **Show launch options**, set the command
to the absolute path of this build and pass the three arguments separately. Replace both placeholders below.

~~~json
{
  "mcpServers": {
    "foradeck": {
      "command": "<absolute path to the Fora.Deck executable>",
      "args": ["--mcp", "--connect", "<32 lowercase hexadecimal characters from the Connection tab>"]
    }
  }
}
~~~

Approve the client in Fora.Deck only if you just started it. The prompt expires after 40 seconds. The client
may send any information it receives to a third party. One client at a time can pair with the local endpoint.
**Disconnect client** closes the session. Reconnect with the current address after a restart or change to AI
preferences. The address identifies this running instance and grants no permissions by itself. The process opens
no network listener and never opens a second catalog database.

The original [plugin tools and resources](plugins.md#local-mcp-server) remain available using `--mcp` alone.
That configuration does not request desktop access. The live connection adds the permitted tools to `tools/list`.
The server uses the same protocol versions, frame limits and resource allowlist as the isolated server.

### Try a controlled change

Run a workspace first and call `foradeck_get_run_report` with `{}`. Follow the returned `run_id` as a string.
The report separates command acceptance, window detection, placement, tab evidence and readiness. It excludes
names and paths. Compare the [report fields](workspaces.md#capture-and-execution) with **Last run**.

For a longer test, enable just the required access for each step. Each block below is a tool's arguments.
Use an actual executable that you trust, a test folder and the **returned ID** in place of `42`.

1. Call `foradeck_add_app` and review the full target in Fora.Deck.

   ~~~json
   {"requestId":"editor-1","draft":{"name":"Editor","path":"C:/Tools/Editor.exe"}}
   ~~~

2. After an `applied` response, use `foradeck_assign_tags`. The selection is updated in one transaction.

   ~~~json
   {"requestId":"tag-1","ids":["42"],"tags":["Development"]}
   ~~~

3. Call `foradeck_launch` with a one-time argument array. An empty array clears the saved arguments for this
   invocation. Omitting the field uses the saved command. On Windows the override requires an EXE. Steam IDs,
   packaged app IDs and system URIs do not support it.

   ~~~json
   {"requestId":"launch-1","id":"42","arguments":["C:/Test projects/Example"]}
   ~~~

4. Check for `accepted`. A null `ready` means readiness was not verified. Use `foradeck_get_app` with
   `{"id":"42","fields":["tags","arguments"]}` and the corresponding grants to verify the saved card.
   A failed launch leaves the earlier edits intact.

Each mutation requires a unique `requestId` of 1–96 ASCII letters, digits, dots, underscores or hyphens.
For `pending`, call `foradeck_request_status` with the same `requestId`, or request
`foradeck_cancel_request` while a decision is outstanding. Repeat an uncertain request only with the
**same ID and identical arguments** in the same running session. An ID with a different payload is rejected.
The in-memory ledger holds up to 512 mutation receipts until AI preferences are reapplied or the app exits.
After reconnecting to a new session, check the actual target before requesting another launch. A timeout,
revocation or disconnect can leave the outcome unknown. A launch is never automatically retried.

## Use a cloud provider directly

1. Get a personal API key and check which models your account can use with
   [OpenAI](https://developers.openai.com/api/docs/quickstart) or
   [Anthropic](https://platform.claude.com/docs/en/api/overview).
2. In **Provider**, choose an available model or use **Enter another model…** for the exact name from
   the [OpenAI](https://developers.openai.com/api/docs/models) or [Claude](https://platform.claude.com/docs/en/models/overview)
   model catalog. Access depends on your provider account. Choose an approval rule for that model.
   Enter the key into the password field and select **Save or replace key**. Use **Delete key** to remove it.
   The operating system credential store must be available and unlocked. Keys are separated by provider
   and profile path. There is no plaintext fallback, export through MCP or fallback to another account.
3. Apply the preferences. **Test connection** sends a small check to the chosen model and can incur a charge.
   Check the result in the AI window. It remains on **Provider** after the notification disappears.
4. In **Ask**, choose a request type, review the selected applications and send the request. **Only my question**
   includes no catalog data. **Suggest tags** sends selected IDs and names, plus tags if granted.
   **Explain the last workspace run** sends a completed, label-free report. **Explain current system usage**
   sends aggregate measurements. Open **Running** first if measurements are unavailable.
5. For **Propose actions**, describe one task, such as creating a workspace
   with a manual readiness check on the first application. The selected entries provide ID and name context.
   Permitted proposals can add an app, tag, filter or workspace, edit a selected card, assign tags or
   request a launch. Review the local result below the model's answer.

To work with existing applications, select them in **Library** before opening the AI window. For example,
choose **View apps and manage tags** under **Access**, apply the preferences, then choose **Suggest tags
for selected applications** under **Ask**. Use **Show list** to check the names. **Send request**
includes the entire selection in one request. A larger selection can cost more. The provider may reject
input that exceeds the model's context window or truncate its answer. Fora.Deck does not automatically
split the selection or retry the request.

The window shows when Fora.Deck is reading the key, connecting or waiting for the provider. If preparation
fails, the message explains why nothing was sent. After sending, use **Cancel request** to stop waiting.
You can read the result in **Answer and changes** after the notification disappears. Answers display
Markdown tables, block quotes, bold and italic text. Code appears as plain text. Links are inactive
and images are not loaded. Fora.Deck appends the local outcome of each action as plain text.

The provider adapters accept [OpenAI Responses function calls](https://developers.openai.com/api/docs/guides/function-calling)
or [Claude Messages tool calls](https://platform.claude.com/docs/en/agents-and-tools/tool-use/overview).
Free text stays text. Fora.Deck validates the offered operations, parameters, selection and current permissions
before use. It processes at most five actions in order. A failure or refusal stops subsequent proposals.
There is one request per analysis, with no tool-result resubmission or automatic retry. A model without
tool support may answer in text only or reject the request. Review **Activity** for the actual input.

### Optional events and cost

Automatic requests start disabled. Choose events individually on **Automatic help** and grant the necessary data in
the cloud column. Events are explanation-only.

| Event | Information sent | When it can fire |
| --- | --- | --- |
| Failed or partial workspace run | Sanitized report | Once after final checks for the run |
| Sustained CPU usage | Aggregate measurements | At least 85% for 20 seconds, once until CPU falls below 75% |
| New applications | Names and IDs of all newly added applications | Once after a scan has added entries |

A one-minute cooldown applies across automatic events. Busy or ineligible events are skipped. The default daily
limit is 20 attempted requests for this profile, including tests and manual requests. The configurable range
is 1–500. Charges depend on the provider and model. The counter resets on a new local date.
Running a saved workspace locally requires no model call.

## Command reference

Prefix each name below with `foradeck_`. The active client receives input schemas for its grants.
Numeric IDs are decimal strings, tag IDs are names, and file and window IDs are opaque and local to the session.
List operations support a bounded page. Catalog lists use `limit` and `cursor` with the returned `nextCursor`.
Other paged lists use `offset` and `limit`. Use `fields` to explicitly request permitted details such as
`path`, `tags`, `arguments`, `items` or `steps`. Unrequested sensitive fields are omitted.

| Desktop task and owner | Live commands | Access and result |
| --- | --- | --- |
| Library cards, aliases and favorites · PluginCatalog / Manager | `list_apps`, `get_app`, `add_app`, `edit_app`, `remove_app`, `undo_removal` | Read, add, edit, remove and undo are separate. Target changes also require launch-target access. Removal shows affected links, leaves files installed and uses the normal [session undo](catalog.md#bulk-editing-and-removal). |
| Tags and bulk editing · Manager | `list_tags`, `get_tag`, `add_tag`, `edit_tag`, `remove_tag`, `assign_tags` | Tag rights apply independently of path and argument access. Assignments are additive. |
| Saved filters · PluginCatalog / DesktopService | `list_filters`, `get_filter`, `add_filter`, `edit_filter`, `remove_filter`, `apply_filter` | Filter read, edit and removal permissions. Applying also needs navigation access. |
| Discovery and health · DesktopService | `discover`, `discovery_status`, `cancel_discovery`, `refresh_availability` | Scan access. Review candidates in the app. Paths require separate access. An assisted scan adds new entries without cleaning up or changing existing ones. Cancel before the changes are saved. |
| Launch, shortcuts and folders · Manager / Application | `launch`, `list_launch_profiles`, `open_folder`, `get_shortcut`, `set_shortcut` | Separate launch, one-time arguments, profiles, folder and shortcut rights. Use `kind` of `app` or `scenario` and a portable key sequence. Platform registration can fail. |
| Workspaces · WorkspaceCoordinator | `list_workspaces`, `get_workspace`, `add_workspace`, `edit_workspace`, `remove_workspace`, `check_workspace`, `run_workspace`, `cancel_workspace`, `recheck_tabs`, `login_workspace` | Resource edits also require automation editing. Execution checks each resource type and skips ambiguous window matches. An optional `itemId` limits a retry to an eligible step. Login and native actions require additional grants. |
| Scenarios · DesktopService | `list_scenarios`, `get_scenario`, `add_scenario`, `edit_scenario`, `remove_scenario`, `run_scenario`, `cancel_scenario`, `scenario_status` | Separate read, edit, removal, run and reporting rights. Launch permission is required to start a scenario. |
| Reports · WorkspaceCoordinator | `get_run_report`, `list_run_reports` | Read reports. Includes up to ten recent completed runs while reporting access is enabled. Reapplying AI settings clears the list. |
| My files · FileManager | `list_files`, `save_file`, `edit_file`, `remove_file`, `open_file`, `open_url` | Saved entries support favorites and tags. Removing an entry leaves the file on disk. Opening documents and HTTP(S) links requires review. |
| System activity · SystemMonitor | `get_system_usage`, `get_running_apps`, `get_usage_history`, `activate_window`, `close_window`, `terminate_window` | Grant usage, names, history, titles and each action separately. Request `windows:true` and wait for `windows_ready`. Use a live `window_id` as `windowId`. [Platform restrictions](monitoring.md) apply. |
| Preferences and navigation · SettingsView / MainWindow | `get_settings`, `set_settings`, `show` | Navigation and preference access are separate. Supported values include `theme`, `pluginTheme`, `overlayRows`, `relaunch`, `cpu`, `memory` and `historyMinutes`. Plugin themes require plugin management. |
| Plugin manager · PluginManager / PluginMarket | `list_plugins`, `set_plugin`, `list_market`, `refresh_market`, `install_plugin`, `uninstall_plugin` | Installed plugin access and separate management permission. Review market actions locally. New installations start disabled. Native code still needs trust and a restart. See [plugin authoring tools](plugins.md#local-mcp-server). |

### Operations that stay local

The GUI owns window picking, recording selectors, confirming readiness, approving trust and changing permissions.
A client can request a supported operation or show a section. It cannot grant itself access, read the key store,
write to the clipboard, bypass the file picker for a profile replacement, force an update, or use a general shell.
Choose import/export paths, review discovery candidates, edit indexing roots, manage credentials, approve plugin
permissions and perform reset, recovery or restart directly in Fora.Deck. Settings outside the allowlist remain
available through their normal controls.

### Workspace draft example

Use an existing client ID in place of `42`. Review the draft, run the workspace, then explicitly confirm readiness
in the desktop dialog. Use **Record actions** in the GUI to capture a real control instead of guessing its identity.

~~~json
{
  "requestId": "client-workspace-1",
  "draft": {
    "name": "Morning",
    "items": [
      {"kind":"application","applicationId":"42","condition":{"mode":"manual","timeout_seconds":60}},
      {"kind":"url","target":"https://example.org/","requiresReady":true}
    ]
  }
}
~~~

Use `foradeck_add_workspace` for creation. For edits, supply `id` and a `patch` object. A supplied `items` or
`steps` array replaces the ordered list. Include existing item IDs when retaining workspace resources. Review
the complete before/after comparison, especially if sensitive fields were hidden from the client.
