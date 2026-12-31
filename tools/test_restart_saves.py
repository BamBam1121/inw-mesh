#!/usr/bin/env python3
"""Every way out (restart, power off, flash mode) saves the settings BEFORE it waits for storage.

With settings storage (NVS) that won't take them, the copy on flash is the one the next start
believes (UiSettings::save, GitHub #17), and that copy is only queued: saved after the wait, it
was lost with the restart. Reads the source; pass another main.cpp to check that one.
"""
from pathlib import Path
import sys

path = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / 'src/main.cpp'
text = path.read_text(encoding='utf-8')
bad = 0
for sig in ('void app::reboot() {', 'void app::rebootDiscard() {', 'bool app::powerOff(const char* why) {', 'void app::rebootToFlashMode() {'):
    start = text.index(sig)
    body = text[start:text.index('\n}', start)]
    save = body.rindex('ui_settings.save();')
    waits = [body.index(w) for w in ('inwStoreFlush(', 'powerOffShow();') if w in body]
    ok = save < min(waits)
    bad += not ok
    print(('ok    ' if ok else 'FAILED'), sig[:-2])
sys.exit(1 if bad else 0)
