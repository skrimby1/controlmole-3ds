#include "friends.h"

#include <ctype.h>
#include <json-c/json.h>
#include <math.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "data.h"
#include "draw.h"
#include "net.h"
#include "plaza.h"
#include "plaza_mole.h"
#include "sound.h"
#include "ui.h"

#define FRIENDS_INI DATA_DIR "/friends.ini"
#define NOTES_FILE DATA_DIR "/notes.json"

#define DRAW_W 128
#define DRAW_H 64
#define DRAW_BYTES (DRAW_W * DRAW_H / 8)
#define TEXT_MAX 140
#define NAME_MAX 16

// ------------------------------------------------------------------ model ----
typedef struct {
  char id[24];
  char name[72];      // as the font can show it (anything past ASCII is '?')
  char look[64];
  char face[12];
  int pitch;
  int days, under, average;  // this week; average -1 = none (an iPhone)
  int homeDays, homeUnder;   // the last seven days, for their home in the plaza
  char bio[160];             // their profile note's line
} Person;

typedef struct {
  char id[24];
  char name[88];
  char code[16];
  int members;
  bool mine;
} Group;

typedef struct {
  int id;
  Person from;
  char group[88];
  char text[TEXT_MAX * 4 + 1];
  u8 drawing[DRAW_BYTES];
  bool hasDrawing, unread;
} Note;

static const char* FACES[6] = {"proud", "starry", "smug", "fired_up", "zen", "dizzy"};
static const char* FACE_NAMES[6] = {"PROUD", "STARRY", "SMUG", "FIRED UP", "ZEN", "DIZZY"};

// The account: only a token, which the server keeps a hash of.
static char token[96];
static char apiBase[96];
static bool introSeen;
static char myRawName[NAME_MAX * 4 + 1];  // as typed, for the keyboard
static char myCode[16];
static char myLook[64];
static Person me;
static bool haveMe;

static Person friendList[100];
static int nFriends;
static bool friendsLoaded;
static Group groupList[10];
static int nGroups;
static Group board;
static Person boardRows[30];
static int nBoard;
static bool boardLoaded;
static Person blockedList[50];
static int nBlocked;

#define NOTES_KEPT 24
static Note notes[NOTES_KEPT];
static int nNotes;

// What's on the screen.
typedef enum {
  F_START, F_TAG, F_HOME, F_PERSON, F_GROUPS, F_BOARD, F_NOTES, F_DRAW, F_INVITE, F_BLOCKED
} Screen;
static Screen screen = F_START, backTo = F_HOME;
static int scroll;
static Person shown;        // the person page's, the board's leader, a note's sender
static bool showing;        // someone else on the top screen
static bool personIsFriend, personInGroup;
static char personNote[TEXT_MAX * 4 + 1];
static u8 personDrawing[DRAW_BYTES];
static bool personHasDrawing, personLoaded;
static int noteAt = -1;     // the note being read

// The name tag being made or changed.
static char tagName[NAME_MAX * 4 + 1];
static int tagFace, tagPitch;
static bool tagNew;

// The note being written.
typedef enum { TO_FRIEND, TO_GROUP, TO_PROFILE } NoteTo;
static NoteTo draftTo;
static char draftId[24], draftName[88];
static u8 draft[DRAW_BYTES];
static char draftText[TEXT_MAX * 4 + 1];
static int pen;             // 0 pen, 1 big pen, 2 eraser
static int lastPX = -1, lastPY;

// An invite looked up by its code, waiting for a yes.
static char inviteCode[16];
static bool inviteGroup;
static char inviteFrom[72], inviteGroupName[88];
static int inviteMembers;
static bool inviteAlready;

// The keyboard to open after this frame.
typedef enum { KB_NONE, KB_NAME, KB_CODE, KB_TEXT, KB_GROUP } Keyboard;
static Keyboard askKb;

// "Sure?" on buttons that can't be undone: the armed one and since when.
static int armed = -1;
static u32 armedAt;

static u32 lastInbox, lastDays, lastFriends;

typedef enum {
  R_SIGNUP, R_ME, R_PATCH, R_FRIENDS, R_GROUPS, R_BOARD, R_PERSON, R_INVITE, R_ACCEPT,
  R_SEND, R_INBOX, R_READ, R_DAYS, R_UNFRIEND, R_BLOCK, R_UNBLOCK, R_BLOCKS, R_REPORT,
  R_LEAVE, R_NEWGROUP, R_DELETE, R_CODE, R_GROUPCODE, R_KICK, R_PROFILE
} Req;

// ---------------------------------------------------------------- helpers ----
// The font is ASCII, so anything else shows as '?' (one per character).
static void ascii(char* out, int n, const char* in) {
  int o = 0;
  for (const unsigned char* p = (const unsigned char*)in; *p && o < n - 1; p++) {
    if (*p < 0x80) out[o++] = *p >= 32 ? *p : ' ';
    else if ((*p & 0xC0) != 0x80) out[o++] = '?';
  }
  out[o] = 0;
}

static const char* jstr(json_object* o, const char* key) {
  json_object* v;
  if (!o || !json_object_object_get_ex(o, key, &v) || !json_object_is_type(v, json_type_string))
    return "";
  return json_object_get_string(v);
}

static int jint(json_object* o, const char* key, int def) {
  json_object* v;
  if (!o || !json_object_object_get_ex(o, key, &v) || json_object_is_type(v, json_type_null))
    return def;
  return json_object_get_int(v);
}

static bool jbool(json_object* o, const char* key) {
  json_object* v;
  return o && json_object_object_get_ex(o, key, &v) && json_object_get_boolean(v);
}

static json_object* jget(json_object* o, const char* key) {
  json_object* v;
  return o && json_object_object_get_ex(o, key, &v) ? v : NULL;
}

static void parsePerson(json_object* o, Person* p) {
  memset(p, 0, sizeof *p);
  snprintf(p->id, sizeof p->id, "%s", jstr(o, "id"));
  ascii(p->name, sizeof p->name, jstr(o, "name"));
  snprintf(p->look, sizeof p->look, "%s", jstr(o, "look"));
  snprintf(p->face, sizeof p->face, "%s", jstr(o, "face"));
  p->pitch = jint(o, "pitch", 0);
  json_object* w = jget(o, "week");
  p->days = jint(w, "days", 0), p->under = jint(w, "under", 0), p->average = jint(w, "average", -1);
  json_object* h = jget(o, "home");
  p->homeDays = h ? jint(h, "days", 0) : p->days, p->homeUnder = h ? jint(h, "under", 0) : p->under;
  ascii(p->bio, sizeof p->bio, jstr(o, "bio"));
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64enc(const u8* in, int n, char* out) {
  int o = 0;
  for (int i = 0; i < n; i += 3) {
    u32 v = in[i] << 16 | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
    out[o++] = B64[v >> 18 & 63], out[o++] = B64[v >> 12 & 63];
    out[o++] = i + 1 < n ? B64[v >> 6 & 63] : '=';
    out[o++] = i + 2 < n ? B64[v & 63] : '=';
  }
  out[o] = 0;
}

static bool b64dec(const char* in, u8* out, int want) {
  int n = 0, bits = 0;
  u32 acc = 0;
  for (; *in && *in != '='; in++) {
    const char* c = strchr(B64, *in);
    if (!c || !*in) return false;
    acc = acc << 6 | (u32)(c - B64), bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (n >= want) return false;
      out[n++] = acc >> bits & 0xFF;
    }
  }
  return n == want;
}

static bool drawingEmpty(const u8* d) {
  for (int i = 0; i < DRAW_BYTES; i++)
    if (d[i]) return false;
  return true;
}

// A one-bit drawing at [scale] screen pixels a dot, a rectangle per run.
static void drawBits(int x, int y, const u8* d, int scale, u32 ink) {
  for (int row = 0; row < DRAW_H; row++) {
    for (int col = 0; col < DRAW_W;) {
      if (!(d[(row * DRAW_W + col) >> 3] & (0x80 >> (col & 7)))) {
        col++;
        continue;
      }
      int start = col;
      while (col < DRAW_W && d[(row * DRAW_W + col) >> 3] & (0x80 >> (col & 7))) col++;
      rect(x + start * scale, y + row * scale, (col - start) * scale, scale, ink);
    }
  }
}

static void dot(u8* d, int x, int y, bool on) {
  if (x < 0 || y < 0 || x >= DRAW_W || y >= DRAW_H) return;
  u8 bit = 0x80 >> (x & 7);
  if (on) d[(y * DRAW_W + x) >> 3] |= bit;
  else d[(y * DRAW_W + x) >> 3] &= ~bit;
}

static void brush(int x, int y) {
  int r = pen == 0 ? 0 : 1;
  if (pen == 2) r = 2;
  for (int dy = -r; dy <= r; dy++)
    for (int dx = -r; dx <= r; dx++) dot(draft, x + dx, y + dy, pen != 2);
}

static void stroke(int x0, int y0, int x1, int y1) {
  int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    brush(x0, y0);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) err += dy, x0 += sx;
    if (e2 <= dx) err += dx, y0 += sy;
  }
}

