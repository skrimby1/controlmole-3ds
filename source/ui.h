// What main.c shares with the tabs that live in their own files (friends.c):
// the frame clock, the touch of this frame and Mole's dialogue box.
#pragma once
#include <3ds.h>
#include <stdbool.h>
#include "mole.h"

extern u32 tick;
extern bool touching, tapped;
extern int tapX, tapY;
extern s64 now;

// Whether this frame's tap landed in the box.
bool hit(int x, int y, int w, int h);
// A cream panel with a muted label in its top left corner.
void section(int x, int y, int w, int h, const char* label);
// Mole (or [who], at [pitch] semitones) says [s] in the top screen's box.
void say1(const char* s);
void sayAs(const char* who, int pitch, const char* s);
// Who said the last line ("MOLE" for Mole).
const char* speakerName(void);
// MoleHop on the top screen.
void moleHop(void);
