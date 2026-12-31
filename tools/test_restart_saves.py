#!/usr/bin/env python3
"""Every way out (restart, power off, flash mode) saves the settings before the contacts and
before it waits for storage, and does wait (GitHub #17). Reads the source without its comments;
pass another main.cpp to check that one. What the storage does with it: sim/restart_store_test.sh.
"""
from pathlib import Path
import re
import sys

path = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / 'src/main.cpp'
text = re.sub(r'/\*.*?\*/|//[^\n]*', '', path.read_text(encoding='utf-8'), flags=re.S)
bad = 0
for sig in ('void app::reboot() {', 'void app::rebootDiscard() {', 'bool app::powerOff(const char* why) {', 'void app::rebootToFlashMode() {'):
    start = text.index(sig)
    body = text[start:text.index('\n}', start)]
    save = body.find('ui_settings.save();')
    after = [body.index(w) for w in ('saveContactsNow(', 'powerOffShow();', 'inwStoreFlush(') if w in body]
    waits = [int(n) for n in re.findall(r'inwStoreFlush\((\d+)\)', body)]
    ok = save >= 0 and bool(waits) and min(waits) >= 45000 and save < min(after)
    bad += not ok
    print(('ok    ' if ok else 'FAILED'), sig[:-2])
sys.exit(1 if bad else 0)
