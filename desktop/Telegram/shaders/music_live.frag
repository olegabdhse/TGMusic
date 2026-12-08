#version 450

// TG Check: the visual of the music page ("For you"): drops of the colors
// of the cover with silky ribbons of light around them, reacting to the
// song. Made live on the video card, so it never repeats (the loops of
// frames recorded from this same scene are kept for the computers without
// a video card, see window_music_visual.cpp). From liquid-test/loop.

layout(location = 0) in vec2 v_texcoord;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform Params {
	vec4 resT;   // width, height (pixels), time of the music, calm time
	vec4 audio;  // bass, mid, high, level
	vec4 audio2; // kick, slow bass, seconds since the beat, calm level
	vec4 theme;  // background rgb, dark (1/0)
	vec4 misc;   // corner radius (pixels), y up (1/-1), opacity, 0
	vec4 cols[5];
	vec4 extra;   // layer (0 all, 1 drops, 2 ribbons), parting of the spots
	vec4 motion;  // the turn by the mouse (cos, sin), the jelly (x, y)
	vec4 motion2; // the lean by the mouse (pixels), the ring: age, strength
	vec4 spots[3]; // the places of the light spots 1-4, the big and small drop
	vec4 light;    // the glass light: x, y, the glint, the shade (1 on)
	vec4 look;     // as the loops: gain, the beat glow, saturation, ribbons
};

#define res resT.xy
#define t resT.z
#define t0 resT.w
#define bass audio.x
#define mid audio.y
#define high audio.z
#define level audio.w
#define kick audio2.x
#define slowBass audio2.y
#define beatAge audio2.z
// How strongly the music moves the ribbons (live: a tenth, they shook).
#define react extra.z
#define calmLevel audio2.w
vec3 bgc; // the page (black when the masks are made)
float dark;

vec3 colsv[5];


// 3D simplex noise (Ashima Arts / Stefan Gustavson, MIT license).
vec3 mod289(vec3 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }
vec4 mod289(vec4 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }
vec4 permute(vec4 x) { return mod289(((x * 34.0) + 1.0) * x); }
vec4 taylorInvSqrt(vec4 r) { return 1.79284291400159 - 0.85373472095314 * r; }
float snoise(vec3 v) {
  const vec2 C = vec2(1.0 / 6.0, 1.0 / 3.0);
  const vec4 D = vec4(0.0, 0.5, 1.0, 2.0);
  vec3 i = floor(v + dot(v, C.yyy));
  vec3 x0 = v - i + dot(i, C.xxx);
  vec3 g = step(x0.yzx, x0.xyz);
  vec3 l = 1.0 - g;
  vec3 i1 = min(g.xyz, l.zxy);
  vec3 i2 = max(g.xyz, l.zxy);
  vec3 x1 = x0 - i1 + C.xxx;
  vec3 x2 = x0 - i2 + C.yyy;
  vec3 x3 = x0 - D.yyy;
  i = mod289(i);
  vec4 p = permute(permute(permute(
            i.z + vec4(0.0, i1.z, i2.z, 1.0))
          + i.y + vec4(0.0, i1.y, i2.y, 1.0))
          + i.x + vec4(0.0, i1.x, i2.x, 1.0));
  float n_ = 0.142857142857;
  vec3 ns = n_ * D.wyz - D.xzx;
  vec4 j = p - 49.0 * floor(p * ns.z * ns.z);
  vec4 x_ = floor(j * ns.z);
  vec4 y_ = floor(j - 7.0 * x_);
  vec4 x = x_ * ns.x + ns.yyyy;
  vec4 y = y_ * ns.x + ns.yyyy;
  vec4 h = 1.0 - abs(x) - abs(y);
  vec4 b0 = vec4(x.xy, y.xy);
  vec4 b1 = vec4(x.zw, y.zw);
  vec4 s0 = floor(b0) * 2.0 + 1.0;
  vec4 s1 = floor(b1) * 2.0 + 1.0;
  vec4 sh = -step(h, vec4(0.0));
  vec4 a0 = b0.xzyw + s0.xzyw * sh.xxyy;
  vec4 a1 = b1.xzyw + s1.xzyw * sh.zzww;
  vec3 p0 = vec3(a0.xy, h.x);
  vec3 p1 = vec3(a0.zw, h.y);
  vec3 p2 = vec3(a1.xy, h.z);
  vec3 p3 = vec3(a1.zw, h.w);
  vec4 norm = taylorInvSqrt(vec4(dot(p0, p0), dot(p1, p1), dot(p2, p2), dot(p3, p3)));
  p0 *= norm.x; p1 *= norm.y; p2 *= norm.z; p3 *= norm.w;
  vec4 m = max(0.6 - vec4(dot(x0, x0), dot(x1, x1), dot(x2, x2), dot(x3, x3)), 0.0);
  m = m * m;
  return 42.0 * dot(m * m, vec4(dot(p0, x0), dot(p1, x1), dot(p2, x2), dot(p3, x3)));
}

float fbm(vec3 p) {
  float a = 0.5, s = 0.0;
  for (int i = 0; i < 3; i++) { s += a * snoise(p); p *= 2.03; a *= 0.5; }
  return s;
}


float smin(float a, float b, float k) {
  float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
  return mix(b, a, h) - k * h * (1.0 - h);
}

vec3 vivid(vec3 c, float amount) {
  float l = dot(c, vec3(0.299, 0.587, 0.114));
  return clamp(mix(vec3(l), c, amount) * (1.0 + 0.2 * (1.0 - l)), 0.0, 1.0);
}

