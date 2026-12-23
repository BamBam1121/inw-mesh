#!/bin/sh
# Random packets for the firmware's own mesh node (sim/rx_test.cpp): built here, run on the
# laptop (see run_on_laptop.sh). usage: sim/rx_on_laptop.sh [seconds, 150 at most, or peers] [seed]
set -e
cd "$(dirname "$0")/.."
python sim/build_rx.py | grep -v "^cc" || exit 1
HOST=camde@100.99.121.13
FOLDER=${SIM_DIR:-swarm}
DIR="C:\\Users\\camde\\squatch_sim\\$FOLDER"
ssh -o ConnectTimeout=15 $HOST "if not exist $DIR mkdir $DIR" 2>/dev/null
"$HOME/.platformio/packages/toolchain-gccmingw32/bin/strip.exe" -s -o .pio/sim/rx_small.exe .pio/sim/rx_test.exe
scp -q -C .pio/sim/rx_small.exe "$HOST:C:/Users/camde/squatch_sim/$FOLDER/rx_test.exe"
ssh $HOST "cd /d $DIR && rx_test.exe ${1:-60} ${2:-1}" 2>/dev/null
