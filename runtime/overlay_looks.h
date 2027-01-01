/* The pause menu's looks (2026-12-31): Layers, Dial, Clean, Cinema and Glass, Game Shelf's Options > Settings > Look (overlay.c lk_id). Included by
   overlay.c. Only drawing: rows(), row_label(), row_value() and all input are the Classic menu's. Every list page is drawn by the look;
   the bindings page, the live controller test and the keyboard keep Classic's layout in the look's colours and font (g_lk_style 1).
   Places are given on Game Shelf's 1920 x 1080 stage (u right, v down, its middle in the window's middle); a window of another shape
   sees more of it. Layers' menu lies on a slant of 4 degrees: lk_space(1) turns everything drawn, lk_unslant() the pointer */

/* ---- the space, the colours */
static float LS = 1, UL, UR, VT, VB;  /* pixels to a stage unit; the window's edges on the stage */
static float lk_c = 1, lk_s;          /* the turn of what is drawn now */
static int lk_slanted;
static int g_hit_slant_new;
static float g_lk_shift;
static float g_lk_glass[6];  /* swr_ovl_frame.glass */
static int g_lk_noglass;
#define R_LOOKS 1
#define LK_COS 0.99756405f
#define LK_SIN 0.06975647f
static void lk_space(int slant) {
  lk_slanted = slant;
  lk_c = slant ? LK_COS : 1;
  lk_s = slant ? LK_SIN : 0;
}
static void lk_px(float u, float v, float* x, float* y) {
  float a = u - 960, b = v - 540;
  *x = CW * .5f + LS * (a * lk_c + b * lk_s);
  *y = CH * .5f + LS * (b * lk_c - a * lk_s);
}
static void lk_unslant(float* x, float* y) {
  float a = *x - CW * .5f, b = *y - CH * .5f;
  *x = CW * .5f + a * LK_COS - b * LK_SIN;
  *y = CH * .5f + a * LK_SIN + b * LK_COS;
}
static void lk_hit(float u0, float v0, float u1, float v1, int kind, int a, int b) { /* (upright here; g_hit_slant turns the pointer) */
  hit(CW * .5f + LS * (u0 - 960), CH * .5f + LS * (v0 - 540), CW * .5f + LS * (u1 - 960), CH * .5f + LS * (v1 - 540), kind, a, b);
}
static float cl01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float ease_out(float t) { t = 1 - cl01(t); return 1 - t * t * t; }
static uint32_t cmix(uint32_t a, uint32_t b, float t) { /* a..b, alpha too */
  uint32_t o = 0;
  for(int i = 0; i < 32; i += 8) {
    float x = (float)(a >> i & 255), y = (float)(b >> i & 255);
    o |= (uint32_t)(x + (y - x) * t + .5f) << i;
  }
  return o;
}
static float lum(uint32_t c) { return .3f * (c >> 16 & 255) + .59f * (c >> 8 & 255) + .11f * (c & 255); }
/* what is written on a colour: white, or black where white would have a contrast under 3 (as Theme.qml's over()) */
static uint32_t lk_over(uint32_t c) {
  float L = 0;
  for(int i = 0; i < 3; i++) {
    float v = (c >> (16 - 8 * i) & 255) / 255.f;
    L += (i ? i > 1 ? .0722f : .7152f : .2126f) * (v <= .04045f ? v / 12.92f : powf((v + .055f) / 1.055f, 2.4f));
  }
  return L > .30f ? 0xff101114u : 0xffffffffu;
}
static uint32_t lk_env(const char* name, uint32_t def) {
  const char* e = getenv(name);
  char* end;
  if(!e || e[0] != '#' || strlen(e) != 7) return def;
  unsigned long v = strtoul(e + 1, &end, 16);
  return *end ? def : 0xff000000u | (uint32_t)v;
}
static uint32_t AC, DEEP, ACINK, ACTOOL; /* the game's colour, its deep one, what is written on it, the colour under a tool page's text */
static void lk_colours(void) {
  if(AC) return;
  AC = lk_env("SWR_LOOK_ACCENT", 0xffdc1f26u);
  DEEP = lk_env("SWR_LOOK_DEEP", cmix(AC, 0xff08090cu, .62f));
  ACINK = lk_over(AC);
  ACTOOL = AC;
  for(int i = 0; i < 12 && (th_is_light() ? lum(ACTOOL) < 150 : lum(ACTOOL) > 118); i++) ACTOOL = cmix(ACTOOL, th_is_light() ? 0xffffffffu : 0xff000000u, .12f);
}
/* a Classic colour on a tool page: its reds become the game's colour, light and dark as Appearance says */
static uint32_t lk_tint(uint32_t c) {
  float r = (float)(c >> 16 & 255), g = (float)(c >> 8 & 255), b = (float)(c & 255), mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), l = (mx + mn) / 510;
  if(r > g + 30 && r > b + 30 && fabsf(g - b) < 60 && (mx - mn) / mx > .2f) {
    int light = th_is_light();
    uint32_t t = l < .3f ? cmix(ACTOOL, light ? 0xffffffffu : 0xff0c0c0eu, .72f)    /* a dark red ground */
                 : l > .64f ? cmix(ACTOOL, light ? 0xff000000u : 0xffffffffu, .62f)  /* pink writing */
                 : r > 240 ? cmix(ACTOOL, 0xffffffffu, .14f) : ACTOOL;
    return (c & 0xff000000u) | (t & 0xffffffu);
  }
  return th_is_light() ? th_light(c) : c;
}

/* ---- shapes. A part of the window as pixel bounds of a turned rectangle */
static int lk_box(float u0, float v0, float u1, float v1, int* X0, int* Y0, int* X1, int* Y1) {
  float x, y, a = 1e9f, b = 1e9f, c = -1e9f, d = -1e9f;
  for(int i = 0; i < 4; i++) {
    lk_px(i & 1 ? u1 : u0, i & 2 ? v1 : v0, &x, &y);
    a = fminf(a, x), b = fminf(b, y), c = fmaxf(c, x), d = fmaxf(d, y);
  }
  *X0 = a < 1 ? 0 : (int)a - 1;
  *Y0 = b < 1 ? 0 : (int)b - 1;
  *X1 = c > CW - 2 ? CW : (int)c + 2;
  *Y1 = d > CH - 2 ? CH : (int)d + 2;
  return *X1 > *X0 && *Y1 > *Y0;
}
/* a filled rectangle, c0 to c1 from left to right; sk: its right edge leans in by that much from top to bottom, both edges when lean */
static void lfill(float u0, float v0, float u1, float v1, float sk, int lean, float rad, uint32_t c0, uint32_t c1) {
  int X0, Y0, X1, Y1;
  if(u1 <= u0 || v1 <= v0 || !lk_box(u0 - (lean ? sk : 0), v0, u1, v1, &X0, &Y0, &X1, &Y1)) return;
  float k = 1 / LS, sl = sk / (v1 - v0);
  uint32_t pm = premul(c0);
  unsigned pa = c0 >> 24;
  for(int y = Y0; y < Y1; y++) {
    float a = (X0 + .5f - CW * .5f) * k, b = (y + .5f - CH * .5f) * k, u = a * lk_c - b * lk_s + 960, v = a * lk_s + b * lk_c + 540;
    float du = lk_c * k, dv = lk_s * k;
    int x = X0, xe = X1;
    if(dv > 0) { /* on the slant: only where the line of pixels crosses it */
      float q0 = (v0 - k - v) / dv, q1 = (v1 + k - v) / dv;
      if(q1 < 0) continue;
      if(q0 > 0) x += q0 > CW ? CW : (int)q0;
      if(X0 + q1 + 1 < xe) xe = X0 + (int)q1 + 1;
      u += du * (x - X0), v += dv * (x - X0);
    }
    uint32_t* p = C + (size_t)y * CW + x;
    for(; x < xe; x++, p++, u += du, v += dv) {
      float in = sl * (v - v0), e = fminf(fminf(u - u0 + (lean ? in : 0), u1 - in - u), fminf(v - v0, v1 - v));
      if(rad > 0) {
        float qx = fabsf(u - (u0 + u1) / 2) - (u1 - u0) / 2 + rad, qy = fabsf(v - (v0 + v1) / 2) - (v1 - v0) / 2 + rad;
        if(qx > 0 && qy > 0) e = rad - sqrtf(qx * qx + qy * qy);
      }
      e = e * LS + .5f;
      if(e <= 0) continue;
      if(c0 == c1 && e >= 1) blend_pm(p, pm, pa);
      else blend(p, c0 == c1 ? c0 : cmix(c0, c1, cl01((u - u0) / (u1 - u0))), e > 1 ? 1 : e);
    }
  }
}
#define LBOX(u0, v0, u1, v1, c) lfill(u0, v0, u1, v1, 0, 0, 0, c, c)
/* a ring from r0 to r1 round (cu, cv), or its part between two angles (radians, clockwise from the right); soft: a glow's falloff */
static void lring(float cu, float cv, float r0, float r1, float a0, float a1, float soft, uint32_t c) {
  int X0, Y0, X1, Y1, part = a1 - a0 < 6.28f;
  if(!lk_box(cu - r1 - soft, cv - r1 - soft, cu + r1 + soft, cv + r1 + soft, &X0, &Y0, &X1, &Y1)) return;
  if(part && a1 - a0 < 1.5f) { /* a short piece: the box of its two ends and its outermost point */
    float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
    for(int i = 0; i < 5; i++) {
      float a = i == 4 ? (a0 + a1) / 2 : i & 1 ? a1 : a0, r = i == 4 ? r1 * 1.12f : i & 2 ? r1 : r0, x = cu + r * cosf(a), y = cv + r * sinf(a);
      bx0 = fminf(bx0, x), bx1 = fmaxf(bx1, x), by0 = fminf(by0, y), by1 = fmaxf(by1, y);
    }
    if(!lk_box(bx0, by0, bx1, by1, &X0, &Y0, &X1, &Y1)) return;
  }
  float cx, cy, m0 = cosf((a0 + a1) / 2), m1 = sinf((a0 + a1) / 2), half = (a1 - a0) / 2;
  lk_px(cu, cv, &cx, &cy);
  for(int y = Y0; y < Y1; y++)
    for(int x = X0; x < X1; x++) {
      float dx = x + .5f - cx, dy = y + .5f - cy, d = sqrtf(dx * dx + dy * dy), e = fminf(d - r0 * LS, r1 * LS - d) + .5f;
      if(soft > 0 && d > r1 * LS) {
        float k = 1 - (d - r1 * LS) / (soft * LS);
        e = k > 0 ? k * k : 0;
      }
      if(e <= 0) continue;
      if(part) {
        float along = atan2f(dy * m0 - dx * m1, dx * m0 + dy * m1);
        e = fminf(e, (half - fabsf(along)) * d + .5f);
        if(e <= 0) continue;
      }
      blend(C + (size_t)y * CW + x, c, e > 1 ? 1 : e);
    }
}
static void ldisc(float cu, float cv, float r, uint32_t c) { lring(cu, cv, -1, r, 0, 7, 0, c); }

