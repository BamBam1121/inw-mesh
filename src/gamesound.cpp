// The games' sounds (gamesound.h).
//
// A sound should start at once, and none may have a hole while the flash is written: that stops
// everything that runs from flash, this mixer too, for about 45 ms a block. So the speaker's
// queue is 96 ms long, and a new sound does not wait at its end: the mixer knows which piece is
// being played (the DMA says) and adds the new one to the pieces already waiting, from the next
// but one on. It is heard 8 to 12 ms after it was asked for, however full the queue is.
//
// Should the DMA not be found (another chip, another driver), it is fed the ordinary way: the
// same sounds, up to 96 ms late.
//
// Inside RAM while a game is open: the task's stack 3 KB, the queue 3 KB, the driver about 1 KB
// (on the M9 the stack only). All else is in PSRAM. Closed: nothing.
#include "gamesound.h"
#include <math.h>
#include "app.h"
#include "settings.h"
#include "backlight.h"
#include "es8311_codec.h"
#include "audio_jingle.h"
#include "crashnote.h"
#include "since.h"
#ifndef INW_SIM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_heap_caps.h>
#if !INW_M9
#include <soc/gdma_struct.h>
#include <esp32s3/rom/lldesc.h>
#endif
#endif
#pragma GCC optimize("O2")

