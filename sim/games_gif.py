"""The games' pictures (sim/run_on_laptop.sh --tdeck play) as moving ones, twice the size.
usage: sim/games_gif.py OUTDIR"""
import glob, os, sys
from concurrent.futures import ProcessPoolExecutor
from PIL import Image
SRC = ".pio/sim/shots_play"
GAMES = {"run": ("sasquatch-run", 2, 70), "snake": ("snake", 2, 70), "2048": ("2048", 2, 70),
         "blocks": ("squatch-blocks", 2, 70), "rocks": ("rockslide", 2, 70), "shy": ("camera-shy", 1, 70)}   # times the size (every pixel of this one moves), ms a picture

def make(a):
    key, out = a
    name, size, ms = GAMES[key]
    fs = sorted(glob.glob("%s/%s_*.png" % (SRC, key)))
    ims = [Image.open(f).convert("RGB") for f in fs]
    ims = [i.resize((i.width * size, i.height * size), Image.NEAREST) for i in ims]
    mid = [ims[len(ims) * k // 6] for k in range(6)]
    strip = Image.new("RGB", (mid[0].width, mid[0].height * 6))
    for k, i in enumerate(mid): strip.paste(i, (0, k * i.height))
    pal = strip.quantize(255, method=Image.Quantize.MEDIANCUT)
    fr = [i.quantize(palette=pal, dither=Image.Dither.NONE) for i in ims]
    dur = [ms] * len(fr); dur[0] = 600; dur[-1] = 1500
    p = os.path.join(out, "squatch-game-%s.gif" % name)
    if os.path.exists(p): return p + " is there already: left alone"
    fr[0].save(p, save_all=True, append_images=fr[1:], duration=dur, loop=0, optimize=False)
    ims[len(ims) * 3 // 4].save("%s/still_%s.png" % (SRC, key))
    return "%s %.1f MB %d" % (p, os.path.getsize(p) / 1e6, len(fr))

if __name__ == "__main__":
    with ProcessPoolExecutor(3) as ex:
        for r in ex.map(make, [(k, sys.argv[1]) for k in GAMES]): print(r)
