// Programs playing sound get a yellow line under their taskbar icon and a light that pulses with the volume. Off unless the user turns it on; no hooks, no DLL.
#pragma once

// off(): true while nothing may be looked at (a game runs). Starting twice, or stopping twice, does nothing
void AudioStart(bool (*off)());
void AudioStop();   // takes the colours away