// personColor in the app: a headband's colour marks whose note is whose.
static u32 personColor(const char* look) {
  const char* b = strchr(look, '/');
  b = b ? b + 1 : "red";
  if (!strncmp(b, "blue", 4)) return RGB(0x3F, 0x7F, 0xD0);
  if (!strncmp(b, "green", 5)) return RGB(0x4F, 0xA0, 0x4A);
  if (!strncmp(b, "gold", 4)) return RGB(0xF0, 0xA0, 0x2C);
  if (!strncmp(b, "orange", 6)) return RGB(0xE8, 0x70, 0x1F);
  if (!strncmp(b, "purple", 6)) return RGB(0x8C, 0x62, 0xC8);
  if (!strncmp(b, "pink", 4)) return RGB(0xE8, 0x6A, 0xA0);
  if (!strncmp(b, "white", 5)) return RGB(0xC9, 0xBF, 0xAE);
  if (!strncmp(b, "black", 5)) return RGB(0x3A, 0x35, 0x50);
  return C_BAND;
}

static int faceIndex(const char* f) {
  for (int i = 0; i < 6; i++)
    if (!strcmp(f, FACES[i])) return i;
  return 0;
}

// The 3DS has mood loops, not the phone's face sheets: the nearest of each.
static Mood faceMood(const char* f) {
  static const Mood M[6] = {MOOD_PROUD, MOOD_FOCUSED, MOOD_SMUG, MOOD_FIRED_UP, MOOD_ZEN,
                            MOOD_SHOCKED};
  return M[faceIndex(f)];
}

static void weekLine(const Person* p, char* buf, int n) {
  if (!p->days) snprintf(buf, n, "No days yet this week");
  // An iPhone sends no minutes, only its days under goal, like on the phones.
  else if (p->average < 0) snprintf(buf, n, "%d/%d days under goal", p->under, p->days);
  else snprintf(buf, n, "%d min a day", p->average);
}

// The server's order (ranked in the Worker), for putting yourself in.
static int rankCmp(const Person* x, const Person* y) {
  if (!x->days || !y->days) {
    int d = (!x->days) - (!y->days);
    return d ? d : strcasecmp(x->name, y->name);
  }
  if (x->under != y->under) return y->under - x->under;
  int ox = x->days - x->under, oy = y->days - y->under;
  if (ox != oy) return ox - oy;
  if ((x->average < 0) != (y->average < 0)) return (x->average < 0) - (y->average < 0);
  if (x->average != y->average) return x->average - y->average;
  return strcasecmp(x->name, y->name);
}

static void isoDay(s64 t, char* out) {
  time_t tt = (time_t)t;
  struct tm tm;
  gmtime_r(&tt, &tm);  // the 3DS clock is local time already
  snprintf(out, 11, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

// This week, Monday to Sunday on this 3DS's own dates, as the phones ask.
static void weekQuery(char* out, int n) {
  s64 day = dayStart(now), mon = day - weekday(day) * 86400LL;
  char from[11], to[11];
  isoDay(mon, from), isoDay(mon + 6 * 86400LL, to);
  snprintf(out, n, "from=%s&to=%s", from, to);
}

// ------------------------------------------------------------- saving ----
static void saveIni(void) {
  FILE* f = fopen(FRIENDS_INI, "w");
  if (!f) return;
  fprintf(f, "token=%s\nintro=%d\n", token, introSeen ? 1 : 0);
  if (apiBase[0]) fprintf(f, "api=%s\n", apiBase);
  fclose(f);
}

static void loadIni(void) {
  FILE* f = fopen(FRIENDS_INI, "r");
  if (!f) return;
  char line[160];
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "token=", 6)) snprintf(token, sizeof token, "%s", line + 6);
    else if (!strncmp(line, "intro=", 6)) introSeen = atoi(line + 6);
    else if (!strncmp(line, "api=", 4)) snprintf(apiBase, sizeof apiBase, "%s", line + 4);
  }
  fclose(f);
}

static void saveNotes(void) {
  json_object* arr = json_object_new_array();
  for (int i = 0; i < nNotes; i++) {
    Note* n = &notes[i];
    json_object* o = json_object_new_object();
    json_object_object_add(o, "id", json_object_new_int(n->id));
    json_object_object_add(o, "text", json_object_new_string(n->text));
    json_object_object_add(o, "group", json_object_new_string(n->group));
    json_object_object_add(o, "unread", json_object_new_boolean(n->unread));
    if (n->hasDrawing) {
      char b[DRAW_BYTES * 4 / 3 + 8];
      b64enc(n->drawing, DRAW_BYTES, b);
      json_object_object_add(o, "drawing", json_object_new_string(b));
    }
    json_object* fr = json_object_new_object();
    json_object_object_add(fr, "id", json_object_new_string(n->from.id));
    json_object_object_add(fr, "name", json_object_new_string(n->from.name));
    json_object_object_add(fr, "look", json_object_new_string(n->from.look));
    json_object_object_add(fr, "face", json_object_new_string(n->from.face));
    json_object_object_add(fr, "pitch", json_object_new_int(n->from.pitch));
    json_object_object_add(o, "from", fr);
    json_object_array_add(arr, o);
  }
  json_object_to_file_ext(NOTES_FILE, arr, JSON_C_TO_STRING_PLAIN);
  json_object_put(arr);
}

static void readNote(json_object* o, Note* n, bool fromServer) {
  memset(n, 0, sizeof *n);
  n->id = jint(o, "id", 0);
  snprintf(n->text, sizeof n->text, "%s", jstr(o, "text"));
  json_object* g = jget(o, "group");
  if (g && json_object_is_type(g, json_type_object)) ascii(n->group, sizeof n->group, jstr(g, "name"));
  else if (g && json_object_is_type(g, json_type_string)) snprintf(n->group, sizeof n->group, "%s", jstr(o, "group"));
  const char* d = jstr(o, "drawing");
  n->hasDrawing = d[0] && b64dec(d, n->drawing, DRAW_BYTES);
  parsePerson(jget(o, "from"), &n->from);
  n->unread = fromServer || jbool(o, "unread");
}

static void loadNotes(void) {
  json_object* arr = json_object_from_file(NOTES_FILE);
  if (!arr) return;
  if (json_object_is_type(arr, json_type_array)) {
    int n = json_object_array_length(arr);
    for (int i = 0; i < n && nNotes < NOTES_KEPT; i++)
      readNote(json_object_array_get_idx(arr, i), &notes[nNotes++], false);
  }
  json_object_put(arr);
}

// --------------------------------------------------------------- requests ----
static void api(Req r, int arg, const char* method, const char* path, json_object* body) {
  netSend(r, arg, method, path, body ? json_object_to_json_string_ext(body, JSON_C_TO_STRING_PLAIN) : NULL);
  if (body) json_object_put(body);
}

static void fetchFriends(void) {
  char path[120], q[48], home[11];
  weekQuery(q, sizeof q);
  // The plaza's homes show the last seven days, not the week.
  isoDay(dayStart(now) - 6 * 86400LL, home);
  snprintf(path, sizeof path, "/v1/friends?%s&home=%s", q, home);
  api(R_FRIENDS, 0, "GET", path, NULL);
  lastFriends = tick;
}

static void fetchBoard(void) {
  char path[120], q[48];
  weekQuery(q, sizeof q);
  snprintf(path, sizeof path, "/v1/groups/%s?%s", board.id, q);
  api(R_BOARD, 0, "GET", path, NULL);
}

static void fetchPerson(const char* id) {
  char path[64];
  snprintf(path, sizeof path, "/v1/people/%s", id);
  personLoaded = false;
  api(R_PERSON, 0, "GET", path, NULL);
}

// The last seven days' minutes and limits, as Mole's diary has them (an
// Android phone sends the same). Sample days from the emulator never go.
static void uploadDays(void) {
  lastDays = tick;
  if (!token[0] || !playlog.real) return;
  json_object* days = json_object_new_array();
  s64 today0 = dayStart(now);
  for (int k = 6; k >= 0; k--) {
    s64 day = today0 - k * 86400LL;
    if (settings.installDay && day < settings.installDay) continue;
    char iso[11];
    isoDay(day, iso);
    json_object* d = json_object_new_object();
    json_object_object_add(d, "day", json_object_new_string(iso));
    json_object_object_add(d, "minutes", json_object_new_int(minutesOn(day, now)));
    json_object_object_add(d, "limit", json_object_new_int(limitOn(day)));
    json_object_array_add(days, d);
  }
  if (!json_object_array_length(days)) {
    json_object_put(days);
    return;
  }
  json_object* body = json_object_new_object();
  json_object_object_add(body, "days", days);
  api(R_DAYS, 0, "PUT", "/v1/days", body);
}

static void syncPlaza(void);

