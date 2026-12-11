#version 450
#extension GL_GOOGLE_include_directive : require
#define UBO_SET 3
#define SSBO_SET 2
#define SSBO_BINDING 4
#include "world_common.glsl"
layout(set = 2, binding = 0) uniform sampler2D u_tex;
layout(set = 2, binding = 1) uniform sampler2D u_dos_tab;
layout(set = 2, binding = 2) uniform sampler2D u_ptab;
layout(set = 2, binding = 3) uniform sampler2D u_map_palette;
#define VARY in
V_LOCATIONS
layout(location = 0) out vec4 o_color;
vec4 glFragCoord;
      
  
 
 
 

 
   
  
float ti_len(vec3 v) { vec3 a = abs(v); float m = max(a.x, max(a.y, a.z)); return m + (a.x + a.y + a.z - m) * 0.25; }
vec3 ti_light(vec3 nn) {
  vec3 c = u_tiamb;
  for (int i = 0; i < 2; i++) {
    if (u_tilt[i] == 1) { float d = -dot(u_tilv[i].xyz, nn); if (d > 0.0) c += u_tilc[i].xyz * d; }
    else if (u_tilt[i] == 2) { vec3 l = u_tilv[i].xyz - v_world; float d = dot(l, nn); if (d > 0.0) c += u_tilc[i].xyz * d / max(ti_len(l), 1e-3); }
    else c += u_tilc[i].xyz;
  }
  c = min(c, vec3(1.0));
  vec3 acc = c; bool hit = false;
  for (int j = 0; j < 8; j++) {
    if (j >= u_tidn) break;
    vec3 dd = abs(v_sph.xyz - u_tidp[j].xyz);
    if (v_sph.w > 0.0 && (dd.x > u_tidp[j].w + v_sph.w || dd.y > u_tidp[j].w + v_sph.w || dd.z > u_tidp[j].w + v_sph.w)) continue;
    vec3 l = u_tidp[j].xyz - v_world; float d = dot(l, nn);
    hit = true;
    if (d > 0.0) acc += u_tidc[j].xyz * d / max(ti_len(l), 1e-3);
  }
  return hit ? min(c + acc, vec3(1.0)) : c;
}








   
   
   


 
 
 
    

vec3 dos_colour(float idx) { return texture(u_dos_tab, vec2((idx + 0.5) / 256.0, 16.5 / 17.0)).rgb; }
int dos_shadow_count() {
  if (u_shadow < 2) return 0;
  // The mask records how many projected polygons cover each pixel.
  // Each one applies the same LUMA row to the index already there.
  ivec2 offset = ivec2(u_vpo.x, u_fbh - u_vpo.y - u_vp.y);
  ivec2 size = textureSize(u_ptab, 0);
  ivec2 xy = ivec2(gl_FragCoord.xy) - offset + ivec2(0, size.y - int(u_vp.y));
  xy = clamp(xy, ivec2(0), size - 1);
  return int(texelFetch(u_ptab, xy, 0).r * 255.0 + 0.5);
}
float dos_shadow_index(float idx, int count) {
  if (u_shadow < 2) return idx;
  if (u_shadow == 2) return count > 0 ? 0.0 : idx;   /* DOS inset shadow fill, 0x50938 */
  int index = int(idx);
  for (int i = 0; i < count; i++) {
    int next = int(texelFetch(u_dos_tab, ivec2(index, u_shadow - 2), 0).r * 255.0 + 0.5);
    if (next == index) break;
    index = next;
  }
  return float(index);
}
float dos_shadow_index(float idx) { return dos_shadow_index(idx, dos_shadow_count()); }
#if DOS_LOOK
vec4 dos_texture_tap(vec2 uv, float lev, bool keyed) {
  vec4 t = textureLod(u_tex, uv, 0.0); float idx = floor(t.r * 255.0 + 0.5);
  if (lev >= 0.0) idx = floor(texture(u_dos_tab, vec2((idx + 0.5) / 256.0, (lev + 0.5) / 17.0)).r * 255.0 + 0.5);
  float a = keyed ? t.a : 1.0; return vec4(dos_colour(dos_shadow_index(idx)) * a, a);
}
vec4 dos_texture_filtered(vec2 uv, float lev, bool keyed) {
  vec2 size = vec2(textureSize(u_tex, 0)), p = uv * size - 0.5, w = fract(p), c = (floor(p) + 0.5) / size;
  vec4 top = mix(dos_texture_tap(c, lev, keyed), dos_texture_tap(c + vec2(1.0 / size.x, 0.0), lev, keyed), w.x);
  vec4 bottom = mix(dos_texture_tap(c + vec2(0.0, 1.0 / size.y), lev, keyed), dos_texture_tap(c + 1.0 / size, lev, keyed), w.x);
  vec4 t = mix(top, bottom, w.y); if (t.a > 0.0) t.rgb /= t.a; return t;
}
#endif
#if DOS_LOOK
vec4 dos_gclip(int i) { int b = i * 13; vec4 q = u_mvp * vec4(dos_float(b), dos_float(b + 1), dos_float(b + 2), 1.0); if (v_pit > 0) q.z = u_pit_z.x * q.w + u_pit_z.y; return q; }
float dos_gshade(int i, float g, float ramp) {
  int b = i * 13;
  if (world_vtx[i * 25 + 20] > 3.5)   /* each corner at its own level (0x4f6c8 -> the span's +0x2c), not the polygon's */
    g = (dos_dnib(dos_vertex_level(vec3(dos_float(b), dos_float(b + 1), dos_float(b + 2)), vec3(world_vtx[i * 25 + 17], world_vtx[i * 25 + 18], world_vtx[i * 25 + 19]), floor(dos_float(b + 10) + 0.5), v_pstart, v_lights), v_dnib) + 1.0) / 16.0;
  float level = dos_gouraud_level(floor(g * 16.0 - 0.5));
  return ramp >= 0.0 ? ramp + level : dos_float(b + 7) + dos_float(b + 6) * level;
}
int dos_q(float p) { return (int(trunc(p * 4.0)) + 2) >> 2; }
ivec2 dos_gvtx(vec4 q) { vec2 p = q.xy / q.w * 0.5 * u_vp; ivec2 c = ivec2(u_vp) / 2; return ivec2(c.x + dos_q(p.x), c.y - dos_q(p.y)); }
  
/* the textured light pass's checkerboard (0x7bd2c: the pixel pairs' accumulators offset by 0xc1258 / 0xc125c, swapped
 * every row): DOSBox, every LUMA row mapped to one colour, OUT3's ground - half a level (0x7fff) up where x + y is even;
 * dos_shading=smooth: its mean */