namespace gsnd {
namespace {

#if INW_M9
constexpr bool SPEAKER = false;
#else
constexpr bool SPEAKER = true;
#endif
constexpr int RATE = Es8311::SAMPLE_RATE;                // 16 kHz
constexpr int LEN = 64, BUFS = 24, VOICES = 10, ASKS = 16;      // a piece is 4 ms
constexpr int AHEAD = 2;                                 // the piece playing and the next are the DMA's
constexpr int ST = 32;                                   // pitch and loudness are worked out every so many samples

const int16_t IMA_STEP[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
const int8_t IMA_INDEX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

inline uint32_t rnd32(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
inline float sine(float p) {                             // p in turns, 0..1
  const float x = p * 2 - 1, y = -4 * x * (1 - fabsf(x));
  return 0.225f * (y * fabsf(y) - y) + y;
}

// A clip, sample by sample at its own rate.
struct Reader {
  Clip c; uint32_t at = 0, total = 0; int32_t pred = 0; int index = 0;
  void begin(const Clip& clip) { c = clip; at = 0; pred = 0; index = 0; total = c.kind == IMA ? c.bytes * 2 : c.bytes; }
  float next() {
    if (at >= total) return 0;
    const uint32_t i = at++;
    if (c.kind == PCM8) return (c.data[i] - 128) / 128.0f;
    const int d = (c.data[i >> 1] >> (i & 1 ? 4 : 0)) & 15, step = IMA_STEP[index];
    int diff = step >> 3;
    if (d & 1) diff += step >> 2;
    if (d & 2) diff += step >> 1;
    if (d & 4) diff += step;
    pred = constrain(pred + (d & 8 ? -diff : diff), -32768, 32767);
    index = constrain(index + IMA_INDEX[d & 7], 0, 88);
    return pred / 32768.0f;
  }
};

struct Part { float phase, lo, band, wander, wanderTo; uint32_t rep; };      // what a layer has to remember
enum Kind : uint8_t { FREE = 0, SYNTH, CLIP };
struct Voice {
  Kind kind; bool bed, looped; uint8_t rank;
  int handle;
  float vol, volTo, volStep;                             // the last step is a sample's
  bool ending;                                           // gone when vol gets there
  float pitch;
  uint32_t t, seed;
  Patch p; Part part[6];
  Reader r, r2;                                          // the second: the start of a loop, under its end
  float a, b, frac, blend;
};
enum What : uint8_t { START, LOUD, STOP };
struct Ask { What what; int h; float to; uint32_t ms; Patch p; Clip c; bool clip, loop; float pitch; uint32_t seed; };

struct Mixer {
  Voice v[VOICES];
  Ask ask[ASKS];
  volatile uint32_t asked, taken;                        // the loop asks, the task takes: nobody waits
  volatile int lastTaken;
  volatile int live[VOICES];
  float bus[BUFS][LEN], tail[LEN];                       // what was mixed, before it is made to fit; tail: the end of one cut short
  volatile bool quit, resting;
  int16_t* out[BUFS];
  int wide;                                              // 2: the DMA wants each sample twice
  uint32_t head, played, fedAt;                          // pieces mixed, and the one being played, counted from the start
  float bedVol;
  bool holding;                                          // it has the speaker
  uint32_t idleAt, failedAt;
  uint32_t mixUs, lateMs, holes;
  float gain;
#if INW_M9
  int tone, duty;
#endif
#ifdef INW_SIM
  int16_t queue[BUFS][LEN]; int pos, used; uint32_t sinceFeed; float sqPhase;
#endif
};
Mixer* s_m = nullptr;
int s_handle = 0;
uint32_t s_dice = 0x5A17;                                // its own: the games' chances are not disturbed
volatile bool s_may = false;
bool s_rest = false;                                     // as the game said
int s_open = 0;
volatile uint8_t s_vol = 0;
volatile bool s_busy = false;
Stats s_stats = {};
#ifndef INW_SIM
TaskHandle_t s_task = nullptr;
SemaphoreHandle_t s_port = nullptr;
#endif

// ---- one voice -----------------------------------------------------------------------------
uint32_t lengthOf(const Layer& l) {                      // ms, one time through; FOREVER: never ends
  return l.hold == FOREVER ? UINT32_MAX : (uint32_t)max<int>(l.attack, 2) + l.hold + max<int>(l.decay, 3);
}
bool endless(const Layer& l) { return l.hold == FOREVER || (l.every && !l.reps); }
uint32_t endOf(const Layer& l) { return endless(l) ? UINT32_MAX : l.at + (l.every && l.reps > 1 ? (l.reps - 1) * l.every : 0) + lengthOf(l); }

// Where a layer is, `ms` after the voice began: false when it is silent.
bool whereIn(const Layer& l, float ms, float& in, uint32_t& rep) {
  ms -= l.at;
  if (ms < 0) return false;
  rep = 0;
  if (l.every) {
    rep = (uint32_t)(ms / l.every);
    if (l.reps && rep >= l.reps) rep = l.reps - 1;
    ms -= (float)rep * l.every;
  }
  in = ms;
  return l.hold == FOREVER || ms < lengthOf(l);
}
float shapeOf(const Layer& l, float in) {                // how loud it is there, 0..1
  const float up = max<int>(l.attack, 2), down = max<int>(l.decay, 3);
  float e;
  if (in < up) e = in / up;
  else if (l.hold == FOREVER || in < up + l.hold) e = 1;
  else {
    const float x = (in - up - l.hold) / down;
    e = x >= 1 ? 0 : (expf(-6.0f * x) - 0.00248f) / 0.99752f;
  }
  if (l.every) {                                         // cut off by its next time round: not with a click
    const float left = l.every - in;
    if (left < 3) e *= max(0.0f, left / 3);
  }
  return e;
}
float pitchOf(const Layer& l, float in) {
  if (!l.f1 || l.f1 == l.f0 || l.hold == FOREVER) return l.f0;
  const float k = min(1.0f, in / lengthOf(l));
  return l.f0 * powf((float)l.f1 / l.f0, k);
}
float swell(const Layer& l, float ms) { return l.wob ? 1 - l.depth / 255.0f * (0.5f - 0.5f * cosf(6.28319f * l.wob * 0.1f * ms / 1000)) : 1; }

void layer(Voice& v, int i, float* out, int n) {
  const Layer& l = v.p.l[i];
  Part& s = v.part[i];
  const float ms0 = v.t * 1000.0f / RATE, ms1 = (v.t + n) * 1000.0f / RATE;
  float in0 = 0, in1 = 0; uint32_t rep = 0, rep1 = 0;
  const bool a = whereIn(l, ms0, in0, rep), b = whereIn(l, ms1, in1, rep1);
  if (!a && !b) return;
  if (!a && ms0 < l.at) in0 = 0;
  float e0 = a ? shapeOf(l, in0) * swell(l, ms0) : 0, e1 = b ? shapeOf(l, in1) * swell(l, ms1) : 0;
  if (rep1 != s.rep) { s.phase = 0; s.rep = rep1; }
  float f = pitchOf(l, b ? in1 : in0) * v.pitch;
  if (l.drift) {                                         // to somewhere new every so often, slowly
    if (fabsf(s.wander - s.wanderTo) < 0.03f) s.wanderTo = (rnd32(v.seed) % 2000) / 1000.0f - 1;
    const float was = s.wander, k = (float)n / RATE * (1.1f - 0.5f * was * was);
    s.wander += constrain(s.wanderTo - s.wander, -k, k);
    const float d = l.drift / 255.0f;
    f *= 1 + 0.55f * d * s.wander;
    e0 *= 1 + 0.75f * d * was; e1 *= 1 + 0.75f * d * s.wander;
  }
  const float top = l.level / 255.0f;
  float e = e0 * top;
  const float de = (e1 - e0) * top / n;
  if (l.wave == NOISE) {
    f = constrain(f, 20.0f, RATE * 0.45f);
    // A filter that is as loud whatever it lets through (state variable, Zavalishin's).
    const float Q = l.q ? 0.5f + l.q * 0.5f : 0.7f, w = 3.14159f * f / RATE, g = w * (1 + w * w * (0.3333f + w * w * 0.1333f)), k = 1 / Q;
    const float a1 = 1 / (1 + g * (g + k)), a2 = g * a1, a3 = g * a2;
    const float even = 0.52f / sqrtf(constrain(1.5708f * f / (l.q ? Q : 1) / (RATE / 2), 0.004f, 1.0f)) * (l.q ? k : 1);
    for (int j = 0; j < n; j++, e += de) {
      const float x = (int32_t)rnd32(v.seed) * (1 / 2147483648.0f);
      const float v3 = x - s.lo, v1 = a1 * s.band + a2 * v3, v2 = s.lo + a2 * s.band + a3 * v3;
      s.band = 2 * v1 - s.band; s.lo = 2 * v2 - s.lo;
      out[j] += (l.q ? v1 : v2) * even * e;
    }
    return;
  }
  const float dp = min(f / RATE, 0.45f), cut = l.cut ? 1 - expf(-6.28319f * min<int>(l.cut, RATE / 2) / RATE) : 1;
  for (int j = 0; j < n; j++, e += de) {
    float x;
    const float p = s.phase;
    switch (l.wave) {
      case SINE: x = sine(p); break;
      case TRI: x = p < 0.25f ? 4 * p : p < 0.75f ? 2 - 4 * p : 4 * p - 4; break;
      case SQUARE: x = constrain(sine(p) * 3.2f, -1.0f, 1.0f) * 0.6f; break;      // its edges leaning: a hard one hisses at this rate
      default: {                                         // a saw, its jump rounded over two samples
        x = 2 * p - 1;
        if (p < dp) { const float q = p / dp; x -= q + q - q * q - 1; } else if (p > 1 - dp) { const float q = (p - 1) / dp; x -= q * q + q + q + 1; }
        x *= 0.7f;
      }
    }
    if ((s.phase += dp) >= 1) s.phase -= 1;
    if (l.cut) x = s.lo += (x - s.lo) * cut;
    out[j] += x * e;
  }
}

// Adds n samples of a voice. False: that was the last of it.
bool voice(Mixer& m, Voice& v, float* out, int n) {
  bool more = true;
  for (int done = 0; done < n && more; done += ST) {
    const int k = min(ST, n - done);
    float x[ST] = {};
    if (v.kind == SYNTH) {
      const uint32_t ms = (uint32_t)((uint64_t)v.t * 1000 / RATE);
      more = false;
      for (int i = 0; i < v.p.n; i++) { const uint32_t end = endOf(v.p.l[i]); if (ms <= end) { more = true; layer(v, i, x, k); } }
    } else {
      const float step = v.r.c.hz * v.pitch / RATE;
      const uint32_t under = v.looped ? min<uint32_t>(v.r.total / 4, v.r.c.hz / 16) : 0;       // a sixteenth of a second at most
      const float last = min(v.r.total * 0.5f, v.r.c.hz * 0.004f);           // a clip that ends goes down to nothing, wherever it was cut
      for (int j = 0; j < k; j++) {
        x[j] = v.a + (v.b - v.a) * v.frac;
        if (!v.looped && v.r.total - v.r.at < last) x[j] *= (v.r.total - v.r.at) / last;
        for (v.frac += step; v.frac >= 1; v.frac -= 1) {
          v.a = v.b;
          v.b = v.r.next();
          if (under && v.r.at + under >= v.r.total) {
            if (v.blend <= 0) { v.r2.begin(v.r.c); v.blend = 1e-6f; }
            v.blend = min(1.0f, v.blend + 1.0f / under);
            v.b += (v.r2.next() - v.b) * v.blend;
            if (v.r.at >= v.r.total) { v.r = v.r2; v.blend = 0; }
          }
        }
      }
      if (!v.looped) more = v.r.at < v.r.total;
    }
    v.t += k;
    for (int j = 0; j < k; j++) {
      if (v.vol != v.volTo) { v.vol += v.volStep; if ((v.volStep > 0) == (v.vol > v.volTo) || !v.volStep) v.vol = v.volTo; }
      out[done + j] += x[j] * v.vol;
    }
    if (v.ending && v.vol <= 0.0001f) more = false;
  }
  return more;
}

void ramp(Voice& v, float to, uint32_t ms) {
  v.volTo = to;
  v.volStep = (to - v.vol) / max<uint32_t>(1, ms * RATE / 1000);
  if (v.volStep == 0) v.vol = to;
}
void setFree(Mixer& m, int i) { m.v[i].kind = FREE; m.live[i] = 0; }

// Somewhere for a new one: free, or in place of the least and oldest of those that end anyway.
int roomFor(Mixer& m, uint8_t rank) {
  int best = -1;
  for (int i = 0; i < VOICES; i++) {
    const Voice& v = m.v[i];
    if (v.kind == FREE) return i;
    if (v.bed || v.rank > rank) continue;
    if (best < 0 || v.rank < m.v[best].rank || (v.rank == m.v[best].rank && v.t > m.v[best].t)) best = i;
  }
  if (best < 0) return -1;
  Voice& v = m.v[best];                                  // its end, quickly
  float x[LEN] = {};
  ramp(v, 0, LEN * 1000 / RATE);
  v.ending = true;
  voice(m, v, x, LEN);
  for (int j = 0; j < LEN; j++) m.tail[j] += x[j];
  return best;
}

// What the loop asked for since. Answers how many new voices there are; `fresh` marks them.
uint32_t takeAsks(Mixer& m, bool may) {
  uint32_t fresh = 0;
  while (m.taken != m.asked) {
    const Ask& a = m.ask[m.taken % ASKS];
    if (a.what == START) {
      const bool bed = a.loop || (!a.clip && a.p.bed);
      const int i = may || bed ? roomFor(m, a.clip ? 5 : a.p.rank) : -1;
      if (i >= 0) {
        Voice& v = m.v[i];
        memset((void*)&v, 0, sizeof(v));
        v.kind = a.clip ? CLIP : SYNTH; v.bed = bed; v.looped = a.loop; v.rank = a.clip ? 5 : a.p.rank;
        v.handle = a.h; v.vol = v.volTo = a.to; v.pitch = a.pitch; v.seed = a.seed | 1;
        if (a.clip) { v.r.begin(a.c); v.b = v.r.next(); if (a.loop) { v.vol = 0; ramp(v, a.to, 60); } }
        else { v.p = a.p; for (int k = 0; k < 6; k++) v.part[k].wanderTo = (rnd32(v.seed) % 2000) / 1000.0f - 1; }
        m.live[i] = a.h;
        fresh |= 1u << i;
      }
    } else for (int i = 0; i < VOICES; i++) if (m.v[i].kind != FREE && m.v[i].handle == a.h) {
      if (a.what == STOP) m.v[i].ending = true;
      if (!m.v[i].ending || a.what == STOP) ramp(m.v[i], a.to, max<uint32_t>(a.ms, 8));
    }
    m.lastTaken = max((int)m.lastTaken, a.h);
    m.taken = m.taken + 1;
  }
  return fresh;
}

#if !INW_M9 || defined(INW_SIM)
// ---- the queue -----------------------------------------------------------------------------
void fit(Mixer& m, uint32_t b) {                         // loud is rounded off, never cut
  int16_t* o = m.out[b % BUFS];
  const float* x = m.bus[b % BUFS];
  const float g = m.gain * 31000;
  for (int j = 0; j < LEN; j++) {
    const float v = constrain(x[j], -3.0f, 3.0f), s = v * (27 + v * v) / (27 + 9 * v * v) * g;
    const int16_t i = (int16_t)s;
    if (m.wide == 2) { o[2 * j] = o[2 * j + 1] = i; } else o[j] = i;
  }
}
// A piece from a voice. What is a bed is quieter and then still while the game rests.
void add(Mixer& m, int i, float* to, float bed) {
  Voice& v = m.v[i];
  if (!v.bed) { if (!voice(m, v, to, LEN)) setFree(m, i); return; }
  if (bed <= 0 && m.bedVol <= 0) { if (v.ending) setFree(m, i); return; }
  float x[LEN] = {};
  const bool more = voice(m, v, x, LEN);
  const float d = (bed - m.bedVol) / LEN;
  for (int j = 0; j < LEN; j++) to[j] += x[j] * (m.bedVol + d * j);
  if (!more) setFree(m, i);
}
// The queue topped up. pos: the piece the DMA is playing (0..BUFS-1).
void feed(Mixer& m, int pos, uint32_t now) {
  const uint32_t gone = now - m.fedAt;
  m.fedAt = now;
  if (gone > m.lateMs) m.lateMs = gone;
  m.played += (pos - (int)(m.played % BUFS) + BUFS) % BUFS;
  constexpr uint32_t ROUND = BUFS * LEN * 1000 / RATE;
  if (gone >= ROUND) m.played += gone / ROUND * BUFS;
  if (m.head < m.played + AHEAD) { if (m.head && m.head <= m.played) m.holes++; m.head = m.played + AHEAD; }
  const uint32_t fresh = takeAsks(m, true);
  if (fresh) {                                           // into what is waiting already
    const uint32_t from = m.played + AHEAD;
    for (uint32_t b = from; b < m.head; b++) {
      for (int i = 0; i < VOICES; i++) if ((fresh >> i) & 1 && m.v[i].kind != FREE) add(m, i, m.bus[b % BUFS], m.bedVol);
      fit(m, b);
    }
  }
  while (m.head < m.played + BUFS) {
    float* b = m.bus[m.head % BUFS];
    memcpy(b, m.tail, sizeof(m.tail)); memset(m.tail, 0, sizeof(m.tail));
    const float to = constrain(m.bedVol + (m.resting ? -1.0f : 1.0f) * LEN / (RATE * 0.25f), 0.0f, 1.0f);      // a quarter of a second
    for (int i = 0; i < VOICES; i++) if (m.v[i].kind != FREE) add(m, i, b, to);
    m.bedVol = to;
    const float g = s_vol / 100.0f * (s_vol / 100.0f);      // turned up or down meanwhile
    m.gain += constrain(g - m.gain, -0.05f, 0.05f);
    fit(m, m.head++);
  }
}
// To nothing over three pieces from now on, and nothing after them. Beds stay, to go on later.
void hush(Mixer& m) {
  const uint32_t from = m.played + AHEAD;
  for (uint32_t b = from; b < m.played + BUFS; b++) {
    float* x = m.bus[b % BUFS];
    for (int j = 0; j < LEN; j++) { const float k = 1 - ((b - from) * LEN + j) / (3.0f * LEN); x[j] = b < m.head && k > 0 ? x[j] * k : 0; }
    fit(m, b);
  }
  m.head = m.played + BUFS;
}
void startQueue(Mixer& m, uint32_t now) {
  memset(m.bus, 0, sizeof(m.bus));
  m.head = m.played = 0; m.fedAt = now; m.bedVol = 0;
  m.gain = s_vol / 100.0f * (s_vol / 100.0f);
}
#endif
void forgetOnce(Mixer& m) {
  takeAsks(m, false);
  for (int i = 0; i < VOICES; i++) if (m.v[i].kind != FREE && (!m.v[i].bed || m.v[i].ending)) setFree(m, i);
  memset(m.tail, 0, sizeof(m.tail));
}
bool sounding(const Mixer& m) { for (const Voice& v : m.v) if (v.kind != FREE && !(v.bed && m.resting && m.bedVol <= 0)) return true; return m.asked != m.taken; }

#if INW_M9 || defined(INW_SIM)
// ---- the buzzer ----------------------------------------------------------------------------
// The one tone that matters most, every 10 ms: the loudest of what is no noise, and of a patch
// that names its own, that.
struct Tone { int hz; float loud; };
Tone tone(Mixer& m, int ms) {
  Tone best = {0, 0};
  int rank = -1;
  for (int i = 0; i < VOICES; i++) {
    Voice& v = m.v[i];
    if (v.kind == FREE) continue;
    if (v.vol != v.volTo) { v.vol += v.volStep * RATE / 1000 * ms; if ((v.volStep > 0) == (v.vol > v.volTo) || !v.volStep) v.vol = v.volTo; }
    if (v.ending && v.vol <= 0.0001f) { setFree(m, i); continue; }
    if (v.bed && m.resting) continue;
    const float at = v.t * 1000.0f / RATE;
    v.t += ms * RATE / 1000;
    Tone t = {0, 0};
    bool more = false;
    if (v.p.buzz.f0) {
      const Buzz& z = v.p.buzz;
      more = at < z.ms;
      if (more) { t.hz = (int)(z.f0 * powf((float)(z.f1 ? z.f1 : z.f0) / z.f0, at / z.ms)); t.loud = 1; }
    } else for (int k = 0; k < v.p.n; k++) {
      const Layer& l = v.p.l[k];
      if (l.wave == NOISE) continue;
      if (at <= endOf(l)) more = true;
      float in; uint32_t rep;
      if (!whereIn(l, at, in, rep)) continue;
      const float e = shapeOf(l, in) * swell(l, at) * l.level / 255.0f;
      if (e > t.loud && e > 0.06f) { t.loud = e; t.hz = (int)pitchOf(l, in); }
    }
    if (!more) { setFree(m, i); continue; }
    if (!t.hz || t.loud * v.vol <= 0.02f) continue;
    t.hz = (int)(t.hz * v.pitch); t.loud = min(1.0f, t.loud * 1.6f) * v.vol;
    if (v.rank > rank || (v.rank == rank && t.loud > best.loud)) { best = t; rank = v.rank; }
  }
  if (best.hz) best.hz = constrain(best.hz, 180, 5000);   // below that it only rattles
  return best;
}
#endif

// ---- the task ------------------------------------------------------------------------------
Mixer* make() {
  Mixer* m = (Mixer*)ps_calloc(1, sizeof(Mixer));
  if (m) { m->wide = 1; m->resting = false; m->idleAt = millis(); }
  return m;
}
bool ask(Ask*& a) {
  Mixer* m = s_m;
  if (!m || m->asked - m->taken >= ASKS) return false;
  a = &m->ask[m->asked % ASKS];
  return true;
}
void asked() {
  s_m->asked = s_m->asked + 1;
#ifndef INW_SIM
  if (s_task) xTaskNotifyGive(s_task);
#endif
}

#ifndef INW_SIM
#if INW_M9
constexpr uint8_t CHANNEL = 5;                           // the tunes' too: only one of them has it
void run(Mixer& m) {
  const bool may = s_may && !jingle.playing();
  if (!may) {
    if (m.holding) { ledcWrite(CHANNEL, 0); ledcDetachPin(PIN_M9_BUZZER); digitalWrite(PIN_M9_BUZZER, LOW); m.holding = s_busy = false; m.tone = m.duty = 0; portGive(); }
    forgetOnce(m);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(40));
    return;
  }
  takeAsks(m, true);
  const Tone t = tone(m, 10);
  if (t.hz && !m.holding) {
    if (!portTake(0)) { vTaskDelay(pdMS_TO_TICKS(10)); return; }
    m.holding = s_busy = true;
    m.tone = m.duty = 0;
    ledcSetup(CHANNEL, t.hz, 10); ledcAttachPin(PIN_M9_BUZZER, CHANNEL);
  }
  if (m.holding) {
    // Louder is a wider pulse, up to half.
    const float g = s_vol / 100.0f;
    const int duty = t.hz ? max(6, (int)(512 * g * g * t.loud)) : 0;
    if (t.hz && t.hz != m.tone) { ledcChangeFrequency(CHANNEL, t.hz, 10); m.tone = t.hz; }
    if (duty != m.duty) { ledcWrite(CHANNEL, duty); m.duty = duty; }
    if (t.hz) m.idleAt = millis();
    else if (millis() - m.idleAt > 300) { ledcDetachPin(PIN_M9_BUZZER); digitalWrite(PIN_M9_BUZZER, LOW); m.holding = s_busy = false; portGive(); }
  }
  if (sounding(m)) vTaskDelay(pdMS_TO_TICKS(10)); else ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(m.holding ? 50 : 200));
}
void leave(Mixer& m) { if (m.holding) { ledcWrite(CHANNEL, 0); ledcDetachPin(PIN_M9_BUZZER); digitalWrite(PIN_M9_BUZZER, LOW); m.holding = s_busy = false; portGive(); } }
#else
int s_channel = -1;
lldesc_t* s_desc[BUFS];
// The driver's queue, looked up through the DMA: its pieces go round in a ring.
bool findRing(Mixer& m) {
  s_channel = -1;
  for (int c = 0; c < 5; c++) if (GDMA.channel[c].out.peri_sel.sel == 3) s_channel = c;       // I2S0
  if (s_channel < 0) return false;
  auto inside = [](uint32_t p) { return p >= 0x3FC80000 && p < 0x3FD00000 && !(p & 3); };
  uint32_t at = 0;
  for (int i = 0; i < 10 && !inside(at); i++) { vTaskDelay(pdMS_TO_TICKS(5)); at = GDMA.channel[s_channel].out.eof_des_addr; }       // one has been played
  if (!inside(at)) return false;
  lldesc_t* d = (lldesc_t*)at;
  for (int i = 0; i < BUFS; i++) {
    if (!inside((uint32_t)d) || !inside((uint32_t)d->buf) || (d->length != LEN * 2 && d->length != LEN * 4)) return false;
    s_desc[i] = d; m.out[i] = (int16_t*)d->buf; m.wide = d->length / (LEN * 2);
    d = d->qe.stqe_next;
  }
  if (d != s_desc[0]) return false;
  // It does move?
  const uint32_t was = GDMA.channel[s_channel].out.eof_des_addr;
  vTaskDelay(pdMS_TO_TICKS(12));
  return GDMA.channel[s_channel].out.eof_des_addr != was;
}
int position(int last) {                                 // the piece after the last one that is done
  const uint32_t at = GDMA.channel[s_channel].out.eof_des_addr;
  for (int i = 0; i < BUFS; i++) if ((uint32_t)s_desc[(last + i) % BUFS] == at) return (last + i + 1) % BUFS;
  return last;
}
bool s_direct = false;
bool take(Mixer& m) {
  if (!portTake(0)) return false;
  jingle.amp(true);
  if (!codec.start(BUFS, LEN, false)) { jingle.amp(false); portGive(); m.failedAt = millis() | 1; return false; }
  m.holding = s_busy = true;
  s_direct = findRing(m);
  if (!s_direct) {
    m.wide = 1;
    for (auto& o : m.out) o = nullptr;
  }
  // However the pieces get there: start() leaves the codec muted and at nothing. Set only on the
  // fallback, every game on a real pager played into silence (the simulator takes the fallback).
  codec.setVolumePercent(60); codec.setMute(false);   // 60 = no boost: the volume setting is in the samples
  startQueue(m, millis());
  if (s_direct) { m.played = position(0); m.head = m.played + AHEAD; }
  m.idleAt = millis();
  s_stats.direct = s_direct;
  return true;
}
void leave(Mixer& m) {
  if (!m.holding) return;
  codec.stop();
  jingle.amp(false);
  m.holding = s_busy = false;
  portGive();
}
void run(Mixer& m) {
  const bool may = s_may && !jingle.playing() && !(m.resting && !sounding(m) && millis() - m.idleAt > 2000);
  if (!may) {
    if (m.holding) {
      if (s_direct) { m.played += (position(m.played % BUFS) - (int)(m.played % BUFS) + BUFS) % BUFS; hush(m); vTaskDelay(pdMS_TO_TICKS(28)); }
      leave(m);
    }
    if (!s_may || jingle.playing()) forgetOnce(m);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
    if (m.asked != m.taken || !m.resting) m.idleAt = millis();
    return;
  }
  if (!m.holding) {
    if ((m.failedAt && sinceNoted(millis(), m.failedAt) < 5000) || !take(m)) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20)); forgetOnce(m); return; }
  }
  const uint32_t t0 = micros();
  if (s_direct) feed(m, position(m.played % BUFS), millis());
  else {                                                 // a piece at a time; the driver holds it here until there is room
    int16_t piece[LEN];
    m.played = m.head; m.fedAt = millis();
    const uint32_t b = m.head;
    // Room for exactly one: the loop in feed() stops there.
    m.out[b % BUFS] = piece; m.out[(b + 1) % BUFS] = piece;
    takeAsks(m, true);
    float* x = m.bus[b % BUFS];
    memcpy(x, m.tail, sizeof(m.tail)); memset(m.tail, 0, sizeof(m.tail));
    const float to = constrain(m.bedVol + (m.resting ? -1.0f : 1.0f) * LEN / (RATE * 0.25f), 0.0f, 1.0f);
    for (int i = 0; i < VOICES; i++) if (m.v[i].kind != FREE) add(m, i, x, to);
    m.bedVol = to;
    m.gain = s_vol / 100.0f * (s_vol / 100.0f);
    fit(m, b);
    m.head = b + 1;
    codec.write(piece, LEN);
  }
  const uint32_t us = micros() - t0;
  if (us > m.mixUs) m.mixUs = us;
  if (sounding(m)) m.idleAt = millis();
  if (s_direct) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(12));
}
#endif

