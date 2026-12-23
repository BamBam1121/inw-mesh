// The games' sounds: up to ten at once, mixed by a task of its own on the core that doesn't
// draw. They are worked out as they play (Patch) or read from flash (Clip). Everything here is
// taken when a game opens and given back when it closes, and nothing waits for the speaker.
//
//   gsnd::open();                                   // the game's constructor
//   gsnd::synth(STEP);                              // a sound, once
//   int wind = gsnd::synth(WIND, 120);              // a patch with `bed` goes on until stop()
//   gsnd::volume(wind, 60, 500);                    // softer, over half a second
//   gsnd::close();                                  // the destructor
//
// Heard only when the device may make sounds at all (sounds on, no silent mode or quiet hours,
// a volume), with the games' own switch on (ui_settings.gamesQuiet) and the screen lit. An alert
// or a tune (audio_jingle.h) takes the speaker and gives it back. Beds go on by themselves
// afterwards; what was only to be heard once is not made up for: synth() and play() answer -1.
//
// The M9 has a buzzer: of all that is playing the loudest tone is sounded, noise is left out
// and clips can't be played. A patch can name the tone it wants there instead (Patch::buzz).
#pragma once
#include <Arduino.h>

// A recording in flash, mono. kind IMA: IMA ADPCM without any headers, the low half of a byte
// first, starting from sample 0 and step index 0. kind PCM8: 8 bits, unsigned, 128 is silence.
struct Clip { const uint8_t* data; uint32_t bytes; uint16_t hz; uint8_t kind; };

namespace gsnd {

using ::Clip;
enum ClipKind : uint8_t { IMA = 0, PCM8 = 1 };
enum Wave : uint8_t { SINE = 0, TRI, SQUARE, SAW, NOISE };
constexpr uint16_t FOREVER = 0xFFFF;

// One part of a sound. The pitch goes from f0 to f1 over the whole of it (f1 0: stays).
struct Layer {
  uint8_t  wave;
  uint8_t  level;                 // how loud, 255 the most; two or three parts at 120 are a good sound
  uint16_t at;                    // ms after the start
  uint16_t attack, hold, decay;   // ms: up, there, and ringing out. hold FOREVER: in a bed
  uint16_t f0, f1;                // Hz; for NOISE the middle of what is heard of it
  uint8_t  q;                     // NOISE: 0 everything below f0, 1 a wide band .. 40 a whistle
  uint16_t cut;                   // the others: duller, nothing much above so many Hz (0: as it is)
  uint8_t  wob, depth;            // the loudness swells wob tenths of a time a second, by depth (255: down to nothing)
  uint8_t  drift;                 // wanders by itself, pitch and loudness: wind
  uint8_t  reps;                  // so many times over, one every `every` ms (in a bed 0 with an `every`: for ever)
  uint16_t every;
};
struct Buzz { uint16_t f0, f1, ms; };         // f0 0: the mixer finds the tone; ms 0 with an f0: nothing on a buzzer

struct Patch {
  uint8_t n;                      // how many parts
  uint8_t rank;                   // when there are too many, the lowest rank goes first
  uint8_t vary;                   // each time a little different: pitch, in percent either way
  bool    bed;                    // goes on until stop(), and keeps quiet while the game rests
  Buzz    buzz;
  Layer   l[6];
};

void open();
void close();
int  play(const Clip& c, uint8_t vol = 255, int8_t pan = 0);    // a clip once. -1: nothing could play
int  loop(const Clip& c, uint8_t vol = 255);                    // on and on; its end is blended into its start
void volume(int h, uint8_t vol, uint16_t ms = 0);
void stop(int h, uint16_t fadeMs = 0);
bool playing(int h);                                            // a bed that can't be heard just now counts
int  synth(const Patch& p, uint8_t vol = 255, float pitch = 1); // p is copied: it may be put together on the spot
bool speaker();                                                 // false: a buzzer, one square tone at a time

void rest(bool on);               // the game is paused: beds fade away until it goes on
bool can();                       // would a sound be heard now?
void tick();                      // main.cpp, every pass: may it be heard, is the screen lit, is a tune playing?
bool busy();                      // it has the speaker (no light sleep then)

// The speaker is one: whoever plays has it. The tunes' task waits for it, never the loop.
bool portTake(uint32_t ms);
void portGive();

// For the test builds: how it is doing.
struct Stats { uint32_t mixUs, lateMs, holes; int voices, ring; bool direct; };
Stats stats();

#ifdef INW_SIM
void simFeed(int16_t* out, int n, uint32_t stallMs = 0);        // the next n samples the speaker would play; the mixer is held up for stallMs first
int  simVoices();
int  simAsked();                                                // how many sounds were asked for and taken on
#endif

}  // namespace gsnd