// The hue turned a little: the neighbour shades of one color.
vec3 turn(vec3 c, float a) {
  const vec3 k = vec3(0.57735);
  float ca = cos(a);
  return clamp(c * ca + cross(k, c) * sin(a) + k * dot(k, c) * (1.0 - ca), 0.0, 1.0);
}

vec3 pick(int i) {
  if (i == 0) return colsv[0];
  if (i == 1) return colsv[1];
  if (i == 2) return colsv[2];
  if (i == 3) return colsv[3];
  return colsv[4];
}

// The center of a group: each wanders over the whole window on its own
// slow path, now and then heading somewhere new.
vec2 groupCenter(float gi) {
  float tt = t0 * (0.035 + 0.01 * gi);
  return vec2(
    snoise(vec3(gi * 5.7, 1.0, tt)),
    snoise(vec3(3.0, gi * 5.7 + 9.0, tt))) * 0.3;
}

// The liquid: three groups, each its own color of the cover. A group is
// three bodies of that color and its neighbour shades flowing together,
// and two droplets that run off and come back. Groups merge when they meet.
// The music touches it only a little: a soft pulse on the bass, the
// borders a bit livelier with the mids.
float scene(vec2 p, out vec3 col) {
  float d = 10.0;
  vec3 acc = vec3(0.0);
  float wsum = 0.0;
  float pulse = 1.0 + 0.05 * bass + 0.035 * kick;
  for (int g = 0; g < 3; g++) {
    float gi = float(g);
    vec2 gc = groupCenter(gi);
    vec3 base = vivid(pick(g), 1.5);
    vec3 next = vivid(pick(g + 3 > 4 ? g : g + 3), 1.5);
    for (int i = 0; i < 3; i++) {
      float fi = float(i);
      float id = gi * 3.0 + fi;
      float tt = t0 * (0.09 + 0.02 * fi);
      vec2 c = gc + vec2(
        snoise(vec3(id * 4.3, 1.0, tt)),
        snoise(vec3(2.0, id * 4.3 + 9.0, tt))) * 0.07;
      float r = (0.085 - 0.01 * fi) * pulse;
      vec2 dd = p - c;
      float len = length(dd);
      vec2 dir = dd / max(len, 1e-4);
      float ang = atan(dd.y, dd.x);
      // The shape changes only near the border: at the center the angle
      // means nothing, a shape by the angle made a crease there.
      // A sum of slow sines of the angle: as soft as the noise was, many
      // times cheaper (the noise per body per pixel made it lag).
      float ph = id * 1.37;
      float shape = (0.12 + 0.05 * mid) * sin((2.0 + fi) * ang + t0 * (0.22 + 0.05 * fi) + id * 2.0)
        + 0.14 * sin(2.0 * ang + t0 * 0.17 + ph * 3.1)
        + 0.09 * sin(3.0 * ang - t0 * 0.23 + ph * 5.3)
        + 0.05 * sin(5.0 * ang + t0 * 0.31 + ph * 7.7);
      float r0 = r;
      r += r0 * shape * smoothstep(0.0, r0 * 0.9, len);
      float di = len - r;
      vec3 k = (i == 0) ? base : (i == 1) ? turn(base, 0.32) : mix(base, next, 0.4);
      // The color: smooth hills around the centers, the parts stay apart
      // and blend softly where they meet.
      float w = exp(-len * len / (r0 * r0 * 1.1));
      acc += k * w; wsum += w;
      d = (g == 0 && i == 0) ? di : smin(d, di, 0.06);
    }
    for (int j = 0; j < 2; j++) {
      float fj = float(j);
      float id = gi * 2.0 + fj;
      float a = t0 * (0.23 + 0.06 * fj) + id * 1.7;
      float away = 0.5 + 0.5 * sin(t0 * (0.17 + 0.05 * fj) + id * 2.3);
      vec2 sc = gc + vec2(cos(a), sin(a)) * (0.07 + 0.13 * away);
      float sr = (0.02 + 0.009 * sin(t0 * 0.5 + id * 1.9)) * pulse;
      float lj = length(p - sc);
      float dj = lj - sr;
      float w = exp(-lj * lj / (sr * sr * 1.6));
      acc += base * w; wsum += w;
      d = smin(d, dj, 0.045);
    }
  }
  col = acc / max(wsum, 1e-5);
  return d;
}

