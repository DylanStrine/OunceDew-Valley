// SPDX-License-Identifier: MIT
#pragma once

// The beach's waves while the game loads (splash_sound.c). Start returns at once.
void splash_sound_start(void);
void splash_sound_fade(void); // the game has the screen: fade out and end (any number of calls)
void splash_sound_yield(void); // the game opens its sound soon: let go of audout (doesn't wait)
void splash_sound_stop(void); // the app is ending: stop now and wait for the thread
