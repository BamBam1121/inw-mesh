// Backspace held down: what is typed goes a letter at a time, then a word at a time, as on
// a phone. Only text: an empty box stays open, and a press that left one screen doesn't go
// on erasing in the one under it, nor one that let go of a picked message in the text below.
#pragma once
#include "ui.h"

class HoldErase {
public:
  static constexpr uint32_t START_MS = 450, LETTER_MS = 55, WORDS_AFTER_MS = 1300, WORD_MS = 130;

  // A backspace was just pressed, with this screen up before it was acted on. already: the
  // keyboard itself says it has been held a while (the M9), so words straight away.
  void pressed(View* on, bool already = false) {
    int n = 0;
    _on = on && on->typed(n) && n > 0 ? on : nullptr;
    _at = millis() - (already ? WORDS_AFTER_MS : 0);
    _next = millis() + (already ? WORD_MS : START_MS);
  }

  // Every loop, once the keys have been acted on. held: the key is still down. True when
  // something went.
  bool tick(bool held) {
    if (!_on) return false;
    if (!held || nav.top() != _on) { _on = nullptr; return false; }
    const uint32_t now = millis();
    if ((int32_t)(now - _next) < 0) return false;
    const bool words = now - _at >= WORDS_AFTER_MS;
    _next = now + (words ? WORD_MS : LETTER_MS);
    return erase(words);
  }

  static bool erase(bool word) {
    View* v = nav.top();
    int n = 0;
    const char* t = v ? v->typed(n) : nullptr;
    if (!t || n <= 0) return false;
    bool letters = false;
    do {                                       // a word: the spaces after it, then its letters
      if (word && t[n - 1] == ' ' && letters) break;
      if (t[n - 1] != ' ') letters = true;
      const int was = n;
      v->backspace();
      t = v->typed(n);
      if (!t || n >= was) break;
    } while (word && n > 0);
    return true;
  }

private:
  View* _on = nullptr;                         // compared, never followed
  uint32_t _at = 0, _next = 0;
};
