// Mole Plaza on the top screen, like the phone app's Friends screen (the
// ControlMole repo's .claude/rules/plaza.md): a town seen the way Animal
// Crossing is, your Mole on the paving by your own home, and a trail winding
// away past a home for each friend, as fine or as wrecked as their last seven
// days, with their Mole in front of it in their own look. Walk with the
// Circle Pad or the +Control Pad; tap a friend on the touch screen and he
// walks over.
#pragma once
#include <3ds.h>
#include <stdbool.h>

typedef struct {
  char id[24];
  char name[72];
  char look[64];
  char face[12];
  char bio[160];       // their profile note's line, over their head as you pass
  int days, under;     // the last seven days (homes) or, failing that, the week
  bool unread;         // a note from them waiting: they hold it up
} PlazaPerson;

typedef struct {
  char id[24];
  char name[88];
} PlazaGroup;

void plazaInit(void);
void plazaExit(void);
// Who lives here. Rebuilds the lots when the friends or groups change.
void plazaSet(const PlazaPerson* me, const PlazaPerson* friends, int n, const PlazaGroup* groups,
              int ng);
// Your Mole walks over to [id] (a friend) and says hello.
void plazaGoTo(const char* id);
// The id of the friend your Mole is standing with, or NULL.
const char* plazaWith(void);
// Every frame while the plaza is on screen: [held] keys, the Circle Pad.
void plazaUpdate(u32 held, const circlePosition* cp);
// Draws the top screen; [eye] and [depth] for the 3D slider.
void plazaDraw(int eye, float depth);
