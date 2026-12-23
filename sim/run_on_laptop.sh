#!/bin/sh
# Build the simulator here, run it on the laptop (this PC's Smart App Control
# blocks new unsigned programs; the laptop's Windows 10 has none), fetch frames.
#
# usage: sim/run_on_laptop.sh [--pager] [SCENARIO [ARGS]]
#   no scenario: every theme's screens and the tour -> .pio/sim/shots, and a sheet a theme
#   sdreset (or another of sim_main.cpp's)         -> .pio/sim/shots_sdreset
# SIM_DIR: the folder on the laptop, one for each checkout that runs there.
set -e
cd "$(dirname "$0")/.."
BOARD=--pager
case "$1" in --pager) shift;; esac
NAME=shots${1:+_$1}
SIM_DIR=${SIM_DIR:-swarm_pager}
python sim/build.py $BOARD
EXE=.pio/sim/squatch_sim$(echo "$BOARD" | sed 's/^--/_/').exe
HOST=camde@100.99.121.13
BASE='C:\Users\camde\squatch_sim'
ssh -o ConnectTimeout=15 $HOST "if not exist $BASE\\$SIM_DIR mkdir $BASE\\$SIM_DIR"
scp -q "$EXE" "$HOST:C:/Users/camde/squatch_sim/$SIM_DIR/squatch_sim.exe"
STATUS=0
ssh $HOST "cd /d $BASE\\$SIM_DIR && (if exist $NAME rmdir /s /q $NAME) && squatch_sim.exe $NAME $* > run.log 2>&1" || STATUS=$?
rm -rf .pio/sim/$NAME && mkdir -p .pio/sim/$NAME
scp -q "$HOST:C:/Users/camde/squatch_sim/$SIM_DIR/run.log" .pio/sim/$NAME.log
scp -q "$HOST:C:/Users/camde/squatch_sim/$SIM_DIR/$NAME/*" .pio/sim/$NAME/ || true   # a mode without pictures
grep -v "^saved" .pio/sim/$NAME.log || true
python - "$NAME" <<'PY'
from PIL import Image, ImageDraw
import glob, os, sys
os.chdir(".pio/sim/" + sys.argv[1])
for f in glob.glob("*.ppm"): Image.open(f).save(f.replace(".ppm", ".png")); os.remove(f)
order = ["lock", "home", "home_trackball", "home_messages", "home_contacts", "home_map", "home_tools", "home_settings", "chats", "thread_inw", "thread_trailhead"]
for theme in ["squatch", "blocks", "hero", "aurora", "halloween", "squatchmas"]:
    ims = [(n, Image.open("%s_%s.png" % (theme, n))) for n in order if os.path.exists("%s_%s.png" % (theme, n))]
    if not ims: continue
    w, h = ims[0][1].size
    sheet = Image.new("RGB", (3 * (w + 10) + 10, 3 * (h + 26) + 10), (50, 50, 50))
    d = ImageDraw.Draw(sheet)
    for k, (n, im) in enumerate(ims):
        x = 10 + (k % 3) * (w + 10); y = 10 + (k // 3) * (h + 26)
        d.text((x, y), theme + " " + n, fill=(230, 230, 230)); sheet.paste(im, (x, y + 16))
    sheet.save("../sheet_%s.png" % theme)
print(len(glob.glob("*.png")), "screens")
PY
exit $STATUS
