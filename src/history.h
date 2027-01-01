// Message history. MeshCore keeps none on the node, so we do: a PSRAM ring
// persisted as an append-only log (one small write per message instead of
// rewriting the store, which on SPIFFS stalls the radio loop).
//
// Conversations are keyed by 6 stable bytes: a contact's key prefix or a
// channel's secret prefix, since channel slots can be reordered.

#pragma once
#include <Arduino.h>
#include <SPIFFS.h>

enum : uint8_t { CONV_CONTACT = 1, CONV_CHANNEL = 2 };
enum : uint8_t { ST_RECV = 0, ST_SENDING, ST_SENT, ST_DELIVERED, ST_FAILED };
enum : uint8_t { HF_OUT = 1, HF_MENTION = 2, HF_ROOM = 4 };

struct ConvKey {
  uint8_t type = 0;
  uint8_t id[6] = {0};
  bool operator==(const ConvKey& o) const { return type == o.type && !memcmp(id, o.id, 6); }
  bool valid() const { return type != 0; }
  static ConvKey contact(const uint8_t* pub) { ConvKey k; k.type = CONV_CONTACT; memcpy(k.id, pub, 6); return k; }
  static ConvKey channel(const uint8_t* secret) { ConvKey k; k.type = CONV_CHANNEL; memcpy(k.id, secret, 6); return k; }
};

// The layout written as an 'M' record before paths were stored. Kept so an
// existing hist.log still loads; new messages are written as 'N' records.
struct HistMsgV1 {
  uint32_t id;
  ConvKey  conv;
  uint8_t  flags;
  uint8_t  status;
  uint8_t  hops;
  int8_t   snr4;
  uint8_t  repeats;
  uint8_t  attempts;
  uint16_t rtt10;
  uint32_t ts;
  char     sender[24];
  char     text[160];
};

struct HistMsg {
  uint32_t id;
  ConvKey  conv;
  uint8_t  flags;
  uint8_t  status;
  uint8_t  hops;          // 0xFF = direct / unknown
  int8_t   snr4;
  uint8_t  repeats;       // repeaters heard re-sending our post
  uint8_t  attempts;
  uint16_t rtt10;         // ack round trip, 10 ms units
  uint32_t ts;            // epoch, our clock at receipt / send
  char     sender[24];
  char     text[160];
  // Which repeaters carried it, the first byte of each one's key, oldest hop first.
  // Only for received messages; the full hashes are in History::route().
  uint8_t  path[8];
  uint8_t  path_len;
};

// The repeaters behind a message, each by its full path hash (the first 1-3 bytes of
// its key, however many the mesh is using): 2 bytes pick out one repeater, where 1
// byte fits several in a big contact list. Received: the hops it came through, oldest
// first. Ours: every repeater seen in the copies of it heard coming back.
struct Route {
  static constexpr uint8_t MAX = 16;
  uint8_t sz;                 // bytes per hash
  uint8_t n;
  uint8_t h[MAX * 3];         // hash i at h + i * sz
};

#define HISTORY_HAS_REGIONS 1   // /hist_region.bin beside the log (history_rescue.cpp carries it)

class History {
public:
  static constexpr uint16_t CAP = 800;
  static constexpr uint8_t  READ_MAX = 96;

  void saveSides();               // routes and regions still waiting to be written
  void tidyTick(bool dark);      // from the loop
  void logBroken() { _wantTidy = _broken = true; }   // records missing from the file: write it all again
  void mendLog();                // ...now, before a restart or power off
  bool begin();
  uint32_t add(const ConvKey& k, uint8_t flags, uint8_t status, const char* sender,
               const char* text, uint32_t ts, uint8_t hops = 0xFF, int8_t snr4 = 0,
               const uint8_t* path = nullptr, uint8_t path_len = 0);
  HistMsg* find(uint32_t id);
  void setStatus(uint32_t id, uint8_t st, uint8_t attempts = 0xFF, uint16_t rtt10 = 0);
  void bumpRepeat(uint32_t id);
  // A received message's hops, or a copy of our post heard coming back through these
  // repeaters: n hashes of sz bytes each, in path order.
  void setRoute(uint32_t id, const uint8_t* hashes, uint8_t sz, uint8_t n);
  void heardVia(uint32_t id, const uint8_t* hashes, uint8_t sz, uint8_t n);
  const Route* route(uint32_t id);
  // The region a received flood came in on (GitHub issue #6), worked out as it arrived:
  // "" not known (sent by us, came direct, or older than this), REGION_PLAIN for a
  // plain unscoped flood, REGION_UNKNOWN for a region this device has no name for,
  // else the region's name. Kept in /hist_region.bin beside the history.
  static constexpr const char* REGION_PLAIN = "\x01";
  static constexpr const char* REGION_UNKNOWN = "\x02";
  static constexpr uint8_t REGION_LEN = 31;
  void setRegion(uint32_t id, const char* name);
  const char* region(uint32_t id);
  const Route* route(const HistMsg& m) { const Route* r = routeOf(&m); return r && r->n ? r : nullptr; }   // no search

