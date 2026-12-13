# Fora.Deck security policy

## Report a vulnerability privately

Use GitHub’s [Report a vulnerability](https://github.com/ForaSource/Fora.Deck/security/advisories/new)
form for Fora.Deck. You can also reach it from the repository’s [Security tab](https://github.com/ForaSource/Fora.Deck/security).
Keep details in the private report while maintainers investigate. Avoid public issues, pull requests and public file uploads.

Include enough information to reproduce the problem with disposable data.

- Identify the affected version or commit, operating system, installation type and any relevant plugin versions.
- Describe what an attacker would need, what action a user would take and what data or behavior is affected.
- Give minimal reproduction steps, the expected result and the observed result. Mention any workaround you have verified.
- Remove credentials, tokens, private URLs and identifying paths. Use a small synthetic example in place of a real
  profile, backup or browser session.

Use the private thread to answer follow-up questions and coordinate disclosure. If you accidentally shared a
credential, revoke it at its provider. Removing a local copy does not revoke the credential.

## Versions to report

Check the [published releases](https://github.com/ForaSource/Fora.Deck/releases) for a newer stable build.
If safe to do so, check whether it is affected. Reports about older versions, preview builds and the current
source tree are also useful. Identify the exact build even if you cannot test another version.

## What to report

Examples include a JavaScript plugin accessing data without permission, an update proceeding after a failed
integrity check, or a crafted import launching an application without confirmation.
For ordinary crashes and usability problems without security impact, follow the [contribution guide](CONTRIBUTING.md).

## Protect your installation

- Review [plugin permissions](docs/plugins.md#activation-and-permissions) before enabling a package.
  Native C++ plugins run inside Fora.Deck with your account’s access. Market labels and ABI checks cannot
  establish that a plugin is safe. Use [safe mode](docs/plugins.md#safe-mode) to start without user plugins.
- Treat [profile backups](docs/profile.md#complete-backups) as private. They can contain paths, launch arguments
  and usage history. Restore backups only from sources you trust.
- Get packages from the project’s release page or use the [built-in update flow](docs/updates.md).
  An [update token](docs/updates.md#optional-github-token) is optional. Never include it in a report.
