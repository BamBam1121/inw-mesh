"""Build the packet test (rx_test.cpp): the firmware's own node (src/node.cpp) on MeshCore as
the firmware builds it, tools/patch_meshcore.py's changes included, with random packets for a
radio. Needs one firmware build first, for MeshCore itself. Run it with sim/rx_on_laptop.sh.
RX_STOCK=1: without the search through all contacts with a sender's byte, to see that the test
of it ("peers") fails then.
"""
import glob, os, shutil, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, ".pio", "sim", "rx"); os.makedirs(OUT, exist_ok=True)
BIN = os.path.expanduser(r"~\.platformio\packages\toolchain-gccmingw32\bin")
FROM = os.path.join(ROOT, "src")
TREE, PAGER = ROOT, True
LIB = os.path.join(TREE, ".pio", "libdeps", "t-lora-pager" if PAGER else "t-deck")
MC, CR = os.path.join(LIB, "MeshCore"), os.path.join(LIB, "Crypto")

class Env:                       # patch_meshcore.py asks PlatformIO for one: only its functions are wanted
    def AddBuildMiddleware(self, *a): pass
    def subst(self, s): return s.replace("$PROJECT_DIR", TREE)
STOCK = os.environ.get("RX_STOCK") == "1"
P = {"Import": lambda *a: None, "env": Env()}
exec(open(os.path.join(TREE, "tools", "patch_meshcore.py"), encoding="utf-8").read(), P)
P["store"] = lambda src: src.replace("((fs::SPIFFSFS *)_fs)->format()", "false").replace("esp_err_t nvs_err = nvs_flash_erase()", "int nvs_err = 0").replace("nvs_err == ESP_OK", "!nvs_err")   # nothing is formatted here
P["mesh"] = lambda src: P["patch_mesh"](src).replace("//KEYS\n", "static void inwKeysWork() {}\n") if STOCK else P["patch_mesh_keys"](P["patch_mesh"](src))
P["chat"] = lambda src: "void inwVerifyInline(bool on);\n" + src if STOCK else P["patch_basechatmesh"](src)
def patched(path, fn):
    src = P[fn](open(os.path.join(MC, path), encoding="utf-8").read().replace("\r\n", "\n"))
    dst = os.path.join(OUT, os.path.basename(path))
    if not os.path.exists(dst) or open(dst, encoding="utf-8").read() != src: open(dst, "w", encoding="utf-8").write(src)
    return dst

SRC = [os.path.join(FROM, f) for f in ("node.cpp", "selfcli.cpp", "history.cpp", "regions.cpp", "regional.cpp") if os.path.exists(os.path.join(FROM, f))]
OWN = len(SRC)
SRC += [os.path.join(ROOT, "sim", f) for f in ("rx_test.cpp", "hw_host.cpp", "hw_fs.cpp", "hw_nvs.cpp", "rx/crypto_rng.cpp")]
SRC += [patched(*a) for a in (("examples/companion_radio/MyMesh.cpp", "patch_mymesh"), ("src/helpers/BaseChatMesh.cpp", "chat"), ("src/Mesh.cpp", "mesh"), ("examples/companion_radio/DataStore.cpp", "store"))]
SRC += [os.path.join(MC, f) for f in ("src/Dispatcher.cpp", "src/Identity.cpp", "src/Packet.cpp", "src/Utils.cpp")]
SRC += [os.path.join(MC, "src", "helpers", f + ".cpp") for f in ("AdvertDataHelpers", "TxtDataHelpers", "ConfigSerializer", "IdentityStore", "StaticPoolPacketManager", "TransportKeyStore")]
SRC += [os.path.join(CR, f + ".cpp") for f in ("AES128", "AESCommon", "BlockCipher", "Crypto", "Hash", "SHA256", "SHA512", "Ed25519", "Curve25519", "BigNumberUtil")]
SRC += [os.path.join(LIB, "CayenneLPP", "src", f) for f in ("CayenneLPP.cpp", "CayenneLPPPolyline.cpp")]
SRC += glob.glob(os.path.join(MC, "lib", "ed25519", "*.c"))
# The firmware's headers from a copy without the ones sim/board stands in for, as build.py does.
HEAD = os.path.join(OUT, "src"); os.makedirs(HEAD, exist_ok=True)
for f in glob.glob(os.path.join(FROM, "*.h")) + ([] if PAGER else [os.path.join(ROOT, "src", "tdeck", "smooth_canvas.h")]) + SRC[:OWN]:
    if not os.path.exists(os.path.join(ROOT, "sim", "board", os.path.basename(f))):
        d = os.path.join(HEAD, os.path.basename(f))
        if not os.path.exists(d) or open(f, "rb").read() != open(d, "rb").read(): shutil.copy(f, d)
