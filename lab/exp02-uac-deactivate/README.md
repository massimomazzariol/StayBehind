# exp02: UAC "deactivated" like a click elsewhere (the final behaviour)

## Questions
1. If we take the focus away from UAC (as if the user clicked elsewhere), does the prompt stay open and visible in the taskbar WITHOUT covering the user's window?
2. The prompt is full-screen and TOPMOST: does it stay above the user's window in the z-order?
3. Does it try to take the focus back? How many times?
4. Do we need to remove TOPMOST (`deactivate-notop` mode) to keep it behind?

## Method (automatic, `labrun exp02`)
- `uacpark.exe deactivate|deactivate-notop <hold> <deny> <log> <shotdir>` as System: when consent.exe appears it does NOT touch the window (or only removes topmost), gives the foreground back to the user's previous window, counts the attempts to take the focus back, records the z-order (consent above/below the user's window), takes screenshots at +300 ms and +5 s, then closes the prompt with No.
- The parker's console is hidden (in exp01 the elevated console stole the foreground: F6).

## Results (2026-12-14)
| mode | focus with the user | consent topmost | consent above the user's window | attempts to take it back |
|---|---|---|---|---|
| deactivate (focus back at 0 ms, on SHOW) | **NO** at +300 ms and +5 s | 1 | 1 | 1 |
| deactivate-notop (focus back at 62 ms) | **YES** at +300 ms and +5 s | 1 (NOTOPMOST does not hold) | 1 | 1 |

Screenshot at +5 s: consent's full-screen window is **transparent**: no dimming, only the card "Do you want to allow this app to make changes to your device?" above the other windows; the user keeps working with the focus in their window. Same look as the native "click elsewhere" case. Its style (WS_POPUP|WS_CAPTION|WS_SYSMENU, no WS_EX_TOOLWINDOW, no owner) means a taskbar button.

## Conclusions
- The wanted UAC behaviour is reachable: focus back to the user, prompt open and visible, prompt untouched (removing TOPMOST is not needed and does not hold: consent re-asserts it).
- **Timing matters**: giving the focus back on EVENT_OBJECT_SHOW (0 ms), before consent takes the foreground, is NOT enough: consent takes it 40 ms later. React to consent's EVENT_SYSTEM_FOREGROUND instead (the notop case, 62 ms).
- These screenshots captured the whole screen; they stayed local and were never committed. Later runs capture only the prompt area and the taskbar.
