#!/bin/sh
# What the store does with the settings' copy around a restart. SRC=dir to check other sources.
cd "$(dirname "$0")/.."
SRC=${SRC:-src}
OUT=.pio/sim/restart
mkdir -p $OUT
# The queue alone: from the contacts bookkeeping on it wants MeshCore, and its includes the chip.
sed '/^\/\/ ---- contacts that were only heard again/,$d; /^#include/d' "$SRC/store_writer.h" > $OUT/restart_cut.h
tr -d '\r' < "$SRC/settings.cpp" | sed -n '/s_haveMirror = false;  *\/\//p; /^void UiSettings::mirrorFailed/p; /^void UiSettings::saveMirror/,/^}/p' > $OUT/restart_mirror.h
tr -d "\r" < "$SRC/store_writer.h" | sed -n "/^void inwStoreTick/,/^}/p" > $OUT/restart_tick.h
PATH="$HOME/.platformio/packages/toolchain-gccmingw32/bin:$PATH"
g++ -std=gnu++14 -O1 -w -static -I$OUT sim/restart_store_test.cpp -o $OUT/restart_store_test.exe && $OUT/restart_store_test.exe