/* ---- text: any size, on the slant too; letters are kept as pictures with a quarter pixel's place in them, so a slanted line runs even */
typedef struct {
  uint32_t cp;
  short size, w, h, xo, yo;
  unsigned char f, sub, sl, used;
  unsigned char* bmp;
} lglyph;
enum { LG_N = 4096 };
static lglyph g_lg[LG_N];
static int g_lg_used;
static const stbtt_fontinfo* lk_face(int f, uint32_t cp, int* gi) { /* what the look's font lacks comes from Noto Sans */
  *gi = stbtt_FindGlyphIndex(&g_font[f], (int)cp);
  if(*gi || cp == ' ') return &g_font[f];
  int n = stbtt_FindGlyphIndex(&g_font[f & 1], (int)cp);
  *gi = n ? n : stbtt_FindGlyphIndex(&g_font[f & 1], '?');
  return &g_font[f & 1];
}
static lglyph* lk_glyph(int f, int size, uint32_t cp, int sub) {
  uint32_t h = (cp * 2654435761u ^ (uint32_t)size * 40503u ^ (uint32_t)(f * 977 + sub * 131 + lk_slanted * 17) * 2246822519u) & (LG_N - 1);
  for(int i = 0; i < LG_N; i++) {
    lglyph* g = &g_lg[(h + i) & (LG_N - 1)];
    if(g->used && g->cp == cp && g->size == size && g->f == f && g->sub == sub && g->sl == lk_slanted) return g;
    if(g->used) continue;
    if(g_lg_used > LG_N * 3 / 4) { /* full: start over */
      for(int k = 0; k < LG_N; k++) free(g_lg[k].bmp);
      memset(g_lg, 0, sizeof g_lg);
      g_lg_used = 0;
      return lk_glyph(f, size, cp, sub);
    }
    g_lg_used++;
    *g = (lglyph){.cp = cp, .size = (short)size, .f = (unsigned char)f, .sub = (unsigned char)sub, .sl = (unsigned char)lk_slanted, .used = 1};
    int gi;
    const stbtt_fontinfo* fi = lk_face(f, cp, &gi);
    float sc = stbtt_ScaleForMappingEmToPixels(fi, (float)size), x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    stbtt_vertex* v = NULL;
    int n = stbtt_GetGlyphShape(fi, gi, &v);
    for(int k = 0; k < n; k++) { /* turned in the font's own units (1000 an em: under a tenth of a pixel off) */
      stbtt_vertex_type* q[3][2] = {{&v[k].x, &v[k].y}, {&v[k].cx, &v[k].cy}, {&v[k].cx1, &v[k].cy1}};
      int used = v[k].type == STBTT_vcubic ? 3 : v[k].type == STBTT_vcurve ? 2 : 1;
      for(int j = 0; j < used; j++) {
        float a = *q[j][0], b = *q[j][1], tx = a * lk_c - b * lk_s, ty = a * lk_s + b * lk_c;
        *q[j][0] = (stbtt_vertex_type)lrintf(tx), *q[j][1] = (stbtt_vertex_type)lrintf(ty);
        x0 = fminf(x0, tx), x1 = fmaxf(x1, tx), y0 = fminf(y0, -ty), y1 = fmaxf(y1, -ty);
      }
    }
    if(n > 0) {
      float sx = (sub & 3) * .25f, sy = (sub >> 2) * .25f;
      int ix = (int)floorf(x0 * sc + sx) - 1, iy = (int)floorf(y0 * sc + sy) - 1, w = (int)ceilf(x1 * sc + sx) + 1 - ix, hh = (int)ceilf(y1 * sc + sy) + 1 - iy;
      if(w > 0 && hh > 0 && w < 4000 && hh < 4000 && (g->bmp = (unsigned char*)calloc((size_t)w, (size_t)hh))) {
        stbtt__bitmap bm = {w, hh, w, g->bmp};
        stbtt_Rasterize(&bm, .3f, v, n, sc, sc, sx, sy, ix, iy, 1, fi->userdata);
        g->w = (short)w, g->h = (short)hh, g->xo = (short)ix, g->yo = (short)iy;
      }
    }
    stbtt_FreeShape(fi, v);
    return g;
  }
  return NULL;
}
static float lk_adv(int f, uint32_t cp) { /* of an em */
  int gi, adv, lsb;
  const stbtt_fontinfo* fi = lk_face(f, cp, &gi);
  stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
  return adv * stbtt_ScaleForMappingEmToPixels(fi, 1);
}
static float ltw(int f, float size, const char* s) {
  float w = 0;
  if(g_font_ok <= 0) return 0;
  while(*s) w += lk_adv(f, utf8_next(&s));
  return w * size;
}
enum { A_L, A_C, A_R };
/* a line of text, its baseline at v; wider than maxw (0: any) it gets smaller, to 6 tenths, then loses its end. Returns the width */
static float lt(int f, float size, float u, float v, uint32_t c, const char* s, int al, float maxw) {
  char cut[256];
  if(g_font_ok <= 0 || !s || !*s) return 0;
  float w = ltw(f, size, s);
  if(maxw > 0 && w > maxw) {
    float k = fmaxf(.6f, maxw / w);
    size *= k, w *= k;
    if(w > maxw + 1) {
      size_t L = strlen(s);
      if(L > sizeof cut - 4) L = sizeof cut - 4;
      do {
        do L--;
        while(L > 0 && ((unsigned char)s[L] & 0xC0) == 0x80);
        memcpy(cut, s, L);
        strcpy(cut + L, "\xe2\x80\xa6");
      } while(L > 1 && ltw(f, size, cut) > maxw);
      s = cut;
      w = ltw(f, size, s);
    }
  }
  int px = (int)(size * LS + .5f);
  if(px < 5) return w;
  if(al) u -= al == A_C ? w / 2 : w;
  float start = u;
  while(*s) {
    uint32_t cp = utf8_next(&s);
    float x, y;
    lk_px(u, v, &x, &y);
    float fx = floorf(x), fy = floorf(y);
    int sub = (int)((x - fx) * 4) | (lk_slanted ? (int)((y - fy) * 4) << 2 : 0);
    lglyph* g = lk_glyph(f, px, cp, sub);
    if(g && g->bmp) {
      int gx = (int)fx + g->xo, gy = (int)fy + g->yo;
      if(gx < CW && gy < CH && gx + g->w > 0 && gy + g->h > 0)
        for(int j = gy < 0 ? -gy : 0; j < g->h && gy + j < CH; j++)
          for(int i = gx < 0 ? -gx : 0; i < g->w && gx + i < CW; i++) {
            unsigned char a = g->bmp[j * g->w + i];
            if(a) blend(C + (size_t)(gy + j) * CW + gx + i, c, a / 255.f);
          }
    }
    u += lk_adv(f, cp) * size;
  }
  return u - start;
}
/* a note on up to two lines */
static int lnote(int f, float size, float u, float v, float lh, uint32_t c, const char* s, int al, float maxw) {
  if(!s || !*s) return 0;
  char a[256];
  if(ltw(f, size, s) <= maxw) return lt(f, size, u, v, c, s, al, maxw), 1;
  size_t best = 0;
  for(size_t i = 1; s[i] && i < sizeof a - 1; i++)
    if(s[i] == ' ') {
      memcpy(a, s, i);
      a[i] = 0;
      if(ltw(f, size, a) > maxw) break;
      best = i;
    }
  if(!best) return lt(f, size, u, v, c, s, al, maxw), 1;
  memcpy(a, s, best);
  a[best] = 0;
  lt(f, size, u, v, c, a, al, maxw);
  lt(f, size, u, v + lh, c, s + best + 1, al, maxw);
  return 2;
}

/* ---- icons, as letters: one picture a size */
typedef struct {
  int icon, px, sl, n;
  unsigned char* a;
} licon;
static licon g_li[256];
static int g_li_at;
static licon* lk_icon(int icon, int px) {
  for(int i = 0; i < 256; i++)
    if(g_li[i].a && g_li[i].icon == icon && g_li[i].px == px && g_li[i].sl == lk_slanted) return &g_li[i];
  licon* o = &g_li[g_li_at];
  g_li_at = (g_li_at + 1) % 256;
  free(o->a);
  int n = (int)(px * 1.2f) + 2;
  *o = (licon){icon, px, lk_slanted, n, (unsigned char*)malloc((size_t)n * n)};
  if(!o->a) return NULL;
  float k = px / 24.f, hw = icon == IC_PLAY ? 0 : .95f * k;
  for(int y = 0; y < n; y++)
    for(int x = 0; x < n; x++) {
      float a = (x + .5f - n / 2.f), b = (y + .5f - n / 2.f), X = (a * lk_c - b * lk_s) / k * 100 + 1200, Y = (a * lk_s + b * lk_c) / k * 100 + 1200, best = 1e12f;
      int in = 0;
      for(const short* q = IC_LINES[icon]; *q; q += 1 + 2 * q[0])
        for(int i = 0; i + 1 < q[0]; i++) {
          float x0 = q[1 + 2 * i], y0 = q[2 + 2 * i], dx = q[3 + 2 * i] - x0, dy = q[4 + 2 * i] - y0, L = dx * dx + dy * dy;
          float t = L > 0 ? cl01(((X - x0) * dx + (Y - y0) * dy) / L) : 0, ex = X - x0 - dx * t, ey = Y - y0 - dy * t;
          best = fminf(best, ex * ex + ey * ey);
          if((y0 > Y) != (y0 + dy > Y) && X < x0 + (Y - y0) / dy * dx) in = !in;
        }
      float d = sqrtf(best) * k / 100, e = icon == IC_PLAY && in ? 1 : icon == IC_PLAY ? .5f - d + .3f : hw - d + .5f;
      o->a[y * n + x] = (unsigned char)(cl01(e) * 255);
    }
  return o;
}
static void lic(int icon, float size, float cu, float cv, uint32_t c) { /* its middle at (cu, cv) */
  licon* o = lk_icon(icon, (int)(size * LS + .5f));
  if(!o) return;
  float x, y;
  lk_px(cu, cv, &x, &y);
  int gx = (int)floorf(x - o->n / 2.f + .5f), gy = (int)floorf(y - o->n / 2.f + .5f);
  for(int j = gy < 0 ? -gy : 0; j < o->n && gy + j < CH; j++)
    for(int i = gx < 0 ? -gx : 0; i < o->n && gx + i < CW; i++)
      if(o->a[j * o->n + i]) blend(C + (size_t)(gy + j) * CW + gx + i, c, o->a[j * o->n + i] / 255.f);
}
static void ltri(float cu, float cv, float r, int dir, uint32_t c) { /* a small arrow: left -1, right 1 */
  int X0, Y0, X1, Y1;
  if(!lk_box(cu - r, cv - r, cu + r, cv + r, &X0, &Y0, &X1, &Y1)) return;
  float cx, cy;
  lk_px(cu, cv, &cx, &cy);
  for(int y = Y0; y < Y1; y++)
    for(int x = X0; x < X1; x++) {
      float a = x + .5f - cx, b = y + .5f - cy, u = (a * lk_c - b * lk_s) * dir + r * LS * .6f, v = fabsf(a * lk_s + b * lk_c);
      float e = fminf(u, (r * LS * 1.2f - u) * .64f - v * .77f) + .5f; /* (the tip's side, by its distance) */
      if(e > 0) blend(C + (size_t)y * CW + x, c, e > 1 ? 1 : e);
    }
}

