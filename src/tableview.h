// The board games played in a chat, any channel's too (tableview.cpp; messages and who plays: tables.h).
#pragma once
#include <Arduino.h>
#include "history.h"

namespace table {
void openWith(const ConvKey& k);                     // a chat's menu: start one there
// A game's newest message has a button: what it says. False: none.
bool button(const HistMsg& m, char* label, size_t cap);
bool openFrom(const HistMsg& m);                     // the game that message belongs to
// A message has come. True: a game's. `say` is what to tell of it, "" when it is between others.
bool received(const HistMsg& m, char* say, size_t cap, uint32_t& id);
void open(const ConvKey& k, uint32_t id);
bool onTop();                                        // one is on the screen: not the chat under it
bool watching(const ConvKey& k, uint32_t id);        // on the screen, and lit
}
