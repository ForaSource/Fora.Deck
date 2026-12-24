# Record a workspace that waits for a connection

Use **Workspaces → Record actions** to open a client and wait before opening another
resource. For example, a browser set can wait for a particular connection while an editor
opens independently. The rule runs locally, including when AI is disabled.

## Record a client action

1. Pick a client from the library or use **Add file to library…**. To add a check to an
   existing [workspace](workspaces.md), open its editor and choose **Record actions**.
   The recorder can use an enabled client with window reuse. Keep a single client window
   visible and choose the correct connection inside it.
2. Review the selected client and choose **Start recording**. **Open client now** requests a
   real launch. Use it only if needed. You can pause, resume or cancel. Cancelling discards
   this recording and leaves any opened applications running.
3. On an interactive Windows desktop, choose **Pick button** and point at the client's
   connection button for four seconds. Use **Pick disconnected text** on the status label
   before connecting. Connect in the client, then use **Pick ready text** on that same
   label, or enter its exact ready value. Select **Save the selected window position** to
   reuse the captured layout when supported.
4. Choose how long to wait, between 1 and 600 seconds. Select **Add for replay** for
   applications, files, folders, web links and [browser sets](workspaces.md#browser-set-import).
   They are added to the draft without being opened. Check the resources that must wait.
5. Choose **Finish recording** and review the ordered steps. Use the workspace editor to
   change a launch profile, edit a layout, remove a resource or move it. Keep the client
   before its dependent resources. **Edit recorded actions** lets you change the check.
6. **Run once** tests the draft with real applications and links. Review the proposed
   action and use harmless test links first. **Save workspace** stores your changes.
   Run a saved workspace from the list or by typing its name after `@` in quick search.

Recording is explicit. Only the controls you select in the chosen client and the resources
you add become steps. Fora.Deck does not record a desktop-wide stream of clicks, keystrokes
or screenshots. Keep private text and security codes out of labels and URLs. Enter credentials
and one-time codes in the client itself.

## What can open

Each workspace supports one client check. Move independent resources ahead of the client
if they should open before the wait. Later unchecked resources follow the normal order,
including after a failed check. A checked browser set waits as a unit. If starting a browser
restores tabs, make every launch of that profile dependent, including ordinary links that
would start it. The rule governs requests made by Fora.Deck. Other programs and already
running browsers can make network requests independently.

Windows uses [UI Automation](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-howto-find-ui-elements)
to locate an accessible button and status text in the verified client window. The selected
control, its parent and the window must match. Replay uses the button's
[Invoke pattern](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationclient/nf-uiautomationclient-iuiautomationinvokepattern-invoke).
Screen coordinates are used only while picking. If the status already matches, the button
is left alone. Otherwise Fora.Deck can invoke it once, only from the recorded disconnected
state. The client must then show the ready text. Each dependent request checks the status
again. A title, a visible window, a delay or a running process cannot establish connectivity.

Choose **I will confirm readiness on each run** if controls are ambiguous or inaccessible,
the client uses a different language or version, or the indicator cannot identify the
specific connection. On Linux, both X11 and Wayland use manual confirmation. In this mode,
verify the connection yourself. **Ready now** permits dependent requests for the current
run only. A timeout, refusal or lost automatic signal keeps dependent steps closed.
**Cancel run** cancels pending work and leaves open windows alone.

## Run at login

Enable **Settings → General → Start at login** first. Then select a saved workspace,
choose **Run at login**, inspect the targets in the confirmation and approve automatic
runs. Only one workspace can be selected. To revoke it, choose **Stop running at login**.

The trigger is the initial background start of Fora.Deck. It records an attempt for the
login session before starting, so another background invocation cannot silently retry it.
If the operating system provides a boot identifier without a session identifier, the
attempt is limited to once per boot. Ambiguous windows and manual checks still need you.
Review and approve again after changing the workspace or its launch configuration.
Existing scenarios and workspaces acquire no new automatic behavior on upgrade.

Complete [profile backups](profile.md) include recorded selectors, labels and dependencies.
Approval to repeat at login is local to the current profile and computer and is excluded
from backup. Deleting the client card leaves a missing workspace resource for repair.
Dependent requests remain blocked until the client is available and the check succeeds.
