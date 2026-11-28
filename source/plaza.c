#include "plaza.h"

#include <citro2d.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"
#include "gen_plaza.h"
#include "plaza_mole.h"
#include "sound.h"
#include "ui.h"

// A colour as a constant (citro2d's C2D_Color32 is a function).
#define K(r, g, b) ((u32)(r) | (u32)(g) << 8 | (u32)(b) << 16 | 0xFF000000u)

// --------------------------------------------------------------- camera ----
// The phone app's PlazaCamera (plaza_camera.dart): the ground rolls away
// like a log under a camera behind and above your Mole that never turns,
// only follows. x is across, s away from you, metres.
typedef struct { float x, y, z; } V3;
static inline V3 v3(float x, float y, float z) { return (V3){x, y, z}; }
static inline V3 vadd(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline V3 vsub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline V3 vmul(V3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
static inline float vdot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Tuned for the 400 x 240 top screen: a little lower and nearer than the
// phone's tall one, so the sky and the far hills still show over the town.
#define CAM_RADIUS 26.0f
#define CAM_PITCH (27.0f * M_PI / 180)
#define CAM_ACROSS (40.0f * M_PI / 180)
#define CAM_DISTANCE 12.0f
#define CAM_AHEAD 1.5f
#define CAM_FLAT 1.2f
#define SCR_W 400.0f
#define SCR_HF 240.0f

typedef struct {
  float focus, focusX, focal;
  V3 fwd, up, eye;
} Cam;

static Cam cam;

static void camAt(float focus) {
  cam.focus = focus, cam.focusX = 0;
  cam.focal = SCR_W / 2 / tanf(CAM_ACROSS / 2);
  cam.fwd = v3(0, cosf(CAM_PITCH), -sinf(CAM_PITCH));
  cam.up = v3(0, sinf(CAM_PITCH), cosf(CAM_PITCH));
  cam.eye = vsub(v3(cam.focusX, CAM_AHEAD, 0), vmul(cam.fwd, CAM_DISTANCE));
}

static inline float turnOf(float s) { return (s - cam.focus - CAM_FLAT) / CAM_RADIUS; }

typedef struct {
  float x, y, scale, depth;
  bool ok;
  bool over;  // past the log's crest: only what rises over the horizon shows
} Spot;

static Spot project(float x, float s, float up) {
  float a = turnOf(s), sa = sinf(a), ca = cosf(a);
  V3 p = v3(x, CAM_FLAT + CAM_RADIUS * sa - up * sa, -CAM_RADIUS * (1 - ca) + up * ca);
  V3 d = vsub(p, cam.eye);
  float z = vdot(d, cam.fwd);
  Spot r = {0};
  if (z <= 0.3f || fabsf(a) >= M_PI / 2) return r;
  float f = cam.focal / z;
  r.x = SCR_W / 2 + d.x * f, r.y = SCR_HF / 2 - vdot(d, cam.up) * f;
  r.scale = f, r.depth = z, r.ok = true;
  r.over = vdot(d, v3(0, sa, ca)) >= 0;
  return r;
}

// Where screen row [py] meets the ground: its s, and how far along the ray
// (for the row's metres across). False above the horizon.
static bool groundRow(float py, float* s, float* t) {
  float dy = -(py - SCR_HF / 2) / cam.focal;
  V3 ray = vadd(cam.fwd, vmul(cam.up, dy));
  V3 e = cam.eye;
  float oy = e.y - CAM_FLAT, oz = e.z + CAM_RADIUS;
  float qa = ray.y * ray.y + ray.z * ray.z;
  float qb = 2 * (oy * ray.y + oz * ray.z);
  float qc = oy * oy + oz * oz - CAM_RADIUS * CAM_RADIUS;
  float disc = qb * qb - 4 * qa * qc;
  if (disc < 0) return false;
  float tt = (-qb - sqrtf(disc)) / (2 * qa);
  if (tt <= 0) return false;
  V3 hit = vadd(e, vmul(ray, tt));
  float a = atan2f(hit.y - CAM_FLAT, hit.z + CAM_RADIUS);
  if (fabsf(a) >= M_PI / 2) return false;
  *s = cam.focus + CAM_FLAT + CAM_RADIUS * a;
  *t = tt;
  return true;
}

// --------------------------------------------------------------- assets ----
static C2D_SpriteSheet atlas, groundTop, groundLoop;

static void piece(int id, float x, float y, float f, float sx, float sy, u32 tint, float blend) {
  C2D_Image im = C2D_SpriteSheetGetImage(atlas, id);
  const PlazaPiece* p = &PLAZA_PIECE[id];
  float k = f * PLAZA_LOW;
  C2D_ImageTint t;
  if (blend > 0) C2D_PlainImageTint(&t, tint, blend);
  C2D_DrawImageAt(im, floorf(x - p->ax * f * sx + 0.5f), floorf(y - p->ay * f * sy + 0.5f), 0.5f,
                  blend > 0 ? &t : NULL, k * sx, k * sy);
}

static int doorFor(const char* look) {
  // The look's second part is its headband.
  const char* b = strchr(look, '/');
  if (!b) return PP_DOOR_RED;
  b++;
  static const int ids[] = {PP_DOOR_RED,  PP_DOOR_BLUE,  PP_DOOR_GOLD,   PP_DOOR_PINK,  PP_DOOR_GREEN,
                            PP_DOOR_ORANGE, PP_DOOR_WHITE, PP_DOOR_PURPLE, PP_DOOR_BLACK};
  for (int i = 0; i < PLAZA_DOOR_BANDS; i++) {
    int n = strlen(PLAZA_DOOR_BAND[i]);
    if (!strncmp(b, PLAZA_DOOR_BAND[i], n) && (b[n] == '/' || !b[n])) return ids[i];
  }
  return PP_DOOR_RED;
}

// ----------------------------------------------------------------- town ----
// homeTier in plaza.dart: wreck, shabby, plain, cosy, grand.
static int tierOf(int days, int under) {
  if (days <= 0) return 2;
  if (under == 0) return days >= 2 ? 0 : 1;
  float share = (float)under / days;
  if (share < 0.34f) return 1;
  if (share < 0.67f) return 2;
  return share < 1 || days < 3 ? 3 : 4;
}

static int groupColour(const char* id) {
  u32 h = 7;
  for (const char* c = id; *c; c++) h = (h * 31 + (u8)*c) & 0x7fffffff;
  return h % PLAZA_GROUP_COLOURS;
}

static const u32 GROUP_RGB[] = {K(0xEF, 0xB0, 0x2E), K(0xA0, 0x8C, 0xE0), K(0x5F, 0xAE, 0x5A),
                                K(0x3E, 0x7B, 0xE6), K(0xF0, 0x8A, 0x2C), K(0xEC, 0x7F, 0xB0)};
static const int CASTLE[] = {PP_CASTLE_GOLD, PP_CASTLE_PURPLE, PP_CASTLE_GREEN,
                             PP_CASTLE_BLUE, PP_CASTLE_ORANGE, PP_CASTLE_PINK};

// The tags' plates by tier, worst first (plazaTagColours), and their words.
static const u32 TAG_FILL[] = {K(0x5B, 0x55, 0x6E), K(0xC2, 0xAD, 0x92), K(0xFB, 0xF3, 0xE2),
                               K(0xD3, 0xED, 0xB2), K(0xF6, 0xC9, 0x45)};
static const u32 TAG_INK[] = {K(0xC9, 0xC3, 0xD9), K(0x5C, 0x33, 0x1D), K(0x17, 0x14, 0x2B), K(0x17, 0x14, 0x2B), K(0x17, 0x14, 0x2B)};

#define MAX_LOTS 120
typedef enum { LOT_FRIEND, LOT_GROUP } LotKind;
typedef struct {
  LotKind kind;
  int index;          // into friends or groups
  float ax, as;       // the lot's anchor (the home or castle)
  float mx, ms;       // where its Mole stands
  int side;           // -1 left, 1 right
  int tier;
  // The Mole's own life.
  u32 actAt, actUntil;
  int act;            // 0 none, 1 hop, 2 wave
} Lot;

static PlazaPerson you, friends[100];
static PlazaGroup groups[10];
static int nFriends, nGroups;
static Lot lots[MAX_LOTS];
static int nLots;
static int youTier;
static u32 seed = 12345;

static u32 rnd(void) {
  seed = seed * 1103515245u + 12345u;
  return seed >> 8;
}

static float lotS(int r) { return PLAZA_LOT0 + r * PLAZA_PITCH; }

static void layOut(void) {
  // BurrowLayout.place: a group after every three friends.
  nLots = 0;
  int f = 0, g = 0, since = 0;
  while ((f < nFriends || g < nGroups) && nLots < MAX_LOTS) {
    Lot* l = &lots[nLots];
    memset(l, 0, sizeof *l);
    int r = nLots;
    l->side = r % 2 == 0 ? -1 : 1;
    l->ax = l->side * PLAZA_HOME_X, l->as = lotS(r);
    if (g < nGroups && (since >= 3 || f >= nFriends)) {
      l->kind = LOT_GROUP, l->index = g++, since = 0;
      l->ax += PLAZA_LEADER_X, l->as += PLAZA_LEADER_Y;
    } else {
      l->kind = LOT_FRIEND, l->index = f++, since++;
      l->mx = l->ax - l->side * PLAZA_FRONT_X, l->ms = l->as + PLAZA_FRONT_Y;
      l->tier = tierOf(friends[l->index].days, friends[l->index].under);
      l->actAt = tick + 120 + rnd() % 600;
    }
    nLots++;
  }
}

// ---------------------------------------------------------------- you ----
typedef enum { G_STAND, G_WALK, G_WAVE } Gait;
static struct {
  float x, s;
  int way;
  float stride;       // metres walked, for the walk's frame
  Gait gait;
  u32 gaitAt;
  // Where he's going when sent: up to 4 spots, and who to greet there.
  float wx[4], ws[4];
  int nWay, atWay;
  int greet;          // lot index, -1 none
  int with;           // the lot he's standing with, -1 none
} me;
static float camS;
static bool opened;

#define PACE 1.25f
#define CYCLE 0.512f
#define X_MAX 2.9f

static int wayOf(float dx, float ds) {
  float a = atan2f(dx, -ds) / (M_PI / 4);
  int w = (int)floorf(a + 0.5f);
  return ((w % 8) + 8) % 8;
}

static float sMax(void) { return lotS(nLots) + 1.0f; }

// Homes and castles are in the way; a step into one is taken back.
static bool blocked(float x, float s) {
  for (int i = 0; i < nLots; i++) {
    float dx = (x - lots[i].ax) / 1.05f, ds = (s - lots[i].as - 0.25f) / 0.7f;
    if (dx * dx + ds * ds < 1) return true;
  }
  float dx = (x - PLAZA_YOU_X) / 1.05f, ds = (s - PLAZA_YOU_Y - 0.25f) / 0.7f;
  if (dx * dx + ds * ds < 1) return true;
  if (nFriends >= 3) {
    dx = (x - PLAZA_FOUNTAIN_AT_X) / 0.62f, ds = (s - PLAZA_FOUNTAIN_AT_Y) / 0.48f;
    if (dx * dx + ds * ds < 1) return true;
  }
  return false;
}

static void step(float dx, float ds, float dist) {
  float nx = me.x + dx * dist, ns = me.s + ds * dist;
  if (nx > X_MAX) nx = X_MAX;
  if (nx < -X_MAX) nx = -X_MAX;
  if (ns < -1.6f) ns = -1.6f;
  if (ns > sMax()) ns = sMax();
  if (!blocked(nx, ns)) me.x = nx, me.s = ns;
  else if (!blocked(nx, me.s)) me.x = nx;
  else if (!blocked(me.x, ns)) me.s = ns;
  me.stride += dist;
}

static void walkTo(float gx, float gs) {
  me.nWay = 0, me.atWay = 0;
  if (fabsf(gs - me.s) > 1.4f) {
    // Onto the trail, along it, and off it again.
    float tx = me.x < -0.6f ? -0.6f : me.x > 0.6f ? 0.6f : me.x;
    if (me.s < PLAZA_TRAIL_START_Y - 0.5f && gs > PLAZA_TRAIL_START_Y) tx = PLAZA_TRAIL_START_X;
    me.wx[me.nWay] = tx, me.ws[me.nWay++] = me.s;
    float ex = gx < -0.6f ? -0.6f : gx > 0.6f ? 0.6f : gx;
    me.wx[me.nWay] = ex, me.ws[me.nWay++] = gs;
  }
  me.wx[me.nWay] = gx, me.ws[me.nWay++] = gs;
}

void plazaGoTo(const char* id) {
  me.greet = me.with = -1;
  // Yourself: back home to the paving.
  if (!strcmp(id, you.id)) {
    walkTo(PLAZA_WALK_X, PLAZA_WALK_Y);
    return;
  }
  for (int i = 0; i < nLots; i++) {
    // A group: up to its castle's gate.
    if (lots[i].kind == LOT_GROUP && !strcmp(groups[lots[i].index].id, id)) {
      walkTo(lots[i].ax - lots[i].side * 0.9f, lots[i].as - 0.9f);
      return;
    }
  }
  for (int i = 0; i < nLots; i++) {
    Lot* l = &lots[i];
    if (l->kind != LOT_FRIEND || strcmp(friends[l->index].id, id)) continue;
    // 0.83 m to the trail's side of where they stand.
    walkTo(l->mx + l->side * -0.83f, l->ms);
    me.greet = i;
    return;
  }
}

const char* plazaWith(void) {
  return me.with >= 0 && lots[me.with].kind == LOT_FRIEND ? friends[lots[me.with].index].id : NULL;
}

// ---------------------------------------------------------------- setup ----
void plazaInit(void) {
  atlas = C2D_SpriteSheetLoad("romfs:/gfx/plaza.t3x");
  groundTop = C2D_SpriteSheetLoad("romfs:/gfx/plaza_top.t3x");
  groundLoop = C2D_SpriteSheetLoad("romfs:/gfx/plaza_loop.t3x");
  C2D_SpriteSheet g[2] = {groundTop, groundLoop};
  for (int i = 0; i < 2; i++) {
    if (!g[i]) continue;
    C3D_Tex* t = C2D_SpriteSheetGetImage(g[i], 0).tex;
    C3D_TexSetFilter(t, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(t, GPU_CLAMP_TO_BORDER, GPU_CLAMP_TO_EDGE);
    t->border = 0;
  }
  me.x = PLAZA_WALK_X, me.s = PLAZA_WALK_Y, me.greet = me.with = -1;
  camS = me.s;
}

void plazaExit(void) {
  plazaMoleExit();
  if (atlas) C2D_SpriteSheetFree(atlas);
  if (groundTop) C2D_SpriteSheetFree(groundTop);
  if (groundLoop) C2D_SpriteSheetFree(groundLoop);
  atlas = groundTop = groundLoop = NULL;
}

void plazaSet(const PlazaPerson* m, const PlazaPerson* f, int n, const PlazaGroup* g, int ng) {
  bool same = n == nFriends && ng == nGroups;
  for (int i = 0; same && i < n; i++) same = !strcmp(f[i].id, friends[i].id);
  for (int i = 0; same && i < ng; i++) same = !strcmp(g[i].id, groups[i].id);
  you = *m;
  if (n > 100) n = 100;
  if (ng > 10) ng = 10;
  memcpy(friends, f, n * sizeof *f);
  memcpy(groups, g, ng * sizeof *g);
  nFriends = n, nGroups = ng;
  youTier = tierOf(you.days, you.under);
  if (!same || !opened) {
    layOut();
    opened = true;
  } else {
    for (int i = 0; i < nLots; i++)
      if (lots[i].kind == LOT_FRIEND)
        lots[i].tier = tierOf(friends[lots[i].index].days, friends[lots[i].index].under);
  }
}

// --------------------------------------------------------------- update ----
void plazaUpdate(u32 held, const circlePosition* cp) {
  const float dt = 1 / 60.0f;
  float dx = 0, ds = 0;
  if (cp && (abs(cp->dx) > 24 || abs(cp->dy) > 24)) dx = cp->dx / 156.0f, ds = cp->dy / 156.0f;
  if (held & KEY_DLEFT) dx = -1;
  if (held & KEY_DRIGHT) dx = 1;
  if (held & KEY_DUP) ds = 1;
  if (held & KEY_DDOWN) ds = -1;
  float len = sqrtf(dx * dx + ds * ds);
  if (len > 0.1f) {
    // The pad takes over from any walk he was sent on.
    me.nWay = 0, me.greet = -1, me.with = -1;
    if (len > 1) dx /= len, ds /= len, len = 1;
    if (me.gait != G_WALK) me.gaitAt = tick;
    me.gait = G_WALK;
    me.way = wayOf(dx, ds);
    float l = sqrtf(dx * dx + ds * ds);
    step(dx / l, ds / l, PACE * len * dt);
  } else if (me.atWay < me.nWay) {
    float tx = me.wx[me.atWay] - me.x, ts = me.ws[me.atWay] - me.s;
    float d = sqrtf(tx * tx + ts * ts);
    if (me.gait != G_WALK) me.gaitAt = tick;
    me.gait = G_WALK;
    if (d < PACE * dt * 1.5f) {
      me.x = me.wx[me.atWay], me.s = me.ws[me.atWay];
      me.atWay++;
      if (me.atWay >= me.nWay && me.greet >= 0) {
        // There: a wave each.
        me.with = me.greet;
        me.greet = -1;
        me.gait = G_WAVE, me.gaitAt = tick;
        Lot* l = &lots[me.with];
        l->act = 2, l->actAt = tick, l->actUntil = tick + 27 * 2;
        sfx(SFX_HOP);
      }
    } else {
      me.way = wayOf(tx, ts);
      float x0 = me.x, s0 = me.s;
      step(tx / d, ts / d, PACE * dt);
      // Stuck on something on the way: give up there.
      if (me.x == x0 && me.s == s0) me.nWay = 0, me.greet = -1;
    }
  } else if (me.gait == G_WALK) {
    me.gait = G_STAND, me.gaitAt = tick;
  } else if (me.gait == G_WAVE && tick - me.gaitAt >= 27 * 2) {
    me.gait = G_STAND, me.gaitAt = tick;
  }
  // Leaving a friend lets them be.
  if (me.with >= 0) {
    Lot* l = &lots[me.with];
    float ex = me.x - l->mx, es = me.s - l->ms;
    if (ex * ex + es * es > 2.5f * 2.5f) me.with = -1;
  }
  // The camera follows him along the trail.
  camS += (me.s - camS) * 0.08f;

  // Friends act out their week now and then: a hop, livelier the better it went.
  for (int i = 0; i < nLots; i++) {
    Lot* l = &lots[i];
    if (l->kind != LOT_FRIEND) continue;
    if (l->act && tick >= l->actUntil) l->act = 0, l->actAt = tick + 240 + rnd() % (900 - l->tier * 120);
    if (!l->act && tick >= l->actAt) {
      if (l->tier >= 2 && !friends[l->index].unread) l->act = 1, l->actUntil = tick + 18 * 2;
      else l->actAt = tick + 600;
    }
  }
}

// ----------------------------------------------------------------- draw ----
typedef enum { D_PIECE, D_HOME, D_MOLE, D_YOU, D_CASTLE, D_TREE, D_PLOT } DrawKind;
typedef struct {
  float depth;
  DrawKind kind;
  int a, b;
  Spot p;
} Item;

#define MAX_ITEMS 400
static Item items[MAX_ITEMS];
static int nItems;
static float eyeShift;  // the 3D slider's push for this eye, at the focus' depth

static void add(DrawKind k, Spot p, int a, int b, float nudge) {
  if (!p.ok || nItems >= MAX_ITEMS) return;
  if (p.x < -200 || p.x > 600 || p.y < -40 || p.y > 520) return;
  items[nItems++] = (Item){p.depth - nudge, k, a, b, p};
}

static int byDepth(const void* a, const void* b) {
  float d = ((const Item*)b)->depth - ((const Item*)a)->depth;
  return d > 0 ? 1 : d < 0 ? -1 : 0;
}

// Stereo: nearer than the focus comes out of the screen, farther goes in.
static float parallax(float depth) {
  return eyeShift * (1 - CAM_DISTANCE / depth);
}

static void drawGround(void) {
  C2D_Image top = C2D_SpriteSheetGetImage(groundTop, 0);
  C2D_Image loop = C2D_SpriteSheetGetImage(groundLoop, 0);
  float horizon = SCR_HF;
  for (int py = 0; py < 240; py++) {
    float s, t;
    if (!groundRow(py + 0.5f, &s, &t)) continue;
    if (py < horizon) horizon = py;
    // Metres across the row, from the left edge to the right.
    float half = SCR_W / 2 / cam.focal * t;
    float x0 = cam.eye.x - half, x1 = cam.eye.x + half;
    C2D_Image im;
    float row;
    if (s < PLAZA_LOOP0) {
      im = top;
      row = (s - PLAZA_GROUND_TOP) / PLAZA_TEXEL;
      if (row < 0) row = 0;
    } else {
      im = loop;
      row = fmodf((s - PLAZA_LOOP0) / PLAZA_TEXEL, 100.0f);
    }
    // Sample inside the picture: its padding is clear, and the soft filter
    // would blend a seam of it in at the edges.
    float rows = s < PLAZA_LOOP0 ? 192 : 100;
    if (row < 0.5f) row = 0.5f;
    if (row > rows - 0.5f) row = rows - 0.5f;
    float tw = im.tex->width, th = im.tex->height;
    Tex3DS_SubTexture sub = {(u16)SCR_W, 1, (x0 - PLAZA_GROUND_X) / PLAZA_TEXEL / tw, 1 - (row - 0.01f) / th,
                             (x1 - PLAZA_GROUND_X) / PLAZA_TEXEL / tw, 1 - (row + 0.01f) / th};
    C2D_Image strip = {im.tex, &sub};
    C2D_DrawImageAt(strip, 0, py, 0.5f, NULL, 1, 1);
  }
}

static float horizonY(void) {
  for (int py = 0; py < 240; py++) {
    float s, t;
    if (groundRow(py + 0.5f, &s, &t)) return py;
  }
  return 240;
}

static void nameTag(float x, float y, const char* name, int tier, bool picked) {
  int w = textWidth(name) + 10, h = 13;
  int lx = (int)(x - w / 2.0f);
  u32 fill = picked ? C_BAND : TAG_FILL[tier];
  rect(lx - 1, (int)y, w + 2, h, C_INK);
  rect(lx, (int)y + 1, w, h - 2, fill);
  if (tier == 3) rect(lx + 2, (int)y + 5, 3, 3, RGB(0xF0, 0x7F, 0xB0));
  text(lx + 5 + (tier == 3 ? 2 : 0), (int)y + 2, name, picked ? C_CREAM : TAG_INK[tier], ALIGN_LEFT);
}

// A profile note over a friend's head, like a comment.
static void bubble(float x, float y, const char* s) {
  char line[4][40];
  int nl = 0, at = 0, len = strlen(s);
  while (at < len && nl < 4) {
    int take = len - at, best = take;
    char buf[40];
    if (take > 38) take = 38;
    // Back to a space so words stay whole, as far as fits 120 px.
    for (best = take; best > 0; best--) {
      snprintf(buf, best + 1, "%s", s + at);
      if (textWidth(buf) <= 120 && (at + best >= len || s[at + best] == ' ')) break;
    }
    if (best <= 0) best = take;
    snprintf(line[nl++], best + 1, "%s", s + at);
    at += best;
    while (s[at] == ' ') at++;
  }
  int w = 0;
  for (int i = 0; i < nl; i++) {
    int tw = textWidth(line[i]);
    if (tw > w) w = tw;
  }
  w += 10;
  int h = nl * 12 + 5;
  int bx = (int)(x - w / 2.0f), by = (int)(y - h - 5);
  if (bx < 2) bx = 2;
  if (bx + w > 398) bx = 398 - w;
  rect(bx - 1, by - 1, w + 2, h + 2, C_INK);
  rect(bx, by, w, h, RGB(0xFF, 0xFF, 0xFF));
  rect((int)x - 2, by + h, 5, 2, C_INK);
  rect((int)x - 1, by + h, 3, 1, RGB(0xFF, 0xFF, 0xFF));
  rect((int)x - 1, by + h + 2, 3, 1, C_INK);
  for (int i = 0; i < nl; i++) text(bx + 5, by + 2 + i * 12, line[i], C_INK, ALIGN_LEFT);
}

static const char* faceSheet(const PlazaPerson* p, char* buf) {
  const char* f = p->face[0] ? p->face : "proud";
  bool known = false;
  for (int i = 0; i < PLAZA_FACES; i++) known |= !strcmp(PLAZA_FACE[i], f);
  sprintf(buf, "idle_%s", known ? f : "proud");
  return buf;
}

// The breathing loop: 16 frames there and back over 2.6 s.
static int breathFrame(u32 t, int n) {
  int period = 2 * (n - 1);
  int i = (int)(t * period / 156) % period;
  return i < n ? i : period - i;
}

static void drawMoleAt(const PlazaPerson* p, Spot sp, const char* sheet, int frame, bool dressNow) {
  float k = sp.scale / PLAZA_PPU * 2;
  char idle[24];
  if (!plazaMoleDraw(p->look, sheet, frame, sp.x + parallax(sp.depth), sp.y, k, dressNow)) {
    // Not dressed yet: his breathing, else nothing this frame.
    plazaMoleDraw(p->look, faceSheet(p, idle), 0, sp.x + parallax(sp.depth), sp.y, k, true);
  }
}

static float horizonNow;

static void drawItem(const Item* it) {
  Spot p = it->p;
  // Behind the crest: only the part over the horizon (the screen is turned,
  // so the scissor's x runs down the screen from the bottom).
  if (p.over) {
    if (p.y < 0 || horizonNow <= 0) return;
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 240 - (int)horizonNow, 0, 240, 400);
  }
  float f = p.scale / PLAZA_PPU;
  float px = p.x + parallax(p.depth);
  float t = tick / 60.0f;
  switch (it->kind) {
    case D_PIECE:
      piece(it->a, px, p.y, f, 1, 1, 0, 0);
      break;
    case D_TREE: {
      int lean = 1 + (int)roundf(sinf(t * 1.1f + it->b * 0.37f));
      int id = (it->a ? PP_TREE_PINE_0 : PP_TREE_ROUND_0) + lean;
      piece(id, px, p.y, f, 1, 1, 0, 0);
      break;
    }
    case D_HOME: {
      // a = tier, b = lot (-1 yours)
      int tier = it->a;
      static const int HOMES[] = {PP_HOME_WRECK, PP_HOME_SHABBY, PP_HOME_PLAIN, PP_HOME_COSY,
                                  PP_HOME_GRAND};
      piece(HOMES[tier], px, p.y, f, 1, 1, 0, 0);
      const char* look = it->b < 0 ? you.look : friends[lots[it->b].index].look;
      if (tier >= 3) piece(doorFor(look), px, p.y, f, 1, 1, 0, 0);
      if (tier >= 3) {
        // Chimney smoke: three puffs growing and thinning as they climb.
        float sx = tier == 4 ? PLAZA_SMOKE_GRAND_X : PLAZA_SMOKE_COSY_X;
        float sy = tier == 4 ? PLAZA_SMOKE_GRAND_Y : PLAZA_SMOKE_COSY_Y;
        for (int i = 0; i < 3; i++) {
          float age = fmodf(t * 0.55f + i / 3.0f + it->b * 0.37f, 1);
          int id = PP_PUFF_0 + (int)(age * 2.99f);
          piece(id, px + (sx + age * 30) * f, p.y + (sy - age * 90) * f, f, 1, 1,
                RGB(0xFF, 0xFF, 0xFF), 0.2f + age * 0.5f);
        }
      }
      if (tier == 4) {
        int fl = (int)(t * 7 + it->b) % 4;
        piece(PP_FLAG_0 + fl, px + PLAZA_FLAG_HOME_X * f, p.y + PLAZA_FLAG_HOME_Y * f, f, 1, 1,
              RGB(0xF6, 0xC9, 0x45), 0.7f);
      }
      if (tier == 0) {
        // A rain cloud over a wreck, and its rain.
        float cy = p.y - 250 * f;
        piece(PP_RAINCLOUD, px, cy, f, 1, 1, 0, 0);
        for (int i = 0; i < 7; i++) {
          float ph = fmodf(t * 1.6f + i * 0.37f, 1);
          float rx = px + (-60 + i * 20) * f, ry = cy + 10 * f + ph * 170 * f;
          rect((int)rx, (int)ry, 1, (int)(4 + 10 * f), RGB(0x9F, 0xC8, 0xF0));
        }
      }
      break;
    }
    case D_CASTLE:
      piece(CASTLE[it->a], px, p.y, f, 1, 1, 0, 0);
      break;
    case D_PLOT:
      piece(PP_PLOT, px, p.y, f, 1, 1, 0, 0);
      break;
    case D_MOLE: {
      Lot* l = &lots[it->a];
      const PlazaPerson* fr = &friends[l->index];
      char idle[24];
      if (l->act == 1) {
        drawMoleAt(fr, p, "hop", (tick - (l->actUntil - 36)) / 2, true);
      } else if (l->act == 2) {
        drawMoleAt(fr, p, l->side < 0 ? "wave_r" : "wave_l", (tick - l->actAt) / 2, true);
      } else {
        drawMoleAt(fr, p, faceSheet(fr, idle), breathFrame(tick + it->a * 37, 16), true);
      }
      if (fr->unread) {
        // Their note, held up over their head, and a bell now and then.
        float bob = sinf(t * 4 + it->a) * 3;
        float hy = p.y - 175 * f + bob;
        piece(PP_LETTER, px, hy, f, 1, 1, 0, 0);
        if (fmodf(t + it->a * 0.7f, 3) < 1.2f)
          piece(fmodf(t * 4, 1) < 0.5f ? PP_EMO_BELL_0 : PP_EMO_BELL_1, px, hy - 70 * f, f, 1, 1, 0, 0);
      }
      break;
    }
    case D_YOU: {
      char idle[24];
      char walk[8];
      if (me.gait == G_WALK) {
        sprintf(walk, "walk%d", me.way);
        int fr = (int)(me.stride / CYCLE * 16) % 16;
        drawMoleAt(&you, p, walk, fr, true);
      } else if (me.gait == G_WAVE) {
        Lot* l = &lots[me.with >= 0 ? me.with : 0];
        drawMoleAt(&you, p, l->side > 0 ? "wave_r" : "wave_l", (tick - me.gaitAt) / 2, true);
      } else {
        drawMoleAt(&you, p, faceSheet(&you, idle), breathFrame(tick, 16), true);
      }
      break;
    }
  }
  if (p.over) {
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
  }
}

void plazaDraw(int eye, float depth) {
  camAt(camS);
  eyeShift = (eye ? 1 : -1) * depth * 5;
  float horizon = horizonY();
  horizonNow = horizon;
  float t = tick / 60.0f;

  // Sky, the far hills and clouds drifting over them.
  if (horizon > 0) {
    C2D_DrawRectangle(0, 0, 0.5f, SCR_W, horizon + 4, RGB(0x6F, 0xC3, 0xFF), RGB(0x6F, 0xC3, 0xFF),
                      RGB(0xD2, 0xF0, 0xFF), RGB(0xD2, 0xF0, 0xFF));
    float hillF = SCR_W * 1.3f / PLAZA_PIECE[PP_HILLS_FAR].w;
    float far = eyeShift * 0.9f;
    float c1 = fmodf(120 + t * 5, SCR_W + 240) - 120, c2 = fmodf(340 + t * 3, SCR_W + 240) - 120;
    piece(PP_CLOUD_A, c1 + far, horizon * 0.42f, 0.3f, 1, 1, 0, 0);
    piece(PP_CLOUD_B, c2 + far, horizon * 0.25f, 0.3f, 1, 1, 0, 0);
    piece(PP_HILLS_FAR, SCR_W / 2 + far, horizon + 2, hillF, 1, 1, 0, 0);
    piece(PP_HILLS_NEAR, SCR_W / 2 + far * 0.8f, horizon + 2, hillF, 1, 1, 0, 0);
  }
  C2D_DrawRectSolid(0, horizon, 0.5f, SCR_W, SCR_HF - horizon, RGB(0x74, 0xD8, 0x3E));
  drawGround();

  // Everything standing on the ground, farthest first.
  nItems = 0;
  for (int i = 0; i < PLAZA_TREES_TOP_N; i++)
    add(D_TREE, project(PLAZA_TREES_TOP[i].x, PLAZA_TREES_TOP[i].s, 0), PLAZA_TREES_TOP[i].pine, i, 0);
  for (float s0 = 0; PLAZA_LOOP0 + s0 < camS + 40; s0 += PLAZA_LOOP) {
    for (int i = 0; i < PLAZA_TREES_LOOP_N; i++) {
      float s = PLAZA_TREES_LOOP[i].s + s0;
      if (s < camS - 14) continue;
      add(D_TREE, project(PLAZA_TREES_LOOP[i].x, s, 0), PLAZA_TREES_LOOP[i].pine, i + (int)s0, 0);
    }
  }
  add(D_HOME, project(PLAZA_YOU_X, PLAZA_YOU_Y, 0), youTier, -1, 0);
  if (nFriends >= 3) add(D_PIECE, project(PLAZA_FOUNTAIN_AT_X, PLAZA_FOUNTAIN_AT_Y, 0), PP_FOUNTAIN, 0, 0);
  if (nFriends >= 10) add(D_PIECE, project(PLAZA_STATUE_AT_X, PLAZA_STATUE_AT_Y, 0), PP_STATUE, 0, 0);
  for (int i = 0; i < nLots; i++) {
    Lot* l = &lots[i];
    if (l->kind == LOT_FRIEND) {
      add(D_HOME, project(l->ax, l->as, 0), l->tier, i, 0);
      add(D_MOLE, project(l->mx, l->ms, 0), i, 0, 0);
    } else {
      add(D_CASTLE, project(l->ax, l->as, 0), groupColour(groups[l->index].id), i, 0);
    }
  }
  int plotSide = nLots % 2 == 0 ? -1 : 1;
  Spot plot = project(plotSide * PLAZA_HOME_X + PLAZA_PLOT_X, lotS(nLots) + PLAZA_PLOT_Y, 0);
  add(D_PLOT, plot, 0, 0, 0);
  Spot youAt = project(me.x, me.s, 0);
  add(D_YOU, youAt, 0, 0, 0.01f);
  qsort(items, nItems, sizeof *items, byDepth);
  for (int i = 0; i < nItems; i++) drawItem(&items[i]);

  // A soft haze of sky over the top, farther things fading into it.
  C2D_DrawRectangle(0, 0, 0.5f, SCR_W, 50, C2D_Color32(0x6F, 0xC3, 0xFF, 0x70),
                    C2D_Color32(0x6F, 0xC3, 0xFF, 0x70), C2D_Color32(0x6F, 0xC3, 0xFF, 0),
                    C2D_Color32(0x6F, 0xC3, 0xFF, 0));

  // Name tags under the Moles near enough to read, then the notes over heads.
  for (int i = 0; i < nLots; i++) {
    Lot* l = &lots[i];
    Spot p = l->kind == LOT_FRIEND ? project(l->mx, l->ms, 0) : project(l->ax, l->as, 0);
    if (!p.ok || p.over || p.scale < 22 || p.y > 250 || p.y < -20) continue;
    float px = p.x + parallax(p.depth);
    if (l->kind == LOT_FRIEND)
      nameTag(px, p.y + 3, friends[l->index].name, l->tier, me.with == i);
    else {
      // The group's name on a strip of its colour, over its castle's gate.
      const char* n = groups[l->index].name;
      int w = textWidth(n) + 10;
      int gx = (int)(px - w / 2.0f), gy = (int)(p.y + 4);
      rect(gx - 1, gy, w + 2, 14, C_INK);
      rect(gx, gy + 1, w, 12, GROUP_RGB[groupColour(groups[l->index].id)]);
      text(gx + 5, gy + 2, n, C_CREAM, ALIGN_LEFT);
    }
  }
  if (plot.ok && !plot.over && plot.scale > 22 && plot.y < 260) {
    int w = textWidth("DIG A ROOM") + 10;
    float px = plot.x + parallax(plot.depth);
    rect((int)(px - w / 2) - 1, (int)plot.y + 4, w + 2, 14, C_INK);
    rect((int)(px - w / 2), (int)plot.y + 5, w, 12, C_CREAM);
    text((int)px, (int)plot.y + 6, "DIG A ROOM", C_INK, ALIGN_CENTER);
  }
  if (youAt.ok) {
    const char* yn = you.name[0] ? you.name : "YOU";
    float yx = youAt.x + parallax(youAt.depth), yy = youAt.y + 3;
    // Next to a friend, the two tags sit side by side instead of on top of each other.
    if (me.with >= 0) {
      Spot fp = project(lots[me.with].mx, lots[me.with].ms, 0);
      float fx = fp.x + parallax(fp.depth);
      float need = (textWidth(yn) + textWidth(friends[lots[me.with].index].name)) / 2.0f + 16;
      if (fabsf(yx - fx) < need && fabsf(yy - fp.y - 3) < 14) yx = fx + (yx >= fx ? need : -need);
    }
    nameTag(yx, yy, yn, youTier, false);
  }
  for (int i = 0; i < nLots; i++) {
    Lot* l = &lots[i];
    if (l->kind != LOT_FRIEND || !friends[l->index].bio[0] || friends[l->index].unread) continue;
    float ex = me.x - l->mx, es = me.s - l->ms;
    if (ex * ex + es * es > 1.9f * 1.9f) continue;
    Spot p = project(l->mx, l->ms, 0);
    if (!p.ok || p.over) continue;
    bubble(p.x + parallax(p.depth), p.y - 150 * p.scale / PLAZA_PPU, friends[l->index].bio);
  }
}
