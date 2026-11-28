#include "plaza_mole.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "gen_looks.h"
#include "gen_plaza.h"

// ------------------------------------------------------------ the files ----
// A MOLO file (tools/make_3ds_plaza.py): frames of palette indices, zlib'd,
// placed at (x, y) on the half-size 160 px canvas.
typedef struct {
  u8* file;
  int frames, w, h, x, y, npal;
  const u32* pal;
  const u32* off;
} Molo;

static bool moloOpen(Molo* m, const char* name) {
  memset(m, 0, sizeof *m);
  char path[64];
  snprintf(path, sizeof path, "romfs:/plaza/%s.bin", name);
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  m->file = malloc(n);
  bool ok = m->file && fread(m->file, 1, n, f) == (size_t)n;
  fclose(f);
  if (!ok || memcmp(m->file, "MOLO", 4)) {
    free(m->file);
    m->file = NULL;
    return false;
  }
  const u16* h = (const u16*)(m->file + 4);
  m->frames = h[0], m->w = h[1], m->h = h[2], m->npal = h[3];
  m->x = (s16)h[4], m->y = (s16)h[5];
  m->pal = (const u32*)(m->file + 16);
  m->off = m->pal + m->npal;
  return true;
}

static void moloClose(Molo* m) {
  free(m->file);
  m->file = NULL;
}

static bool moloFrame(const Molo* m, int i, u8* out) {
  if (i >= m->frames) i = m->frames - 1;
  uLongf size = m->w * m->h;
  return uncompress(out, &size, m->file + m->off[i], m->off[i + 1] - m->off[i]) == Z_OK;
}

// ------------------------------------------------------------ colours ----
// A look's fur and headband, by exact RGB through gen_looks.h's tables.
static u32 recolour(const Look* l, u32 rgba) {
  if (!(rgba & 0xFF)) return rgba;
  u32 rgb = rgba >> 8;
  for (int i = FUR_TOON_AT[l->fur]; i < FUR_TOON_AT[l->fur + 1]; i++)
    if (FUR_TOON[2 * i] == rgb) return FUR_TOON[2 * i + 1] << 8 | (rgba & 0xFF);
  for (int i = BAND_TOON_AT[l->band]; i < BAND_TOON_AT[l->band + 1]; i++)
    if (BAND_TOON[2 * i] == rgb) return BAND_TOON[2 * i + 1] << 8 | (rgba & 0xFF);
  return rgba;
}

// ------------------------------------------------------------- textures ----
static inline u32 morton(u32 x, u32 y) {
  u32 m = 0;
  for (int i = 0; i < 3; i++) m |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1);
  return m;
}

static inline u32 texel(int texW, int x, int y) {
  return ((y >> 3) * (texW >> 3) + (x >> 3)) * 64 + morton(x & 7, y & 7);
}

static inline u16 rgba4(u32 c) {
  return (c >> 28 & 15) << 12 | (c >> 20 & 15) << 8 | (c >> 12 & 15) << 4 | (c >> 4 & 15);
}

// ---------------------------------------------------------------- Moles ----
typedef struct {
  C3D_Tex* tex;          // one a frame
  Tex3DS_SubTexture sub;
  int n, x, y, w, h;     // canvas box (half size)
} Dressed;

#define CACHE 24
typedef struct {
  char key[64];
  Look look;
  Dressed sheet[PLAZA_SHEETS];
  u32 used;
  int bytes;
} Mole;

static Mole cache[CACHE];
static u32 useClock;
static int totalBytes;
#define BUDGET (10 * 1024 * 1024)

static void undress(Dressed* d) {
  if (!d->tex) return;
  for (int i = 0; i < d->n; i++) C3D_TexDelete(&d->tex[i]);
  free(d->tex);
  memset(d, 0, sizeof *d);
}

static void forget(Mole* m) {
  for (int s = 0; s < PLAZA_SHEETS; s++) undress(&m->sheet[s]);
  totalBytes -= m->bytes;
  memset(m, 0, sizeof *m);
}

static int sheetIndex(const char* name) {
  for (int i = 0; i < PLAZA_SHEETS; i++)
    if (!strcmp(PLAZA_SHEET[i].name, name)) return i;
  return -1;
}