// The border of a soft spot: a few slow sines of the angle and a soft
// noise, changing only near the border (the angle means nothing at the
// center). Breathes a little on the bass.
float spotD(vec2 q, vec2 c, float r0, float seed) {
  vec2 dc = q - c;
  // The whole body stretches and turns slowly: now round, now long, now
  // flattened, each spot in its own rhythm.
  // (The recorded loop: more turning and stretching, livelier shapes.)
  float rot = t0 * 0.14 + seed * 1.9;
  float stretch = 1.0 + 0.2 * sin(t0 * 0.21 + seed * 2.7) + 0.06 * sin(t0 * 0.43 + seed);
  vec2 ax = vec2(cos(rot), sin(rot));
  vec2 local = vec2(dot(dc, ax) / stretch, dot(dc, vec2(-ax.y, ax.x)) * stretch);
  float lc = length(local);
  float ac = atan(local.y, local.x);
  // Lobes whose strength comes and goes, so the shapes keep changing:
  // a bean, a heart, a three-leaf, a cloud.
  float m2 = 0.5 + 0.5 * sin(t0 * 0.29 + seed * 1.3);
  float m3 = 0.5 + 0.5 * sin(t0 * 0.37 + seed * 2.1 + 1.0);
  float m4 = 0.5 + 0.5 * sin(t0 * 0.31 + seed * 3.3 + 2.0);
  float m5 = 0.5 + 0.5 * sin(t0 * 0.23 + seed * 4.1 + 3.0);
  float shape = (0.08 + 0.2 * m2) * sin(2.0 * ac + t0 * 0.37 + seed)
    + (0.04 + 0.18 * m3) * sin(3.0 * ac - t0 * 0.46 + 1.0 + seed * 1.7)
    + (0.02 + 0.12 * m4) * sin(4.0 * ac + t0 * 0.55 + 2.0 + seed * 2.3)
    + (0.01 + 0.07 * m5) * sin(5.0 * ac - t0 * 0.41 + seed * 5.3)
    + 0.04 * sin(6.0 * ac - t0 * 0.62 + seed * 3.1)
    + (0.11 + 0.1 * mid) * snoise(vec3(local / max(lc, 1e-4) * 1.3 + seed, t0 * 0.3));
  float rc = r0 * (1.0 + shape * smoothstep(0.0, r0 * 0.8, lc));
  // Back to the true scale, so the border distance stays right.
  return (lc - rc) * min(stretch, 1.0 / stretch);
}

// A seam: the same color, more saturated and a little brighter (not a
// darker shade: that read as a black line).
vec3 seamOf(vec3 c) {
  float l = dot(c, vec3(0.299, 0.587, 0.114));
  return clamp(mix(vec3(l), c, 1.7) * 1.12 + 0.04, 0.0, 1.0);
}

// A spot that now and then splits: it parts into two halves that drift
// apart, float a while and flow back together.
float splitSpot(vec2 q, vec2 c, float r0, float seed, float phase) {
  // (Live: the spots part more often and stay parted longer.)
  float split = smoothstep(0.35, 0.85,
    0.5 + 0.5 * sin(t0 * 0.23 + phase + 0.7 * sin(t0 * 0.071 + phase)));
  float a = t0 * 0.05 + seed * 1.3;
  vec2 dir = vec2(cos(a), sin(a));
  float rr = r0 * (1.0 - 0.28 * split);
  float d1 = spotD(q, c + dir * split * r0 * 0.75, rr, seed);
  float d2 = spotD(q, c - dir * split * r0 * 0.75, rr * 0.9, seed + 5.0);
  return smin(d1, d2, mix(0.09, 0.015, split));
}

// The colors inside a spot: four soft areas drifting within it, each its own
// color of the cover, melting at the borders; "first" picks which color
// leads.
vec3 spotColor(vec2 q, vec2 c, float size, int first, float seed) {
  vec2 ic[4];
  for (int i = 0; i < 4; i++) {
    float fi = float(i);
    ic[i] = c + vec2(
      snoise(vec3(fi * 3.7 + seed, 2.0, t0 * 0.07)),
      snoise(vec3(5.0, fi * 3.7 + seed, t0 * 0.07))) * size;
  }
  float ie[4];
  float iemin = 1e9;
  for (int i = 0; i < 4; i++) {
    vec2 d = q - ic[i];
    ie[i] = dot(d, d) / (size * size * 0.36);
    iemin = min(iemin, ie[i]);
  }
  vec3 acc = vec3(0.0);
  float ws = 0.0;
  for (int i = 0; i < 4; i++) {
    float w = exp(-0.8 * (ie[i] - iemin)) * ((i == 0) ? 1.6 : 1.0);
    int k = first + i;
    if (k > 4) k -= 5;
    acc += vivid(pick(k), 1.4) * w;
    ws += w;
  }
  return acc / ws;
}

// The inside of a spot: a soft light that drifts within it (the material
// looks a bit see-through), a slightly deeper tone towards the border for
// the volume, and small glints that flash with the highs.
vec3 innerLight(vec3 c, vec2 q, vec2 center, float r, float d, float seed) {
  float a = t0 * 0.11 + seed;
  vec2 hp = center + vec2(cos(a), sin(a * 1.3)) * r * 0.35 + vec2(-0.25, 0.3) * r;
  float glow = exp(-dot(q - hp, q - hp) / (r * r * 0.22));
  float depth = smoothstep(-r * 0.55, 0.0, d);
  vec3 lifted = mix(c, vec3(1.0), 0.22);
  c = mix(c, lifted, glow * 0.75);
  c *= 1.0 - 0.1 * depth;
  float sparks = 0.0;
  for (int k = 0; k < 4; k++) {
    float fk = float(k);
    float ak = t0 * (0.17 + 0.05 * fk) + fk * 1.7 + seed;
    vec2 sp = center + vec2(cos(ak), sin(ak)) * r * (0.25 + 0.12 * fk);
    float flick = 0.5 + 0.5 * sin(t * (5.0 + fk) + fk * 2.1 + seed);
    sparks += exp(-dot(q - sp, q - sp) / (r * r * 0.004)) * flick;
  }
  // (no glints: the drop stays a calm body)
  return c;
}

// A soft light, flat, no volume. In the middle a spot of the main color of
// the cover with a blurred, slowly changing border, turning inside into its
// neighbour shade. Around it wide spots of the other colors, each keeping to
// its own part and melting into the next, with an uneven edge. With the
// music the light reaches further and shoots out thin sharp tongues on the
// beats; the spot itself only breathes a little.
vec2 FC; // this pane's pixel
vec2 RS; // this pane's size
float DROP_A; // how much of the pixel the spots cover (for the third look)
float DROP_H; // the height of the spots: a soft dome each (the glass light)
vec2 DROP_S; // the slope of that dome here (smooth, not from the pixels)
bool RIB_SPLIT; // the third look: some ribbons go in front of the spots
vec3 RIB_FRONT_HUE; // the front ribbons' color and strength
float RIB_FRONT_I;

