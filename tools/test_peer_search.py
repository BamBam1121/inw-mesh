#!/usr/bin/env python3
"""Host test for patch_basechatmesh in tools/patch_meshcore.py.

1. Applies the patch to the real MeshCore BaseChatMesh.cpp (from .pio/libdeps,
   so build once first) and checks it applied cleanly.
2. Compiles the new searchPeersByHash against a small stand-in for BaseChatMesh
   and checks: a contact at the end of a 2000-entry table is found (stock code
   tried only the first 8 with the same key byte), favourites and the recently
   heard come first, ties keep table order, the list is capped and keeps the
   best when full, and out-of-range indexes are refused.

Needs g++ on PATH or PlatformIO's toolchain-gccmingw32.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


class FakeEnv:
    def subst(self, s):
        return s.replace("$PROJECT_DIR", str(ROOT))

    def AddBuildMiddleware(self, *a, **k):
        pass


def load_patch():
    ns = {"Import": lambda *_: None, "env": FakeEnv(), "__name__": "patch_meshcore"}
    exec(compile((ROOT / "tools/patch_meshcore.py").read_text(encoding="utf-8"),
                 "patch_meshcore.py", "exec"), ns)
    return ns


def find_gxx():
    gxx = shutil.which("g++")
    if gxx:
        return gxx
    pio = Path(os.path.expanduser("~/.platformio/packages/toolchain-gccmingw32/bin/g++.exe"))
    return str(pio) if pio.exists() else None


HARNESS = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
struct Identity { uint8_t pub_key[32];
  bool isHashMatch(const uint8_t* h) const { return pub_key[0] == *h; } };
struct ContactInfo { Identity id; uint8_t flags; uint32_t lastmod; };
#define N_MAX 2000
class BaseChatMesh { public:
  ContactInfo contacts[N_MAX]; int num_contacts = 0;
  int searchPeersByHash(const uint8_t* hash);
};
%(search)s
static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %%d: %%s\n", __LINE__, #c); fails++; } } while (0)

static BaseChatMesh m;
static void fill(int n, uint32_t seed) {
  srand(seed); m.num_contacts = n;
  for (int i = 0; i < n; i++) { memset(&m.contacts[i], 0, sizeof(ContactInfo));
    m.contacts[i].id.pub_key[0] = (uint8_t)(rand() & 0xFF); m.contacts[i].lastmod = 1000 + i; }
}
static int stockCount(uint8_t h) {   // what MeshCore's own search returned (cap 8, table order)
  int n = 0; for (int i = 0; i < m.num_contacts && n < 8; i++) if (m.contacts[i].id.pub_key[0] == h) n++; return n;
}
static bool stockHas(uint8_t h, int want) {
  int n = 0; for (int i = 0; i < m.num_contacts && n < 8; i++)
    if (m.contacts[i].id.pub_key[0] == h) { if (i == want) return true; n++; } return false;
}

int main() {
  // 1. 2000 contacts; 20 share byte 0x42; the newest (last in the table) DMs us.
  fill(2000, 7);
  for (int i = 0; i < 2000; i++) if (m.contacts[i].id.pub_key[0] == 0x42) m.contacts[i].id.pub_key[0] = 0x41;
  for (int k = 0; k < 20; k++) m.contacts[100 * k + 99].id.pub_key[0] = 0x42;
  uint8_t h = 0x42;
  CHECK(stockCount(h) == 8 && !stockHas(h, 1999));   // the bug: never tried before
  int n = m.searchPeersByHash(&h);
  CHECK(n == 20);
  CHECK(inwPeerSlot(0) == 1999);                     // newest heard is tried first
  for (int j = 1; j < n; j++) CHECK(m.contacts[inwPeerSlot(j - 1)].lastmod >= m.contacts[inwPeerSlot(j)].lastmod);

  // 2. a favourite heard long ago still goes before everyone else
  m.contacts[99].flags = 0x01; m.contacts[99].lastmod = 1;
  n = m.searchPeersByHash(&h);
  CHECK(n == 20 && inwPeerSlot(0) == 99 && inwPeerSlot(1) == 1999);

  // 3. ties keep table order
  for (int k = 0; k < 20; k++) { m.contacts[100 * k + 99].lastmod = 5; m.contacts[100 * k + 99].flags = 0; }
  n = m.searchPeersByHash(&h);
  for (int j = 0; j < n; j++) CHECK(inwPeerSlot(j) == 100 * j + 99);

  // 4. more matches than the cap: capped, and the most recently heard are kept
  fill(2000, 9);
  for (int i = 0; i < 200; i++) { m.contacts[i * 10].id.pub_key[0] = 0x07; m.contacts[i * 10].lastmod = (uint32_t)((i * 37) %% 200); }
  for (int i = 0; i < 2000; i++) if (i %% 10 && m.contacts[i].id.pub_key[0] == 0x07) m.contacts[i].id.pub_key[0] = 0x08;
  h = 0x07; n = m.searchPeersByHash(&h);
  CHECK(n == INW_PEER_MATCHES);
  for (int j = 0; j < n; j++) CHECK(m.contacts[inwPeerSlot(j)].lastmod == (uint32_t)(199 - j));

  // 5. no match, and indexes out of range
  fill(10, 3); for (int i = 0; i < 10; i++) m.contacts[i].id.pub_key[0] = 1;
  h = 2; CHECK(m.searchPeersByHash(&h) == 0);
  CHECK(inwPeerSlot(-1) == -1 && inwPeerSlot(INW_PEER_MATCHES) == -1);

  printf(fails ? "peer search: %%d FAILED\n" : "peer search: all checks passed\n", fails);
  return fails ? 1 : 0;
}
'''


def main():
    ns = load_patch()
    libs = sorted(ROOT.glob(".pio/libdeps/*/MeshCore/src/helpers/BaseChatMesh.cpp"))
    if not libs:
        raise SystemExit("MeshCore not fetched yet: build once (python -m platformio run -e t-lora-pager)")
    src = libs[0].read_text(encoding="utf-8").replace("\r\n", "\n")
    out = ns["patch_basechatmesh"](src)
    assert "matching_peer_indexes" not in out and "MAX_SEARCH_RESULTS" not in out, "old search left in"
    assert out.count("int BaseChatMesh::searchPeersByHash(") == 1
    assert out.count("inwPeerSlot(") == 4   # definition + 3 uses
    print("patch applies to %s" % libs[0].relative_to(ROOT))

    gxx = find_gxx()
    if not gxx:
        raise SystemExit("no g++ found; patch check passed, behaviour not tested")
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "peer_search.cpp"
        exe = Path(tmp) / "peer_search.exe"
        cpp.write_text(HARNESS % {"search": ns["PEER_SEARCH"]}, encoding="utf-8")
        env = dict(os.environ)
        env["PATH"] = str(Path(gxx).parent) + os.pathsep + env.get("PATH", "")
        subprocess.run([gxx, "-std=c++11", "-Wall", "-Wextra", "-Werror", "-O1", "-static", str(cpp), "-o", str(exe)],
                       check=True, env=env)
        print("harness compiles cleanly (-Wall -Wextra -Werror)")
        try:
            subprocess.run([str(exe)], check=True, env=env)
        except OSError as e:   # e.g. Windows Smart App Control blocks unsigned local .exe files
            raise SystemExit("could not run the harness here (%s); run this test on Linux/macOS or WSL with g++" % e)


if __name__ == "__main__":
    main()