float dos_level_dither() {
  if (u_dos_smooth != 0) return 0.25;
  float px = floor(glFragCoord.x) - u_vpo.x, py = floor(glFragCoord.y) - u_vpo.y;
  return mod(px + py, 2.0) > 0.5 ? 32767.0 / 65536.0 : 0.0;   /* (py counts from the bottom here) */
}
/* signed division truncating towards zero, safe for INT_MIN (llvmpipe faults on abs(INT_MIN) / d) */
int dos_udiv(int n, int d) {
  uint un = n < 0 ? uint(-(n + 1)) + 1u : uint(n), ud = d < 0 ? uint(-(d + 1)) + 1u : uint(d);
  if (ud == 0u) return 0;
  int q = int(un / ud); return (n < 0) != (d < 0) ? -q : q;
}
ivec2 dos_tV[24]; int dos_tA[24], dos_tB[24]; float dos_tT[24];   /* the walked corners: screen point, source corners, near-plane t */
int dos_tLv[24]; ivec3 dos_cB[24];   /* the corners' levels (16.16); the 2D clipper's output buffer */
ivec3 dos_tUV[24], dos_cU[24];   /* perspective u / z, v / z, 1 / z or affine 16.16 u, v; clipper's copy */
/* signed (d * f + 0x20000000) >> 30 over the full 64-bit product, as 0x7fe9c's imul / adc / shld 2 (no int64 in
 * the shader targets: 16-bit partial products) */
int dos_q30mul(int d, int f) {
  bool neg = (d < 0) != (f < 0);
  uint ua = d < 0 ? uint(-(d + 1)) + 1u : uint(d), ub = f < 0 ? uint(-(f + 1)) + 1u : uint(f);
  uint al = ua & 0xffffu, ah = ua >> 16, bl = ub & 0xffffu, bh = ub >> 16;
  uint ll = al * bl, m1 = ah * bl, m2 = al * bh, hi = ah * bh;
  uint mid = (ll >> 16) + (m1 & 0xffffu) + (m2 & 0xffffu);
  uint lo = (ll & 0xffffu) | (mid << 16);
  hi += (m1 >> 16) + (m2 >> 16) + (mid >> 16);
  if (neg) { lo = ~lo + 1u; hi = ~hi + (lo == 0u ? 1u : 0u); }
  uint lo2 = lo + 0x20000000u; hi += lo2 < lo ? 1u : 0u;
  return int((hi << 2) | (lo2 >> 30));
}
/* 0x7fe9c's clip fraction: (num << 30) / den in Q30, rounded up when the remainder is over ceil(|den| / 2) - 1 */
int dos_q30div(int num, int den) {
  bool neg = (num < 0) != (den < 0);
  uint un = num < 0 ? uint(-(num + 1)) + 1u : uint(num), ud = den < 0 ? uint(-(den + 1)) + 1u : uint(den);
  if (ud == 0u) return 0;
  uint q = un / ud, rem = un - q * ud;
  for (int i = 0; i < 30; i++) { rem <<= 1; q <<= 1; if (rem >= ud) { rem -= ud; q |= 1u; } }
  if (((ud >> 1) + (ud & 1u) - 1u) < rem) q++;
  return neg ? -int(q) : int(q);
}
/* trunc(a * b / c) over a 64-bit product (MW2.EXE's imul / idiv pairs) */
int dos_muldiv(int a, int b, int c) {
  bool neg = ((a < 0) != (b < 0)) != (c < 0);
  uint ua = a < 0 ? uint(-(a + 1)) + 1u : uint(a), ub = b < 0 ? uint(-(b + 1)) + 1u : uint(b), uc = c < 0 ? uint(-(c + 1)) + 1u : uint(c);
  if (uc == 0u) return 0;
  uint al = ua & 0xffffu, ah = ua >> 16, bl = ub & 0xffffu, bh = ub >> 16;
  uint ll = al * bl, m1 = ah * bl, m2 = al * bh;
  uint mid = (ll >> 16) + (m1 & 0xffffu) + (m2 & 0xffffu);
  uint lo = (ll & 0xffffu) | (mid << 16), hi = ah * bh + (m1 >> 16) + (m2 >> 16) + (mid >> 16);
  uint q = 0u, rem = hi % uc;   /* (the quotient fits 32 bits: the cut lies between the corners) */
  for (int i = 31; i >= 0; i--) { bool top = (rem & 0x80000000u) != 0u; rem = (rem << 1) | ((lo >> uint(i)) & 1u); q <<= 1; if (top || rem >= uc) { rem -= uc; q |= 1u; } }
  return neg ? -int(q) : int(q);
}
/* a corner's camera-space point as dos_scr makes it (before the divide) */
ivec3 dos_cam(vec3 w) {
  ivec3 d = dos_cd(w);
  return ivec3(dos_crow(u_dos_ri[0].xyz, d), dos_crow(u_dos_ri[1].xyz, d), dos_crow(u_dos_ri[2].xyz, d));
}
/* MW2.EXE 0x4cd65: the corner a near-plane crossing a -> c makes - camera x and y (other - base) * (near - base z) /
 * (z difference) truncated from a base corner, z the near; then projected as any corner. The base is picked by a compare
 * that reads the wrong register (0x4ce0f: c's stored normal z, +0x40 in Q29, against a's camera z): a when that is
 * greater, else c - not the nearer corner (DOSBox LUT1: the truncation then moves the corner far off screen by a pixel
 * or two, and the walked edges and their dither phase with it). bnz: c's unit normal, game z */
bool dos_clip_from_first(int az, float bnz) { return bnz * 536870912.0 > float(az); }
ivec2 dos_nvtx(vec3 wa, vec3 wc, int nz, float bnz) {
  ivec3 a = dos_cam(wa), c = dos_cam(wc);
  if (!dos_clip_from_first(a.z, bnz)) { ivec3 t = a; a = c; c = t; }
  int dz = c.z - a.z, x = a.x, y = a.y;
  if (dz != 0) { x += dos_muldiv(c.x - a.x, nz - a.z, dz); y += dos_muldiv(c.y - a.y, nz - a.z, dz); }
  int zc = max(nz, 1); if (u_dos_ortho > 0) zc = u_dos_ortho;
  ivec2 cc = ivec2(u_vp) / 2;
  return ivec2(cc.x + dos_pq(x, u_dos_ps.x, zc), cc.y - dos_pq(y, u_dos_ps.y, zc));
}
/* MW2.EXE 0x7fe9c: the polygon clipped against the view window in 2D before it is walked - Sutherland-Hodgman,
 * only when a corner is outside, the bounds in the order x > right, y < top, x < left, y > bottom (each only if a
 * source corner was outside it); every pass starts its output with the last corner. A cut corner sits on the bound,
 * the other coordinate and the level are (other - this) * f + 0x20000000 >> 30 from the edge's second corner. */
