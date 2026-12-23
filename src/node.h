// InwNode: MeshCore's companion node (examples/companion_radio MyMesh) with our
// hooks. Every override calls MyMesh first, so a phone on BLE sees exactly what
// stock firmware would send it; the on-device UI just listens in.

#pragma once
#include <Arduino.h>
#include <MyMesh.h>

// ---- what the UI gets told ---------------------------------------------------
enum class NodeEvent : uint8_t {
  DirectMsg, ChannelMsg, RoomMsg, NewContact, Delivered, Failed,
  LoginOk, LoginFail, Status, Telemetry, Trace, Discover, CliReply, ContactsChanged,
  Regions,
};

// Result of the last status request, RepeaterStats from simple_repeater.
struct RemoteStatus {
  bool     valid = false;
  uint8_t  pub[6] = {0};
  uint16_t battMv = 0, txQueue = 0;
  int16_t  noiseFloor = 0, lastRssi = 0, lastSnr4 = 0;
  uint32_t recv = 0, sent = 0, airSecs = 0, upSecs = 0;
  uint32_t sentFlood = 0, sentDirect = 0, recvFlood = 0, recvDirect = 0;
  uint32_t rtt = 0;
};

struct TraceResult {
  bool     valid = false;
  uint8_t  hops = 0;
  int8_t   snr4[16] = {0};      // per hop, x4
  uint8_t  hashes[16] = {0};
  int8_t   finalSnr4 = 0;
  uint32_t rtt = 0;
};

struct DiscoverHit {
  uint8_t  pub[32];
  uint8_t  type;
  int8_t   theirSnr4;           // how they heard us
  int8_t   ourSnr4;             // how we heard them
  int16_t  rssi;
  uint32_t at;                  // millis
};

struct PacketLogEntry {
  uint32_t at;                  // millis
  uint8_t  payloadType, routeType, hops, len;
  int8_t   snr4;
  int16_t  rssi;
  bool     tx;
};

// One outgoing DM awaiting its ACK.
struct PendingDM {
  bool     used = false;
  uint8_t  pub[32];
  uint32_t histId = 0;
  uint32_t ts = 0;              // the message timestamp: kept across retries so the
                                // recipient sees one message, not three
  uint32_t acks[4] = {0};       // one expected ack per attempt
  uint8_t  attempt = 0;
  uint32_t sentAt = 0, deadline = 0;
};

class InwNode : public MyMesh {
  int _idlePacketCount = 0;     // free pool at construction, before any RX/TX

public:
  InwNode(mesh::Radio& radio, mesh::RNG& rng, mesh::RTCClock& rtc,
          SimpleMeshTables& tables, DataStore& store);

  uint32_t sleepBudgetMs(uint32_t now) const; // DM retries and login timeout
  uint8_t radioSleepBlock() const; // 0 idle, 1 invalid pool, 2 TX queue, 3 allocated packet
  bool radioWorkPending() const; // includes delayed RX / held packets in the pool

  void (*onEvent)(NodeEvent e, const void* arg) = nullptr;

  // -- sending ----------------------------------------------------------------
  // DMs are tracked to delivery with retries; channel posts are fire-and-forget
  // and count the repeaters heard re-broadcasting them.
  bool sendDM(const uint8_t* pub, const char* text, uint32_t histId);
  bool sendChannel(uint8_t idx, const char* text, uint32_t histId);
  bool resendDM(const uint8_t* pub, const char* text, uint32_t histId);

  // -- infrastructure -----------------------------------------------------------
  bool login(const uint8_t* pub, const char* password);
  bool requestStatus(const uint8_t* pub);
  bool requestTelemetry(const uint8_t* pub);
  // MeshCore's anonymous regions request: which regions a repeater in direct
  // range floods, and whether it still floods unscoped ("*"). Asked with no
  // hops, as repeaters only answer it direct. The answer lands in regionsReply
  // (regionsGen goes up) and comes as NodeEvent::Regions.
  bool requestRegions(const uint8_t* pub);
  bool sendCli(const uint8_t* pub, const char* cmd);   // pub our own: answered here (selfCli)
  bool isSelf(const uint8_t* pub) const { return !memcmp(self_id.pub_key, pub, PUB_KEY_SIZE); }
  // Listen afresh every so many seconds, for a receiver that has gone deaf next to a strong
  // signal. MeshCore's agc.reset.interval: 0 is off, else steps of 4 s.
  uint16_t agcResetSecs() const;
  void setAgcResetSecs(uint16_t s);
  int getAGCResetInterval() const override { return (int)agcResetSecs() * 1000; }
  bool trace(const uint8_t* pub);
  bool discover();
  bool signalCheck();   // the same zero-hop question, for the signal bars: leaves the Discover list alone
  bool advertZeroHop();
  bool advertFlood();
  bool shareContact(const uint8_t* pub);
  void resetPath(const uint8_t* pub);
  bool forgetContact(const uint8_t* pub);
  // Contacts not heard for `days` by this pager's clock. Favourites and contacts
  // with no heard time are never counted. -1 if the clock isn't set.
  int  countStale(uint32_t days);
  int  forgetStale(uint32_t days);
  void toggleFavourite(const uint8_t* pub);
  bool addChannelNamed(const char* name, const uint8_t* secret16);
  bool removeChannel(uint8_t idx);

