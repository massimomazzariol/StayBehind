# StayBehind! lab

The experiments behind StayBehind!. The project was called FocusGuard while they ran, so that name still shows up in tool names and logs.

Method: one experiment = one `expNN-name/` folder with
- `README.md`: question, hypothesis, method, command, raw result, conclusion (older experiments are documented only in `FINDINGS.md`);
- the experiment's code.

Consolidated results go in [`FINDINGS.md`](FINDINGS.md), with a column "already known online?" (yes + link / no = our own finding / partly).

## Shared tools
- `../logger` (`focuslog.exe`): logs every foreground change and the input before it.
- `../sim` (`focussim.exe`): 8 focus-stealing techniques, plus an opt-in `uac` case.

## Experiments
| # | Question | Result |
|---|----------|--------|
| 01 | Can a process park the UAC prompt (consent.exe) and give it back minutes later? Does it need System integrity? | yes, only from System (F3–F5) |
| 01b | Real timeout of a parked prompt + offscreen/minimize modes | still valid after 4 min, all 3 modes work (F4b) |
| 02 | UAC "deactivated" like a click elsewhere (the final behaviour) | works if you react to the foreground event (F7, F8) |
| 02b | UAC with the `fgproto` prototype + screenshots of the prompt card and taskbar only | see exp03 case C (F9, F14) |
| 03 | 8 stealing techniques against the prototype: zero lost keys? | 8/8, 0 lost after 3 fixes (F10–F14); ablation in exp03b |
| 04 | "Slow double-click": the permission expires if the user interacts elsewhere | 4/4 cases as expected (F16, F17) |
| 05 | Repetitions (N=10) for statistics + a real app | guard: 0/80 steals, 2/5983 keys lost (F18–F21) |
| 04b | exp04 again with the corrected rule (F20) | 4/4 as before |
| 04c | `normal`/`strict` policy + edge case "polite app comes back without events" | solved (F22–F23); cost 3–4 keys → separate threads in the real software (F24) |
| 06 | exp03 + exp05 again with the final guard, to rule out regressions | 1.9% keys lost (F27) → two-thread architecture |
| 08 | `LockSetForegroundWindow` as a cheaper guard | dead end (F28) |
| 09 | Per-thread CBT hook: refuse the activation before it happens | 0 steals, 0 visible frames (F29–F31): this is what StayBehind! uses |

## Automatic runs
`labrun.exe <batch>` asks for one UAC "Yes" per batch, then runs unattended: pre-clean (kills leftover uacpark/focussim) → cases → post-clean. TEST UAC prompts are always closed with "No" (by ending consent.exe from System), never approved. Reports go to `runs/` (not in the repo).

Batches: `exp01b`, `exp02`, `exp03` (A baseline, B guard, C UAC), `exp03b` (ablation), `exp04` (slow launch: polite/aggressive app × user waits/goes elsewhere), `exp05` (10 alternating A/B rounds of the 8 techniques; summary: `python -I labrun/agg05.py runs <stamp>`).

Screenshots: only the UAC card and the taskbar, never the whole screen.
