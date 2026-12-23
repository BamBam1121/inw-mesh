"""Pictures of what the "sound" mode wrote (run_on_laptop.sh [--tdeck] sound): each sound's
waveform over its spectrogram, on sheets -> .pio/sim/sound_<board>_N.png
usage: python sim/sound.py [--tdeck]"""
import glob, os, sys, wave
import numpy as np
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
board = "tdeck" if "--tdeck" in sys.argv else "m9"
files = sorted(glob.glob(os.path.join(ROOT, ".pio", "sim", "shots_sound", "*.wav")), key=lambda f: (not os.path.basename(f).startswith(("_", "game_")), f))
CW, CH, COLS, ROWS = 300, 190, 5, 5
RAMP = np.array([[12, 14, 24], [40, 50, 110], [130, 60, 130], [225, 110, 80], [250, 215, 120]], float)
sheets = []
for i, f in enumerate(files):
    if i % (COLS * ROWS) == 0:
        sheets.append(Image.new("RGB", (COLS * CW, ROWS * CH), (30, 30, 34)))
    im = sheets[-1]; d = ImageDraw.Draw(im)
    k = i % (COLS * ROWS); x0, y0 = k % COLS * CW, k // COLS * CH
    w = wave.open(f); rate = w.getframerate(); x = np.frombuffer(w.readframes(w.getnframes()), np.int16).astype(float) / 32768
    if len(x) == 0: continue
    if not os.path.basename(f).startswith(("_", "game_")) and len(x) < 6 * rate:                 # the first of three
        x = x[: len(x) // 3]; loud = np.nonzero(np.abs(x) > 0.001)[0]; x = x[: min(len(x), (loud[-1] if len(loud) else 0) + rate // 20)]
    n, win = 256, np.hanning(256)
    hop = max(16, len(x) // (CW - 10))
    cols = [np.abs(np.fft.rfft(np.pad(x[a:a + n], (0, max(0, n - len(x[a:a + n])))) * win)) for a in range(0, len(x), hop)][: CW - 10]
    s = 20 * np.log10(np.array(cols).T[::-1] / 64 + 1e-6)
    s = np.clip((s + 80) / 70, 0, 1) * 4; lo = np.minimum(s.astype(int), 3)
    rgb = RAMP[lo] + (RAMP[lo + 1] - RAMP[lo]) * (s - lo)[..., None]
    im.paste(Image.fromarray(rgb.astype(np.uint8)).resize((min(CW - 10, s.shape[1]), 110)), (x0 + 5, y0 + 74))
    step = max(1, len(x) / (CW - 10))
    for c in range(CW - 10):
        p = x[int(c * step): int((c + 1) * step) + 1]
        if len(p): d.line((x0 + 5 + c, y0 + 44 - p.max() * 28, x0 + 5 + c, y0 + 44 - p.min() * 28), fill=(120, 200, 140))
    d.text((x0 + 5, y0 + 2), "%s  %d ms  peak %.0f dB" % (os.path.basename(f)[:-4], len(x) * 1000 / rate, 20 * np.log10(np.abs(x).max() + 1e-6)), fill=(230, 230, 230))
for i, s in enumerate(sheets):
    p = os.path.join(ROOT, ".pio", "sim", "sound_%s_%d.png" % (board, i)); s.save(p); print(p)