static void markRead(void) {
  json_object* ids = json_object_new_array();
  for (int i = 0; i < nNotes; i++)
    if (notes[i].unread) {
      json_object_array_add(ids, json_object_new_int(notes[i].id));
      notes[i].unread = false;
    }
  syncPlaza();
  if (!json_object_array_length(ids)) {
    json_object_put(ids);
    return;
  }
  json_object* body = json_object_new_object();
  json_object_object_add(body, "ids", ids);
  api(R_READ, 0, "POST", "/v1/inbox/read", body);
  saveNotes();
}

// --------------------------------------------------------------- screens ----
static void showPerson(const Person* p, bool isFriend, bool inGroup) {
  shown = *p, showing = true;
  personIsFriend = isFriend, personInGroup = inGroup;
  personNote[0] = 0, personHasDrawing = false;
  backTo = screen == F_PERSON ? backTo : screen;
  screen = F_PERSON, armed = -1;
  fetchPerson(p->id);
  bool self = !strcmp(p->id, me.id);
  plazaGoTo(p->id);
  char line[220], w[64];
  weekLine(p, w, sizeof w);
  if (self)
    snprintf(line, sizeof line, "That's you! Your friend code is %s. A friend types it under ADD A "
             "FRIEND, on a phone or a 3DS.", myCode);
  else
    snprintf(line, sizeof line, "%s this week: %s.", p->name, w);
  sayAs(self ? "MOLE" : p->name, self ? 0 : p->pitch, line);
}

static void goHome(void) {
  screen = haveMe || token[0] ? F_HOME : F_START;
  showing = false, scroll = 0, armed = -1;
}

static void startTag(bool isNew) {
  tagNew = isNew;
  snprintf(tagName, sizeof tagName, "%s", isNew ? "" : myRawName);
  tagFace = isNew ? 0 : faceIndex(me.face);
  tagPitch = isNew ? 0 : me.pitch;
  screen = F_TAG, showing = false;
  say1(isNew ? "First, your name tag! Pick a name, a face and a voice, and I'll go in your Dress "
               "up look."
             : "Want a new name, face or voice? Go ahead, I'll still know it's you.");
}

static void startDraft(NoteTo to, const char* id, const char* name) {
  draftTo = to;
  snprintf(draftId, sizeof draftId, "%s", id);
  snprintf(draftName, sizeof draftName, "%s", name);
  memset(draft, 0, sizeof draft);
  draftText[0] = 0, pen = 0, lastPX = -1;
  if (to == TO_PROFILE) {
    if (personHasDrawing) memcpy(draft, personDrawing, DRAW_BYTES);
    snprintf(draftText, sizeof draftText, "%s", personNote);
  }
  backTo = screen;
  screen = F_DRAW;
  say1(to == TO_PROFILE ? "Pin a note to your profile! Friends see it when they tap you. A blank "
                          "card takes it down."
                        : "Draw with the stylus, or tap TYPE to write a line. Then SEND!");
}

static void openNote(int i) {
  noteAt = i;
  shown = notes[i].from, showing = true;
  sayAs(notes[i].from.name, notes[i].from.pitch,
        notes[i].text[0] ? notes[i].text : "(a drawing for you!)");
}

static void problem(const char* code) {
  if (!code || !code[0]) code = "offline";
  const char* line =
      !strcmp(code, "offline") ? "Hmm, I can't reach the Friends burrow. Is the Wi-Fi on?"
      : !strcmp(code, "no_invite") ? "That code doesn't lead anywhere. Check it with your friend?"
      : !strcmp(code, "rude") ? "Whoa, not that word! Pick something nicer, okay?"
      : !strcmp(code, "bad_name") ? "You need a name on that, at least one letter."
      : !strcmp(code, "self") ? "Ha, that's your own code! You're already your own best friend."
      : !strcmp(code, "too_many_friends") ? "That's a hundred friends already! Your burrow's full."
      : !strcmp(code, "too_many_groups") ? "Ten groups is the most a Mole can be in."
      : !strcmp(code, "group_full") ? "That group's full, thirty Moles is the most."
      : !strcmp(code, "slow_down") ? "Slow down a little! Try again in a minute."
      : !strcmp(code, "not_friends") ? "You two aren't friends anymore, so it couldn't go."
      : !strcmp(code, "no_person") ? "I can't find that Mole anymore."
      : !strcmp(code, "no_group") ? "That group's gone."
      : "Something went wrong on the way. Try again in a bit?";
  say1(line);
}

// -------------------------------------------------------------- replies ----
// The plaza on the top screen: who lives there and who holds a note up.
static void toPlaza(const Person* p, PlazaPerson* o) {
  memset(o, 0, sizeof *o);
  snprintf(o->id, sizeof o->id, "%s", p->id);
  snprintf(o->name, sizeof o->name, "%s", p->name);
  snprintf(o->look, sizeof o->look, "%s", p->look);
  snprintf(o->face, sizeof o->face, "%s", p->face);
  snprintf(o->bio, sizeof o->bio, "%s", p->bio);
  o->days = p->homeDays, o->under = p->homeUnder;
  for (int i = 0; i < nNotes; i++)
    if (notes[i].unread && !notes[i].group[0] && !strcmp(notes[i].from.id, p->id)) o->unread = true;
}

static void syncPlaza(void) {
  static PlazaPerson pf[100];
  static PlazaGroup pg[10];
  PlazaPerson pm;
  toPlaza(&me, &pm);
  snprintf(pm.look, sizeof pm.look, "%s", myLook);
  for (int i = 0; i < nFriends; i++) toPlaza(&friendList[i], &pf[i]);
  for (int i = 0; i < nGroups; i++) {
    snprintf(pg[i].id, sizeof pg[i].id, "%s", groupList[i].id);
    snprintf(pg[i].name, sizeof pg[i].name, "%s", groupList[i].name);
  }
  plazaSet(&pm, pf, nFriends, pg, nGroups);
}

bool friendsPlaza(void) { return token[0] && haveMe && screen != F_TAG && screen != F_START; }

