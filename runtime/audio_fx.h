/* audio_effects.c / audio_reverb.c come from dkb-pc-recomp (github.com/Lucas-blip-png/dkb-pc-recomp @ 91ec586), which took them
   from MacNativeGames (MIT, Copyright (c) 2026 MacNativeGames contributors) with algorithms from Ryujinx.Audio (MIT, Copyright (c)
   Ryujinx Team and Contributors); licences in runtime/LICENSE-audio-effects.txt. Unmodified but for this header: their rt_fatal
   (a stop of the game there) returns here to audio.c's call (fx_try), and that effect passes its sound through, logged once. */
#pragma once
#include <setjmp.h>
extern __thread jmp_buf* audio_fx_jmp;
_Noreturn void audio_fx_fatal(const char* why);
#define rt_fatal audio_fx_fatal
