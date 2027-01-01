// Connect Four and tic-tac-toe with someone else, a direct message a move (matches.cpp; the
// rules and the messages: matchrules.h).
#pragma once
#include <Arduino.h>
#include "matchrules.h"

struct ContactInfo;

namespace match {
constexpr int MAX = 12;                 // games kept at once, the finished ones too
constexpr int FROM_ONE = 4;             // unfinished ones with one person: nobody can fill the list alone

void openList();                        // Tools > games
void openWith(const uint8_t* pub);      // a contact's: start one, or go on with one
// The game a chat message belongs to, if it is still kept. False: none.
bool openFrom(const uint8_t* pub, const char* text);
bool has(const uint8_t* pub, const char* text);
// A direct message has come. True: it was the next thing in a game, and `say` is what to show
// of it, `id` whose tap opens that game. It never sends anything.
bool received(const ContactInfo& from, const char* text, char* say, size_t cap, uint32_t& id);
void open(const uint8_t* pub, uint32_t id);
bool onTop();                           // a game is on the screen: not the chat under it
bool watching(const uint8_t* pub, uint32_t id);      // that game is on the screen, and lit
int  waiting();                         // games where it is my turn

// For the tests (sim/match_test.cpp).
Match* find(const uint8_t* pub, uint32_t id);
Match* at(int i);                       // i: 0 to MAX - 1; nullptr: nothing there
void reload();                          // as after a restart
}
