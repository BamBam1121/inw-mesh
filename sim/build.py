"""Build the Squatch Mesh screen simulator for Windows (MinGW from PlatformIO).

The firmware's own screen code (src/) is compiled as-is. Only what talks to
hardware or the radio is replaced: sim/overlay (Arduino, file systems), sim/board
(the board headers), sim/replace (the mesh node, with sample data). src/ is copied
first so a replaced header wins over the original next to it.

usage: python sim/build.py           -> .pio/sim/squatch_sim_pager.exe
       (--pager, as in the T-Deck/M9 tree this comes from, is the only board here)

The storage code (dataio, history, settings...) is the firmware's too, on simulated flash,
SD card and settings storage: see sim/hw.h, and sim/resettest_on_laptop.sh to test it.
"""
import glob, os, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, ".pio", "sim")
# The board: its platformio.ini environment, and its folder under src/.
if "--tdeck" in sys.argv: sys.exit("the T-Deck and the M9 are in their own tree")
BOARD = "pager"
ENV = {"pager": "t-lora-pager", "tdeck": "t-deck", "m9": "thinknode-m9"}[BOARD]
SUFFIX = "" if BOARD == "m9" else "_" + BOARD
FROM = os.path.join(ROOT, "src")
SRC = os.path.join(OUT, "src" + SUFFIX)
OBJ = os.path.join(OUT, "obj" + SUFFIX)
GXX = os.path.expanduser(r"~\.platformio\packages\toolchain-gccmingw32\bin\g++.exe")
# Any environment's copy will do (all pin the same version): whichever this checkout has built.
LGFX = next((p for p in (os.path.join(ROOT, ".pio", "libdeps", e, "LovyanGFX", "src")
                         for e in (ENV, "t-lora-pager", "t-deck", "thinknode-m9", "thinknode-m9-dev")) if os.path.exists(p)), None)
if not LGFX:
    sys.exit("LovyanGFX isn't here yet: build any firmware environment once (pio run -e %s)" % ENV)

# The firmware files the simulator runs. Everything else is stubbed in sim/.
FIRMWARE = ["ui.cpp", "home.cpp", "games.cpp", "matches.cpp", "tableview.cpp", "camerashy.cpp", "gamesound.cpp", "quips.cpp", "regional.cpp", "settings.cpp", "history.cpp", "regions.cpp",
            "chats.cpp", "notify.cpp", "fx.cpp", "flow.cpp", "fx_motion.cpp", "fx_squatch.cpp", "fx_blocks.cpp", "fx_hero.cpp",
            "fx_aurora.cpp", "fx_halloween.cpp", "fx_squatchmas.cpp", "fx_virus.cpp", "bootscreen.cpp", "themestore.cpp",
            "dataio.cpp", "archive.cpp", "history_rescue.cpp", "selfcli.cpp"]
SIM = ["sim_stubs.cpp", "sim_main.cpp", "serve_net.cpp",
       "walk.cpp", "walk_probe.cpp", "walk_data.cpp", "walk_stubs.cpp", "walk_host.cpp",
       "hw_host.cpp", "hw_fs.cpp", "hw_nvs.cpp", "hw_node.cpp", "hw_events.cpp", "hw_test.cpp",   # simulated storage (hw.h)
       "games_demo.cpp", "shy_test.cpp", "lists_test.cpp", "match_test.cpp", "chan_test.cpp", "sound_test.cpp", "worn_test.cpp", "test_crash.cpp", "asked_test.cpp", "map_test.cpp", "faults_test.cpp"]
# The board's own screens (src/tdeck, src/m9); the pager build doesn't have them.
BOARD_UI = [] if BOARD == "pager" else ["dashboard.cpp", "hwcheck.cpp"]
# Firmware screens with more behind them (stubs in sim_stubs.cpp and walk_stubs.cpp).
SCREENS = ["contacts.cpp", "mapview.cpp", "settings_ui.cpp", "tools.cpp", "fieldtools.cpp"]

