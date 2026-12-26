# Updates

[Documentation index](README.md) · [Profile backups](profile.md)

## Upgrading to 1.0.0

1. [Back up your profile](profile.md#complete-backups) before replacing the application. A catalog JSON export
   transfers application entries only.
2. Open **Settings → Update**, select **Stable** and choose **Check for updates**. Once published, the final
   `1.0.0` release ranks above `1.0.0-rc.1`. You can upgrade directly from the release candidate.
3. Choose **Update now** if offered and confirm. Finish the Windows installation wizard.
   If you see **Open release**, choose the matching package and close Fora.Deck before replacing it.
4. For a portable ZIP, keep `data/` beside the new executable. If the AppImage filename changes, rename
   its adjacent directory to match, including the `.data` suffix. Check the [active profile](profile.md#storage-modes)
   after restarting.
5. If you use **Start at login** on Linux, keep the AppImage at the same path when possible.
   Moving or renaming it leaves the login entry pointing to the old path. All copies share one entry
   per user. To start this copy at login, open **Settings → General**, turn **Start at login** off and
   save. Reopen settings, turn it on and save again.

## Checking and choosing a channel

Fora.Deck checks this project's GitHub Releases at startup. A notification about a newer version links to **Settings → Update**.
You can also choose **Check for updates** there. Downloads and installations require confirmation.

The **Update channel** defaults to **Stable**, which considers published releases whose GitHub `prerelease` flag is false.
**Preview** also considers pre-releases. Versions use Semantic Versioning; downgrades are not offered.
Drafts and unsupported version tags are ignored. Switching channels cancels the current check/download and clears its available installer.

If GitHub limits API requests, Fora.Deck retries once without a token. **Stable** checks the project's
[latest release link](https://github.com/ForaSource/Fora.Deck/releases/latest).
**Preview** compares the versions in the [public feed of recent releases](https://github.com/ForaSource/Fora.Deck/releases.atom).
Updates found through these links open the release page after confirmation. The links do not include
the installer size and SHA-256 needed for an in-app installation. If both checks fail, try again later.

Results are cached for the current application session: 60 seconds without a token or 5 seconds with one, measured from completion.
Errors and cancellations use the same interval. Repeated clicks can show the cached result without another request;
reading the result does not extend its lifetime. Each channel and authentication identity has a separate cache entry.

## Installing an update

An installer-managed Windows x64 copy can download the matching MinGW or MSVC installer after confirmation.
Fora.Deck checks its size and GitHub-provided SHA-256 before opening the installation wizard in the existing installation directory and exiting.
The wizard completes the update and offers to reopen Fora.Deck. The existing profile remains in place.

Downloads can be cancelled. Closing settings cancels checks and downloads started there; the automatic startup check continues independently.

Portable copies, Linux installations, and releases without a matching installer and digest open the release in your browser after confirmation.
Follow the release notes for the appropriate ZIP, DEB, or AppImage. Keep the portable `data/` folder or AppImage's adjacent profile directory;
see [storage modes](profile.md#storage-modes). A complete profile backup is useful before upgrading.

If an older build shows only a release link, download its matching Fora.Deck installer from the release page.
On Windows, new installations default to `%LOCALAPPDATA%\Programs\Fora.Deck`. In-place upgrades reuse the registered
installation directory and update the standard shortcuts. When upgrading from XLibrary, the first launch migrates the [profile](profile.md#storage-modes).
Update any custom shortcuts or scripts to use `foradeck.exe` on Windows or `foradeck` on Linux.

## Optional GitHub token

Checks work without a token. You can optionally enter your own GitHub Personal Access Token in **Settings → Update**.
For this public repository, no additional repository permissions are needed.

**Save token** stores it in Windows Credential Manager or the Linux secret store (Secret Service/KWallet).
**Delete token** restores unauthenticated checks. These buttons act immediately, independently of the settings dialog's Save/Cancel buttons.
If the secret store is unavailable or locked, Fora.Deck reports an error and does not fall back to plaintext storage.

The token is sent only to `api.github.com`, including paginated release requests, and is not attached to installer downloads.
It is not written to `settings.ini`, catalog exports, or profile backups. Cache entries identify authentication contexts without storing the tokens themselves.
The saved credential belongs to the OS user and local profile path; enter it again after moving a portable profile.