/* ---- the rows as the looks show them */
typedef struct {
  int r, at;              /* the row, its place in rows() */
  const char *note, *head;
  char label[128], val[96], big[24]; /* (label: the cheats' names share one buffer) */  /* the value; for a number, the number alone */
  int icon, opens, steps; /* steps: left and right change it */
  int nopt, opt;          /* a choice of a few: how many, which */
  float frac;             /* a number: how far along, -1 none */
  int marked;             /* chosen in a list of names */
} LRow;
static LRow g_lr[ROWS_MAX];
static int g_nlr;
static const char* lk_label(int r) {
  switch(r) {
    case R_PAUSE_PAD: return "Pause on disconnect";
    case R_PAUSE_FOCUS: return "Pause on window switch";
    case R_MOUSE: return "Mouse camera";
    case R_MCAM: return "Mouse camera style";
    case R_BGA: return "Background sound";
    case R_FPS: return "Performance";
    case R_MAXP: return "Players allowed";
    case R_KBP: return "Keyboard plays as";
    case R_CASK_YES: return "Apply them";
    case R_CASK_NO: return "Drop them";
  }
  return row_label(r);
}
static const char* lk_rownote(int r) {
  switch(r) {
    case R_QUIT_YES: return "Progress since your last save is lost";
    case R_QUIT_NO: case R_TIP_OK: return "Back to the game";
    case R_TIP_NEVER: return "This is not shown again for this game";
    case R_CASK_YES: return "The game uses your new controls from now on";
    case R_CASK_NO: return "Your controls stay as they were";
  }
  return row_note(r);
}
static int lk_rowicon(int r) {
  if(r >= R_CH0 && r <= R_CH39) return IC_STAR;
  if(r >= R_BT0 && r <= R_BT7) return IC_BLUE;
  switch(r) {
    case R_RESUME: case R_QUIT_NO: case R_TIP_OK: return IC_PLAY;
    case R_INPUT: case R_PADPAGE: case R_PADBINDS: case R_PAUSE_PAD: case R_TSEAT: case R_TIP1: case R_TIP2: case R_TIP3: case R_TIP4: return IC_PAD;
    case R_AV: case R_VOL: return IC_SND;
    case R_SETTINGS: return IC_GEAR;
    case R_CHEATS: return IC_STAR;
    case R_SHOT: return IC_CAM;
    case R_RESTART: case R_TRESET: return IC_RESTART;
    case R_QUIT: case R_QUIT_YES: return IC_OFF;
    case R_KBM: case R_KEYBINDS: case R_KBP: return IC_KEY;
    case R_PLAYERS: case R_PL0: case R_PL1: case R_PL2: case R_PL3: case R_MAXP: return IC_MEN;
    case R_MUTE: return IC_MUTE;
    case R_BGA: case R_PAUSE_FOCUS: return IC_WIN;
    case R_DISPLAY: case R_FULLSCREEN: return IC_TV;
    case R_LIMIT: return IC_BOLT;
    case R_PRESENT: return IC_SUN;
    case R_FPS: return IC_GRAPH;
    case R_CLOCK: return IC_CLOCK;
    case R_MOUSE: case R_MSENS: case R_MCAM: return IC_MOUSE;
    case R_MINV: case R_TIL: case R_TIR: case R_TGI: case R_TGY: return IC_MOT;
    case R_JOYC: return IC_JOY;
    case R_PAIR: return IC_ADD;
    case R_TDZL: case R_TDZR: case R_TSL: case R_TSR: return IC_STICK;
    case R_TRUM: return IC_RUM;
    case R_TLIVE: return IC_PAD;
    case R_CASK_YES: return IC_CHECK;
  }
  return IC_BACK;
}
static void lk_scale(LRow* o) { /* what a value is one of, in the order right steps through */
  PadTune t;
  int r = o->r, k = r == R_TDZR || r == R_TSR || r == R_TIR, m;
  switch(r) {
    case R_VOL: o->frac = g_volume / 100.f; break;
    case R_MSENS: o->frac = (backend_mouse_sens_get() - 10) / 490.f; break;
    case R_MUTE: o->nopt = 2, o->opt = !!g_mute; break;
    case R_BGA: o->nopt = 3, o->opt = g_bg_audio; break;
    case R_LIMIT: o->nopt = 3, o->opt = g_opt_fps == 30 ? 1 : g_opt_fps ? 0 : 2; break;
    case R_FPS: o->nopt = 5, o->opt = fps_pos(g_fps_mode); break;
    case R_DISPLAY: m = backend_display_mode_get(), o->nopt = 3, o->opt = m == 2 ? 0 : m == 1 ? 1 : 2; break;
    case R_FULLSCREEN: o->nopt = 2, o->opt = !!backend_fullscreen_get(); break;
    case R_MOUSE: o->nopt = 2, o->opt = !!backend_mouse_mode_get(); break;
    case R_MCAM: o->nopt = 2, o->opt = !!mcam_get_native(); break;
    case R_MINV: o->nopt = 4, o->opt = backend_mouse_invert_get() & 3; break;
    case R_PAUSE_PAD: o->nopt = 2, o->opt = !!g_pause_pad; break;
    case R_PAUSE_FOCUS: o->nopt = 2, o->opt = !!g_pause_focus; break;
    case R_CLOCK: o->nopt = 2, o->opt = !!g_clock24; break;
    case R_JOYC: o->nopt = 2, o->opt = backend_joycons_get() > 0; break;
    case R_KBP: o->nopt = (backend_players_max() < 1 ? 1 : backend_players_max()) + 1, o->opt = kb_player(); break;
    case R_MAXP: o->nopt = SWR_OVL_PLAYERS, o->opt = backend_players_max() - 1; break;
    case R_PRESENT: {
      o->nopt = 0;
      for(m = 0; m < 3; m++)
        if(present_offered(m)) {
          if(m == g_present) o->opt = o->nopt;
          o->nopt++;
        }
      break;
    }
    default:
      if(r < R_TDZL && r != R_TGI && r != R_TGY && r != R_TRUM) break;
      if(!tune_cur(&t)) break;
      if(r == R_TDZL || r == R_TDZR) o->frac = t.dz[k] / 50.f;
      else if(r == R_TSL || r == R_TSR) o->frac = (t.sens[k] - 50) / 150.f;
      else if(r == R_TRUM) o->frac = t.rumble / 100.f;
      else if(r == R_TGY) o->frac = (t.gyro - 25) / 275.f;
      else if(r == R_TIL || r == R_TIR) o->nopt = 4, o->opt = t.inv[k] & 3;
      else if(r == R_TGI) o->nopt = 4, o->opt = t.ginv & 3;
  }
  if(o->opt < 0 || o->opt >= o->nopt) o->nopt = 0;
}
/* the page's rows; a heading becomes the word its rows carry. Returns the chosen one's place among them */
static int lk_rows(int page, int sel) {
  int r[ROWS_MAX], n = rows(page, r), at = 0;
  const char* head = NULL;
  g_nlr = 0;
  for(int i = 0; i < n; i++) {
    if(row_is_head(r[i]) && !ROW_TIP(r[i])) {
      head = row_label(r[i]);
      continue;
    }
    LRow* o = &g_lr[g_nlr];
    char vb[96];
    *o = (LRow){.r = r[i], .at = i, .note = lk_rownote(r[i]), .icon = lk_rowicon(r[i]), .frac = -1, .head = r[i] == R_BACK ? NULL : head};
    snprintf(o->label, sizeof o->label, "%.127s", lk_label(r[i]));
    const char* v = row_value(r[i], vb, sizeof vb);
    int ch = r[i] >= R_CH0 && r[i] <= R_CH39, c = r[i] - R_CH0;
    o->opens = !v && row_opens(r[i]);
    if(ch && page == OVL_PAGE_CHEATS) {
      int kind = cheats_row_kind(c);
      if(kind == 1) v = NULL, o->opens = 1;
      else if(kind == 3) v = NULL;
      else if(cheats_row_searchable(c)) {
        o->opens = 1;
        if(!cheats_row_state(c)) v = NULL;
      } else if(!cheats_row_is_pick(c)) {
        o->nopt = 2, o->opt = !!cheats_row_state(c), o->steps = 1;
        v = o->opt ? "On" : "Off";
      } else
        o->steps = 1;
    } else if(ch) {
      int st = cheats_found_state(c);
      o->marked = cheats_found_mark(c);
      if(o->marked) v = "Chosen";
      else if(st >= 0) o->nopt = 2, o->opt = !!st, v = st ? "On" : "Off";
      else v = cheats_found_tag(c);
    } else if(v && !(r[i] >= R_PL0 && r[i] <= R_PL3) && !(r[i] >= R_BT0 && r[i] <= R_BT7) && !ROW_TIP(r[i])) {
      o->steps = 1;
      lk_scale(o);
    }
    snprintf(o->val, sizeof o->val, "%s", v ? v : "");
    if(o->frac >= 0) {
      o->frac = cl01(o->frac);
      const char* e = strchr(o->val, '%');
      int L = e ? (int)(e - o->val) : 0;
      if(L < (int)sizeof o->big) memcpy(o->big, o->val, (size_t)L); /* (the rest is 0 already) */
    }
    if(i <= sel) at = g_nlr;
    g_nlr++;
  }
  return at;
}

/* ---- moving: the list glides to the chosen row; a page's rows come in one after the other */
static float g_lk_pos;
static int g_lk_at, g_lk_page = -1;
static uint64_t g_lk_last, g_lk_since, g_lk_open;
static float lk_since(uint64_t now) { return (now - g_lk_since) / 1e9f; }
static int lk_moving(uint64_t now) {
  if(!lk_id()) return 0;
  return g_lk_page != g_page || g_lk_open != g_open_ns || g_lk_pos != (float)g_lk_at || lk_since(now) < .62f || now - g_open_ns < 360000000ull;
}
static void lk_glide(int page, int at, uint64_t now) {
  if(page != g_lk_page || g_lk_open != g_open_ns) {
    g_lk_since = now;
    g_lk_pos = (float)at;
  }
  float dt = g_lk_last && now > g_lk_last ? (now - g_lk_last) / 1e9f : .016f, d = at - g_lk_pos;
  if(d > 4) g_lk_pos = at - 4.f, d = 4; /* the other end of the list: the last few rows only */
  if(d < -4) g_lk_pos = at + 4.f, d = -4;
  g_lk_pos += d * (1 - expf(-(dt > .05f ? .05f : dt) * 17));
  if(fabsf(at - g_lk_pos) < .004f) g_lk_pos = (float)at;
  g_lk_at = at;
  g_lk_page = page;
  g_lk_open = g_open_ns;
  g_lk_last = now;
}

