# People have been asking Microsoft for this for years

Windows has no setting that stops apps from stealing focus. This page collects the public requests I could find, so it is easy to see that the problem is real and old. If you know one that is missing, open an issue or a pull request with the link.

Last checked: December 2026.

## How old the problem is

| When | Windows | Source |
|---|---|---|
| Nov 2004 | XP | [Applications Stealing Focus on Windows XP](https://mycvs.org/2004/11/16/applications-stealing-focus-on-windows-xp) (blog) |
| Oct 2006 | not said | [Microsoft Windows and the Keyboard Focus](https://boards.straightdope.com/t/microsoft-windows-and-the-keyboard-focus/378057) (forum) |
| Dec 2007 | XP, Vista | [Please Don't Steal My Focus](https://blog.codinghorror.com/please-dont-steal-my-focus), Jeff Atwood: "Stealing focus from the user is never acceptable" |
| Feb 2008 | XP, Vista | [Is there any way to stop Windows from forcing me to new windows](https://forums.anandtech.com/threads/please-god-is-there-any-way-to-stop-windows-from-forcing-me-to-new-windows-please-god.143969/) (forum) |

What Microsoft says should happen: "An application cannot force a window to the foreground while the user is working with another window. Instead, Windows flashes the taskbar button of the window to notify the user" ([SetForegroundWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setforegroundwindow)). The rule has exceptions, and programs get through them: the requests below are about that.

These are the oldest sources I could find, not necessarily the first complaints.

## Microsoft's own repositories

| Where | Title | Opened | Status |
|---|---|---|---|
| [PowerToys #65](https://github.com/microsoft/PowerToys/issues/65) | Disable focus stealing | May 2019 | open, 66 comments |
| [PowerToys #11012](https://github.com/microsoft/PowerToys/issues/11012) | Prevent focus stealing | Apr 2021 | closed |
| [PowerToys #15916](https://github.com/microsoft/PowerToys/issues/15916) | Prevent other apps from stealing focus from the current app | Feb 2022 | closed |
| [PowerToys #29073](https://github.com/microsoft/PowerToys/issues/29073) | Prevent Stealing Focus (helpful for devs or Windows Terminal users) | Oct 2023 | closed |
| [PowerToys #36237](https://github.com/microsoft/PowerToys/issues/36237) | Feature To Prevent Apps From Stealing Focus | Dec 2024 | closed |
| [PowerToys #52514](https://github.com/microsoft/PowerToys/issues/52514) | Prevent stealing focus | Dec 2026 | closed |

The newer requests were all closed, and #65 has been open since 2019.

## Microsoft Q&A

- [How to Prevent Focus Stealing](https://learn.microsoft.com/en-us/answers/questions/2156085/how-to-prevent-focus-stealing) (Windows 10 and 11, February 2025)
- [Windows 11 Focus keeps getting pulled away from active window](https://learn.microsoft.com/en-us/answers/questions/1192278/windows-11-focus-keeps-getting-pulled-away-from-ac)

## Feedback Hub

Feedback Hub entries cannot be linked from the web reliably. In 2022 and 2023 many people reported File Explorer opening by itself and taking the focus; Microsoft fixed that one bug in [KB5033375](https://www.windowslatest.com/2023/12/16/windows-11-update-finally-one-year-old-file-explorer-bug-that-causes-it-to-open-automatically/) (December 2023). The general request is still open.

If you want to add your voice: open Feedback Hub (Win+F), search "focus", and upvote or file "Let me stop apps from stealing focus".

## The old workaround that no longer works

Windows used to respect `ForegroundLockTimeout` in the registry (and the TweakUI option built on it). On current Windows 11 it does not stop modern apps, which is why tools like this one exist. See the [Q&A thread above](https://learn.microsoft.com/en-us/answers/questions/2156085/how-to-prevent-focus-stealing).