vec3 dropScene() {
  vec2 p = (FC - 0.5 * RS) / min(RS.x, RS.y);
  float px = 1.0 / min(RS.x, RS.y);

  // One slow warp for all: nothing is a perfect circle.
  vec3 wq = vec3(p * 1.3, t0 * 0.07);
  vec2 wv = vec2(snoise(wq), snoise(wq + vec3(4.1, 2.3, 1.7)));
  vec2 q = p + wv * (0.045 + 0.04 * mid);
  float len = length(q);
  vec2 ring = q / max(len, 1e-4);

  // The colored spots around. The weights are taken relative to the
  // nearest spot: far from all of them the plain weights fell to nothing
  // and their ratio drew thin lines across the window.
  vec2 cs[5];
  float rs = 0.2 * (1.0 + 0.12 * level);
  // (The places are the same for the whole frame: made on the processor.)
  cs[0] = vec2(0.0);
  cs[1] = spots[0].xy;
  cs[2] = spots[0].zw;
  cs[3] = spots[1].xy;
  cs[4] = spots[1].zw;
  float e[5];
  float emin = 1e9;
  for (int i = 0; i < 5; i++) {
    vec2 d = q - cs[i];
    // The main color holds a smaller middle.
    float rr = (i == 0) ? 0.11 : rs;
    e[i] = dot(d, d) / (rr * rr);
    emin = min(emin, e[i]);
  }
  vec3 acc = vec3(0.0);
  float ws = 0.0;
  for (int i = 0; i < 5; i++) {
    // Sharp: the colors keep to their parts and only meet at the borders.
    float w = exp(-3.0 * (e[i] - emin));
    // The middle (under the spots) is a light tint, not the spot color:
    // a spot of the same color as the light under it looked blurred.
    acc += ((i == 0) ? mix(vec3(1.0), vivid(pick(1), 1.3), 0.35) : vivid(pick(i), 1.35)) * w;
    ws += w;
  }
  vec3 main0 = vivid(colsv[0], 1.4);
  vec3 fieldCol = acc / ws;

  // How far the light goes: an uneven soft edge from a slow noise of the
  // place (not of the angle: anything by the angle drew rays from the
  // middle), further when loud. No tongues or rays.
  float reach = (0.33 + 0.06 * level + 0.03 * kick)
    * (1.0 + 0.2 * snoise(vec3(q * 1.4, t0 * 0.06))
      + 0.08 * snoise(vec3(q * 2.8 + 5.0, t0 * 0.09)));
  float light = exp(-pow(len / max(reach, 1e-3), 2.4));
  light = clamp(light * (1.05 + 0.15 * level), 0.0, 1.0);

  // Two spots: the big one in the middle and a smaller one wandering
  // around it, now above it, now going under it. Each casts a light soft
  // shadow down-right on what lies below.
  vec2 qs = p + wv * 0.02;
  // (Made on the processor, with the parting on a new song.)
  vec2 cA = spots[2].xy;
  vec2 cB = spots[2].zw;
  // The bass: the spots slowly swell and shrink with it.
  // A short soft beat on each kick of the rhythm.
  float pulse = 1.0 + 0.1 * slowBass + 0.04 * kick + 0.06 * exp(-beatAge * 6.0);
  // (The recorded loop: bigger spots.)
  float rA = 0.265 * pulse;
  float rB = 0.165 * pulse;
  float dA = splitSpot(qs, cA, rA, 0.0, 0.0);
  float dB = splitSpot(qs, cB, rB, 3.0, 2.6);
  {
    float hA = sqrt(clamp(-dA / 0.32, 0.0, 1.0));
    float hB = sqrt(clamp(-dB / 0.21, 0.0, 1.0));
    DROP_H = max(hA, hB);
    // The slope of the dome, worked out: the height falls from the middle
    // to the border, along the way out of the spot. Taken from the
    // neighbour pixels it came in steps of the small picture (a broken,
    // pixelated glint).
    bool onA = hA >= hB;
    float h = max(DROP_H, 0.12);
    float depth = onA ? 0.32 : 0.21;
    vec2 out_ = normalize(qs - (onA ? cA : cB) + 1e-5);
    // The top is flat (the height stops at 1): the slope fades there
    // softly, no ring of a sudden change.
    DROP_S = out_ * min(1.0 / (2.0 * h * depth), 4.0)
      * smoothstep(1.0, 0.8, DROP_H);
  }
  vec2 sOff = vec2(0.01, -0.016);
  float shA = smoothstep(0.03, -0.01, dA - dot(normalize(qs - cA + 1e-5), sOff));
  float shB = smoothstep(0.025, -0.01, dB - dot(normalize(qs - cB + 1e-5), sOff));

  // Now and then the spots come into focus: the border slowly turns from a
  // blur into a clear edge and back (a beat sharpens it a little too).
  // Mostly soft; now and then the whole spot comes into focus for a while.
  // Now and then a part of the border comes into focus: an arc of about
  // 30-45% of the outline turns sharp while the rest stays soft. The arc
  // turns slowly around each spot, its length breathes in that range, and
  // it comes and goes in waves.
  float episode = smoothstep(0.5, 0.8, 0.5 + 0.5 * sin(t0 * 0.21 + 0.8 * sin(t0 * 0.07)));
  episode = clamp(episode + 0.2 * kick, 0.0, 1.0);
  vec2 rA2 = normalize(qs - cA + 1e-5);
  vec2 rB2 = normalize(qs - cB + 1e-5);
  float arcLen = 0.4 + 0.05 * sin(t0 * 0.1);
  float arcEdge = cos(3.14159 * arcLen);
  float angA = t0 * 0.07;
  float angB = t0 * -0.06 + 2.0;
  float inA = smoothstep(arcEdge - 0.12, arcEdge + 0.12, dot(rA2, vec2(cos(angA), sin(angA))));
  float inB = smoothstep(arcEdge - 0.12, arcEdge + 0.12, dot(rB2, vec2(cos(angB), sin(angB))));
  // The arc is the blurred part (35-45% of the outline); the rest of the
  // border is sharp.
  float fA = 1.0 - inA;
  float fB = 1.0 - inB;
  // (Live: the scene is made at a part of the pixels and stretched, an
  // edge of one of its pixels showed steps when moving: two of them.)
  float sharpA = max(fwidth(dA), 1e-5) * 1.8;
  float sharpB = max(fwidth(dB), 1e-5) * 1.8;
  float aA = smoothstep(mix(0.075, sharpA, fA), -mix(0.03, sharpA, fA), dA);
  float aB = smoothstep(mix(0.06, sharpB, fB), -mix(0.025, sharpB, fB), dB);
  // Each spot is one color, but a curl line runs through it, and the part
  // the line cuts off is another color of the cover; the line itself is a
  // border is only the change of color, no line of its own.
  float lwS = 0.01 + px * 1.5;
  float nA = snoise(vec3(p * 1.6 + 3.0, t0 * 0.08));
  float nB = snoise(vec3(p * 2.0 + 21.0, t0 * 0.07));
  // The color change goes over one spot at a time, never both: the turn
  // passes from one to the other with a pause in between.
  float turnS = sin(t0 * 0.06 + 0.5);
  float onA = smoothstep(0.15, 0.5, turnS);
  float onB = smoothstep(0.15, 0.5, -turnS);
  vec3 colA = mix(vivid(colsv[0], 1.4), vivid(colsv[1], 1.4), smoothstep(-0.06, 0.06, nA) * onA);
  // The small spot leans to the colors least like the big one's, chosen
  // by smooth weights (a hard choice jumped from one color to another when
  // the palette shimmered).
  vec3 bc1 = vec3(0.0), bc2 = vec3(0.0);
  float bw1 = 0.0, bw2 = 0.0;
  for (int i = 2; i < 5; i++) {
    vec3 c = pick(i);
    float dd = min(distance(c, colsv[0]), distance(c, colsv[1]));
    float w = exp(dd * 6.0);
    bc1 += c * w; bw1 += w;
    // The second: the same, but favouring a different hue from the first.
    float w2 = exp(dd * 3.0) * (0.3 + distance(c, pick(2 + int(mod(float(i), 3.0)))));
    bc2 += c * w2; bw2 += w2;
  }
  bc1 /= bw1;
  bc2 /= bw2;
  vec3 colB = mix(vivid(bc1, 1.4), vivid(bc2, 1.4), smoothstep(-0.06, 0.06, nB) * onB);

  // The light near each spot is that spot's colors (its split part too,
  // the same field continues outside), changing together with it; further
  // away the other colors of the cover take over.
  float wA = exp(-max(dA, 0.0) / 0.1);
  float wB = exp(-max(dB, 0.0) / 0.08);
  vec3 nearCol = (colA * wA + colB * wB) / max(wA + wB, 1e-4);
  float nearness = clamp(max(wA, wB) * 1.15, 0.0, 1.0);
  fieldCol = mix(fieldCol, nearCol, nearness * 0.85);

  // (The recorded loop.) The light comes out of the spots, each in its own
  // colors, and only from some sides at a time: wide wings of light run
  // slowly along each outline, elsewhere it is dark. The shape of the lit
  // area keeps changing too: a slow noise of the place makes it now a
  // tongue, now a wide wing, now a thin rim.
  vec2 vA = qs - cA, vB = qs - cB;
  float angGA = atan(vA.y, vA.x), angGB = atan(vB.y, vB.x);
  float lobeA = 0.5 + 0.5 * sin(angGA * 2.0 - t0 * 0.33 + 0.9 * sin(angGA - t0 * 0.19));
  float lobeB = 0.5 + 0.5 * sin(angGB * 2.0 + t0 * 0.29 + 2.0 + 0.9 * sin(angGB + t0 * 0.23));
  lobeA = smoothstep(0.2, 1.0, lobeA);
  lobeB = smoothstep(0.2, 1.0, lobeB);
  // The length of the light changes along the outline and in time: long
  // tongues in some places, a short rim in others.
  float formA = 0.5 + 0.5 * snoise(vec3(qs * 2.3 + 1.0, t0 * 0.3));
  float formB = 0.5 + 0.5 * snoise(vec3(qs * 2.6 + 7.0, t0 * 0.34));
  float tongueA = smoothstep(0.35, 0.9, 0.5 + 0.5 * sin(angGA * 3.0 + t0 * 0.27 + 2.0 * formA));
  float tongueB = smoothstep(0.35, 0.9, 0.5 + 0.5 * sin(angGB * 3.0 - t0 * 0.31 + 2.0 * formB));
  float wGA = 0.015 + (0.03 + 0.1 * formA * formA + 0.2 * tongueA) * lobeA;
  float wGB = 0.012 + (0.025 + 0.08 * formB * formB + 0.15 * tongueB) * lobeB;
  float gA = exp(-max(dA, 0.0) / wGA) * (0.12 + 0.88 * lobeA);
  float gB = exp(-max(dB, 0.0) / wGB) * (0.12 + 0.88 * lobeB);
  vec3 dropGlow = colA * gA + colB * gB;
  light = clamp(max(gA, gB), 0.0, 1.0);
  vec3 col;
  if (dark > 0.5) {
    // On a dark theme the light glows: the colors are added over the
    // background, softly limited (screen), not painted over it.
    vec3 glow = clamp(dropGlow * 0.95, 0.0, 1.0);
    col = 1.0 - (1.0 - bgc) * (1.0 - glow);
  } else {
    col = mix(vec3(1.0), mix(vec3(1.0), dropGlow / max(light, 1e-3), 0.75), light);
  }
  // Thin curls in the light, colored by the cover; they lie behind the
  // spots and are not seen through them.
  // (No curls in the light: they live only inside the spots.)

  // The shadows of the spots on the light behind them.
  col *= 1.0 - 0.06 * max(shA, shB);
  // A narrow light margin around the spots: the border reads crisp on it.
  float near = min(dA, dB);
  // (on white it is a light margin, on a dark theme the background's own)
  col = mix(col, (dark > 0.5) ? bgc : vec3(1.0), 0.45 * smoothstep(0.07, 0.0, near) * step(0.0, near));

  colA = innerLight(colA, qs, cA, rA, dA, 0.0);
  colB = innerLight(colB, qs, cB, rB, dB, 4.0);

  // B under A, or A under B; the order turns slowly and smoothly.
  // The upper spot reads clearly over the lower one: a deeper shadow on
  // it and a thin, more saturated rim along its own border.
  float rimA = smoothstep(-0.03, -0.004, dA) * aA;
  float rimB = smoothstep(-0.025, -0.004, dB) * aB;
  vec3 topA = mix(colA, seamOf(colA), rimA * 0.3);
  vec3 topB = mix(colB, seamOf(colB), rimB * 0.3);
  vec3 under = mix(col, colB, aB);
  under *= 1.0 - 0.24 * shA * aB;
  under = mix(under, mix(colA, topA, aB), aA);
  vec3 over = mix(col, colA, aA);
  over *= 1.0 - 0.24 * shB * aA;
  over = mix(over, mix(colB, topB, aA), aB);
  float order = smoothstep(-0.35, 0.35, sin(t0 * 0.09 + 1.0));
  col = mix(under, over, order);
  DROP_A = max(aA, aB);
  return col;
}