int dos_tclip2d(int m, bool texture_coords) {
  int xr = int(u_vp.x) - 1, yb = int(u_vp.y) - 1, code = 0;
  for (int i = 0; i < 20; i++) {
    if (i >= m) break;
    ivec2 v = dos_tV[i];
    code |= (v.x > xr ? 8 : 0) | (v.x < 0 ? 4 : 0) | (v.y > yb ? 2 : 0) | (v.y < 0 ? 1 : 0);
  }
  if (code == 0) return m;
  for (int p = 0; p < 4; p++) {
    int bit = p == 0 ? 8 : p == 1 ? 1 : p == 2 ? 4 : 2;
    if ((code & bit) == 0) continue;
    bool ax = bit == 8 || bit == 4, hi = bit == 8 || bit == 2;
    int bound = bit == 8 ? xr : bit == 2 ? yb : 0, o = 0;
    for (int i = 0; i < 24; i++) {
      if (i >= m) break;
      int ia = i == 0 ? m - 1 : i - 1;
      ivec3 a = ivec3(dos_tV[ia], dos_tLv[ia]), b = ivec3(dos_tV[i], dos_tLv[i]);
      int ca = ax ? a.x : a.y, cb = ax ? b.x : b.y;
      bool ina = hi ? ca <= bound : ca >= bound, inb = hi ? cb <= bound : cb >= bound;
      if (ina && o < 24) {
        dos_cB[o] = a;
        if (texture_coords) dos_cU[o] = dos_tUV[ia];
        o++;
      }
      if (ina != inb && o < 24) {
        int f = dos_q30div(bound - cb, ca - cb);
        int oc = ax ? b.y + dos_q30mul(a.y - b.y, f) : b.x + dos_q30mul(a.x - b.x, f);
        dos_cB[o] = ivec3(ax ? bound : oc, ax ? oc : bound, b.z + dos_q30mul(a.z - b.z, f));
        if (texture_coords) {
          ivec3 ua = dos_tUV[ia], ub = dos_tUV[i];
          dos_cU[o] = ivec3(ub.x + dos_q30mul(ua.x - ub.x, f), ub.y + dos_q30mul(ua.y - ub.y, f), ub.z + dos_q30mul(ua.z - ub.z, f));
        }
        o++;
      }
    }
    m = o;
    for (int i = 0; i < m; i++) {
      dos_tV[i] = dos_cB[i].xy;
      dos_tLv[i] = dos_cB[i].z;
      if (texture_coords) dos_tUV[i] = dos_cU[i];
    }
    if (m < 3) return m;
  }
  return m;
}
/* one walked corner's level, 16.16 (0x4f6c8 at the corner, or at the near-plane point 0x4cd65 makes) */
int dos_tlevel(int k) {
  k = clamp(k, 0, 23);
  int ia = dos_tA[k], ib = dos_tB[k]; float t = dos_tT[k];
  vec3 wa = vec3(dos_float(ia * 13), dos_float(ia * 13 + 1), dos_float(ia * 13 + 2));
  vec3 na = vec3(world_vtx[ia * 25 + 17], world_vtx[ia * 25 + 18], world_vtx[ia * 25 + 19]);
  if (t > 0.0) {
    wa = mix(wa, vec3(dos_float(ib * 13), dos_float(ib * 13 + 1), dos_float(ib * 13 + 2)), t);
    na = mix(na, vec3(world_vtx[ib * 25 + 17], world_vtx[ib * 25 + 18], world_vtx[ib * 25 + 19]), t);
  }
  return int(dos_dnib(dos_vertex_level(wa, na, floor(dos_float(ia * 13 + 10) + 0.5), v_pstart, v_lights), v_dnib)) << 16;
}
/* one side's edge segment at row y: (its upper corner, its lower corner, rows down it, its row count) */
ivec4 dos_tseg(int m, int top, int top_row, int dir, int y, int ybot) {
  m = clamp(m, 1, 24);
  top = clamp(top, 0, m - 1);
  int stride = dir < 0 ? m - 1 : 1;
  int yq = y == ybot && y > top_row ? y - 1 : y;
  /* Derive the corners from the loop counter. Wine's DXIL translation
   * misreads the chained array indices carried by the old edge loop. */
  for (int edge = 0; edge < 24; edge++) {
    int a = (top + stride * edge) % m, b = (a + stride) % m;
    int ra = dos_tV[a].y, rb = dos_tV[b].y;
    if (b == top || (rb > ra && yq < rb)) return ivec4(a, b, y - ra, max(rb - ra, 1));
  }
  return ivec4(top, top, y - top_row, 1);
}
/* the edge's value at the row: the upper corner's plus the rows x the truncated per-row step (0x7b43e's idiv) */
int dos_tstep(int ca, int cb, ivec4 g) { return int(uint(ca) + uint(g.z) * uint(dos_udiv(cb - ca, g.w))); }
/* one side's edge at row y, as dos_gchain: (x 16.16 with its + 0x8000, the level from the corners' exact 16.16) */
ivec2 dos_tchain(ivec4 g) {
  return ivec2(dos_tstep(dos_tV[g.x].x * 65536 + 0x8000, dos_tV[g.y].x * 65536 + 0x8000, g), dos_tstep(dos_tLv[g.x], dos_tLv[g.y], g));
}
ivec3 dos_tuvchain(ivec4 g) {
  ivec3 a = dos_tUV[g.x], b = dos_tUV[g.y];
  return ivec3(dos_tstep(a.x, b.x, g), dos_tstep(a.y, b.y, g), dos_tstep(a.z, b.z, g));
}
/* (n << 30) / w over 64 bits, truncated, + 0x8000: the span's texel coordinate 16.16 from u / z and 1 / z (0x7b7b0) */
int dos_tdiv(int n, int w) { return int(uint(dos_muldiv(n, 1 << 30, w)) + 0x8000u); }
/* corner k of a polygon stored as a fan from vertex s with n corners: (s, s+1, s+2), (s+3, s+4, s+5) ... - the
 * corners s, then each triangle's second (s + 3t + 1), the last triangle's third */
int dos_fan(int s, int n, int k) { return k == 0 ? s : k == n - 1 ? s + 3 * (n - 3) + 2 : s + 3 * (k - 1) + 1; }
int dos_fan_count(int s) {
  for (int t = 0; t < 16; t++) {
    if (((int(dos_float((s + 3 * t) * 13 + 12) + 0.5) % 32 / 3) & 2) != 0) return t + 3;
  }
  return 0;
}
/* a textured polygon's light (MW2.EXE 0x49e48 -> 0x7fe9c -> 0x7b43e / 0x7d7f0): its corners' own levels (0x4f6c8, as
 * 16.16 with no rounding) walked down the polygon's left and right edges from its top corner, then across the span in
 * pixel pairs (the step (right - left) / max(width / 2, 1)), the light pass (0x7bd2c) reading the integer part after
 * the pair's dither offset (0xc1258 / 0xc125c, swapped each row). Corners the near plane makes (0x4cd65) are lit at
 * their own position and interpolated normal. -1 when the polygon cannot be walked (the caller keeps the GPU's level). */
