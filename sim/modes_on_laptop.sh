#!/bin/sh
# Several modes of the pager's simulator one after the other, built and sent once, so that the
# source may be worked on meanwhile (see run_on_laptop.sh).
# usage: sim/modes_on_laptop.sh MODE...    -> .pio/sim/shots_MODE.log and its pictures; what failed is said
set -e
cd "$(dirname "$0")/.."
SIM_DIR=${SIM_DIR:-swarm_pager}
python sim/build.py --pager > .pio/sim/build.log || { grep -v "^cc" .pio/sim/build.log; exit 1; }
HOST=camde@100.99.121.13
BASE='C:\Users\camde\squatch_sim'
ssh -o ConnectTimeout=15 $HOST "if not exist $BASE\\$SIM_DIR mkdir $BASE\\$SIM_DIR"
scp -q -C .pio/sim/squatch_sim_pager.exe "$HOST:C:/Users/camde/squatch_sim/$SIM_DIR/modes_sim.exe"
echo sent
BAD=0
for m in "$@"; do
  N=shots_$m
  S=0
  ssh $HOST "cd /d $BASE\\$SIM_DIR && (if exist $N rmdir /s /q $N) && modes_sim.exe $N $m > run_$m.log 2>&1" || S=$?
  rm -rf .pio/sim/$N && mkdir -p .pio/sim/$N
  scp -q "$HOST:C:/Users/camde/squatch_sim/$SIM_DIR/run_$m.log" .pio/sim/$N.log
  scp -q -C "$HOST:C:/Users/camde/squatch_sim/$SIM_DIR/$N/*" .pio/sim/$N/ 2>/dev/null || true
  python - "$N" <<'PY'
from PIL import Image
import glob, os, sys
for f in glob.glob(".pio/sim/%s/*.ppm" % sys.argv[1]): Image.open(f).save(f[:-4] + ".png"); os.remove(f)
PY
  echo "== $m: ended with $S, $(grep -c '^pass' .pio/sim/$N.log || true) pass, $(grep -c '^FAIL' .pio/sim/$N.log || true) FAIL; $(grep -v '^saved' .pio/sim/$N.log | tail -1)"
  grep '^FAIL' .pio/sim/$N.log | head -20 || true
  [ $S = 0 ] || BAD=1
done
exit $BAD