// Mole's frames for one sheet in [look]: the sheet recoloured, what a costume
// hides cut out, and the pieces over him (body, accessory, hat).
static bool dress(Mole* m, int s) {
  Dressed* d = &m->sheet[s];
  const char* name = PLAZA_SHEET[s].name;
  Molo base;
  if (!moloOpen(&base, name)) return false;
  Molo ovl[3];
  int no = 0;
  const Look* l = &m->look;
  bool costume = LOOK_PIECES[l->body].row == ROW_COSTUME;
  int slots[3] = {l->body, costume ? 0 : l->accessory, costume ? 0 : l->hat};
  for (int k = 0; k < 3; k++) {
    if (!slots[k]) continue;
    char n[48];
    snprintf(n, sizeof n, "%s_%s", LOOK_PIECES[slots[k]].key, name);
    if (moloOpen(&ovl[no], n)) no++;
  }
  // One box round Mole and everything he wears.
  int x0 = base.x, y0 = base.y, x1 = base.x + base.w, y1 = base.y + base.h;
  for (int k = 0; k < no; k++) {
    if (ovl[k].x < x0) x0 = ovl[k].x;
    if (ovl[k].y < y0) y0 = ovl[k].y;
    if (ovl[k].x + ovl[k].w > x1) x1 = ovl[k].x + ovl[k].w;
    if (ovl[k].y + ovl[k].h > y1) y1 = ovl[k].y + ovl[k].h;
  }
  int w = x1 - x0, h = y1 - y0, tw = 8, th = 8;
  while (tw < w) tw <<= 1;
  while (th < h) th <<= 1;
  u32 bpal[256], opal[3][256];
  for (int i = 0; i < base.npal; i++) bpal[i] = recolour(l, base.pal[i]);
  for (int k = 0; k < no; k++)
    for (int i = 0; i < ovl[k].npal; i++) opal[k][i] = recolour(l, ovl[k].pal[i]);
  u8* bi = malloc(base.w * base.h);
  u8* oi[3] = {0};
  u32* px = malloc(w * h * 4);
  for (int k = 0; k < no; k++) oi[k] = malloc(ovl[k].w * ovl[k].h);
  d->n = base.frames;
  d->tex = calloc(d->n, sizeof(C3D_Tex));
  bool ok = bi && px && d->tex;
  for (int f = 0; ok && f < d->n; f++) {
    memset(px, 0, w * h * 4);
    if (!moloFrame(&base, f, bi)) continue;
    for (int y = 0; y < base.h; y++)
      for (int x = 0; x < base.w; x++) {
        u8 i = bi[y * base.w + x];
        if (i) px[(y + base.y - y0) * w + x + base.x - x0] = bpal[i];
      }
    for (int k = 0; k < no; k++) {
      Molo* o = &ovl[k];
      if (!oi[k] || !moloFrame(o, f * o->frames / base.frames, oi[k])) continue;
      for (int y = 0; y < o->h; y++)
        for (int x = 0; x < o->w; x++) {
          u8 i = oi[k][y * o->w + x];
          if (!i) continue;
          u32 c = opal[k][i];
          // Alpha under 128 marks where a costume hides him.
          px[(y + o->y - y0) * w + x + o->x - x0] = (c & 0xFF) < 128 ? 0 : c;
        }
    }
    C3D_Tex* t = &d->tex[f];
    if (!C3D_TexInit(t, tw, th, GPU_RGBA4)) {
      ok = false;
      break;
    }
    C3D_TexSetFilter(t, GPU_LINEAR, GPU_NEAREST);
    u16* td = t->data;
    memset(td, 0, t->size);
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++) td[texel(tw, x, y)] = rgba4(px[y * w + x]);
    C3D_TexFlush(t);
    m->bytes += t->size;
    totalBytes += t->size;
  }
  if (!ok) d->n = 0;
  d->x = x0, d->y = y0, d->w = w, d->h = h;
  d->sub = (Tex3DS_SubTexture){w, h, 0.0f, 1.0f, (float)w / tw, 1.0f - (float)h / th};
  free(bi);
  free(px);
  for (int k = 0; k < no; k++) free(oi[k]), moloClose(&ovl[k]);
  moloClose(&base);
  return ok;
}

static Mole* moleFor(const char* key) {
  Mole* m = NULL;
  for (int i = 0; i < CACHE; i++)
    if (cache[i].key[0] && !strcmp(cache[i].key, key)) m = &cache[i];
  if (!m) {
    // A free slot, else the one drawn longest ago.
    for (int i = 0; i < CACHE && !m; i++)
      if (!cache[i].key[0]) m = &cache[i];
    if (!m) {
      m = &cache[0];
      for (int i = 1; i < CACHE; i++)
        if (cache[i].used < m->used) m = &cache[i];
      forget(m);
    }
    snprintf(m->key, sizeof m->key, "%s", key);
    lookParse(key, &m->look);
  }
  m->used = ++useClock;
  return m;
}

// Over budget: the sheets of whoever was drawn longest ago go first.
static void trim(Mole* keep) {
  while (totalBytes > BUDGET) {
    Mole* old = NULL;
    for (int i = 0; i < CACHE; i++)
      if (cache[i].key[0] && &cache[i] != keep && cache[i].bytes && (!old || cache[i].used < old->used))
        old = &cache[i];
    if (!old) return;
    char key[64];
    snprintf(key, sizeof key, "%s", old->key);
    forget(old);
  }
}

int plazaMoleFrames(const char* sheet) {
  int s = sheetIndex(sheet);
  return s < 0 ? 0 : PLAZA_SHEET[s].frames;
}

bool plazaMoleDraw(const char* lookKey, const char* sheet, int frame, float fx, float fy, float scale,
                   bool dressNow) {
  int s = sheetIndex(sheet);
  if (s < 0) return false;
  Mole* m = moleFor(lookKey[0] ? lookKey : "classic");
  Dressed* d = &m->sheet[s];
  if (!d->tex) {
    if (!dressNow) return false;
    if (!dress(m, s)) return false;
    trim(m);
  }
  if (!d->n) return false;
  if (frame < 0) frame = 0;
  frame %= d->n;
  // The feet stand at (94, 135) on the half-size canvas.
  C2D_Image im = {&d->tex[frame], &d->sub};
  C2D_DrawImageAt(im, fx + (d->x - 94) * scale, fy + (d->y - 135) * scale, 0.5f, NULL, scale, scale);
  return true;
}

bool plazaMoleReady(const char* lookKey, const char* sheet) {
  int s = sheetIndex(sheet);
  if (s < 0) return false;
  for (int i = 0; i < CACHE; i++)
    if (cache[i].key[0] && !strcmp(cache[i].key, lookKey[0] ? lookKey : "classic"))
      return cache[i].sheet[s].tex != NULL;
  return false;
}

void plazaMoleExit(void) {
  for (int i = 0; i < CACHE; i++)
    if (cache[i].key[0]) forget(&cache[i]);
  totalBytes = 0;
}