ivec2 dos_ttexel = ivec2(0); bool dos_tok = false, dos_tbad = false;   /* the texel dos_tex_level's walk found for this pixel; a corner it can't take */
bool dos_tflat = false;
bool dos_affine_texture() { return v_texsel < 0 && ((-v_texsel) & 8) != 0; }
/* the polygon's texel at this pixel: the walk's, masked by the size the span walker gets (0x4ed80: the rows, at most
 * 128 and at most the width; minus 1 for both u and v), else the GPU's (its pixel centre is half a pixel past the
 * walk's integer position, which about cancels the walk's + 0x8000: rounding the GPU's coordinate instead measured
 * worse against DOSBox) */
vec4 dos_tfetch() {
  ivec2 ts = ivec2(u_texsize + 0.5);
  if (dos_tok) {
    int sz = min(min(ts.y, 128), ts.x), mk = sz - 1;
    return texelFetch(u_tex, clamp(ivec2(dos_ttexel.x & mk, dos_ttexel.y & mk), ivec2(0), ts - 1), 0);
  }
  return texture(u_tex, v_uv / u_texsize);
}
/* a corner's (u / z, v / z, 1 / z) as 0x49e48 makes them: 1 / z = (+0x94 << 16) / z (unsigned, kept as an int), u and v
 * (texels << 16, 0x47824) times it, (+ 0x20000000) >> 30 */
ivec3 dos_tuvw(int u16, int v16, int z) {
  int w = int(uint(dos_muldiv(u_dos_zhw, 65536, max(z, 1))));
  return ivec3(dos_q30mul(u16, w), dos_q30mul(v16, w), w);
}
ivec3 dos_tcorner_uv0(int ia, int ic, int nz, float bnz, bool affine) {
  int ua = int(dos_float(ia * 13 + 6)) << 16, va = int(dos_float(ia * 13 + 7)) << 16;
  int za = int(dos_camz(vec3(dos_float(ia * 13), dos_float(ia * 13 + 1), dos_float(ia * 13 + 2))));
  if (ic < 0) return affine ? ivec3(ua, va, 1) : dos_tuvw(ua, va, za);
  /* 0x4cd65 cuts position and UV from the same base using both signed depths.
   * Only the reciprocal depth used after clipping has a positive floor. */
  int uc = int(dos_float(ic * 13 + 6)) << 16, vc = int(dos_float(ic * 13 + 7)) << 16;
  int zc = int(dos_camz(vec3(dos_float(ic * 13), dos_float(ic * 13 + 1), dos_float(ic * 13 + 2))));
  if (!dos_clip_from_first(za, bnz)) { int t = ua; ua = uc; uc = t; t = va; va = vc; vc = t; t = za; za = zc; zc = t; }
  int dz = zc - za;
  if (dz != 0) { ua += dos_muldiv(uc - ua, nz - za, dz); va += dos_muldiv(vc - va, nz - za, dz); }
  return affine ? ivec3(ua, va, 1) : dos_tuvw(ua, va, nz);
}
ivec3 dos_tcorner_uv(int ia, int ic, int nz, float bnz, bool affine) {
  ivec3 r = dos_tcorner_uv0(ia, ic, nz, bnz, affine);
  /* Original integer UVs can repeat many times across a polygon. The span
   * walker wraps the resulting texel with the texture mask in dos_tfetch. */
  vec2 c0 = vec2(dos_float(ia * 13 + 6), dos_float(ia * 13 + 7)), c1 = ic >= 0 ? vec2(dos_float(ic * 13 + 6), dos_float(ic * 13 + 7)) : c0;
  if (r.z <= 0 || any(notEqual(fract(c0), vec2(0.0))) || any(notEqual(fract(c1), vec2(0.0)))) dos_tbad = true;
  return r;
}
ivec2 dos_tspan_uv(ivec3 p) { return ivec2(dos_tdiv(p.x, p.z), dos_tdiv(p.y, p.z)); }
/* DOS projects UV at the left edge and every 16 pixels (0x7b6c3..0x7bd27).
 * Each complete group advances (target - current) >> 4, sixteen times.
 * At every group boundary that leaves the low four bits of the original
 * coordinate intact. Reconstruct that boundary directly for this pixel. */
ivec2 dos_tspan(ivec3 L, ivec3 R, int n, int k) {
  uvec3 step16 = uvec3(dos_udiv(R.x - L.x, n), dos_udiv(R.y - L.y, n), dos_udiv(R.z - L.z, n)) << 4;
  uint group = uint(k >> 4);
  uvec3 p = uvec3(L) + group * step16;
  ivec2 uv = dos_tspan_uv(L);
  if (group != 0u) {
    uvec2 projected = uvec2(dos_tspan_uv(ivec3(p)));
    uv = ivec2(projected - ((projected - uvec2(uv)) & 15u));
  }
  ivec2 step_uv;
  if (group < uint(n >> 4)) {
    step_uv = (dos_tspan_uv(ivec3(p + step16)) - uv) >> 4;
  } else {
    ivec2 delta = dos_tspan_uv(R) - uv;
    int rem = max(n & 15, 1);
    step_uv = ivec2(dos_udiv(delta.x, rem), dos_udiv(delta.y, rem));
  }
  return ivec2(uvec2(uv) + uint(k & 15) * uvec2(step_uv)) >> 16;
}
/* At 0x7da76, 16.16 coordinates step by the truncated edge difference
 * divided by the inclusive width. The starting texel rounds to nearest. */