static void gotReply(NetReply* r) {
  json_object* j = r->body ? json_tokener_parse(r->body) : NULL;
  if (r->status == 0 || r->status >= 300) {
    const char* code = r->status == 0 ? "offline" : jstr(j, "error");
    if (r->status == 401) {
      // The account is gone (left on another device, or removed): start over.
      token[0] = 0, haveMe = false, friendsLoaded = false;
      netSetToken("");
      saveIni();
      if (screen != F_TAG) screen = F_START;
    } else if (r->kind != R_INBOX && r->kind != R_DAYS && r->kind != R_READ && r->kind != R_PROFILE) {
      problem(code);
    }
    if (r->kind == R_PERSON) personLoaded = true;
    json_object_put(j);
    return;
  }
  switch (r->kind) {
    case R_SIGNUP: {
      snprintf(token, sizeof token, "%s", jstr(j, "token"));
      netSetToken(token);
      saveIni();
      parsePerson(j, &me), haveMe = true, syncPlaza();
      snprintf(myCode, sizeof myCode, "%s", jstr(j, "code"));
      snprintf(myRawName, sizeof myRawName, "%s", jstr(j, "name"));
      // The face goes in a second step, as the phone does it.
      json_object* b = json_object_new_object();
      json_object_object_add(b, "face", json_object_new_string(FACES[tagFace]));
      api(R_PATCH, 0, "PATCH", "/v1/me", b);
      uploadDays();
      fetchFriends();
      api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
      screen = F_HOME, scroll = 0;
      char line[220];
      snprintf(line, sizeof line, "You're in! Your friend code is %s. Give it to a friend, or tap ADD "
               "FRIEND to type theirs.", myCode);
      say1(line);
      moleHop();
      sfx(SFX_TROPHY);
      break;
    }
    case R_ME:
    case R_PATCH:
    case R_CODE: {
      int days = me.days, under = me.under, avg = me.average;
      parsePerson(j, &me), haveMe = true, syncPlaza();
      me.days = days, me.under = under, me.average = avg;
      snprintf(myCode, sizeof myCode, "%s", jstr(j, "code"));
      snprintf(myRawName, sizeof myRawName, "%s", jstr(j, "name"));
      if (r->kind == R_CODE) {
        char line[200];
        snprintf(line, sizeof line, "New code: %s. The old one doesn't work anymore, and your "
                 "friends stay friends.", myCode);
        say1(line);
      }
      if (r->kind == R_PATCH && r->arg == 1) say1("Name tag's all set, looking sharp!"), moleHop();
      break;
    }
    case R_PROFILE:
      say1(r->arg ? "Pinned! Friends see it when they tap you." : "Profile note's down.");
      fetchPerson(me.id);
      break;
    case R_FRIENDS: {
      json_object* m = jget(j, "me");
      if (m) {
        Person p;
        parsePerson(m, &p);
        me.days = p.days, me.under = p.under, me.average = p.average;
      }
      json_object* arr = jget(j, "friends");
      nFriends = 0;
      for (int i = 0; arr && i < (int)json_object_array_length(arr) && nFriends < 100; i++)
        parsePerson(json_object_array_get_idx(arr, i), &friendList[nFriends++]);
      friendsLoaded = true;
      syncPlaza();
      break;
    }
    case R_GROUPS: {
      json_object* arr = jget(j, "groups");
      nGroups = 0;
      for (int i = 0; arr && i < (int)json_object_array_length(arr) && nGroups < 10; i++) {
        json_object* g = json_object_array_get_idx(arr, i);
        Group* G = &groupList[nGroups++];
        snprintf(G->id, sizeof G->id, "%s", jstr(g, "id"));
        ascii(G->name, sizeof G->name, jstr(g, "name"));
        snprintf(G->code, sizeof G->code, "%s", jstr(g, "code"));
        G->members = jint(g, "members", 1), G->mine = jbool(g, "mine");
      }
      syncPlaza();
      break;
    }
    case R_NEWGROUP: {
      Group* G = &board;
      snprintf(G->id, sizeof G->id, "%s", jstr(j, "id"));
      ascii(G->name, sizeof G->name, jstr(j, "name"));
      snprintf(G->code, sizeof G->code, "%s", jstr(j, "code"));
      G->members = 1, G->mine = true;
      api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
      char line[220];
      snprintf(line, sizeof line, "%s is up! Its code is %s. Friends type it under JOIN GROUP.",
               G->name, G->code);
      say1(line);
      screen = F_BOARD, boardLoaded = false, scroll = 0;
      fetchBoard();
      break;
    }
    case R_BOARD: {
      snprintf(board.code, sizeof board.code, "%s", jstr(j, "code"));
      ascii(board.name, sizeof board.name, jstr(j, "name"));
      board.mine = jbool(j, "mine");
      json_object* arr = jget(j, "members");
      nBoard = 0;
      for (int i = 0; arr && i < (int)json_object_array_length(arr) && nBoard < 30; i++)
        parsePerson(json_object_array_get_idx(arr, i), &boardRows[nBoard++]);
      board.members = nBoard;
      boardLoaded = true;
      if (screen == F_BOARD && nBoard) {
        // The leader takes the top screen, like the podium's champion.
        shown = boardRows[0], showing = true;
        char line[220];
        bool mine = !strcmp(boardRows[0].id, me.id);
        if (!boardRows[0].days)
          snprintf(line, sizeof line, "Nobody's on the board yet this week. Fresh week, fresh dirt!");
        else if (mine)
          snprintf(line, sizeof line, "You're top of %s with %d day%s under goal! Keep it up, dig "
                   "dig!", board.name, me.under, me.under == 1 ? "" : "s");
        else
          snprintf(line, sizeof line, "%s is top of %s with %d day%s under goal this week!",
                   boardRows[0].name, board.name, boardRows[0].under,
                   boardRows[0].under == 1 ? "" : "s");
        sayAs(mine ? "MOLE" : boardRows[0].name, mine ? 0 : boardRows[0].pitch, line);
        moleHop();
        for (int i = 0; i < nBoard; i++)
          if (!strcmp(boardRows[i].id, me.id)) me.days = boardRows[i].days,
                                                 me.under = boardRows[i].under,
                                                 me.average = boardRows[i].average;
      }
      break;
    }
    case R_PERSON: {
      snprintf(personNote, sizeof personNote, "%s", jstr(j, "bio"));
      const char* d = jstr(j, "bioDrawing");
      personHasDrawing = d[0] && b64dec(d, personDrawing, DRAW_BYTES);
      personLoaded = true;
      if (screen == F_PERSON && personNote[0] && strcmp(shown.id, me.id)) {
        char clean[TEXT_MAX * 4 + 1];
        ascii(clean, sizeof clean, personNote);
        sayAs(shown.name, shown.pitch, clean);
      }
      break;
    }
    case R_INVITE: {
      inviteGroup = !strcmp(jstr(j, "kind"), "group");
      json_object* from = jget(j, "from");
      ascii(inviteFrom, sizeof inviteFrom, jstr(from, "name"));
      inviteAlready = jbool(j, "already");
      if (jbool(j, "self")) {
        problem("self");
        break;
      }
      json_object* g = jget(j, "group");
      ascii(inviteGroupName, sizeof inviteGroupName, jstr(g, "name"));
      inviteMembers = jint(g, "members", 0);
      Person p;
      parsePerson(from, &p);
      shown = p, showing = true;
      backTo = screen == F_INVITE ? backTo : screen;
      screen = F_INVITE;
      char line[220];
      if (inviteAlready)
        snprintf(line, sizeof line, inviteGroup ? "You're already in %s!" : "%s and you are already "
                 "friends!", inviteGroup ? inviteGroupName : inviteFrom);
      else if (inviteGroup)
        snprintf(line, sizeof line, "%s invited you to %s! Want to join?", inviteFrom, inviteGroupName);
      else
        snprintf(line, sizeof line, "%s wants to be friends! Want to?", inviteFrom);
      sayAs(p.name, p.pitch, line);
      break;
    }
    case R_ACCEPT: {
      bool group = !strcmp(jstr(j, "kind"), "group");
      char line[220];
      if (group) {
        json_object* g = jget(j, "group");
        snprintf(board.id, sizeof board.id, "%s", jstr(g, "id"));
        ascii(board.name, sizeof board.name, jstr(g, "name"));
        snprintf(line, sizeof line, "Welcome to %s! Let's see the board.", board.name);
        api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
        screen = F_BOARD, boardLoaded = false, scroll = 0;
        fetchBoard();
      } else {
        snprintf(line, sizeof line, "You and %s are friends now! Dig dig!", inviteFrom);
        fetchFriends();
        goHome();
      }
      say1(line);
      moleHop();
      sfx(SFX_TROPHY);
      break;
    }
    case R_SEND:
      say1(r->arg == TO_GROUP ? "Sent to the whole group! They'll see it next time they look."
                              : "Sent! I folded it up nice and neat for them.");
      sfx(SFX_CHIME);
      moleHop();
      break;
    case R_INBOX: {
      json_object* arr = jget(j, "notes");
      int fresh = 0;
      char who[72] = "";
      for (int i = 0; arr && i < (int)json_object_array_length(arr); i++) {
        json_object* o = json_object_array_get_idx(arr, i);
        int id = jint(o, "id", 0);
        bool known = false;
        for (int k = 0; k < nNotes; k++) known |= notes[k].id == id;
        if (known) continue;
        if (nNotes == NOTES_KEPT) memmove(notes, notes + 1, sizeof(Note) * --nNotes);
        readNote(o, &notes[nNotes], true);
        snprintf(who, sizeof who, "%s", notes[nNotes].from.name);
        nNotes++, fresh++;
      }
      if (fresh) {
        saveNotes();
        syncPlaza();
        sfx(SFX_CHIME);
        char line[200];
        if (fresh == 1) snprintf(line, sizeof line, "Psst! %s left you a note. It's under FRIENDS, then NOTES.", who);
        else snprintf(line, sizeof line, "Psst! %d new notes for you, under FRIENDS, then NOTES.", fresh);
        if (screen != F_NOTES) say1(line);
        else markRead();
      }
      break;
    }
    case R_UNFRIEND:
    case R_BLOCK:
      say1(r->kind == R_BLOCK ? "Blocked. They won't see you, and they won't be told."
                              : "Okay, you two aren't friends anymore.");
      fetchFriends();
      goHome();
      break;
    case R_REPORT:
      say1("Thanks for telling us. Someone looks at it within a day. You can block them too.");
      break;
    case R_BLOCKS: {
      json_object* arr = jget(j, "blocked");
      nBlocked = 0;
      for (int i = 0; arr && i < (int)json_object_array_length(arr) && nBlocked < 50; i++)
        parsePerson(json_object_array_get_idx(arr, i), &blockedList[nBlocked++]);
      break;
    }
    case R_UNBLOCK:
      api(R_BLOCKS, 0, "GET", "/v1/blocks", NULL);
      say1("Unblocked. They can find you again with your code.");
      break;
    case R_LEAVE:
      say1("You left the group. The board will miss you!");
      api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
      screen = F_GROUPS, showing = false, scroll = 0;
      break;
    case R_KICK:
      say1("They're out of the group, and the code won't let them back in.");
      screen = F_BOARD, boardLoaded = false;
      fetchBoard();
      break;
    case R_GROUPCODE: {
      snprintf(board.code, sizeof board.code, "%s", jstr(j, "code"));
      char line[200];
      snprintf(line, sizeof line, "New group code: %s. The old one stopped working, and everyone "
               "in the group stays.", board.code);
      say1(line);
      break;
    }
    case R_DELETE:
      token[0] = 0, haveMe = false, friendsLoaded = false, nFriends = nGroups = nNotes = 0;
      netSetToken("");
      saveIni();
      saveNotes();
      screen = F_START, showing = false;
      say1("Your name tag's gone, and everything with it. You can always make a new one.");
      break;
    default:
      break;
  }
  json_object_put(j);
}

// ------------------------------------------------------------------- api ----
void friendsInit(void) {
  loadIni();
  netInit();
  if (apiBase[0]) netSetBase(apiBase);
  netSetToken(token);
  loadNotes();
  if (token[0]) {
    screen = F_HOME;
    lastFriends = tick;
    api(R_ME, 0, "GET", "/v1/me", NULL);
    api(R_INBOX, 0, "GET", "/v1/inbox", NULL);
    lastInbox = tick;
  }
}

