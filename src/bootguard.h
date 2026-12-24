// Boot-loop protection. Four crash restarts in a row (panic or watchdog; never a
// brownout, a power-on or a restart the firmware asked for) and this start goes back
// to the firmware in the other app slot, if a good one of ours is there. If it can't,
// or that one was itself what we went back to, the start is a bare safe mode.
#pragma once

namespace bootguard {
  void check();     // first thing in setup(); restarts by itself to go back
  bool safe();      // this start is the safe mode
  bool bare();      // the safe mode itself crashed: no messages, no radio, just the update
  void tick();      // from loop: after a minute of running, the count starts over
}