/* ---- what every look says round its list */
typedef struct {
  const char *cap, *what;
} LHint;
static int lk_hints(int page, int pad, const LRow* o, LHint* h) {
  int n = 0, main_ = page == OVL_PAGE_MAIN || page == OVL_PAGE_TIP;
  if(g_cap) {
    h[n++] = (LHint){"Esc", "Cancel"};
    return n;
  }
  if(!o || o->frac < 0) h[n++] = (LHint){g_mouse ? "Click" : pad ? "A" : "Enter", o && o->steps ? "Next" : "Choose"};
  if(o && o->steps && !g_mouse) h[n++] = (LHint){"<>", "Change"};
  h[n++] = (LHint){g_mouse ? "Right-click" : pad ? "B" : "Esc", main_ ? "Resume" : "Back"};
  return n;
}
static void lk_title(int page, char* t, int n, char* group, int gn, const LRow* o) {
  snprintf(t, (size_t)n, "%s", page == OVL_PAGE_CASK ? "Apply your new controls?" : page == OVL_PAGE_QUIT ? (g_restart_ask ? "Restart game?" : "Quit game?") : menu_sub(page));
  group[0] = 0;
  if(page == OVL_PAGE_CHEATPICK && cheats_found_scrolls()) {
    int off, win, all;
    cheats_found_pos(&off, &win, &all);
    if(all > win) snprintf(group, (size_t)gn, "%d to %d of %d", off + 1, off + win > all ? all : off + win, all);
  } else if(o && o->head) { /* written as a word, not in capitals */
    snprintf(group, (size_t)gn, "%s", o->head);
    for(char* c = group + 1; *group && *c; c++)
      if(*c >= 'A' && *c <= 'Z' && (c[-1] >= 'A' || c[-1] == ' ')) *c = (char)(*c + 32);
  }
}
static float lk_pill(float x, float v, const char* cap, int f, uint32_t ground, uint32_t ink) { /* a button's name on a small light plate; its width */
  int ar = !strcmp(cap, "<>");
  float w = fmaxf(36, ar ? 46 : ltw(f, 19, cap) + 20);
  lfill(x, v - 18, x + w, v + 18, 0, 0, 18, ground, ground);
  if(ar) ltri(x + w / 2 - 9, v, 6, -1, ink), ltri(x + w / 2 + 9, v, 6, 1, ink);
  else lt(f, 19, x + w / 2, v + 6.8f, ink, cap, A_C, 0);
  return w;
}
/* Layers and Dial: the state top right, the buttons bottom right, each on a dark plate that reads over any game */
static void lk_corners(int page, int pad, const LRow* o, int f, int fb) {
  uint32_t plate = th_is_light() ? 0xe6f4f4f6u : 0xd90b0c0fu, ink = th_is_light() ? 0xff121214u : 0xffffffffu, quiet = alpha_mul(ink, .72f);
  char clk[16], t[32], line[64], bt[64];
  menu_clock(clk, sizeof clk);
  fmt_time(t, sizeof t, plat_ns() - g_t_start);
  snprintf(line, sizeof line, "Played %s", t);
  int pct, chg, low, bat = menu_battery(bt, sizeof bt, &pct, &chg, &low);
  float w = ltw(fb, 25, clk) + 22 + ltw(f, 23, line) + (bat ? 26 + 40 + ltw(f, 23, bt) : 0), R = UR - 44, v = VT + 58;
  lfill(R - w - 44, v - 29, R, v + 29, 0, 0, 29, plate, plate);
  float x = R - 22 - w;
  if(bat) {
    float px, py;
    lk_px(x, v - 8, &px, &py);
    battery_glyph(px, py, 30 * LS, 16 * LS, pct, chg, low);
    x += 40 + lt(f, 23, x + 40, v + 8, low ? 0xffff5a5au : quiet, bt, A_L, 0) + 26;
  }
  x += lt(f, 23, x, v + 8, quiet, line, A_L, 0) + 22;
  lt(fb, 25, x, v + 9, ink, clk, A_L, 0);
  LHint h[4];
  int n = lk_hints(page, pad, o, h);
  w = 0;
  for(int i = 0; i < n; i++) w += fmaxf(36, !strcmp(h[i].cap, "<>") ? 46 : ltw(fb, 19, h[i].cap) + 20) + 10 + ltw(f, 23, h[i].what) + (i ? 26 : 0);
  v = VB - 56;
  lfill(R - w - 44, v - 29, R, v + 29, 0, 0, 29, plate, plate);
  x = R - 22 - w;
  for(int i = 0; i < n; i++) {
    x += lk_pill(x, v, h[i].cap, fb, ink, th_is_light() ? 0xffffffffu : 0xff111214u) + 10;
    x += lt(f, 23, x, v + 8, ink, h[i].what, A_L, 0) + 26;
  }
  g_card_y0 = 80 * LS, g_card_y1 = CH - 150 * LS; /* (a toast's place) */
}
static float lk_dots(float u, float v, int n, int on, uint32_t c, int al) { /* which of a few */
  float w = n * 22 - 9;
  if(al == A_C) u -= w / 2;
  for(int i = 0; i < n; i++) ldisc(u + 6.5f + i * 22, v, i == on ? 6.5f : 5, i == on ? c : alpha_mul(c, .34f));
  return w;
}
/* the mouse's arrows beside a value: a click steps it */
static void lk_arrows(const LRow* o, float ul, float ur, float v, float h, uint32_t c) {
  if(!g_mouse || !o->steps) return;
  ltri(ul, v, 11, -1, c);
  ltri(ur, v, 11, 1, c);
  lk_hit(ul - 24, v - h, ul + 24, v + h, H_DEC, o->at, 0);
  lk_hit(ur - 24, v - h, ur + 24, v + h, H_INC, o->at, 0);
}
static void lk_store(int x0, int x1, int y, uint32_t pm) { /* a row's ground, on the empty canvas */
  uint32_t* p = C + (size_t)y * CW;
  for(int x = x0; x < x1; x++) p[x] = pm;
}

/* ================ Layers: one slant, the chosen row a clear slice of the game ================ */
static void draw_layers(int page, int pad, uint64_t now) {
  int light = th_is_light(), at = g_lk_at, n = g_nlr;
  const float H = 100, O = 184;
  uint32_t ink = light ? 0xff17181bu : 0xffe9e9eeu, dark = light ? 0xfff6f6f8u : 0xff08090cu;
  float tot = (n - 1) * H + O, top = VT + 96, bot = VB - 104, y0 = 548 - tot / 2, p = g_lk_pos, t = lk_since(now);
  if(tot > bot - top) { /* too many for the window: the list moves, its chosen row near the middle */
    y0 = 540 - O / 2 - p * H;
    y0 = fmaxf(bot - tot, fminf(top, y0));
  }
  float s0 = y0 + p * H, s1 = s0 + O;
  /* the ground: dark on the left, the game showing through on the right, and the chosen row's slice left clear */
  uint32_t lut[256];
  for(int i = 0; i < 256; i++) {
    float g = i / 255.f, a = g < .38f ? .965f : g < .62f ? .965f - (g - .38f) / .24f * .125f : .84f - (g - .62f) / .38f * .2f;
    lut[i] = premul(alpha_mul(dark, light ? fminf(1, a + .02f) : a));
  }
  r_add(&g_drawn, 0, 0, CW, CH);
  lk_space(1);
  float k = 1 / LS;
  for(int y = 0; y < CH; y++) {
    float a = (.5f - CW * .5f) * k, b = (y + .5f - CH * .5f) * k, u = a * lk_c - b * lk_s + 960, v = a * lk_s + b * lk_c + 540, dv = lk_s * k;
    uint32_t* q = C + (size_t)y * CW;
    int g = (int)((u + 120) * 255 / 2160 * 65536), dg = (int)(lk_c * k * 255 / 2160 * 65536), x = 0;
    /* where the row crosses the slice: soft edges a pixel up and down, nothing between them */
    float px = 1 / (dv * LS);
    int xa = (int)fmaxf(0, fminf((float)CW, (s0 - v) / dv - px)), xb = (int)fmaxf(0, fminf((float)CW, (s0 - v) / dv + px + 1)),
        xc = (int)fmaxf(0, fminf((float)CW, (s1 - v) / dv - px)), xd = (int)fmaxf(0, fminf((float)CW, (s1 - v) / dv + px + 1));
#define LGROUND() lut[g < 0 ? 0 : g > 255 << 16 ? 255 : g >> 16]
    for(; x < xa; x++, g += dg) q[x] = LGROUND();
    for(; x < xd; x++, g += dg) {
      if(x == xb && xc > xb) g += dg * (xc - xb), x = xc;
      float vv = v + dv * x, e = fminf(vv - s0, s1 - vv) * LS + .5f;
      if(e >= 1 || x >= CW) continue;
      uint32_t c = LGROUND();
      unsigned m = e > 0 ? (unsigned)((1 - e) * 256) : 256;
      q[x] = ((c & 0xff00ffu) * m >> 8 & 0xff00ffu) | ((c >> 8 & 0xff00ffu) * m & 0xff00ff00u);
    }
    for(; x < CW; x++, g += dg) q[x] = LGROUND();
#undef LGROUND
  }
  float U0 = UL - 120, U1 = UR + 120;
  g_hit_slant_new = 1;
  for(int i = 0; i < n; i++) {
    const LRow* o = &g_lr[i];
    float w = 1 - fminf(1, fabsf(i - p)), y = y0 + i * H + (O - H) * cl01(i - p), h = H + (O - H) * w;
    if(i + 1 > p && i < p) y = y0 + i * H; /* (the two rows the slice moves between share it) */
    float ly = y + h / 2 + 780 * LK_SIN, fade = i == at ? 1 : cl01(fminf(ly - VT - 105, VB - 70 - ly) / 26); /* (where its name is on the window) */
    if(fade <= 0) continue;
    float in = ease_out((t - i * .032f) / .36f) * fade, off = -620 * (1 - ease_out((t - i * .032f) / .36f)), mid = y + h / 2;
    int on = i == at;
    if(on) { /* the slab in the game's colour, then the slice */
      float e0 = ease_out(t / .34f), end = 810 - (1 - e0) * 900;
      if(o->frac >= 0) {
        float x = 810 + (UR + 60 - 810) * o->frac;
        lfill(x, s0, U1, s1, 0, 0, 0, alpha_mul(dark, .84f), alpha_mul(dark, .84f));
        LBOX(x - 3.5f, s0, x + 3.5f, s1, 0xffffffffu);
      }
      LBOX(740, s0, U1, s0 + 3, 0xb0ffffffu);
      LBOX(740, s1 - 3, U1, s1, 0xb0ffffffu);
      lfill(U0, s0, end, s1, 44, 0, 0, cmix(AC, 0xff000000u, .22f), AC);
    } else
      LBOX(U0, i > p ? y + h - 1 : y, U1, i > p ? y + h : y + 1, light ? 0x1c000000u : 0x17ffffffu);
    if(fade > .5f) lk_hit(U0, y + 2, U1, y + h - 2, H_ROW, o->at, o->steps);
    uint32_t c = cmix(alpha_mul(ink, in), ACINK, on ? w : 0);
    lic(o->icon, 42 + 22 * w, 126 + off, mid, alpha_mul(c, on ? 1 : .72f));
    float ts = 46 + 28 * w, tu = 180 + 24 * w + off;
    int lines = on && w > .5f && o->note ? 1 + (ltw(F_BARLOW, 28, o->note) > 545) : 0;
    lt(w > .5f ? F_BARLOW_X : F_BARLOW, ts, tu, mid + ts * .35f - lines * 17, c, o->label, A_L, on ? 545 : 660);
    if(lines) lnote(F_BARLOW, 28, tu + 2, mid + ts * .35f - lines * 17 + 37, 32, alpha_mul(c, .86f), o->note, A_L, 545);
    if(o->val[0]) {
      float vs = 42 + 24 * w, room = UR - 940;
      if(on) {
        float vw = fminf(ltw(F_BARLOW_X, vs, o->val), room), pw = vw + 52 + (o->nopt ? o->nopt * 22 + 14 : 0), g = g_mouse && o->steps ? 44 : 0;
        LBOX(864, mid - 48, 864 + pw + 2 * g, mid + 48, alpha_mul(dark, .84f));
        lt(F_BARLOW_X, vs, 890 + g, mid + vs * .35f, light ? 0xff17181bu : 0xffffffffu, o->val, A_L, room);
        if(o->nopt) lk_dots(890 + g + vw + 22, mid + 2, o->nopt, o->opt, light ? 0xff17181bu : 0xffffffffu, A_L);
        lk_arrows(o, 890, 864 + pw + 2 * g - 26, mid, 48, light ? 0xff17181bu : 0xffffffffu);
      } else
        lt(F_BARLOW, vs, 890 + off, mid + vs * .35f, alpha_mul(ink, .9f * in), o->val, A_L, room);
    } else if(o->opens && on)
      ltri(745 - 44 * .5f - 24, mid, 13, 1, ACINK);
  }
  lk_space(0);
  char title[96], group[64];
  lk_title(page, title, sizeof title, group, sizeof group, &g_lr[at]);
  float x = UL + 112;
  x += lt(F_BARLOW_X, 40, x, VT + 72, ink, title, A_L, 700) + 18;
  if(group[0]) x += lt(F_BARLOW, 31, x, VT + 72, light ? cmix(AC, 0xff000000u, .35f) : cmix(AC, 0xffffffffu, .25f), group, A_L, 0) + 18;
  lt(F_BARLOW, 31, x, VT + 72, alpha_mul(ink, .68f), g_title, A_L, UR - 560 - x);
  lk_corners(page, pad, &g_lr[at], F_BARLOW, F_BARLOW_X);
}

