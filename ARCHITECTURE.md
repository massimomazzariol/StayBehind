# StayBehind!: architecture

Goal: no window, the UAC prompt included, takes the focus unless the user asked for it. The window still opens normally, but it stays behind and flashes in the taskbar (the native Windows signal).

Every choice below points to the lab finding that justifies it ([lab/FINDINGS.md](lab/FINDINGS.md), F1–F31).

## Design decisions

| Topic | Choice |
|---|---|
| Settings | the icon's window + `config.ini` |
| Games / anti-cheat | **fully off** while an exe from the list is running **or** an anti-cheat driver is loaded (`anticheat_drivers`). No reduced "safe" mode: nothing of StayBehind! runs next to a game |
| Pause list | window, "Pause while open": while a chosen program runs (`pause_apps`, full exe paths) StayBehind! is **paused, not off**: the agent stays up, so the icon can still edit the list. The service writes `paused_by` in `state.ini`; the pipe carries only a process id or a list position, never a path |
| Install / update | `StayBehind.msi` (per-machine). Apps keep a hook DLL mapped after the unhook, so the agent loads the hooks from a copy per build in `Program Files\StayBehind\run\<date>\`: the installed files are never in use and an update needs no reboot; old copies go once no app holds them |
| Icon | blue = active · red = off (game / anti-cheat, or an error) · yellow = paused. The tray watches `state.ini` (written by the service) and `config.ini`, event-driven |
| Default policy | `normal` (alternative: `strict`, F22) |

## Processes

```
 StayBehindSvc.exe    Windows service, LocalSystem, session 0, automatic start
   │  • starts the agent in the active console session with a SYSTEM token (needed for UAC, F4/F5)
   │  • restarts it if it ends; stops it on session change / logoff, and when the tray icon is closed
   │  • watches processes starting and ending (WMI Win32_ProcessStartTrace/StopTrace, event-driven):
   │    listed game or anti-cheat driver → agent stopped;
   │    game closed → agent started again (backup check every 3 s, in case WMI stalls)
   ▼
 StayBehindAgent.exe  SYSTEM in the user's session (desktop winsta0\default)
   │  thread INPUT  : low-level keyboard/mouse hooks only, highest priority. Never blocks (F24/F27):
   │                  decides "pass" or "hold" from atomic state, queues, and signals the worker
   │  thread WORKER : foreground events (SetWinEventHook), rules (Allowed), focus give-back with the
   │                  masked-Alt unlock (F12) and the WM_NULL sync point (F23), replay of held keys,
   │                  native flashing (FlashWindowEx)
   │  thread HOOKER : puts the hook DLL into eligible app threads at their first window; nothing else
   │  thread ASK    : answers the DLL's "may this window activate?" question
   │  thread PIPE   : commands from the tray (pause, policy) over a named pipe
   ▼
 StayBehindTray.exe   normal user (Medium), starts at logon (HKLM Run)
      icon near the clock (menu: pause, quit) and its window (log, programs, options)