void task(void* arg) {
  Mixer* m = (Mixer*)arg;
  while (!m->quit) {
    run(*m);
    s_stats.mixUs = m->mixUs; s_stats.lateMs = m->lateMs; s_stats.holes = m->holes;
  }
#if !INW_M9
  if (m->holding && s_direct) { hush(*m); vTaskDelay(pdMS_TO_TICKS(28)); }
#endif
  leave(*m);
  free(m);
  crashnote::ending();
  vTaskDelete(nullptr);
}
#endif

}  // namespace

// ---- what the games call ----------------------------------------------------------------------
bool speaker() { return SPEAKER; }

bool can() { return s_may && s_m; }

void tick() {
#ifndef INW_SIM
  if (!s_port) s_port = xSemaphoreCreateMutex();
#endif
  s_vol = min<uint8_t>(ui_settings.volume, 100);
  s_may = s_m && ui_settings.volume && app::soundAllowed() && !ui_settings.gamesQuiet && !dimmer.asleep();
  // Another page over the game: it rests too, though nobody told it.
  if (s_m) {
    const bool still = s_rest || !nav.top() || !nav.top()->isGame();
    if (s_m->resting != still) { s_m->resting = still; if (!still) s_m->idleAt = millis(); }
  }
}

void open() {
  if (s_open++ || s_m) return;                           // (one game may open before the last is gone)
  s_rest = false;
  Mixer* m = make();
  if (!m) return;
#ifndef INW_SIM
  // Core 0, above the frame sender (it only waits for the SPI) and far below Wi-Fi and Bluetooth.
  s_task = nullptr;
  if (xTaskCreatePinnedToCore(task, "gamesound", SPEAKER ? 3072 : 2560, m, 4, &s_task, 0) != pdPASS) { s_task = nullptr; free(m); return; }
#endif
  s_m = m;
  tick();
}
void close() {
  Mixer* m = s_m;
  if (s_open > 0 && --s_open) return;
  if (!m) return;
  s_m = nullptr; s_may = false;
#ifndef INW_SIM
  m->quit = true;                                        // the task puts it all away itself
  if (s_task) xTaskNotifyGive(s_task);
  s_task = nullptr;
#else
  free(m);
#endif
}

