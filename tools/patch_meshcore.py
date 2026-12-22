# PlatformIO pre-script: fixes to MeshCore's companion store, applied to copies
# in the build dir so the library itself stays untouched.
#
# DataStore.cpp
#   saveContacts/saveChannels truncated the live file and rewrote it in place, a
#   field at a time. On this 12 MB SPIFFS that is ~7500 tiny writes for 600
#   contacts (over 20 s, all of it on the UI loop), and a freeze or power loss
#   mid-way left a short file. Now the file is built in PSRAM (milliseconds) and
#   a background task writes "<name>.tmp" and swaps it in, so the UI never waits
#   on flash. src/dataio.cpp resolves a leftover .tmp at boot.
#
# MyMesh.cpp
#   A contact change scheduled a save 5 s later and every further change pushed
#   it back. Now the first change schedules one save SAVE_BATCH_MS out and later
#   changes join it. It was 6 h while saves froze the UI, which is how contacts
#   heard since the last save got lost to resets; with background writes it is
#   2 minutes. app::reboot(), flash mode and the USB "save" flush it. A routine save
#   that would bring nothing but new "last heard" times is put off (src/store_writer.h).
#
# Mesh.cpp
#   Advert signatures are checked by a task on the other core. See patch_mesh.
#
# BaseChatMesh.cpp
#   An incoming DM, ack or path return names its sender by one byte of their key.
#   searchPeersByHash() kept only the first 8 contacts (MAX_SEARCH_RESULTS) with
#   that byte, in table order, and only those are tried. With 2000 contacts that
#   is ~8 per byte, so a contact added recently (end of the table) was never tried
#   and its DMs, acks and paths were dropped without a trace. Now every match is
#   kept (up to INW_PEER_MATCHES) and favourites and the most recently heard go
#   first, so the right one is usually the first one tried. See patch_basechatmesh.

import os
import re

Import("env")  # noqa: F821

SAVE_BATCH_MS = 2 * 60 * 1000
ROUTINE_SAVE_MS = 20 * 60 * 1000   # adverts and path changes: see patch_mymesh

# The writer itself, C++ in a file of its own: it goes into DataStore.cpp as it is.
HELPER = open(os.path.join(env.subst("$PROJECT_DIR"), "src", "store_writer.h"), encoding="utf-8").read()  # noqa: F821


def patch_save(src, name, path, label):
    start = src.index("void DataStore::%s(" % name)
    end = src.index("\n}\n", start) + 3
    body = src[start:end]
    body = body.replace('File file = openWrite(_getContactsChannelsFS(), "%s");' % path,
                        'InwBufFile file("%s");\n'
                        '  bool inw_ok = true;' % path, 1)
    body = body.replace("if (!success) break; // write failed",
                        "if (!success) { inw_ok = false; break; } // write failed")
    body = re.sub(r"file\.close\(\);\n  \}\n\}\n$",
                  'file.submit(inw_ok);\n  }\n}\n', body)
    return src[:start] + body + src[end:]