void friendsExit(void) { netExit(); }

void friendsSetLook(const char* key) {
  if (!strcmp(key, myLook)) return;
  snprintf(myLook, sizeof myLook, "%s", key);
  if (haveMe) syncPlaza();
  if (!haveMe || !strcmp(me.look, key)) return;
  snprintf(me.look, sizeof me.look, "%s", key);
  json_object* b = json_object_new_object();
  json_object_object_add(b, "look", json_object_new_string(key));
  api(R_PATCH, 0, "PATCH", "/v1/me", b);
}

void friendsUpdate(void) {
  NetReply r;
  while (netPoll(&r)) {
    gotReply(&r);
    free(r.body);
  }
  if (!token[0]) return;
  if (haveMe && strcmp(me.look, myLook) && myLook[0]) friendsSetLook(myLook);
  if (tick - lastInbox > 60 * 45) {
    lastInbox = tick;
    api(R_INBOX, 0, "GET", "/v1/inbox", NULL);
  }
  if (tick - lastDays > 60 * 60 * 20 || !lastDays) uploadDays();
  if (screen == F_HOME && tick - lastFriends > 60 * 120) fetchFriends();
  if (armed >= 0 && tick - armedAt > 60 * 4) armed = -1;
}

int friendsUnread(void) {
  int n = 0;
  for (int i = 0; i < nNotes; i++) n += notes[i].unread;
  return n;
}

void friendsOpen(void) {
  scroll = 0, armed = -1;
  if (!token[0]) {
    screen = F_START, showing = false;
    say1(introSeen ? "Back to make your name tag?"
                   : "Friends! Your Mole meets your friends' Moles, from a phone or a 3DS. Make a "
                     "name tag to start, dig dig!");
    introSeen = true;
    saveIni();
    return;
  }
  if (screen == F_DRAW || screen == F_TAG) return;  // pick up where you were
  goHome();
  fetchFriends();
  api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
  api(R_INBOX, 0, "GET", "/v1/inbox", NULL);
  lastInbox = tick;
  int unread = friendsUnread();
  if (unread) {
    char line[120];
    snprintf(line, sizeof line, "You've got %d note%s waiting! Tap NOTES.", unread, unread == 1 ? "" : "s");
    say1(line);
  } else {
    say1("Here's the gang! Tap a Mole to see their week, or write them a note.");
  }
}

bool friendsTop(Look* look, Mood* mood) {
  if (screen == F_TAG) {
    lookParse(myLook, look);
    *mood = faceMood(FACES[tagFace]);
    return true;
  }
  // Mole's own lines (a thanks, a code) come from your Mole.
  if (!strcmp(speakerName(), "MOLE")) return false;
  if (!showing || !(screen == F_PERSON || screen == F_BOARD || screen == F_NOTES || screen == F_INVITE))
    return false;
  lookParse(shown.look, look);
  *mood = faceMood(shown.face);
  return true;
}

// ---------------------------------------------------------------- drawing ----
static bool button(int x, int y, int w, int h, const char* label, bool red) {
  bool t = hit(x - 2, y - 2, w + 4, h + 4);
  box(x, y, w, h, red ? C_BAND : C_CREAM, t);
  text(x + w / 2, y + (h - 9) / 2 + t, label, red ? C_CREAM : C_INK, ALIGN_CENTER);
  if (t) sfx(SFX_TAP);
  return t;
}

// A button that asks once: the first tap turns it into "SURE?".
static bool risky(int id, int x, int y, int w, int h, const char* label) {
  bool sure = armed == id;
  if (!button(x, y, w, h, sure ? "SURE?" : label, sure)) return false;
  if (sure) {
    armed = -1;
    return true;
  }
  armed = id, armedAt = tick;
  return false;
}

static bool backButton(void) {
  bool t = hit(BOT_W - 66, 4, 58, 20);
  box(BOT_W - 64, 6, 54, 16, C_CREAM, t);
  text(BOT_W - 37, 9 + t, "BACK", C_MUTED, ALIGN_CENTER);
  if (t) sfx(SFX_TAB);
  return t;
}

static void loading(int x, int y) {
  if (!netBusy()) return;
  static const char* W = "LOADING...";
  for (int i = 0; W[i]; i++) {
    char c[2] = {W[i], 0};
    int bob = ((tick / 4 + 10 - i) % 10) < 2 ? -2 : 0;
    x += text(x, y + bob, c, C_MUTED, ALIGN_LEFT);
  }
}

// Someone's own Mole in their look and face, standing with his feet at
// (fx, fy), [k] screen px a half-size sprite px (plaza_mole.c's frames).
// [crowned] swaps his hat for the looks' crown, like the app's champion.
static void ownMoleAs(const Person* p, float fx, float fy, float k, bool crowned) {
  const char* look = !strcmp(p->id, me.id) ? myLook : p->look;
  char key[64];
  if (crowned) {
    Look l, c;
    lookParse(look, &l);
    lookParse("chestnut/red/crown", &c);
    l.hat = c.hat;
    lookKey(&l, key, sizeof key);
    look = key;
  }
  char sheet[24];
  snprintf(sheet, sizeof sheet, "idle_%s", FACES[faceIndex(p->face)]);
  // His middle is at x 80 of the half-size canvas, his feet at 94.
  if (!plazaMoleDraw(look, sheet, 0, fx + 14 * k, fy, k, true))
    plazaMoleDraw(look, "idle_proud", 0, fx + 14 * k, fy, k, true);
}

static void ownMole(const Person* p, float fx, float fy, float k) { ownMoleAs(p, fx, fy, k, false); }

// Their Mole as a bust, from mid body to over his head, on a tile of their
// colour: the lists' portrait (the app's busts).
static void bust(const Person* p, int x, int y) {
  rect(x, y, 48, 48, C_INK);
  rect(x + 1, y + 1, 46, 46, RGB(0xD3, 0xED, 0xB2));
  rect(x + 1, y + 30, 46, 17, RGB(0xB5, 0xDC, 0x8C));
  clipInside(x + 1, y + 1, 46, 46);
  ownMole(p, x + 24, y + 50, 0.66f);
  clipRestore();
}

static void personRow(const Person* p, int place, int x, int y, int w, bool you) {
  u32 c = personColor(p->look);
  rect(x, y, w, 50, you ? C_CREAM : C_CREAM_D);
  rect(x, y, 4, 50, c);
  if (you) rect(x, y, w, 2, C_BAND), rect(x, y + 48, w, 2, C_BAND);
  int tx = x + 8;
  if (place) {
    char b[8];
    snprintf(b, sizeof b, "%d", place);
    textBig(tx + 10, y + 16, b, place <= 3 ? C_CHESTNUT : C_MUTED, 2, ALIGN_CENTER);
    tx += 24;
  }
  bust(p, tx, y + 1);
  text(tx + 54, y + 10, you ? "YOU" : p->name, C_INK, ALIGN_LEFT);
  char wl[64];
  weekLine(p, wl, sizeof wl);
  text(tx + 54, y + 27, wl, C_MUTED, ALIGN_LEFT);
}

static void drawStart(void) {
  section(4, 4, BOT_W - 8, 200, "FRIENDS");
  textWrap(14, 26, BOT_W - 30,
           "Make a name tag and your Mole joins your friends' Moles, on their phones or their "
           "3DS. You see each other's weeks, race on group boards and send notes you draw "
           "yourself.", C_INK, -1);
  textWrap(14, 108, BOT_W - 30,
           "Friends see your name, your Mole, your days under your limit and your minutes a day, "
           "never which games.", C_MUTED, -1);
  if (button(60, 164, 200, 28, "MAKE MY NAME TAG", true)) startTag(true);
}