/* ================ Dial: the same instrument as on Game Shelf's home screen, its lens the readout ================ */
#define DK .74f      /* its size against the home screen's */
#define DCU (UL + 214)
#define RAD(d) ((d) * 0.017453293f)
static uint32_t* g_dial;     /* the parts that do not turn, drawn once a window size: premultiplied, side g_dial_n, its middle the dial's */
static int g_dial_n;
static float metal(float deg, const float (*st)[2], int n) { /* a brushed ring's brightness round it */
  for(int i = 1; i < n; i++)
    if(deg <= st[i][0]) return st[i - 1][1] + (st[i][1] - st[i - 1][1]) * (deg - st[i - 1][0]) / (st[i][0] - st[i - 1][0]);
  return st[n - 1][1];
}
static void pix(float* o, float r, float g, float b, float a) { /* over what is there: r g b 0..1 */
  for(int i = 0; i < 3; i++) o[i] = o[i] * (1 - a) + (i ? i > 1 ? b : g : r) * a;
  o[3] = o[3] * (1 - a) + a;
}
static void dial_make(void) {
  int half = (int)(700 * DK * LS), n = half * 2;
  if(g_dial && g_dial_n == n) return;
  free(g_dial);
  g_dial_n = n;
  if(!(g_dial = (uint32_t*)calloc((size_t)n * n, 4))) return;
  static const float BEZ[][2] = {{0, .80f}, {26, .44f}, {70, .15f}, {120, .24f}, {175, .09f}, {220, .19f}, {270, .38f}, {325, .65f}, {360, .80f}};
  static const float RIM[][2] = {{0, .88f}, {40, .37f}, {110, .11f}, {190, .21f}, {250, .07f}, {320, .48f}, {360, .88f}};
  float dr = (DEEP >> 16 & 255) / 255.f, dg = (DEEP >> 8 & 255) / 255.f, db = (DEEP & 255) / 255.f, dl = fmaxf(.05f, lum(DEEP) / 255), inv = 1 / (DK * LS);
  for(int y = 0; y < n; y++)
    for(int x = 0; x < n; x++) {
      float X = (x + .5f - half) * inv, Y = (y + .5f - half) * inv, r = sqrtf(X * X + Y * Y), o[4] = {0, 0, 0, 0};
      if(r > 700) continue;
      { /* the shadow it throws */
        float sx = X - 22, sy = Y - 28, sr = sqrtf(sx * sx + sy * sy), q = cl01((700 - sr) / 84);
        pix(o, 0, 0, 0, q * q * .72f);
      }
#define EDGE(R) cl01(((R) - r) / inv + .5f)
      if(r < 626) {
        float deg = atan2f(X, -Y) * 57.29578f; /* from the top, clockwise */
        float b = metal(fmodf(deg + 60 + 720, 360), BEZ, 9), m = b / dl;
        pix(o, fminf(1, b * .25f + dr * m * .75f), fminf(1, b * .25f + dg * m * .75f), fminf(1, b * .25f + db * m * .75f), EDGE(624));
        pix(o, 0, 0, 0, EDGE(589) * .75f * cl01((r - 584) * .5f));                             /* the lip */
        pix(o, 1, 1, 1, .26f * cl01(1.6f - fabsf(r - 586)));
        if(r < 576) { /* the recessed ring the ports sit in */
          float q = r / 574, v = q < .70f ? .047f : q < .73f ? .047f + (q - .70f) / .03f * .075f : q < .84f ? .122f + (q - .73f) / .11f * .03f : q < .96f ? .152f - (q - .84f) / .12f * .056f : .096f - (q - .96f) / .04f * .045f;
          float cy = Y - 14, inr = cl01((sqrtf(X * X + cy * cy) - 540) / 34);
          v = v * (1 - inr * .8f) + (Y > 0 ? .10f * cl01(1 - fabsf(r - 572) / 2.5f) : 0);
          pix(o, v, v * 1.03f, v * 1.12f, EDGE(574));
        }
        if(r > 412 && r < 430) { /* the scale's marks */
          float a2 = fmodf(deg + 360 + 1, 2) - 1, big = fmodf(fabsf(roundf((deg + 360) / 2)), 5) < .5f ? 428 : 421;
          float w = cl01(1.5f - fabsf(a2) * r * .01745f) * cl01(r - 413) * cl01(big - r + .5f);
          pix(o, 1, 1, 1, w * .44f);
        }
        if(r < 434 && r > 406) pix(o, 0, 0, 0, .5f * cl01((434 - r) / 26) * cl01((434 - r) / 26));
        if(r < 410) {
          float b2 = metal(fmodf(deg - 120 + 720, 360), RIM, 7);
          pix(o, b2, b2, b2 * 1.02f > 1 ? 1 : b2 * 1.02f, EDGE(408));
        }
        if(r < 398) { /* the glass: the game's colour, dark, a little of the picture coming through; light falls on it from above */
          float k = EDGE(396), q = cl01(r / 396), bright = .35f + .65f * q;
          for(int i = 0; i < 4; i++) o[i] *= 1 - k;
          pix(o, .032f + dr * .42f * bright, .034f + dg * .42f * bright, .042f + db * .42f * bright, .90f * k);
          pix(o, 0, 0, 0, k * .62f * cl01((r - 318) / 78) * cl01((r - 318) / 78));
          float gx = (X + 95) / 253, gy = (Y + 364) / 182, gl = cl01(1 - sqrtf(gx * gx + gy * gy));
          pix(o, 1, 1, 1, k * .22f * gl);
          pix(o, 0, 0, 0, k * .55f * cl01(1.6f - fabsf(r - 395)));
        }
      }
#undef EDGE
      uint32_t px = 0;
      for(int i = 0; i < 4; i++) px |= (uint32_t)(cl01(o[i]) * 255 + .5f) << (8 * i);
      g_dial[(size_t)y * n + x] = px;
    }
}
typedef struct {
  int at;
  float q, e; /* its place in the pattern, how much of the pixel is grip */
} KPix;
static KPix* g_kn;
static int g_nkn, g_kn_w, g_kn_h;
static uint32_t* g_dial_bg; /* the window with the ground and the still instrument */
static int g_bg_w, g_bg_h, g_bg_ok;
static void dial_knurl(float cu, float turn) { /* the ridged grip round the rim: it turns with the ring */
  float cx, cy, r0 = 591 * DK * LS, r1 = 622 * DK * LS;
  if(cu == DCU && g_kn && g_kn_w == CW && g_kn_h == CH) {
    float tq = turn / 1.8f;
    uint32_t lit[64][2];
    for(int i = 0; i < 64; i++) {
      float w = cosf(i / 64.f * 6.2831853f);
      lit[i][0] = w > 0 ? 0xffffffffu : 0xff000000u;
      lit[i][1] = (uint32_t)((w > 0 ? w * .20f : -w * .62f) * 256);
    }
    for(int i = 0; i < g_nkn; i++) {
      float q = g_kn[i].q + tq;
      const uint32_t* l = lit[(int)((q - floorf(q)) * 64) & 63];
      unsigned a = (unsigned)(l[1] * g_kn[i].e * .996f);
      blend_pm(C + g_kn[i].at, a << 24 | (l[0] & 1 ? a * 0x10101u : 0), a);
    }
    return;
  }
  int keep = cu == DCU, cap = 0;
  if(keep) {
    free(g_kn);
    g_kn = NULL, g_nkn = 0, g_kn_w = CW, g_kn_h = CH;
  }
  lk_px(cu, 540, &cx, &cy);
  int X0 = (int)fmaxf(0, cx - r1 - 1), X1 = (int)fminf((float)CW, cx + r1 + 2), Y0 = (int)fmaxf(0, cy - r1 - 1), Y1 = (int)fminf((float)CH, cy + r1 + 2);
  for(int y = Y0; y < Y1; y++) {
    float dy = y + .5f - cy, in2 = r0 * r0 - dy * dy;
    int skip0 = in2 > 0 ? (int)(cx - sqrtf(in2)) + 1 : 1 << 30, skip1 = in2 > 0 ? (int)(cx + sqrtf(in2)) - 1 : 0;
    for(int x = X0; x < X1; x++) {
      if(x > skip0 && x < skip1) x = skip1;
      float dx = x + .5f - cx, r = sqrtf(dx * dx + dy * dy), e = cl01(r - r0 + .5f) * cl01(r1 - r + .5f);
      if(e <= 0) continue;
      float a = atan2f(dy, dx) * 57.29578f + turn, q = a / 1.8f, w = cosf((q - floorf(q)) * 6.2831853f); /* -1 groove .. 1 ridge */
      if(keep) {
        if(g_nkn == cap) {
          KPix* m = (KPix*)realloc(g_kn, (size_t)(cap = cap ? cap * 2 : 65536) * sizeof *m);
          if(!m) free(g_kn), g_kn = NULL, keep = 0;
          else g_kn = m;
        }
        if(keep) g_kn[g_nkn++] = (KPix){y * CW + x, (a - turn) / 1.8f, e};
      }
      blend(C + (size_t)y * CW + x, w > 0 ? 0xffffffffu : 0xff000000u, e * (w > 0 ? w * .20f : -w * .62f));
    }
  }
}
static void draw_dial(int page, int pad, uint64_t now) {
  int light = th_is_light(), at = g_lk_at, n = g_nlr;
  float t = lk_since(now), open = ease_out((now - g_open_ns) / 3.4e8f), p = g_lk_pos, cu = DCU - 620 * (1 - open);
  uint32_t ink = light ? 0xff15161au : 0xffffffffu, veil = light ? 0xfff1f2f5u : cmix(0xff07080au, DEEP, .10f), glow = cmix(AC, 0xffffffffu, .22f);
  r_add(&g_drawn, 0, 0, CW, CH);
  int still = open >= 1;
  if(still && g_bg_ok && g_bg_w == CW && g_bg_h == CH) memcpy(C, g_dial_bg, (size_t)CW * CH * 4);
  else {
    for(int x = 0; x < CW; x++) { /* the ground: dark behind the words, the game clear on the right. One row, then copied down */
      float g = (x / LS) / (UR - UL), a = g < .30f ? .97f : g < .58f ? .97f - (g - .30f) / .28f * .11f : g < .97f ? .86f * (1 - (g - .58f) / .39f) : 0;
      C[x] = premul(alpha_mul(veil, a));
    }
    for(int y = 1; y < CH; y++) memcpy(C + (size_t)y * CW, C, (size_t)CW * 4);
    dial_make();
    if(g_dial) {
      float cx, cy;
      lk_px(cu, 540, &cx, &cy);
      int gx = (int)cx - g_dial_n / 2, gy = (int)cy - g_dial_n / 2;
      for(int y = gy < 0 ? -gy : 0; y < g_dial_n && gy + y < CH; y++)
        for(int x = gx < 0 ? -gx : 0; x < g_dial_n && gx + x < CW; x++) {
          uint32_t s = g_dial[(size_t)y * g_dial_n + x];
          if(s >> 24) blend_pm(C + (size_t)(gy + y) * CW + gx + x, s, s >> 24);
        }
    }
    if(still && (g_bg_w != CW || g_bg_h != CH)) {
      free(g_dial_bg);
      g_dial_bg = (uint32_t*)malloc((size_t)CW * CH * 4);
      g_bg_w = CW, g_bg_h = CH;
    }
    if(still && g_dial_bg) memcpy(g_dial_bg, C, (size_t)CW * CH * 4), g_bg_ok = 1;
  }
  dial_knurl(cu, p * 40);
  /* the ports on the ring: a row each, the chosen one at the pointer */
  for(int d = -5; d <= 5; d++) {
    int i = (int)lroundf(p) + d;
    float a = (i - p) * 40;
    if(a < -182 || a > 178) continue;
    for(int q = 0; q < 3; q++) {
      float b = RAD(a + 13.3f + q * 6.7f);
      ldisc(cu + 491 * DK * cosf(b), 540 + 491 * DK * sinf(b) + 1.2f, 4.2f, 0x34ffffffu);
      ldisc(cu + 491 * DK * cosf(b), 540 + 491 * DK * sinf(b), 4, 0xff050607u);
    }
    float px = cu + 491 * DK * cosf(RAD(a)), py = 540 + 491 * DK * sinf(RAD(a));
    if(i < 0 || i >= n) {
      ldisc(px, py + 1.5f, 10, 0x34ffffffu);
      ldisc(px, py, 10, 0xff050607u);
      continue;
    }
    int on = i == at;
    float w = 1 - fminf(1, fabsf(i - p));
    if(on) lring(px, py, 0, 52, 0, 7, 26, alpha_mul(AC, .75f * w));
    ldisc(px, py, 50, on ? cmix(0xff3a3c42u, 0xffffffffu, w) : 0xff3a3c42u);
    ldisc(px, py, 48.5f - 5 * (on ? w : 0), 0xff0a0b0du);
    ldisc(px, py + 1.5f, 43.5f, 0xff1a1c20u);
    ldisc(px, py + 2.5f, 42, 0xff101114u);
    lic(g_lr[i].icon, 40, px, py, on ? 0xffffffffu : 0xa8ffffffu);
    lk_hit(px - 46, py - 46, px + 46, py + 46, H_ROW, g_lr[i].at, g_lr[i].steps);
  }
  /* the pointer */
  {
    float x0 = cu + 572 * DK, X[5] = {0, .26f, 1, 1, .26f}, Y[5] = {0, -21, -12, 12, 21}, cx, cy, k = 104 * DK;
    int bx0, by0, bx1, by1;
    lk_px(x0, 540, &cx, &cy);
    if(lk_box(x0 - 2, 515, x0 + k + 2, 575, &bx0, &by0, &bx1, &by1))
      for(int pass = 0; pass < 2; pass++)
        for(int y = by0; y < by1; y++)
          for(int x = bx0; x < bx1; x++) {
            float a = (x + .5f - cx) / LS, b = (y + .5f - cy) / LS - (pass ? 0 : 5), e = 1e9f;
            for(int i = 0; i < 5; i++) {
              float ax = X[i] * k, ay = Y[i] * DK, ex = X[(i + 1) % 5] * k - ax, ey = Y[(i + 1) % 5] * DK - ay;
              e = fminf(e, (ex * (b - ay) - ey * (a - ax)) / sqrtf(ex * ex + ey * ey));
            }
            e = pass ? e * LS + .5f : (e + 3) / 6 * .6f;
            if(e <= 0) continue;
            float q = b / (21 * DK);
            uint32_t c = !pass ? 0xff000000u : a > 38 * DK && fabsf(b) < 2.6f ? AC : q < 0 ? cmix(0xffffffffu, 0xffd2d4dau, 1 + q) : cmix(0xffa9acb4u, 0xffe9eaeeu, q);
            blend(C + (size_t)y * CW + x, c, e > 1 ? 1 : e);
          }
  }
  /* the lens: what the chosen row is set to */
  const LRow* o = &g_lr[at];
  float lx = cu + 46, lw = 330;
  char title[96], group[64];
  lk_title(page, title, sizeof title, group, sizeof group, o);
  if(group[0] && page != OVL_PAGE_CHEATPICK) snprintf(title, sizeof title, "%s", group);
  const uint32_t W = 0xffffffffu, W2 = 0xc9ffffffu;
  if(o->big[0]) {
    float bw = ltw(F_LEXEND, 112, o->big), pw = ltw(F_LEXEND, 50, "%"), x = lx - (bw + pw + 4) / 2;
    lt(F_LEXEND, 112, x, 562, W, o->big, A_L, 0);
    lt(F_LEXEND, 50, x + bw + 4, 562, W, "%", A_L, 0);
    const char* rest = strchr(o->val, '%');
    rest = rest && rest[1] == ' ' ? rest + 2 : title;
    lt(F_LEXEND, 24, lx, 606, W2, rest, A_C, lw);
  } else {
    lic(o->icon, 84, lx, o->val[0] ? 470 : 482, W);
    if(o->val[0]) {
      lt(F_LEXEND_B, 46, lx, 584, W, o->val, A_C, lw);
      if(o->nopt) lk_dots(lx, 616, o->nopt, o->opt, W, A_C);
      lt(F_LEXEND, 23, lx, o->nopt ? 660 : 624, W2, title, A_C, lw);
    } else {
      lt(F_LEXEND_B, 38, lx, 586, W, title, A_C, lw);
      lt(F_LEXEND, 22, lx, 626, W2, g_title, A_C, lw);
    }
  }
  /* round the rim: how far along a number is, or which of a few */
  int seg = o->frac >= 0 ? 45 : o->nopt;
  if(seg > 0) {
    float sp = 124.f / seg, gap = o->frac >= 0 ? .5f : 1, grow = ease_out((t - .1f) / .4f);
    int lit = (int)(45 * o->frac * grow + .5f);
    for(int i = 0; i < seg; i++) {
      int on = o->frac >= 0 ? i < lit : i == o->opt;
      lring(cu, 540, 640 * DK, 664 * DK, RAD(-62 + i * sp + gap), RAD(-62 + (i + 1) * sp - gap), 0, on ? glow : light ? 0x30000000u : 0x2cffffffu);
    }
  }
  /* the names on an arc round it */
  for(int i = 0; i < n; i++) {
    float d = i - p, a = fabsf(d), deg = d < 0 ? -1 : 1, w = 1 - fminf(1, a);
    if(a > 4.6f) continue;
    deg *= a < 1 ? a * 14.5f : 14.5f + (a - 1) * 9.5f;
    float R = 566, x = cu + R * cosf(RAD(deg)), y = 540 + R * sinf(RAD(deg)), size = 38 + 22 * w, op = cl01(1 - a * .15f) * cl01((4.6f - a) * 2) * ease_out((t - .03f * a) / .3f);
    const LRow* q = &g_lr[i];
    int on = i == at;
    float room = UR - 60 - x;
    lk_hit(x - 10, y - 38, x + fminf(room, 760), y + 38, H_ROW, q->at, q->steps);
    float tw = lt(w > .5f ? F_LEXEND_B : F_LEXEND, size, x, y + size * .35f - (on && q->note ? 14 * w : 0), alpha_mul(ink, on ? op : op * .80f), q->label, A_L, room > 800 ? 800 : room);
    if(on && w > .5f) {
      float nw = lnote(F_LEXEND, 25, x + 2, y + 44, 32, alpha_mul(ink, .85f * (w * 2 - 1)), q->note, A_L, 720);
      (void)nw;
      if(q->opens) ltri(x + tw + 34, y - 10, 12, 1, light ? cmix(AC, 0xff000000u, .2f) : glow);
      lk_arrows(q, x + tw + 44, x + tw + 104, y - 12, 34, ink);
    } else if(q->val[0])
      lt(F_LEXEND, 27, x + tw + 22, y + 12, alpha_mul(ink, op * .60f), q->val, A_L, UR - 60 - x - tw - 22);
  }
  lk_corners(page, pad, o, F_LEXEND, F_LEXEND_B);
}