  // Oldest first. Callers that walk a whole conversation should use collect().
  uint16_t collect(const ConvKey& k, uint32_t* ids, uint16_t max);
  HistMsg* last(const ConvKey& k);
  uint16_t count(const ConvKey& k);
  uint16_t unread(const ConvKey& k);
  uint16_t unreadMentions(const ConvKey& k);   // of those, the ones that @mention this node
  uint16_t totalUnread();
  bool     hasMention(const ConvKey& k);
  void markRead(const ConvKey& k);
  void markAllRead();
  uint32_t readMark(const ConvKey& k);   // id of the newest message seen in k (0 = none)
  void clearConv(const ConvKey& k);
  void clearAll();

  // Lost messages put back (history_rescue.cpp): every copy of the log on the device and
  // its SD card merged in, nothing doubled, chats cleared on purpose left cleared. Runs
  // at start-up when a copy has changed; requestRescue() makes the next start look again
  // whatever. rescued(): how many came back at this start.
  static void requestRescue();
  uint16_t rescued() const { return _rescued; }

  // Distinct conversations that have messages, most recent first.
  uint16_t conversations(ConvKey* out, uint16_t max);
  // The same with what a list shows of each, from one walk through the messages. Asked a chat
  // at a time (last, unread, hasMention) it was three walks a chat, a hundred for a full list,
  // on every message, status change and copy heard. Kept until something changes.
  struct Chat {
    ConvKey k;
    bool mention;                  // an unread one mentions this node
    uint16_t unread, mentions;     // mentions: of the unread ones
    uint32_t mark;                 // readMark
    HistMsg* last;
  };
  static constexpr uint16_t CHATS_MAX = 128;
  const Chat* chats(uint16_t& n);
  const Chat* chat(const ConvKey& k);      // nullptr: no messages

  uint32_t gen = 1;             // bumps on any change, for views to redraw
  uint16_t size() const { return _count; }

  HistMsg* at(uint16_t i) { return &_ring[(_head + CAP - _count + i) % CAP]; } // i: 0 oldest, to size() - 1

private:
  void appendRecord(char kind, const void* data, size_t len);
  void writeStatus(const HistMsg& m);
  void loadLog();
  void compact();
  bool writeWhole(bool giveWay = false);
  void sideDue(uint8_t which);
  uint8_t _side = 0;
  uint32_t _sideAt = 0;
  bool _wantTidy = false;           // write the log afresh when next in the dark
  bool _broken = false;             // logBroken(), and not written again yet
  uint32_t _tidyAt = 0;
  uint16_t rescue(bool force);
  void noteCleared(const ConvKey* k, uint32_t ts);
  uint16_t _rescued = 0;
  bool readUpTo(const ConvKey& k, uint32_t id);   // false: it was already
  void saveReads();
  void loadReads();
  // A number that is written down somewhere isn't given to a new message: with its own message
  // gone (a cleared chat, a lost end of the log) the new one would count as read, or show the
  // region and the route of the old one.
  void idTaken(uint32_t id) { if (id >= _nextId && id < 0xFFFF0000UL) _nextId = id + 1; }
  void loadRoutes();
  void saveRoutes();
  Route* routeOf(const HistMsg* m) { return _routes ? &_routes[m - _ring] : nullptr; }
  Route* _routes = nullptr;   // beside _ring, same index
  void loadRegions();
  void saveRegions();
  char* regionOf(const HistMsg* m) { return _rgn ? _rgn + (m - _ring) * REGION_LEN : nullptr; }
  char* _rgn = nullptr;       // REGION_LEN bytes each, beside _ring, same index

  Chat* _chats = nullptr;
  uint16_t _chatsN = 0;
  uint32_t _chatsGen = 0;

  HistMsg* _ring = nullptr;
  uint16_t _head = 0, _count = 0;
  uint32_t _nextId = 1;
  struct ReadMark { ConvKey k; uint32_t id; };
  ReadMark _reads[READ_MAX];
  uint8_t  _readCount = 0;
};

extern History history;