def fw_version():
    # The version the board's build stamps (platformio.ini), so screens show the real one.
    import re
    ini = open(os.path.join(ROOT, "platformio.ini"), encoding="utf-8").read()
    sec = ini.split("[env:%s]" % ENV, 1)[-1].split("\n[env:", 1)[0]
    m = re.search(r'FW_VERSION=\\"([^"\\]+)', sec) or re.search(r'FW_VERSION=\\"([^"\\]+)', ini)
    return m.group(1) if m else "sim"


FLAGS = ["-std=gnu++14", "-O1", "-w", "-DARDUINO=10819", "-DLGFX_USE_V1", "-DINW_SIM=1", "-DBOARD_ASYNC_PUSH=0",
         '-DFW_VERSION="%s"' % fw_version(), "-DMAX_CONTACTS=2000", "-DMAX_GROUP_CHANNELS=40",
         "-DTFT_ESPI_FONT2_DOLLAR=1"]          # as platformio.ini: "$" is a dollar, not a pound
FLAGS += {"pager": ["-DSIM_PAGER=1"], "tdeck": ["-DINW_TDECK=1"], "m9": ["-DINW_TDECK=1", "-DINW_M9=1"]}[BOARD]


def arduinojson():
    # Headers only, and only read: this checkout's copy, else one of the other worktrees'.
    for up in (ROOT, os.path.join(ROOT, "..", "*"), os.path.join(ROOT, "..", "..", "*")):
        hits = sorted(glob.glob(os.path.join(up, ".pio", "libdeps", "*", "ArduinoJson", "src")))
        if hits:
            return os.path.normpath(hits[0])
    sys.exit("ArduinoJson not found: build the firmware once (pio run -e t-deck)")


def check_boot_order():
    # sim/hw_node.cpp's boot() repeats the storage steps of main.cpp's setup() in their order.
    main = open(os.path.join(FROM, "main.cpp"), encoding="utf-8").read()
    steps = ["SPIFFS.begin(", "sdMount()", "ui_settings.restoreIfWiped(", "wipePending()", "wipeNow(", "importBeforeNode(",
             "history.begin()", "regions::begin()", "nodeBegin()", "keepEssentials", "importPrefsAfterNode("]
    at = main.find("\nvoid setup()")
    for s in steps:
        at = main.find(s, at + 1)
        if at < 0:
            print("WARNING: main.cpp's setup() no longer has %s after the step before it: update sim/hw_node.cpp" % s)
            return


FLAGS += ["-DARDUINOJSON_ENABLE_PROGMEM=0"]
INC = ["-I" + p for p in (SRC, os.path.join(ROOT, "sim", "board"), os.path.join(ROOT, "sim", "overlay"), LGFX, arduinojson(), os.path.join(ROOT, "sim", "wifi"))]
env = dict(os.environ, PATH=os.path.dirname(GXX) + os.pathsep + os.environ["PATH"])


if BOARD == "pager":
    FLAGS.append("-DSIM_OWN=1")
    SIM = [f for f in SIM if f not in ("walk.cpp",)]     # the walk is written round touch and the ball


def run(cmd):
    r = subprocess.run(cmd, env=env, capture_output=True, text=True)
    if r.returncode:
        errs = [l for l in (r.stdout + r.stderr).splitlines()
                if "error" in l or "undefined reference" in l or "multiple definition" in l or "cannot" in l]
        print("\n".join(errs[:40]) or (r.stdout + r.stderr)[-3000:])
        sys.exit(1)