/* ================ Clean: one edge. The names on one side, the game itself on the other ================ */
static void draw_clean(int page, int pad, uint64_t now) {
  int light = th_is_light(), at = g_lk_at, n = g_nlr;
  uint32_t paper = light ? 0xfff7f7f8u : 0xff111113u, ink = light ? 0xff121214u : 0xfff5f5f6u, muted = light ? 0xff6d6d75u : 0xff96969fu;
  float open = ease_out((now - g_open_ns) / 3.4e8f), p = g_lk_pos, t = ease_out(lk_since(now) / .28f);
  /* the game's window: it keeps the picture's own height when bars would show inside it */
  float ph = fminf(VB - VT, (UR - UL) * 9 / 16), f0 = 960, f1 = UR - 48, g0 = fmaxf(VT + 48, 540 - ph / 2), g1 = 1080 - g0, rad = 28;
  g_lk_shift = ((f0 + f1) / 2 - 960) * LS * open;
  f0 = UL + (f0 - UL) * open, f1 = UR + (f1 - UR) * open, g0 = VT + (g0 - VT) * open, g1 = VB + (g1 - VB) * open;
  r_add(&g_drawn, 0, 0, CW, CH);
  uint32_t pm = premul(paper);
  float X0, Y0, X1, Y1, R = rad * LS * open + .01f;
  lk_px(f0, g0, &X0, &Y0);
  lk_px(f1, g1, &X1, &Y1);
  uint32_t lut[512];
  for(int i = 0; i < 512; i++) { /* the shade the values stand on */
    float g = i / 511.f, a = g < .46f ? .77f - g / .46f * .25f : g < .9f ? .52f * (1 - (g - .46f) / .44f) : 0;
    lut[i] = (uint32_t)(a * open * 255 + .5f) << 24;
  }
  for(int y = 0; y < CH; y++) {
    float yy = y + .5f;
    if(yy < Y0 - 1 || yy > Y1 + 1) {
      lk_store(0, CW, y, pm);
      continue;
    }
    int a = (int)fmaxf(0, X0 - 1), b = (int)fminf((float)CW, X1 + 2);
    lk_store(0, a, y, pm);
    lk_store(b, CW, y, pm);
    uint32_t* q = C + (size_t)y * CW;
    int kk = (int)((a + .5f - X0) / (X1 - X0) * 511 * 65536), dk = (int)(511 * 65536 / (X1 - X0)), in0 = (int)(X0 + R) + 2, in1 = (int)(X1 - R) - 2, mid = yy > Y0 + 1 && yy < Y1 - 1;
    for(int x = a; x < b; x++) {
      if(x == in0 && mid)
        for(int g = kk + dk * (x - a); x < in1; x++, g += dk) q[x] = lut[g >> 16];
      float xx = x + .5f, qx = fmaxf(X0 + R - xx, xx - X1 + R), qy = fmaxf(Y0 + R - yy, yy - Y1 + R), e;
      e = qx > 0 && qy > 0 ? R - sqrtf(qx * qx + qy * qy) : fminf(R - qx, R - qy);
      int k = (int)((xx - X0) / (X1 - X0) * 511);
      q[x] = lut[k < 0 ? 0 : k > 511 ? 511 : k];
      e = .5f - e;
      if(e > 0) blend(q + x, paper, e > 1 ? 1 : e);
    }
  }
  const float NR = 908, VL = 1012;
  for(int i = 0; i < n; i++) {
    const LRow* o = &g_lr[i];
    float d = i - p, a = fabsf(d), w = 1 - fminf(1, a), y = 540 + (d < 0 ? -1 : 1) * (a < 1 ? a * (d > 0 ? 172 : 122) : (d > 0 ? 172 : 122) + (a - 1) * 75);
    if(y < VT + 115 || y > VB - 112) continue;
    int on = i == at;
    float size = 35 + 45 * w, base = y + size * .345f, op = t * cl01(1.05f - a * .06f) * cl01(fminf(y - VT - 115, VB - 112 - y) / 24);
    lk_hit(UL, y - (on ? 60 : 37), UR, y + (on ? 100 : 37), H_ROW, o->at, o->steps);
    lt(F_GEIST_B, size, NR, base, alpha_mul(cmix(muted, ink, w), op), o->label, A_R, NR - UL - 56);
    float room = f1 - VL - 50;
    if(o->val[0]) {
      float g = on && g_mouse && o->steps ? 46 : 0, vw = lt(F_GEIST, size, VL + g, base, alpha_mul(0xffffffffu, op * (.82f + .18f * w)), o->val, A_L, room - 2 * g);
      if(on) lk_arrows(o, VL + 12, VL + g + vw + 34, y, 44, 0xffffffffu);
    } else if(o->opens && w > 0)
      ltri(VL + 16, y + 2, 17, 1, alpha_mul(0xffffffffu, w));
    else if(on && w > .5f)
      lic(o->icon, 58, VL + 30, y, alpha_mul(0xffffffffu, w * 2 - 1));
    if(on && w > .5f) {
      float s = w * 2 - 1;
      lnote(F_GEIST, 28, NR - 2, y + 86, 36, alpha_mul(muted, s), o->note, A_R, 862);
      if(o->frac >= 0) {
        lfill(VL + 2, y + 74, VL + 422, y + 80, 0, 0, 3, alpha_mul(0x55ffffffu, s), alpha_mul(0x55ffffffu, s));
        if(o->frac > 0) lfill(VL + 2, y + 74, VL + 2 + fmaxf(6, 420 * o->frac), y + 80, 0, 0, 3, alpha_mul(0xffffffffu, s), alpha_mul(0xffffffffu, s));
      } else if(o->nopt)
        lk_dots(VL + 2, y + 78, o->nopt, o->opt, alpha_mul(0xffffffffu, s), A_L);
    }
  }
  char title[96], group[64], clk[16], bt[64], line[160], pt[32];
  lk_title(page, title, sizeof title, group, sizeof group, &g_lr[at]);
  float x = UL + 64, v = VT + 80;
  x += lt(F_GEIST_B, 27, x, v, alpha_mul(ink, open), title, A_L, 0) + 16;
  lt(F_GEIST, 27, x, v, alpha_mul(muted, open), group[0] ? group : g_title, A_L, NR - x);
  menu_clock(clk, sizeof clk);
  fmt_time(pt, sizeof pt, plat_ns() - g_t_start);
  int pct, chg, low, bat = menu_battery(bt, sizeof bt, &pct, &chg, &low);
  LHint h[4];
  int nh = lk_hints(page, pad, &g_lr[at], h);
  v = VB - 58, x = UL + 64;
  for(int i = 0; i < nh; i++) {
    if(!strcmp(h[i].cap, "<>")) {
      ltri(x + 6, v - 9, 7, -1, ink), ltri(x + 26, v - 9, 7, 1, ink);
      x += 42;
    } else
      x += lt(F_GEIST_B, 27, x, v, alpha_mul(ink, open), h[i].cap, A_L, 0) + 10;
    x += lt(F_GEIST, 27, x, v, alpha_mul(muted, open), h[i].what, A_L, 0) + 30;
  }
  snprintf(line, sizeof line, "%s%s%s", bat ? bt : "", bat ? "   " : "", clk);
  lt(F_GEIST, 27, NR, v, alpha_mul(low && bat ? 0xffe0483eu : muted, open), line, A_R, NR - x - 20);
  g_card_y0 = 80 * LS, g_card_y1 = CH - 150 * LS;
}

