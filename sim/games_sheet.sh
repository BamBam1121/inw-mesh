#!/bin/sh
# The games scenario on both boards, one sheet: .pio/sim/games_sheet.png
cd "$(dirname "$0")/.."
for b in --tdeck ""; do
  SIM_DIR=${SIM_DIR:-swarm_uni} sh sim/run_on_laptop.sh $b games 2>&1 | grep -E "error|undefined|rror:" | head -20
  rm -rf .pio/sim/g$b; mkdir -p .pio/sim/g$b; cp .pio/sim/shots_games/*.png .pio/sim/g$b/
done
python - <<'PY'
from PIL import Image; import glob
f=sorted(glob.glob('.pio/sim/g--tdeck/*.png'))+sorted(glob.glob('.pio/sim/g/*over.png'))
ims=[Image.open(x) for x in f]; w,h=ims[0].size; n=4; r=(len(ims)+n-1)//n
s=Image.new('RGB',(n*w,r*h))
for i,m in enumerate(ims): s.paste(m,((i%n)*w,(i//n)*h))
s.save('.pio/sim/games_sheet.png'); print(len(ims),"pictures")
PY