int synth(const Patch& p, uint8_t vol, float pitch) {
  if (!s_m || !p.n) return -1;
  tick();
  if (!s_may && !p.bed) return -1;
  if (!SPEAKER && p.buzz.f0 && !p.buzz.ms) return -1;
  if (!SPEAKER && !p.buzz.f0) {                          // nothing in it but noise
    bool any = false;
    for (int i = 0; i < p.n; i++) any |= p.l[i].wave != NOISE;
    if (!any) return -1;
  }
  Ask* a;
  if (!ask(a)) return -1;
  const uint32_t r = rnd32(s_dice);
  a->what = START; a->h = ++s_handle; a->clip = a->loop = false; a->p = p; a->to = vol / 255.0f; a->seed = r;
  a->pitch = pitch * (1 + (int)(r % 201 - 100) * p.vary / 10000.0f);
  if (p.vary) a->to *= 1 - (r >> 20) % 16 / 100.0f;
  if (a->p.n > 6) a->p.n = 6;
  const int h = a->h;
  asked();
  return h;
}
static int clip(const Clip& c, uint8_t vol, int8_t pan, bool again) {
  if (!SPEAKER || !s_m || !c.data || !c.bytes || !c.hz) return -1;
  tick();
  if (!s_may && !again) return -1;
  Ask* a;
  if (!ask(a)) return -1;
  a->what = START; a->h = ++s_handle; a->clip = true; a->loop = again; a->c = c; a->pitch = 1; a->seed = rnd32(s_dice);
  a->to = vol / 255.0f * (1 - 0.35f * abs(pan) / 128);   // one speaker: what is off to a side is a little softer
  const int h = a->h;
  asked();
  return h;
}
int play(const Clip& c, uint8_t vol, int8_t pan) { return clip(c, vol, pan, false); }
int loop(const Clip& c, uint8_t vol) { return clip(c, vol, 0, true); }

