#!/usr/bin/env python3
"""Do the changes to who a message is from (tools/patch_meshcore.py) still go onto the MeshCore
that was fetched? Needs one firmware build first. What they do is tested by the firmware's own
node with 2000 contacts:  sim/rx_on_laptop.sh peers   (RX_STOCK=1: the same without them)
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class FakeEnv:
    def subst(self, s):
        return s.replace("$PROJECT_DIR", str(ROOT))

    def AddBuildMiddleware(self, *a, **k):
        pass

    def subst(self, s):
        return s.replace("$PROJECT_DIR", str(ROOT))


def main():
    ns = {"Import": lambda *_: None, "env": FakeEnv(), "__name__": "patch_meshcore"}
    exec(compile((ROOT / "tools/patch_meshcore.py").read_text(encoding="utf-8"), "patch_meshcore.py", "exec"), ns)
    libs = sorted(ROOT.glob(".pio/libdeps/*/MeshCore/src"))
    if not libs:
        raise SystemExit("MeshCore not fetched yet: build once (python -m platformio run -e t-lora-pager)")
    read = lambda f: (libs[0] / f).read_text(encoding="utf-8").replace("\r\n", "\n")
    out = ns["patch_basechatmesh"](read("helpers/BaseChatMesh.cpp"))
    assert "matching_peer_indexes" not in out and "MAX_SEARCH_RESULTS" not in out, "old search left in"
    assert out.count("int BaseChatMesh::searchPeersByHash(") == 1
    ns["patch_mesh_keys"](ns["patch_mesh"](read("Mesh.cpp")))
    print("patch applies to %s" % libs[0].relative_to(ROOT))


if __name__ == "__main__":
    main()
