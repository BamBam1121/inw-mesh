// Simulated storage: the flash store (SPIFFS), the SD card and the settings storage
// (NVS), kept in a folder on the PC so a "restart" is a new process on the same
// folder, and the faults that can be put in their way. Without hw::begin() nothing is
// stored, as the screen modes have always had it.
#pragma once
#include <stdint.h>
#include <string>

namespace hw {
enum Store : uint8_t { NO_STORE = 0, FLASH = 1, CARD = 2, NVS = 3 };

// dir: a folder called "simdata"; dev: which simulated device inside it. The device's
// files are in dir/dev/flash (one flat folder, as SPIFFS is), /sd and /nvs.
bool begin(const char* dir, const char* dev);
bool active();
std::string rel(const char* sub);        // a path inside this device, for host::

struct Faults {
  // Counted in changes to storage (a file created, a piece written, a file removed or
  // renamed, a setting stored...), from 1 at each start. 0: never.
  uint32_t cutAt = 0;                    // the power goes during this change
  uint32_t sdFailAt = 0;                 // from this change to the card on, its writes fail (reads still work)
  uint32_t sdDeadAt = 0;                 // ...and its reads too
  uint32_t flashFailAt = 0, flashFailN = 0;   // this many changes to flash fail from there (0: all)
  uint32_t sdReadFailAt = 0;             // from this read of the card on, reads fail
  uint32_t nvsFailAt = 0;                // from this change on, settings are not stored
  int64_t sdFree = -1, flashFree = -1;   // room left, in bytes (-1: plenty)
  bool cardOut = false;                  // no card in the slot
  bool cardDead = false;                 // a card that answers and reads nothing
  int cardStuck = 0;                     // in the slot, silent: 1 until its power goes off and on, 3 for good; 2: answers, but can only be read slowly
  bool eraseHighFirst = false;           // which end a cut settings erase had reached
};
extern Faults faults;
bool setFault(const char* keyValue);     // "cut=12", "sdfail=1", "card=out"...

uint32_t changes();                      // so far, this start
uint32_t cardChanges();                  // of those, to the card
extern uint32_t cardAsks;                // ...and only asked whether a card is there (a thousandth of a second)
extern uint32_t cardWaits;               // things asked of a card that isn't there: near a second each
extern uint32_t cardCycles;              // the slot's power taken away and given back
extern uint32_t cardLooks;               // how often the slot was looked at (with no card in, half a second each)
// About to change something: ends the process if the power goes here, returns false if
// this change fails. what and path are for the log.
bool change(Store s, const char* what, const char* path);
bool readable(Store s);                  // a read: false if it fails

// What a new card has on it: "fat32", "exfat", "gpt" (a Mac's) or "blank".
bool insertCard(const char* kind);

[[noreturn]] void powerCut();            // exit code CUT
[[noreturn]] void restart();             // exit code RESTART
enum { DONE = 0, RESTART = 75, CUT = 77, HUNG = 78, RUNAWAY = 79 };
}
