// MeshCore's IdentityStore, as far as src/dataio.cpp and the simulated node use it: the
// same file (public key, then private) written the same way.
#pragma once
#include <FS.h>
#include "node.h"
class IdentityStore {
  fs::FS* _fs;
  const char* _dir;
  String file(const char* name) const { return String(_dir) + "/" + name + ".id"; }
public:
  IdentityStore(fs::FS& fs, const char* dir) : _fs(&fs), _dir(dir) {}
  bool load(const char* name, mesh::LocalIdentity& id) {
    if (!_fs->exists(file(name))) return false;
    File f = _fs->open(file(name));
    const bool ok = f && f.read(id.pub_key, 32) == 32 && f.read(id.prv_key, 64) == 64;
    f.close();
    return ok;
  }
  bool save(const char* name, const mesh::LocalIdentity& id) {
    File f = _fs->open(file(name), "w", true);
    if (!f) return false;
    f.write(id.pub_key, 32);
    f.write(id.prv_key, 64);
    f.close();
    return true;                       // whatever the writes said, as MeshCore's does
  }
};
