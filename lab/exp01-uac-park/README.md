# exp01: Parking the UAC prompt

## Questions
1. Can an outside process hide or move the consent.exe window as soon as it appears, before it steals keys?
2. Does it need **System** integrity, or is **High** (elevated admin) enough?
3. Does the prompt stay valid when parked for minutes? Do AppInfo or the caller time out?
4. Once restored, does the prompt work normally (Yes/No)?
5. Which parking mode works: `hide` (SW_HIDE), `offscreen`, `minimize`?

## Hypotheses
- H1: from High it fails (UIPI: consent.exe runs at System integrity) → ACCESS_DENIED.
- H2: from System it works.
- H3: no short timeout (the caller keeps waiting in ShellExecuteEx).

## Method
- `uacpark.exe <hide|offscreen|minimize> <seconds>`: system-wide EVENT_OBJECT_SHOW hook; when a top-level consent.exe window appears it parks it, gives the foreground back to the user's previous window, waits N seconds, restores it. Logs integrity, timings and errors.
- Trigger: `focussim.exe uac` (a VICTIM window receiving 'x' + a thief asking UAC for `cmd /c exit`). If parking works, the VICTIM stays in the foreground.
- Run A: uacpark as administrator (High).
- Run B: uacpark as SYSTEM in the user session (`psexec -s -i <session>`).
- The prompt is always answered **No**.

## Results (2026-12-14)
UAC window seen: class `Credential Dialog Xaml Host`, empty title, **full screen**, style 96c80000, exstyle 00200108. Even with PromptOnSecureDesktop=0, consent.exe creates a full-screen window (the dimmed layer).

Run A, **High** integrity:
- detected 0 ms after EVENT_OBJECT_SHOW; exe name NOT readable (OpenProcess denied) → recognise it by class;
- `ShowWindow(SW_HIDE)` → **error 5 ACCESS_DENIED** (H1 confirmed, UIPI);
- BUT taking the foreground back for the user's window **works** (AttachThreadInput + SetForegroundWindow): the prompt stays visible without the focus.

Run B, **System** integrity via `psexec -s -i 1`:
- exe readable (`consent.exe`), detected at once;
- `SW_HIDE` → **ok, invisible**; user's window back in front after **63 ms**;
- consent had the foreground for an instant, taken back at once;
- parked 30 s, then restored: visible + foreground;
- **no timeout**: prompt still valid, closed with No at 79.9 s.

## Conclusion
- The UAC prompt can be parked and given back intact **only from System integrity** (H1, H2 confirmed). No timeout within ~80 s.
- From High you can still take the focus away from it (not hide it).
- Remaining exposure: ~0–63 ms in which consent has the foreground → a key buffer (low-level hook) is needed for "zero lost keys".
- Project rule: StayBehind! **parks the prompt and gives it back, never approves it** (pressing "Yes" for the user would be a UAC bypass).

## exp01b: automatic batch (labrun)
| mode | parking | consent exposure | hold | restore | outcome |
|---|---|---|---|---|---|
| hide | ok, invisible | 62 ms | **240 s** | ok, foreground | still valid after 243 s → auto-No |
| offscreen | ok | 47 ms | 20 s | ok | auto-No |
| minimize | ok | 93 ms | 20 s | ok | auto-No |

- No prompt timeout within **4 minutes**.
- `hide` is the cleanest (not visible, not in Alt+Tab); `offscreen` the fastest; `minimize` the slowest.
- In all three, consent.exe grabs the foreground for an instant after parking and must be taken back → the key buffer is needed (exp02).
- Lab bugs found and fixed after the batch: blocked log read (30 s lost per case), an error message box left open by the thief after No (now SEE_MASK_FLAG_NO_UI), a false "user window back = 0" because activation is asynchronous.