```

## Rules (from the lab)

- Judge **both** the event's window **and** `GetForegroundWindow()` (F11, F23).
- UAC (consent.exe): takes the focus **only** through a user action (a click on the prompt, navigation) (F25). Otherwise it stays visible on top and only the keyboard goes back to the user's window (F7): moved behind, it had no taskbar button and the app waiting for it looked frozen. Never answer "Yes" for the user. No auto-No in the product (lab only).
- `normal`: an app launched from the user's window comes to the front only if there was no input since (F17, F20). Same for apps launched from Start / search / desktop / taskbar: born after the last input, that input went to the shell, and nothing typed or clicked after. Picking a window already open (taskbar, Alt+Tab) is a switch, not a launch; a process started by the app itself (a browser's tab) is not a launch either.
  `strict`: a process born after the click never comes to the front by itself (F22).
- Held keys go to the window that turns out to be legitimate (yours, or a new one you asked for), never to the intruder. Alt/Win injected by others during an intrusion are dropped (F26).
- Without a valid user window the keyboard is never held (F25).

### Prevention (F29–F31)

`StayBehindHook.dll` is attached with a **per-thread** CBT hook (never a global hook). Windows asks the DLL before activating a window; the DLL asks the agent (ASK thread, message `WM_FG_ASK`, UIPI filter opened for that message only). If it is an intrusion, the window stays behind and flashes: 0 visible frames in exp09. If the agent does not answer (1 s cap) the DLL lets the activation through.

The DLLs find the agent through a shared memory block `Global\StayBehindAgentWnd<session>` that only SYSTEM can write; apps can only read it, so no program can redirect the DLLs elsewhere. `prevent=off` in config.ini = only the "after the fact" method.

Coverage:

- 64-bit apps: `StayBehindHook.dll`, put in by the agent's HOOKER thread;
- 32-bit apps: `StayBehindHook32.dll`, put in by `StayBehindHook32.exe` (a 32-bit process started by the agent; it hooks only the threads the agent picks and exits with it);
- elevated apps: only when the binaries are in Program Files (a folder users cannot write);
- the first window of a just-started app: the thread is hooked at the first top-level window it creates, hidden ones included (IME, COM), usually before the main window. If that race is lost, the "after the fact" method remains (held keys, focus given back).

Never: games, launchers, anti-cheat, anything a launcher or a game starts (even games not on the list), the shell, system processes, AppContainer, SYSTEM processes.

Also: an intruder never goes below an "always on top" window (it would become one too); if nothing is active after a blocked activation, the focus goes back to your window; a global shortcut (`WM_HOTKEY`, for example PrtSc for ShareX) counts as your request if you pressed or clicked nothing after it (same clock as the hooks).

## Timing

No fixed delays in the logic. The only numbers are safety caps against hung apps (named together in `common.h`), the limit of 3 give-back attempts, the 5 s life of an unused navigation permission (`kNavGrantMs`: Win+PrtScn opens no window, a later thief must not get it), and in the service the 3 s backup check for games and the 10 s retry while WMI is down. When the service stops it closes its WMI subscription first: one left open can keep the next service's from working for minutes (red icon after an update).

## Files

| Path | Contents | Permissions |
|---|---|---|
| `C:\Program Files\StayBehind\` | the binaries | admin-only write (a SYSTEM service must never run user-writable files) |
| `C:\ProgramData\StayBehind\config.ini` | policy, pause, lists of games, anti-cheat drivers, launchers (`launchers`) and VM / remote desktop windows (`remote_apps`), programs always let through (`allow_apps`, full exe paths); the agent reads launchers and `remote_apps` only when it starts | SYSTEM/Admin write, Users read |
| `C:\ProgramData\StayBehind\logs\` | logs: a new file each day or at 2 MB, the last 7 kept (`.log.1` to `.log.7`) | same |
| `C:\ProgramData\StayBehind\logs\tries.txt` | who tried to take the focus in the last week: id, tries, times the user then went there, last time, exe path. Written by the agent (a thread of its own), read by the icon's window | same |

The window (`src/tray/window.cpp`) belongs to the tray process, so it runs as the normal user, only reads files, and changes things with the same pipe commands as the menu. The Log page reads `agent.log` and the kept ones (`src/tray/events.cpp`): only the lines about focus, pause and start/stop, with the agent's reasons put in plain words (`kReasons`; a reason missing there is shown as the agent wrote it). A program insisting within 30 s (`kSameTryMs`) is one row. It is event-driven (folder change notification) and reads only what was added; closed, nothing is read. If the text of `ACCEPT`, `PREVENTED` or `INTRUSION` lines changes in the agent, `ParseEvent` must follow: `src/test` checks the two together.

Always let through (`allow_apps`, window, "Programs"): the last rule looked at, so it never opens the way to a UAC prompt, which is judged before. A try = a window kept or sent behind; more within 30 s (`kSameTry`) are one. If the user goes to that program by hand (click, taskbar, Alt+Tab) within that time, before going anywhere else, the try counts as wanted. From 3 tries with 70% wanted the window suggests the program. Suggestion only: no rule reads these counts, because a program that learned how to be let in would be a thief with patience.

Held keys never depend on a stuck agent: when the worker does not answer for 1 s (`kHoldCapMs`), the held keys are dropped and typing passes until it answers again (`KEYBOARD FREED` in the log). Not with a UAC prompt in front: typing must never answer it.

Debug mode (window, Options, or `debug=1` in config.ini; takes effect at once, off by default): when keys are held, or a call of the worker waits, for more than 200 ms (`kDiagSlowMs`), `agent.log` gets lines starting with `DIAG`: the call it waits on, the time spent in our key hook and in other programs' hooks, the window in front, and whether the UAC prompt responds. Log only, no rule reads it, and never key contents. The symbols (`.pdb`) of the last build are in `build\bin`. Log of a slow install: `msiexec /i StayBehind.msi /L*vx! <file>`.

The log is written by a thread of its own: a slow disk never holds up the keyboard. A write slower than 200 ms leaves a `DIAG log write took` line, debug mode or not.

Show who plays sound (`src/tray/audio.cpp`, off by default, `HKCU\Software\StayBehind` `ShowSound`): while it is on, a thread of the tray asks Windows once a second which audio sessions are heard and colours the program's taskbar button (`ITaskbarList3`; Windows 11 draws a yellow line under the icon, checked in `lab/exp10-audio`). A light around the icon (`src/tray/glow.cpp`) pulses with the volume: a small transparent window of the tray that clicks go through, placed where UI Automation says the program's button is (same application id). While something plays the levels are read about 30 times a second and only the opacity of that window changes; it is scaled between the recent quietest and loudest moments, because music moves little. The length of the line is the real volume (the program's times Windows' own), corrected once a second. The light hides when something covers the taskbar, and stays still with the animation effects of Windows turned off. It finds the application id through an undocumented shell interface: if that stops working, only the line remains. No hooks, nothing goes into the programs, and it rests while a game is open. The colour goes after 3 s of silence. An app that shows its own progress there loses it while it plays.

The installer makes no restore point (`MSIFASTINSTALL=1`): after one, the UAC prompt or the next program stopped responding for 20 s and more.

The tray never writes the file: it sends commands to the agent over the pipe `\\.\pipe\StayBehind` (fixed words only, no path or free command is accepted).

## Security

- Pipe: a closed set of commands (`STATUS`, `PAUSE`, `RESUME`, `POLICY normal|strict`, `DEBUG on|off`, `PAUSEAPP`, `UNPAUSEAPP`, `ALLOWTRY` (the id of a try), `UNALLOWAPP`, `QUIT`, `HELLO`); short text reply.
- Icon and agent live together: at start the agent looks for `StayBehindTray.exe` in its session, and the tray sends `HELLO` (the pid comes from `GetNamedPipeClientProcessId`, never from the message). When the tray process ends (quit, crash, kill) the agent exits too. The service starts the agent only while the icon runs in the session (at logon it waits for the tray's start event). The worst a user process can do is pause or turn off StayBehind!.
- Quitting from the tray closes the icon: the agent unhooks and exits (code 42), and the service does not restart it until the tray starts again (event `Global\StayBehindStart`, which users can only signal) or the session changes.
- The only DLL is the documented CBT hook (`SetWindowsHookEx` per thread), never in games, launchers or anti-cheat. No driver, no patching of Windows, no network code.
- Screenshots: never in the product (lab only).

## Known limits

- ~12 ms in which a key already delivered to the intruder cannot be taken back (F19).
- Game detection is event-driven (WMI): between a game starting and the agent stopping there are a few moments with the low-level hooks still active. Pause does NOT remove the hooks (they just let everything through).
- The "launched from Start/desktop" rule has not been through a lab test yet (exp07).
- UAC on the secure desktop (`PromptOnSecureDesktop=1`) cannot be handled.

## Code layout

```
src/common/   config, log, shared names
src/agent/    agent.cpp      (input, worker, hooker, ask, pipe)
src/hook/     hook.cpp       (the DLL; built for x64 and Win32)
src/host32/   host32.cpp     (32-bit helper that hooks 32-bit apps)
src/service/  service.cpp
src/tray/     tray.cpp (icon and menu), window.cpp, events.cpp (reads the log for it), audio.cpp (who plays sound), glow.cpp (its light)
src/test/     test.cpp       (rules, log rotation, diagnostics, reading the log back; build\test\StayBehindTest.exe, exit code 0 = ok), msi.ps1 (reads the tables of the built MSI)
installer/    StayBehind.wixproj, Package.wxs, UI.wxs   (StayBehind.msi: WiX 5; per-machine, SCOPE=User|All for the icon)
StayBehind.slnx   builds everything, the MSI last (build\bin, build\StayBehind.msi)
lab/          experiments (runs/ not in git: logs and screenshots)
```