static void change(What w, int h, float to, uint16_t ms) {
  Ask* a;
  if (h <= 0 || !playing(h) || !ask(a)) return;
  a->what = w; a->h = h; a->to = to; a->ms = ms;
  asked();
}
void volume(int h, uint8_t vol, uint16_t ms) { change(LOUD, h, vol / 255.0f, ms); }
void stop(int h, uint16_t fadeMs) { change(STOP, h, 0, fadeMs); }
bool playing(int h) {
  Mixer* m = s_m;
  if (!m || h <= 0) return false;
  for (int i = 0; i < VOICES; i++) if (m->live[i] == h) return true;
  return h > m->lastTaken && h <= s_handle;
}
void rest(bool on) { s_rest = on; tick(); }
bool busy() { return s_busy; }

#ifndef INW_SIM
bool portTake(uint32_t ms) {
  return !s_port || xSemaphoreTake(s_port, pdMS_TO_TICKS(ms)) == pdTRUE;
}
void portGive() { if (s_port) xSemaphoreGive(s_port); }
#else
bool portTake(uint32_t) { return true; }
void portGive() {}
#endif

Stats stats() {
  Stats s = s_stats;
  s.voices = 0; s.ring = BUFS * LEN * 1000 / RATE;
  if (const Mixer* m = s_m) for (int h : m->live) s.voices += h != 0;
  return s;
}