// The second look: silky ribbons of light. Three ribbons, each of many thin
// threads that fan out and twist, glowing in the colors of the cover, with
// drops of light sliding along them and now and then dripping off.
// The music: the bass swings and thickens them, the highs run sparks along
// the threads, each beat sends a wave of light along and fans them out.
// The part of ribbonY() the same for all the threads of a ribbon at x.
struct RibbonAt {
  float base;
  float spreadTwist;
  float phase;
};

RibbonAt ribbonAt(float x, float fr) {
  RibbonAt r;
  float phase = t0 * (0.22 + 0.06 * fr) + t * 0.15;
  float amp = (0.12 + 0.04 * fr) * (1.0 + 0.2 * react * slowBass);
  r.base = (fr - 1.0) * 0.12
    + amp * sin(x * 2.1 + phase + fr * 1.7)
    + 0.05 * sin(x * 4.3 - phase * 1.3 + fr * 2.9);
  float twist = sin(x * (1.6 + 0.4 * fr) + phase * (0.9 + 0.4 * react * mid) + fr * 2.0);
  float beatFan = react * exp(-beatAge * 1.6);
  float spread = (0.1 + 0.05 * sin(t0 * 0.3 + fr)) * (1.0 + 0.25 * beatFan);
  r.spreadTwist = spread * twist;
  r.phase = phase;
  return r;
}

