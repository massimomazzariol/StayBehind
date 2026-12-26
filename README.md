<p align="center">
  <img src="docs/logo.png" width="96" alt="StayBehind! icon">
</p>

<h1 align="center">StayBehind!</h1>

<p align="center">
  Windows that open by themselves stay behind and flash in the taskbar.<br>
  What you type always lands where you are typing.
</p>

<p align="center">
  <a href="#help-me-test-it"><img src="https://img.shields.io/badge/EXPERIMENTAL-testers_wanted-red?style=for-the-badge" alt="Experimental, testers wanted"></a>
  <a href="https://github.com/massimomazzariol/StayBehind/releases/latest/download/StayBehind.msi"><img src="https://img.shields.io/badge/DOWNLOAD-StayBehind.msi-2563EB?style=for-the-badge" alt="Download StayBehind.msi"></a>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/version-0.0.1%20(beta%20of%20the%20beta)-orange" alt="Version 0.0.1, beta of the beta">
  <img src="https://img.shields.io/badge/Windows%2011-x64-0078D4?logo=windows11&logoColor=white" alt="Windows 11 x64">
  <img src="https://img.shields.io/badge/C%2B%2B-Win32-00599C?logo=cplusplus&logoColor=white" alt="C++ Win32">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-blue" alt="License Apache-2.0"></a>
</p>

