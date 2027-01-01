#!/bin/sh
# Board games in a chat, on this computer: sim/table_test.sh
cd "$(dirname "$0")/.." && mkdir -p .pio/sim && export PATH="$HOME/.platformio/packages/toolchain-gccmingw32/bin:$PATH"
g++ -O2 -std=gnu++17 -Wall -static sim/table_test.cpp -o .pio/sim/table_test.exe && .pio/sim/table_test.exe
