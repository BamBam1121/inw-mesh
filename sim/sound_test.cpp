// What the games sound like (src/gamesound.cpp, src/gamepatches.h), without ears:
//   sim/run_on_laptop.sh [--tdeck] sound      then python sim/sound.py [--tdeck]: pictures of all of it
// The mixer's own code, its queue played by a speaker that never waits (gsnd::simFeed). On the
// M9 it is the buzzer's square wave that is written.
#include <stdio.h>
#include <math.h>
#include <time.h>
#include <string>
#include <functional>
#include <vector>
#include "app.h"
#include "settings.h"
#include "backlight.h"
#include "gamesound.h"
#include "gamepatches.h"
#include "sim.h"

typedef std::vector<int16_t> Wave16;
static const int RATE = 16000;
static std::string s_dir;
static clock_t s_from;
static bool tooLate() { return clock() - s_from > 120 * CLOCKS_PER_SEC; }

void writeWav(const char* name, const Wave16& w) {
  FILE* f = fopen((s_dir + "/" + name + ".wav").c_str(), "wb");
  if (!f) return;
  const uint32_t n = w.size() * 2, all = n + 36, rate = RATE, bps = RATE * 2, sixteen = 16;
  const uint16_t one = 1, two = 2, bits = 16;
  fwrite("RIFF", 1, 4, f); fwrite(&all, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&sixteen, 4, 1, f);
  fwrite(&one, 2, 1, f); fwrite(&one, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&bps, 4, 1, f); fwrite(&two, 2, 1, f); fwrite(&bits, 2, 1, f);
  fwrite("data", 1, 4, f); fwrite(&n, 4, 1, f); fwrite(w.data(), 2, w.size(), f);
  fclose(f);
}
static Wave16 hear(int ms, uint32_t stall = 0) { Wave16 w(ms * RATE / 1000); gsnd::simFeed(w.data(), w.size(), stall); return w; }
static void more(Wave16& w, const Wave16& x) { w.insert(w.end(), x.begin(), x.end()); }
static int peak(const Wave16& w) { int p = 0; for (int v : w) p = max(p, abs(v)); return p; }
static float rms(const Wave16& w, size_t a = 0, size_t b = (size_t)-1) { b = min(b, w.size()); double s = 0; for (size_t i = a; i < b; i++) s += (double)w[i] * w[i]; return b > a ? sqrt(s / (b - a)) : 0; }
static float dB(float v) { return v < 0.5f ? -99 : 20 * log10f(v / 32768); }
// A click: a jump that nothing around it explains. The second difference against the usual one nearby.
static int clicks(const Wave16& w, int* where = nullptr) {
  int n = 0;
  for (size_t i = 200; i + 200 < w.size(); i++) {
    const float d = abs(w[i] - 2 * w[i - 1] + w[i - 2]);
    if (d < 1200) continue;
    float near = 0;
    for (int k = 4; k < 120; k++) near = max(near, max((float)abs(w[i - k] - 2 * w[i - k - 1] + w[i - k - 2]), (float)abs(w[i + k] - 2 * w[i + k - 1] + w[i + k - 2])));
    if (d > 6 * near + 1200) { n++; if (where) *where = i; i += 50; }
  }
  return n;
}

struct Named { const char* name; const gsnd::Patch* p; };
#define S(x) {#x, &snd::x}
static const Named ALL[] = {
  S(OVER), S(BEST), S(ON), S(RUN_STEP), S(RUN_JUMP), S(RUN_LAND), S(RUN_OUCH), S(RUN_FAR), S(EAT), S(TURN), S(SLIDE), S(JOIN), S(TILE), S(TICK), S(LIFT), S(PLACE), S(BACK), S(NOROOM),
  S(CLEAR), S(CLEAR2), S(ALLCLEAR), S(SCRAPE), S(TWIST), S(THUD), S(DROPPED), S(CRUMBLE), S(LEVEL), S(GRASS), S(CRUNCH), S(STONE), S(BOARDS), S(WIND), S(COLDWIND), S(DEEP), S(DRIP), S(OWL),
  S(CRICKET), S(CRACKLE), S(THROW), S(CONELANDS), S(BONK), S(EMPTY), S(CONES), S(ONECONE), S(BERRY), S(KEYS), S(SNAPSHOT), S(GATE), S(UNLOCK), S(LOCKED), S(SHUTTER), S(PHONE), S(FROMABOVE),
  S(AIMING), S(HURT), S(HUG), S(DRONE), S(DRONEDOWN), S(SNUFFLE), S(SNORE), S(TOBED), S(EEK), S(DONE)};
#undef S

