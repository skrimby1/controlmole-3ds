// The plaza's Moles: the app's acted plaza sheets (walks, breathing, the hop
// and the waves) at half size, dressed in anyone's look the first time
// they're drawn and kept while there's room (romfs/plaza/, from
// tools/make_3ds_plaza.py).
#pragma once
#include <citro2d.h>
#include <stdbool.h>

#include "looks.h"

// Frames in [sheet] ("walk0".."walk7", "idle_<face>", "hop", "wave_r", "wave_l").
int plazaMoleFrames(const char* sheet);
// Draws frame [frame] of [sheet] in the look [lookKey] with his feet at
// (fx, fy), [scale] screen px a half-size px. Dresses the sheet first when
// [dressNow], else draws nothing until it's dressed. False if nothing drew.
bool plazaMoleDraw(const char* lookKey, const char* sheet, int frame, float fx, float fy, float scale,
                   bool dressNow);
bool plazaMoleReady(const char* lookKey, const char* sheet);
void plazaMoleExit(void);
