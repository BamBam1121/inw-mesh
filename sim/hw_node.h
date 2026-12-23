#pragma once
#include <string>
namespace hwnode {
void boot();                          // one start of the simulated device
extern bool writeAtOnce;              // the background writer writes when asked to; false: only at writerTurn()
extern void (*onNode)();                 // the radio being served, in a backup
extern bool dark;                         // inwCanSaveNow()
bool writerTurn();                    // it looks for work once. True: it wrote something
int writesWaiting();                  // files (and the log) still to be written
}
namespace hwevents {                  // hw_events.cpp: GPS, battery, messages arriving
bool step(const char* s);
std::string report();
}
namespace hwtest {
bool wants(const char* mode);         // "resettest" and what it runs
int run(int argc, char** argv);
}