// IMA ADPCM, as a tool that makes clips would write it.
static std::vector<uint8_t> packed(const std::vector<float>& x) {
  static const int16_t STEP[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
  static const int8_t IDX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
  std::vector<uint8_t> o((x.size() + 1) / 2);
  int pred = 0, idx = 0;
  for (size_t i = 0; i < x.size(); i++) {
    int d = (int)(x[i] * 32767) - pred, step = STEP[idx], code = 0;
    if (d < 0) { code = 8; d = -d; }
    int diff = step >> 3;
    if (d >= step) { code |= 4; d -= step; diff += step; }
    if (d >= step >> 1) { code |= 2; d -= step >> 1; diff += step >> 1; }
    if (d >= step >> 2) { code |= 1; diff += step >> 2; }
    pred = constrain(pred + (code & 8 ? -diff : diff), -32768, 32767);
    idx = constrain(idx + IDX[code & 7], 0, 88);
    o[i / 2] |= code << (i & 1 ? 4 : 0);
  }
  return o;
}

struct Nothing : View { void draw(Canvas&) override {} bool isGame() override { return true; } };

int gameSounds(void (*shot)(const char*), std::function<std::vector<int16_t>(int)> hear, std::function<void(const char*, const std::vector<int16_t>&)> keepIt);      // games_demo.cpp

int soundTest(const char* dir, void (*shot)(const char*)) {
  s_dir = dir; s_from = clock();
  int bad = 0;
  auto ok = [&](bool c, const char* w) { printf("%s  %s\n", c ? "pass" : "FAIL", w); fflush(stdout); bad += !c; };
  ui_settings.sound = true; ui_settings.volume = 60; ui_settings.dnd = false; ui_settings.gamesQuiet = false;
  dimmer.wake();
  nav.push(new Nothing()); nav.cancelTransition();

  printf("-- closed, open, closed\n");
  ok(gsnd::synth(snd::BONK) == -1 && !gsnd::can(), "nothing before a game is open");
  gsnd::open();
  ok(gsnd::can(), "open: a sound can be heard");
  ok(gsnd::speaker() == !BOARD_KEYS_ONLY, gsnd::speaker() ? "it says it is a speaker" : "it says it is a buzzer");

  printf("-- every sound\n");
  // Loud (volume 100) and each three times, since they vary.
  ui_settings.volume = 100;
  int most = 0, silent = 0, stuck = 0, clicky = 0, quietWrong = 0; float loudest = -99, softest = 0;
  Wave16 row;
  for (const Named& s : ALL) {
    Wave16 w;
    int gone = 0, len = 0;
    const int times = s.p->bed ? 1 : 3;
    bool started = false;
    for (int k = 0; k < times; k++) {
      const int h = gsnd::synth(*s.p);
      started |= h > 0;
      if (h < 0) break;
      Wave16 x;
      if (s.p->bed) { x = hear(6000); if (!gsnd::playing(h)) stuck++; gsnd::stop(h, 300); more(x, hear(700)); }
      else x = hear(1900);
      gone += !gsnd::playing(h);
      if (!k) for (len = x.size(); len && abs(x[len - 1]) < 20; len--) {}
      more(w, x);
    }
    if (!started) {                                        // on a buzzer some are not to be heard, and it says so
      const bool meant = !gsnd::speaker() && ((s.p->buzz.f0 && !s.p->buzz.ms));
      if (!meant) { quietWrong++; printf("      %s can't be heard at all\n", s.name); }
      continue;
    }
    if (!gsnd::speaker() && s.p->buzz.f0 && !s.p->buzz.ms) { quietWrong++; printf("      %s should have kept quiet\n", s.name); }
    if (gone != times) { stuck++; printf("      %s never ends\n", s.name); }
    const int p = peak(w), at = 0; int where = at;
    const float r = rms(w, 0, s.p->bed ? (size_t)-1 : max(len, 1));
    if (p < 60) { silent++; printf("      %s is silent\n", s.name); }
    most = max(most, p);
    if (gsnd::speaker()) if (const int c = clicks(w, &where)) { clicky++; printf("      %s: %d clicks, the last at %.1f ms\n", s.name, c, where * 1000.0f / RATE); }
    printf("      %-10s %5d ms  peak %5.1f dB  loudness %5.1f dB\n", s.name, s.p->bed ? -1 : len * 1000 / RATE, dB(p), dB(r));
    loudest = max(loudest, dB(r)); softest = min(softest, dB(r));
    writeWav(s.name, w);
    if (!s.p->bed) w.resize(min<size_t>(w.size(), len + RATE / 5));
    else w.resize(RATE * 3);
    more(row, w);
    if (tooLate()) break;
  }
  writeWav("_all", row);
  ok(!silent && !quietWrong, "each is heard, or keeps quiet on purpose");
  ok(!stuck, "each ends, the beds when they are told to");
  ok(!clicky, "no clicks");
  ok(most < 31500, "none comes near the edge");
  ok(gsnd::simVoices() == 0, "no voice is left over");

  printf("-- too many at once\n");
  {
    Wave16 w;
    int left = 0;
    for (int i = 0; i < 60; i++) { const gsnd::Patch* p = ALL[(i * 7) % (sizeof(ALL) / sizeof(ALL[0]))].p; gsnd::synth(p->bed ? snd::BONK : *p); more(w, hear(20)); left = max(left, gsnd::simVoices()); }
    more(w, hear(3000));
    writeWav("_crowd", w);
    int where = 0; const int c = gsnd::speaker() ? clicks(w, &where) : 0;
    printf("      up to %d voices, peak %.1f dB, %d clicks (%.1f ms)\n", left, dB(peak(w)), c, where / 16.0f);
    ok(left <= 10 && !c && peak(w) < 31500 && gsnd::simVoices() == 0, "sixty in a second: rounded off, no clicks, all gone afterwards");
  }

  static const gsnd::Patch HUM = {1, 9, 0, true, {0, 0, 0}, {{gsnd::SINE, 120, 0, 20, gsnd::FOREVER, 0, 440}}};
  static const gsnd::Patch BEEP = {1, 9, 0, false, {0, 0, 0}, {{gsnd::SINE, 200, 0, 2, 100, 10, 1000}}};
  printf("-- how soon, and what a held-up mixer does\n");
  {
    int worst = 0;
    for (int i = 0; i < 200; i++) {
      hear(37 + i % 23);
      gsnd::synth(BEEP);
      const Wave16 w = hear(160);
      int k = 0; while (k < (int)w.size() && abs(w[k]) < 30) k++;
      worst = max(worst, k);
      hear(100);
    }
    printf("      from asked to heard: %.1f ms at the most\n", worst * 1000.0f / RATE);
    ok(worst < 30 * RATE / 1000, "a sound begins within 30 ms, with a full queue before it");
    if (gsnd::speaker()) {
      const int h = gsnd::synth(HUM);
      hear(500);
      for (int hold : {45, 60, 80}) {
        Wave16 w = hear(200); more(w, hear(300, hold)); more(w, hear(200));
        int gaps = 0, run = 0; for (int v : w) { run = abs(v) < 8 ? run + 1 : 0; gaps += run == 40; }
        int at = 0; const int c = clicks(w, &at); printf("      held up for %d ms: %d gaps, %d clicks (%d: %d %d %d %d)\n", hold, gaps, c, at, w[at - 2], w[at - 1], w[at], w[at + 1]);
        ok(!gaps && !clicks(w), "a tone goes on without a hole");
      }
      Wave16 w = hear(100); more(w, hear(400, 200)); more(w, hear(400));
      ok(peak(hear(100)) > 1000 && rms(w, w.size() - 3200) > 1000, "held up for 200 ms it finds its place again");
      gsnd::stop(h, 100); hear(400);
    }
  }

  printf("-- handles\n");
  {
    const int h = gsnd::synth(HUM);
    ok(h > 0 && gsnd::playing(h), "it plays from the moment it was asked for");
    hear(300);
    const float was = rms(hear(200));
    gsnd::volume(h, 60, 200); hear(400);
    const float now = rms(hear(200));
    printf("      from %.0f to %.0f\n", was, now);
    ok(!gsnd::speaker() || (now < was * 0.35f && now > was * 0.15f), "volume(): a quarter is a quarter");
    gsnd::stop(h, 100); hear(300);
    ok(!gsnd::playing(h) && peak(hear(200)) == 0, "stop(): gone");
    ok(!gsnd::playing(-1) && !gsnd::playing(0) && !gsnd::playing(h + 100), "no handle, nothing playing");
    int full = 0; for (int i = 0; i < 40; i++) full += gsnd::synth(BEEP) < 0;
    ok(full > 0, "asked for forty before the mixer comes by: it says no, and nothing breaks");
    hear(600);
    ok(gsnd::simVoices() == 0, "and they are all gone after it");
  }

  printf("-- keeping quiet\n");
  {
    const int h = gsnd::synth(HUM);
    hear(400);
    auto quiet = [&](const char* what, bool* flag, bool to) {
      gsnd::synth(BEEP); hear(20);
      const bool was = *flag; *flag = to;
      Wave16 w = hear(40), x = hear(500);
      ok(peak(x) == 0, what);
      if (gsnd::speaker()) ok(!clicks(w), "  and it fades, without a click");
      ok(gsnd::synth(BEEP) == -1 && !gsnd::can() && gsnd::playing(h), "  what is asked for meanwhile is not made up for; the bed waits");
      *flag = was;
      hear(500);
      ok(peak(hear(200)) > 300, "  and it comes back");
    };
    quiet("the games' own switch: nothing at all", &ui_settings.gamesQuiet, true);
    quiet("do not disturb", &ui_settings.dnd, true);
    quiet("sounds off", &ui_settings.sound, false);
    const uint8_t v = ui_settings.volume; ui_settings.volume = 0; hear(40);
    ok(peak(hear(300)) == 0, "volume 0"); ui_settings.volume = v; hear(400);
    dimmer.sleepNow(); hear(40);
    ok(peak(hear(500)) == 0 && gsnd::synth(BEEP) == -1, "the screen dark");
    dimmer.wake(); hear(400);
    ok(peak(hear(200)) > 300, "lit again: it goes on");
    gsnd::rest(true); hear(600);
    ok(peak(hear(300)) == 0 && gsnd::playing(h), "paused: the bed is still, and not forgotten");
    gsnd::synth(BEEP); ok(peak(hear(150)) > 300, "but a beep is heard");
    gsnd::rest(false); hear(500);
    ok(peak(hear(200)) > 300, "and on again");
    struct Page : View { void draw(Canvas&) override {} };
    nav.push(new Page()); nav.cancelTransition(); hear(600);
    ok(peak(hear(300)) == 0 && gsnd::playing(h), "another page over the game: still too");
    nav.pop(); nav.cancelTransition(); hear(500);
    ok(peak(hear(200)) > 300, "back in the game");
    gsnd::stop(h); hear(200);
  }

  if (gsnd::speaker()) {
    printf("-- clips\n");
    std::vector<float> x;
    for (int i = 0; i < 11025; i++) x.push_back(0.5f * sinf(i * 6.28319f * 300 / 11025) * min(1.0f, i / 200.0f));
    const std::vector<uint8_t> a = packed(x);
    std::vector<uint8_t> b; for (float v : x) b.push_back((uint8_t)lroundf(128 + v * 127));
    const Clip ima = {a.data(), (uint32_t)a.size(), 11025, gsnd::IMA}, pcm = {b.data(), (uint32_t)b.size(), 11025, gsnd::PCM8};
    for (const Clip* c : {&ima, &pcm}) {
      const int h = gsnd::play(*c);
      Wave16 w = hear(1300);
      int len = w.size(); while (len && abs(w[len - 1]) < 20) len--;
      int ups = 0; for (int i = 4000; i < 12000; i++) ups += w[i - 1] < 0 && w[i] >= 0;
      printf("      %s: %d ms, %d Hz, peak %.1f dB\n", c == &ima ? "ADPCM" : "8 bits", len / 16, ups * 2, dB(peak(w)));
      ok(!gsnd::playing(h) && abs(len / 16 - 1000) < 20 && abs(ups * 2 - 300) < 5 && !clicks(w), "a clip: as long and as high as it was, and it ends");
      writeWav(c == &ima ? "_clip_ima" : "_clip_pcm8", w);
    }
    const int h = gsnd::loop(ima, 200);
    Wave16 w = hear(5000);
    float low = 1e9f; for (size_t i = 1600; i + 1600 < w.size(); i += 800) low = min(low, rms(w, i, i + 800));
    printf("      round and round: the softest twentieth of a second %.0f of %.0f\n", low, rms(w));
    ok(gsnd::playing(h) && !clicks(w) && low > rms(w) * 0.3f, "a loop has no seam");
    writeWav("_clip_loop", w);
    gsnd::stop(h, 50); hear(300);
    ok(!gsnd::playing(h), "until it is stopped");
  } else ok(gsnd::play(Clip{(const uint8_t*)"abcd", 4, 8000, gsnd::PCM8}) == -1, "a buzzer plays no clips, and says so");

  gsnd::close();
  bad += gameSounds(shot, [](int ms) { return hear(ms); }, [&](const char* n, const Wave16& w) {
    writeWav(n, w);
    int where = 0; const int c = gsnd::speaker() ? clicks(w, &where) : 0;
    if (c) printf("      %d clicks, the last at %.1f ms\n", c, where / 16.0f);
    ok(!c, "no clicks in it");
  });
  ok(!gsnd::can() && peak(hear(300)) == 0 && gsnd::synth(BEEP) == -1, "closed: nothing");
  gsnd::open(); gsnd::open(); gsnd::close();
  ok(gsnd::can(), "one game opening before the last has gone keeps its sound"); gsnd::close();
  ui_settings.volume = 60;
  nav.pop(); nav.cancelTransition();
  printf("%s\n", tooLate() ? "FAIL  it took too long" : bad ? "SOME FAILED" : "ALL PASS");
  return bad || tooLate();
}
