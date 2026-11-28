// Friends on the 3DS, like the phone app's (ControlMole issue #17): a name
// tag with your Mole's face and voice, friends and groups joined with codes,
// the week's board, and notes you draw on the touch screen. It talks to the
// same server as the phones, so a 3DS and a phone can be friends.
#pragma once
#include <3ds.h>
#include <stdbool.h>
#include "looks.h"
#include "mole.h"

void friendsInit(void);
void friendsExit(void);
// Every frame: replies from the server, the inbox every 45 s, the days.
void friendsUpdate(void);
// The look Mole wears now (Dress up's), so friends see it too.
void friendsSetLook(const char* key);
// The Friends tab opened.
void friendsOpen(void);
void friendsDraw(void);
void friendsInput(u32 down, u32 repeat);
// Whether a drag on the touch screen should scroll the list.
bool friendsScrolls(void);
void friendsScroll(int dy);
// The keyboard applet, between frames.
void friendsBetweenFrames(void);
int friendsUnread(void);
// Who stands on the top screen while the tab is open: false keeps Mole.
bool friendsTop(Look* look, Mood* mood);
// Whether Mole Plaza takes the top screen (signed up, past the name tag).
bool friendsPlaza(void);