def patch_load(src):
    """A short read before the end of /contacts3 used to end the load as if it were
    EOF. The shortened list then got saved back, losing every contact after the
    hiccup. Retry the record, then skip only that record, and stop at the real end."""
    start = src.index("void DataStore::loadContacts(")
    end = src.index("\n}\n", start) + 3
    body = src[start:end]
    old_loop = "      bool full = false;\n      while (!full) {\n"
    old_eof = "        if (!success) break; // EOF\n"
    old_open = 'File file = openRead(_getContactsChannelsFS(), "/contacts3");'
    if body.count(old_loop) != 1 or body.count(old_eof) != 1 or body.count(old_open) != 1:
        raise SystemExit("patch_meshcore.py: DataStore::loadContacts changed upstream, patch did not apply")
    body = body.replace(old_open, 'InwReadFile file("/contacts3", [&] { return openRead(_getContactsChannelsFS(), "/contacts3"); });')
    body = body.replace(old_loop,
                        "      bool full = false;\n"
                        "      uint8_t inw_retries = 0;\n"
                        "      while (!full) {\n"
                        "        const size_t inw_rec = file.position();\n")
    body = body.replace(old_eof,
                        "        if (!success) {\n"
                        "          if (inw_rec + 152 <= file.size() && inw_retries++ < 3) { file.seek(inw_rec); continue; }\n"
                        "          if (inw_rec + 152 <= file.size()) {\n"
                        "            Serial.printf(\"[store] unreadable contact record at %u, skipped\\n\", (unsigned)inw_rec);\n"
                        "            inw_retries = 0; file.seek(inw_rec + 152); continue;\n"
                        "          }\n"
                        "          break; // the real end of the file\n"
                        "        }\n"
                        "        inw_retries = 0;\n")
    # What is on flash, for telling a save that would only bring new "last heard" times.
    old_close = "      file.close();\n"
    if body.count(old_close) != 1:
        raise SystemExit("patch_meshcore.py: DataStore::loadContacts changed upstream, patch did not apply")
    body = body.replace(old_close, "      if (file.buf) inwNoteContacts(file.buf, file.len);   // INW\n" + old_close)
    return src[:start] + body + src[end:]


