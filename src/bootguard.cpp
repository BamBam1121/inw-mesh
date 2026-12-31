// See bootguard.h. Nothing here may lean on settings, the file system, the screen or
// the heap being in order: any of those may be what is crashing.
#include "bootguard.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_system.h>

namespace bootguard {

static constexpr uint32_t MAGIC = 0x42475231;     // "BGR1"
static constexpr uint32_t LIMIT = 4;
static constexpr uint32_t STABLE_MS = 60000;

// In RTC memory: kept through a crash restart, garbage after power-on (hence the
// magic and the check word). "build" ties the count to one firmware.
struct Count { uint32_t magic, build, n, check; };
RTC_NOINIT_ATTR static Count s_c;
static bool s_safe = false;
static bool s_bare = false;

static uint32_t buildId() {
  uint32_t id = 0;
  memcpy(&id, esp_ota_get_app_description()->app_elf_sha256, sizeof(id));
  return id;
}

static void put(uint32_t n) {
  s_c.magic = MAGIC;
  s_c.build = buildId();
  s_c.n = n;
  s_c.check = ~(n ^ s_c.build);
}

static uint32_t count() {
  const bool good = s_c.magic == MAGIC && s_c.build == buildId() && s_c.check == ~(s_c.n ^ s_c.build);
  return good ? s_c.n : 0;
}

// Some build of this firmware is in there (the marks ota.cpp knows its own by). A
// multi-boot setup keeps someone else's in the other slot, which could wipe our data.
static bool oursIn(const esp_partition_t* p) {
  static const char* const MARKS[] = {"github.io/inw-mesh", "squatchmesh.com", "[INW] boot"};
  static uint8_t buf[4096 + 18];
  size_t carry = 0;
  for (size_t off = 0; off < p->size; off += 4096) {
    const size_t n = min((size_t)4096, (size_t)(p->size - off));
    if (esp_partition_read(p, off, buf + carry, n) != ESP_OK) return false;
    if (off == 0 && buf[0] != 0xE9) return false;                 // empty, or not firmware
    const size_t have = carry + n;
    for (const char* m : MARKS) {
      const size_t l = strlen(m);
      for (size_t i = 0; i + l <= have; i++)
        if (buf[i] == (uint8_t)m[0] && !memcmp(buf + i, m, l)) return true;
    }
    carry = min((size_t)17, have);
    memmove(buf, buf + have - carry, carry);
  }
  return false;
}

// Restarts into the other slot, or returns: it can't be done.
static void goBack() {
  const esp_partition_t* run = esp_ota_get_running_partition();
  const esp_partition_t* other = esp_ota_get_next_update_partition(nullptr);
  if (!run || !other || other == run) return;
  Preferences p;
  if (!p.begin("bootguard", false)) return;
  // We are what an earlier rollback went back to: going back again would only swap
  // between two firmwares that both crash.
  uint8_t to[32] = {};
  if (p.getBytes("to", to, sizeof(to)) == sizeof(to) &&
      !memcmp(to, esp_ota_get_app_description()->app_elf_sha256, sizeof(to))) return;
  esp_app_desc_t desc;
  if (esp_ota_get_partition_description(other, &desc) != ESP_OK || !oursIn(other)) return;
  // Noted before the switch; without the note, two bad firmwares would swap for ever.
  if (p.putBytes("to", desc.app_elf_sha256, sizeof(desc.app_elf_sha256)) != sizeof(desc.app_elf_sha256)) return;
  // set_boot_partition verifies the whole image and refuses a damaged one.
  if (esp_ota_set_boot_partition(other) != ESP_OK) { p.remove("to"); return; }
  p.end();
  // Or the older firmware would fetch the crashing version straight back over Wi-Fi: it
  // is left to the owner from here (ota.cpp's own keys, which older builds read too).
  if (p.begin("inw-ota", false)) {
    p.putBool("auto", false);
    p.putString("no", FW_VERSION);
    p.end();
  }
  Serial.begin(115200);
  Serial.printf("[bootguard] %u crashes in a row: going back to %s\n", (unsigned)LIMIT, desc.version);
  Serial.flush();
  put(0);
  esp_restart();
}

void check() {
  const esp_reset_reason_t rr = esp_reset_reason();
  const bool crashed = rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT;
  if (rr == ESP_RST_BROWNOUT) return;            // neither counts nor forgives
  const uint32_t n = crashed ? min(count() + 1, LIMIT + 1) : 0;
  put(n);
  if (n < LIMIT) return;
  goBack();
  s_safe = true;
  s_bare = n > LIMIT;
}

bool safe() { return s_safe; }
bool bare() { return s_bare; }

void tick() {
  static uint32_t since = 0;
  static bool begun = false, done = false;
  if (done) return;
  // Not "since = millis() | 1": on an even millisecond that is one ahead of the clock, the
  // difference wraps round to 49 days, and the count was wiped as the loop began. Every
  // other start, by chance, so a crash loop went on many times longer than four crashes.
  if (!begun) { begun = true; since = millis(); }
  if (millis() - since < STABLE_MS) return;
  done = true;
  put(0);
  if (s_safe) return;                            // the safe mode running says nothing about the firmware
  Preferences p;
  if (p.begin("bootguard", false)) {
    if (p.isKey("to")) p.remove("to");
    p.end();
  }
}

}  // namespace bootguard
