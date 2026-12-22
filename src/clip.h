// What was last copied (a message, a public key, a channel's key), to paste into any typing
// box. In memory only: a channel's key is not written anywhere by copying it. And the keys
// people send each other as text, found in it.
#pragma once
#include <Arduino.h>
#include <ctype.h>
#include <string.h>
#include "ui.h"

namespace clip {

inline String& text() { static String s; return s; }
inline bool has() { return text().length() > 0; }

// what: "message", "public key"... for the notice, which says how to paste it.
inline void copy(const String& s, const char* what) {
  text() = s;
  char b[64];
  snprintf(b, sizeof(b), "%s copied - hold the wheel to paste it", what);
  nav.toast(b);
}

// As it goes into a box of one line.
inline String line() {
  String o;
  for (size_t i = 0; i < text().length(); i++) {
    const char c = text()[i];
    if ((uint8_t)c >= 0x20) o += c;
    else if (o.length() && o[o.length() - 1] != ' ') o += ' ';
  }
  o.trim();
  return o;
}

inline int nib(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1; }
inline bool hexBytes(const char* s, uint8_t* out, int n) {
  for (int i = 0; i < n * 2; i++) {
    const int v = nib(s[i]);
    if (v < 0) return false;
    if (i & 1) out[i / 2] |= v; else out[i / 2] = v << 4;
  }
  return true;
}

// A public key in a message: 64 hex characters standing alone, or a contact link as the
// app shares it (meshcore://contact/add?name=...&public_key=...&type=1), which also has
// the name and what it is.
struct FoundKey { uint8_t pub[32]; String name; uint8_t type = 1; };
inline bool findKey(const char* s, FoundKey& k) {
  for (const char* p = s; *p; ) {
    if (nib(*p) < 0) { p++; continue; }
    int n = 0;
    while (nib(p[n]) >= 0) n++;
    const bool alone = p == s || !isalnum((uint8_t)p[-1]);
    if (n != 64 || !alone || isalnum((uint8_t)p[n])) { p += n; continue; }
    hexBytes(p, k.pub, 32);
    if (!strstr(s, "contact/add?")) return true;
    const char* t = strstr(s, "type=");
    if (t && t[5] >= '1' && t[5] <= '4') k.type = t[5] - '0';
    const char* nm = strstr(s, "name=");
    for (nm = nm ? nm + 5 : ""; *nm && *nm != '&' && *nm != ' ' && k.name.length() < 31; nm++) {
      uint8_t b;
      if (*nm == '+') k.name += ' ';
      else if (*nm == '%' && hexBytes(nm + 1, &b, 1)) { if (b >= 0x20) k.name += (char)b; nm += 2; }
      else k.name += *nm;
    }
    // Cut at 31 bytes, an emoji can be left in half.
    int c = k.name.length(), tail = 0;
    while (c > 0 && ((uint8_t)k.name[c - 1] & 0xC0) == 0x80) { c--; tail++; }
    const uint8_t lead = c ? (uint8_t)k.name[c - 1] : 0;
    const int want = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
    if (tail != want) k.name.remove(want ? c - 1 : c);
    return true;
  }
  return false;
}

// A private channel's key as it is typed or pasted: hex, or base64 as the app shows it.
// say: what it looks like so far. Only 128-bit keys, as in the companion protocol.
inline bool channelKey(const String& in, uint8_t* out16, String& say) {
  String s = in;
  s.trim();
  int n = s.length(), hex = 0, b64 = 0;
  while (n && s[n - 1] == '=') n--;                       // base64 ends in these, or they were left off
  for (int i = 0; i < n; i++) {
    const char c = s[i];
    if (nib(c) >= 0) hex++;
    if (isalnum((uint8_t)c) || c == '+' || c == '/' || c == '-' || c == '_') b64++;
  }
  if (!n) { say = ""; return false; }
  if (b64 != n) { say = "not a key: hex or base64 only"; return false; }
  if (n == 32 && hex == n) { say = "hex, 128-bit: good"; return hexBytes(s.c_str(), out16, 16); }
  if (n == 22) {
    uint32_t acc = 0; int bits = 0, k = 0;
    for (int i = 0; i < n; i++) {
      const char c = s[i];
      const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62 : 63;
      acc = (acc << 6) | v; bits += 6;
      if (bits >= 8 && k < 16) { bits -= 8; out16[k++] = (acc >> bits) & 0xFF; }
    }
    say = hex == n ? "base64: good (hex would be 32)" : "base64, 128-bit: good";
    return true;
  }
  if ((n == 64 && hex == n) || (n == 43 && hex != n)) { say = "a 256-bit key: only 128-bit works"; return false; }
  char b[40];
  if (hex == n && n < 32) snprintf(b, sizeof(b), "hex: %d of 32", n);
  else if (n < 22) snprintf(b, sizeof(b), "base64: %d of 22", n);
  else strlcpy(b, "not a key's length", sizeof(b));
  say = b;
  return false;
}

}  // namespace clip
