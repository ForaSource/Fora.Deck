# One-week opt-in pilot

**Question.** When people need the same set of apps, windows and a delayed step again, do they choose
Fora.Deck and spend less effort getting ready? This is a blank protocol for a five-person pilot.

Invite five volunteers who regularly prepare a desktop and have to wait for something to be ready.
Aim for one participant per [interactive environment](workspaces.md#interactive-matrix).
Record missing environments separately. Each person chooses a task, a visible sign of readiness
and an acceptable window area before the first run. Use the same candidate build for comparisons.

Use a separate test profile, disposable documents, a test client and a harmless test page. Keep
credentials, server addresses, titles, chats and personal catalogs private. Participation and sharing
are optional. Participants may stop at any time. Collect only the measurements they choose to share.
Do not enable telemetry, automatic login runs or paid model calls for this study.

## Daily tasks

| Day | What to try | What to note |
| --- | --- | --- |
| 1 | Time the usual manual task. Then ask “Can you prepare these three or four resources for reuse?” Let the participant explore without a walkthrough. | Setup time, first useful result, manual actions, errors and first hint. Record any help, including help after 15 minutes. |
| 2 | Run the same task from the main window with one app already open. | Reuse, unexpected duplicates, placement, wait and correction time. |
| 3 | Repeat from quick search with `@`, first with a cold test browser and then with it open. | Compare visible windows and confirmed addresses with the run report. Record any uncertainty. |
| 4 | Delay readiness, cancel, then try a failure. Recover just the affected part where supported. | Whether the dependent page was requested, whether the report explained the wait, and any corrections. |
| 5 | Reposition a window and try a controlled load spike. Compare [System activity](monitoring.md) and the usual system monitor on the same task. | Time to identify the consumer. Compare the run report with the participant's explanation and, if already available, an optional synthetic AI example. |
| 6–7 | Give no reminders to use Fora.Deck. Log voluntary repeats across the whole week, separately from assigned runs. | Whether the need recurred, what they chose, why, and any reason to disable an existing automatic rule. |

**Stop immediately** after an early dependent request, an unwanted launch, move or termination, lost work,
profile damage or a critical crash. Pause the affected trial, record the steps and outcome without private
data, and fix and retest before expanding the pilot.

## Copy these blank sheets

One row per participant. Use a code of their choice.

| Code | Build / package / commit | OS / session | Screens / scale | Task / ready sign | Setup seconds | First success seconds / help |
| --- | --- | --- | --- | --- | --- | --- |
| | | | | | | |

One row per opportunity. Mark the origin as manual, assigned, voluntary or no need. Count elapsed time
through the final correction. Include corrections in that time only once.

| Code / day | Origin / entry point | Starting state | Seconds / actions | Corrections / seconds | Duplicates | Acceptable placements / attempts | Outcome / incident |
| --- | --- | --- | --- | --- | --- | --- | --- |
| | | | | | | | |

## Read the results

- Count participants who reached a useful result unaided within 15 minutes. Target ≥4/5.
- Count participants choosing a voluntary repeat on at least three distinct days. Target ≥3/5.
  Report how many had fewer than three opportunities. Extend observation for infrequent tasks.
- Report successful placements over testable attempts on Windows and X11, split by environment.
  Target ≥80%. Record refusals. Mark unsupported placement as unavailable.
- List safety incidents individually. The target is zero. For comparable repeats, sum manual baseline
  seconds minus actual seconds, then subtract setup time once. Report remaining manual actions alongside
  the time balance. There is no agreed time threshold.

Revisit onboarding when people need help. If they succeed but repeatedly choose another approach,
ask which step still costs time or feels unreliable. Five observations cannot establish market demand.

## Short demonstration

Use a clean fixture. Show a manual connection and page opening. On a supported desktop show the actual
recording, the selected ready state, dependent page and saved rule. Repeat with a delayed connection.
Keep the wait, confirmations and final report visible. Show cancellation before readiness and verify the
page stays closed. Label simulated clients and manual confirmation explicitly. Keep the recording private
unless participants and the owner agree to share it.