#ifdef INW_SIM
// The speaker, played by the simulator: it goes round the queue at its own pace whether the
// mixer has been there or not, and the mixer comes by every 10 ms or when it is asked.
int simAsked() { return s_handle; }
int simVoices() { int n = 0; if (s_m) for (const Voice& v : s_m->v) n += v.kind != FREE; return n; }
void simFeed(int16_t* o, int n, uint32_t stallMs) {
  static double ms = 0;
  tick();
  Mixer* m = s_m;
  if (!m) { memset(o, 0, 2 * n); return; }
  int stall = (int)(stallMs * RATE / 1000);
  if (!SPEAKER) {
    for (int i = 0; i < n; i++) {
      if (m->used++ % (RATE / 100) == 0) {
        Tone t = {0, 0};
        if (!s_may) forgetOnce(*m); else { takeAsks(*m, true); t = tone(*m, 10); }
#if INW_M9
        m->tone = t.hz; m->duty = (int)(512 * s_vol / 100.0f * s_vol / 100.0f * t.loud);
        if (t.hz && m->duty < 6) m->duty = 6;
#endif
      }
#if INW_M9
      if (!m->tone) { o[i] = 0; continue; }
      if ((m->sqPhase += (float)m->tone / RATE) >= 1) m->sqPhase -= 1;
      o[i] = m->sqPhase < m->duty / 1024.0f ? 12000 : -12000 * m->duty / (1024 - m->duty);
#endif
    }
    return;
  }
  for (int i = 0; i < BUFS; i++) m->out[i] = m->queue[i];
  for (int i = 0; i < n; i++) {
    if (m->used == 0) {                                  // a new piece begins
      const bool due = m->sinceFeed >= 3 || m->asked != m->taken || !m->holding || !s_may;        // 12 ms
      if (stall > 0) stall -= LEN;
      else if (due) {
        ms += m->sinceFeed * LEN * 1000.0 / RATE;
        if (!s_may) { if (m->holding) { m->played += (m->pos - (int)(m->played % BUFS) + BUFS) % BUFS; hush(*m); m->holding = false; m->idleAt = 0; } else if (++m->idleAt >= 7) memset(m->queue, 0, sizeof(m->queue)); forgetOnce(*m); }      // (the board's stops after 28 ms)
        else {
          if (!m->holding) { memset(m->queue, 0, sizeof(m->queue)); startQueue(*m, (uint32_t)ms); m->pos = 0; m->holding = true; }
          feed(*m, m->pos, (uint32_t)ms);
        }
        m->sinceFeed = 0;
        if (m->holes) s_stats.holes = m->holes;
        s_stats.lateMs = m->lateMs;
      }
      m->sinceFeed++;
    }
    o[i] = m->queue[m->pos][m->used];
    if (++m->used == LEN) { m->used = 0; m->pos = (m->pos + 1) % BUFS; }
  }
}
#endif

}  // namespace gsnd