ivec2 dos_tspan_affine(ivec2 left, ivec2 right, int width, int column) {
  ivec2 step_uv = ivec2(dos_udiv(right.x - left.x, width), dos_udiv(right.y - left.y, width));
  return ivec2(uvec2(left) + uvec2(0x8000u) + uint(column) * uvec2(step_uv)) >> 16;
}
float dos_tex_level() {
  int s = (v_pstart & 0x00ffffff) - 1;
  bool affine = dos_affine_texture();
  dos_tok = false; dos_tbad = false; dos_tflat = false;
  if (s < 0) return -1.0;
  for (int i = 0; i < 24; i++) { dos_tV[i] = ivec2(0); dos_tA[i] = s; dos_tB[i] = s; dos_tT[i] = 0.0; dos_tLv[i] = 0; dos_tUV[i] = ivec3(0, 0, 1); }   /* (every lane's reads stay in the buffer) */
  int n = dos_fan_count(s), m = 0, first = 0;
  if (n < 3) return -1.0;
  /* the near plane (0x49fbc): corners at camera z <= the near are behind; a crossing edge gets a corner on the plane
   * (0x4cd65: camera x, y and normal interpolated, z = the near) */
  float nz = float(max(u_dos_near, 1));
  bool grown = v_bb == 0;   /* (the vertex stage grew it when every corner is before the GPU's near plane: then the walk's coverage) */
  for (int i = 0; i < n; i++) { vec4 q = dos_gclip(dos_fan(s, n, i)); if (q.w <= 0.0 || q.z + q.w < 0.0) grown = false; }
  for (int i = 0; i < n; i++) {   /* (0x4a0d5: each edge from the previous corner, the last first - its crossing, then the corner) */
    int ia = dos_fan(s, n, i == 0 ? n - 1 : i - 1), ic = dos_fan(s, n, i);
    vec3 wa = vec3(dos_float(ia * 13), dos_float(ia * 13 + 1), dos_float(ia * 13 + 2));
    vec3 wc = vec3(dos_float(ic * 13), dos_float(ic * 13 + 1), dos_float(ic * 13 + 2));
    float za = dos_camz(wa), zc = dos_camz(wc);
    bool ina = za > nz, inc = zc > nz;
    if (ina != inc && m < 20) {
      if (i == 0) first = 1;   /* DOS appends the closing intersection after the other corners. */
      vec3 nc = vec3(world_vtx[ic * 25 + 17], world_vtx[ic * 25 + 18], world_vtx[ic * 25 + 19]);
      float t = (nz - za) / (zc - za), ncl = length(nc);
      float bnz = ncl > 0.0 ? -nc.z / ncl : 0.0;  /* the stored normal uses render-space z */
      dos_tV[m] = dos_nvtx(wa, wc, int(nz), bnz); dos_tA[m] = ia; dos_tB[m] = ic; dos_tT[m] = max(t, 1e-6); dos_tUV[m] = dos_tcorner_uv(ia, ic, int(nz), bnz, affine); m++;
    }
    if (inc && m < 20) { dos_tV[m] = dos_scr(wc); dos_tA[m] = ic; dos_tB[m] = ic; dos_tT[m] = 0.0; dos_tUV[m] = dos_tcorner_uv(ic, -1, 0, 0.0, affine); m++; }
    if (m >= 20) break;
  }
  if (m < 3) { if (grown) discard; return -1.0; }
  for (int i = 0; i < 20; i++) { if (i >= m) break; dos_tLv[i] = dos_tlevel(i); }
  if (v_pit == 0 && ((-v_texsel) & 4) != 0) {
    /* 0x499d6, 0x49a48: the first projected corner must be below level 4 and at least as bright as the others. */
    int brightest = dos_tLv[first];
    dos_tflat = brightest < (4 << 16);
    for (int i = 0; i < m && dos_tflat; i++) dos_tflat = dos_tLv[i] <= brightest;
  }
  if (v_pit == 0) m = dos_tclip2d(m, true);   /* (not the cockpit: see dos_gouraud) */
  if (m < 3) { if (grown) discard; return -1.0; }
  /* Keep the extreme row as a scalar. Loading it via the changing index
   * lets DXC generate pointer phi instructions that vkd3d cannot read. */
  int top = 0, ytop = dos_tV[0].y, ybot = ytop;
  for (int i = 1; i < m; i++) {
    int row = dos_tV[i].y;
    if (row <= ytop) { top = i; ytop = row; }
    ybot = max(ybot, row);
  }
  if (ybot == ytop) discard;   /* 0x7b510 and 0x7d8c2 */
  float px = floor(glFragCoord.x), py = floor(glFragCoord.y);
  int y0 = int(u_vp.y) - 1 - (int(py) - int(u_vpo.y)), y = clamp(y0, ytop, ybot);
  if (grown && y0 != y) discard;
  ivec4 g1 = dos_tseg(m, top, ytop, -1, y, ybot), g2 = dos_tseg(m, top, ytop, 1, y, ybot);
  ivec2 e1 = dos_tchain(g1), e2 = dos_tchain(g2);
  if (e2.x <= e1.x) { ivec2 t2 = e1; e1 = e2; e2 = t2; ivec4 t4 = g1; g1 = g2; g2 = t4; }
  int x0 = e1.x >> 16, w = (e2.x >> 16) - x0;
  int st = w != 0 ? dos_udiv(e2.y - e1.y, max(w >> 1, 1)) : 0;
  int k0 = int(px) - int(u_vpo.x) - x0, k = clamp(k0, 0, max(w, 0)), r = y - ytop;
  if (grown && (k0 < 0 || k0 > w)) discard;
  /* (a pixel the GPU covers outside the walk's rows or span keeps the GPU's texel, not the clamped edge's) */
  if (v_pit == 0 && w >= 0 && y0 == y && k0 >= 0 && k0 <= w && !dos_tbad && all(greaterThan(u_texsize, vec2(1.5)))) {
    ivec3 left = dos_tuvchain(g1), right = dos_tuvchain(g2);
    dos_ttexel = affine ? dos_tspan_affine(left.xy, right.xy, w + 1, k) : dos_tspan(left, right, w + 1, k);
    dos_tok = true;
  }
  uint val = uint(e1.y) + uint(k >> 1) * uint(st);
  if (u_dos_smooth != 0) return float(int(val)) / 65536.0 + 0.25;
  return float(int((val + (((k + r) & 1) == 0 ? 0x8000u : 0u)) >> 16));   /* half a 16.16 level, relative to the span's origin */
}
ivec2 dos_gchain(int m, int top, int top_row, int dir, int y, int ybot) {
  return dos_tchain(dos_tseg(m, top, top_row, dir, y, ybot)) + ivec2(0, 0x8000);
}
vec3 dos_gouraud(float lev, float ramp) {
  float g = (lev + 1.0) / 16.0, px = floor(glFragCoord.x), py = floor(glFragCoord.y);
  float cc = ramp >= 0.0 ? ramp + dos_gouraud_level(v_ticm == 4 ? v_gs.x : lev)
                         : v_gs.y + v_gs.x * dos_gouraud_level(lev);
  cc += 0.5;
  float cmin = -1e9, cmax = 1e9;
  int k = int(px), r = int(py);
  uint val = 0u; bool exact = false;
  if (DOS_XR == 0 && u_dos == 1 && v_texsel > 0) {
    int s = v_texsel - 1, n = dos_fan_count(s), m = 0, corner = s;
    vec4 first_clip = dos_gclip(s), a = first_clip;
    float first_level = dos_gshade(s, g, ramp), ca = first_level;
    bool near_clipped = false;
    if (n >= 3) {
      cmin = 1e9; cmax = -1e9;
      for (int i = 0; i < n; i++) {
        bool closing = i == n - 1;
        int next = closing ? s : dos_fan(s, n, i + 1);
        vec4 b = closing ? first_clip : dos_gclip(next);
        float cb = closing ? first_level : dos_gshade(next, g, ramp), da = a.z + a.w, db = b.z + b.w;
        if (da < 0.0) near_clipped = true;
        cmin = min(cmin, ca); cmax = max(cmax, ca);
        if (da >= 0.0 && m < 20) {
          int b2 = corner * 13;
          dos_tV[m] = dos_scr(vec3(dos_float(b2), dos_float(b2 + 1), dos_float(b2 + 2)));
          dos_tLv[m++] = int(floor(ca * 65536.0 + 0.5));
        }
        if ((da >= 0.0) != (db >= 0.0) && m < 20) {
          float t = da / (da - db);
          dos_tV[m] = dos_gvtx(mix(a, b, t));
          dos_tLv[m++] = int(floor(mix(ca, cb, t) * 65536.0 + 0.5));
        }
        corner = next; a = b; ca = cb;
      }
    }
    if (m >= 3 && v_pit == 0) m = min(dos_tclip2d(m, false), 20);
    if (m >= 3) {
      int top = 0, ytop = dos_tV[0].y, ybot = ytop;
      for (int i = 1; i < m; i++) {
        int row = dos_tV[i].y;
        if (row <= ytop) { top = i; ytop = row; }
        ybot = max(ybot, row);
      }
      int y0 = int(u_vp.y) - 1 - (int(py) - int(u_vpo.y)), y = clamp(y0, ytop, ybot);
      if (!near_clipped && y0 != y) discard;
      ivec2 e1 = dos_gchain(m, top, ytop, -1, y, ybot), e2 = dos_gchain(m, top, ytop, 1, y, ybot);
      if (e2.x <= e1.x) { ivec2 t2 = e1; e1 = e2; e2 = t2; }
      int x0 = e1.x >> 16, w = (e2.x >> 16) - x0;
      int st = w != 0 ? dos_idiv(e2.y - e1.y, max(w >> 1, 1)) : 0;
      k = int(px) - int(u_vpo.x) - x0;
      if (!near_clipped && (k < 0 || k > w)) discard;
      k = clamp(k, 0, w); r = y - ytop;
      val = uint(e1.y) + uint(k >> 1) * uint(st); exact = true;
      cc = float(int(val)) / 65536.0;
    }
  }
  if (u_dos_smooth != 0) {
    float e = clamp(cc - 0.25, cmin, cmax), e0 = floor(e);
    return mix(dos_colour(e0), dos_colour(e0 + 1.0), e - e0);
  }
  if (exact) return dos_colour(float(((val + (((k + r) & 1) == 0 ? 0x7fffu : 0u)) >> 16) & 0xffu));
  return dos_colour(floor(cc + (((k + r) & 1) == 0 ? 32767.0 / 65536.0 : 0.0)));
}
float dos_polygon_level(vec3 normal, bool has_normal, float C) {
  /* DOS 0x4fa4c calls 0x4d20e for the polygon's level, including each
   * local light. Both use its first corner and the face normal. */
  int first = (v_pstart & 0x00ffffff) - 1;
  vec3 anchor = v_world;
  if (first >= 0) anchor = vec3(world_vtx[first * 25], world_vtx[first * 25 + 1], world_vtx[first * 25 + 2]);
  float light = u_dos_amb;
  if (u_dos_light != 0) {
    vec3 direction = u_dos_dir != 0 ? u_dos_lpos : u_dos_lpos - anchor;
    float cosine = has_normal ? dos_cos(direction, normal) : 127.0;
    light += max(0.0, trunc(cosine * u_dos_intensity / 128.0));
  }
  if (u_dos_fogdist > 0.0) {
    int key = v_dkey >= 0.0 ? int(v_dkey) : int(max(-v_viewpos.z, 0.0) * 4.0);
    light = max(0.0, light - float((int(uint(key) << 11) / int(u_dos_fogdist)) >> 4));
  }
  /* MW2.EXE 0x4fb3b: test lights while under 128. Every applicable
   * light adds its positive cosine without scaling by the sun intensity. */
  if (u_dos_mlit_n > 0 && light < 128.0 && has_normal) {
    uint lights = first >= 0 ? v_lights : dos_corner_lights(anchor, dos_active_lights());
    while (lights != 0u && light < 128.0) {
      int i = findLSB(lights);
      lights ^= 1u << uint(i);
      light += max(0.0, dos_cos(u_dos_mlit[i].xyz - anchor, normal));
    }
  }
  return dos_dnib(clamp(floor(floor(C / 2.0) * light / 1088.0), 0.0, 15.0), v_dnib);
}
void dos_ground() {
  float sh = clamp(floor(v_color.g * glFragCoord.w + dos_level_dither() + 0.00001), 0.0, 15.0);
  if (u_dos_texture_linear != 0) { o_color = vec4(dos_texture_filtered(v_uv, sh, false).rgb, 1.0); return; }
  float tx = floor(texture(u_tex, v_uv).r * 255.0 + 0.5);
#ifdef XR_DOS_GROUND
  vec4 luma = texelFetch(u_dos_tab, ivec2(int(tx), int(sh)), 0);
  int covers = dos_shadow_count();
  vec3 color = covers == 0 ? luma.gba
                           : dos_colour(dos_shadow_index(floor(luma.r * 255.0 + 0.5), covers));
  o_color = vec4(color, 1.0);
#else
  float idx = floor(texture(u_dos_tab, vec2((tx + 0.5) / 256.0, (sh + 0.5) / 17.0)).r * 255.0 + 0.5);
  o_color = vec4(dos_colour(dos_shadow_index(idx)), 1.0);
#endif
}
#endif
void dos_horizon() {
  // The DOS haze polygon walks integer screen coordinates and includes
  // the horizon row. A backdrop with no haze uses the ray at pixel center.
  float corner = u_hz_band > 0.0 ? 0.5 : 0.0;
  float sx = glFragCoord.x - corner, sy = glFragCoord.y + corner;
  vec3 ray = u_hz_r * (sx - u_hz_c.x) / u_hz_c.z + u_hz_u * (sy - u_hz_c.y) / u_hz_c.w + u_hz_f;
  if (ray.y < 0.0) { o_color = vec4(dos_colour(dos_shadow_index(u_hz_indices.z)), 1.0); return; }
  float idx = u_hz_indices.x;
  if (u_hz_band > 0.0 && abs(u_hz_u.y) > 1e-6) {
    float sh = u_hz_c.y - u_hz_c.w * ((sx - u_hz_c.x) * u_hz_r.y / u_hz_c.z + u_hz_f.y) / u_hz_u.y;
    float d = sy - sh;
    if (d >= 0.0 && d <= u_hz_band) {
      float c = mix(u_hz_indices.y, u_hz_indices.x, d / u_hz_band);
      if (u_hz_smooth != 0) {
        float e = clamp(c + 0.25, min(u_hz_indices.x, u_hz_indices.y), max(u_hz_indices.x, u_hz_indices.y)), e0 = min(floor(e), 254.0);
        o_color = vec4(mix(dos_colour(e0), dos_colour(e0 + 1.0), e - e0), 1.0); return;
      }
      float shl = u_hz_c.y - u_hz_c.w * ((u_hz_x.x - u_hz_c.x) * u_hz_r.y / u_hz_c.z + u_hz_f.y) / u_hz_u.y;
      float shr = u_hz_c.y - u_hz_c.w * ((u_hz_x.y - u_hz_c.x) * u_hz_r.y / u_hz_c.z + u_hz_f.y) / u_hz_u.y;
      int row = int(floor(max(shl, shr) + u_hz_band - sy)), col = int(floor(sx - u_hz_x.x));
      // MW2.EXE 0x6e703 walks from the sky edge in truncated 16.16
      // steps, with an extra half shade on alternating pixels.
      float step16 = trunc((u_hz_indices.y - u_hz_indices.x) * 65536.0 / u_hz_band);
      float shade16 = u_hz_indices.x * 65536.0 + (u_hz_band - d) * step16 + 32768.0;
      if (((row + col) & 1) == 0) shade16 += 32768.0;
      idx = clamp(floor(shade16 / 65536.0), min(u_hz_indices.x, u_hz_indices.y), max(u_hz_indices.x, u_hz_indices.y));
    }
  }
  o_color = vec4(dos_colour(idx), 1.0); return;
}
#ifdef XR_DOS_GROUND
layout(early_fragment_tests) in;
#endif
void main() {
  glFragCoord = vec4(gl_FragCoord.x, u_fbh - gl_FragCoord.y, gl_FragCoord.zw);
#if defined(XR_DOS_GROUND)
  dos_ground();
#elif defined(XR_DOS_HORIZON)
  if (u_horizon != 0) { dos_horizon(); return; }
#else
  if (u_dos != 0 && v_pit > 0 && -v_viewpos.z < 8.0) discard;
  if(u_satellite != 0) {
    int kind=v_mapmat&61440; if(v_mapmat<0 || kind==32768 || kind==36864 || v_pit>0)discard;
    if(kind==0 || kind==16384) { int index=kind==0?(v_mapmat&255):((v_mapmat&240)+int(floor(v_mapshade+0.5)));
      o_color=vec4(texelFetch(u_map_palette,ivec2(clamp(index,0,255),0),0).rgb,1.0);return; }
  }
  if (u_wire.a > 0.0) {
    vec3 w = fwidth(v_bary); float d = 1.0e9;
    if ((v_emask & 1) != 0) d = min(d, v_bary.x / max(w.x, 1e-6));
    if ((v_emask & 2) != 0) d = min(d, v_bary.y / max(w.y, 1e-6));
    if ((v_emask & 4) != 0) d = min(d, v_bary.z / max(w.z, 1e-6));
    if (d > 1.0) { o_color = vec4(0.0, 0.0, 0.0, 1.0); return; }
    int wc = (v_emask >> 3) & 7;
    o_color = wc == 1 ? vec4(0.0, 48.0 / 255.0, 212.0 / 255.0, 1.0) : wc == 2 ? vec4(252.0 / 255.0, 24.0 / 255.0, 24.0 / 255.0, 1.0)
            : wc == 3 ? vec4(252.0 / 255.0, 204.0 / 255.0, 0.0, 1.0) : wc == 4 ? vec4(60.0 / 255.0, 0.0, 0.0, 1.0) : vec4(u_wire.rgb, 1.0); return; }
  if (u_shadow == 1) { o_color = vec4(0.0, 0.0, 0.0, 0.45); return; }
  if (u_shadow < 0) { o_color = vec4(1.0 / 255.0, 0.0, 0.0, 0.0); return; }
  if (u_horizon != 0) { dos_horizon(); return; }
#if DOS_LOOK
  if (u_dos != 0) {
    int kind = int(v_color.r + 0.5); float base = floor(v_color.g + 0.5), C = floor(v_color.b + 0.5);
    /* the world's near plane (0x504c1 -> 0x49fbc): nothing of an object nearer than the view's near x 4 (camera z,
     * quarter cm; 1.6 m at 640 x 480) is drawn - DOSBox REC1: the rock beside the perched external camera is cut away,
     * the rock behind it shows. The cockpit has its own (8, 0x10626) */
    if (v_pit == 0 && kind >= 1 && kind <= 3 && u_dos_near > 0 && u_dos_ortho == 0 && -v_viewpos.z * 4.0 <= float(u_dos_near)) discard;
    if (kind == 4 && u_dos_texture_linear != 0) {
      vec4 t = dos_texture_filtered(v_uv / u_texsize, -1.0, true);
      if (t.a < 0.5) discard;
      o_color = vec4(t.rgb, 1.0); return;
    }
    if (kind == 5) { dos_ground(); return; }
    float nl = length(v_normal);
    vec3 nf = nl > 0.0 ? -v_normal / nl : vec3(0.0);
    if (kind != 0 && kind != 4 && ((v_pstart & 0x40000000) != 0 ? (v_pstart & 0x20000000) != 0 : nl > 0.0 && dot(v_viewpos, mat3(u_view) * nf) >= 0.0)) discard;   /* (the vertex stage's 0x4d3c9 when it found the polygon's first corner) */
    if (kind == 0 || kind == 1 || kind == 3 || (kind == 2 && v_texsel < 0 && ((-v_texsel) & u_notex) != 0)) {
      float lev = kind == 0 ? 0.0 : dos_polygon_level(nf, nl > 0.0, C);
      int index = int(base + lev);
      float ramp = -1.0;
      if (kind == 1 && v_texsel > 0) {
        /* MW2.EXE 0x4966e selects the span renderer from the shaded face index. */
        bool solid = index < 0x30 || (index >= 0x60 && index <= 0x7f) ||
                     index == 0xea || index == 0xd0 || index == 0xdf;
        if (!solid) ramp = float(index & 0xf0);
        if (u_dos_fogpal != 0 && index == 0xd0) index = 0xdf;
      }
      /* Plain fills also use the walk for coverage (0x6da0c). */
      if (kind == 3 || (kind <= 1 && v_texsel > 0)) {
        vec3 ramp_colour = dos_gouraud(lev, ramp);
        if (kind == 3 || ramp >= 0.0) { o_color = vec4(ramp_colour, 1.0); return; }
      }
      o_color = vec4(dos_colour(float(index)), 1.0); return;
    }
    /* the vertices' levels across the polygon (0x4f6c8), in screen space. The light pass after the texel spans (MW2.EXE
     * 0x7bd2c, 0x7deb4) steps a 16.16 level from the left edge to the right and reads its integer part (truncated, with
     * the dither) */
    float tl = DOS_XR == 0 && u_dos == 1 && (v_ticm == 4 || u_dos_texture_linear == 0) ? dos_tex_level() : -1.0;
    if (kind == 4) {
      vec4 tb = dos_tfetch();
      if (tb.a < 0.5) discard;
      o_color = vec4(dos_colour(floor(tb.r * 255.0 + 0.5)), 1.0); return;
    }
    float lev;
    if (v_ticm == 4) {
      if (dos_tflat) {
        /* 0x4ee10: keep the first texel's ramp and choose its endpoint without applying LUMA. */
        int index = (int(texelFetch(u_tex, ivec2(0), 0).r * 255.0 + 0.5) & 0xf0) | (u_dos_fogpal != 0 ? 15 : 0);
        o_color = vec4(dos_colour(float(index)), 1.0); return;
      }
      lev = clamp(tl >= 0.0 ? floor(tl) : floor(v_gs.x + dos_level_dither() + 1.0 / 1024.0), 0.0, 15.0);
    } else lev = dos_polygon_level(nf, nl > 0.0, C);
    if (u_dos_texture_linear != 0) {
      vec2 uv = dos_affine_texture() ? v_uvl : v_uv;
      vec4 t = dos_texture_filtered(uv / u_texsize, lev, true);
      if (t.a < 0.5) discard;
      o_color = vec4(t.rgb, 1.0); return;
    }
    vec4 tx = dos_tfetch(); if (tx.a < 0.5) discard;
    float ti = floor(tx.r * 255.0 + 0.5);
    /* The original span writes through all sixteen LUMA rows (0x7bdcd).
     * In FOG.TBL row 15 changes the roof texels in REC1. */
#if DOS_XR
    o_color = vec4(texelFetch(u_dos_tab, ivec2(int(ti), int(lev)), 0).gba, 1.0); return;
#else
    float si = floor(texture(u_dos_tab, vec2((ti + 0.5) / 256.0, (lev + 0.5) / 17.0)).r * 255.0 + 0.5);
    o_color = vec4(dos_colour(si), 1.0); return;
#endif
  }
#endif
  if (v_ticm == 3 && ((-v_texsel) & u_notex) == 0) discard;
  vec3 base = u_mono.a > 1.5 ? v_color : u_mono.a > 0.0 ? u_mono.rgb : v_ticm >= 2 ? v_tic : v_color; float ta = 1.0; bool tinted = false;
  if (u_textured != 0 && u_mono.a <= 0.0 && (v_texsel >= 0 || ((-v_texsel) & u_notex) == 0)) {
    vec4 t; int af = u_ati != 0 && v_texsel < 0 ? -v_texsel : 0;
    vec2 uv = ((u_ati & 1) != 0 && (af & 4) != 0) || ((u_ati & 2) != 0 && (af & 16) != 0) ? v_uvl : v_uv;
#if DOS_LOOK
    if (u_sprite_indexed != 0) {
      if (u_dos_texture_linear != 0) t = dos_texture_filtered(uv / u_texsize, -1.0, true);
      else { t = textureLod(u_tex, uv / u_texsize, 0.0); t.rgb = dos_colour(floor(t.r * 255.0 + 0.5)); }
    } else
#endif
    if (u_mga_lod != 0) { float z = -v_viewpos.z; t = textureLod(u_tex, uv / u_texsize, z < 2500.0 ? 0.0 : z < 5000.0 ? 1.0 : z < 15000.0 ? 2.0 : 3.0); }
    else t = texture(u_tex, uv / u_texsize);
    if (u_blend == 3) {} else if (u_blend != 0) { if (t.a < 0.004) discard; } else if (t.a < 0.5 && ((af & 8) == 0 || (u_ati & 4) == 0)) discard; base = t.rgb * u_tint; ta = u_blend == 2 ? t.a * t.a : u_blend == 3 ? 1.0 : t.a; tinted = u_tinton != 0; }
  else if (u_pfade > 0.0 && v_texsel > 0 && v_bb == 0) base = mix(base, texture(u_ptab, vec2((float(v_texsel - 1) + 0.5) / 256.0, 0.5)).rgb, u_pfade);
  float n = length(v_normal);
  vec3 L = u_point != 0 ? normalize(u_lpos - v_world) : u_light;
  float diff = n > 0.0 ? abs(dot(v_normal / n, L)) : 0.5;
  float ds = v_dnib > 0 ? (u_dsign != 0 ? 1.0 + float(v_dnib) / 15.0 : 1.0 - float(v_dnib) / 15.0) : 1.0;
  vec3 lit = u_unlit != 0 || v_bb != 0 || tinted || (v_tif & 2) != 0 || v_ticm == 3 ? base : u_tilit == 1 ? base * (v_ticm == 1 ? v_tic : ti_light((v_tif & 1) != 0 ? v_normal : n > 0.0 ? v_normal / n : vec3(0.0)))
           : u_tilit == 2 ? base * u_tignd : base * min(1.0, (u_ambient + diff) * ds);
  float fz = max(-v_viewpos.z, 1.0);
  float fi = u_fog_density > 0.0 ? floor(u_fog_density / fz) : 1.0e9;
  float fk = mod(fi, 128.0), fs = floor(fi / 128.0);
  float ft = fk == 0.0 ? 255.0 : floor(256.0 * exp2(-fk / 128.0));
  float ff = fs >= 9.0 ? 0.0 : floor(ft / exp2(fs)) / 256.0;
  if (u_tifog.x > 0.5) ff = u_tifog.z > 0.5 ? v_tivf * glFragCoord.w : 1.0 - (u_tifog.y > 0.0 ? (u_tifog.z < -1.5 ? min(1.0, u_tifog.y / fz) : 1.0 - min(1.0, fz / u_tifog.y)) : 1.0) * u_tifog.w;
  if ((v_tif & 4) != 0) ff = 0.0;
  o_color = vec4(lit + (u_fog_color - lit) * ff, u_blend != 0 ? ta * u_alpha : u_alpha);
#endif
}