static void drawTag(void) {
  section(4, 4, BOT_W - 8, 200, tagNew ? "YOUR NAME TAG" : "CHANGE NAME TAG");
  if (backButton()) {
    if (token[0]) goHome();
    else screen = F_START;
    return;
  }
  text(14, 30, "NAME", C_MUTED, ALIGN_LEFT);
  char shownName[72];
  ascii(shownName, sizeof shownName, tagName);
  bool t = hit(60, 24, 246, 22);
  box(62, 26, 242, 20, C_CREAM, t);
  text(70, 31 + t, tagName[0] ? shownName : "Tap to write your name", tagName[0] ? C_INK : C_MUTED, ALIGN_LEFT);
  if (t) sfx(SFX_TAP), askKb = KB_NAME;
  text(14, 58, "FACE", C_MUTED, ALIGN_LEFT);
  for (int i = 0; i < 6; i++) {
    int x = 62 + (i % 3) * 82, y = 52 + (i / 3) * 24;
    bool on = i == tagFace;
    bool tt = hit(x - 1, y - 1, 78, 22);
    box(x, y, 76, 20, on ? C_BAND : C_CREAM, tt || on);
    text(x + 38, y + 5 + (tt || on), FACE_NAMES[i], on ? C_CREAM : C_INK, ALIGN_CENTER);
    if (tt && !on) tagFace = i, sfx(SFX_TAB), moleHop();
  }
  text(14, 112, "VOICE", C_MUTED, ALIGN_LEFT);
  slider(62, 106, 242, 19, tagPitch + 12, 2);
  if (hit(58, 100, 250, 32)) {
    int idx = (tapX - 62) * 19 / 242;
    if (idx < 0) idx = 0;
    if (idx > 18) idx = 18;
    tagPitch = idx - 12;
    sayAs(tagName[0] ? shownName : "YOU", tagPitch, "Hiya! This is how I sound!");
  }
  text(62, 134, "DEEP", C_MUTED, ALIGN_LEFT);
  text(304, 134, "HIGH", C_MUTED, ALIGN_RIGHT);
  textWrap(14, 150, BOT_W - 30, "Making a name tag means you agree to the rules at "
           "controlmole.app/terms", C_MUTED, -1);
  if (button(80, 176, 160, 24, tagNew ? "MAKE IT" : "SAVE", true)) {
    if (!tagName[0]) {
      say1("Your name tag needs a name! Tap the box up top.");
      return;
    }
    if (tagNew) {
      json_object* b = json_object_new_object();
      json_object_object_add(b, "name", json_object_new_string(tagName));
      json_object_object_add(b, "look", json_object_new_string(myLook));
      json_object_object_add(b, "pitch", json_object_new_int(tagPitch));
      api(R_SIGNUP, 0, "POST", "/v1/signup", b);
    } else {
      json_object* b = json_object_new_object();
      json_object_object_add(b, "name", json_object_new_string(tagName));
      json_object_object_add(b, "face", json_object_new_string(FACES[tagFace]));
      json_object_object_add(b, "pitch", json_object_new_int(tagPitch));
      api(R_PATCH, 1, "PATCH", "/v1/me", b);
      goHome();
    }
  }
}

// The friends list scrolls under the buttons; you're in it at your place.
static int homeRows(const Person** out) {
  int n = 0;
  bool placed = false;
  for (int i = 0; i < nFriends; i++) {
    if (!placed && haveMe && rankCmp(&me, &friendList[i]) <= 0) out[n++] = &me, placed = true;
    out[n++] = &friendList[i];
  }
  if (!placed && haveMe) out[n++] = &me;
  return n;
}

static void drawHome(void) {
  section(4, 4, BOT_W - 8, 200, "FRIENDS");
  loading(BOT_W - 82, 11);
  if (button(10, 22, 72, 20, "ADD FRIEND", false)) askKb = KB_CODE;
  if (button(86, 22, 72, 20, "GROUPS", false)) {
    screen = F_GROUPS, scroll = 0;
    api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
    say1(nGroups ? "Your groups! Tap one to see this week's board."
                 : "Groups race each other on a board every week. Start one, or join with a code!");
  }
  char nb[16];
  int unread = friendsUnread();
  snprintf(nb, sizeof nb, unread ? "NOTES %d" : "NOTES", unread);
  if (button(162, 22, 72, 20, nb, unread > 0)) {
    screen = F_NOTES, scroll = 0, noteAt = -1, showing = false;
    markRead();
    if (nNotes) openNote(nNotes - 1);
    else say1("No notes yet. Write one to a friend and maybe they'll write back!");
  }
  if (button(238, 22, 72, 20, "ME", false) && haveMe) showPerson(&me, false, false);
  const Person* rows[101];
  int n = homeRows(rows);
  if (!friendsLoaded) return;
  if (n <= 1) {
    char line[220];
    snprintf(line, sizeof line, "No friends yet! Give a friend your code, %s, or tap ADD and "
             "type theirs.", myCode[0] ? myCode : "...");
    textWrap(14, 112, BOT_W - 30, line, C_MUTED, -1);
  }
  const int top = 48, viewH = 154, rowH = 52;
  int maxScroll = n * rowH - viewH;
  if (scroll > maxScroll) scroll = maxScroll > 0 ? maxScroll : 0;
  clipBottom(5, top, BOT_W - 10, viewH);
  for (int i = 0; i < n && n > 1; i++) {
    int y = top + i * rowH - scroll;
    if (y + rowH < top || y > top + viewH) continue;
    bool you = rows[i] == &me;
    personRow(rows[i], i + 1, 10, y, BOT_W - 20, you);
    if (hit(10, y, BOT_W - 20, 50) && tapY >= top) {
      sfx(SFX_TAP);
      showPerson(rows[i], !you, false);
    }
  }
  if (n == 1) personRow(&me, 0, 10, top + 2, BOT_W - 20, true);
  noClip();
}

static void noteCard(int x, int y, const char* name, const char* look, const char* textLine,
                     const u8* drawing, bool hasDrawing, int scale) {
  int w = DRAW_W * scale + 8, h = DRAW_H * scale + 8;
  rect(x - 1, y - 1, w + 2, h + 2, C_INK);
  rect(x, y, w, h, RGB(0xFF, 0xFF, 0xFF));
  for (int ly = y + 4 + 8 * scale; ly < y + h - 2; ly += 8 * scale)
    rect(x + 2, ly, w - 4, 1, RGB(0xC8, 0xDC, 0xF0));
  if (hasDrawing) drawBits(x + 4, y + 4, drawing, scale, C_INK);
  int tw = 0;
  if (name) {
    tw = textWidth(name) + 10;
    rect(x, y, tw, 14, personColor(look));
    text(x + 5, y + 3, name, C_CREAM, ALIGN_LEFT);
  }
  if (textLine && textLine[0]) {
    char clean[TEXT_MAX * 4 + 1];
    ascii(clean, sizeof clean, textLine);
    // The line runs on from the tab, then across the ruled lines.
    int room = w - tw - 10, cut = 0;
    char first[TEXT_MAX * 4 + 1];
    for (int i = 1; clean[i - 1]; i++) {
      if (clean[i] && clean[i] != ' ') continue;
      snprintf(first, i + 1, "%s", clean);
      if (textWidth(first) > room) break;
      cut = i;
    }
    snprintf(first, cut + 1, "%s", clean);
    text(x + tw + 4, y + 3, first, C_INK, ALIGN_LEFT);
    const char* rest = clean + cut;
    while (*rest == ' ') rest++;
    // A small card's ruled lines are closer than a line of text, so it gets a full line.
    if (*rest) textWrap(x + 5, y + 3 + (8 * scale < LINE_H ? LINE_H : 8 * scale), w - 10, rest, C_INK, -1);
  }
}

static void drawPerson(void) {
  bool self = !strcmp(shown.id, me.id);
  section(4, 4, BOT_W - 8, 200, self ? "YOU" : shown.name);
  if (backButton()) {
    screen = backTo == F_BOARD ? F_BOARD : F_HOME;
    if (screen == F_BOARD && nBoard) shown = boardRows[0];
    else showing = false;
    armed = -1;
    return;
  }
  char wl[64];
  weekLine(&shown, wl, sizeof wl);
  text(14, 26, wl, C_INK, ALIGN_LEFT);
  if (self) {
    char c[40];
    snprintf(c, sizeof c, "FRIEND CODE  %s", myCode);
    text(14, 42, c, C_CHESTNUT, ALIGN_LEFT);
    if (button(BOT_W - 96, 38, 82, 18, "NEW CODE", false)) api(R_CODE, 0, "POST", "/v1/me/code", NULL);
  }
  // Their profile note, on a card like a note's.
  if (personLoaded && (personNote[0] || personHasDrawing))
    noteCard(BOT_W / 2 - 68, 62, NULL, shown.look, personNote, personDrawing, personHasDrawing, 1);
  else if (personLoaded)
    text(BOT_W / 2, 100, self ? "No profile note yet." : "No profile note.", C_MUTED, ALIGN_CENTER);
  else
    loading(BOT_W / 2 - 30, 100);
  const int y = 176, w = 72;
  if (self) {
    if (button(10, y, w, 22, "NAME TAG", false)) startTag(false);
    if (button(86, y, w, 22, "NOTE", false)) startDraft(TO_PROFILE, me.id, "MY PROFILE");
    if (button(162, y, w, 22, "BLOCKED", false)) {
      screen = F_BLOCKED, scroll = 0;
      api(R_BLOCKS, 0, "GET", "/v1/blocks", NULL);
      say1("Moles you blocked. Tap UNBLOCK to let one find you again.");
    }
    if (risky(1, 238, y, w, 22, "LEAVE")) api(R_DELETE, 0, "DELETE", "/v1/me", NULL);
    if (armed == 1) text(BOT_W / 2, 160, "Deletes your name tag, friends and notes", C_BAND, ALIGN_CENTER);
    return;
  }
  char path[96];
  if (personIsFriend) {
    if (button(10, y, w, 22, "WRITE", true)) startDraft(TO_FRIEND, shown.id, shown.name);
    if (risky(2, 86, y, w, 22, "UNFRIEND")) {
      snprintf(path, sizeof path, "/v1/friends/%s", shown.id);
      api(R_UNFRIEND, 0, "DELETE", path, NULL);
    }
  } else if (personInGroup && board.mine) {
    if (risky(5, 10, y, 148, 22, "TAKE OUT OF GROUP")) {
      snprintf(path, sizeof path, "/v1/groups/%s/members/%s", board.id, shown.id);
      api(R_KICK, 0, "DELETE", path, NULL);
    }
  }
  if (risky(3, 162, y, w, 22, "BLOCK")) {
    json_object* b = json_object_new_object();
    json_object_object_add(b, "id", json_object_new_string(shown.id));
    api(R_BLOCK, 0, "POST", "/v1/blocks", b);
  }
  if (risky(4, 238, y, w, 22, "REPORT")) {
    json_object* b = json_object_new_object();
    json_object_object_add(b, "id", json_object_new_string(shown.id));
    api(R_REPORT, 0, "POST", "/v1/reports", b);
  }
}