SRC[:OWN] = [os.path.join(HEAD, os.path.basename(f)) for f in SRC[:OWN]]
INC = [os.path.join(ROOT, "sim", "rx"), HEAD, os.path.join(ROOT, "sim", "board"), os.path.join(MC, "src"), os.path.join(MC, "examples", "companion_radio"), os.path.join(MC, "lib", "ed25519"),
       os.path.join(ROOT, "sim", "overlay"), CR, os.path.join(LIB, "base64", "src"), os.path.join(LIB, "CayenneLPP", "src"), os.path.join(LIB, "ArduinoJson", "src"), os.path.join(LIB, "LovyanGFX", "src")]
# An index past the end of an array, or a copy past the end of one, ends the run on the spot.
FLAGS = ["-O1", "-g1", "-w", "-DARDUINO=10819", "-DINW_SIM=1", "-DSIM_PAGER=1" if PAGER else "-DINW_TDECK=1", "-DBOARD_ASYNC_PUSH=%d" % (not PAGER), "-DMAX_CONTACTS=2000", "-DMAX_GROUP_CHANNELS=40", "-DOFFLINE_QUEUE_SIZE=32", "-DLGFX_USE_V1",
         "-DARDUINOJSON_ENABLE_PROGMEM=0", '-DFW_VERSION="test"', '-DFIRMWARE_VERSION="test"', "-DRP2040_PLATFORM=1", "-DBLE_PIN_CODE=123456", "-DSIM_RX=1",
         "-fstack-protector-all", "-D_FORTIFY_SOURCE=2", "-fsanitize=bounds,object-size,null,return", "-fsanitize-undefined-trap-on-error", "-fno-strict-aliasing"]
env = dict(os.environ, PATH=BIN + os.pathsep + os.environ["PATH"])
heads = max(os.path.getmtime(h) for h in glob.glob(os.path.join(HEAD, "*.h")) + glob.glob(os.path.join(ROOT, "sim", "**", "*.h"), recursive=True))
objs, bad = [], 0
for s in SRC:
    o = os.path.join(OUT, os.path.basename(s) + ".o"); objs.append(o)
    if os.path.exists(o) and os.path.getmtime(o) > max(os.path.getmtime(s), heads): continue
    print("cc", os.path.basename(s))
    c = s.endswith(".c")
    r = subprocess.run([os.path.join(BIN, "gcc.exe" if c else "g++.exe")] + ([] if c else ["-std=gnu++14"]) + FLAGS + (["-URP2040_PLATFORM", "-DESP32"] if "DataStore" in s else []) + (["-include", os.path.join(ROOT, "sim", "rx", "copies.h")] if MC in s and not c or OUT in s else []) + ["-I" + i for i in INC] + ["-c", s, "-o", o], env=env, capture_output=True, text=True)
    if r.returncode: bad = 1; print("\n".join([l for l in r.stderr.splitlines() if "error" in l][:8]) or r.stderr[-800:])
if bad: sys.exit(1)
exe = os.path.join(ROOT, ".pio", "sim", "rx_test.exe")
r = subprocess.run([os.path.join(BIN, "g++.exe")] + objs + ["-o", exe, "-static", "-Wl,--wrap=__ms_vsnprintf", "-Wl,--wrap=ed25519_key_exchange", "-lssp"], env=env, capture_output=True, text=True)
if r.returncode:
    print("\n".join(sorted(set(l.split("undefined")[-1] if "undefined" in l else l for l in r.stderr.splitlines() if "undefined" in l or "multiple" in l or "cannot" in l)))[:5000] or r.stderr[-2000:]); sys.exit(1)
print("built", exe)