  // -- persistence ----------------------------------------------------------------
  void saveContactsNow();
  void clockWentBack(uint32_t was, uint32_t now);   // clockback.h
  void saveChannelsNow();
  void savePrefsNow() { savePrefs(); }
  void applyRadio();            // push prefs radio params to the SX1262 now

  // -- state for the UI -----------------------------------------------------------
  void tick();                  // DM retries and timeouts
  NodePrefs& prefs() { return *getNodePrefs(); }
  const char* name() { return getNodeName(); }
  uint32_t contactsGen() const { return _contactsGen; }
  ContactInfo* contact(const uint8_t* pub) { return lookupContactByPubKey(pub, PUB_KEY_SIZE); }
  ContactInfo* contactByPrefix(const uint8_t* pre, int n) { return lookupContactByPubKey(pre, n); }
  int findChannelBySecret(const uint8_t* secret6);

  const RemoteStatus& lastStatus() const { return _status; }
  const TraceResult&  lastTrace()  const { return _trace; }
  char   telemetryText[200] = "";
  // The last regions answer: who, and their list as they sent it ("*,spokane,wa,").
  struct RegionsReply { uint8_t pub[32]; char names[180]; };
  RegionsReply regionsReply = {};
  uint32_t regionsGen = 0;
  uint8_t loginState(const uint8_t* pub) const;   // 0 none, 1 pending, 2 ok, 3 failed
  bool   loginIsAdmin() const { return _loginAdmin; }

  static constexpr uint8_t DISCOVER_MAX = 24;
  DiscoverHit discovered[DISCOVER_MAX];
  uint8_t  discoveredCount = 0;
  uint32_t discoverStarted = 0;

  static constexpr uint8_t PKT_LOG_MAX = 64;
  PacketLogEntry pktLog[PKT_LOG_MAX];
  uint8_t  pktHead = 0, pktCount = 0;
  uint32_t pktGen = 0;

  // The console: what was typed ("> ...") and the replies ("  ..."), newest last (selfcli.cpp).
  static constexpr uint8_t CLI_LINES = 40;
  static constexpr size_t CLI_LEN = 172;   // a whole reply is 160 at most: the console wraps it
  char     cliLog[CLI_LINES][CLI_LEN];
  uint8_t  cliCount = 0;
  uint32_t cliGen = 0;
  void cliAppend(const char* prefix, const char* text);
  void selfCli(const char* cmd);
  void cliClear() { cliCount = 0; cliGen++; }