float threadY(RibbonAt r, float x, float fs) {
  return r.base + (fs - 0.5) * r.spreadTwist
    + 0.012 * sin(x * 9.0 + fs * 6.0 + r.phase * 2.0);
}

float ribbonY(float x, float fr, float fs, out float spreadTwist) {
  float phase = t0 * (0.22 + 0.06 * fr) + t * 0.15;
  float amp = (0.12 + 0.04 * fr) * (1.0 + 0.2 * react * slowBass);
  float base = (fr - 1.0) * 0.12
    + amp * sin(x * 2.1 + phase + fr * 1.7)
    + 0.05 * sin(x * 4.3 - phase * 1.3 + fr * 2.9);
  float twist = sin(x * (1.6 + 0.4 * fr) + phase * (0.9 + 0.4 * react * mid) + fr * 2.0);
  float beatFan = react * exp(-beatAge * 1.6);
  float spread = (0.1 + 0.05 * sin(t0 * 0.3 + fr)) * (1.0 + 0.25 * beatFan);
  spreadTwist = spread * twist;
  return base + (fs - 0.5) * spreadTwist
    + 0.012 * sin(x * 9.0 + fs * 6.0 + phase * 2.0);
}

vec3 ribbonScene() {
  vec2 p = (FC - 0.5 * RS) / min(RS.x, RS.y);
  float px = 1.0 / min(RS.x, RS.y);
  float xmax = 0.5 * RS.x / min(RS.x, RS.y);
  vec3 acc = vec3(0.0);
  float sum = 0.0;
  vec3 accF = vec3(0.0);
  float sumF = 0.0;
  // The beat: a band of light running left to right after each kick.
  float beatX = -xmax + beatAge * 1.6;
  float bx = p.x - beatX;
  float beatBand = react * exp(-bx * bx / 0.03) * exp(-beatAge * 1.4) * 0.5;
  float thick = 1.0 + 0.3 * react * slowBass;
  for (int r = 0; r < 3; r++) {
    float fr = float(r);
    vec3 c = vivid(pick(r == 0 ? 0 : (r == 1 ? 2 : 3)), 1.5);
    float st;
    // Now and then a ribbon comes in front and wraps over the spots.
    float front = RIB_SPLIT
      ? smoothstep(0.6, 0.85, 0.5 + 0.5 * sin(t0 * 0.08 + fr * 2.1))
      : 0.0;
    RibbonAt here = ribbonAt(p.x, fr);
    for (int s = 0; s < 14; s++) {
      float fs = float(s) / 13.0;
      float y = threadY(here, p.x, fs);
      float d = abs(p.y - y);
      float w = (0.0018 + 0.0022 * fs) * thick + px;
      float line = w / (d + w);
      line = line * line;
      float body = 0.45 + 0.55 * (1.0 - abs(fs - 0.5) * 2.0);
      float sx = fract(p.x * 0.35 - t * 0.25 + fs * 0.37 + fr * 0.21) - 0.5;
      float spark = exp(-sx * sx / 0.0009);
      float glow = exp(-d * 22.0) * 0.06;
      float k = (line + glow) * body * (1.0 + spark * react * high * 1.2 + beatBand * 1.2);
      acc += c * k * (1.0 - front);
      sum += k * (1.0 - front);
      accF += c * k * front;
      sumF += k * front;
    }
    // Drops of light sliding along the ribbon; some drip off and fade.
    for (int k = 0; k < 5; k++) {
      float fk = float(k);
      float u = fract(t0 * (0.045 + 0.012 * fk) + fk * 0.217 + fr * 0.131);
      float x = mix(-xmax * 0.9, xmax * 0.9, u);
      float lane = fract(fk * 0.37 + fr * 0.19);
      float yy = ribbonY(x, fr, lane, st);
      float drip = smoothstep(0.55, 1.0, fract(t0 * 0.07 + fk * 0.31 + fr * 0.17));
      yy -= drip * drip * 0.16;
      float rad = (0.009 + 0.004 * sin(fk * 2.3 + fr)) * (1.0 + 0.35 * react * slowBass) * (1.0 - 0.4 * drip);
      vec2 dp = p - vec2(x, yy);
      float dd = length(dp * vec2(1.0, 1.0 - 0.35 * drip));
      float bead = smoothstep(rad + px, rad - px, dd);
      float halo = exp(-max(dd - rad, 0.0) * 60.0) * 0.5;
      float fade = (1.0 - drip) * smoothstep(0.0, 0.08, u) * smoothstep(1.0, 0.92, u);
      float kd = (bead * 2.2 + halo) * fade;
      acc += mix(c, vec3(1.0), 0.35 * bead) * kd * (1.0 - front);
      sum += kd * (1.0 - front);
      accF += mix(c, vec3(1.0), 0.35 * bead) * kd * front;
      sumF += kd * front;
    }
  }
  float ends = smoothstep(0.0, 0.25, xmax - abs(p.x));
  float intensity = clamp(sum * 0.17 * (0.65 + 0.5 * calmLevel), 0.0, 1.8) * ends;
  vec3 hue = acc / max(sum, 1e-4);
  RIB_FRONT_HUE = accF / max(sumF, 1e-4);
  RIB_FRONT_I = clamp(sumF * 0.17 * (0.65 + 0.5 * calmLevel), 0.0, 1.8) * ends;
  vec3 col;
  if (dark > 0.5) {
    vec3 glow = hue * intensity;
    col = 1.0 - (1.0 - bgc) * (1.0 - clamp(glow, 0.0, 1.0));
    col = mix(col, vec3(1.0), clamp(intensity - 1.0, 0.0, 0.5));
  } else {
    col = mix(vec3(1.0), hue, clamp(intensity, 0.0, 1.0));
  }
  return col;
}