/* ================ Cinema: the game is the screen. Its left side goes dark behind a few plain words ================ */
static void draw_cinema(int page, int pad, uint64_t now) {
  int light = th_is_light(), at = g_lk_at, n = g_nlr;
  uint32_t paper = light ? 0xfffafafbu : 0xff08080au, ink = light ? 0xff121214u : 0xffffffffu, muted = light ? 0xff3f3f46u : 0xffd9d9deu;
  float p = g_lk_pos, t = ease_out(lk_since(now) / .28f), x = UL + 104;
  int f = light ? F_LEXEND_B : F_LEXEND;
  r_add(&g_drawn, 0, 0, CW, CH);
  uint32_t lut[1024];
  for(int i = 0; i < 1024; i++) { /* the shade, from the left edge to 1720 */
    float g = cl01((i / 1023.f - .30f) / .70f), a = (light ? .93f : .90f) * (1 - g * g * (3 - 2 * g)); /* (no step where it begins to clear) */
    lut[i] = premul(alpha_mul(paper, a));
  }
  int xe = (int)fminf((float)CW, 1720 * LS);
  uint32_t* row = C;
  for(int i = 0; i < xe; i++) row[i] = lut[(int)(i / (1720 * LS) * 1023)];
  for(int y = 1; y < CH; y++) memcpy(C + (size_t)y * CW, row, (size_t)xe * 4);
  for(int i = 0; i < n; i++) {
    const LRow* o = &g_lr[i];
    float d = i - p, a = fabsf(d), w = 1 - fminf(1, a), dn = d > 0 ? 156 : 104, y = 540 + (d < 0 ? -1 : 1) * (a < 1 ? a * dn : dn + (a - 1) * 74);
    if(y < VT + 175 || y > VB - 125) continue;
    int on = i == at;
    float size = 37 + 25 * w, base = y + size * .345f, op = t * cl01(1.08f - a * .1f) * cl01(fminf(y - VT - 175, VB - 125 - y) / 24);
    lk_hit(UL, y - (on ? 50 : 37), 1300, y + (on ? 96 : 37), H_ROW, o->at, o->steps);
    float vs = 28 + 17 * w, tw = lt(w > .5f ? F_LEXEND_B : f, size, x, base, alpha_mul(cmix(muted, ink, w), op), o->label, A_L, o->val[0] ? 700 : 1000), vx = x + tw + 24 + 10 * w;
    if(o->val[0]) {
      float vw = lt(f, vs, vx, base, alpha_mul(muted, op * (.74f + .26f * w)), o->val, A_L, 420);
      if(on) lk_arrows(o, vx + vw + 44, vx + vw + 104, y, 40, ink);
    } else if(o->opens && w > 0)
      ltri(x + tw + 34, y + 2, 13, 1, alpha_mul(ink, w));
    if(on && w > .5f) {
      float s = w * 2 - 1, v = y + 54;
      if(o->frac >= 0) {
        uint32_t back = alpha_mul(ink, .24f * s), c = alpha_mul(ink, s);
        lfill(x + 2, v - 3, x + 422, v + 3, 0, 0, 3, back, back);
        if(o->frac > 0) lfill(x + 2, v - 3, x + 2 + fmaxf(6, 420 * o->frac), v + 3, 0, 0, 3, c, c);
      } else if(o->nopt)
        lk_dots(x + 2, v, o->nopt, o->opt, alpha_mul(ink, s), A_L);
      else v -= 22;
      if(o->note) lnote(f, 25, x + 2, v + 40, 32, alpha_mul(muted, s * .92f), o->note, A_L, 820);
    }
  }
  char title[96], group[64], clk[16], bt[64], line[160], pt[32];
  lk_title(page, title, sizeof title, group, sizeof group, &g_lr[at]);
  float u = x, v = VT + 92;
  u += lt(F_LEXEND_B, 27, u, v, ink, title, A_L, 0) + 16;
  lt(f, 27, u, v, muted, group[0] ? group : g_title, A_L, 1000 - u + UL);
  menu_clock(clk, sizeof clk);
  fmt_time(pt, sizeof pt, plat_ns() - g_t_start);
  int pct, chg, low, bat = menu_battery(bt, sizeof bt, &pct, &chg, &low);
  snprintf(line, sizeof line, "%s   Played %s", clk, pt);
  u = x + lt(f, 23, x, v + 38, muted, line, A_L, 0) + 22;
  if(bat) lt(f, 23, u, v + 38, low ? 0xffe0483eu : muted, bt, A_L, 0);
  LHint h[4];
  int nh = lk_hints(page, pad, &g_lr[at], h);
  v = VB - 72, u = x;
  for(int i = 0; i < nh; i++) {
    if(!strcmp(h[i].cap, "<>")) {
      ltri(u + 6, v - 9, 7, -1, ink), ltri(u + 26, v - 9, 7, 1, ink);
      u += 42;
    } else
      u += lt(F_LEXEND_B, 25, u, v, ink, h[i].cap, A_L, 0) + 10;
    u += lt(f, 25, u, v, muted, h[i].what, A_L, 0) + 30;
  }
  g_card_y0 = 80 * LS, g_card_y1 = CH - 150 * LS;
}