def patch_start_reads(src):
    """The start's own reads. Each one asked for its file by name two to four times, and a name
    is a search of the whole store: some 2 s of a start with 2000 contacts went on 13 of them
    (measured: "radio" 3.0 s, of which the radio itself 0.1 s). storeSlurp() opens by the page
    the start's one listing gave. Whatever it can't read whole goes the old way: a key that
    can't be read must never be taken for no key, or MeshCore makes a new one."""
    def once(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise SystemExit("patch_meshcore.py: DataStore start-up reads changed upstream, patch did not apply: " + old[:50])
        src = src.replace(old, new)
    # SPIFFS has no folders: this only searched the store for one, twice.
    once('  _fs->mkdir("/bl");\n', '')
    once('  return identity_store.load("_main", identity);\n',
         '  { size_t n = 0;\n'
         '    uint8_t* b = storeSlurp("/identity/_main.id", n);\n'
         '    if (b && n >= PUB_KEY_SIZE + PRV_KEY_SIZE) {\n'
         '      InwMemStream s(b, n);\n'
         '      const bool ok = identity.readFrom(s);\n'
         '      memset(b, 0, n); free(b);\n'
         '      if (ok) return true;\n'
         '    } else free(b); }\n'
         '  return identity_store.load("_main", identity);\n')
    once('void DataStore::loadPrefs(NodePrefs& prefs) {\n',
         'void DataStore::loadPrefs(NodePrefs& prefs) {\n'
         '  { size_t n = 0;\n'
         '    if (uint8_t* b = storeSlurp("/prefs.json", n)) {\n'
         '      InwMemStream s(b, n);\n'
         '      prefs.loadSerial(s);\n'
         '      free(b);\n'
         '      return;\n'
         '    } }\n')
    once('    File file = openRead(_getContactsChannelsFS(), "/channels2");\n',
         '    InwReadFile file("/channels2", [&] { return openRead(_getContactsChannelsFS(), "/channels2"); });\n')
    return src


def patch_datastore(src):
    anchor = src.index("static File openWrite(")
    anchor = src.index("\n}\n", anchor) + 3
    src = src[:anchor] + HELPER + src[anchor:]
    src = patch_save(src, "saveContacts", "/contacts3", "saving contacts")
    src = patch_save(src, "saveChannels", "/channels2", "saving channels")
    src = patch_load(src)
    src = patch_start_reads(src)
    # Advert blobs (ESP32 branch: one file per contact under /bl): writes go to
    # the background writer; reads see a queued write before the file.
    old_put = "  File f = openWrite(_fs, path);\n  if (f) {\n    int n = f.write(src_buf, len);"
    old_get = "  if (_fs->exists(path)) {\n    File f = openRead(_fs, path);"
    if src.count(old_put) != 1 or src.count(old_get) != 1:
        raise SystemExit("patch_meshcore.py: DataStore blob functions changed upstream, patch did not apply")
    src = src.replace(old_put, "  if (inwQueueBlob(_fs, path, src_buf, len)) return true;   // INW: written in the background\n" + old_put)
    src = src.replace(old_get, "  { const int q = inwQueuedBlob(path, dest_buf); if (q >= 0) return (uint8_t)q; }   // INW: not on flash yet\n" + old_get)
    # Prefs: serialize into memory, write in the background (falls back to the
    # direct write if memory or the queue says no).
    old_prefs = ('bool DataStore::savePrefs(NodePrefs& _prefs) {\n'
                 '  File file = openWrite(_fs, "/prefs.json");\n')
    if src.count(old_prefs) != 1:
        raise SystemExit("patch_meshcore.py: DataStore::savePrefs changed upstream, patch did not apply")
    src = src.replace(old_prefs,
                      'bool DataStore::savePrefs(NodePrefs& _prefs) {\n'
                      '  {  // INW: built in PSRAM, written by the background task\n'
                      '    InwStreamBuf buf;\n'
                      '    if (_prefs.saveSerial(buf) && !buf.bad && inwQueueReplace("/prefs.json", buf.data, buf.len)) return true;\n'
                      '  }\n'
                      '  File file = openWrite(_fs, "/prefs.json");\n')
    d = src.index("bool DataStore::deleteBlobByKey(", src.index(old_put))
    old_del = "  _fs->remove(path);"
    e = src.index(old_del, d)
    # With the contact list full every new node pushes out the oldest, and deleting its
    # file here, on the loop, was a stall of a second each time (T-Deck, 2026-12-21).
    src = src[:e] + ("  if (inwQueueBlob(_fs, path, nullptr, 0)) return true;   // INW: deleted in the background\n"
                     "  inwDropBlob(path);   // INW: a queued write would recreate it\n") + src[e:]
    if src.count("file.submit(") != 2 or src.count("InwBufFile file(") != 2 or src.count("inw_ok = false; break;") != 2:
        raise SystemExit("patch_meshcore.py: DataStore.cpp changed upstream, patch did not apply")
    return src


def patch_sleep_deadline(src):
    # Keep hasPendingWork's existing meaning for every official caller. Publish
    # its private contacts deadline to the app on the same main-loop thread.
    old = ("bool MyMesh::hasPendingWork() const {\n"
           "  return _mgr->getOutboundTotal() > 0 || dirty_contacts_expiry != 0;\n}")
    new = ("bool MyMesh::hasPendingWork() const {\n"
           "  inwNoteContactSaveDeadline(dirty_contacts_expiry);\n"
           "  return _mgr->getOutboundTotal() > 0 || dirty_contacts_expiry != 0;\n}")
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: contacts sleep deadline hook did not apply")
    return src.replace(old, new)


def patch_mymesh(src):
    # Two kinds of contact change. Routine churn - a known node's advert, a new
    # path to someone, a sync_since bump - happens every few seconds on a busy
    # mesh with 1500 contacts, and each one used to schedule a rewrite of the whole
    # 230 KB file two minutes out, so it was rewritten every two minutes, ~28 s of
    # flash writes each time, freezing PSRAM (and the screen) while it ran. That
    # now waits 20 minutes. Anything someone did (add, edit, remove, reset a path)
    # still saves within 2 minutes, pulling a pending routine save in with it.
    # Power off, restart and a flat battery always save whatever is pending.
    src = re.sub(r"#define LAZY_CONTACTS_WRITE_DELAY\s+\d+",
                 ("#define LAZY_CONTACTS_WRITE_DELAY       %d\n"
                  "#define INW_ROUTINE_SAVE_MS             %d\n"
                  "#define INW_SAVE_ROUTINE() do { if (!dirty_contacts_expiry) "
                  "dirty_contacts_expiry = futureMillis(INW_ROUTINE_SAVE_MS); } while (0)\n"
                  "#define INW_SAVE_SOON() do { unsigned long inw_s = futureMillis(LAZY_CONTACTS_WRITE_DELAY); "
                  "if (!dirty_contacts_expiry || (long)(dirty_contacts_expiry - inw_s) > 0) "
                  "dirty_contacts_expiry = inw_s; } while (0)") % (SAVE_BATCH_MS, ROUTINE_SAVE_MS), src)
    old = "dirty_contacts_expiry = futureMillis(LAZY_CONTACTS_WRITE_DELAY);"
    n = src.count(old)
    routine = [
        (r"if \(!is_new\) dirty_contacts_expiry = futureMillis\(LAZY_CONTACTS_WRITE_DELAY\);",
         "if (!is_new) INW_SAVE_ROUTINE();"),
        (r"(// NOTE: app may not be connected\s*\n\s*)dirty_contacts_expiry = futureMillis\(LAZY_CONTACTS_WRITE_DELAY\);",
         r"\1INW_SAVE_ROUTINE();"),
        (r"(// from\.sync_since change needs to be persisted\s*\n\s*)dirty_contacts_expiry = futureMillis\(LAZY_CONTACTS_WRITE_DELAY\);",
         r"\1INW_SAVE_ROUTINE();"),
    ]
    for pat, rep in routine:
        src, k = re.subn(pat, rep, src)
        if k != 1:
            raise SystemExit("patch_meshcore.py: MyMesh.cpp routine save site changed upstream: " + pat[:40])
    src = src.replace(old, "INW_SAVE_SOON();")
    if n < 5 or str(SAVE_BATCH_MS) not in src or src.count("INW_SAVE_ROUTINE();") != 3:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp changed upstream, patch did not apply")
    # (Saves used to be held until the screen was off, because they froze the UI.
    # They are written in the background now, so they go when they come due.)
    # One in which contacts were only heard again is looked at once more 20 minutes on
    # (inwOnlyHeard in src/store_writer.h).
    old_lazy = ("  if (dirty_contacts_expiry && millisHasNowPassed(dirty_contacts_expiry)) {\n"
                "    saveContacts();\n"
                "    dirty_contacts_expiry = 0;\n")
    if src.count(old_lazy) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp lazy save changed upstream, patch did not apply")
    src = src.replace(old_lazy,
                      "  if (dirty_contacts_expiry && millisHasNowPassed(dirty_contacts_expiry)) {\n"
                      "    inwRoutineSave(true);\n"
                      "    saveContacts();\n"
                      "    inwRoutineSave(false);\n"
                      "    dirty_contacts_expiry = inwRoutineSaved() ? 0 : futureMillis(INW_ROUTINE_SAVE_MS);\n")
    # The device-info frame carries MAX_CONTACTS / 2 in one byte; past 510 it
    # wraps (1000 read as 488, 2000 as 464). Cap it instead.
    old = "out_frame[i++] = MAX_CONTACTS / 2;"
    if old in src:
        src = src.replace(old, "out_frame[i++] = (MAX_CONTACTS / 2) > 255 ? 255 : (MAX_CONTACTS / 2);")
    # Bluetooth pairing PIN. Without MeshCore's DISPLAY_CLASS (our UI is our own),
    # every pager fell back to the well-known 123456, so anyone in radio range could
    # pair and read or send messages. Give each pager its own random PIN the first
    # time, saved so a paired phone keeps working; Settings > Bluetooth shows it.
    old = "_active_ble_pin = BLE_PIN_CODE; // otherwise static pin"
    if src.count(old) != 2:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp BLE pin code changed upstream, patch did not apply")
    src = src.replace(old, "_prefs.ble_pin = 100000 + (esp_random() % 900000); savePrefs(); "
                           "_active_ble_pin = _prefs.ble_pin; // INW: per-pager random PIN, not 123456")
    # Path hash size defaults to 2 bytes (mode 1). MeshCore's default is 1 byte,
    # which collides on a mesh this size. Only the default: a saved choice, or one
    # made from the phone app, still wins when prefs load over it.
    old = "_prefs.tx_power_dbm = LORA_TX_POWER;"
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp prefs defaults changed upstream, patch did not apply")
    src = src.replace(old, old + " _prefs.path_hash_mode = 1; // INW: 2-byte path hashes")
    # Region scopes: while a command from the phone app is handled, what the node
    # sends is the app's and takes the app's scope, exactly as MeshCore does; the
    # rest of the time it follows this firmware's own settings (src/regions.h,
    # InwNode::sendFloodScoped). The app's scope override would otherwise stay
    # set and ride along on the pager's own messages after the app goes away.
    old = "    handleCmdFrame(len);\n  } else if (_iter_started"
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp command frame call changed upstream, patch did not apply")
    src = src.replace(old, "    inwAppFrame(true); handleCmdFrame(len); inwAppFrame(false);   // INW: the app's sends\n"
                           "  } else if (_iter_started")
    # GitHub issue #9: the adverts MeshCore builds itself (the zero-hop advert, the app's
    # "send advert", the timed ones) carry the position rounded to Settings > position
    # accuracy, the same as InwNode::advertFlood (src/main.cpp inwLocShare).
    old = "createSelfAdvert(_prefs.node_name, sensors.node_lat, sensors.node_lon)"
    if src.count(old) < 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp self advert changed upstream, patch did not apply")
    src = src.replace(old, "createSelfAdvert(_prefs.node_name, inwLocLat(), inwLocLon())")
    # The clock after a restart: MeshCore sets it to "newest contact change + 1 s" on every
    # start, even over a right time just read from the pager's clock chip - and that write
    # goes on into the chip (target.h onSet), so the pager came back up to whenever a
    # contact last changed, minutes or days ago (help desk, pager 1.2.8, 2026-10-12;
    # reproduced 2026-10-16: 25 minutes back after the reset button, Wi-Fi off). Now it
    # only ever moves the clock forward: a real time already set is kept.
    old = "  bootstrapRTCfromContacts();\n"
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp clock bootstrap changed upstream, patch did not apply")
    src = src.replace(old,
        "  { const uint32_t inw_t0 = getRTCClock()->getCurrentTime();   // INW: forward only\n"
        "    bootstrapRTCfromContacts();\n"
        "    if (inw_t0 > 1735689600UL && getRTCClock()->getCurrentTime() < inw_t0) getRTCClock()->setCurrentTime(inw_t0); }\n")
    # An answer as long as a packet carries (172 bytes past its tag) is up to 4 more than the
    # frame it is handed to the phone in: they went over whatever stands behind it in memory
    # (sim/rx_test.cpp).
    old = ("    memcpy(&out_frame[i], &data[4], len - 4);\n"
           "    i += (len - 4);\n")
    if src.count(old) != 3:
        raise SystemExit("patch_meshcore.py: MyMesh.cpp answers for the phone changed upstream, patch did not apply")
    src = src.replace(old, "    { const int inw_n = min((int)len - 4, MAX_FRAME_SIZE - i); memcpy(&out_frame[i], &data[4], inw_n); i += inw_n; }   // INW: no more than fits\n")
    old = '#include "MyMesh.h"\n'
    if not src.startswith(old):
        raise SystemExit("patch_meshcore.py: MyMesh.cpp includes changed upstream, patch did not apply")
    src = old + ("void inwAppFrame(bool on);   // INW: src/node.cpp\n"
                 "void inwNoteContactSaveDeadline(unsigned long at);   // INW: sleep scheduler\n"
                 "void inwRoutineSave(bool on); bool inwRoutineSaved();   // INW: src/store_writer.h\n"
                 "double inwLocLat(); double inwLocLon();   // INW: src/main.cpp, rounded position\n") + src[len(old):]
    return patch_sleep_deadline(src)


def patch_radiolib_wrappers(src):
    # The radio raises DIO1 for "packet received" / "send finished", and its rising
    # edge sets a private flag here. If that edge is ever missed (seen with ECO's light
    # sleep, and the same "deaf until reboot" was reported before ECO existed), DIO1
    # stays high, no new edge ever comes, and receive waits for ever. These let the
    # app see the flag and set it (src/main.cpp radioIrqWatch).
    old = '#include "RadioLibWrappers.h"\n'
    if src.count(old) != 1:
        raise SystemExit("patch_meshcore.py: RadioLibWrappers.cpp include changed upstream, patch did not apply")
    src = src.replace(old, '#include <helpers/radiolib/RadioLibWrappers.h>\n')
    marker = "void RadioLibWrapper::begin() {"
    if src.count(marker) != 1:
        raise SystemExit("patch_meshcore.py: RadioLibWrapper::begin changed upstream, patch did not apply")
    hooks = ("// INW: see patch_radiolib_wrappers in tools/patch_meshcore.py\n"
             "bool inwRadioFlagPending() { return (state & STATE_INT_READY) != 0; }\n"
             "void inwRadioKick() { state |= STATE_INT_READY; }\n"
             "// The chip was found in standby while state says RX: idle makes recvRaw start receive.\n"
             "void inwRadioSetIdle() { if ((state & ~STATE_INT_READY) == STATE_RX) state = STATE_IDLE; }\n"
             "// What MeshCore thinks the radio is doing (0 idle, 1 rx, 3 sending; +16 flag pending).\n"
             "unsigned char inwRadioState() { return state; }\n\n")
    return src.replace(marker, hooks + marker)


INW_PEER_MATCHES = 64   # 2000 contacts / 256 key bytes = ~8 per byte; 64 is far past any real tail

PEER_SEARCH = r'''// --- INW: every same-byte contact is a candidate, best first (tools/patch_meshcore.py) ---
// A DM/ack/path names its sender by one key byte. Stock MeshCore kept the first
// 8 contacts with that byte, in table order, so with ~2000
// contacts a recently added one was never tried and its messages were dropped.
// Mesh::onRecvPacket tries the list in order and stops at the first whose secret
// checks out, so favourites and the most recently heard (lastmod, our clock) go
// first: the sender is nearly always tried first, which keeps the cost (one
// key exchange per contact per boot, cached in ContactInfo, plus a MAC check
// per try) and the chance of a 2-byte MAC matching the wrong contact low.
#define INW_PEER_MATCHES %d
static int inw_peer_matches[INW_PEER_MATCHES];   // contact indexes, best first

static bool inwPeerBefore(const ContactInfo& a, const ContactInfo& b) {
  bool fa = (a.flags & 0x01) != 0, fb = (b.flags & 0x01) != 0;   // 0x01 = favourite
  if (fa != fb) return fa;
  return a.lastmod > b.lastmod;
}

static int inwPeerSlot(int idx) {
  return (idx >= 0 && idx < INW_PEER_MATCHES) ? inw_peer_matches[idx] : -1;
}

int BaseChatMesh::searchPeersByHash(const uint8_t* hash) {
  int n = 0;
  for (int i = 0; i < num_contacts; i++) {
    if (!contacts[i].id.isHashMatch(hash)) continue;
    int at = n;   // sorted insert; ties keep table order
    while (at > 0 && inwPeerBefore(contacts[i], contacts[inw_peer_matches[at - 1]])) at--;
    if (at >= INW_PEER_MATCHES) continue;   // full, and worse than every kept one
    int last = (n < INW_PEER_MATCHES) ? n++ : INW_PEER_MATCHES - 1;   // full: the worst drops off
    for (int k = last; k > at; k--) inw_peer_matches[k] = inw_peer_matches[k - 1];
    inw_peer_matches[at] = i;
  }
  return n;
}
''' % INW_PEER_MATCHES


def patch_basechatmesh(src):
    # See the BaseChatMesh.cpp note at the top. matching_peer_indexes is a private
    # array of MAX_SEARCH_RESULTS (8) in BaseChatMesh.h, which a build middleware
    # can't resize (headers aren't build nodes), so the .cpp keeps its own list.
    # Every use of the old array is in this file; the patch fails loudly if not.
    pat = re.compile(r"int BaseChatMesh::searchPeersByHash\(const uint8_t\* hash\) \{\n"
                     r".*?\n\}\n", re.S)
    if len(pat.findall(src)) != 1 or "MAX_SEARCH_RESULTS" not in pat.search(src).group(0):
        raise SystemExit("patch_meshcore.py: BaseChatMesh::searchPeersByHash changed upstream, patch did not apply")
    src = pat.sub(lambda m: PEER_SEARCH, src)
    uses = re.findall(r"matching_peer_indexes\[(\w+)\]", src)
    if sorted(uses) != ["peer_idx", "sender_idx", "sender_idx"]:
        raise SystemExit("patch_meshcore.py: BaseChatMesh uses of matching_peer_indexes changed upstream (%r), patch did not apply" % uses)
    src = re.sub(r"matching_peer_indexes\[(\w+)\]", r"inwPeerSlot(\1)", src)
    # A contact being imported: its advert is handled as if just heard and let go in the next
    # line, so its signature is checked right there (patch_mesh).
    old = "    onRecvPacket(_pendingLoopback);  // loop-back, as if received over radio\n"
    if src.count(old) != 1 or src.count("onRecvPacket(") != 1:
        raise SystemExit("patch_meshcore.py: BaseChatMesh loop-back changed upstream, patch did not apply")
    src = src.replace(old, "    inwVerifyInline(true); " + old.strip() + "\n    inwVerifyInline(false);\n")
    marker = "int BaseChatMesh::searchPeersByHash("
    src = src.replace(marker, "void inwVerifyInline(bool on);   // INW: Mesh.cpp\n" + marker, 1)
    return src


# An advert is signed, and checking the signature is some 0.1 s of arithmetic at 240 MHz and
# 0.2 s and more at the 80 MHz of a dark screen: per advert, on the loop, with the radio, the
# keys and the drawing all waiting. It needs nothing but the packet, so a task on the other
# core does it and the loop takes the packet up again when it's done.
ADVERT_TASK = r'''#include <Arduino.h>
namespace mesh {
// --- INW: the advert signature check, off the loop (tools/patch_meshcore.py) ---
struct InwVerify {
  Packet* pkt; Identity id; uint8_t sig[SIGNATURE_SIZE];
  uint8_t msg[PUB_KEY_SIZE + 4 + MAX_ADVERT_DATA_SIZE]; int len; bool ok;
};
static InwVerify inw_v;
static volatile uint8_t inw_vs = 0;     // 0 free, 1 being checked, 2 checked
static TaskHandle_t inw_vt = nullptr;
static bool inw_inline = false;         // a contact being imported: its packet is let go right after

static void inwVerifyTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (inw_vs != 1) continue;
    inw_v.ok = inw_v.id.verify(inw_v.sig, inw_v.msg, inw_v.len);
    __sync_synchronize();
    inw_vs = 2;
  }
}

// false: check it here (the task has one already, or couldn't be made).
static bool inwVerifyLater(Packet* pkt, const Identity& id, const uint8_t* sig, const uint8_t* msg, int len) {
  if (inw_inline || inw_vs) return false;
  if (!inw_vt && xTaskCreatePinnedToCore(inwVerifyTask, "advert", 4096, nullptr, 1, &inw_vt, 0) != pdPASS) { inw_vt = nullptr; return false; }
  inw_v.pkt = pkt; inw_v.id = id; inw_v.len = len;
  memcpy(inw_v.sig, sig, SIGNATURE_SIZE);
  memcpy(inw_v.msg, msg, len);
  __sync_synchronize();
  inw_vs = 1;
  xTaskNotifyGive(inw_vt);
  return true;
}
}
void inwVerifyInline(bool on) { mesh::inw_inline = on; }
'''


def patch_mesh(src):
    def once(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise SystemExit("patch_meshcore.py: Mesh.cpp changed upstream, patch did not apply: " + old[:50])
        src = src.replace(old, new)
    once('#include "Mesh.h"\n', '#include <Mesh.h>\n' + ADVERT_TASK)
    once("          is_ok = id.verify(signature, message, msg_len);\n",
         "          if (inwVerifyLater(pkt, id, signature, message, msg_len)) return ACTION_MANUAL_HOLD;   // on in Mesh::loop()\n"
         "          is_ok = id.verify(signature, message, msg_len);\n")
    # A TRACE without its nine bytes of beginning (anyone can send one): the rest of it came out
    # as 247 bytes, and hashes were read from past the packet's end.
    once("    if (pkt->path_len < MAX_PATH_SIZE) {\n      uint8_t i = 0;\n      uint32_t trace_tag;\n",
         "    if (pkt->path_len < MAX_PATH_SIZE && pkt->payload_len >= 9) {   // INW\n      uint8_t i = 0;\n      uint32_t trace_tag;\n")
    # A path said to be longer than the packet it came in: what is left of the packet came out
    # below nothing, as some 200 bytes, and was read and copied from past its end (sim/rx_test.cpp).
    once("                uint8_t* path = &data[k]; k += hash_size*hash_count;\n",
         "                uint8_t* path = &data[k]; k += hash_size*hash_count;\n"
         "                if (k >= len) break;   // INW\n")
    # What the ADVERT case and Dispatcher::processRecvPacket do next, once the check is back.
    once("void Mesh::loop() {\n  Dispatcher::loop();\n",
         "void Mesh::loop() {\n  Dispatcher::loop();\n"
         "  if (inw_vs == 2) {   // INW\n"
         "    __sync_synchronize();\n"
         "    Packet* pkt = inw_v.pkt;\n"
         "    const Identity id = inw_v.id;\n"
         "    const bool ok = inw_v.ok;\n"
         "    inw_vs = 0;\n"
         "    DispatcherAction action = ACTION_RELEASE;\n"
         "    if (ok) {\n"
         "      uint32_t timestamp;\n"
         "      memcpy(&timestamp, &pkt->payload[PUB_KEY_SIZE], 4);\n"
         "      const int at = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;\n"
         "      int len = pkt->payload_len - at;\n"
         "      if (len > MAX_ADVERT_DATA_SIZE) len = MAX_ADVERT_DATA_SIZE;\n"
         "      onAdvertRecv(pkt, id, timestamp, &pkt->payload[at], len);\n"
         "      action = routeRecvPacket(pkt);\n"
         "    }\n"
         "    if (action == ACTION_RELEASE) _mgr->free(pkt);\n"
         "    else if (action != ACTION_MANUAL_HOLD) _mgr->queueOutbound(pkt, (action >> 24) - 1, futureMillis(action & 0xFFFFFF));\n"
         "  }\n")
    return src


def make_middleware(fname, fn):
    def middleware(env, node):
        src_path = node.srcnode().get_abspath()
        out_dir = os.path.join(env.subst("$BUILD_DIR"), "inw_patched")
        out_path = os.path.join(out_dir, fname)
        src = open(src_path, encoding="utf-8").read().replace("\r\n", "\n")
        src = fn(src)
        os.makedirs(out_dir, exist_ok=True)
        if not os.path.exists(out_path) or open(out_path, encoding="utf-8").read() != src:
            open(out_path, "w", encoding="utf-8").write(src)
        print("patch_meshcore.py: patched %s" % fname)
        return env.File(out_path)
    return middleware


env.AddBuildMiddleware(make_middleware("DataStore.cpp", patch_datastore), "*/companion_radio/DataStore.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("MyMesh.cpp", patch_mymesh), "*/companion_radio/MyMesh.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("RadioLibWrappers.cpp", patch_radiolib_wrappers), "*/radiolib/RadioLibWrappers.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("BaseChatMesh.cpp", patch_basechatmesh), "*/helpers/BaseChatMesh.cpp")  # noqa: F821
env.AddBuildMiddleware(make_middleware("Mesh.cpp", patch_mesh), "*/MeshCore/src/Mesh.cpp")  # noqa: F821