> [!CAUTION]
> **This software is still experimental: version 0.0.1 is the beta of the beta.**
> So far it has been tested mostly on one PC, mine, in normal everyday use. That is not enough. **I am looking for testers** who can try it in depth, on other PCs and in other ways than mine: see [Help me test it](#help-me-test-it).

| Without StayBehind! | With StayBehind! |
|---|---|
| <img src="docs/demo-without.gif" alt="Typing a mail while a chat window comes up by itself: it jumps in front and the rest of the sentence ends up in the chat reply"> | <img src="docs/demo-with.gif" alt="Same scene with StayBehind!: the chat window stays behind and flashes in the taskbar, the whole sentence ends up in the mail"> |

<sub>Recorded automatically in a clean Windows Sandbox ([sandbox/](sandbox/)): the typing is simulated, and the chat is a made-up window that pushes itself in front the way insistent programs do. Windows already keeps the polite ones behind.</sub>

---

How many times has this happened to you? You are typing, an app opens by itself, and Windows hands it the whole keyboard focus. Now you are typing into something that has nothing to do with what you were doing: an updater, a chat app, a UAC prompt, a "your download is ready" dialog. Half of your sentence lands in the wrong window, or Enter confirms something you did not even read.

Other systems solved this years ago. KDE has had "focus stealing prevention" in its window manager for a long time, GNOME shows a "window is ready" notice instead of switching, and on macOS an app that opens in the background does not take the keyboard from the app you are using (iOS is even stricter: only you decide what is in front). Windows has no setting for it.

**This is an old Windows problem, with more than twenty years of complaints:**

- **2004**, Windows XP: [Applications Stealing Focus on Windows XP](https://mycvs.org/2004/11/16/applications-stealing-focus-on-windows-xp).
- **2007**, Windows XP and Vista: Jeff Atwood (co-founder of Stack Overflow) writes [Please Don't Steal My Focus](https://blog.codinghorror.com/please-dont-steal-my-focus).
- **2019**: [PowerToys #65, Disable focus stealing](https://github.com/microsoft/PowerToys/issues/65), in Microsoft's own repository, still open.
- **2025**, Windows 10 and 11: [How to Prevent Focus Stealing](https://learn.microsoft.com/en-us/answers/questions/2156085/how-to-prevent-focus-stealing), on Microsoft Q&A.

Microsoft's own documentation says that "an application cannot force a window to the foreground while the user is working with another window" ([SetForegroundWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setforegroundwindow)). In practice it keeps happening. [All the sources are here](docs/microsoft-requests.md). I got tired of waiting, so I built it for myself.

> [!WARNING]
> **Before you install it: use it at your own risk.**
> - **Antivirus:** to do its job StayBehind! watches the keyboard and loads a small DLL into desktop apps. Keyloggers do the same things, so your antivirus may flag it. It has no network code: nothing leaves your PC. The source is all here and you can build it yourself.
> - **Games and anti-cheat:** StayBehind! turns itself off while a known game or anti-cheat runs and never touches games or launchers, but I cannot promise an anti-cheat will never flag it. If your game account matters to you, quit StayBehind! before you play. [How it works with games](#games-and-anti-cheat).
> - **Not signed yet:** Windows will say that the publisher is unknown, see [Why Windows warns you](#why-windows-warns-you).
> - **Bugs:** it hooks deep into how Windows hands out the focus, and your PC is not my PC. I am not responsible for banned accounts, lost work, or anything else that goes wrong.

|  | Without StayBehind! | With StayBehind! |
|---|---|---|
| A window you asked for (click, Start, Win+R, Alt+Tab, taskbar, shortcut) | comes to the front | comes to the front |
| A window that opens by itself | jumps in front and takes your keyboard | opens behind everything and flashes in the taskbar |
| The UAC prompt, while you type somewhere else | grabs your keys | stays visible on top, your keys stay in your window; click it to answer. StayBehind! never answers it for you |
| Your keys while a window tries to steal the focus | may go to the thief | go to the window you were typing in |

## Install

Windows 11, 64-bit. Windows 10 should work but I have not tested it.

1. Download [`StayBehind.msi`](https://github.com/massimomazzariol/StayBehind/releases/latest/download/StayBehind.msi) (or [build it](#build-it-yourself)). All the versions are in the [releases](https://github.com/massimomazzariol/StayBehind/releases).
2. Open `StayBehind.msi`. It asks for admin rights (StayBehind! runs a Windows service). Windows may warn you first: [here is why](#why-windows-warns-you).
3. Choose **Only for me** or **For everyone who uses this computer**, then Install.
4. A blue icon appears near the clock. That's it.

Either way StayBehind! works only in the session on screen: when you switch user, it stops in yours and starts in theirs (if they have it). Silent install: `msiexec /i StayBehind.msi /qn SCOPE=User` (or `SCOPE=All`); the icon then starts at the next sign-in. Installing a newer `StayBehind.msi` updates it and keeps your choice.

| Icon | Means |
|---|---|
| <img src="docs/icon-on.png" width="24" alt=""> blue | on |
| <img src="docs/icon-paused.png" width="24" alt=""> yellow | paused, by you or by a program from your pause list |
| <img src="docs/icon-off.png" width="24" alt=""> **red** | **off**: [a game or anti-cheat is running](#games-and-anti-cheat), or something went wrong. Point at the icon to read which one |

Quitting from the icon stops everything. To remove it: **Settings → Apps → Installed apps → StayBehind! → Uninstall**. Settings and logs stay in `C:\ProgramData\StayBehind`: delete that folder to remove them too.

### The window

Click the icon to open it (right click: a short menu to pause or quit).

<img src="docs/window.png" alt="The StayBehind! window, Log page: one line per event with time, program, what happened, window and why">

- **Log**: which window came to the front, which was kept behind, when and why. **Only who tried by itself** hides the ones you opened. It covers the last week and updates while you look at it.
- **Programs**: who tried to jump in front in the last week, how many times, and how often you then opened it yourself (within 30 seconds). Pick one to **always let it through**: from then on its windows come to the front as in plain Windows, and take the keyboard with them. If you nearly always open a program right after it tries (at least 3 times, 70% or more), StayBehind! suggests it. It only suggests: nothing changes until you click. **Pause while open** chooses programs that pause StayBehind! while they run.
- **Options**:
  - **Strict mode** (off by default): the programs you start yourself open behind too. See [Normal or strict](#normal-or-strict).
  - **Show who plays sound** (off by default): while it plays, the program gets a yellow line under its taskbar icon, as long as it is loud, and a light around the icon that pulses with the music. For a browser it shows the window, not the tab.
  - **Debug mode**: for when something is wrong. Turn it on, make the problem happen again, then open the log folder and send `agent.log`. It explains what StayBehind! was waiting on. It contains window titles, never what you type. Turn it off when you are done.

### Normal or strict

The two modes differ in one thing only: what happens to a program **you** have just started.

Example: you start a heavy program, a video editor, and it takes 20 seconds to open.

| | Normal (default) | Strict |
|---|---|---|
| You wait without touching anything | it opens in front | it opens behind and flashes |
| Meanwhile you go back to writing an email | it opens behind and flashes | it opens behind and flashes |
| You click it in the taskbar | it comes to the front | it comes to the front |
| Another program opens by itself | it opens behind and flashes | it opens behind and flashes |

**Normal** is for nearly everybody: what you asked for arrives, unless you have moved on. **Strict** is for those who want nothing new in front without a click, not even what they started. In strict mode the admin prompt of a program you start also waits for your click before it takes the keyboard. In both modes a program on your "always let it through" list comes to the front.

In `config.ini` it is `policy=normal` or `policy=strict`.

The other settings live in `C:\ProgramData\StayBehind\config.ini` (editable as admin): the lists of games, anti-cheat drivers, game launchers and VM / remote desktop programs.

### Games and anti-cheat

<img src="docs/icon-off.png" width="48" align="left" alt="Red StayBehind! icon">

**When a game or an anti-cheat it knows starts, StayBehind! turns itself off and the icon becomes red.** When you close the game it comes back on by itself and the icon is blue again. You don't have to do anything.

<br clear="left">

**Why.** To keep windows behind, StayBehind! watches the keyboard and the mouse and loads a small DLL into other programs. Some cheats do the same things. An anti-cheat cannot know that the intentions are different, and the one who risks the ban is you. So there is no "light" mode for games: it goes off.

**How it notices a game.** It looks at two things every time a program starts or closes, and every 3 seconds anyway:

| It looks for | Known today |
|---|---|
| a running game or anti-cheat program | Call of Duty (`cod.exe`, `BlackOpsColdWar.exe`), Easy Anti-Cheat, BattlEye, FACEIT |
| an anti-cheat driver loaded in Windows, which also reveals games that are not on the list | Ricochet, Easy Anti-Cheat, BattlEye, Riot Vanguard, FACEIT, EA anti-cheat |

**What it does to stay out of the way:**

- While the game is open the part that watches the keyboard and uses the DLL is closed, not just paused. Only the icon and the small service that waits for the end of the game stay on. In the normal programs that were already open the DLL can stay in memory, doing nothing, until you close them. **Show who plays sound** rests too.
- The DLL never goes into the games on the list, into game launchers (Steam, Battle.net, Epic, EA, Ubisoft), or into what they start, even if the game is not on the list.
- If the detection itself stops working, StayBehind! stays off: better red for no reason than on next to a game it cannot see.
- It has no driver, and it does not hide from anti-cheats in any way.

**What it cannot do:**

- A game that is not on the list and has no known anti-cheat driver does not turn it off. You can add its `.exe` to `games=` in `C:\ProgramData\StayBehind\config.ini` (as admin), and [tell me its name](../../issues/new) so I can add it for everybody.
- Between the start of the game and the red icon there is a short moment in which StayBehind! is still on.
- Riot Vanguard normally starts together with Windows, not with the game. As long as its driver is loaded the icon stays red and StayBehind! stays off.
- I have checked it for real, many times, with Call of Duty: Black Ops Cold War only. The other names are on the list but I have not tried them.

No anti-cheat maker has approved StayBehind!, so I cannot promise you anything. **If your account matters to you, quit StayBehind! from the icon before you open the game.**

### Why Windows warns you

`StayBehind.msi` has no digital signature yet. That is why:

- Windows may show **"Windows protected your PC"** when you open it (**More info → Run anyway** goes on), and the admin prompt says **Unknown publisher**.
- If Smart App Control is on, Windows 11 may block it, with no way to go on.

A signature needs a certificate that costs money every year. There are free ones for open source projects, but they ask for a project that is already published and has some history, so this comes later. Even with a signature the first warning can stay for weeks, until enough people have installed it.

Until then, download it only from the releases of this repository, or [build it yourself](#build-it-yourself). If you do not feel safe opening it, don't: that is a good habit.

## How it works, short version

- A small Windows service starts the StayBehind! agent in your session and stops it while a game is running.
- The agent watches clicks and key presses, so it knows which window you asked for.
- In normal desktop apps, a tiny DLL asks the agent before a window is activated. Windows supports this officially (a per-thread `WH_CBT` hook). If the answer is "the user did not ask for this", the window opens at the bottom and flashes. In my tests that meant zero visible frames of the window on top.
- Where the DLL cannot go (system processes, games, sandboxed apps), the agent gives the focus back right away and holds your keys for the few milliseconds in between, then delivers them to your window.

Everything is documented in [ARCHITECTURE.md](ARCHITECTURE.md). The experiments behind each decision, including the ones that failed, are in [lab/FINDINGS.md](lab/FINDINGS.md).

## Build it yourself

Visual Studio 2026 with the C++ desktop workload. Open `StayBehind.slnx` and build **Release | x64**, or from a Developer PowerShell:

```
msbuild StayBehind.slnx -restore -p:Configuration=Release -p:Platform=x64
```

This builds every part (including the 32-bit hook for 32-bit apps) into `build\bin` and the installer into `build\StayBehind.msi`. The installer uses [WiX Toolset](https://wixtoolset.org/) 5, downloaded from NuGet on the first build.

## Help me test it

I use StayBehind! every day, but only the way I use my PC. I need people who try to break it. Every report helps, including "it worked fine on my PC" with your Windows version.

Most useful to try:

- **Windows 10**, never tested, and Windows 11 on hardware different from mine;
- more than one monitor, display scaling other than 100%, laptops that sleep and wake up;
- [strict mode](#normal-or-strict) for a whole day;
- the programs you really work with: do the windows you open always come to the front? Does anything still jump in front by itself?
- setups, updates and admin prompts that appear while you type.

Do not test it with an online game whose account matters to you.

If something goes wrong, please [open an issue](../../issues/new) with:

- what you did, step by step, so I can reproduce it;
- what you expected and what happened;
- the lines from `C:\ProgramData\StayBehind\logs\agent.log` around that moment. The log contains window titles: remove anything private before posting.

Code, tests, translations, and ideas are welcome too. If you want to change something big, open an issue first so we can talk about it.

## Dear Microsoft

I would be very happy to delete this project. A native "don't let apps steal my focus" switch in Windows would do all of this better, with no DLL and no antivirus warnings. If you work on Windows and read this: [PowerToys #65](https://github.com/microsoft/PowerToys/issues/65) has been open since 2019.

## Other tools

If StayBehind! is not for you, these solve the same problem in different ways: [Staypaw](https://github.com/hazeliscoding/staypaw), [Stay Focused](https://blade.sk/stay-focused/), [NoFocusSteal](https://github.com/BoazCohenJ/NoFocusSteal) (no DLL; gives the focus back after the fact), and a focus-stealing mod for [Windhawk](https://windhawk.net/).

### StayBehind! and Staypaw

[Staypaw](https://github.com/hazeliscoding/staypaw) came out before StayBehind!, is open source too, and makes the opposite choice: it never puts code into other programs, so it acts after the focus has been taken.

| | StayBehind! 0.0.1 | Staypaw 1.3.0 |
|---|---|---|
| When it acts | before, in normal desktop apps: the window opens already behind. Elsewhere right after | right after: it gives the focus back to your window |
| A window opens by itself while you are not typing | stays behind | comes to the front and is written in the log, unless you were in the one app you chose to protect or a coding agent opened it |
| Keys typed during the steal | held, then delivered to your window | held, then delivered to your window; dropped if it is a game |
| Loads a DLL into other programs | yes | **no** |
| Admin rights | needed: it has a Windows service | **not needed** |
| Programs running as admin | covered | not covered: it cannot take the focus back from them |
| The UAC prompt while you type | does not get the keyboard until you click it | treated as part of Windows: it can take the keyboard |
| While you play | turns itself off | **stays on**: it can protect the game, and never sends keys to it |
| Windows opened by coding agents | same rule as everything else, no list of names | a rule of its own for Claude, Codex and Playwright |
| Digital signature, automatic updates | not yet | **yes** |
| Network | none | only to look for updates, can be turned off |

**Choose Staypaw** if you want something signed and simple to install, if you cannot have admin rights, or if you want protection while you play. **Choose StayBehind!** if you don't want to see the window jump in front at all, even when you are not typing, or if you work with admin programs and UAC prompts.

<sub>From reading Staypaw's source code and README on 27 December 2026 (commit `b67d1d1`), not from testing the two side by side. If something is wrong or has changed, [tell me](../../issues/new) and I will fix it.</sub>

## License

[Apache-2.0](LICENSE). See [NOTICE](NOTICE).