void main() {
  // Y up as the scene expects, whatever the backend's framebuffer is.
  vec2 fc = gl_FragCoord.xy;
  if (misc.y < 0.0) {
    fc.y = res.y - fc.y;
  }
  // The card moves as the frames of the loops did: the ring of the beat
  // as on water, the jelly on the bass, the turn and the lean by the mouse.
  vec2 dc0 = fc - 0.5 * res;
  float side = min(res.x, res.y);
  if (motion2.w > 0.0) {
    float rr = length(dc0 * vec2(1.0, 1.1)) / side;
    float tr = (rr - motion2.z * 0.55) / 0.045;
    if (tr > -3.0 && tr < 3.0) {
      float ring = exp(-tr * tr) * exp(-motion2.z * 2.2);
      dc0 += dc0 * motion2.w * ring / max(rr, 1e-4);
    }
  }
  dc0 /= motion.zw;
  dc0 = vec2(
    motion.x * dc0.x - motion.y * dc0.y,
    motion.y * dc0.x + motion.x * dc0.y);
  vec2 scene_ = 0.5 * res + dc0 + motion2.xy;
  for (int i = 0; i < 5; i++) {
    colsv[i] = cols[i].rgb;
  }
  RS = res;
  FC = scene_;
  vec2 ov = (fc - 0.5 * res) / (0.5 * res);
  // Faded to nothing before every edge (the top edge kept a tenth and,
  // with the light around the spots made stronger, showed as a line).
  float r = length(ov);
  float alpha = (1.0 - smoothstep(0.66, 0.97, r)) * misc.z;
  if (extra.x > 0.5) {
    // The layers for the recording, as before.
    bgc = theme.rgb;
    dark = theme.w;
    RIB_SPLIT = true;
    RIB_FRONT_I = 0.0;
    DROP_A = 0.0;
    DROP_H = 0.0;
    vec3 rc = ribbonScene();
    vec3 dc = dropScene();
    float behind = 1.0 - DROP_A;
    if (extra.x > 2.5) {
      fragColor = vec4(vec3(DROP_H), 1.0);
    } else if (extra.x > 1.5) {
      vec3 glow = max(rc - bgc, 0.0) * behind;
      float lum = max(glow.r, max(glow.g, glow.b));
      lum = 1.0 - (1.0 - lum) * (1.0 - clamp(RIB_FRONT_I, 0.0, 1.0));
      fragColor = vec4(vec3(lum * alpha), alpha);
    } else {
      fragColor = vec4(dc * alpha, alpha);
    }
    return;
  }

  // The colors as the loops have them: the scene is made in the pure
  // colors of the masks on black (the big spot red, the small one blue,
  // green between), then each part takes its color of the cover. Made
  // with the cover colors right away the spots picked other colors (the
  // small one "least like the big") and the shades turned to hues that
  // are not on the cover.
  colsv[0] = vec3(1.0, 0.0, 0.0);
  colsv[1] = vec3(0.0, 1.0, 0.0);
  colsv[2] = vec3(0.0, 0.0, 1.0);
  colsv[3] = vec3(0.0, 0.0, 1.0);
  colsv[4] = vec3(0.0, 0.0, 1.0);
  bgc = vec3(0.0);
  dark = 1.0;
  RIB_SPLIT = true;
  RIB_FRONT_I = 0.0;
  DROP_A = 0.0;
  DROP_H = 0.0;
  DROP_S = vec2(0.0);
  vec3 rc = ribbonScene();
  vec3 m = dropScene() * alpha;
  float behind = 1.0 - DROP_A;
  vec2 eh = 0.5 * res - vec2(misc.x);
  vec2 eq = abs(fc - 0.5 * res) - eh;
  float inside = misc.x - (length(max(eq, 0.0)) + min(max(eq.x, eq.y), 0.0));
  float edge = smoothstep(0.0, 0.2 * min(res.x, res.y), inside);
  edge *= edge;
  vec3 rglow = max(rc, 0.0) * behind * edge;
  float rl = max(rglow.r, max(rglow.g, rglow.b));
  rl = 1.0 - (1.0 - rl) * (1.0 - clamp(RIB_FRONT_I * edge, 0.0, 1.0));
  rl *= alpha;
  float hgt = DROP_H;
  vec3 C0 = cols[0].rgb, C1 = cols[1].rgb, C2 = cols[2].rgb;
  bgc = theme.rgb;

  // The light around the spots, stronger (where they have no height).
  m *= mix(1.75, 1.0, smoothstep(0.02, 0.2, hgt));
  vec3 rgb = clamp((m.r * C0 + m.g * C1 + m.b * C2) * look.x, 0.0, 1.0);
  rgb = mix(vec3(dot(rgb, vec3(0.299, 0.587, 0.114))), rgb, look.z);
  float cov = clamp(max(m.r, max(m.g, m.b)) * 1.1, 0.0, 1.0);

  // Glass: the spots are domes, a soft shade by the light and a glint.
  float cover = smoothstep(0.02, 0.25, hgt);
  if (light.w > 0.5 && cover > 0.0) {
    vec3 n = normalize(vec3(DROP_S * 0.35, 1.0));
    vec3 l = normalize(vec3(light.x, light.y, 0.9));
    float shade = 0.9 + 0.14 * max(dot(n, l), 0.0);
    rgb *= mix(1.0, shade, cover);
    vec3 rf = reflect(-l, n);
    float rz = max(rf.z, 0.0);
    float p2 = rz * rz;
    float p16 = p2 * p2;
    p16 *= p16;
    p16 *= p16;
    float glint = p16 * p2 * light.z * cover;
    rgb = 1.0 - (1.0 - rgb) * (1.0 - vec3(clamp(glint, 0.0, 1.0)));
  }
  vec3 page = bgc * (1.0 - cov) + rgb;

  // The ribbons: of the cover colors along them, white in the brightest.
  float rv = clamp(rl * look.w, 0.0, 1.4);
  vec3 tint = mix(C1, C2, smoothstep(0.1, 0.9, v_texcoord.x)) * 1.2;
  vec3 rib = clamp(rv * mix(tint, vec3(1.0), clamp(rv * rv * 0.5, 0.0, 0.8)), 0.0, 1.0);
  page = 1.0 - (1.0 - page) * (1.0 - rib * look.z);
  // The beat: a soft light of the first color behind.
  page = 1.0 - (1.0 - page) * (1.0 - C0 * look.y * smoothstep(0.5, 0.0, r * 0.5) * 0.3);
  fragColor = vec4(clamp(page, 0.0, 1.0), 1.0);
}