def main():
    check_boot_order()
    os.makedirs(SRC, exist_ok=True); os.makedirs(OBJ, exist_ok=True)
    def sync(f):
        dst = os.path.join(SRC, os.path.basename(f))
        if not os.path.exists(dst) or open(f, "rb").read() != open(dst, "rb").read():
            shutil.copy(f, dst)            # dated now: what was built before it is stale
    for f in glob.glob(os.path.join(FROM, "*.cpp")) + glob.glob(os.path.join(FROM, "*.h")):
        if os.path.basename(f) not in os.listdir(os.path.join(ROOT, "sim", "replace")) + os.listdir(os.path.join(ROOT, "sim", "board")):
            sync(f)
    for f in glob.glob(os.path.join(ROOT, "sim", "replace", "*")):
        sync(f)
    if BOARD == "pager":                           # the real backlight, beside the board's stand-in: draws.h counts its pulses
        shutil.copy(os.path.join(FROM, "backlight.h"), os.path.join(SRC, "backlight_real.h"))
        shutil.copy(os.path.join(FROM, "keyboard.h"), os.path.join(SRC, "keyboard_real.h"))      # and its keyboard: shy_test.cpp
    for f in BOARD_UI:
        sync(os.path.join(ROOT, "src", BOARD, f))
        h = os.path.join(ROOT, "src", BOARD, f.replace(".cpp", ".h"))
        if os.path.exists(h):
            sync(h)
    # A board header the shared screens include by name (ui.h): the soft-edged canvas.
    if BOARD != "pager":
        sync(os.path.join(ROOT, "src", BOARD, "smooth_canvas.h"))
    objs = []
    lg = os.path.join(OBJ, "lgfx_v1.o")
    if not os.path.exists(lg):
        run([GXX] + FLAGS + INC + ["-c", os.path.join(LGFX, "lgfx", "v1", "lgfx_v1.cpp"), "-o", lg])
    objs.append(lg)
    gcc = GXX.replace("g++.exe", "gcc.exe")
    for c in glob.glob(os.path.join(LGFX, "lgfx", "**", "*.c"), recursive=True):   # fonts, PNG/JPEG/QR codecs
        o = os.path.join(OBJ, "lgfx_" + os.path.basename(c).replace(".c", ".o"))
        if not os.path.exists(o):
            print("cc", os.path.basename(c)); run([gcc, "-O1", "-w", "-I" + LGFX, "-c", c, "-o", o])
        objs.append(o)
    # Headers can change anything; if one did, rebuild everything, else just what changed.
    heads = glob.glob(os.path.join(SRC, "*.h")) + glob.glob(os.path.join(ROOT, "src", BOARD, "*.h")) + glob.glob(os.path.join(ROOT, "sim", "**", "*.h"), recursive=True)
    newest_h = max(os.path.getmtime(h) for h in heads)
    # The games' own code is taken in by their tests: those are old when it changed.
    INSIDE = {"games_demo.cpp": ["games.cpp", "camerashy.cpp"], "shy_test.cpp": ["camerashy.cpp"], "sound_test.cpp": ["gamepatches.h"], "faults_test.cpp": ["netwifi.cpp"]}
    def stale(src, o):
        if any(os.path.exists(o) and os.path.getmtime(o) < os.path.getmtime(os.path.join(SRC, f)) for f in INSIDE.get(os.path.basename(src), [])): return True
        return not os.path.exists(o) or os.path.getmtime(o) < max(os.path.getmtime(src), newest_h)
    for src in [os.path.join(SRC, f) for f in FIRMWARE + SCREENS + BOARD_UI if os.path.exists(os.path.join(SRC, f))] + [os.path.join(ROOT, "sim", f) for f in SIM]:
        o = os.path.join(OBJ, os.path.basename(src).replace(".cpp", ".o"))
        if stale(src, o):
            print("cc", os.path.basename(src)); run([GXX] + FLAGS + INC + ["-c", src, "-o", o])
        objs.append(o)
    exe = os.path.join(OUT, "squatch_sim" + SUFFIX + ".exe")
    # --wrap: every string drawn passes through walk.cpp first, to be checked while walking.
    text = "__ZN4lgfx2v18LGFXBase11draw_stringEPKciiNS0_9textdatum11textdatum_tEPKNS0_5IFontE"
    run([GXX] + objs + ["-o", exe, "-static", "-Wl,--wrap=__ms_vsnprintf", "-lws2_32"] + (["-Wl,--wrap=" + text[1:]] if "walk_probe.cpp" in SIM else []))   # ws2_32: the live mode's server (serve_net.cpp)
    print("built", exe)


main()