static void drawGroups(void) {
  section(4, 4, BOT_W - 8, 200, "GROUPS");
  if (backButton()) {
    goHome();
    return;
  }
  loading(BOT_W - 140, 11);
  if (button(10, 24, 146, 22, "NEW GROUP", true)) askKb = KB_GROUP;
  if (button(164, 24, 146, 22, "JOIN WITH A CODE", false)) askKb = KB_CODE;
  if (!nGroups) {
    textWrap(14, 70, BOT_W - 30, "No groups yet. Start one for your family, your class or your "
             "gaming crew, and see who keeps their week best.", C_MUTED, -1);
    return;
  }
  for (int i = 0; i < nGroups; i++) {
    int y = 54 + i * 30 - scroll;
    if (y < 50 || y > 180) continue;
    Group* g = &groupList[i];
    bool t = hit(10, y, BOT_W - 20, 28);
    box(10, y, BOT_W - 20, 26, C_CREAM, t);
    text(18, y + 8 + t, g->name, C_INK, ALIGN_LEFT);
    char m[24];
    snprintf(m, sizeof m, "%d Mole%s", g->members, g->members == 1 ? "" : "s");
    text(BOT_W - 18, y + 8 + t, m, C_MUTED, ALIGN_RIGHT);
    if (t) {
      sfx(SFX_TAP);
      board = *g, boardLoaded = false, nBoard = 0, scroll = 0;
      screen = F_BOARD;
      fetchBoard();
      plazaGoTo(g->id);
    }
  }
}

// A molehill podium: 2, 1, 3, with each one's own Mole on top and the
// crown on the champion. [base] is the hills' foot.
static void podium(int x, int base, int h, int place, const Person* p) {
  const u32 FILL[3] = {RGB(0xF0, 0xC0, 0x30), RGB(0xC8, 0xC8, 0xD8), RGB(0xC8, 0x80, 0x48)};
  box(x, base - h, 64, h + 2, FILL[place - 1], false);
  char b[4];
  snprintf(b, sizeof b, "%d", place);
  textBig(x + 32, base - h + (h - 16) / 2, b, C_INK, 2, ALIGN_CENTER);
  if (!p) return;
  // The champion hops now and then, like the app's.
  int hop = place == 1 && (tick % 240) < 20 ? (int)(sinf((tick % 240) * 3.14159f / 20) * 10) : 0;
  // Their own Mole stands on the hill, and the champion wears the crown.
  ownMoleAs(p, x + 32, base - h + 3 - hop, 0.6f, place == 1);
}

static void drawBoard(void) {
  section(4, 4, BOT_W - 8, 200, board.name);
  if (backButton()) {
    screen = F_GROUPS, showing = false, scroll = 0;
    api(R_GROUPS, 0, "GET", "/v1/groups", NULL);
    return;
  }
  if (!boardLoaded) {
    loading(BOT_W / 2 - 30, 100);
    return;
  }
  if (button(10, 22, 72, 20, "NOTE", true)) startDraft(TO_GROUP, board.id, board.name);
  if (button(86, 22, 72, 20, "CODE", false)) {
    char line[200];
    snprintf(line, sizeof line, "The group code is %s. Friends type it under JOIN WITH A CODE, on a "
             "phone or a 3DS.", board.code);
    say1(line);
  }
  if (board.mine && button(162, 22, 72, 20, "NEW CODE", false)) {
    char path[64];
    snprintf(path, sizeof path, "/v1/groups/%s/code", board.id);
    api(R_GROUPCODE, 0, "POST", path, NULL);
  }
  if (risky(6, 238, 22, 72, 20, "LEAVE")) {
    char path[64];
    snprintf(path, sizeof path, "/v1/groups/%s/me", board.id);
    api(R_LEAVE, 0, "DELETE", path, NULL);
  }
  const int top = 46, viewH = 156;
  clipBottom(5, top, BOT_W - 10, viewH);
  // The podium: 2, 1, 3, then a band for everyone.
  static const int PX[3] = {128, 60, 196}, PH[3] = {40, 28, 20};
  int base = top + 100 - scroll;
  podium(60, base, PH[1], 2, nBoard > 1 ? &boardRows[1] : NULL);
  podium(128, base, PH[0], 1, nBoard > 0 ? &boardRows[0] : NULL);
  podium(196, base, PH[2], 3, nBoard > 2 ? &boardRows[2] : NULL);
  for (int i = 0; i < 3 && i < nBoard; i++)
    if (hit(PX[i], base - PH[i] - 56, 64, PH[i] + 56) && tapY >= top)
      sfx(SFX_TAP), showPerson(&boardRows[i], false, true);
  const int rowH = 52, first = base + 8;
  int maxScroll = (first + scroll - top) + nBoard * rowH - viewH;
  if (scroll > maxScroll) scroll = maxScroll > 0 ? maxScroll : 0;
  for (int i = 0; i < nBoard; i++) {
    int y = first + i * rowH;
    if (y + rowH < top || y > top + viewH) continue;
    bool you = !strcmp(boardRows[i].id, me.id);
    personRow(&boardRows[i], i + 1, 10, y, BOT_W - 20, you);
    if (hit(10, y, BOT_W - 20, 50) && tapY >= top) {
      sfx(SFX_TAP);
      bool isFriend = false;
      for (int k = 0; k < nFriends; k++) isFriend |= !strcmp(friendList[k].id, boardRows[i].id);
      showPerson(you ? &me : &boardRows[i], isFriend, !you);
    }
  }
  noClip();
}

static void drawNotes(void) {
  section(4, 4, BOT_W - 8, 200, "NOTES");
  if (backButton()) {
    goHome();
    return;
  }
  if (!nNotes) {
    textWrap(14, 40, BOT_W - 30, "No notes yet. Tap a friend and WRITE to send one!", C_MUTED, -1);
    return;
  }
  if (noteAt >= 0 && noteAt < nNotes) {
    Note* n = &notes[noteAt];
    bool group = n->group[0];
    if (button(10, 22, 96, 20, "REPLY", true)) {
      if (group) {
        for (int i = 0; i < nGroups; i++)
          if (!strcmp(groupList[i].name, n->group)) startDraft(TO_GROUP, groupList[i].id, n->group);
      } else {
        startDraft(TO_FRIEND, n->from.id, n->from.name);
      }
    }
    if (group) {
      char g[100];
      snprintf(g, sizeof g, "to %s", n->group);
      text(116, 27, g, C_MUTED, ALIGN_LEFT);
    }
  }
  // Newest first, a card each.
  const int top = 46, viewH = 156, cardH = 150;
  int maxScroll = nNotes * cardH - viewH;
  if (scroll > maxScroll) scroll = maxScroll > 0 ? maxScroll : 0;
  clipBottom(5, top, BOT_W - 10, viewH);
  for (int k = 0; k < nNotes; k++) {
    int i = nNotes - 1 - k, y = top + 4 + k * cardH - scroll;
    if (y + cardH < top || y > top + viewH) continue;
    noteCard(BOT_W / 2 - 132, y, notes[i].from.name, notes[i].from.look, notes[i].text,
             notes[i].drawing, notes[i].hasDrawing, 2);
    if (i == noteAt) rect(BOT_W / 2 - 138, y, 3, 136, C_BAND);
    if (hit(BOT_W / 2 - 132, y, 264, 136) && tapY >= top) sfx(SFX_TAP), openNote(i);
  }
  noClip();
}

#define CANVAS_X 28
#define CANVAS_Y 26

