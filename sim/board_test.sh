#!/bin/sh
# Rules of the board games over the mesh, on this computer: sim/board_test.sh
cd "$(dirname "$0")/.." && mkdir -p .pio/sim && export PATH="$HOME/.platformio/packages/toolchain-gccmingw32/bin:$PATH"
g++ -O2 -std=gnu++17 -Wall -static sim/board_test.cpp -o .pio/sim/board_test.exe && .pio/sim/board_test.exe
