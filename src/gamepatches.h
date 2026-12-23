// What the games sound like (gamesound.h plays it): every sound is a few tones and some noise,
// worked out as it plays. Short and soft, as most of them are heard hundreds of times, and
// `vary` keeps two in a row from being quite alike. The last braces but one are what the M9's
// buzzer does instead: {from Hz, to Hz, ms}, NOTHING where it had better keep quiet.
//
// A line of a sound: wave, level, at, attack, hold, decay (all ms), from Hz, to Hz, how narrow a
// band (noise), cut (tones), swells in ten seconds, how deep, drift, times over, every so many ms.
#pragma once
#include "gamesound.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"      // what a sound doesn't need is left off its line

namespace {
namespace snd {
using namespace gsnd;

constexpr Buzz NOTHING = {1, 0, 0}, ASIS = {0, 0, 0};       // ASIS: the mixer finds the tone

// ---- every game ------------------------------------------------------------------------------
const Patch OVER = {3, 9, 0, false, ASIS, {
  {TRI, 105, 0, 6, 60, 190, 440, 415, 0, 2600}, {TRI, 105, 190, 6, 60, 220, 349, 330, 0, 2400}, {TRI, 120, 400, 8, 120, 520, 262, 247, 0, 2000}}};
const Patch BEST = {5, 9, 0, false, ASIS, {                 // in place of OVER: that was the best so far
  {TRI, 95, 0, 4, 40, 170, 523, 0, 0, 4000}, {TRI, 95, 110, 4, 40, 170, 659, 0, 0, 4000}, {TRI, 95, 220, 4, 40, 170, 784, 0, 0, 4000},
  {TRI, 110, 340, 4, 120, 620, 1047, 0, 0, 5000}, {SINE, 45, 340, 6, 120, 700, 1568}}};
const Patch ON = {2, 6, 0, false, ASIS, {{SINE, 90, 0, 3, 20, 90, 587}, {SINE, 90, 80, 3, 20, 150, 880}}};      // the sounds have just been switched on

// ---- Sasquatch Run -----------------------------------------------------------------------------
const Patch RUN_STEP = {2, 1, 9, false, NOTHING, {{NOISE, 69, 0, 3, 0, 42, 620, 380, 0}, {NOISE, 24, 6, 4, 0, 30, 2600, 0, 1}}};
const Patch RUN_JUMP = {2, 5, 4, false, {420, 760, 70}, {{SINE, 105, 0, 8, 10, 170, 290, 640}, {NOISE, 34, 0, 20, 10, 120, 900, 1900, 2}}};
const Patch RUN_LAND = {2, 4, 6, false, NOTHING, {{NOISE, 100, 0, 2, 0, 75, 520, 260, 0}, {SINE, 90, 0, 2, 0, 90, 190, 95}}};
const Patch RUN_OUCH = {4, 8, 3, false, {500, 190, 220}, {
  {SINE, 130, 0, 2, 0, 130, 540, 480}, {SINE, 70, 0, 2, 0, 80, 1130}, {NOISE, 110, 0, 2, 10, 170, 800, 300, 0}, {SINE, 110, 10, 3, 0, 200, 210, 90}}};      // a log, hollow
const Patch RUN_FAR = {2, 4, 0, false, {1047, 1319, 90}, {{SINE, 47, 0, 4, 10, 190, 1047}, {SINE, 47, 80, 4, 10, 260, 1319}}};                             // every hundred

// ---- Snake ---------------------------------------------------------------------------------------
const Patch EAT = {3, 5, 3, false, {660, 990, 70}, {{TRI, 95, 0, 3, 8, 70, 494, 587, 0, 3500}, {TRI, 105, 55, 3, 10, 130, 740, 784, 0, 4500}, {NOISE, 34, 0, 2, 0, 26, 1800, 0, 1}}};
const Patch TURN = {1, 1, 8, false, NOTHING, {{NOISE, 41, 0, 2, 0, 22, 1500, 900, 2}}};

// ---- 2048 ----------------------------------------------------------------------------------------
const Patch SLIDE = {2, 2, 7, false, NOTHING, {{NOISE, 63, 0, 30, 10, 110, 700, 1500, 1}, {NOISE, 60, 95, 2, 0, 35, 900, 0, 1}}};       // wood over wood, and there
const Patch JOIN = {3, 5, 0, false, {523, 0, 45}, {{SINE, 105, 95, 3, 6, 210, 262}, {SINE, 42, 95, 3, 0, 120, 786}, {SINE, 22, 95, 2, 0, 50, 1415}}};       // the bar of a marimba: pitch by what it became
const Patch TILE = {4, 8, 0, false, ASIS, {                 // a tile that was never there before, from 128 on
  {SINE, 80, 100, 4, 20, 200, 659}, {SINE, 80, 200, 4, 20, 200, 784}, {SINE, 95, 300, 4, 40, 420, 1047}, {SINE, 30, 300, 4, 40, 320, 2094}}};

// ---- Squatch Blocks: everything is of wood -------------------------------------------------------
const Patch TICK = {1, 1, 6, false, NOTHING, {{SINE, 42, 0, 2, 0, 28, 880, 760}}};
const Patch LIFT = {2, 3, 5, false, NOTHING, {{SINE, 60, 0, 3, 4, 60, 420, 620}, {NOISE, 26, 0, 3, 0, 40, 1500, 2200, 1}}};
const Patch PLACE = {4, 5, 6, false, {330, 260, 28}, {{SINE, 120, 0, 2, 0, 95, 392, 370}, {SINE, 62, 0, 2, 0, 55, 830, 800}, {NOISE, 80, 0, 2, 0, 24, 1100, 700, 0}, {SINE, 60, 0, 2, 0, 70, 180, 120}}};
const Patch BACK = {2, 3, 5, false, NOTHING, {{SINE, 60, 0, 4, 4, 90, 520, 330}, {NOISE, 22, 0, 10, 0, 80, 1600, 800, 1}}};
const Patch NOROOM = {1, 4, 2, false, {220, 0, 60}, {{TRI, 90, 0, 3, 16, 46, 196, 185, 0, 1600, 0, 0, 0, 2, 90}}};
const Patch CLEAR = {6, 7, 1, false, ASIS, {                // the pitch goes up with the streak
  {SINE, 85, 30, 3, 10, 170, 523}, {SINE, 85, 105, 3, 10, 170, 659}, {SINE, 95, 180, 3, 20, 330, 784}, {SINE, 26, 180, 3, 10, 200, 1568},
  {NOISE, 62, 0, 4, 20, 40, 900, 500, 1, 0, 0, 0, 0, 5, 72}, {NOISE, 40, 0, 6, 30, 330, 500, 260, 0}}};
const Patch CLEAR2 = {6, 8, 1, false, ASIS, {               // two and more at once
  {SINE, 80, 20, 3, 10, 150, 523}, {SINE, 80, 85, 3, 10, 150, 659}, {SINE, 80, 150, 3, 10, 150, 784}, {SINE, 95, 215, 3, 40, 430, 1047}, {SINE, 30, 215, 3, 20, 260, 2094},
  {NOISE, 66, 0, 4, 24, 40, 1000, 420, 1, 0, 0, 0, 0, 6, 76}}};
const Patch ALLCLEAR = {6, 9, 0, false, ASIS, {
  {TRI, 80, 0, 4, 30, 150, 523, 0, 0, 4000}, {TRI, 80, 100, 4, 30, 150, 659, 0, 0, 4000}, {TRI, 80, 200, 4, 30, 150, 784, 0, 0, 4000}, {TRI, 80, 300, 4, 30, 150, 1047, 0, 0, 5000},
  {TRI, 100, 420, 4, 160, 620, 1319, 0, 0, 5500}, {SINE, 60, 420, 4, 160, 620, 1047}}};

// ---- Rockslide: everything is of stone --------------------------------------------------------------
const Patch SCRAPE = {1, 1, 8, false, NOTHING, {{NOISE, 42, 0, 2, 0, 24, 1300, 800, 2}}};
const Patch TWIST = {2, 2, 7, false, NOTHING, {{NOISE, 48, 0, 2, 0, 28, 1700, 1200, 3}, {SINE, 50, 0, 2, 0, 36, 620, 700}}};
const Patch THUD = {3, 4, 8, false, NOTHING, {{NOISE, 105, 0, 2, 0, 85, 480, 220, 0}, {SINE, 100, 0, 2, 0, 100, 165, 85}, {NOISE, 38, 0, 2, 0, 18, 1800, 0, 1}}};
const Patch DROPPED = {4, 5, 6, false, {260, 150, 45}, {{NOISE, 36, 0, 12, 0, 60, 2200, 700, 1}, {NOISE, 135, 45, 2, 6, 130, 560, 200, 0}, {SINE, 130, 45, 2, 4, 150, 185, 75}, {NOISE, 40, 70, 3, 0, 40, 1500, 900, 2, 0, 0, 0, 0, 3, 55}}};
const Patch CRUMBLE = {5, 7, 4, false, {900, 420, 160}, {
  {NOISE, 120, 0, 6, 80, 330, 700, 260, 0}, {NOISE, 72, 10, 2, 0, 34, 1700, 700, 2, 0, 0, 0, 0, 8, 47}, {NOISE, 90, 230, 3, 10, 170, 380, 200, 0},
  {SINE, 62, 60, 4, 20, 260, 587}, {SINE, 62, 140, 4, 20, 360, 880}}};
const Patch LEVEL = {5, 9, 0, false, ASIS, {
  {TRI, 80, 60, 4, 30, 130, 440, 0, 0, 3500}, {TRI, 80, 160, 4, 30, 130, 587, 0, 0, 3500}, {TRI, 95, 260, 4, 90, 420, 880, 0, 0, 4500}, {NOISE, 100, 0, 6, 60, 330, 640, 240, 0}, {NOISE, 60, 20, 2, 0, 34, 1600, 700, 2, 0, 0, 0, 0, 7, 50}}};

// ---- Camera Shy ------------------------------------------------------------------------------------
// Steps, by what is under his feet.
const Patch GRASS = {3, 1, 12, false, NOTHING, {{NOISE, 64, 0, 14, 0, 70, 2300, 1500, 1}, {NOISE, 42, 38, 10, 0, 55, 3300, 0, 2}, {NOISE, 74, 0, 4, 0, 50, 300, 180, 0}}};
const Patch CRUNCH = {3, 1, 12, false, NOTHING, {{NOISE, 68, 0, 3, 2, 20, 2900, 2000, 2, 0, 0, 0, 0, 4, 21}, {NOISE, 52, 0, 10, 20, 70, 1300, 900, 1}, {NOISE, 52, 0, 4, 0, 60, 260, 0, 0}}};
const Patch STONE = {4, 1, 9, false, NOTHING, {{NOISE, 72, 0, 2, 0, 26, 1500, 900, 1}, {SINE, 41, 0, 2, 0, 38, 470, 380}, {NOISE, 18, 120, 4, 0, 60, 1100, 700, 1}, {NOISE, 7, 250, 5, 0, 70, 900, 600, 1}}};      // and it comes back off the walls
const Patch BOARDS = {4, 1, 9, false, NOTHING, {{SINE, 74, 0, 2, 0, 70, 205, 180}, {SINE, 40, 0, 2, 0, 50, 432, 410}, {NOISE, 56, 0, 2, 0, 30, 700, 400, 0}, {SAW, 7, 30, 20, 10, 50, 310, 350, 0, 1200}}};
// What a place sounds like while nothing happens.
const Patch WIND = {2, 9, 0, true, NOTHING, {{NOISE, 54, 0, 900, FOREVER, 0, 420, 0, 1, 0, 1, 110, 190}, {NOISE, 20, 0, 900, FOREVER, 0, 1900, 0, 2, 0, 2, 150, 210}}};
const Patch COLDWIND = {3, 9, 0, true, NOTHING, {{NOISE, 48, 0, 900, FOREVER, 0, 560, 0, 2, 0, 1, 130, 230}, {NOISE, 26, 0, 900, FOREVER, 0, 1150, 0, 14, 0, 2, 200, 200}, {NOISE, 14, 0, 900, FOREVER, 0, 3400, 0, 1, 0, 1, 200, 200}}};
const Patch DEEP = {2, 9, 0, true, NOTHING, {{NOISE, 66, 0, 900, FOREVER, 0, 240, 0, 0, 0, 1, 90, 120}, {NOISE, 10, 0, 900, FOREVER, 0, 800, 0, 6, 0, 1, 170, 190}}};
const Patch DRIP = {4, 1, 14, false, NOTHING, {{SINE, 58, 0, 2, 0, 52, 1150, 2100}, {SINE, 24, 24, 2, 0, 90, 1700, 1650}, {SINE, 20, 190, 3, 0, 60, 1150, 2050}, {SINE, 9, 390, 3, 0, 70, 1150, 2000}}};
const Patch OWL = {4, 1, 5, false, NOTHING, {{SINE, 34, 0, 40, 60, 130, 392, 370}, {SINE, 40, 330, 50, 170, 260, 392, 349}, {SINE, 8, 330, 50, 170, 260, 784, 698}, {NOISE, 5, 330, 50, 150, 200, 800, 0, 3}}};
const Patch CRICKET = {1, 1, 6, false, NOTHING, {{SINE, 15, 0, 6, 8, 16, 4150, 4300, 0, 0, 0, 0, 0, 9, 46}}};
const Patch CRACKLE = {3, 1, 25, false, NOTHING, {{NOISE, 100, 0, 2, 0, 12, 2600, 1800, 2}, {NOISE, 68, 45, 2, 0, 9, 3600, 0, 3}, {NOISE, 56, 130, 2, 0, 16, 1500, 0, 2}}};
// His doing.
const Patch THROW = {2, 4, 7, false, NOTHING, {{NOISE, 110, 0, 45, 10, 130, 700, 2300, 3}, {NOISE, 48, 0, 20, 0, 60, 350, 0, 0}}};
const Patch CONELANDS = {2, 2, 14, false, NOTHING, {{SINE, 50, 0, 2, 0, 30, 760, 700, 0, 0, 0, 0, 0, 3, 74}, {NOISE, 50, 0, 2, 0, 20, 1500, 900, 1, 0, 0, 0, 0, 2, 74}}};
const Patch BONK = {4, 6, 5, false, {780, 420, 60}, {{SINE, 135, 0, 2, 4, 120, 720, 430}, {SINE, 60, 0, 2, 0, 60, 1500, 1300}, {NOISE, 100, 0, 2, 0, 32, 1500, 600, 0}, {SINE, 80, 0, 2, 0, 90, 230, 120}}};
const Patch EMPTY = {1, 3, 2, false, NOTHING, {{TRI, 55, 0, 3, 10, 50, 260, 220, 0, 1500, 0, 0, 0, 2, 85}}};      // nothing left to throw
const Patch CONES = {2, 5, 5, false, {520, 780, 60}, {{SINE, 80, 0, 2, 0, 60, 540, 760, 0, 0, 0, 0, 0, 3, 62}, {NOISE, 46, 0, 2, 0, 24, 1700, 1100, 1, 0, 0, 0, 0, 4, 48}}};
const Patch ONECONE = {2, 3, 8, false, NOTHING, {{SINE, 66, 0, 2, 0, 55, 620, 820}, {NOISE, 36, 0, 2, 0, 20, 1700, 0, 1}}};
const Patch BERRY = {5, 7, 2, false, {784, 1175, 110}, {{NOISE, 50, 0, 3, 6, 40, 1100, 700, 1, 0, 0, 0, 0, 2, 105}, {SINE, 70, 190, 5, 20, 160, 587}, {SINE, 70, 270, 5, 20, 160, 740}, {SINE, 85, 350, 5, 40, 380, 880}, {SINE, 22, 350, 5, 40, 300, 1760}}};
const Patch KEYS = {6, 8, 0, false, {2093, 2637, 130}, {{SINE, 60, 0, 2, 0, 240, 2637}, {SINE, 44, 66, 2, 0, 230, 3136}, {SINE, 52, 128, 2, 0, 260, 2349}, {SINE, 26, 0, 2, 0, 90, 5210}, {SINE, 24, 128, 2, 0, 100, 4650}, {SINE, 80, 260, 4, 30, 420, 1175}}};
const Patch SNAPSHOT = {4, 6, 3, false, {988, 1319, 100}, {{NOISE, 50, 0, 8, 10, 60, 2500, 3600, 1}, {NOISE, 36, 90, 6, 4, 50, 3200, 2200, 1}, {SINE, 70, 120, 4, 20, 170, 988}, {SINE, 75, 200, 4, 20, 300, 1319}}};      // the paper, and into the fur with it
const Patch GATE = {4, 4, 7, false, {300, 380, 60}, {{SAW, 56, 0, 50, 210, 130, 236, 330, 0, 1500, 210, 190}, {SAW, 28, 30, 60, 170, 120, 351, 480, 0, 2200, 170, 210}, {NOISE, 42, 0, 40, 200, 120, 900, 600, 1}, {NOISE, 126, 400, 2, 0, 80, 420, 240, 0}}};
const Patch UNLOCK = {5, 8, 0, false, {880, 1319, 120}, {{NOISE, 90, 0, 2, 0, 22, 2200, 1400, 2}, {SINE, 70, 0, 2, 0, 40, 1350, 1200}, {NOISE, 100, 95, 2, 0, 40, 1200, 700, 1}, {SINE, 70, 190, 4, 20, 180, 880}, {SINE, 80, 280, 4, 30, 340, 1319}}};
const Patch LOCKED = {3, 5, 3, false, {180, 0, 90}, {{NOISE, 90, 0, 2, 4, 26, 1300, 800, 2, 0, 0, 0, 0, 3, 88}, {SINE, 90, 0, 2, 4, 50, 215, 190, 0, 0, 0, 0, 0, 3, 88}, {SINE, 20, 0, 2, 0, 24, 1900, 1700, 0, 0, 0, 0, 0, 3, 88}}};
// Everyone else's.
const Patch SHUTTER = {5, 8, 3, false, {2600, 1700, 45}, {{NOISE, 214, 0, 2, 2, 16, 3100, 2300, 1}, {SINE, 78, 0, 2, 0, 18, 1250, 900}, {NOISE, 78, 18, 4, 26, 24, 1700, 0, 3}, {NOISE, 182, 74, 2, 2, 24, 2300, 1500, 1}, {SINE, 78, 74, 2, 0, 28, 640, 480}}};      // the mirror up, and down again
const Patch PHONE = {5, 8, 3, false, {2100, 2800, 60}, {{NOISE, 156, 0, 2, 4, 18, 3600, 2800, 2}, {NOISE, 136, 50, 2, 2, 22, 2600, 1800, 2}, {SINE, 73, 110, 3, 10, 70, 1760}, {SINE, 78, 170, 3, 14, 120, 2349}, {SINE, 52, 0, 2, 0, 20, 900}}};
const Patch FROMABOVE = {4, 8, 3, false, {1700, 2600, 60}, {{NOISE, 169, 0, 2, 2, 18, 2700, 2000, 2}, {NOISE, 143, 60, 2, 2, 22, 2100, 1500, 2}, {SQUARE, 44, 100, 3, 30, 30, 1480, 0, 0, 3500, 0, 0, 0, 2, 80}, {SINE, 52, 0, 2, 0, 20, 700}}};
// (The first flash of it is the thing to hear: on the M9 one beep.)
const Patch AIMING = {2, 4, 0, false, {1800, 0, 26}, {{SINE, 17, 0, 260, 500, 60, 1500, 3400}, {SINE, 40, 0, 3, 14, 26, 1760, 0, 0, 0, 0, 0, 0, 4, 210}}};       // a flash charging: time to go round a corner
const Patch HURT = {2, 8, 2, false, NOTHING, {{TRI, 90, 170, 8, 50, 130, 392, 370, 0, 1800}, {TRI, 100, 330, 8, 60, 240, 311, 277, 0, 1600}}};
const Patch HUG = {4, 8, 4, false, {240, 180, 160}, {{SINE, 120, 0, 30, 60, 260, 205, 150}, {SAW, 34, 0, 40, 60, 220, 102, 78, 0, 700}, {NOISE, 80, 0, 24, 60, 190, 420, 240, 0}, {NOISE, 34, 260, 40, 40, 140, 900, 1400, 1}}};
const Patch DRONE = {3, 9, 2, true, NOTHING, {{SAW, 52, 0, 200, FOREVER, 0, 196, 0, 0, 1700, 0, 0, 24}, {SAW, 46, 0, 200, FOREVER, 0, 203, 0, 0, 1900, 0, 0, 30}, {NOISE, 20, 0, 200, FOREVER, 0, 2600, 0, 1, 0, 240, 150}}};      // two rotors never quite agree
const Patch DRONEDOWN = {4, 7, 4, false, {900, 200, 260}, {{SAW, 70, 0, 6, 40, 620, 420, 70, 0, 1700}, {SINE, 50, 0, 6, 40, 520, 1250, 210}, {NOISE, 70, 560, 2, 0, 90, 700, 350, 0}, {SINE, 60, 560, 2, 0, 80, 250, 130}}};
const Patch SNUFFLE = {3, 4, 12, false, NOTHING, {{NOISE, 120, 0, 26, 24, 90, 620, 900, 1, 0, 0, 0, 0, 2, 190}, {SAW, 39, 10, 26, 20, 80, 88, 74, 0, 420, 0, 0, 0, 2, 190}, {NOISE, 90, 400, 40, 40, 190, 700, 420, 1}}};
const Patch SNORE = {4, 2, 5, false, NOTHING, {{SAW, 84, 0, 340, 130, 160, 62, 71, 0, 620, 250, 130}, {NOISE, 72, 0, 380, 120, 180, 360, 480, 1, 0, 250, 120}, {NOISE, 55, 900, 160, 80, 520, 720, 380, 2}, {SINE, 11, 930, 160, 80, 420, 840, 560}}};      // in, and out with a whistle
const Patch TOBED = {4, 7, 3, false, {330, 180, 220}, {{SAW, 60, 0, 60, 80, 380, 118, 66, 0, 700}, {NOISE, 60, 0, 60, 80, 380, 520, 260, 0}, {NOISE, 120, 480, 3, 6, 150, 330, 170, 0}, {SINE, 90, 480, 3, 0, 130, 120, 60}}};
const Patch EEK = {3, 6, 8, false, {900, 1500, 90}, {{SINE, 87, 20, 12, 30, 90, 760, 1280, 0, 0, 160, 90}, {NOISE, 62, 160, 3, 0, 40, 700, 420, 0, 0, 0, 0, 0, 8, 104}, {NOISE, 28, 160, 4, 0, 36, 2200, 0, 1, 0, 0, 0, 0, 8, 104}}};        // and away he runs
const Patch DONE = {6, 9, 0, false, ASIS, {
  {TRI, 80, 0, 4, 40, 170, 523, 0, 0, 4000}, {TRI, 80, 130, 4, 40, 170, 659, 0, 0, 4000}, {TRI, 80, 260, 4, 40, 170, 784, 0, 0, 4000}, {TRI, 70, 390, 4, 30, 150, 659, 0, 0, 4000},
  {TRI, 100, 510, 4, 180, 640, 1047, 0, 0, 5000}, {SINE, 60, 510, 4, 180, 640, 784}}};

// The same `ms` later: what comes after something else.
inline Patch later(Patch p, uint16_t ms) { for (int i = 0; i < p.n; i++) p.l[i].at += ms; return p; }
// So many half tones up.
inline float up(float halves) { return powf(2, halves / 12); }

}  // namespace snd
}  // namespace
#pragma GCC diagnostic pop