static void drawCompose(void) {
  // The dark bar saying who it's for.
  rect(4, 4, BOT_W - 8, 18, C_INK);
  char to[120];
  snprintf(to, sizeof to, draftTo == TO_PROFILE ? "MY PROFILE NOTE" : "TO %s", draftName);
  text(10, 9, to, RGB(0xF8, 0xD8, 0x48), ALIGN_LEFT);
  bool back = hit(BOT_W - 60, 2, 56, 22);
  text(BOT_W - 12, 9, "BACK", back ? C_BAND : C_CREAM, ALIGN_RIGHT);
  if (back) {
    sfx(SFX_TAB);
    screen = backTo;
    lastPX = -1;
    return;
  }
  noteCard(CANVAS_X - 4, CANVAS_Y - 4, NULL, "", draftText, draft, true, 2);
  // Drawing follows the stylus while it's down.
  if (touching) {
    touchPosition tp;
    hidTouchRead(&tp);
    int dx = (tp.px - CANVAS_X) / 2, dy = (tp.py - CANVAS_Y) / 2;
    if (tp.px >= CANVAS_X && tp.px < CANVAS_X + 256 && tp.py >= CANVAS_Y && tp.py < CANVAS_Y + 128) {
      if (lastPX >= 0) stroke(lastPX, lastPY, dx, dy);
      else brush(dx, dy);
      lastPX = dx, lastPY = dy;
    } else {
      lastPX = -1;
    }
  } else {
    lastPX = -1;
  }
  static const char* TOOLS[4] = {"PEN", "BIG PEN", "ERASER", "TYPE"};
  for (int i = 0; i < 4; i++) {
    int x = 8 + i * 62;
    bool on = i == pen;
    bool t = hit(x - 1, 160, 60, 20);
    box(x, 160, 58, 18, on && i < 3 ? C_BAND : C_CREAM, t || (on && i < 3));
    text(x + 29, 164 + (t || on), TOOLS[i], on && i < 3 ? C_CREAM : C_INK, ALIGN_CENTER);
    if (t) {
      sfx(SFX_TAP);
      if (i == 3) askKb = KB_TEXT;
      else pen = i;
    }
  }
  if (button(256, 160, 56, 18, "CLEAR", false)) memset(draft, 0, sizeof draft), draftText[0] = 0;
  if (button(60, 184, 200, 20, draftTo == TO_PROFILE ? "PIN IT" : "SEND", true)) {
    bool empty = drawingEmpty(draft);
    if (empty && !draftText[0] && draftTo != TO_PROFILE) {
      say1("It's blank! Draw something or tap TYPE first.");
      return;
    }
    json_object* b = json_object_new_object();
    json_object_object_add(b, draftTo == TO_PROFILE ? "bio" : "text", json_object_new_string(draftText));
    char enc[DRAW_BYTES * 4 / 3 + 8];
    b64enc(draft, DRAW_BYTES, enc);
    json_object_object_add(b, draftTo == TO_PROFILE ? "bioDrawing" : "drawing",
                           empty ? NULL : json_object_new_string(enc));
    if (draftTo == TO_PROFILE) {
      api(R_PROFILE, !empty || draftText[0], "PATCH", "/v1/me", b);
      screen = F_PERSON;
    } else {
      json_object_object_add(b, draftTo == TO_GROUP ? "group" : "to", json_object_new_string(draftId));
      api(R_SEND, draftTo, "POST", "/v1/messages", b);
      screen = backTo == F_DRAW ? F_HOME : backTo;
    }
  }
}

static void drawInvite(void) {
  section(4, 4, BOT_W - 8, 200, inviteGroup ? "JOIN A GROUP" : "ADD A FRIEND");
  char line[220];
  if (inviteGroup)
    snprintf(line, sizeof line, "%s invited you to %s, with %d Mole%s in it.", inviteFrom,
             inviteGroupName, inviteMembers, inviteMembers == 1 ? "" : "s");
  else
    snprintf(line, sizeof line, "%s wants to be friends.", inviteFrom);
  textWrap(14, 40, BOT_W - 30, line, C_INK, -1);
  if (inviteAlready) {
    if (button(100, 150, 120, 26, "OKAY", true)) goHome();
    return;
  }
  if (button(30, 150, 120, 26, "YES!", true)) {
    char path[48];
    snprintf(path, sizeof path, "/v1/invites/%s", inviteCode);
    api(R_ACCEPT, 0, "POST", path, NULL);
  }
  if (button(170, 150, 120, 26, "NO THANKS", false)) {
    say1("No worries, maybe another time.");
    screen = backTo == F_GROUPS ? F_GROUPS : F_HOME, showing = false;
  }
}

static void drawBlocked(void) {
  section(4, 4, BOT_W - 8, 200, "BLOCKED MOLES");
  if (backButton()) {
    showPerson(&me, false, false);
    return;
  }
  if (!nBlocked) {
    text(14, 40, "Nobody's blocked.", C_MUTED, ALIGN_LEFT);
    return;
  }
  for (int i = 0; i < nBlocked && i < 6; i++) {
    int y = 30 + i * 28;
    text(14, y + 6, blockedList[i].name, C_INK, ALIGN_LEFT);
    if (button(BOT_W - 100, y, 86, 22, "UNBLOCK", false)) {
      char path[64];
      snprintf(path, sizeof path, "/v1/blocks/%s", blockedList[i].id);
      api(R_UNBLOCK, 0, "DELETE", path, NULL);
    }
  }
}

void friendsDraw(void) {
  switch (screen) {
    case F_START: drawStart(); break;
    case F_TAG: drawTag(); break;
    case F_HOME: drawHome(); break;
    case F_PERSON: drawPerson(); break;
    case F_GROUPS: drawGroups(); break;
    case F_BOARD: drawBoard(); break;
    case F_NOTES: drawNotes(); break;
    case F_DRAW: drawCompose(); break;
    case F_INVITE: drawInvite(); break;
    case F_BLOCKED: drawBlocked(); break;
  }
}

bool friendsScrolls(void) {
  return screen == F_HOME || screen == F_BOARD || screen == F_NOTES || screen == F_GROUPS;
}

void friendsScroll(int dy) {
  scroll -= dy;
  if (scroll < 0) scroll = 0;
}

void friendsInput(u32 down, u32 repeat) {
  if (down & KEY_B) {
    sfx(SFX_TAB);
    switch (screen) {
      case F_DRAW: screen = backTo, lastPX = -1; break;
      case F_PERSON:
        screen = backTo == F_BOARD ? F_BOARD : F_HOME;
        if (screen == F_BOARD && nBoard) shown = boardRows[0];
        else showing = false;
        break;
      case F_BOARD: screen = F_GROUPS, showing = false, scroll = 0; break;
      case F_BLOCKED: showPerson(&me, false, false); break;
      case F_TAG: screen = token[0] ? F_HOME : F_START; break;
      case F_START: break;
      default: goHome(); break;
    }
  }
  if (friendsScrolls()) {
    if (repeat & KEY_DOWN) scroll += 26;
    if (repeat & KEY_UP) scroll = scroll > 26 ? scroll - 26 : 0;
  }
}

// ---------------------------------------------------------------- keyboard ----
void friendsBetweenFrames(void) {
  Keyboard k = askKb;
  askKb = KB_NONE;
  if (k == KB_NONE) return;
  SwkbdState kb;
  char out[TEXT_MAX * 4 + 1];
  if (k == KB_NAME) {
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, NAME_MAX);
    swkbdSetHintText(&kb, "Your name on Friends");
    swkbdSetInitialText(&kb, tagName);
    swkbdSetValidation(&kb, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (swkbdInputText(&kb, out, sizeof out) == SWKBD_BUTTON_CONFIRM) {
      snprintf(tagName, sizeof tagName, "%s", out);
      char shownName[72];
      ascii(shownName, sizeof shownName, tagName);
      char line[120];
      snprintf(line, sizeof line, "Nice to meet you, %s!", shownName);
      say1(line);
    }
  } else if (k == KB_GROUP) {
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, 20);
    swkbdSetHintText(&kb, "The group's name");
    swkbdSetValidation(&kb, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (swkbdInputText(&kb, out, sizeof out) == SWKBD_BUTTON_CONFIRM) {
      json_object* b = json_object_new_object();
      json_object_object_add(b, "name", json_object_new_string(out));
      api(R_NEWGROUP, 0, "POST", "/v1/groups", b);
    }
  } else if (k == KB_CODE) {
    swkbdInit(&kb, SWKBD_TYPE_QWERTY, 2, 64);
    swkbdSetHintText(&kb, "A friend's or a group's code");
    swkbdSetValidation(&kb, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (swkbdInputText(&kb, out, sizeof out) == SWKBD_BUTTON_CONFIRM) {
      // A whole invite link works too: the code is its last part.
      const char* c = strrchr(out, '/');
      c = c ? c + 1 : out;
      int n = 0;
      for (; *c && n < 12; c++)
        if (isalnum((unsigned char)*c)) inviteCode[n++] = toupper((unsigned char)*c);
      inviteCode[n] = 0;
      if (n < 4) {
        problem("no_invite");
        return;
      }
      char path[48];
      snprintf(path, sizeof path, "/v1/invites/%s", inviteCode);
      api(R_INVITE, 0, "GET", path, NULL);
    }
  } else if (k == KB_TEXT) {
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, TEXT_MAX);
    swkbdSetHintText(&kb, "Write a line on the note");
    swkbdSetInitialText(&kb, draftText);
    swkbdSetFeatures(&kb, SWKBD_PREDICTIVE_INPUT);
    if (swkbdInputText(&kb, out, sizeof out) == SWKBD_BUTTON_CONFIRM)
      snprintf(draftText, sizeof draftText, "%s", out);
  }
}
