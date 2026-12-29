# Record a workspace that waits for a connection

Use **Workspaces → Record actions** to wait for a connection before opening an app,
file or link. For example, open an editor right away and wait until you’re connected
to open a group of browser tabs. The rule runs on your computer, even with AI turned off.

## Record a client action

1. Pick the app you use to connect from the library or use **Add file to library…**.
   For an existing [workspace](workspaces.md), choose **Record actions** in its editor.
   Keep the app enabled. The recorder turns on window reuse for the selected app.
2. Check the app name and choose **Start recording**. Keep just one window of that app
   visible. **Open application now** launches it if you need it. You can pause, resume
   or cancel. Cancelling discards the recording and leaves open apps running.
3. On a Windows desktop, follow the three prompts. Each time, keep the pointer over the
   chosen item until the four-second countdown ends.
   - **1. Choose button** — point at the app’s connect button without clicking it.
   - **2. Before connecting** — point at the text showing you’re offline.
   - Click the connect button in the app. Once connected, choose **3. After connecting**
     and point at the same text again. If you already know the exact words, you can
     enter them under **More options** instead of picking them in step 3.
4. Choose what to open next and select **Add to list**. Apps, files, folders, links and
   [browser sets](workspaces.md#browser-set-import) go into the draft without opening.
   Check every item that should wait. **More options** lets you change how long to wait
   (1 to 600 seconds) and remember the window position when supported.
5. Choose **Finish recording** and review the ordered steps. Use the workspace editor to
   change a launch profile, edit a layout, remove a resource or move it. Keep the client
   before its dependent resources. **Edit recorded actions** lets you change the check.
6. **Run once** tests the draft with real apps and links. The confirmation shows the
   action and what will open. It uses file names and website names to keep the list short.
   Expand **Show Details** for full file paths, web addresses and launch
   options before confirming. Use harmless test links first. **Save workspace** stores your changes.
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

Choose **I will confirm the connection each time** to skip the button and text selection.
Use this if Fora.Deck can’t find the right button or the text doesn’t identify the
connection you need. On Linux, both X11 and Wayland use manual confirmation. Connect in
the app yourself, then choose **I’m connected**. This applies to the current run only.
If you decline or the wait expires, checked items stay closed. In manual mode, you’re
responsible for checking that the connection is still active.
**Cancel run** cancels pending work and leaves open windows alone.

## Run at login

Enable **Settings → General → Start at login** first. Then select a saved workspace,
choose **Run at login**, inspect the targets in the confirmation and approve automatic
runs. Only one workspace can be selected. To revoke it, choose **Stop running at login**.

The trigger is the initial background start of Fora.Deck. It records an attempt for the
login session before starting, so another background invocation cannot silently retry it.
If the operating system provides a boot identifier without a session identifier, the
attempt is limited to once per boot. If several windows match the client, Fora.Deck skips it
and blocks its dependent resources. Manual checks still require your confirmation.
Review and approve again after changing the workspace or its launch configuration.
Upgrading a profile never enables a new workspace to run at login.

Complete [profile backups](profile.md) include recorded selectors, labels and dependencies.
Approval to repeat at login is local to the current profile and computer and is excluded
from backup. Deleting the client card leaves a missing workspace resource for repair.
Dependent requests remain blocked until the client is available and the check succeeds.
