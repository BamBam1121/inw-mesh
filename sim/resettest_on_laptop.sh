#!/bin/sh
# The storage tests (sim/hw_test.cpp): built here, run on the laptop (see run_on_laptop.sh)
# in a folder of their own. usage: sim/resettest_on_laptop.sh [--pager] [part]
set -e
cd "$(dirname "$0")/.."
P=--pager; T=_pager
case "$1" in --pager) shift;; esac
HOST=camde@100.99.121.13
FOLDER=${SIM_DIR:-swarm}_hw            # one for each checkout, as SIM_DIR is
DIR="C:\\Users\\camde\\squatch_sim\\$FOLDER"
python sim/build.py $P > .pio/sim/build.log 2>&1 || { grep -E "error|undefined" .pio/sim/build.log; exit 1; }
EXE=.pio/sim/squatch_sim${T}.exe
ssh -o ConnectTimeout=15 $HOST "if not exist $DIR mkdir $DIR" 2>/dev/null
# Sent only when it changed: it is 48 MB.
SUM=$(sha256sum "$EXE" | cut -c1-64)
HAVE=$(ssh $HOST "type $DIR\\sum${T}.txt" 2>/dev/null | tr -d '\r\n ' || true)
if [ "$SUM" != "$HAVE" ]; then
  scp -q "$EXE" "$HOST:C:/Users/camde/squatch_sim/$FOLDER/hw_sim${T}.exe"
  ssh $HOST "echo $SUM> $DIR\\sum${T}.txt" 2>/dev/null
fi
ssh $HOST "cd /d $DIR && ${HW_AT:+set HW_AT=$HW_AT&& }hw_sim${T}.exe out${T} resettest $1" 2>/dev/null