  float lastRssi() { return radio_driver.getLastRSSI(); }
  float lastSnr()  { return radio_driver.getLastSNR(); }
  // The status bar's signal bars: when the last packet was heard (millis, 0 = none yet)
  // and its SNR in dB.
  uint32_t heardAt = 0;
  int8_t   heardSnr = 0;
  // The last 16 packets heard (when, SNR): the bars show the best of the last two
  // minutes, so one weak packet from a far node doesn't drop them.
  uint32_t heardTimes[16] = {0};
  int8_t   heardSnrs[16] = {0};
  uint8_t  heardNext = 0;
  bool bestSnrSince(uint32_t ms, int& best) const {
    bool any = false;
    for (uint8_t i = 0; i < 16; i++)
      if (heardTimes[i] && millis() - heardTimes[i] <= ms && (!any || heardSnrs[i] > best)) { best = heardSnrs[i]; any = true; }
    return any;
  }
  uint32_t rxCount() { return radio_driver.getPacketsRecv(); }
  uint32_t txCount() { return radio_driver.getPacketsSent(); }
  uint32_t rxErrors() { return radio_driver.getPacketsRecvErrors(); }
  int noiseFloor() { return radio_driver.getNoiseFloor(); }
  uint32_t airtimeSecs() { return getTotalAirTime() / 1000; }

protected:
  ContactInfo* processAck(const uint8_t* data) override;
  void onMessageRecv(const ContactInfo& from, mesh::Packet* pkt, uint32_t ts, const char* text) override;
  void onCommandDataRecv(const ContactInfo& from, mesh::Packet* pkt, uint32_t ts, const char* text) override;
  void onSignedMessageRecv(const ContactInfo& from, mesh::Packet* pkt, uint32_t ts,
                           const uint8_t* sender_prefix, const char* text) override;
  void onChannelMessageRecv(const mesh::GroupChannel& ch, mesh::Packet* pkt, uint32_t ts,
                            const char* text) override;
  void onContactResponse(const ContactInfo& contact, const uint8_t* data, uint8_t len) override;
  void onDiscoveredContact(ContactInfo& contact, bool is_new, uint8_t path_len, const uint8_t* path) override;
  void onContactPathUpdated(const ContactInfo& contact) override;
  void onTraceRecv(mesh::Packet* packet, uint32_t tag, uint32_t auth_code, uint8_t flags,
                   const uint8_t* path_snrs, const uint8_t* path_hashes, uint8_t path_len) override;
  void onControlDataRecv(mesh::Packet* packet) override;
  void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override;
  void logRx(mesh::Packet* packet, int len, float score) override;
  void logTx(mesh::Packet* packet, int len) override;
  void logTxFail(mesh::Packet* packet, int len) override;
  // Region scopes (regions.h). What the phone app sends goes as MeshCore sends it,
  // in the app's scope. This node's own floods go in its channel's region if it has
  // one, else the default region - never in a scope the app left set.
  using MyMesh::sendFloodScoped;
  void sendFloodScoped(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t delay_millis = 0) override;
  void sendFloodScoped(const ContactInfo& to, mesh::Packet* pkt, uint32_t delay_millis = 0) override;
  void floodInDefault(mesh::Packet* pkt, uint32_t delay_millis);

private:
  void emit(NodeEvent e, const void* arg = nullptr) { if (onEvent) onEvent(e, arg); }
  void logPacket(bool tx, uint8_t header, uint8_t pathLen, uint8_t len, float snr, float rssi);
  PendingDM* freePending();
  bool transmitDM(PendingDM& p, const char* text);

  DataStore& _ds;
  uint32_t _contactsGen = 1;
  int _contactsHad = 0;                    // how many at the last tick()

  static constexpr uint8_t PENDING_MAX = 8;
  PendingDM _pending[PENDING_MAX];
  // Direct messages lately received, to know a retried copy when it comes: the sender
  // keeps the timestamp across its tries (the ack still goes back for each one).
  struct GotDM { uint32_t who, ts, textHash, histId; };
  GotDM _got[24] = {};
  uint8_t _gotNext = 0;
  uint32_t copyOf(const uint8_t* pub, uint32_t ts, const char* text, uint32_t& hash);   // the message it repeats, or 0
  void gotDM(const uint8_t* pub, uint32_t ts, uint32_t hash, uint32_t histId);

  // Our own originated flood posts, by packet hash, so repeats heard back can be
  // counted against the message that caused them.
  struct Echo { uint8_t hash[MAX_HASH_SIZE]; uint32_t histId; uint32_t at; };
  static constexpr uint8_t ECHO_MAX = 8;
  Echo     _echo[ECHO_MAX];
  uint8_t  _echoHead = 0;
  uint32_t _awaitTx[4] = {0};   // hist ids queued but not yet on air, FIFO
  uint8_t  _awaitCount = 0;

  uint8_t  _loginPub[4] = {0};
  uint8_t  _loginState = 0;
  bool     _loginAdmin = false;
  uint32_t _loginDeadline = 0;

  uint8_t  _statusPub[4] = {0};
  uint32_t _statusTag = 0, _statusSent = 0;
  uint8_t  _telemPub[4] = {0};
  uint32_t _telemTag = 0;
  uint32_t _regionsTag = 0;
  uint32_t _traceTag = 0, _traceSent = 0;
  uint32_t _discoverTag = 0;

  RemoteStatus _status;
  TraceResult  _trace;
};

// Globals owned by node.cpp.
extern InwNode* g_node;
extern DataStore g_store;
extern MultiSerialInterface g_ifaces;

// Bring the radio and node up. Returns false if the radio didn't answer.
bool nodeBegin();
void nodeLoop();
bool bleEnabled();
void bleSetEnabled(bool on);
bool bleConnected();
bool blePrepareLightSleep(); // only when Bluetooth is OFF; resume before next enable
uint32_t blePin();
