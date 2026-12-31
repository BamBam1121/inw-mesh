#!/bin/sh
# The count of crashes in a row (sim/bootguard_test.cpp). Built and run on this PC, a few seconds.
# usage: sh sim/bootguard_test.sh [file]     file: another version's bootguard.cpp
set -e
cd "$(dirname "$0")/.."
OUT=.pio/sim/core0
mkdir -p $OUT
PATH="$HOME/.platformio/packages/toolchain-gccmingw32/bin:$PATH"
g++ -std=gnu++14 -O2 -w -static -DFW_VERSION='"test"' -Isim/core0 -Isrc sim/bootguard_test.cpp "${1:-src/bootguard.cpp}" -o $OUT/bootguard_test.exe
$OUT/bootguard_test.exe