/* ================ Glass: the game, and one pane of frosted glass for the rows. The present pass puts the blurred picture under it ================ */
static void lk_pane(float u0, float v0, float u1, float v1, float rad, uint32_t tint, float lift) { /* the tint, its light edge, the shadow round it */
  float x0, y0, x1, y1, r = rad * LS, sp = 44 * LS, drop = 14 * LS, line = fmaxf(1, 1.5f * LS);
  lk_px(u0, v0, &x0, &y0);
  lk_px(u1, v1, &x1, &y1);
  int X0 = (int)fmaxf(0, x0 - sp), X1 = (int)fminf((float)CW, x1 + sp + 1), Y0 = (int)fmaxf(0, y0 - sp), Y1 = (int)fminf((float)CH, y1 + sp + drop + 1);
  float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
  for(int y = Y0; y < Y1; y++) {
    uint32_t* q = C + (size_t)y * CW;
    float yy = y + .5f, qy = fabsf(yy - cy) - hh + r, sy = fabsf(yy - cy - drop) - hh + r, g = lift * cl01(1 - (yy - y0) / (y1 - y0));
    uint32_t in = cmix(tint, (tint & 0xff000000u) | 0xffffffu, g), pin = premul(in), edge = premul(cmix(in, 0xffffffffu, .22f));
    int a = (int)(x0 + r) + 2, b = (int)(x1 - r) - 2, mid = yy > y0 + line + 1 && yy < y1 - line - 1;
    if(qy < 0) a = (int)(x0 + line) + 2, b = (int)(x1 - line) - 2;
    for(int x = X0; x < X1; x++) {
      if(mid && x == a)
        for(; x < b; x++) q[x] = pin;
      float qx = fabsf(x + .5f - cx) - hw + r, d = qx > 0 && qy > 0 ? sqrtf(qx * qx + qy * qy) - r : fmaxf(qx, qy) - r, e = cl01(.5f - d);
      if(e < 1) { /* the shadow, outside only */
        float s = qx > 0 && sy > 0 ? sqrtf(qx * qx + sy * sy) - r : fmaxf(qx, sy) - r, k = s <= 0 ? 1 : cl01(1 - s / sp);
        q[x] = (uint32_t)(k * k * .42f * 255 + .5f) << 24;
        if(e <= 0) continue;
      }
      uint32_t c = d > -line ? edge : pin;
      if(e >= 1) q[x] = c;
      else {
        unsigned m = (unsigned)(e * 256), o = q[x] >> 24;
        uint32_t rb = (c & 0xff00ffu) * m >> 8 & 0xff00ffu, ag = (c >> 8 & 0xff00ffu) * m & 0xff00ff00u;
        q[x] = (rb | ag) + ((o * (256 - m) >> 8) << 24);
      }
    }
  }
}
static void draw_glass(int page, int pad, uint64_t now) {
  int light = th_is_light(), at = g_lk_at, n = g_nlr;
  uint32_t ink = light ? 0xff101114u : 0xffffffffu, muted = light ? 0xff34363eu : 0xffdcdee5u;
  float open = ease_out((now - g_open_ns) / 3.2e8f), p = g_lk_pos, t = ease_out(lk_since(now) / .26f);
  const float RH = 80, PW = 740, HEAD = 88, FOOT = 104;
  int vis = (int)((VB - VT - 200 - HEAD - FOOT) / RH);
  if(vis > 8) vis = 8;
  if(vis > n) vis = n;
  float ph = HEAD + vis * RH + FOOT, x0 = UL + 80 - 90 * (1 - open), x1 = x0 + PW, v0 = 540 - ph / 2, y0 = v0 + HEAD, top = fmaxf(0, fminf((float)(n - vis), p - (vis - 1) * .5f));
  r_add(&g_drawn, 0, 0, CW, CH);
  uint32_t tint = light ? 0xffffffffu : 0xff15161cu;
  lk_pane(x0, v0, x1, v0 + ph, 34, alpha_mul(tint, g_lk_noglass ? .93f : light ? .76f : .70f), light ? .0f : .05f);
  lk_px(x0, v0, &g_lk_glass[0], &g_lk_glass[1]);
  lk_px(x1, v0 + ph, &g_lk_glass[2], &g_lk_glass[3]);
  g_lk_glass[4] = 34 * LS;
  g_lk_glass[5] = 74 * LS;
  /* the plate of the chosen row; a number fills it */
  const LRow* c = &g_lr[at];
  float py = y0 + (p - top) * RH + 4;
  uint32_t plate = light ? 0xa8ffffffu : 0x28ffffffu, fill = light ? alpha_mul(cmix(AC, 0xffffffffu, .55f), .85f) : 0x3effffffu;
  lfill(x0 + 18, py, x1 - 18, py + RH - 8, 0, 0, 22, plate, plate);
  if(c->frac > 0) lfill(x0 + 18, py, x0 + 18 + fmaxf(44, (PW - 36) * c->frac * ease_out((t - .1f) / .5f)), py + RH - 8, 0, 0, 22, fill, fill);
  for(int i = 0; i < n; i++) {
    const LRow* o = &g_lr[i];
    float w = 1 - fminf(1, fabsf(i - p)), y = y0 + (i - top + .5f) * RH - 0, op = t * cl01(1 + (i - top) * 2) * cl01(1 + (top + vis - 1 - i) * 2);
    if(op <= 0) continue;
    int on = i == at;
    if(op > .5f) lk_hit(x0, y - RH / 2 + 1, x1, y + RH / 2 - 1, H_ROW, o->at, o->steps);
    uint32_t col = alpha_mul(cmix(muted, ink, w), op);
    float ar = on && g_mouse && o->steps ? 96 : 0, vw = 0;
    if(o->val[0]) vw = lt(F_GEIST, 29, x1 - 44 - ar, y + 10 - (on && o->nopt ? 9 * w : 0), col, o->val, A_R, 300);
    else if(o->opens) ltri(x1 - 52, y, 9, 1, alpha_mul(col, .55f + .45f * w));
    if(on && o->nopt && w > .5f) lk_dots(x1 - 44 - ar - (o->nopt * 22 - 9), y + 21, o->nopt, o->opt, alpha_mul(ink, w * 2 - 1), A_L);
    if(on) lk_arrows(o, x1 - 104, x1 - 52, y, 36, ink);
    lt(w > .5f ? F_GEIST_B : F_GEIST, 34, x0 + 44, y + 12, col, o->label, A_L, PW - 88 - ar - (vw > 0 ? vw + 28 : o->opens ? 40 : 0));
  }
  char title[96], group[64];
  lk_title(page, title, sizeof title, group, sizeof group, c);
  float u = x0 + 44;
  u += lt(F_GEIST_B, 26, u, v0 + 54, ink, title, A_L, PW - 88) + 14;
  if(x1 - 44 - u > 80) lt(F_GEIST, 26, u, v0 + 54, muted, group[0] ? group : g_title, A_L, x1 - 44 - u);
  int two = c->note && ltw(F_GEIST, 25, c->note) > PW - 88;
  lnote(F_GEIST, 25, x0 + 44, v0 + ph - (two ? 58 : 42), 31, alpha_mul(muted, t), c->note, A_L, PW - 88);
  if(n > vis) { /* where in a long page this is */
    float a = y0 + 4, b = y0 + vis * RH - 4, h = (b - a) * vis / n, s = a + (b - a - h) * top / (n - vis);
    lfill(x1 - 11, s, x1 - 7, s + h, 0, 0, 2, alpha_mul(ink, .4f), alpha_mul(ink, .4f));
  }
  lk_corners(page, pad, c, F_GEIST, F_GEIST_B);
}

/* ---- the menu in a look (the present thread; compose has set g_lk_style 1) */
static void draw_look(int page, int sel, int pad, uint64_t now) {
  lk_colours();
  LS = fminf(CW / 1920.f, CH / 1080.f);
  UL = 960 - CW / LS / 2, UR = 960 + CW / LS / 2, VT = 540 - CH / LS / 2, VB = 540 + CH / LS / 2;
  lk_space(0);
  g_lk_shift = 0;
  memset(g_lk_glass, 0, sizeof g_lk_glass);
  int tool = page == OVL_PAGE_CONTROLS || (page == OVL_PAGE_TUNE && g_tlive);
  lk_glide(page, tool ? sel : lk_rows(page, sel), now);
  if(tool || g_nlr < 1) { /* a tool page: the look's ground, Classic's layout in its colours and font */
    uint32_t c = lk_id() == LK_CLEAN ? (th_is_light() ? 0xffe9e9ecu : 0xff0a0a0bu) : th_is_light() ? 0xeef1f2f5u : lk_id() == LK_DIAL ? alpha_mul(cmix(0xff07080au, DEEP, .35f), .93f) : 0xf008090cu;
    r_add(&g_drawn, 0, 0, CW, CH);
    for(int y = 0; y < CH; y++) lk_store(0, CW, y, premul(c));
    draw_menu(page, sel, pad, 1);
    return;
  }
  g_lk_style = 2;
  if(lk_id() == LK_LAYERS) draw_layers(page, pad, now);
  else if(lk_id() == LK_DIAL) draw_dial(page, pad, now);
  else if(lk_id() == LK_CINEMA) draw_cinema(page, pad, now);
  else if(lk_id() == LK_GLASS) draw_glass(page, pad, now);
  else draw_clean(page, pad, now);
  g_lk_style = 1;
}
