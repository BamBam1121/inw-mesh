// Boot, the main loop, and turning mesh events into alerts.

#include <Arduino.h>
#include <Wire.h>
#include <SPIFFS.h>
#include <esp_system.h>
#include <esp_sleep.h>
#include <esp_rom_gpio.h>
#include <esp_partition.h>
#include <driver/gpio.h>
#include <nvs_flash.h>
#include <Preferences.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/soc.h>
#include <soc/gpio_reg.h>
#include <soc/gpio_periph.h>
#include <soc/usb_serial_jtag_reg.h>
#include "power.h"
#include "eco_power.h"
#include "camerashy.h"
#include "cpu_sleep.h"
#include "nfcapp.h"
#include "sleep_deadline.h"
#include "battery_schedule.h"
#include "notify.h"
#include "matches.h"
#include "tableview.h"
#include "tables.h"
#include "statusbar.h"
#include "ota.h"
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include "bugreport.h"
#include <SD.h>
#include <time.h>
#include "board_pins.h"
#include "bootguard.h"
#include "safe_off.h"
#include "crashnote.h"
#include "quietspell.h"
#include "display_config.h"
#include "io_expander.h"
#if INW_DEV
#include <soc/gdma_struct.h>
#endif
#include "bringup.h"
#include "backlight.h"
#include "rotary.h"
#include "wheel_press.h"
#include "keyboard.h"
#include "gps.h"
#include "battery.h"
#include "rtc.h"
#include "haptic.h"
#include "es8311_codec.h"
#include "audio_jingle.h"
#include "gamesound.h"
#include "logstore.h"
#include "theme.h"
#include "app.h"
#include "mascot.h"
#include "regions.h"
#include "archive.h"
#include "node.h"
#include "hold_erase.h"
#include "history.h"
#include "dataio.h"
#include "fieldtools.h"
#include "netwifi.h"
#include "fx.h"
#include "flow.h"
#include "regional.h"
#include "extport.h"
#include "qrview.h"
#include "motion.h"
#include "scenes.h"
#include "squatch_talk.h"
#include "since.h"
#if INW_DEV
#include <CayenneLPP.h>
namespace ext { void drawPage(Canvas& g, int down); void fake(); }
#endif

// Mesh callbacks (decrypt, verify, then our history write) run on the loop task;
// give it room rather than finding the edge of the default 8 KB in the field.
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

// The backlight pin (GPIO42) is the chip's JTAG MTMS pin, pulled up at reset, so
// the AW9364 lit the panel before any of our code ran and showed the random noise
// in its memory: the "TV static" at power on. A global constructor runs before
// Arduino starts (well before PSRAM and NVS init and setup()), so hold it low from
// there; setup() turns the light on once the boot logo is drawn.
__attribute__((constructor(101))) static void backlightOffEarly() {
  esp_rom_gpio_pad_select_gpio(PIN_TFT_BL);
  gpio_set_level((gpio_num_t)PIN_TFT_BL, 0);
  gpio_set_direction((gpio_num_t)PIN_TFT_BL, GPIO_MODE_OUTPUT);
}

// ---- hardware ---------------------------------------------------------------------
LGFX          display;
Theme         theme;
static IoExpander expander;

// The card slot's switch reads low with a card in. An expander that isn't there reads -1.
bool sdCardInSlot() {
  expander.pinMode(EXP_SD_DET, INPUT);
  return expander.digitalRead(EXP_SD_DET) == 0;
}
// The bus is held all the while: a card without power, or coming up with nobody at its select
// line, pulls on the wires the screen and the radio use, and the start-up picture is drawn
// from another task just when the first look at the card is taken.
void sdPowerCycle() {
  inw_spi.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  pinMode(PIN_SD_CS, INPUT);             // not to feed the card through its select line
  expander.digitalWrite(EXP_SD_EN, LOW);
  delay(200);
  expander.enableRail(EXP_SD_EN, 250);
  pinMode(PIN_SD_CS, OUTPUT);
  digitalWrite(PIN_SD_CS, HIGH);
  inw_spi.endTransaction();
}
static Backlight  backlight;
IdleDimmer    dimmer;
static Rotary rotary;
Keyboard      keyboard;
Haptic        haptic;
Gps           gps;
Es8311        codec;
JinglePlayer  jingle;
Battery       battery;
// The battery count (battery.h) has to outlive a restart and a power off. RTC
// memory survives restarts and crashes but not a power off; flash covers that.
RTC_NOINIT_ATTR static uint32_t s_battMagic;
RTC_NOINIT_ATTR static float    s_battMah;
static constexpr uint32_t BATT_MAGIC = 0xB477C0DEu;
static void battSave(bool toFlash) {
  const float mah = battery.remainingMah();
  if (mah < 0) return;
  s_battMah = mah;
  s_battMagic = BATT_MAGIC;
  if (toFlash) { Preferences p; if (p.begin("inw-batt", false)) { p.putFloat("mah", mah); p.end(); } }
}
static void battRestore() {
  if (s_battMagic == BATT_MAGIC) { battery.restoreMah(s_battMah, true); return; }
  Preferences p;
  if (p.begin("inw-batt", true)) { const float mah = p.getFloat("mah", -1); p.end(); battery.restoreMah(mah, false); }
}
Rtc           rtc;
LogStore      logs;

extern ConvKey g_openConv;
View* makeHomeView();
View* makeLockView();
void startSetup();                     // settings_ui.cpp

uint32_t g_shotAt = 0;
extern char g_screenTitle[32];   // ui.cpp: the last header drawn
static uint32_t s_prefsDirtyAt = 0, s_uiDirtyAt = 0;
static uint32_t s_kbFlashUntil = 0;
static uint32_t s_battFlashAt = 0;
static bool s_radioOk = false;
static uint16_t s_radioKicks = 0;   // radioIrqWatch(): missed radio interrupts picked up since start
static uint16_t s_radioRxKicks = 0; // radioDeafWatch(): chip found in standby while "listening"
static uint16_t s_radioSetups = 0;  // radioDeafWatch(): radio set up again from scratch
static char s_radioSetupWhy[48] = "";   // ... and why, the last time
bool inwRadioFlagPending();         // MeshCore RadioLibWrappers.cpp (tools/patch_meshcore.py)
static void radioChipState(char* out, size_t n);   // below: what the radio chip says it is doing
static void radioChipShort(char* out, size_t n);
void inwRadioSetIdle();             // MeshCore RadioLibWrappers.cpp (tools/patch_meshcore.py)
unsigned char inwRadioState();      // MeshCore RadioLibWrappers.cpp (tools/patch_meshcore.py)
extern RADIO_CLASS radio;           // variants/inw_pager/target.cpp
static void radioSetupAgain(const char* why);   // below
static uint16_t radioSyncWord();
#if INW_DEV
static regions::Scan s_usbScan;    // USB "regions scan"
#endif
static char s_radioFault[64] = "radio not responding";

void markPrefsDirty() { s_prefsDirtyAt = millis() | 1; }
void markUiDirty()    { s_uiDirtyAt = millis() | 1; }

// ---- clock ----------------------------------------------------------------------------
static uint32_t epochFrom(uint16_t y, uint8_t mo, uint8_t d, uint8_t h, uint8_t mi, uint8_t s) {
  struct tm tm = {};
  tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
  tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = s;
  return (uint32_t)mktime(&tm);        // no TZ set on this device: this is UTC
}

static void writeHardwareRtc(uint32_t epoch) {
  const time_t t = epoch;
  struct tm tm;
  gmtime_r(&t, &tm);
  RtcTime r;
  r.year = tm.tm_year + 1900; r.month = tm.tm_mon + 1; r.day = tm.tm_mday;
  r.hour = tm.tm_hour; r.minute = tm.tm_min; r.second = tm.tm_sec;
  rtc.set(r);
}

uint32_t app::now() { return rtc_clock.getCurrentTime(); }
bool app::timeValid() { return app::now() > 1735689600UL; }     // after 2025-01-01
void app::setTime(uint32_t epoch) {
  const uint32_t was = now();
  rtc_clock.setCurrentTime(epoch);
  if (g_node && was > epoch + 60) g_node->clockWentBack(was, epoch);
  nav.statusChanged();
}

// ---- app helpers ----------------------------------------------------------------------------
const char* app::batteryText() {
  static char b[12];
  if (!battery.present() || !battery.hasReading()) return "--";
  snprintf(b, sizeof(b), "%u%%", battery.percent());
  return b;
}
uint8_t app::batteryPct() { return battery.present() ? battery.percent() : 0; }
bool app::charging() { return battery.present() && battery.charging(); }
bool app::pluggedIn() { return battery.present() && battery.pluggedIn(); }
uint16_t app::batteryMv() { return battery.present() ? battery.millivolts() : 0; }
bool app::radioOk() { return s_radioOk; }
const char* app::radioFault() { return s_radioFault; }

static bool channelJoined(const ConvKey& k) {
  if (!g_node) return false;
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
    ChannelDetails ch;
    if (g_node->getChannel(i, ch) && ch.name[0] && ConvKey::channel(ch.channel.secret) == k) return true;
  }
  return false;
}

// The badge counts only what the Messages list can show. History keeps a channel's
// messages after you leave it, and those used to count too, so the badge could say
// 2 with nothing there to open. Rechecked every few seconds as well, because
// leaving a channel changes what counts without adding a message.
// What one conversation adds to it: what would have notified. A muted one adds
// nothing; one set to @mentions only (itself, or a channel under Settings >
// Notifications > "only when @mentioned" or with channel notifications off) adds only
// the messages that mention this node. The Messages list still shows every unread one.
static uint16_t countedUnread(const History::Chat& c) {
  const ConvKey& k = c.k;
  if (!c.unread || (k.type == CONV_CHANNEL && !channelJoined(k))) return 0;
  const uint8_t mode = notifyMode(k);
  if (mode == NM_MUTED) return 0;
  const bool mentionsOnly = mode == NM_MENTIONS ||
      (mode == NM_DEFAULT && k.type == CONV_CHANNEL && (!ui_settings.notifyChannel || ui_settings.channelMentionsOnly));
  return mentionsOnly ? c.mentions : c.unread;
}

uint16_t app::unread() {
  static uint32_t gen = 0, at = 0;
  static uint16_t cached = 0;
  if (gen == history.gen && at && millis() - at < 5000) return cached;
  gen = history.gen;
  at = millis() | 1;
  uint16_t n;
  const History::Chat* c = history.chats(n);
  uint16_t total = 0;
  for (uint16_t i = 0; i < n; i++) total += countedUnread(c[i]);
  cached = total;
  return cached;
}

// The animation draws from the other core while setup() draws the bar and the notes. The
// screen library counts startWrite() without a lock, so two at once ended with one task giving
// back a bus the other had taken (BusPanel): a restart while starting, again and again.
// Whoever draws while the animation runs holds this.
static SemaphoreHandle_t s_drawTurn = nullptr;
struct BootDraw {
  BootDraw() { if (s_drawTurn) xSemaphoreTakeRecursive(s_drawTurn, portMAX_DELAY); }
  ~BootDraw() { if (s_drawTurn) xSemaphoreGiveRecursive(s_drawTurn); }
};
void app::applyDisplay() {
  BootDraw turn;
  if (power::saver()) {             // dimmer, and asleep sooner; the saved settings are untouched
    dimmer.setFull(min<uint8_t>(ui_settings.brightness, 4));
    dimmer.setTimes(min<uint16_t>(ui_settings.dimSecs, 10) * 1000UL, min<uint16_t>(ui_settings.sleepSecs, 30) * 1000UL);
    return;
  }
  dimmer.setFull(ui_settings.brightness);
  dimmer.setTimes(ui_settings.dimSecs * 1000UL, ui_settings.sleepSecs * 1000UL);
}
void app::applySound() { jingle.setVolume(ui_settings.sound ? ui_settings.volume : 0); }
void app::applyHaptics() { haptic.setMode(ui_settings.vibeMode); }

const ThemeSpec& app::themeSpec() { return themes::spec(ui_settings.themeId); }

void app::applyTheme() {
  BootDraw turn;
  const ThemeSpec& th = themeSpec();
  theme.apply(display, th.palette, th.style);
  theme.own = themes::isCustom(ui_settings.themeId) && themes::valid(ui_settings.themeId);
  theme.scene = th.scene;
  flow::theme(theme, ui_settings.themeId);
  if (flow::suits() && flow::enabled()) theme.dim = flow::readableDim(theme);
  haptic.setPattern(th.vibeMsg.seq, th.vibeMsg.n);
  haptic.setTick(th.tickEffect, th.tickClamp);
  nav.invalidate();
}
// Contact/channel saves are written by a background task (tools/patch_meshcore.py);
// these wait for it, and report what it finished.
bool inwStoreFlush(uint32_t ms);
void inwStoreTick();
bool inwStoreBeginSleep();
void inwStoreEndSleep();
void inwSetUserBusy(bool busy);
void inwSetScreenOn(bool on);
void inwSetMoving(bool on);

static uint32_t s_hizUntil = 0;   // "batt hiz" test running until then

// How exactly this node's position is told to others (adverts and telemetry replies):
// 0 exact, else to the middle of a grid square ~100 m / 500 m / 1 km across (GitHub
// issue #9). A fixed grid, not random jitter: every advert from the same spot gives the
// same point, so many of them cannot be averaged back to the real one. The position
// kept on the device, and shown in Settings, stays exact. In its own NVS key.
static int8_t s_locPrec = -1;
uint8_t app::locPrecision() {
  if (s_locPrec < 0) {
    s_locPrec = 0;
    Preferences p;
    if (p.begin("inw-fx", true)) { s_locPrec = min<int>(p.getUChar("locp", 0), 3); p.end(); }
  }
  return (uint8_t)s_locPrec;
}
void app::setLocPrecision(uint8_t v) {
  s_locPrec = min<int>(v, 3);
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putUChar("locp", (uint8_t)s_locPrec); p.end(); }
}
void inwLocShare(double& lat, double& lon) {
  static const uint16_t STEP_M[] = {0, 100, 500, 1000};
  const uint16_t m = STEP_M[app::locPrecision()];
  if (!m || (lat == 0 && lon == 0)) return;
  const double dLat = m / 111320.0;
  lat = (floor(lat / dLat) + 0.5) * dLat;
  double c = cos(lat * M_PI / 180.0);
  if (c < 0.01) c = 0.01;
  const double dLon = m / (111320.0 * c);
  lon = (floor(lon / dLon) + 0.5) * dLon;
}
double inwLocLat() { double la = sensors.node_lat, lo = sensors.node_lon; inwLocShare(la, lo); return la; }
double inwLocLon() { double la = sensors.node_lat, lo = sensors.node_lon; inwLocShare(la, lo); return lo; }

void app::reboot() {
  battSave(true);
  archive::flush();              // or messages that left history with the screen lit are in neither place
  field::saveLog();
  // Before the contacts: the copy of these on flash is queued, it is the one that counts when NVS
  // won't take them, and a full store can be longer at the contacts than a restart waits.
  ui_settings.save();
  if (g_node) {
    g_node->savePrefsNow();
    if (g_node->hasPendingWork()) g_node->saveContactsNow();   // contact saves are batched; don't drop one
  }
  inwStoreFlush(45000);          // 300 kB of contacts on a store full of deleted pages; mostly it is a second or two
  delay(200); ESP.restart();
}
// For after contacts were deleted on purpose: saving the ones still in memory
// would write straight back what was just forgotten.
void app::rebootDiscard() {
  field::saveLog();
  ui_settings.save();            // before the wait, as above
  inwStoreFlush(45000);          // 300 kB of contacts on a store full of deleted pages; mostly it is a second or two
  delay(200); ESP.restart();
}

// ---- power off -----------------------------------------------------------------
// The PWR button can't be read (it's the charger's QON pin, not a GPIO) and only
// turns the pager on, so turning it off is ours: hold the side button, confirm
// with the wheel. PWR held a second, or plugging in, turns it back on.
static void powerOffShow();                   // the goodbye animation, further down
static void goodbyeFrame(Canvas& g, uint32_t ms, int32_t brk);

bool app::powerOff(const char* why) {
  if (battery.pluggedIn()) return false;      // the charger can't cut the battery with USB in
  logs.add(LOG_INFO, "powering off (%s)", why);
  // A flat battery can turn it off in a pocket with the screen dark: no show then.
  const bool show = !dimmer.asleep();
  archive::flush();
  field::saveLog();
  // Before the contacts: the copy of these on flash is queued, it is the one that counts when NVS
  // won't take them, and a full store can be longer at the contacts than a restart waits.
  ui_settings.save();
  if (g_node) {
    g_node->savePrefsNow();
    if (g_node->hasPendingWork()) g_node->saveContactsNow();
  }
  if (show) powerOffShow();                   // runs the storage flush while it animates
  else inwStoreFlush(45000);
  battSave(true);                            // the battery count, for when it comes back on
  Serial.println("[power] off");
  Serial.flush();
  backlight.setLevel(0);
  for (int i = 0; i < 3 && !battery.shipMode(); i++) delay(20);   // one missed I2C read left it draining
  delay(3000);
  // Still running: USB went in at the last moment, or the charger didn't take
  // it. Sleep instead; the side button wakes it with a fresh boot.
  Serial.println("[power] battery not cut, sleeping instead");
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
  esp_deep_sleep_start();
  return true;
}

class PowerOffView : public View {
public:
  PowerOffView() : _at(millis()), _plugged(battery.pluggedIn()) { haptic.buzz(1); }
  void tick() override {
    if (millis() - _at > 10000) { if (nav.top() == this) nav.pop(); return; }   // left alone: cancel
    if (battery.pluggedIn() != _plugged) { _plugged = !_plugged; dirty = true; }
  }
  void draw(Canvas& g) override {
    const Theme& t = nav.theme();
    g.fillRect(0, L::HEAD_Y, L::W, L::H - L::HEAD_Y, t.bg);
    g.setTextDatum(textdatum_t::middle_center);
    g.setFont(&fonts::Font4);
    g.setTextColor(t.txt, t.bg);
    g.drawString("Power off?", L::W / 2, 80);
    g.setFont(&fonts::Font2);
    g.setTextColor(_plugged ? t.red : t.dim, t.bg);
    g.drawString(_plugged ? "unplug USB first - it can't turn off while plugged in"
                          : "press Enter (or the wheel) to turn off", L::W / 2, 120);
    g.setTextColor(t.dim, t.bg);
    g.drawString("backspace or any other key cancels. PWR turns it back on.", L::W / 2, 146);
    g.setTextDatum(textdatum_t::top_left);
  }
  void press() override { confirm(); }
  void key(char c) override { if (c == '\n') confirm(); else nav.pop(); }
  // Turning the wheel does nothing: it's easy to nudge while pressing it, and a
  // nudge shouldn't cancel (or confirm) anything.
  void rotate(int) override {}
  bool backspace() override { nav.pop(); return true; }
  bool wantsAllKeys() override { return true; }
private:
  void confirm() {
    if (battery.pluggedIn()) { nav.pop(); nav.toast("unplug USB to power off", 3000); return; }
    app::powerOff("user");
  }
  uint32_t _at;
  bool _plugged;
};

void app::powerOffPrompt() {
  dimmer.wake();
  nav.push(new PowerOffView());
  nav.invalidate();
}

// Full-screen progress for slow storage jobs (contact saves, backups). Called from
// inside them, so it draws straight to the panel rather than through the view stack.
// done == total == 0 means finished.
void inwProgress(const char* what, uint32_t done, uint32_t total) {
  static uint32_t last = 0;
  static bool shown = false;
  if (!total) {
    if (shown) { shown = false; nav.invalidate(); }
    return;
  }
  if (dimmer.asleep()) return;
  if (shown && done < total && millis() - last < 80) return;
  last = millis();
  shown = true;
  Canvas& g = nav.canvas();
  const Theme& t = theme;
  g.fillScreen(t.bg);
  g.setTextDatum(textdatum_t::top_center);
  g.setFont(&fonts::Font4);
  g.setTextColor(t.green, t.bg);
  g.drawString(what, L::W / 2, 40);
  g.setFont(&fonts::Font2);
  g.setTextColor(t.dim, t.bg);
  g.drawString("please wait, don't power off", L::W / 2, 76);
  const int x = 30, y = 112, w = L::W - 60, h = 34;
  const int fill = (int)((uint64_t)(w - 8) * min(done, total) / total);
  g.drawRoundRect(x, y, w, h, 8, t.green);
  g.fillRoundRect(x + 4, y + 4, max(fill, 8), h - 8, 5, t.green);
  char pct[40];
  snprintf(pct, sizeof(pct), "%u%%  (%lu / %lu kB)", (unsigned)(100ULL * min(done, total) / total),
           (unsigned long)(done / 1024), (unsigned long)((total + 1023) / 1024));
  g.setTextColor(t.txt, t.bg);
  g.drawString(pct, L::W / 2, y + h + 14);
  g.setTextDatum(textdatum_t::top_left);
  g.pushSprite(nav.display(), 0, 0);
}
void app::lock() { if (!nav.top() || !nav.top()->isLock()) nav.push(makeLockView()); }

// The panel gets its own sleep command a moment after the backlight goes dark.
static bool s_panelOff = false;
static uint32_t s_panelAt = 0;   // millis of the last Sleep In or Sleep Out sent to the panel
// The panel's own rules (its datasheet; LovyanGFX's wakeup() keeps none of them): after
// Sleep In, 120 ms before Sleep Out; after Sleep Out, a wait before anything else, and
// it doesn't show its memory properly for a while (its init waits 130 ms). The light
// only comes up after this returns. Lit while the panel was still asleep or just woken,
// it showed rainbow static, mostly when a message woke the screen: the light came on
// first and the panel was told to wake after.
// ---- panel: the screen chip not in the state it was put in ---------------------------------
// 2026-11-19: now and then the screen woke black (light on, keyboard lit) and came back
// only after two or three more sleeps and wakes. The radio on the same bus was caught the
// same day holding settings nobody sent it. Asking the panel what state it is in can't
// work on the pager (tried 2026-11-20: its reads come back as noise that changes every
// time), so each wake simply tells it again how it should be: normal mode, display on,
// inversion, pixel format and rotation - the same bytes LovyanGFX sends at start-up.
// A dozen bytes, well under a millisecond; its memory is redrawn on wake anyway.
static uint32_t s_panelRefreshes = 0;
static void panelRefresh() {
  auto* p = display.getPanel();
  p->startWrite();
  p->writeCommand(0x13, 1);                       // normal display mode (not partial)
  p->writeCommand(0x29, 1);                       // display on
  p->endWrite();
  p->setInvert(false);                            // INVON: this IPS panel is set up inverted
  display.setRotation(TFT_ROTATION);              // pixel format (0x3A) + memory access (0x36)
  s_panelRefreshes++;
}

// Every wake sets the panel up from scratch: software reset and LovyanGFX's whole init list (sleep out, power, gamma,
// pixel format, display on), the rotation, then the screen is drawn - and only after that does the light come up
// (the dimmer ticks after this in the loop; screenWakeAnimated lights it after its first frame). A bare Sleep Out
// trusted that one command got through: when it didn't, the light came on over a panel still asleep - the grey,
// blank screen with the keyboard lit that came back after two or three more wakes (2026-11-19..21; the user's
// photo, and "you're turning on the screen without turning on the chip"). A full set-up takes ~0.3 s, the radio on
// the same bus kept receiving through it (measured: dev "panel init", recv 286 -> 288)
// The backlight pin (GPIO42, the chip's MTMS pad: pulled up when not driven) must read low whenever the light is off.
// 2026-11-21 the screen glowed grey while the firmware had the light at 0 and the panel asleep: the pad was not being
// driven low, whatever its settings had become. Checked on every loop pass the light is off: if the pad reads high,
// what its settings were goes in the log (to find what changed them) and it is made a low output again
static uint16_t s_blCaught = 0;
static void blPinGuard() {
  if (backlight.level() != 0 || backlight.fading()) return;
  if (((REG_READ(GPIO_IN1_REG) >> (PIN_TFT_BL - 32)) & 1) == 0) return;
  const uint32_t mux = REG_READ(GPIO_PIN_MUX_REG[PIN_TFT_BL]);
  const uint32_t sel = REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * PIN_TFT_BL) & 0x1FF;
  const unsigned en = (REG_READ(GPIO_ENABLE1_REG) >> (PIN_TFT_BL - 32)) & 1, out = (REG_READ(GPIO_OUT1_REG) >> (PIN_TFT_BL - 32)) & 1;
  s_blCaught++;
  logs.add(LOG_WARN, "bl pin high, light off: mux %04lX sel %03lX en%u o%u", (unsigned long)(mux & 0xFFFF), (unsigned long)sel, en, out);
  Serial.printf("[screen] bl pin HIGH while off #%u: iomux %08lX out_sel %03lX enabled %u out %u -> made a low output\n",
                (unsigned)s_blCaught, (unsigned long)mux, (unsigned long)sel, en, out);
  esp_rom_gpio_pad_select_gpio(PIN_TFT_BL);
  gpio_set_level((gpio_num_t)PIN_TFT_BL, 0);
  gpio_set_direction((gpio_num_t)PIN_TFT_BL, GPIO_MODE_OUTPUT);
}

// Dark this long, the panel itself goes to sleep, and setting it up again is 0.3 s of the next wake. Until then only
// the light is off: a wake in the first minute, which is most of them, has nothing to wait for (and no panel to find
// asleep). ECO and battery saver keep it short, their naps wait for the panel.
static uint32_t panelStaysMs() { return power::eco() || power::saver() ? 5000 : 60000; }
static void panelWake() {
  if (!s_panelOff) return;
  // From here on, not from the end of this pass of the loop: a save must not begin now.
  inwSetUserBusy(true);
  inwSetScreenOn(true);
  const uint32_t since = millis() - s_panelAt;
  if (since < 120) delay(120 - since);
  display.init();
  display.setRotation(TFT_ROTATION);
  panelRefresh();
  s_panelAt = millis();
  s_panelOff = false;
  nav.invalidate();
#if INW_DEV
  Serial.printf("[panel] awake (backlight %u while waking)\n", backlight.level());
#endif
}
static void panelSleep() {
  if (s_panelOff || millis() - s_panelAt < 120) return;
  display.sleep();
  s_panelAt = millis();
  s_panelOff = true;
}
static bool s_uiReady = false;   // set once setup() is done: no animations while booting
static bool s_sharedStore = false;   // run from a launcher on its shared "spiffs" (setup)
// Screen-change animations can be turned off (Settings > Display): each one holds the
// screen for about half a second, and keys typed during it are not seen. Kept in its
// own NVS key, like the other late additions, so the settings blob's layout is untouched.
static int8_t s_fxOff = -1;                 // -1: not read yet
bool app::screenChangesAnimate() {
  if (s_fxOff < 0) {
    Preferences p;
    s_fxOff = 0;
    if (p.begin("inw-fx", true)) { s_fxOff = p.getBool("off", false) ? 1 : 0; p.end(); }
  }
  return s_fxOff == 0;
}
void app::setScreenChangesAnimate(bool on) {
  s_fxOff = on ? 0 : 1;
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putBool("off", !on); p.end(); }
}
// Signal bars in the status bar, as Wadamesh has them: how well the last packet was
// heard. On unless turned off in Settings > Display.
static int8_t s_sigSz = -1, s_lockSz = -1, s_lockLeft = -1;   // -1: not read yet
static void sigRead() {
  if (s_sigSz >= 0) return;
  s_sigSz = 1; s_lockSz = 1; s_lockLeft = 0;
  Preferences p;
  if (!p.begin("inw-fx", true)) return;
  s_sigSz = min<int>(p.getUChar("sigsz", 1), 2);
  s_lockSz = min<int>(p.getUChar("locksz", 1), 2);
  s_lockLeft = p.getBool("lockleft", false) ? 1 : 0;
  p.end();
}
static void sigPut(const char* key, uint8_t v) {
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putUChar(key, v); p.end(); }
  nav.statusChanged();
}
uint8_t app::signalSize()     { sigRead(); return s_sigSz; }
uint8_t app::lockSignalSize() { sigRead(); return s_lockSz; }
bool    app::lockSignalLeft() { sigRead(); return s_lockLeft == 1; }
void app::setSignalSize(uint8_t n)     { sigRead(); s_sigSz = n; sigPut("sigsz", n); }
void app::setLockSignalSize(uint8_t n) { sigRead(); s_lockSz = n; sigPut("locksz", n); }
void app::setLockSignalLeft(bool left) {
  sigRead(); s_lockLeft = left ? 1 : 0;
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putBool("lockleft", left); p.end(); }
}
// With nothing heard for the chosen time, and only while the screen is lit, the pager
// asks the repeaters in direct range to answer (a zero-hop discover: never repeated).
static int16_t s_sigMins = -1;              // -1: not read yet
uint8_t app::signalCheckMins() {
  if (s_sigMins < 0) {
    Preferences p;
    s_sigMins = 5;
    if (p.begin("inw-fx", true)) { s_sigMins = p.getUChar("sigmin", 5); p.end(); }
  }
  return (uint8_t)s_sigMins;
}
void app::setSignalCheckMins(uint8_t mins) {
  s_sigMins = mins;
  Preferences p;
  if (p.begin("inw-fx", false)) { p.putUChar("sigmin", mins); p.end(); }
}
// The bars go dim once the last packet is older than two checks (5 min with checks off).
int app::signalLevel() {
  const uint32_t stale = app::signalCheckMins() ? max(300000UL, app::signalCheckMins() * 120000UL) : 300000UL;
  if (!g_node || !g_node->heardAt || sinceNoted(millis(), g_node->heardAt) > stale) return 0;
  int snr = g_node->heardSnr;
  g_node->bestSnrSince(120000UL, snr);       // the best of the last two minutes, if any
  return snr >= 5 ? 4 : snr >= 0 ? 3 : snr >= -7 ? 2 : 1;
}
// The bars' two animations. While a check is out and unanswered, one bar runs up and
// back like a ping; when the answer comes, or the level changes, they fill one by one.
static uint32_t s_sigAsked = 0, s_sigRise = 0;      // millis | 1; 0 = not running
bool app::signalAnimating() {
  const uint32_t now = millis();
  return (s_sigAsked && (int32_t)(now - s_sigAsked) < 3000) || (s_sigRise && (int32_t)(now - s_sigRise) < 600);
}
uint8_t app::signalMask() {
  const uint32_t now = millis();
  if (s_sigAsked && (int32_t)(now - s_sigAsked) < 3000) {
    static const uint8_t ping[6] = {1, 2, 4, 8, 4, 2};
    return ping[(max<int32_t>(0, now - s_sigAsked) / 110) % 6];
  }
  int n = signalLevel();
  if (s_sigRise && (int32_t)(now - s_sigRise) < 600) n = min(n, max(0, (int)(now - s_sigRise) / 130));
  return (uint8_t)((1 << n) - 1);
}
// Keys read while the loop is held up (a screen-change animation runs for half a
// second) wait here, in order, until the loop takes them. Without this the T-Deck's
// keyboard, which remembers only the last key pressed, lost what was typed meanwhile.
static KeyEvent s_keyq[24];
static uint8_t s_keyHead = 0, s_keyTail = 0;
static uint16_t s_keyDowns = 0;          // presses keysPump has seen, for pressedSince
void app::keysPump() {
  KeyEvent ev;
  while (keyboard.read(ev)) {
    const uint8_t next = (uint8_t)((s_keyHead + 1) % 24);
    if (next == s_keyTail) break;                 // full: the rest stay with the keyboard
    s_keyq[s_keyHead] = ev;
    s_keyHead = next;
    if (ev.pressed) s_keyDowns++;
  }
}
bool app::pressedSince(bool begin) {
  static uint16_t keys = 0;
  static bool click = false, side = false;       // held since before: only a new press counts
  static int turned = 0;
  const bool c = digitalRead(PIN_ROTARY_PRESS) == LOW, b = digitalRead(PIN_BUTTON) == LOW;
  const int at = rotary.waiting();
  if (begin) { keys = s_keyDowns; click = c; side = b; turned = at; return false; }
  const bool now = s_keyDowns != keys || (c && !click) || (b && !side) || abs(at - turned) >= 6;   // a click and a half: not the wobble of the press that opened this
  click = click && c;
  side = side && b;
  return now;
}
static HoldErase s_holdErase;             // backspace held down
static bool nextKey(KeyEvent& ev) {
  if (s_keyTail != s_keyHead) { ev = s_keyq[s_keyTail]; s_keyTail = (uint8_t)((s_keyTail + 1) % 24); return true; }
  return keyboard.read(ev);
}

static bool s_waking = false;             // the first picture of a wake is being made
bool app::dark() { return dimmer.asleep() && !s_waking; }
bool app::animationsOk() { return s_uiReady && !dimmer.asleep() && !s_panelOff; }

// The side button waking the screen: the theme's turn-on animation, revealing
// whatever is on top (usually the lock screen), then back to normal drawing.
static void screenWakeAnimated() {
  power::updateCpu(false);          // ECO: full speed before the wake animation (no-op otherwise)
  panelWake();
  nav.cancelTransition();                        // the wake animation is the transition
  s_waking = true;
  nav.tick();                                    // let the top view catch up (the clock, say)
  s_waking = false;
  nav.compose();
  display.fillScreen(TFT_BLACK);
  dimmer.wakeInstant();
  fx::screenOn(nav.asShown());
  nav.invalidate();
}

static bool quietHours();
// Plugged in: the theme's charge chime and one tap, like a phone. Quiet hours
// keep it silent; the screen still shows the charge mark.
void app::pluggedInFeedback() {
  nav.statusChanged();
  if (!dimmer.asleep()) fx::charge(app::batteryPct());   // the theme's charging splash
  if (quietHours()) return;
  // Full already: no chime and no tap for a charger that is only topping it up.
  if (app::batteryPct() >= 95) return;
  if (ui_settings.vibrate) { static const uint8_t TAP[] = {47}; haptic.pattern(TAP, 1); }
  if (ui_settings.sound) jingle.play(themeSpec().charge);
}

void app::testNotify() {
  haptic.pattern(app::themeSpec().vibeDm.seq, app::themeSpec().vibeDm.n);
  if (ui_settings.sound) jingle.play(app::themeSpec().dm);
  nav.banner("Test", "this is what a new message looks like");
}

bool app::myPosition(double& lat, double& lon) {
  if (gps.hasFix()) { lat = gps.fix().lat; lon = gps.fix().lon; return true; }
  if (g_node && (g_node->prefs().node_lat != 0 || g_node->prefs().node_lon != 0)) {
    lat = g_node->prefs().node_lat; lon = g_node->prefs().node_lon; return true;
  }
  return false;
}

double app::distanceKm(double lat1, double lon1, double lat2, double lon2) {
  const double r = 6371.0, p = M_PI / 180.0;
  const double a = 0.5 - cos((lat2 - lat1) * p) / 2 + cos(lat1 * p) * cos(lat2 * p) * (1 - cos((lon2 - lon1) * p)) / 2;
  return 2 * r * asin(sqrt(a));
}

const char* app::fmtDistance(double km) {
  static char b[16];
  if (ui_settings.miles) {
    const double mi = km * 0.621371;
    if (mi < 0.1) snprintf(b, sizeof(b), "%d ft", (int)(mi * 5280));
    else if (mi < 10) snprintf(b, sizeof(b), "%.1f mi", mi);
    else snprintf(b, sizeof(b), "%d mi", (int)lround(mi));
  } else {
    if (km < 1) snprintf(b, sizeof(b), "%d m", (int)(km * 1000));
    else if (km < 10) snprintf(b, sizeof(b), "%.1f km", km);
    else snprintf(b, sizeof(b), "%d km", (int)lround(km));
  }
  return b;
}

// Background contact saves and the daily backup stall the pager for seconds behind
// a progress screen. Hold them until the screen is off so they never land while
// someone is using it. If the screen has somehow been on for a whole day, go ahead
// rather than sit on a day of changes.
static uint32_t s_lastDarkAt = 0;
// Someone is pressing something: a background job (the auto backup) stops so the screen can wake.
bool inwInputPending() {
  return digitalRead(PIN_BUTTON) == LOW || digitalRead(PIN_ROTARY_PRESS) == LOW || keyboard.pending();
}

bool inwCanSaveNow() {
  return dimmer.asleep() || millis() - s_lastDarkAt > 24UL * 3600UL * 1000UL;
}

static bool s_gpsRail = true;   // bringup powers every rail
static uint32_t s_gpsCutAt = 0; // switched off for a second, to start it over
void gpsPower(bool on) {
  if (on == s_gpsRail) return;
  if (on && s_gpsCutAt && sinceNoted(millis(), s_gpsCutAt) < 1000) return;      // asked again on the next pass
  s_gpsCutAt = 0;
  s_gpsRail = on;
  if (on) { expander.enableRail(EXP_GPS_EN, 20); gps.begin(); }
  else expander.digitalWrite(EXP_GPS_EN, LOW);
}

// The NFC chip, powered only while an NFC screen is open (nfcapp.cpp). Unpowered,
// its select must not be driven high into it (that feeds the chip through its
// pin), and it can't answer the bus, so the pin is let go; powered, it idles
// high before the rail comes up, as setup() has every select on the bus.
void nfcPower(bool on) {
  if (on) {
    pinMode(PIN_NFC_CS, OUTPUT); digitalWrite(PIN_NFC_CS, HIGH);
    expander.enableRail(EXP_NFC_EN, 10);
  } else {
    expander.pinMode(EXP_NFC_EN, OUTPUT);   // the expander keeps the last run's state over a restart
    expander.digitalWrite(EXP_NFC_EN, LOW);
    pinMode(PIN_NFC_CS, INPUT);
  }
}

// GPS draws ~25 mA, more than the rest of the pager put together once the screen
// is off, and it used to stay on around the clock. Keep it on while the screen is
// on; with the screen off, give it a two-minute window every half hour so the
// clock and the advert position stay fresh.
static void gpsSchedule() {
  const bool window = millis() % 1800000UL < 120000UL;
  if (power::eco()) {
    // ECO: reconcile the rail every loop, including after settings are restored,
    // since a rail left on keeps it out of light sleep. Field tools still win.
    gpsPower(field::wantsGps() || (ui_settings.gpsOn && !power::saver() && (!dimmer.asleep() || window)));
    return;
  }
  // Range test, SOS and the trail need a live position whatever the settings say.
  // When the last of them stops, hand the rail back to the normal rules.
  static bool fieldHad = false;
  if (field::wantsGps()) { fieldHad = true; gpsPower(true); return; }
  if (fieldHad) { fieldHad = false; if (!ui_settings.gpsOn || power::saver()) gpsPower(false); }
  if (!ui_settings.gpsOn || power::saver()) return;   // those paths switch it themselves
  gpsPower(!dimmer.asleep() || window);
}

// ---- alerts ------------------------------------------------------------------------------------
static bool quietHours() {
  if (ui_settings.dnd) return true;
  if (!ui_settings.dndSchedule || !app::timeValid()) return false;
  const time_t t = (time_t)app::now() + regional::offsetMin(app::now()) * 60;
  struct tm tm;
  gmtime_r(&t, &tm);
  const uint8_t h = tm.tm_hour, a = ui_settings.dndStart, b = ui_settings.dndEnd;
  return a <= b ? (h >= a && h < b) : (h >= a || h < b);
}

bool app::soundAllowed() { return ui_settings.sound && !quietHours(); }

enum class AlertKind : uint8_t { Msg, Dm, Mention };

static void alert(const char* title, const char* text, AlertKind kind, bool silent = false) {
  const ThemeSpec& th = app::themeSpec();
  const Jingle* sound = kind == AlertKind::Dm ? th.dm : kind == AlertKind::Mention ? th.mention : th.msg;
  const VibePattern& vibe = kind == AlertKind::Dm ? th.vibeDm : kind == AlertKind::Mention ? th.vibeMention : th.vibeMsg;
  // Face down on a table (with that setting on): no light, no sound, no buzz.
  motion::refreshForAlert(dimmer.asleep());
  const bool faceDown = motion::faceDown();
  if (ui_settings.wakeOnMessage && !silent && !faceDown) dimmer.wake();
  nav.banner(title, text);
  flow::ripple(L::W / 2, 40);
  if (silent || quietHours() || faceDown) return;
  if (ui_settings.vibrate) haptic.pattern(vibe.seq, vibe.n);
  if (ui_settings.sound) jingle.play(sound);
  if (ui_settings.kbFlash) { keyboard.setBacklight(255); s_kbFlashUntil = millis() + 2500; }
  ext::alert();
}

// This chat is being looked at: open, the screen lit, and not under the lock face. Under it, lit
// for ten seconds by the message before, the next one was marked read, that one with it, without
// a sound.
static bool inView(const ConvKey& k) {
  if (match::onTop() || table::onTop()) return false;      // a game lies over the chat
  return g_openConv == k && !dimmer.asleep() && !(nav.top() && nav.top()->isLock());
}

static void onNodeEvent(NodeEvent e, const void* arg) {
  switch (e) {
    case NodeEvent::DirectMsg:
    case NodeEvent::RoomMsg: {
      const ContactInfo* c = (const ContactInfo*)arg;
      const ConvKey k = ConvKey::contact(c->id.pub_key);
      HistMsg* m = history.last(k);
      if (!m) return;
      // A move in a game with them (matches.h, tableview.h): the board takes it, whoever may be told of it.
      char said[96] = "";
      uint32_t game = 0;
      const bool dm = e == NodeEvent::DirectMsg;
      const bool move = dm && match::received(*c, m->text, said, sizeof(said), game);
      const bool board = dm && !move && table::received(*m, said, sizeof(said), game);
      if ((move && match::watching(c->id.pub_key, game)) || (board && table::watching(k, game))) {
        if (history.unread(k) == 1) history.markRead(k);
        if (ui_settings.keyHaptics) haptic.tick();
        nav.invalidate();
        return;
      }
      if (inView(k)) { history.markRead(k); if (ui_settings.keyHaptics) haptic.tick(); return; }
      const bool room = e == NodeEvent::RoomMsg;
      const uint8_t mode = notifyMode(k);
      if (mode == NM_MUTED) return;
      if (mode == NM_MENTIONS && !(m->flags & HF_MENTION)) return;
      if (mode == NM_DEFAULT && (room ? !ui_settings.notifyRoom : !ui_settings.notifyDM)) return;
      char text[200];
      if (room) snprintf(text, sizeof(text), "%s: %s", m->sender, m->text);
      else if ((move || board) && *said) strlcpy(text, said, sizeof(text));
      else if (!match::wordsOf(m->text, text, sizeof(text)) && !table::wordsOf(m->text, text, sizeof(text))) strlcpy(text, m->text, sizeof(text));
      alert(c->name, text, room ? AlertKind::Msg : AlertKind::Dm, mode == NM_SILENT);
      break;
    }
    case NodeEvent::ChannelMsg: {
      const int idx = *(const int*)arg;
      ChannelDetails ch;
      if (!g_node || idx < 0 || !g_node->getChannel(idx, ch)) return;
      const ConvKey k = ConvKey::channel(ch.channel.secret);
      HistMsg* m = history.last(k);
      if (!m) return;
      if (ui_settings.ignoreOneChar && strlen(m->text) <= 1) { if (inView(k)) history.markRead(k); return; }
      if (inView(k)) { history.markRead(k); return; }
      // A board game's message: told of when it asks for players, or is mine. Others' moves are only in the chat.
      char said[96] = "";
      uint32_t game = 0;
      const bool board = table::received(*m, said, sizeof(said), game);
      if (board && table::watching(k, game)) { if (history.unread(k) == 1) history.markRead(k); nav.invalidate(); return; }
      if (board && !*said) return;
      const bool mention = (m->flags & HF_MENTION) || (board && !strstr(said, "wants to play"));
      const uint8_t mode = notifyMode(k);
      if (mode == NM_MUTED) return;
      if (mode == NM_MENTIONS && !mention) return;
      if (mode == NM_DEFAULT) {                     // the global channel settings
        if (!ui_settings.notifyChannel && !mention) return;
        if (ui_settings.channelMentionsOnly && !mention) return;
      }
      char title[48], text[200];
      snprintf(title, sizeof(title), "%s%s", ch.name, mention ? "  @you" : "");
      snprintf(text, sizeof(text), board ? "%s %s" : "%s: %s", m->sender, board ? said : m->text);
      alert(title, text, mention ? AlertKind::Mention : AlertKind::Msg, mode == NM_SILENT);
      break;
    }
    case NodeEvent::NewContact:
      if (ui_settings.notifyNewContact) nav.banner("New contact", ((const ContactInfo*)arg)->name, 3000);
      break;
    case NodeEvent::Failed: {
      HistMsg* m = history.find(*(const uint32_t*)arg);
      if (m && !inView(m->conv)) nav.toast("a message was not delivered");
      break;
    }
    case NodeEvent::LoginOk:   nav.toast(g_node->loginIsAdmin() ? "logged in as admin" : "logged in"); break;
    case NodeEvent::LoginFail: nav.toast("login failed or timed out"); break;
#if INW_DEV
    case NodeEvent::Regions:   // the scan screen reads it; the developer build prints it
      Serial.printf("[regions] %s: %s\n", ((const ContactInfo*)arg)->name, g_node->regionsReply.names);
      break;
#endif
    default: break;
  }
  nav.statusChanged();
}

// ---- screenshot -----------------------------------------------------------------------------------
static void takeScreenshot() {
  if (!sdMount()) { nav.toast("no sd card"); return; }
  if (!SD.exists("/screenshots")) SD.mkdir("/screenshots");
  char path[48];
  snprintf(path, sizeof(path), "/screenshots/inw_%lu.bmp", (unsigned long)(app::timeValid() ? app::now() : millis()));
  File f = SD.open(path, FILE_WRITE);
  if (!f) { nav.toast("sd write failed"); return; }
  const int W = L::W, H = L::H;
  const uint32_t rowBytes = W * 3, dataSize = rowBytes * H, fileSize = 54 + dataSize;
  uint8_t hdr[54] = { 'B', 'M' };
  auto put32 = [&](int o, uint32_t v) { hdr[o] = v; hdr[o + 1] = v >> 8; hdr[o + 2] = v >> 16; hdr[o + 3] = v >> 24; };
  put32(2, fileSize); put32(10, 54); put32(14, 40); put32(18, W); put32(22, H);
  hdr[26] = 1; hdr[28] = 24; put32(34, dataSize);
  f.write(hdr, 54);
  static uint8_t row[L::W * 3];
  lgfx::rgb888_t px[L::W];
  for (int y = H - 1; y >= 0; y--) {
    display.readRect(0, y, W, 1, px);
    for (int x = 0; x < W; x++) { row[x * 3] = px[x].b; row[x * 3 + 1] = px[x].g; row[x * 3 + 2] = px[x].r; }
    f.write(row, rowBytes);
  }
  f.close();
  f = SD.open(path, FILE_READ);          // the last of it is only written at close(), which reports nothing
  const bool whole = f && f.size() == fileSize;
  if (f) f.close();
  if (!whole) SD.remove(path);
  nav.toast(whole ? "screenshot saved to sd" : "not saved - sd card full?");
}

// ---- USB commands ------------------------------------------------------------------------------------
// A few line commands on the USB serial port, for capturing documentation
// screenshots from a computer (tools/capture_screens.py):
//   shot        stream the screen: "SHOT565 480 222\n" then W*H big-endian RGB565 words
//   theme N     switch theme
//   key C       press a key (\n for enter)
//   home, lock, wheel +N / -N, press
//   ext         what is plugged into the top header, and what IO9 is doing
//   cpu         CPU saver state and actual clock (does not wake the screen)
//   dfu         restart into the ROM's USB download mode, ready for esptool or
//               the web installer (flash with --before no_reset)

// The flag that sends the chip into download mode sits in the RTC domain, which
// the battery keeps alive, so clear it as soon as we're running: one trip into
// flash mode can never turn into a device that always boots there.
static void clearForceDownloadBoot() { REG_WRITE(RTC_CNTL_OPTION1_REG, 0); }

// Restarts into the chip's own download mode: no BOOT/RESET buttons needed.
void app::rebootToFlashMode() {
  archive::flush();
  field::saveLog();
  // Before the contacts: the copy of these on flash is queued, it is the one that counts when NVS
  // won't take them, and a full store can be longer at the contacts than a restart waits.
  ui_settings.save();
  if (g_node) {
    g_node->savePrefsNow();
    if (g_node->hasPendingWork()) g_node->saveContactsNow();
  }
  inwStoreFlush(45000);
  Serial.println("[INW] restarting into usb flash mode");
  Serial.flush();
  delay(200);
  REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
  esp_restart();
}

// The owner's own themes, from squatchmesh.com/theme-maker (themestore.h). The page
// asks what is here, sends one, takes one away, or picks which is showing:
//   themes               -> "[themes] v=1 max=4 active=ID count=N", a "[theme] id=ID <line>"
//                           for each of the owner's, then "[themes] end"
//   theme-set <line>     -> "[theme-set] ok id=ID name=NAME", and it is the theme showing
//   theme-del ID         -> "[theme-del] ok id=ID active=ID"
//   theme-use ID         -> "[theme-use] ok id=ID" (a built-in one, or one of the owner's)
// <line> is theme_custom.h's. Only colours and a name come in, and nothing goes out
// but the same back, so these answer in every build and with the screen locked.
static bool themeCommand(const char* line) {
  char out[themeline::LINE_LEN + 4];
  if (!strcmp(line, "themes")) {
    Serial.printf("[themes] v=1 max=%u active=%u count=%u\n", (unsigned)themes::CUSTOM_MAX,
                  (unsigned)ui_settings.themeId, (unsigned)(themes::count() - THEME_COUNT));
    for (uint8_t n = THEME_COUNT; n < themes::count(); n++) {
      const uint8_t id = themes::idAt(n);
      themeline::format(*themes::custom(id), out, sizeof(out));
      Serial.printf("[theme] id=%u %s\n", (unsigned)id, out);
    }
    Serial.println("[themes] end");
    return true;
  }
  auto show = [](uint8_t id) {
    ui_settings.themeId = id;
    app::applyTheme();
    markUiDirty();
  };
  auto relist = [] { if (View* v = nav.top()) v->resume(); };     // the Theme menu, if it is the one open
  if (!strncmp(line, "theme-set ", 10)) {
    CustomTheme t;
    const char* why = "";
    if (!themeline::parse(line + 10, t, &why)) { Serial.printf("[theme-set] failed: %s\n", why); return true; }
    const int id = themes::put(t);
    if (id < 0) {
      Serial.printf("[theme-set] failed: %s\n", id == -1 ? "full: it already has four of your own, take one off first" : "couldn't be saved");
      return true;
    }
    show((uint8_t)id);
    relist();
    const ThemeSpec& sp = themes::spec((uint8_t)id);
    snprintf(out, sizeof(out), "theme \"%s\" added", sp.name);
    nav.toast(out, 3500);
    logs.add(LOG_INFO, "theme added over usb (slot %d)", id - themes::CUSTOM_BASE);
    Serial.printf("[theme-set] ok id=%d name=%s\n", id, sp.name);
    return true;
  }
  if (!strncmp(line, "theme-del ", 10) || !strncmp(line, "theme-use ", 10)) {
    const bool del = line[6] == 'd';
    const char* tag = del ? "theme-del" : "theme-use";
    char* end = nullptr;
    const long id = strtol(line + 10, &end, 10);
    if (end == line + 10 || *end || id < 0 || id > 255 || !themes::valid((uint8_t)id) || (del && !themes::isCustom((uint8_t)id))) {
      Serial.printf("[%s] failed: no such theme\n", tag);
      return true;
    }
    if (!del) { show((uint8_t)id); Serial.printf("[theme-use] ok id=%ld\n", id); return true; }
    // Taking away the one showing: back to the built-in look it wore.
    const uint8_t look = themes::custom((uint8_t)id)->look;
    themes::remove((uint8_t)id);
    if (ui_settings.themeId == id) show(look < THEME_COUNT ? look : 0);
    relist();
    nav.invalidate();
    Serial.printf("[theme-del] ok id=%ld active=%u\n", id, (unsigned)ui_settings.themeId);
    return true;
  }
  return false;
}

static void usbCommands() {
  static char line[themeline::LINE_LEN + 12];      // the longest thing sent: "theme-set " and a theme
  static uint8_t n = 0;
  while (Serial.available()) {
    const char c = Serial.read();
    if (c != '\n' && c != '\r') { if (n < sizeof(line) - 1) line[n++] = c; continue; }
    line[n] = 0;
    n = 0;
    if (!line[0]) continue;
    // Every build answers the web installer's two questions: "status" (what is on
    // it) and "save" (put everything on flash before it is reset).
    if (!strcmp(line, "status")) {
      // Why the radio is down goes on its own line first, so the installer's report has it.
      if (!s_radioOk && radio_chip[0] == 'n') Serial.printf("[radio] not up: %s\n", s_radioFault);
      Serial.printf("[status] fw=%s radio=%s radio_ok=%d contacts=%d\n",
                    FW_VERSION, radio_chip, s_radioOk ? 1 : 0,
                    g_node ? g_node->getNumContacts() : -1);
      continue;
    }
#if INW_DEV   // ECO / radio diagnostics: developer build only
    if (!strcmp(line, "cpu reset")) {
      power::resetSleepDiagnostics(dimmer.asleep());
      Serial.printf("[diag] counters reset; unplug USB, test, reconnect without reboot, then cpu\r\n");
      continue;
    }
    if (!strcmp(line, "cpu")) {
      Serial.printf("[cpu] saving=%d clock=%lu MHz screen=%s\r\n", power::cpuSaving() ? 1 : 0,
                    (unsigned long)power::cpuClockMhz(), dimmer.asleep() ? "off" : "on");
      Serial.printf("[sleep] enabled=%d state=%s cycles=%lu elapsed_ms=%llu wake=%lu\r\n",
                    power::lightSleep() ? 1 : 0, power::lightSleepStatus(),
                    (unsigned long)power::lightSleepCount(),
                    (unsigned long long)(power::lightSleepMicros() / 1000),
                    (unsigned long)power::lightSleepWakeCause());
      Serial.printf("[sleep] last_ms=%lu max_ms=%lu\r\n",
                    (unsigned long)power::lightSleepLastMs(), (unsigned long)power::lightSleepMaxMs());
      motion::debugPrint();
      power::printSleepDiagnostics();
      Serial.printf("[radio] dio1=%d flag=%d missed_irq_picked_up=%u standby_restarts=%u set_up_again=%u (%s) meshcore_state=%u sync=%04X\r\n",
                    digitalRead(PIN_LORA_DIO1), inwRadioFlagPending() ? 1 : 0, (unsigned)s_radioKicks,
                    (unsigned)s_radioRxKicks, (unsigned)s_radioSetups, s_radioSetupWhy[0] ? s_radioSetupWhy : "-",
                    (unsigned)inwRadioState(), (unsigned)radioSyncWord());
      { char st[160]; radioChipState(st, sizeof(st)); Serial.printf("[radio] chip %s\r\n", st); }
      uint8_t railOut[2] = {}, railCfg[2] = {};
      const bool railsRead = expander.regs(railOut, railCfg);
      Serial.printf("[peripherals] gps_setting=%d gps_rail_requested=%d nfc_active=%d haptic_standby=%d expander_ok=%d out=%02X%02X cfg=%02X%02X\r\n",
        ui_settings.gpsOn, s_gpsRail, app::nfcActive(), haptic.standby(),
        railsRead, railOut[1], railOut[0], railCfg[1], railCfg[0]);
      continue;
    }
#endif
    // The browser installer sends this before it resets the pager, so nothing
    // learned since the last lazy write is lost to the flash. Cheap enough to
    // run on demand: contacts are only written if there is something pending.
    if (!strcmp(line, "save")) {
      ui_settings.save();            // before the contacts, as at a restart
      if (g_node) {
        g_node->savePrefsNow();
        if (g_node->hasPendingWork()) g_node->saveContactsNow();
      }
      archive::flush();
      field::saveLog();
      // Someone is about to flash (the web installer, or a developer). Writes that wait
      // for the screen to go dark (inwSetUserBusy) go now: a dropped frame doesn't
      // matter here, and with the screen on they waited past the 10 s, answered
      // "slow", and the last minutes' changes could miss the update.
      inwSetUserBusy(false);
      const bool landed = inwStoreFlush(10000);      // "ok" means on flash, not just queued
      Serial.printf("[save] %s contacts=%d\n", landed ? "ok" : "slow", g_node ? g_node->getNumContacts() : -1);
      continue;
    }
    // The installer's two tick boxes, sent once the firmware it wrote is up: "start
    // fresh" (contacts, channels and messages go; keys, name and Wi-Fi stay) and
    // "reset everything". Only a mark is left here: the wipe is done on the restart,
    // before anything is running (dataio.h).
    if (!strcmp(line, "wipe-keep-keys") || !strcmp(line, "wipe-everything")) {
      const bool all = !strcmp(line, "wipe-everything");
      const bool ok = wipeRequest(all);
      Serial.printf("[wipe] %s %s\n", ok ? "ok" : "failed", all ? "everything" : "keep-keys");
      Serial.flush();
      if (ok) { delay(500); ESP.restart(); }
      continue;
    }
    if (themeCommand(line)) continue;
#if INW_DEV   // the rest is for the developer build (pio run -e t-lora-pager-dev), never a release:
              // diagnostics, remote control for screenshots, test commands
    // "crash", then "crash last" after the restart: a crash on purpose, to see what is kept of it (crashnote.h) and what the report says.
    if (!strcmp(line, "crash")) { Serial.println("crashing"); Serial.flush(); delay(50); *(volatile int*)4 = 1; }
    if (!strcmp(line, "crash last")) {
      const CrashNote* c = crashnote::last();
      char at[48] = "";
      if (c) c->where(at, sizeof(at));
      Serial.printf("last run: %s; %s\n", c ? at : "no note", c && c->noted ? c->reason : "no crash noted");
      if (c && c->noted) {
        Serial.printf("  task %s core %u%s pc 0x%08lx cause %lu vaddr 0x%08lx at %lu s:", c->task, c->core, c->inInterrupt ? " (interrupt)" : "",
                      (unsigned long)c->pc, (unsigned long)c->cause, (unsigned long)c->vaddr, (unsigned long)c->atS);
        for (int i = 0; i < c->calls; i++) Serial.printf(" 0x%08lx", (unsigned long)c->call[i]);
        char st[80];
        c->stacks(st, sizeof(st));
        Serial.printf("%s\n", st);
      }
      continue;
    }
    // "stacks": how near each of the system's own tasks has come to the end of its stack.
    if (!strcmp(line, "stacks")) { crashnote::printStacks(); continue; }
    // Radio repair tests: knock the chip out of its settings the way it was found
    // (2026-11-19: standby, packet type 16, MeshCore idle and unable to start receive)
    // and watch radioDeafWatch() put it right. "radio setup" sets it up again at once.
    // Panel repair test: "panel break off|rot|fmt|inv|sleep" sends a stray display-off /
    // rotation / pixel format / inversion-off / sleep-in; then lock and wake (or "panel
    // wake") and look: panelRefresh() should have put it right.
    if (!strcmp(line, "panel") || !strncmp(line, "panel ", 6)) {
      const char* what = line[5] ? line + 6 : "";
      auto* p = display.getPanel();
      if (!strcmp(what, "break off")) { p->startWrite(); p->writeCommand(0x28, 1); p->endWrite(); }
      else if (!strcmp(what, "break rot")) { p->startWrite(); p->writeCommand(0x36, 1); p->writeData(0x00, 1); p->endWrite(); }
      else if (!strcmp(what, "break fmt")) { p->startWrite(); p->writeCommand(0x3A, 1); p->writeData(0x66, 1); p->endWrite(); }
      else if (!strcmp(what, "break inv")) { p->startWrite(); p->writeCommand(0x20, 1); p->endWrite(); }
      else if (!strcmp(what, "break sleep")) { p->startWrite(); p->writeCommand(0x10, 1); p->endWrite(); }
      else if (!strcmp(what, "wake")) { s_panelOff = true; panelWake(); }
      else if (!strcmp(what, "init")) { display.init(); display.setRotation(TFT_ROTATION); nav.invalidate(); }
      Serial.printf("[panel] %s: refreshed on %lu wakes\n", *what ? what : "state", (unsigned long)s_panelRefreshes);
      continue;
    }
    // Black-screen hunt (2026-11-20): what the pager believes about its screen, changing
    // nothing - then "bl resync" (backlight chip off for real and back) or "bl N".
    // Nap test (2026-11-21, the grey blank screen after ECO naps): what one light sleep does to the panel's path.
    // Snapshot the SPI2 registers (the panel's, the radio's and the SD's bus), the IO_MUX pads and GPIO-matrix routing
    // of the bus and panel pins, and the GPIO out/enable bits; put the panel to sleep as the dimmer does; one forced
    // nap of 3 s (USB hidden as in ECO: the link drops and comes back); the same snapshot again. "naptest" runs it
    // (the reply comes after USB is back: "napdiff" prints every word that changed)
    if (!strcmp(line, "naptest") || !strcmp(line, "napdiff")) {
      static const int pins[] = { PIN_SPI_SCK, PIN_SPI_MOSI, PIN_SPI_MISO, PIN_TFT_CS, PIN_TFT_DC, PIN_TFT_BL,
                                  PIN_LORA_CS, PIN_SD_CS };
      static const unsigned NSPI = 64, NP = sizeof(pins) / sizeof(pins[0]);
      static uint32_t a[NSPI + 2 * NP + 4], b[NSPI + 2 * NP + 4];
      static bool have = false;
      static esp_err_t napErr = ESP_OK;
      static uint32_t napUs = 0;
      auto snap = [&](uint32_t* s) {
        unsigned k = 0;
        for (unsigned i = 0; i < NSPI; i++) s[k++] = REG_READ(DR_REG_SPI2_BASE + 4 * i);
        for (unsigned i = 0; i < NP; i++) s[k++] = REG_READ(GPIO_PIN_MUX_REG[pins[i]]);
        for (unsigned i = 0; i < NP; i++) s[k++] = REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * pins[i]);
        s[k++] = REG_READ(GPIO_OUT_REG); s[k++] = REG_READ(GPIO_OUT1_REG);
        s[k++] = REG_READ(GPIO_ENABLE_REG); s[k++] = REG_READ(GPIO_ENABLE1_REG);
      };
      if (!strcmp(line, "naptest")) {
        Serial.println("[nap] snapshot, panel to sleep, 3 s nap: USB drops now; then send napdiff");
        Serial.flush();
        delay(200);
        snap(a);
        s_panelOff = false;
        panelSleep();
        delay(150);
        esp_sleep_enable_timer_wakeup(3000000ULL);
        const uint32_t usbPads = REG_READ(USB_SERIAL_JTAG_CONF0_REG);
        REG_WRITE(USB_SERIAL_JTAG_CONF0_REG, (usbPads | USB_SERIAL_JTAG_PAD_PULL_OVERRIDE) & ~USB_SERIAL_JTAG_DP_PULLUP);
        const uint32_t t0 = micros();
        napErr = esp_light_sleep_start();
        napUs = micros() - t0;
        REG_WRITE(USB_SERIAL_JTAG_CONF0_REG, usbPads);
        snap(b);
        have = true;
        panelWake();				// the screen back for the user
        continue;
      }
      if (!have) { Serial.println("[nap] no test run yet: naptest first"); continue; }
      Serial.printf("[nap] err=%d slept_us=%lu\n", (int)napErr, (unsigned long)napUs);
      unsigned changed = 0;
      for (unsigned i = 0; i < NSPI + 2 * NP + 4; i++) {
        if (a[i] == b[i]) continue;
        changed++;
        if (i < NSPI) Serial.printf("[nap] SPI2+0x%02X %08lX -> %08lX\n", 4 * i, (unsigned long)a[i], (unsigned long)b[i]);
        else if (i < NSPI + NP) Serial.printf("[nap] IO_MUX gpio%d %08lX -> %08lX\n", pins[i - NSPI], (unsigned long)a[i], (unsigned long)b[i]);
        else if (i < NSPI + 2 * NP) Serial.printf("[nap] OUT_SEL gpio%d %08lX -> %08lX\n", pins[i - NSPI - NP], (unsigned long)a[i], (unsigned long)b[i]);
        else Serial.printf("[nap] GPIO %s %08lX -> %08lX\n", (const char*[]){"OUT", "OUT1", "ENABLE", "ENABLE1"}[i - NSPI - 2 * NP], (unsigned long)a[i], (unsigned long)b[i]);
      }
      Serial.printf("[nap] %u words changed\n", changed);
      continue;
    }
    if (!strcmp(line, "screen")) {
      Serial.printf("[screen] dimmer=%s light=%u (full %u) fading=%d panel=%s cpu=%lu MHz up=%lus idle=%lus top='%s'\n",
                    dimmer.asleep() ? "asleep" : dimmer.dimmed() ? "dim" : "full", backlight.level(), dimmer.full(),
                    backlight.fading() ? 1 : 0, s_panelOff ? "asleep" : "awake", (unsigned long)getCpuFrequencyMhz(),
                    (unsigned long)(millis() / 1000), (unsigned long)(dimmer.idleFor() / 1000), g_screenTitle);
      Serial.printf("[screen] bl pin: level %d, out %d, enabled %d, iomux %08lX, out_sel %03lX; caught high while off %u\n",
                    (int)((REG_READ(GPIO_IN1_REG) >> (PIN_TFT_BL - 32)) & 1), (int)((REG_READ(GPIO_OUT1_REG) >> (PIN_TFT_BL - 32)) & 1),
                    (int)((REG_READ(GPIO_ENABLE1_REG) >> (PIN_TFT_BL - 32)) & 1), (unsigned long)REG_READ(GPIO_PIN_MUX_REG[PIN_TFT_BL]),
                    (unsigned long)(REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * PIN_TFT_BL) & 0x1FF), (unsigned)s_blCaught);
      continue;
    }
    if (!strncmp(line, "bl ", 3)) {
      if (!strcmp(line + 3, "resync")) backlight.resync();
      else backlight.setNow((uint8_t)atoi(line + 3));
      Serial.printf("[screen] light now %u\n", backlight.level());
      continue;
    }
    if (!strncmp(line, "radio ", 6) && !strcmp(radio_chip, "SX1262")) {
      const char* what = line + 6;
      uint8_t v;
      if (!strcmp(what, "setup")) radioSetupAgain("usb command");
      else if (!strcmp(what, "break stby")) { radio.standby(); }
      else if (!strcmp(what, "break gfsk")) {
        radio.standby(); v = RADIOLIB_SX126X_PACKET_TYPE_GFSK;
        radio.getMod()->SPIwriteStream(RADIOLIB_SX126X_CMD_SET_PACKET_TYPE, &v, 1);
      } else if (!strcmp(what, "break 16")) {
        radio.standby(); v = 0x10;
        radio.getMod()->SPIwriteStream(RADIOLIB_SX126X_CMD_SET_PACKET_TYPE, &v, 1, true, false);
        inwRadioSetIdle();
      } else if (!strcmp(what, "break sync")) {
        const uint8_t sw[2] = {0x34, 0x44};             // the public LoRaWAN sync word
        radio.writeRegister(RADIOLIB_SX126X_REG_LORA_SYNC_WORD_MSB, (uint8_t*)sw, 2);
      } else { Serial.println("[radio] radio setup | radio break stby|gfsk|16|sync"); continue; }
      char st[160]; radioChipState(st, sizeof(st));
      Serial.printf("[radio] %s -> chip %s sync=%04X\r\n", what, st, (unsigned)radioSyncWord());
      continue;
    }
    // Anyone with a USB cable could send "press" or "key" to get past the lock
    // screen, or "shot" to read what's on it. While locked (or dark, which locks)
    // only commands that don't reveal or unlock anything are accepted.
    const bool locked = dimmer.asleep() || (nav.top() && nav.top()->isLock());
    if (locked && (!strcmp(line, "shot") || !strcmp(line, "home") || !strcmp(line, "press") || !strcmp(line, "extpage") ||
                   !strncmp(line, "key ", 4) || !strncmp(line, "wheel ", 6) || !strncmp(line, "theme ", 6))) {
      Serial.println("[usb] pager is locked: unlock it on the device first");
      continue;
    }
    // What the installer's two wipes would remove and keep, without doing either.
    if (!strcmp(line, "wipe-dry") || !strcmp(line, "wipe-dry-all")) { wipeDryRun(line[8] == '-'); continue; }
    // Diagnostic for the "a website update wipes my settings" report: how full
    // NVS is, what it holds, and the settings most likely to be noticed missing.
    if (!strcmp(line, "nvs")) {
      nvs_stats_t st;
      if (nvs_get_stats(nullptr, &st) == ESP_OK)
        Serial.printf("[nvs] used %d / %d entries (%d free, %d namespaces)\n",
                      st.used_entries, st.total_entries, st.free_entries, st.namespace_count);
      else
        Serial.println("[nvs] stats unavailable");
      Preferences p;
      if (p.begin("inw-ui", true)) {
        Serial.printf("[nvs] inw-ui ver=%u blob=%u free=%u\n", p.getUChar("ver", 0),
                      (unsigned)p.getBytesLength("blob"), (unsigned)p.freeEntries());
        p.end();
      } else Serial.println("[nvs] inw-ui missing");
      if (p.begin("inw-keep", true)) {
        Serial.printf("[nvs] inw-keep id=%u ch=%u pr=%u\n", (unsigned)p.getBytesLength("id"),
                      (unsigned)p.getBytesLength("ch"), (unsigned)p.getBytesLength("pr"));
        p.end();
      } else Serial.println("[nvs] inw-keep missing");
      Serial.printf("[ui] theme=%u bright=%u wifi=%d beta=%d lockOnSleep=%d wheelUnlock=%d vol=%u tz=%d zone=%u setup=%u\n",
                    ui_settings.themeId, ui_settings.brightness, ui_settings.wifiOn,
                    ui_settings.betaUpdates, ui_settings.lockOnSleep, ui_settings.wheelUnlock,
                    ui_settings.volume, ui_settings.tzMinutes, ui_settings.tzZone, ui_settings.setupDone);
      Serial.printf("[files] channels2=%d prefs=%d identity=%d contacts3=%d\n",
                    (int)(SPIFFS.exists("/channels2") ? SPIFFS.open("/channels2").size() : -1),
                    (int)(SPIFFS.exists("/prefs.json") ? SPIFFS.open("/prefs.json").size() : -1),
                    (int)(SPIFFS.exists("/identity/_main.id") ? SPIFFS.open("/identity/_main.id").size() : -1),
                    (int)(SPIFFS.exists("/contacts3") ? SPIFFS.open("/contacts3").size() : -1));
      continue;
    }
    // "set <name> <value>" for the handful of settings worth putting back over
    // USB after NVS has been wiped. Refused while locked, like "theme": a cable
    // must not be able to turn the lock screen off.
    if (!strncmp(line, "set ", 4)) {
      if (locked) { Serial.println("[usb] pager is locked: unlock it on the device first"); continue; }
      char name[24] = "";
      long v = 0;
      if (sscanf(line + 4, "%23s %ld", name, &v) != 2) { Serial.println("[set] usage: set <name> <value>"); continue; }
      UiSettings& u = ui_settings;
      bool known = true;
      if (!strcmp(name, "theme") && v >= 0 && v < THEME_COUNT) u.themeId = v;
      else if (!strcmp(name, "bright") && v >= 1 && v <= 16) u.brightness = v;
      else if (!strcmp(name, "vol") && v >= 0 && v <= 100) u.volume = v;
      else if (!strcmp(name, "wifi")) u.wifiOn = v != 0;
      else if (!strcmp(name, "beta")) u.betaUpdates = v != 0;
      else if (!strcmp(name, "lock")) u.lockOnSleep = v != 0;
      else if (!strcmp(name, "wheel")) u.wheelUnlock = v != 0;
      else if (!strcmp(name, "tz")) { u.tzMinutes = v; u.tzZone = 0; }
      else if (!strcmp(name, "zone") && v >= 0 && v <= regional::ZONE_COUNT) u.tzZone = v;
      else known = false;
      if (!known) { Serial.printf("[set] unknown setting '%s'\n", name); continue; }
      u.save();
      app::applyTheme(); app::applyDisplay(); app::applySound();
      markUiDirty(); nav.invalidate();
      Serial.printf("[set] %s = %ld\n", name, v);
      continue;
    }
    // How much SPIFFS is in use and how many files are in it: MeshCore keeps one
    // advert blob per contact, and SPIFFS gets slow when a directory grows.
    if (!strcmp(line, "fs")) {
      Serial.printf("[fs] spiffs %u / %u bytes used\n",
                    (unsigned)SPIFFS.usedBytes(), (unsigned)SPIFFS.totalBytes());
      File root = SPIFFS.open("/");
      int files = 0; size_t bytes = 0;
      for (File f = root.openNextFile(); f; f = root.openNextFile()) { files++; bytes += f.size(); }
      Serial.printf("[fs] %d files, %u bytes\n", files, (unsigned)bytes);
      continue;
    }
    if (!strncmp(line, "sd ", 3)) {         // the card: info | ls | keep | gpt | back | format (dataio.cpp)
      Serial.printf("[sd] %s: %s\n", line + 3, sdTest(line + 3));
      continue;
    }
    if (!strcmp(line, "backup")) {          // same job as Settings -> back up to sd now
      Serial.printf("[backup] %s\n", sdBackupNow(true));
      continue;
    }
    if (!strcmp(line, "log")) {             // the on-device log, including "slow" stalls
      for (uint8_t i = 0; i < logs.count(); i++) Serial.printf("[log] %s\n", logs.line(i));
      Serial.println("[log] end");
      continue;
    }
    if (!strcmp(line, "batt")) { battery.report(); continue; }
    if (!strcmp(line, "gauge")) { battery.configReport(); continue; }   // read-only gauge settings
#if INW_DEV   // developer build only (pio run -e t-lora-pager-dev); never in a release
    // Animations, for checking them with the cable in. One frame as a screenshot:
    //   gbframe -1 / gbframe N   the goodbye screen saving / N ms into the teardown
    //   fx on P / fx off P / fx down P   a transition at P% over the current screen
    // or played live: fx play on|off|down|ping|burst|check|fail|charge
    auto streamShot = [](lgfx::LovyanGFX& src, Canvas& buf) {
      (void)src;
      Serial.flush();
      Serial.printf("SHOT565 %d %d\n", L::W, L::H);
      Serial.write((const uint8_t*)buf.getBuffer(), L::W * L::H * 2);
      Serial.flush();
    };
    // "leanshot S X Y": lock scene S (0 inw, 1 blocks, 2 hero, 3 aurora) leaning X, Y
    // (-1..1) as a screenshot, for checking a scene's edges at full lean.
    if (!strncmp(line, "leanshot ", 9)) {
      char* p = line + 9;
      const int st = (int)strtol(p, &p, 10);
      const float lx = strtof(p, &p), ly = strtof(p, &p);
      Canvas& g = nav.canvas();
      g.fillScreen(theme.bg);
      drawStatusBar(g, theme);
      scenes::lockScene(g, theme, (uint8_t)st, 6.0f, 300.0f, false, 80, 0, lx, ly);
      streamShot(g, g);
      nav.invalidate();
      continue;
    }
    // "talkshot S K LIFT [E [PHASE]]": lock scene S with the sasquatch saying a line of
    // kind K (squatch_talk.h), LIFT px into a hop, E ms into the line (default: just
    // typed out) and looking the part, at walk PHASE (default 6), as a screenshot.
    if (!strncmp(line, "talkshot ", 9)) {
      char* p = line + 9;
      const int st = (int)strtol(p, &p, 10);
      const int k = (int)strtol(p, &p, 10), lift = (int)strtol(p, &p, 10);
      long e = strtol(p, &p, 10);
      float ph = strtof(p, &p);
      if (ph <= 0) ph = 6.0f;
      const talk::Kind kind = (talk::Kind)constrain(k, 0, talk::KIND_COUNT - 1);
      char text[40];
      strlcpy(text, talk::line(kind, 3), sizeof(text));
      if (e <= 0) e = talk::POP_MS + strlen(text) * talk::TYPE_MS + 300;
      SquatchPose pose;
      talk::pose(kind, text, (uint32_t)e, talk::sayMs(text), pose);
      if (lift && kind == talk::SHAKE_HARD) pose.armsUp = 1;       // mid-hop
      Canvas& g = nav.canvas();
      g.fillScreen(theme.bg);
      drawStatusBar(g, theme, false);
      scenes::mascotLift() = lift;
      scenes::mascotPose() = pose;
      scenes::lockScene(g, theme, (uint8_t)st, ph, 300.0f, false, 80, 0, 0, 0);
      scenes::mascotLift() = 0;
      scenes::mascotPose() = SquatchPose();
      int ax, ay;
      talk::anchor((uint8_t)st, lift, ax, ay);
      talk::bubble(g, theme, ax, ay, text, 1.0f, talk::typed(text, (uint32_t)e));
      streamShot(g, g);
      nav.invalidate();
      continue;
    }
    // Wi-Fi: "wifijoin SSID|PASS" tries once without saving anything, "wifiscan"
    // scans, "wifi" prints the state the screens show.
    if (!strncmp(line, "wifijoin ", 9)) {
      char* bar = strchr(line + 9, '|');
      if (bar) { *bar = 0; wifi::testJoin(line + 9, bar + 1); Serial.println("[wifi] joining"); }
      continue;
    }
    if (!strcmp(line, "wifiscan")) { wifi::startScan(); Serial.println("[wifi] scan started"); continue; }
    if (!strcmp(line, "wifi")) {
      Serial.printf("[wifi] status: %s | tile: %s\n", wifi::statusText(), wifi::shortStatus());
      for (uint8_t i = 0; i < wifi::savedCount(); i++)
        Serial.printf("[wifi] saved %u: %s | %s\n", i, wifi::savedSsid(i), wifi::savedState(i));
      Serial.printf("[wifi] scan %s, %d found\n", wifi::scanDone() ? "done" : "not done", wifi::scanCount());
      continue;
    }
    // "fd0": is file descriptor 0 still the console's, and which descriptor does a newly
    // opened file get? "otacheck": one HTTPS request (an update check), then the same.
    // For the HTTPS client's stray close(0) (tls_client.h).
    if (!strcmp(line, "fd0") || !strcmp(line, "otacheck")) {
      if (line[0] == 'o') {
        const ota::Info info = ota::check();
        Serial.printf("[otacheck] %s %s\n", info.ok ? "ok" : "failed", info.ok ? info.version : info.error);
      }
      errno = 0;
      const int fl = fcntl(0, F_GETFL);
      const int e = errno;
      int fd = -1;
      if (sdMount()) {
        fd = open("/sd/fd0test.tmp", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { close(fd); unlink("/sd/fd0test.tmp"); }
      }
      Serial.printf("[fd0] descriptor 0 is %s (fcntl %d, errno %d); a new file on the card gets descriptor %d\n",
                    fl >= 0 || e != EBADF ? "open" : "CLOSED", fl, e, fd);
      continue;
    }
    // "notify": a made-up message alert, as if one had just come in (wakes the screen,
    // banner, sound): for checking what the screen does when a message wakes it.
    if (!strcmp(line, "notify")) {
      const uint32_t t = millis();
      const bool wasOff = s_panelOff;
      alert("Test", "a made-up notification", AlertKind::Msg);
      Serial.printf("[notify] sent; panel was %s\n", wasOff ? "asleep" : "awake");
      (void)t;
      continue;
    }
    // "io9 N": the IO9 mode for now (not saved), then an alert, for checking the pin.
    if (!strncmp(line, "io9 ", 4)) {
      ui_settings.io9Mode = atoi(line + 4) % 3;
      ext::applyPin();
      ext::alert();
      Serial.printf("[ext] io9 mode %u\n", ui_settings.io9Mode);
      continue;
    }
    // "extfake": made-up sensor readings, and the telemetry they would send.
    if (!strcmp(line, "extfake")) {
      ext::fake();
      CayenneLPP lpp(64);
      ext::telemetry(lpp);
      Serial.print("[ext] lpp");
      for (uint8_t i = 0; i < lpp.getSize(); i++) Serial.printf(" %02X", lpp.getBuffer()[i]);
      Serial.println();
      continue;
    }
    // "extshot N": the Top header page (Tools), N rows down, as a screenshot.
    if (!strncmp(line, "extshot", 7)) {
      Canvas& g = nav.canvas();
      g.fillScreen(theme.bg);
      drawStatusBar(g, theme);
      ext::drawPage(g, atoi(line + 7));
      streamShot(display, g);
      nav.invalidate();
      continue;
    }
    if (!strncmp(line, "gbframe ", 8)) {
      Canvas& g = nav.canvas();
      goodbyeFrame(g, 1234, atoi(line + 8));
      streamShot(g, g);
      nav.invalidate();
      continue;
    }
    // "fx on 40 t2": optional tN renders in theme N just for this frame; the
    // setting itself is put back untouched.
    if (!strncmp(line, "fx on ", 6) || !strncmp(line, "fx off ", 7) || !strncmp(line, "fx down ", 8)) {
      const uint8_t kind = line[3] == 'o' && line[4] == 'n' ? 0 : line[3] == 'o' ? 1 : 2;
      const float p = atoi(line + (kind == 0 ? 6 : kind == 1 ? 7 : 8)) / 100.0f;
      const char* tp = strstr(line, " t");
      const uint8_t saved = ui_settings.themeId;
      if (tp && atoi(tp + 2) < THEME_COUNT) { ui_settings.themeId = atoi(tp + 2); app::applyTheme(); }
      Canvas* o = fx::scratch();
      if (o) {
        nav.compose();
        fx::render(kind, nav.canvas(), *o, p);
        streamShot(*o, *o);
      } else Serial.println("[fx] no memory for the scratch frame");
      if (ui_settings.themeId != saved) { ui_settings.themeId = saved; app::applyTheme(); }
      nav.invalidate();
      continue;
    }
    // "fx fx NAME tN": an overlay effect frozen partway, as a screenshot:
    // NAME is ping, burst, check or charge, drawn over the current screen.
    if (!strncmp(line, "fx fx ", 6)) {
      const char* w = line + 6;
      const char* tp = strstr(line, " t");
      const uint8_t saved = ui_settings.themeId;
      if (tp && atoi(tp + 2) < THEME_COUNT) { ui_settings.themeId = atoi(tp + 2); app::applyTheme(); }
      if (!strncmp(w, "ping", 4))   { fx::ping(L::W / 2 - 60, L::H / 2); fx::ping(L::W / 2 + 60, L::H / 2); }
      if (!strncmp(w, "burst", 5))  fx::burst(L::W / 2, L::H / 2);
      if (!strncmp(w, "check", 5))  fx::check(L::W / 2, L::H / 2);
      if (!strncmp(w, "charge", 6)) fx::charge(73);
      delay(!strncmp(w, "charge", 6) ? 900 : !strncmp(w, "check", 5) ? 350 : 220);
      nav.compose();
      if (!strncmp(w, "radar", 5)) {                 // the Discover scope, mid-sweep, with blips
        Canvas& g = nav.canvas();
        g.fillRect(0, L::BODY_Y, L::W, L::H - L::BODY_Y, theme.bg);
        fx::radar(g, 92, 132, 82, 0.9f);
        fx::blip(g, 120, 100, 0, false);
        fx::blip(g, 60, 160, 0, true);
        fx::blip(g, 140, 170, 1, false);
      }
      fx::draw(nav.canvas());
      streamShot(nav.canvas(), nav.canvas());
      if (ui_settings.themeId != saved) { ui_settings.themeId = saved; app::applyTheme(); }
      nav.invalidate();
      continue;
    }
    if (!strncmp(line, "fx play ", 8)) {
      const char* w = line + 8;
      if (!strcmp(w, "on"))        { nav.compose(); display.fillScreen(TFT_BLACK); fx::screenOn(nav.canvas()); }
      else if (!strcmp(w, "off"))  { nav.compose(); fx::screenOff(nav.canvas()); delay(400); }
      else if (!strcmp(w, "down")) { nav.compose(); fx::powerDown(nav.canvas()); delay(400); }
      else if (!strcmp(w, "ping"))   { fx::ping(L::W / 2, L::H / 2); fx::ping(120, 120); }
      else if (!strcmp(w, "burst"))  fx::burst(L::W / 2, L::H / 2);
      else if (!strcmp(w, "check"))  fx::check(L::W / 2, L::H / 2);
      else if (!strcmp(w, "fail"))   fx::fail();
      else if (!strcmp(w, "charge")) fx::charge(app::batteryPct());
      Serial.printf("[fx] played %s\n", w);
      nav.invalidate();
      continue;
    }
    // "tr fwd|back|unlock|lock|wake|sleep MS tN": a screen change MS ms in, as a
    // screenshot, in theme N: from the current screen to a stand-in "new screen"
    // (unlock starts from the lock screen, lock ends on it).
    // "trlive KIND tN": the same played on the panel, printing its frame rate.
    const bool trLive = !strncmp(line, "trlive ", 7);
    if (!strncmp(line, "tr ", 3) || trLive) {
      char kindName[12] = "";
      int ms = 100;
      sscanf(line + (trLive ? 7 : 3), "%11s %d", kindName, &ms);
      const fx::Trans kind = !strcmp(kindName, "back") ? fx::Trans::Back : !strcmp(kindName, "unlock") ? fx::Trans::Unlock
                           : !strcmp(kindName, "lock") ? fx::Trans::Lock : !strcmp(kindName, "wake") ? fx::Trans::Wake
                           : !strcmp(kindName, "sleep") ? fx::Trans::Sleep : fx::Trans::Forward;
      const char* tp = strstr(line, " t");
      const uint8_t saved = ui_settings.themeId;
      if (tp && atoi(tp + 2) < THEME_COUNT) { ui_settings.themeId = atoi(tp + 2); app::applyTheme(); }
      Canvas to;
      to.setColorDepth(16);
      to.setPsram(true);
      Canvas* out = fx::scratch();
      if (out && to.createSprite(L::W, L::H)) {
        View* lockView = (kind == fx::Trans::Unlock || kind == fx::Trans::Lock) ? makeLockView() : nullptr;
        nav.compose();                               // "from": whatever is showing
        if (kind == fx::Trans::Unlock) lockView->draw(nav.canvas());
        if (kind == fx::Trans::Lock) lockView->draw(to);
        else {
          to.fillScreen(theme.bg);
          drawStatusBar(to, theme);
          drawHeader(to, "New screen", "demo");
          to.setFont(&fonts::Font4);
          to.setTextColor(theme.green, theme.bg);
          to.drawString("Squatch Mesh", 24, 60);
          to.setFont(&fonts::Font2);
          for (int i = 0; i < 5; i++) {
            const int y = 100 + i * 22;
            if (i == 1) to.fillRect(0, y - 2, L::W, 22, theme.focus);
            to.setTextColor(i == 1 ? theme.green : theme.txt, i == 1 ? theme.focus : theme.bg);
            to.drawString(i == 0 ? "messages" : i == 1 ? "contacts" : i == 2 ? "map" : i == 3 ? "tools" : "settings", 24, y);
          }
        }
        delete lockView;
        if (trLive) {
          nav.canvas().pushSprite(&display, 0, 0);
          const uint32_t f0 = fx::framesDrawn(), t0 = millis();
          fx::transition(kind, nav.canvas(), to);
          const uint32_t el = millis() - t0, n = fx::framesDrawn() - f0;
          Serial.printf("[tr] %s theme %u: %lu frames in %lu ms, %.1f fps\n", kindName, ui_settings.themeId,
                        (unsigned long)n, (unsigned long)el, n * 1000.0f / (el ? el : 1));
          delay(700);
        } else {
          fx::transitionFrame(kind, nav.canvas(), to, *out, ms);
          Serial.printf("[trframe] %s %d t%u\n", kindName, ms, ui_settings.themeId);   // says which picture follows
          streamShot(*out, *out);
        }
        to.deleteSprite();
      } else Serial.println("[fx] no memory");
      if (ui_settings.themeId != saved) { ui_settings.themeId = saved; app::applyTheme(); }
      nav.invalidate();
      continue;
    }
    // "drawtime tN": how long the current screen takes to draw into the canvas and
    // to send to the panel, averaged over 5, in theme N (the setting is put back).
    if (!strncmp(line, "drawtime", 8)) {
      const char* tp = strstr(line, " t");
      const uint8_t saved = ui_settings.themeId;
      if (tp && atoi(tp + 2) < THEME_COUNT) { ui_settings.themeId = atoi(tp + 2); app::applyTheme(); }
      nav.compose();                                // warm up (first draw builds caches)
      uint32_t t0 = millis();
      for (int i = 0; i < 5; i++) nav.compose();
      const uint32_t c = (millis() - t0) / 5;
      t0 = millis();
      for (int i = 0; i < 5; i++) nav.canvas().pushSprite(&display, 0, 0);
      const uint32_t p = (millis() - t0) / 5;
      Serial.printf("[draw] theme %u, top '%s' lock=%d: draw %lums, send %lums\n", ui_settings.themeId,
                    g_screenTitle, nav.top() && nav.top()->isLock() ? 1 : 0, (unsigned long)c, (unsigned long)p);
      if (ui_settings.themeId != saved) { ui_settings.themeId = saved; app::applyTheme(); }
      Serial.printf("[draw] slide: %lu pictures, %luus each\n", (unsigned long)nav.slideN, (unsigned long)(nav.slideN ? nav.slideUs / nav.slideN : 0));
      nav.slideN = nav.slideUs = 0;
      static uint16_t* tmp = (uint16_t*)heap_caps_malloc(L::W * flow::BAND * 2, MALLOC_CAP_INTERNAL);
      if (tmp) {                                    // the colours behind it, without the send
        const uint32_t u0 = micros();
        for (int y = 0; y < L::H; y += flow::BAND) flow::band((const uint16_t*)nav.canvas().getBuffer(), L::W, L::H, y, min(flow::BAND, L::H - y), tmp);
        Serial.printf("[draw] flow %luus a picture, %lu rounds so far\n", (unsigned long)(micros() - u0), (unsigned long)nav.flowRounds);
      }
      nav.invalidate();
      continue;
    }
    // "shy" opens Camera Shy (again: a press). "sent": pictures of moving parts since the last
    // time it was asked, how many a second that is and what each took, drawn and sent.
    if (!strcmp(line, "pace")) { const auto& p = flow::pace; Serial.printf("[pace] %u steps, %.1f ms apart, worst %u, %u over 60 ms\n", (unsigned)p.n, p.n > 1 ? (float)p.sum / (p.n - 1) : 0.0f, (unsigned)p.worst, (unsigned)p.late); flow::pace = {}; continue; }
    if (!strcmp(line, "shy")) {
      static View* shy = nullptr;
      if (nav.top() == shy) nav.press(); else { openCameraShy(); shy = nav.top(); }
      Serial.println("[shy] ok");
      continue;
    }
    if (!strcmp(line, "sent")) {
      static uint32_t at = 0;
      const uint32_t ms = max<uint32_t>(1, millis() - at), n = nav.slideN;
      Serial.printf("[sent] %lu pictures in %lu ms, %lu.%lu a second, %luus each\n", (unsigned long)n, (unsigned long)ms,
                    (unsigned long)(n * 1000 / ms), (unsigned long)(n * 10000 / ms % 10), (unsigned long)(n ? nav.slideUs / n : 0));
      nav.slideN = nav.slideUs = 0; at = millis();
      continue;
    }
    // "gsnd": how the games' mixer does; with a game open, "gsnd play" is a row of test tones.
    if (!strncmp(line, "gsnd", 4)) {
      const gsnd::Stats s = gsnd::stats();
      Serial.printf("[gsnd] speaker %d busy %d heard %d, %d voices, queue %d ms %s, longest mix %lu us, latest feed %lu ms, holes %lu; internal %u kB free, largest %u\n", gsnd::speaker(), gsnd::busy(),
                    gsnd::can(), s.voices, s.ring, s.direct ? "written straight to the DMA" : "through the driver", (unsigned long)s.mixUs, (unsigned long)s.lateMs, (unsigned long)s.holes,
                    (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
      if (strstr(line, "play")) {
        const gsnd::Patch p = {3, 9, 0, false, {}, {{gsnd::SINE, 140, 0, 4, 80, 120, 440, 0}, {gsnd::SINE, 140, 220, 4, 80, 120, 660, 0}, {gsnd::SINE, 140, 440, 4, 80, 300, 880, 0}}};
        Serial.printf("[gsnd] handle %d\n", gsnd::synth(p));
      }
      continue;
    }
    // "snd": a 1 s test tone, reporting each stage of the audio path.
    if (!strcmp(line, "snd")) {
      uint8_t o[2] = {0, 0}, c[2] = {0, 0};
      const bool er = expander.regs(o, c);
      Serial.printf("[snd] codec ok=%d sound=%d vol=%u busy=%d; expander read=%d out %02X %02X cfg %02X %02X\n", codec.ok(),
                    ui_settings.sound, ui_settings.volume, jingle.playing(), er, o[0], o[1], c[0], c[1]);
      expander.digitalWrite(EXP_AMP_EN, HIGH);
      expander.regs(o, c);
      Serial.printf("[snd] amp on: out %02X cfg %02X (pin 1 must be out=1, cfg=0)\n", o[0], c[0]);
      delay(60);
      if (!codec.start()) Serial.println("[snd] codec start FAILED");
      else {
        codec.setVolumePercent(90);
        codec.setMute(false);
        Serial.print("[snd] regs");
        const uint8_t rs[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x10,
                              0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x1B, 0x1C, 0x31, 0x32, 0x37, 0x44, 0x45};
        for (uint8_t r : rs) Serial.printf(" %02X=%02X", r, codec.reg(r));
        Serial.println();
        Serial.print("[snd] gdma out peri_sel");
        for (int ch = 0; ch < 5; ch++) Serial.printf(" ch%d=%u", ch, (unsigned)GDMA.channel[ch].out.peri_sel.sel);
        Serial.println("  (0 SPI2, 3 I2S0, 63 none)");
        static int16_t buf[256];
        size_t total = 0;
        const uint32_t t0 = millis();
        for (int blk = 0; blk < 62; blk++) {                 // ~1 s of 1 kHz
          for (int i = 0; i < 256; i++) buf[i] = (int16_t)(12000 * sinf((blk * 256 + i) * 6.2832f * 1000 / 16000));
          size_t bw = 0;
          i2s_write(I2S_NUM_0, buf, sizeof(buf), &bw, pdMS_TO_TICKS(200));
          total += bw;
        }
        Serial.printf("[snd] wrote %u of %u bytes in %lu ms (should be all, ~1000 ms)\n", (unsigned)total, 62u * 512u,
                      (unsigned long)(millis() - t0));
        codec.stop();
      }
      expander.digitalWrite(EXP_AMP_EN, LOW);
      continue;
    }
    if (!strcmp(line, "powershow")) {
      powerOffShow();
      Serial.println("[power] show done (still on)");
      nav.invalidate();
      continue;
    }
    // Run from the battery with the cable still in, to check the figure on
    // battery. Turns itself back off after the given minutes (at most 30).
    if (!strncmp(line, "batt hiz ", 9)) {
      const int min = atoi(line + 9);
      if (min > 0) { battery.setHiZ(true); s_hizUntil = (millis() + constrain(min, 1, 30) * 60000UL) | 1; }
      else { battery.setHiZ(false); s_hizUntil = 0; }
      battery.report();
      continue;
    }
    // Power tests with "batt hiz": what each part costs. Nothing here is saved.
    //   pw cpu 80|160|240   pw wifi 0|1   pw ble 0|1   pw nfc|drv|sock|kb|sd 0|1 (rails)
    if (!strncmp(line, "pw ", 3)) {
      char what[8] = ""; int v = 0;
      if (sscanf(line + 3, "%7s %d", what, &v) == 2) {
        if (!strcmp(what, "cpu")) setCpuFrequencyMhz(v);
        else if (!strcmp(what, "wifi")) wifi::setEnabled(v != 0);
        else if (!strcmp(what, "ble")) bleSetEnabled(v != 0);
        else if (!strcmp(what, "nfc")) nfcPower(v != 0);
        else if (!strcmp(what, "drv")) expander.digitalWrite(EXP_DRV_EN, v ? HIGH : LOW);
        else if (!strcmp(what, "sock")) expander.digitalWrite(EXP_GPIO_EN, v ? HIGH : LOW);
        else if (!strcmp(what, "kb")) expander.digitalWrite(EXP_KB_EN, v ? HIGH : LOW);
        else if (!strcmp(what, "sd")) expander.digitalWrite(EXP_SD_EN, v ? HIGH : LOW);
        else if (!strcmp(what, "gps")) gpsPower(v != 0);
        else if (!strcmp(what, "amp")) expander.digitalWrite(EXP_AMP_EN, v ? HIGH : LOW);
        else if (!strcmp(what, "lora")) expander.digitalWrite(EXP_LORA_EN, v ? HIGH : LOW);
      }
      Serial.printf("[pw] cpu %lu MHz wifi %d ble %d (connected %d)\n", (unsigned long)getCpuFrequencyMhz(),
                    wifi::enabled(), bleEnabled(), bleConnected());
      continue;
    }
#endif
    if (!strcmp(line, "poweroff")) {        // same path as the menu; refuses with USB in
      if (!app::powerOff("usb command")) Serial.println("[power] refused: USB is plugged in");
      continue;
    }
    // Region scopes: "regions" shows them; "regions ask [name]" puts MeshCore's
    // regions request to a repeater in direct range (by name, or the one heard
    // most recently with no hops) and the answer prints when it comes.
    if (!strncmp(line, "regions", 7) && g_node) {
      if (!strcmp(line, "regions scan")) {         // what "ask repeaters nearby" does, printed
        Serial.println(s_usbScan.start() ? "[regions] listening for repeaters in range..." : "[regions] radio busy");
      } else if (!strncmp(line, "regions ask", 11)) {
        const char* want = line[11] == ' ' ? line + 12 : "";
        ContactInfo best, c;
        bool found = false;
        ContactsIterator it = g_node->startContactsIterator();
        while (it.hasNext(g_node, c)) {
          if (c.type != ADV_TYPE_REPEATER) continue;
          if (*want ? !strcasestr(c.name, want) : c.out_path_len != 0) continue;
          if (!found || c.lastmod > best.lastmod) { best = c; found = true; }
        }
        if (!found) Serial.println("[regions] no such repeater in direct range (try: regions ask <name>)");
        else Serial.printf("[regions] asking %s: %s\n", best.name, g_node->requestRegions(best.id.pub_key) ? "sent" : "failed");
      } else {
        Serial.printf("[regions] default: %s\n", *regions::defaultName() ? regions::defaultName() : "(none: flood)");
        for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
          ChannelDetails ch;
          if (g_node->getChannel(i, ch) && ch.name[0])
            Serial.printf("[regions]   %-20s %s\n", ch.name, (*regions::effective(ch.channel.secret) ? regions::effective(ch.channel.secret) : "(flood)"));
        }
      }
      continue;
    }
    // What is plugged into the top header, and what IO9 is doing.
    // "who TEXT": this node, and how it sees every contact with TEXT in its name (its
    // route, when it was last heard). "dm NAME|words": a direct message to the first
    // contact with NAME in its name, sent the way the chat screen sends one; node.cpp
    // prints each try and the delivery in this build.
    if (!strncmp(line, "who", 3) || !strncmp(line, "dm ", 3)) {
      if (!g_node) { Serial.println("[who] node not running"); continue; }
      const bool dm = line[0] == 'd';
      String want = dm ? String(line + 3) : String(line[3] ? line + 4 : "");
      String words;
      const int bar = want.indexOf('|');
      if (dm && bar >= 0) { words = want.substring(bar + 1); want = want.substring(0, bar); }
      want.toLowerCase();
      if (!dm) {
        char hex[10];
        mesh::Utils::toHex(hex, g_node->self_id.pub_key, 4);
        hex[8] = 0;
        const NodePrefs& p = g_node->prefs();
        Serial.printf("[who] me: %s  key %s  %.3f MHz sf%u bw%.1f cr%u tx%d  %d contacts, clock %lu\n", g_node->name(), hex,
                      p.freq, p.sf, p.bw, p.cr, p.tx_power_dbm, g_node->getNumContacts(), (unsigned long)app::now());
      }
      int shown = 0;
      for (int i = 0; i < g_node->getNumContacts(); i++) {
        ContactInfo c;
        if (!g_node->getContactByIdx(i, c)) continue;
        String n = c.name;
        n.toLowerCase();
        if (want.length() && n.indexOf(want) < 0) continue;
        if (!want.length() && !(c.flags & 0x01)) continue;        // no text: the favourites
        if (dm) {
          const ConvKey k = ConvKey::contact(c.id.pub_key);
          const uint32_t id = history.add(k, HF_OUT, ST_SENDING, g_node->name(), words.c_str(), app::now());
          Serial.printf("[dm] to %s: %s\n", c.name, g_node->sendDM(c.id.pub_key, words.c_str(), id) ? "queued" : "could not send");
          shown++;
          break;
        }
        if (++shown > 14) { Serial.println("[who] ...more"); break; }
        char hex[10];
        mesh::Utils::toHex(hex, c.id.pub_key, 4);
        hex[8] = 0;
        Serial.printf("[who] %-24s key %s type %u fav %u route %d  heard %ld s ago  advert %lu\n", c.name, hex, c.type, c.flags & 1,
                      c.out_path_len == OUT_PATH_UNKNOWN ? -1 : (int)(c.out_path_len & 63),
                      c.lastmod ? (long)(app::now() - c.lastmod) : -1L, (unsigned long)c.last_advert_timestamp);
      }
      if (!shown) Serial.println("[who] no contact with that in its name");
      continue;
    }
    if (!strcmp(line, "ext")) { ext::report(); continue; }
    // What the motion sensor sees: which way is down, how still, face down or not.
    if (!strcmp(line, "motion")) { motion::debugPrint(); continue; }
    // "saver 1" / "saver 0": battery saver on or off, as the Battery menu does it.
    if (!strncmp(line, "saver ", 6)) { power::setSaver(line[6] == '1'); motion::debugPrint(); continue; }
    // "mandown N": the man-down alarm's minutes (0 off), without the menu. "mandown N usb"
    // lets it count while plugged in, which it otherwise waits out.
    if (!strncmp(line, "mandown ", 8)) {
      field::manDownOnUsb = strstr(line, "usb") != nullptr;
      motion::setManDownMin((uint8_t)atoi(line + 8));
      motion::debugPrint();
      continue;
    }
    dimmer.note();
    if (!strcmp(line, "stores")) {
      storeReport();
    } else if (!strcmp(line, "recover")) {
      Serial.printf("[stores] %s\n", recoverMissingContacts());
      storeReport();
    } else if (!strcmp(line, "shot")) {
      // Compose the current screen into the canvas and send that: exact
      // colours, unlike reading the panel back.
      View* v = nav.top();
      Canvas& g = nav.canvas();
      g.fillScreen(theme.bg);
      if (v && !v->isLock()) drawStatusBar(g, theme);
      if (v) v->draw(g);
      nav.drawOverlays(g);
      Serial.flush();
      Serial.printf("SHOT565 %d %d\n", L::W, L::H);
      Serial.write((const uint8_t*)g.getBuffer(), L::W * L::H * 2);
      Serial.flush();
    } else if (!strncmp(line, "theme ", 6)) {
      const int t = atoi(line + 6);
      if (t >= 0 && t < THEME_COUNT) { ui_settings.themeId = t; app::applyTheme(); markUiDirty(); }
    } else if (!strncmp(line, "key ", 4)) {
      nav.key(line[4] == '\\' && line[5] == 'n' ? '\n' : line[4]);
    } else if (!strcmp(line, "home")) {
      nav.popToHome();
    } else if (!strcmp(line, "lock")) {
      app::lock();
    } else if (!strncmp(line, "wheel ", 6)) {
      nav.rotate(atoi(line + 6));
    } else if (!strcmp(line, "press")) {
      nav.press();
    } else if (!strcmp(line, "dfu")) {
      app::rebootToFlashMode();
    } else if (!strcmp(line, "extpage")) {
      ext::openPage();
    } else if (!strcmp(line, "qr")) {          // the "show my QR code" screen
      qr::showMine();
    }
    nav.invalidate();
#endif
  }
}

// ---- boot screen ---------------------------------------------------------------------------------
// The INW mark and wordmark, with a thin progress bar underneath. Steps that fail
// are listed below the bar; everything else only goes to the serial log.
constexpr int BOOT_STEPS = 12;
static int s_bootStep = 0, s_bootErrY = 196;

// A small mesh: five nodes, each linked to its neighbours. While booting, a
// packet hops round the outer ring so a slow step never looks like a freeze.
static const int16_t LOGO_NX[] = {88, 128, 156, 112, 70}, LOGO_NY[] = {58, 44, 90, 126, 108};
static const uint8_t LOGO_LINKS[][2] = {{0,1},{1,2},{2,3},{3,4},{4,0},{0,2},{1,3}};
constexpr int LOGO_X = 54, LOGO_Y = 28, LOGO_W = 124, LOGO_H = 118;   // covers every ring
constexpr uint32_t HOP_MS = 420;

// ox/oy shift the drawing into a sprite; animate=false is the still mark.
static void drawLogoMark(lgfx::LovyanGFX& g, int ox, int oy, uint32_t ms, bool animate) {
  const int hop = (ms / HOP_MS) % 5;                    // links 0..4 are the outer ring
  const float f = (ms % HOP_MS) / (float)HOP_MS;
  for (int i = 0; i < 7; i++) {
    auto& l = LOGO_LINKS[i];
    g.drawLine(LOGO_NX[l[0]] + ox, LOGO_NY[l[0]] + oy, LOGO_NX[l[1]] + ox, LOGO_NY[l[1]] + oy,
               animate && i == hop ? theme.green : theme.greenDim);
  }
  for (int i = 0; i < 5; i++) {
    const bool big = i == 2;
    // the node the packet just reached flares for the first part of the next hop
    const bool lit = animate && i == LOGO_LINKS[(hop + 4) % 5][1] && f < 0.45f;
    g.fillCircle(LOGO_NX[i] + ox, LOGO_NY[i] + oy, big ? 9 : 6, lit ? theme.txt : theme.green);
    g.drawCircle(LOGO_NX[i] + ox, LOGO_NY[i] + oy, (big ? 13 : 9) + (lit ? 1 : 0), lit ? theme.green : theme.greenDim);
  }
  if (animate) {
    auto& l = LOGO_LINKS[hop];
    const int px = LOGO_NX[l[0]] + (LOGO_NX[l[1]] - LOGO_NX[l[0]]) * f + ox;
    const int py = LOGO_NY[l[0]] + (LOGO_NY[l[1]] - LOGO_NY[l[0]]) * f + oy;
    g.fillCircle(px, py, 3, theme.txt);
  }
}


static volatile bool s_animRun = false;
static SemaphoreHandle_t s_animDone = nullptr;

static void bootAnimTask(void*) {
  Canvas spr;
  spr.setColorDepth(16);
  if (spr.createSprite(LOGO_W, LOGO_H)) {
    const uint32_t t0 = millis();
    while (s_animRun) {
      spr.fillScreen(theme.bg);
      drawLogoMark(spr, -LOGO_X, -LOGO_Y, millis() - t0, true);
      { BootDraw turn; spr.pushSprite(&display, LOGO_X, LOGO_Y); }
      vTaskDelay(pdMS_TO_TICKS(40));
    }
    spr.fillScreen(theme.bg);                            // leave the still mark behind
    drawLogoMark(spr, -LOGO_X, -LOGO_Y, 0, false);
    { BootDraw turn; spr.pushSprite(&display, LOGO_X, LOGO_Y); }
    spr.deleteSprite();
  }
  xSemaphoreGive(s_animDone);
  crashnote::ending();
  vTaskDelete(nullptr);
}

static void bootAnimStart() {
  s_drawTurn = xSemaphoreCreateRecursiveMutex();
  s_animDone = xSemaphoreCreateBinary();
  if (!s_animDone) return;                               // no animation, boot goes on as before
  s_animRun = true;
  // core 0, away from setup(); if it can't start, the still logo is already up
  if (xTaskCreatePinnedToCore(bootAnimTask, "bootanim", 4096, nullptr, 1, nullptr, 0) != pdPASS) {
    s_animRun = false;
    vSemaphoreDelete(s_animDone);
    s_animDone = nullptr;
  }
}

static void bootAnimStop() {                             // before anything else owns the screen
  if (!s_animDone) return;
  s_animRun = false;
  xSemaphoreTake(s_animDone, pdMS_TO_TICKS(2000));
}

static void drawBootLogo() {
  display.fillScreen(theme.bg);
  drawLogoMark(display, 0, 0, 0, false);
  display.setFont(&fonts::FreeSansBold24pt7b);
  display.setTextSize(1);                         // "SQUATCH" at size 2 would run off the screen
  display.setTextColor(theme.greenDim);
  display.drawString("SQUATCH", 199, 49);         // offset copy underneath reads as glow
  display.setTextColor(theme.green);
  display.drawString("SQUATCH", 196, 46);
  display.setFont(&fonts::FreeSans12pt7b);
  display.setTextColor(theme.txt);
  display.drawString("M E S H", 198, 106);
  display.setFont(&fonts::Font2);
  display.setTextColor(theme.dim);
  display.drawString("inland northwest  //  " FW_VERSION, 198, 146);
  display.drawRect(90, 184, 300, 5, theme.line);
}

// ---- power-off animation ---------------------------------------------------------
// Boot plays forward: the mesh comes up and a packet hops round it. Power off plays
// it back. While storage flushes the boot screen returns with the packet still
// hopping; then the mesh drops link by link (each snapping with a spark, nodes
// going hollow as they lose their last link, the centre flickering out last), the
// wordmark tears, the boot bar drains, and the theme's power-down
// (fx.cpp) takes it to dark.
static const uint8_t KILL_ORDER[7] = {4, 0, 3, 6, 1, 5, 2};   // outer ring first, centre's links last
constexpr int32_t KILL_STEP = 95, SPARK_MS = 130, TEAR_END = 820, BREAK_MS = 980;

static void goodbyeWordmark(lgfx::LovyanGFX& g, int dx, int32_t tint) {
  g.setFont(&fonts::FreeSansBold24pt7b);
  g.setTextSize(1);
  if (tint < 0) {
    g.setTextColor(theme.greenDim);
    g.drawString("SQUATCH", 199 + dx, 49);          // offset copy underneath reads as glow
    g.setTextColor(theme.green);
  } else {
    g.setTextColor((uint16_t)tint);
  }
  g.drawString("SQUATCH", 196 + dx, 46);
  g.setFont(&fonts::FreeSans12pt7b);
  g.setTextColor(tint < 0 ? theme.txt : (uint16_t)tint);
  g.drawString("M E S H", 198 + dx, 106);
}

// brk < 0: still saving (the boot logo, animated). brk >= 0: ms into the teardown.
static void goodbyeFrame(Canvas& g, uint32_t ms, int32_t brk) {
  g.fillScreen(theme.bg);
  g.setTextDatum(textdatum_t::top_left);
  if (brk < 0) {
    drawLogoMark(g, 0, 0, ms, true);
  } else {
    int32_t linkDead[7], nodeDead[5] = {0, 0, 0, 0, 0};
    for (int p = 0; p < 7; p++) linkDead[KILL_ORDER[p]] = p * KILL_STEP;
    for (int i = 0; i < 7; i++)
      for (int e = 0; e < 2; e++) nodeDead[LOGO_LINKS[i][e]] = max(nodeDead[LOGO_LINKS[i][e]], linkDead[i]);
    for (int i = 0; i < 7; i++) {
      const int x0 = LOGO_NX[LOGO_LINKS[i][0]], y0 = LOGO_NY[LOGO_LINKS[i][0]];
      const int x1 = LOGO_NX[LOGO_LINKS[i][1]], y1 = LOGO_NY[LOGO_LINKS[i][1]];
      const int32_t since = brk - linkDead[i];
      if (since < 0) g.drawLine(x0, y0, x1, y1, theme.greenDim);
      else if (since < 45) g.drawLine(x0, y0, x1, y1, theme.txt);      // flashes white as it snaps
      if (since >= 0 && since < SPARK_MS) {
        const int mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
        g.fillCircle(mx, my, max(1, (int)(4 - since * 4 / SPARK_MS)), since < 60 ? theme.txt : theme.green);
        const int d = 3 + since / 11;                                 // two fragments flying apart
        g.drawLine(mx - d, my - 1, mx - d - 4, my - 3, theme.green);
        g.drawLine(mx + d, my + 1, mx + d + 4, my + 3, theme.green);
      }
    }
    for (int i = 0; i < 5; i++) {
      const bool big = i == 2;
      const int32_t since = brk - nodeDead[i];
      bool up = since < 0;
      if (big && since >= 0 && since < 260) up = (since / 65) % 2 == 1;  // the centre flickers out
      const int x = LOGO_NX[i], y = LOGO_NY[i];
      if (up) {
        g.fillCircle(x, y, big ? 9 : 6, theme.green);
        g.drawCircle(x, y, big ? 13 : 9, theme.greenDim);
      } else {
        g.drawCircle(x, y, big ? 9 : 6, theme.greenDim);            // hollow: offline
      }
    }
  }

  goodbyeWordmark(g, 0, -1);
  if (brk >= 0 && brk < TEAR_END && (brk / 70) % 2 == 0) {
    // A tear: one slice of the wordmark jumps sideways, split red and green.
    const uint32_t h = (uint32_t)(brk / 70 + 1) * 2654435761u;
    const int gy = 44 + (int)((h >> 8) % 78), gh = 4 + (int)((h >> 16) % 12);
    const int dx = (int)((h >> 4) % 19) - 9;
    g.setClipRect(186, gy, 294, gh);
    g.fillRect(186, gy, 294, gh, theme.bg);
    goodbyeWordmark(g, dx - 3, theme.red);
    goodbyeWordmark(g, dx + 2, theme.green);
    g.clearClipRect();
  }

  g.setFont(&fonts::Font2);
  g.setTextColor(theme.dim);
  if (brk < 0) {
    char cap[16];
    snprintf(cap, sizeof(cap), "saving%.*s", (int)((ms / 300) % 4), "...");
    g.drawString(cap, 198, 146);
  } else {
    g.drawString("going dark", 198, 146);
  }
  const float left = brk < 0 ? 1.0f : max(0.0f, 1.0f - brk / 800.0f);   // the boot bar, draining
  g.drawRect(90, 184, 300, 5, theme.line);
  if (left > 0) g.fillRect(91, 185, (int)(298 * left), 3, theme.green);
}

static void powerOffShow() {
  Canvas& g = nav.canvas();
  panelWake();                             // lit only once the panel is awake
  backlight.setLevel(dimmer.full());       // the dimmer isn't ticking from here on
  // Save first, with the boot logo turning, until storage is idle. At most 45 s:
  // an interrupted write leaves the previous file whole anyway.
  const uint32_t t0 = millis();
  for (;;) {
    const bool idle = inwStoreFlush(20);
    const uint32_t t = millis() - t0;
    goodbyeFrame(g, t, -1);
    g.pushSprite(nav.display(), 0, 0);
    if ((idle && t >= 700) || t > 45000) break;
  }
  const uint32_t tb = millis();
  for (;;) {
    const int32_t b = (int32_t)(millis() - tb);
    goodbyeFrame(g, millis() - t0, min(b, BREAK_MS));
    g.pushSprite(nav.display(), 0, 0);
    if (b >= BREAK_MS) break;
  }
  fx::powerDown(g);               // the theme's last word
}

static uint32_t s_bootT0 = 0, s_bootStepAt = 0;   // so a slow boot says which step was slow
static const char* s_stepName[BOOT_STEPS] = {};
static uint32_t s_stepMs[BOOT_STEPS] = {};

static void bootTimingReport() {
  Serial.printf("[boot] took %lums total:", (unsigned long)(millis() - s_bootT0));
  for (int i = 0; i < BOOT_STEPS; i++)
    if (s_stepName[i]) Serial.printf("  %s %lums", s_stepName[i], (unsigned long)s_stepMs[i]);
  Serial.println();
}

static void bootStep(const char* what, bool ok, const char* detail = nullptr) {
  BootDraw turn;
  s_bootStep = min(s_bootStep + 1, BOOT_STEPS);
  const uint32_t at = millis();
  const uint32_t took = at - (s_bootStepAt ? s_bootStepAt : s_bootT0);
  Serial.printf("[boot] %-18s %s %5lums (%lums in) %s\n", what, ok ? "ok" : "FAILED",
                (unsigned long)took, (unsigned long)(at - s_bootT0), detail ? detail : "");
  s_bootStepAt = at;
  crashnote::reached(what);
  // Native USB re-enumerates during a reset, so the early lines above are lost to
  // anyone watching from a PC. Keep them and print the lot once at the end.
  if (s_bootStep <= BOOT_STEPS) { s_stepName[s_bootStep - 1] = what; s_stepMs[s_bootStep - 1] = took; }
  display.fillRect(91, 185, 298 * s_bootStep / BOOT_STEPS, 3, theme.green);
  if (ok || s_bootErrY > 210) return;
  display.setFont(&fonts::Font2);
  display.setTextColor(theme.amber, theme.bg);
  char line[64];
  snprintf(line, sizeof(line), "%s: %s", what, detail && detail[0] ? detail : "not responding");
  display.drawString(line, (L::W - display.textWidth(line)) / 2, s_bootErrY);
  s_bootErrY += 14;
}

static void bootNote(const char* msg) {      // a long step the user should know about
  BootDraw turn;
  display.setFont(&fonts::Font2);
  display.fillRect(0, 194, L::W, 28, theme.bg);
  display.setTextColor(theme.amber, theme.bg);
  display.drawString(msg, (L::W - display.textWidth(msg)) / 2, 198);
}

// ---- safe mode (bootguard.h) -------------------------------------------------------------------------
// Crashed four times in a row with no older firmware to go back to. Only the radio, the messages
// (on screen and to the phone app) and the update over Wi-Fi: no boot animation, themes, games,
// menus or card tidying, and the store is never formatted. Does not return.
static void safeModeDraw(bool fsOk, const char* note) {
  display.fillScreen(theme.bg);
  display.setFont(&fonts::Font2);
  display.setTextDatum(textdatum_t::top_left);
  int y = 4;
  auto line = [&](const char* t, uint16_t c) { display.setTextColor(c, theme.bg); display.drawString(t, 4, y); y += 18; };
  line("SAFE MODE  " FW_VERSION, theme.amber);
  line("Kept crashing while starting.", theme.txt);
  line(!fsOk ? (bootguard::bare() ? "radio and messages left off" : "storage will not open: radio off") : s_radioOk ? "radio on: the phone app works" : "radio not responding", theme.txt);
  line(wifi::connected() ? wifi::statusText() : wifi::savedCount() ? "wi-fi: joining..." : "no saved wi-fi: update over USB", theme.dim);
  line("Press the wheel or Enter to update over Wi-Fi", theme.green);
  line("Turns itself off after 30 minutes unused", theme.dim);
  line(note, theme.amber);
  uint16_t n = 0;
  const History::Chat* c = fsOk ? history.chats(n) : nullptr;
  for (uint16_t i = 0; c && i < n && y + 18 <= display.height(); i++) {
    char m[64];
    snprintf(m, sizeof(m), "%s: %s", c[i].last->sender, c[i].last->text);
    line(m, theme.txt);
  }
}

// Off, from safe mode (safe_off.h). Nothing of the normal way out (the goodbye
// animation, themes) is used: it may be what is crashing.
static void safeModeOff(SafeOff::Why why) {
  const bool flat = why == SafeOff::FLAT;
  Serial.printf("[bootguard] safe mode off: %s\n", flat ? "battery empty" : "not used");
  display.fillScreen(theme.bg);
  display.setFont(&fonts::Font2);
  display.setTextDatum(textdatum_t::top_left);
  display.setTextColor(theme.amber, theme.bg);
  display.drawString(flat ? "Battery empty: turning off" : "Not used for 30 minutes: turning off", 4, 4);
  display.setTextColor(theme.txt, theme.bg);
  display.drawString(flat ? "Plug it in to charge; PWR turns it on" : "PWR or the side button turns it on", 4, 22);
  delay(5000);
  if (g_node) {
    if (g_node->hasPendingWork()) g_node->saveContactsNow();
    g_node->savePrefsNow();
  }
  inwStoreFlush(flat ? 10000 : 45000);
  battSave(true);
  Serial.flush();
  if (s_radioOk) radio_driver.powerOff();
  keyboard.setBacklight(0);
  display.sleep();
  backlight.setLevel(0);
  for (int i = 0; i < 3 && !battery.shipMode(); i++) delay(20);
  delay(3000);
  // Still on (USB went in at the last moment, or the charger didn't take it): the
  // rails off, the backlight held dark, and sleep. The side button wakes it.
  for (uint8_t pin : { EXP_LORA_EN, EXP_GPS_EN, EXP_NFC_EN, EXP_SD_EN, EXP_KB_EN, EXP_GPIO_EN, EXP_DRV_EN, EXP_AMP_EN })
    expander.digitalWrite(pin, LOW);
  pinMode(PIN_TFT_BL, OUTPUT);
  digitalWrite(PIN_TFT_BL, LOW);
  gpio_hold_en((gpio_num_t)PIN_TFT_BL);
  gpio_deep_sleep_hold_en();
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
  esp_deep_sleep_start();
}

static void safeModeRun() {
  Serial.println("[bootguard] safe mode");
  backlight.begin(PIN_TFT_BL, 12);
  keyboard.begin(Wire);
  battery.begin(Wire);
  battRestore();                     // the update's restart saves it: not from nothing
  battery.tick(millis());
  if (rtc.begin(Wire)) {
    RtcTime rt;
    if (rtc.read(rt) && rt.year >= 2025) rtc_clock.setQuiet(epochFrom(rt.year, rt.month, rt.day, rt.hour, rt.minute, rt.second));
  }
  rtc_clock.onSet = writeHardwareRtc;
  const bool ownStore = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "squatch") != nullptr;
  bool fsOk = SPIFFS.begin(false, "/spiffs", 10, ownStore ? "squatch" : nullptr);
  board.battReader = [] { return battery.millivolts(); };
  // The update's restart saves the settings: not defaults over a copy, if NVS came up empty.
  if (fsOk && !ui_settings.cameFromNvs()) ui_settings.restoreIfWiped(false);
  const bool full = fsOk && !bootguard::bare();   // bare: history or the radio is what crashes
  if (full) {
    history.begin();
    regions::begin();
    s_radioOk = nodeBegin();
  }
  wifi::begin();
  wifi::setEnabled(true);
  nav.begin(&display, &theme);        // the update's progress bar draws through it
  crashnote::running();

  char note[64] = "";
  uint32_t drawnAt = 0;
  bool replaceOk = false;             // told what the update would overwrite, and pressed again
  SafeOff off;
  off.used(millis());
  bool sideWas = true;                // held since the start is not a press
  uint32_t vbusAt = 0;
  for (;;) {
    bootguard::tick();
    if (s_radioOk) nodeLoop();
    wifi::tick();
    inwStoreTick();
    if (full) history.tidyTick(false);
    KeyEvent ev;
    bool go = false, used = false;
    while (nextKey(ev)) {
      used = true;
      if (ev.pressed && ev.ch == '\n') go = true;   // the pager sends releases too
    }
    if (rotary.takePress()) go = true;
    if (rotary.takeDetents()) used = true;
    const bool side = digitalRead(PIN_BUTTON) == LOW;
    if (side && !sideWas) used = true;
    sideWas = side;
    // Off when flat, or left alone (safe_off.h). A phone connected to it is using it.
    battery.tick(millis());
    if (millis() - vbusAt >= 1000) { vbusAt = millis(); battery.pollVbus(); }
    if (go || used || bleConnected()) off.used(millis());
    const bool flat = battery.hasReading() && SafeOff::flat(battery.millivolts(), battery.percent());
    const SafeOff::Why why = off.tick(millis(), flat, battery.pluggedIn());
    if (why != SafeOff::STAY) safeModeOff(why);
    if (go) {
      safeModeDraw(full, "checking for an update...");
      ota::Info info = ota::check();
      if (!info.ok) strlcpy(note, info.error, sizeof(note));
      else if (!replaceOk && ota::replacesOther()) {
        replaceOk = true;             // a multi-boot setup: not without being told
        strlcpy(note, "replaces the other firmware: again to do it", sizeof(note));
      } else {
        info.newer = true;            // the same version again is a repair too
        strlcpy(note, ota::install(info), sizeof(note));
      }
      drawnAt = 0;
      off.used(millis());
    }
    if (!drawnAt || millis() - drawnAt > 5000) {
      safeModeDraw(full, note);
      drawnAt = millis() | 1;
    }
    delay(10);
  }
}

void setup() {
  // Backlight dark until the panel is set up and drawn on (backlight.begin() after the
  // boot logo). GPIO42 is also the chip's JTAG MTMS pin and isn't driven by anything
  // until then, so where it rests at power-on decides whether the light comes on over
  // a panel that hasn't been set up yet. Low long enough is also the AW9364's shutdown.
  gpio_hold_dis((gpio_num_t)PIN_TFT_BL);       // held through safe mode's sleep (safeModeOff)
  pinMode(PIN_TFT_BL, OUTPUT);
  digitalWrite(PIN_TFT_BL, LOW);
  clearForceDownloadBoot();     // first thing: one trip into flash mode stays one trip
  bootguard::check();           // before anything that could crash (bootguard.h)
  s_bootT0 = millis();
  Serial.begin(115200);
  delay(150);
  Serial.println("\n[INW] boot " FW_VERSION);
  const int rr = (int)esp_reset_reason();
  report::capture();            // the last run's log lines, before this run's first one
  crashnote::begin();           // where the last run was, if it ended by itself
  {
    const bool byItself = (rr >= ESP_RST_PANIC && rr <= ESP_RST_WDT) || rr == ESP_RST_BROWNOUT;
    char at[48] = "";
    if (byItself && crashnote::last()) crashnote::last()->where(at, sizeof(at));
    logs.add(rr == ESP_RST_POWERON || rr == ESP_RST_SW ? LOG_INFO : LOG_WARN, "start %s: %s%s%s",
             FW_VERSION, endedInWords(rr), at[0] ? " " : "", at);
  }
  ui_settings.load();
  const bool ecoOk = power::initEco();
  if (!bootguard::safe()) {
    themes::load();
    if (!themes::valid(ui_settings.themeId)) ui_settings.themeId = 0;   // one of the owner's that is no longer here
  }

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  rotary.begin(PIN_ROTARY_A, PIN_ROTARY_B, PIN_ROTARY_PRESS);
  // Every chip-select on the shared SPI bus idles high before anything talks on
  // it, or a floating radio/NFC select answers the SD card's traffic.
  for (int cs : { PIN_LORA_CS, PIN_NFC_CS, PIN_SD_CS }) { pinMode(cs, OUTPUT); digitalWrite(cs, HIGH); }

  const bool railsOk = expander.begin(Wire);
  if (railsOk) {
    bringup::powerAllRails(expander);
    // NFC stays powered (2026-11-22). Unpowered (1.2.16-1.2.18), the ST25R3916 still sits on
    // the SPI bus the radio, screen and SD card share, and a chip with no supply drags the
    // lines through its pin diodes: suspected cause of the deaf radio, the bad screen and
    // failing SD writes. ~16 mA is the price.
    nfcPower(true);
    expander.enableRail(EXP_LORA_EN, 20);
    if (!ui_settings.gpsOn) gpsPower(false);
  }

  display.init();
  // Start the shared bus for the SD card and the radio now, while nothing is drawing.
  // Its first begin() hardware-resets the SPI peripheral the panel also uses, and it
  // takes no lock to do it. Left to the SD step, that reset could land in the middle of
  // a boot-animation frame (drawn from its own task) and leave the panel showing junk
  // until the next restart: the "static" that came now and then at power on. Every
  // later begin() is a no-op, so the bus ends up set exactly as before, only safely.
  inw_spi.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, -1);
  display.setRotation(TFT_ROTATION);
  if (bootguard::safe()) {
    const uint8_t chosen = ui_settings.themeId;
    ui_settings.themeId = 0;                   // the plain one, and the choice stays as it was
    app::applyTheme();
    ui_settings.themeId = chosen;
    safeModeRun();
  }
  app::applyTheme();
  if (digitalRead(PIN_BUTTON) == LOW) {        // BOOT held: hardware self test
    backlight.begin(PIN_TFT_BL, 12);
    bringup::scanToSerial(Wire);
    bringup::report(display, Wire);
    while (digitalRead(PIN_BUTTON) == LOW) delay(10);
    delay(3000);
  }
  drawBootLogo();
  bootAnimStart();
  backlight.begin(PIN_TFT_BL, max<uint8_t>(ui_settings.brightness, 1));
  dimmer.begin(&backlight, ui_settings.brightness, 3, ui_settings.dimSecs * 1000UL, ui_settings.sleepSecs * 1000UL);
  dimmer.onScreenState(power::updateCpu);

  bootStep("power rails", railsOk);
  haptic.begin(Wire);
  haptic.setMode(ui_settings.vibeMode);
  bootStep("vibration", haptic.ok());
  bootStep("keyboard", keyboard.begin(Wire));
  keyboard.setBacklight(ui_settings.kbBacklight);
  bootStep("battery gauge", battery.begin(Wire));
  battRestore();
  battery.tick(millis());
  if (battery.present())
    logs.add(battery.configured() ? LOG_WARN : LOG_INFO, "battery %u%% (gauge %u%%) %umV, pack %umAh%s", battery.percent(),
             battery.gaugePercent(), battery.millivolts(), battery.designNow(),
             battery.configured() ? " (was set wrong, fixed)" : "");
  const bool audioOk = codec.begin(Wire);
  jingle.begin(&codec);
  // The amp is powered only while a sound plays (it hisses and drains otherwise).
  jingle.setAmp([](bool on) { expander.digitalWrite(EXP_AMP_EN, on ? HIGH : LOW); });
  if (railsOk) expander.digitalWrite(EXP_AMP_EN, LOW);
  app::applySound();
  bootStep("audio", audioOk);
  if (ui_settings.gpsOn) gps.begin();

  // Clock: the board RTC first, so the mesh has real time from the first packet.
  const bool rtcOk = rtc.begin(Wire);
  RtcTime rt;
  if (rtcOk && rtc.read(rt) && rt.year >= 2025) rtc_clock.setQuiet(epochFrom(rt.year, rt.month, rt.day, rt.hour, rt.minute, rt.second));
  rtc_clock.onSet = writeHardwareRtc;
  bootStep("clock", rtcOk, app::timeValid() ? clockText(app::now(), true) : "not set");

  // Under a multi-boot launcher (bmorcelli's Launcher) every firmware whose storage is
  // called "spiffs" gets the same partition, and Meshtastic formats it as LittleFS: our
  // contacts, settings and messages were wiped on every switch (Andrew, 2026-11-21).
  // Our -full.bin brings a partition of our own, "squatch", which Launcher keeps
  // apart; use it whenever it is there. Everyone else keeps the usual "spiffs".
  const esp_partition_t* ownStore =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "squatch");
  const char* storeLabel = ownStore ? "squatch" : nullptr;
  s_sharedStore = !storeLabel &&
      esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_TEST, nullptr) != nullptr;
  if (storeLabel) Serial.println("[boot] storage: our own partition (\"squatch\", launcher image)");
  else if (s_sharedStore) Serial.println("[boot] storage: launcher's shared \"spiffs\": another firmware can erase it");
  if (ownStore) {
    // Launcher only creates a partition from an image that carries something for it, so
    // the -full.bin carries a 16-byte marker. Launcher writes it over the start of
    // the partition without clearing the rest: whatever was there (another firmware's
    // files, or ours from before a reinstall) would mount half-broken. Seeing the
    // marker, clear the whole partition first; the store then comes back from the SD
    // card and the safety copy like any fresh store (dataio.cpp).
    static const char MARK[16] = {'S','Q','U','A','T','C','H','-','N','E','W','S','T','O','R','E'};
    char head[16] = {0};
    if (esp_partition_read(ownStore, 0, head, sizeof(head)) == ESP_OK && !memcmp(head, MARK, sizeof(head))) {
      bootNote("first start: preparing storage, this takes a few minutes");
      const esp_err_t e = esp_partition_erase_range(ownStore, 0, ownStore->size);
      Serial.printf("[boot] storage: new launcher partition (%u kB) cleared: %s\n",
                    (unsigned)(ownStore->size / 1024), esp_err_to_name(e));
    }
  }
  bool fsOk = SPIFFS.begin(false, "/spiffs", 10, storeLabel);
  if (!fsOk) {
    // First boot on this partition table: the store has to be formatted once.
    bootNote("first start: preparing storage, this takes a few minutes");
    fsOk = SPIFFS.begin(true, "/spiffs", 10, storeLabel);
    { BootDraw turn; display.fillRect(0, 194, L::W, 28, theme.bg); }
  }
  bootStep("storage", fsOk);
  if (fsOk) report::begin();       // restarted from a crash: file what happened
  const bool sdOk = sdMount();
  bootStep("sd card", true, sdOk ? "mounted" : "none");   // no card is normal
  // NVS came up empty (wiped, or another firmware had the board): bring the
  // preferences back from the copies rather than starting at defaults.
  if (fsOk && !ui_settings.cameFromNvs()) {
    const char* from = ui_settings.restoreIfWiped(sdOk);
    if (from) {
      app::applyTheme();
      app::applyDisplay();
      app::applySound();
      if (power::eco()) gpsPower(ui_settings.gpsOn && !power::saver());   // ECO: rail matches the restored setting
      dimmer.setFull(ui_settings.brightness);
      keyboard.setBacklight(ui_settings.kbBacklight);
      logs.add(LOG_WARN, "settings were empty, restored from %s", from);
    }
    // No bootStep here: it would make the progress bar jump on the rare boot
    // that restores. The log line says what happened.
    Serial.printf("[boot] settings           %s\n", from ? from : "defaults (no copy to restore)");
  }   // else importBeforeNode() brings the copy on flash up to date
  // The web installer's "start fresh" or "reset everything", asked for over USB
  // before this start (dataio.h). Done here, with nothing else running yet.
  if (const uint8_t wipe = wipePending()) {
    bootNote(wipe >= 2 ? (L::W < 400 ? "resetting everything" : "resetting everything: this takes a few minutes")
                       : (L::W < 400 ? "starting fresh" : "starting fresh: clearing contacts and messages"));
    wipeNow(wipe, [](int done, int total) {
      char msg[48];
      snprintf(msg, sizeof(msg), "starting fresh: %d of %d", done, total);
      bootNote(msg);
    });
    Serial.println("[wipe] done, restarting");
    Serial.flush();
    delay(600);
    ESP.restart();
  }
  char report[96];
  importBeforeNode(report, sizeof(report));
  if (ui_settings.mirrorWins()) { app::applyTheme(); app::applyDisplay(); app::applySound(); }
  bootStep("restore", true, report);
  bootStep("messages", history.begin());
  regions::begin();                               // channels' region scopes (regions.h)

  board.battReader = [] { return battery.millivolts(); };
  s_radioOk = nodeBegin();
  storeListingOver();
  field::pinSosChannel();
  if (!s_radioOk && radio_why[0]) snprintf(s_radioFault, sizeof(s_radioFault), "no radio answered (%s)", radio_why);
  char rinfo[48] = "";
  // radio_chip says which of the pager's two radios answered.
  if (s_radioOk) snprintf(rinfo, sizeof(rinfo), "%s  %.3f MHz sf%u", radio_chip, g_node->prefs().freq, g_node->prefs().sf);
  else strlcpy(rinfo, "not responding", sizeof(rinfo));
  bootStep("radio", s_radioOk, rinfo);
  if (s_radioOk) logs.add(LOG_INFO, "radio up");
  else logs.add(LOG_ERROR, "radio init failed: %s", s_radioFault);
  if (s_radioOk) keepEssentialsSoon();
  if (s_radioOk) {
    importPrefsAfterNode(report, sizeof(report));
    bootStep("import", true, report);
    g_node->onEvent = onNodeEvent;
    char info[64];
    snprintf(info, sizeof(info), "%s  %d contacts", g_node->name(), g_node->getNumContacts());
    bootStep("mesh node", true, info);
    logs.add(LOG_INFO, "%s", info);
  }
  ext::begin();                                  // sensors on the top header, IO9
  motion::begin();                               // raise to wake, face down, man-down
  bootStep("motion", strcmp(motion::state(), "not responding"), motion::state());
  power::restoreSaver();
  wifi::begin();
  s_bootStep = BOOT_STEPS - 1;
  bootStep("ready", true);
  bootAnimStop();
  bootTimingReport();
  if (ui_settings.bootJingle && ui_settings.sound) jingle.play(app::themeSpec().boot);

  nav.begin(&display, &theme);
  nav.push(makeHomeView());
  if (!ecoOk) nav.toast("could not restore ECO setting", 4000);
  ota::announce();                                // "Updated, now on X" after an update restarted it
  // It went off in someone's hand: say why, or it looks like a fault.
  if (rr == ESP_RST_BROWNOUT) nav.toast("restarted: battery too low", 5000);
  if (history.rescued()) {
    char msg[48];
    snprintf(msg, sizeof(msg), "%u lost messages put back", (unsigned)history.rescued());
    nav.toast(msg, 5000);
  }
  // A new node is named after its key prefix; ask for a real name once.
  if (g_node) {
    char hex[10];
    mesh::Utils::toHex(hex, g_node->self_id.pub_key, 4);
    if (!strcmp(g_node->name(), hex)) {
      prompt("Name this node", "how you appear on the mesh", "", 31, [](const String& s) {
        if (!s.length()) return;
        strlcpy(g_node->prefs().node_name, s.c_str(), sizeof(g_node->prefs().node_name));
        g_node->savePrefsNow();
        g_node->advertZeroHop();
      });
    }
  }
  // Region, time zone and units, once: on top, so it comes before the name.
  if (!ui_settings.setupDone) startSetup();

  // Something failed: the logo stays so it can be read; any key skips it. All well: a glance
  // at the full bar, and on (it was 1.2 s on top of every start).
  const uint32_t until = millis() + (s_bootErrY > 196 ? 5000 : 250);
  while ((int32_t)(millis() - until) < 0) {
    jingle.tick();
    if (rotary.takeDetents() || rotary.takePress()) break;
    KeyEvent ev;
    if (keyboard.read(ev) && ev.pressed) break;
    if (g_node) nodeLoop();
    delay(5);
  }
  nav.invalidate();
  s_uiReady = true;                               // from here on, screen changes animate
  // Run from a launcher on its shared storage: say once per start that another firmware
  // can erase it, and what to install instead (the -full.bin has its own partition).
  if (s_sharedStore) {
    logs.add(LOG_WARN, "launcher: on the shared storage, another firmware can erase it");
    nav.banner("Launcher", "install the -full.bin to keep your data", 10000);
  }
  crashnote::running();
}

// ---- loop -------------------------------------------------------------------------------------------
static void gpsTick() {
  if ((!ui_settings.gpsOn || power::saver()) && !field::wantsGps()) return;
  const uint32_t t0 = millis(), b0 = gps.bytesRead;
  const bool parsed = gps.update();
  if (gps.stuck(s_gpsRail)) {
    logs.add(LOG_WARN, "gps silent, started over");
    gps.again();
    gpsPower(false);                   // gpsSchedule() puts it back on after a second
    s_gpsCutAt = millis() | 1;
  }
  if (millis() - t0 > 100)
    logs.add(LOG_WARN, "gps read %lums, %lu bytes", (unsigned long)(millis() - t0), (unsigned long)(gps.bytesRead - b0));
  if (!parsed) return;
  static bool hadFix = false;
  static uint32_t lastClock = 0, lastPosSave = 0;
  static double savedLat = 0, savedLon = 0;
  const GpsFix& f = gps.fix();
  if (gps.hasFix() != hadFix) {
    hadFix = gps.hasFix();
    logs.add(LOG_INFO, hadFix ? "gps fix" : "gps fix lost");
    nav.statusChanged();
  }
  if (!gps.hasFix()) return;
  if (ui_settings.gpsSetsClock && f.year >= 2025 && (!lastClock || millis() - lastClock > 3600000UL)) {
    const uint32_t e = epochFrom(f.year, f.month, f.day, f.hour, f.minute, f.second);
    if (!app::timeValid() || labs((long)e - (long)app::now()) > 5) app::setTime(e);
    lastClock = millis();
  }
  if (ui_settings.gpsLivePosition && g_node) {
    sensors.node_lat = f.lat; sensors.node_lon = f.lon;
    NodePrefs& p = g_node->prefs();
    p.node_lat = f.lat; p.node_lon = f.lon;
    // Persist only when it actually moved, and not more than every 10 minutes.
    if ((!lastPosSave || millis() - lastPosSave > 600000UL) &&
        app::distanceKm(savedLat, savedLon, f.lat, f.lon) > 0.05) {
      savedLat = f.lat; savedLon = f.lon; lastPosSave = millis();
      g_node->savePrefsNow();
    }
  }
}

// ---- radio: a "packet ready" interrupt the processor missed ------------------------------
// The radio raises DIO1 when a packet has arrived or a send has finished, and its rising
// edge sets MeshCore's flag. If that edge is missed, DIO1 stays high, no new edge ever
// comes, and the pager hears and sends nothing until a restart (seen 2026-11-18 with ECO
// on: 10 radio wakes in 2.7 hours; the same symptom was reported before ECO). Anything
// that leaves DIO1 high with no flag for half a second gets the flag set by hand, so
// MeshCore reads the radio and starts listening again. Each one is logged.
bool inwRadioFlagPending();   // MeshCore's RadioLibWrappers.cpp, via tools/patch_meshcore.py
void inwRadioKick();
static void radioIrqWatch() {
  static uint32_t highSince = 0;
  if (!s_radioOk || digitalRead(PIN_LORA_DIO1) != HIGH || inwRadioFlagPending()) { highSince = 0; return; }
  if (!highSince) { highSince = millis() | 1; return; }
  if (sinceNoted(millis(), highSince) < 500) return;
  highSince = 0;
  inwRadioKick();
  s_radioKicks++;
  logs.add(LOG_WARN, "radio: missed irq picked up #%u", s_radioKicks);   // log lines hold 44 characters
}

// Nothing heard for hours (quietspell.h): a line for the log, nothing else.
static void radioQuiet() {
  static QuietSpell spell;
  static uint32_t at = 0;
  if (!s_radioOk || millis() - at < 10000) return;
  at = millis();
  const QuietSpell::What w = spell.step(at, radio_driver.getPacketsRecv() + radio_driver.getPacketsRecvErrors());
  if (w == QuietSpell::HEARD) logs.add(LOG_INFO, "radio: heard again after %lu h", (unsigned long)spell.hours());
  if (w != QuietSpell::QUIET) return;
  char s[32];
  radioChipShort(s, sizeof(s));
  logs.add(LOG_INFO, "3 h quiet nf%d %s", radio_driver.getNoiseFloor(), s);      // log lines hold 44 characters
}

// The chips on the I2C bus that went silent or have started over. Each looks for itself where
// it is used (keyboard.h, battery.h, rtc.h, es8311_codec.h, motion.cpp); here is what one of them
// can't do alone: the keyboard's reset line, and the expander, which has every rail behind it.
static void chipWatch() {
  static bool kb = true, kbReset = false, silent = false;
  static uint32_t at = 0, slowAt = 0, kbAt = 0, backAt = 0;
  static uint8_t kbTries = 0;
  const uint32_t now = millis();
  if (keyboard.ok() != kb) {
    kb = keyboard.ok(); kbAt = now; kbTries = 0;
    logs.add(LOG_WARN, kb ? "keyboard answers again" : "keyboard doesn't answer");
  }
  if (kbReset) {
    if (now - kbAt >= 5) { expander.digitalWrite(EXP_KB_RST, HIGH); kbReset = false; }
  } else if (!kb && now - kbAt >= (kbTries ? 60000UL : 3000UL)) {
    expander.digitalWrite(EXP_KB_RST, LOW);
    kbReset = true; kbAt = now; kbTries = 1;
  }
  // The rails are back since a moment: what hung on them starts from the beginning.
  if (backAt && sinceNoted(now, backAt) >= 100) {
    backAt = 0;
    haptic.begin(Wire);
    if (s_gpsRail) gps.begin();
    if (s_radioOk) radioSetupAgain("its power was gone");
  }
  if (now - at < 5000) return;
  at = now;
  if (!expander.ok()) {
    if (expander.begin(Wire)) {            // not there at the start: the rails, as setup() does it
      logs.add(LOG_WARN, "power chip answers again");
      bringup::powerAllRails(expander);
      nfcPower(true);
      expander.enableRail(EXP_LORA_EN, 0);
      expander.digitalWrite(EXP_AMP_EN, jingle.playing() ? HIGH : LOW);
      if (!s_gpsRail) expander.digitalWrite(EXP_GPS_EN, LOW);
      backAt = now | 1;
    }
  } else {
    const IoExpander::Check c = expander.check();
    if (c == IoExpander::STARTED_OVER) { logs.add(LOG_WARN, "power chip had started over, set again"); backAt = now | 1; }
    if ((c == IoExpander::SILENT) != silent) {
      silent = !silent;
      logs.add(LOG_WARN, silent ? "power chip doesn't answer" : "power chip answers again");
    }
  }
  if (now - slowAt < 30000) return;
  slowAt = now;
  haptic.look();
  if (!codec.ok() && !jingle.playing()) codec.begin(Wire);
}

// ---- radio: the chip in standby while MeshCore thinks it is listening ----------------------
// 2026-11-19: deaf with DIO1 low, no flag pending, rail on, on USB all night (so ECO never
// slept): the SX1262 had dropped to standby and MeshCore never started receive again.
// radioDeafWatch() below spots that and hands it back; what the chip said is logged.
extern RADIO_CLASS radio;     // variants/inw_pager/target.cpp
static void radioChipState(char* out, size_t n) {
  const unsigned dio1 = digitalRead(PIN_LORA_DIO1), busy = digitalRead(PIN_LORA_BUSY);
  if (strcmp(radio_chip, "SX1262")) {
    snprintf(out, n, "%s dio1=%u busy=%u rx=%d recv=%lu", radio_chip, dio1, busy,
             radio_driver.isInRecvMode() ? 1 : 0, (unsigned long)radio_driver.getPacketsRecv());
    return;
  }
  // RadioLib's getStatus() asks for zero bytes and always returns 0; read the status
  // byte the chip sends after the GetStatus opcode instead.
  uint8_t st = 0;
  radio.getMod()->SPIreadStream(RADIOLIB_SX126X_CMD_GET_STATUS, &st, 1);   // bits 6:4 mode (2/3 standby, 4 fs, 5 rx, 6 tx), 3:1 last command
  snprintf(out, n, "mode=%u cmd=%u modem=%u irq=%04lX err=%04X dio1=%u busy=%u rx=%d recv=%lu rxerr=%lu sent=%lu",
           (st >> 4) & 7, (st >> 1) & 7, radio.getPacketType(), (unsigned long)radio.getIrqFlags(),
           radio.getDeviceErrors(), dio1, busy, radio_driver.isInRecvMode() ? 1 : 0,
           (unsigned long)radio_driver.getPacketsRecv(), (unsigned long)radio_driver.getPacketsRecvErrors(),
           (unsigned long)radio_driver.getPacketsSent());
}
// The same in a few characters, for the on-device log: mode, irq flags, device errors,
// received / receive errors.
static void radioChipShort(char* out, size_t n) {
  if (strcmp(radio_chip, "SX1262")) { snprintf(out, n, "r%lu", (unsigned long)radio_driver.getPacketsRecv()); return; }
  uint8_t st = 0;
  radio.getMod()->SPIreadStream(RADIOLIB_SX126X_CMD_GET_STATUS, &st, 1);
  snprintf(out, n, "m%u p%u i%lX e%X r%lu x%lu", (st >> 4) & 7, radio.getPacketType(),
           (unsigned long)radio.getIrqFlags(), radio.getDeviceErrors(),
           (unsigned long)radio_driver.getPacketsRecv(), (unsigned long)radio_driver.getPacketsRecvErrors());
}

// The LoRa sync word the chip holds (MeshCore's private one reads 1424).
static uint16_t radioSyncWord() {
  if (strcmp(radio_chip, "SX1262")) return 0;
  uint8_t b[2] = {0, 0};
  radio.readRegister(RADIOLIB_SX126X_REG_LORA_SYNC_WORD_MSB, b, 2);
  return (uint16_t)(b[0] << 8 | b[1]);
}
static uint16_t s_syncExpect = 0;   // what it held once it was listening properly (learned)

// The radio from scratch, as at boot: a hardware reset and MeshCore's own set-up
// (std_init), MeshCore's radio start (interrupt, preamble, idle), then the saved
// frequency, bandwidth, SF, CR, power and gain. MeshCore starts receive on its next pass.
static void radioSetupAgain(const char* why) {
  static uint32_t loggedAt = 0;
  char was[48], st[160];
  radioChipShort(was, sizeof(was));
  radioChipState(st, sizeof(st));
  Serial.printf("[radio] setting the radio up again (%s): was %s sync=%04X meshcore_state=%u\n", why, st,
                (unsigned)radioSyncWord(), (unsigned)inwRadioState());
  const bool ok = radio.std_init(&inw_spi);
  radio_driver.begin();
  if (g_node) g_node->applyRadio();
  s_radioSetups++;
  snprintf(s_radioSetupWhy, sizeof(s_radioSetupWhy), "%s", why);
  s_syncExpect = 0;
  radioChipState(st, sizeof(st));
  Serial.printf("[radio] %s: now %s sync=%04X\n", ok ? "set up again" : "SET-UP FAILED", st, (unsigned)radioSyncWord());
  // The first few, then at most one pair of lines every 10 minutes (log lines hold 44 characters).
  if (s_radioSetups <= 5 || !loggedAt || millis() - loggedAt > 600000UL) {
    loggedAt = millis() | 1;
    logs.add(ok ? LOG_WARN : LOG_ERROR, "radio set up again #%u: %s", (unsigned)s_radioSetups, why);
    logs.add(LOG_WARN, "radio was %s", was);
  }
}

// ---- radio: the chip not doing what MeshCore thinks it is doing ----------------------------
// Every 2 s, from what the chip itself says (never from what MeshCore believes):
//  - MeshCore idle for 8 s. It starts receive on every loop pass, so idle that lasts means
//    the chip keeps refusing. Caught 2026-11-19: chip in standby with packet type 16 (not
//    LoRa), every startReceive failing, deaf and silent for over an hour. 8 s is MeshCore's
//    own "radio stuck" rule (Dispatcher ERR_EVENT_STARTRX_TIMEOUT), which only sets a flag.
//  - "Listening" but the chip no longer set for LoRa, or its sync word changed: deaf to
//    the mesh with receive still on. Twice running.
//  Each of those: the radio is set up again from scratch (radioSetupAgain), at most every 20 s.
//  - "Listening" with the chip in standby, settings intact (caught 2026-11-19 too: mode 2,
//    irq RxDone+Timeout): MeshCore is told it is idle and starts receive again.
static void radioDeafWatch() {
  if (!s_radioOk || !g_node || strcmp(radio_chip, "SX1262")) return;
  const uint32_t now = millis();
  static uint32_t checkAt = 0, idleSince = 0, setupAt = 0, rxKickLoggedAt = 0;
  static uint8_t standbyReads = 0, wrongReads = 0;
  if (now - checkAt < 2000) return;
  checkAt = now;
  const unsigned char ms = inwRadioState();     // 0 idle, 1 listening, 3 sending; +16 flag pending
  const char* setup = nullptr;

  if (ms == 0) {
    if (!idleSince) idleSince = now | 1;
    else if (now - idleSince >= 8000) setup = "not listening 8 s";
  } else idleSince = 0;

  if (ms == 1) {
    uint8_t s = 0;
    radio.getMod()->SPIreadStream(RADIOLIB_SX126X_CMD_GET_STATUS, &s, 1);
    const uint8_t mode = (s >> 4) & 7;           // 2/3 standby, 4 fs, 5 rx, 6 tx
    const uint8_t type = radio.getPacketType();
    const uint16_t sync = radioSyncWord();
    const bool notLora = type != RADIOLIB_SX126X_PACKET_TYPE_LORA;
    const bool syncMoved = s_syncExpect && sync != s_syncExpect;
    wrongReads = (notLora || syncMoved) ? wrongReads + 1 : 0;
    standbyReads = (mode == 2 || mode == 3) ? standbyReads + 1 : 0;
    if (!notLora && !s_syncExpect && mode == 5) s_syncExpect = sync;
    if (wrongReads >= 2) setup = notLora ? "not set for LoRa" : "sync word changed";
    else if (standbyReads >= 2) {
      standbyReads = 0;
      s_radioRxKicks++;
      if (!rxKickLoggedAt || now - rxKickLoggedAt > 60000) {   // at most one line a minute
        rxKickLoggedAt = now | 1;
        char t[160];
        radioChipShort(t, sizeof(t));
        logs.add(LOG_WARN, "radio stby->rx #%u %s", s_radioRxKicks, t);
        radioChipState(t, sizeof(t));
        Serial.printf("[radio] standby while listening: %s\n", t);
      }
      inwRadioSetIdle();              // MeshCore's next pass starts receive again
    }
  } else { standbyReads = 0; wrongReads = 0; }

  if (setup && (!setupAt || now - setupAt >= 20000)) {
    setupAt = now | 1;
    idleSince = 0; wrongReads = 0; standbyReads = 0;
    radioSetupAgain(setup);
  }
  // (A "nothing heard for 10 minutes -> set the radio up again" rule was here for a day:
  // next to a noisy PC it fired 734 times in 7.6 hours and helped nothing. Removed. The
  // checks above act only on what the chip reports, never on silence.)
}

static uint32_t s_bootAdvert = 8000, s_lastAdvert = 0;
static void autoAdvertTick() {
  if (!g_node) return;
  if (s_bootAdvert && millis() > s_bootAdvert) { s_bootAdvert = 0; g_node->advertZeroHop(); s_lastAdvert = millis(); }
  if (ui_settings.autoAdvertHours && millis() - s_lastAdvert > ui_settings.autoAdvertHours * 3600000UL) {
    s_lastAdvert = millis();
    g_node->advertFlood();
    logs.add(LOG_INFO, "auto flood advert");
  }
}

void loop() {
  bootguard::tick();
  power::sleepDiagnosticPhase(power::SleepReason::Input, dimmer.asleep());
  // Anything that holds the loop long enough to feel like a freeze gets logged
  // with where the time went.
  const uint32_t tLoop = millis();
  uint32_t lapAt = tLoop;
  uint16_t laps[8] = {};
  auto lap = [&](uint8_t i) {
    const uint32_t now = millis(); laps[i] = now - lapAt; lapAt = now;
    power::sleepDiagnosticPhase(static_cast<power::SleepReason>(i + 1), dimmer.asleep());
  };
  int8_t detents = rotary.takeDetents();          // not const: a space-held turn moves the cursor instead
  const bool press = rotary.takePress();
  // A press on a view with something behind a long one waits for the release to be told apart.
  static WheelPress s_wheelPress;
  if (s_wheelPress.waiting()) detents = 0;
  switch (s_wheelPress.tick(rotary.pressed(), dimmer.asleep())) {
    case WheelPress::PRESS: nav.press(); break;
    case WheelPress::HOLD:  haptic.tick(); nav.top()->hold(); break;
    default: break;
  }
  bool backspace = false, anyKey = false;
  char chars[24];                 // as many as the keyboard queue holds
  uint8_t nchars = 0;
  KeyEvent ev;
  // Space held while the wheel turns moves the text cursor (chats.cpp), like a phone's
  // space-bar trackpad. The press already typed a space: the first move takes it back.
  static bool spaceHeld = false, spaceMoved = false;
  while (nextKey(ev)) {
    if (ev.index == KEY_IDX_SPACE) { spaceHeld = ev.pressed; if (ev.pressed) spaceMoved = false; }
    if (!ev.pressed) continue;
    anyKey = true;
    if (ev.index == KEY_IDX_BACKSPACE) { backspace = true; if (nchars < sizeof(chars)) chars[nchars++] = '\b'; }   // in its place among the letters
    else if (ev.ch && nchars < sizeof(chars)) chars[nchars++] = ev.ch;
  }
  // The side (middle) button, like a phone's: a tap sleeps or wakes the screen,
  // a 2.5 s hold asks to power off, five fast taps arm an SOS. Screen-off happens
  // on RELEASE of a tap, so holding never blanks the screen under the prompt.
  // (The right-hand PWR button is wired to the charger and can't be read.)
  static bool btnWas = false;
  const bool btn = digitalRead(PIN_BUTTON) == LOW;
  const bool btnDown = btn && !btnWas, btnUp = !btn && btnWas;
  btnWas = btn;
  static uint32_t btnDownAt = 0;
  static bool btnNoTap = false, btnHeld = false;
  bool btnPress = false;                      // screen off: wake on the press itself
  bool btnTap = false;                        // screen on: sleep on a short release
  if (btnDown) {
    btnDownAt = millis() | 1;
    btnNoTap = btnHeld = false;
    View* before = nav.top();
    field::sosNoteButton();
    if (nav.top() != before) { btnNoTap = btnHeld = true; dimmer.note(); nav.invalidate(); }   // SOS armed
    else if (dimmer.asleep()) { btnPress = true; btnNoTap = true; }   // its release mustn't sleep again
  }
  // Signed: btnDownAt is millis()|1, so on an even millisecond it is 1 ahead of
  // millis() and an unsigned difference wraps to ~4e9 - which fired the prompt
  // on a plain tap about half the time.
  if (btn && btnDownAt && !btnHeld && (int32_t)(millis() - btnDownAt) >= 2500) {
    btnHeld = btnNoTap = true;
    app::powerOffPrompt();
  }
  if (btnUp && btnDownAt) {
    if (!btnNoTap) btnTap = true;
    btnDownAt = 0;
  }

  // Any input means someone is there (the man-down alarm's clock), even keys
  // pressed with the screen off.
  if (detents || press || anyKey || btnDown) motion::noteActivity();
  // Consume old raises even on the first dark loop, before motion::tick()
  // observes the screen transition. Saving must never wake from a stale gesture.
  const bool raised = motion::takeRaise() &&
    !(dimmer.asleep() && power::lightSleep() && power::cpuSaving());

  if (dimmer.asleep()) {
    // Screen off: only the side button wakes it, or lifting the pager into view.
    // Keys and the wheel get pressed in a pocket, and each stray wake lit the
    // screen and let the next bump unlock it. Their events were read above so they
    // don't pile up; here they are dropped. A raise lands on the lock face, which
    // goes dark again in 10 s if nobody unlocks it.
    if (btnPress || raised) {
      if (raised && !btnPress) Serial.println("[motion] raised into view: screen on");
      if (ui_settings.lockOnSleep) app::lock();
      screenWakeAnimated();
    }
  } else if (detents || press || anyKey || btnTap) {
    // With wheel-only unlock, on the lock screen only a wheel press counts as someone
    // using it, so stray keys can't keep a pocketed screen lit.
    const bool onLock = nav.top() && nav.top()->isLock();
    if (!onLock || !ui_settings.wheelUnlock || press || btnTap) dimmer.note();
    if (btnTap) {
      // Like a phone: a tap of the side button locks and turns the screen off,
      // with the theme's turn-off animation.
      nav.compose();
      fx::screenOff(nav.asShown());
      dimmer.sleepInstant();                     // dark first, so locking doesn't animate unseen
      app::lock();
    } else {
      if (detents && ui_settings.scrollTick) haptic.tick();
      else if ((anyKey || press) && ui_settings.keyHaptics) haptic.tick();
      // Which input, on which screen, took the time (the "in" column of the slow log).
      char before[32];
      strlcpy(before, g_screenTitle, sizeof(before));
      const uint32_t tIn = millis();
      const char* what = detents ? "wheel" : press ? "press" : backspace ? "backspace" : "key";
      if (detents && spaceHeld && nav.top()) {
        // A space pressed in this same pass isn't typed yet: drop it here instead.
        bool pending = false;
        for (uint8_t i = 0; i < nchars; i++)
          if (chars[i] == ' ') { memmove(chars + i, chars + i + 1, nchars - i - 1); nchars--; pending = true; break; }
        if (nav.top()->moveCursor(detents, !spaceMoved && !pending)) { spaceMoved = true; detents = 0; }
        else if (pending) chars[nchars++] = ' ';          // nothing to move: it was just a space
      }
      flow::touched();
      if (detents) { flow::scrolled(-detents * 14); nav.rotate(detents); }
      if (press) {
        if (nav.top() && nav.top()->holds()) s_wheelPress.down(nav.top());
        else nav.press();
      }
      for (uint8_t i = 0; i < nchars; i++) {
        if (chars[i] == '\b') { s_holdErase.pressed(nav.top()); nav.backspace(); continue; }
        View* v = nav.top();
        if (chars[i] == '\n' && v && !v->wantsAllKeys() && !v->isHome() && !v->isLock()) nav.press();
        else nav.key(chars[i]);
      }
      if (millis() - tIn > 120)
        Serial.printf("[W] input slow: %s on '%s' took %lums\n", what, before, (unsigned long)(millis() - tIn));
    }
  }
  // Held, it goes on erasing what is typed.
  if (s_holdErase.tick(!dimmer.asleep() && keyboard.backHeld())) dimmer.note();

  // Held up to be read (motion.h): the screen stays on as if a key were pressed - up
  // to 5 minutes past the last key or raise, a minute on the lock face - so a pocket
  // that happens to look like a hand can't keep it lit. Never after the side button
  // turned it off.
  if (!dimmer.asleep()) {
    const uint32_t held = motion::heldFor();
    const bool onLock = nav.top() && nav.top()->isLock();
    if (held && held < (onLock ? 60000UL : 300000UL)) dimmer.note();
  }

  // Screen went dark: next wake lands on the lock face.
  static bool wasAsleep = false;
  if (dimmer.asleep() && !wasAsleep && ui_settings.lockOnSleep) app::lock();
  if (dimmer.asleep() && !wasAsleep) { spooky::next(); jolly::next(); }   // Halloween: another costume and place each time the screen goes dark
  wasAsleep = dimmer.asleep();

  lap(0);
  gpsTick();
  chipWatch();
  lap(1);
  wifi::tick();
  crashnote::watch();
  { static bool w = false; if (wifi::connected() != w) { w = wifi::connected(); nav.statusChanged(); } }
  {
    static int8_t lv = 0;
    static uint32_t heard = 0;
    if (g_node && g_node->heardAt != heard) { heard = g_node->heardAt; if (!dimmer.asleep()) flow::heard(); }
    if (s_sigAsked && g_node && g_node->heardAt && (int32_t)(g_node->heardAt - s_sigAsked) > 0) { s_sigAsked = 0; s_sigRise = millis() | 1; }
    if (s_sigAsked && (int32_t)(millis() - s_sigAsked) >= 3000) { s_sigAsked = 0; nav.statusChanged(); }
    if (app::signalBars() && app::signalLevel() != lv) {
      if (app::signalLevel() > lv && !s_sigRise) s_sigRise = millis() | 1;
      lv = app::signalLevel();
      nav.statusChanged();
    }
    if (s_sigRise && (int32_t)(millis() - s_sigRise) >= 600) { s_sigRise = 0; nav.statusChanged(); }
  }
  {
    static uint32_t asked = 0;
    const uint32_t every = app::signalCheckMins() * 60000UL;
    if (every && app::signalBars() && g_node && app::radioOk() && !dimmer.asleep() && !power::saver() &&
        (!asked || sinceNoted(millis(), asked) > every) && (!g_node->heardAt || sinceNoted(millis(), g_node->heardAt) > every)) {
      if (g_node->signalCheck()) s_sigAsked = millis() | 1;
      asked = millis() | 1;
    }
  }
  lap(2);
  const uint32_t batteryInterval = batteryIntervalMs(
    power::lightSleep() && power::cpuSaving(), dimmer.asleep());
  const bool batteryUpdated = battery.tick(millis(), batteryInterval);
  {   // RTC checkpoint shares the battery reading; flash still every 30 min.
    if (batteryUpdated) battSave(false);
    if (millis() - s_battFlashAt > 30UL * 60UL * 1000UL) { s_battFlashAt = millis(); battSave(true); }
  }
  if (s_hizUntil && (int32_t)(millis() - s_hizUntil) > 0) { s_hizUntil = 0; battery.setHiZ(false); Serial.println("[batt] charger input back on"); }
  power::tick(batteryUpdated);
  ota::tick();
  report::tick();
  ext::tick();
  motion::tick(dimmer.asleep());
  radioIrqWatch();
  radioDeafWatch();
  radioQuiet();
  nodeLoop();
  lap(3);
  nav.tick();
  lap(4);
  // Something woke the screen (a message, say): the panel wakes before it is drawn
  // on or lit.
  if (!dimmer.asleep()) panelWake();
  if (!dimmer.asleep()) nav.draw();         // nothing plays in the dark: a banner or an effect either
  if (!dimmer.asleep() && nav.top() && !nav.top()->isLock()) animateBatteryIcon(nav.display(), theme);
  if (!dimmer.asleep() && nav.top() && !nav.top()->isLock() && !nav.overlayActive()) animateSignalIcon(nav.display(), theme);
  lap(5);
  if (!dimmer.asleep()) panelWake();       // before the light can come up
  dimmer.tick();
  blPinGuard();
  jingle.tick();
  gsnd::tick();
  if (const uint8_t f = jingle.takeFailure())
    logs.add(LOG_WARN, "sound failed: %s, internal RAM %u kB free, largest %u kB",
             f == 1 ? "no task" : f == 2 ? "no I2S" : "speaker in use",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));

  // The panel follows the backlight: once it has been dark a moment it also gets
  // its sleep command, which saves more than the backlight alone.
  {
    static uint32_t darkSince = 0;
    if (dimmer.asleep()) {
      s_lastDarkAt = millis();
      if (!darkSince) darkSince = millis() | 1;
      if (!s_panelOff && sinceNoted(millis(), darkSince) > panelStaysMs()) panelSleep();
    } else {
      darkSince = 0;
      panelWake();
    }
  }
  // Woken onto the lock screen and left alone (a message, a bump of the button):
  // back to sleep in 10 s instead of waiting out the dim and sleep timers.
  if (!dimmer.asleep() && nav.top() && nav.top()->isLock() && dimmer.idleFor() > 10000UL) dimmer.sleepNow();
  gpsSchedule();

  // Each dim goes in the log with how long nothing had been touched and where, so a
  // "dims while I'm using it" report shows what it took for idleness.
  {
    static bool wasDim = false;
    if (dimmer.dimmed() && !wasDim)
      logs.add(LOG_INFO, "screen dimmed: %lus idle on '%s' (dim after %us%s)", (unsigned long)(dimmer.idleFor() / 1000),
               g_screenTitle, power::saver() ? (unsigned)min<uint16_t>(ui_settings.dimSecs, 10) : (unsigned)ui_settings.dimSecs,
               power::saver() ? ", battery saver" : "");
    wasDim = dimmer.dimmed();
  }
  // Keyboard light follows the screen (or flashes for a message).
  {
    static uint8_t prev = 1;
    uint8_t kb = dimmer.asleep() || power::saver() ? 0 : dimmer.dimmed() ? ui_settings.kbBacklight / 6 : ui_settings.kbBacklight;
    if (s_kbFlashUntil) { if ((int32_t)(millis() - s_kbFlashUntil) < 0) kb = 255; else s_kbFlashUntil = 0; }
    if (kb != prev) { keyboard.setBacklight(kb); prev = kb; }
  }

  // Phone link changes show in the status bar.
  static bool bleWas = false;
  if (bleConnected() != bleWas) { bleWas = bleConnected(); nav.statusChanged(); if (bleWas) nav.toast("phone connected"); }

  // Settings go to flash a few seconds after the last change, and in a moment without a key or
  // a turn of the wheel: writing them stops both cores for as long as the flash takes. Someone
  // who never lets go waits for it after a few more.
  const bool quiet = dimmer.asleep() || dimmer.idleFor() > 600;
  if (s_prefsDirtyAt && sinceNoted(millis(), s_prefsDirtyAt) > (quiet ? 3000u : 7000u)) { s_prefsDirtyAt = 0; if (g_node) g_node->savePrefsNow(); }
  // No contacts flush here on purpose. MeshCore already writes them lazily, five
  // seconds after anything changes them (LAZY_CONTACTS_WRITE_DELAY in MyMesh; minutes, as
  // tools/patch_meshcore.py has it),
  // so a timer of ours only added a second full-file write on top of that - and
  // hasPendingWork() is also true for queued outbound packets, so it fired far
  // more often than intended. Each write is the whole table, about a second at
  // 1000+ contacts, with the screen frozen for it.
  if (s_uiDirtyAt && sinceNoted(millis(), s_uiDirtyAt) > (quiet ? 2000u : 6000u)) { s_uiDirtyAt = 0; ui_settings.save(); }
  if (g_shotAt && (int32_t)(millis() - g_shotAt) >= 0) { g_shotAt = 0; takeScreenshot(); }
#if INW_DEV
  // USB "regions scan": each answer prints as it comes (onNodeEvent), the tally at the end.
  if (s_usbScan.running() && s_usbScan.tick() && s_usbScan.done()) {
    Serial.printf("[regions] done: %d answered, %d pass flood, %d silent, %d added to contacts\n",
                  s_usbScan.answered, s_usbScan.wholeMesh, s_usbScan.silent, s_usbScan.added);
    for (int i = 0; i < s_usbScan.count(); i++)
      Serial.printf("[regions]   %-20s %d\n", s_usbScan.name(i), s_usbScan.servedBy(i));
  }
#endif
  usbCommands();

  lap(6);
  autoAdvertTick(); sdBackupTick(); inwStoreTick(); keepEssentialsIfDue(); field::tick();
  // Background flash writes wait for the screen to be off: they freeze PSRAM, where
  // the screen is drawn, so a write while it's lit is dropped frames (the choppy
  // animations). And off for 15 s, not just off: even a 276-byte file takes ~2.5 s
  // on this SPIFFS, so a write that began the moment the side button darkened the
  // screen was still running when it was tapped back on a second later, and the
  // wake stalled 1.3 s. A timeout-sleep has already been idle far longer than that.
  inwSetUserBusy(!dimmer.asleep() || dimmer.idleFor() < 15000);
  // What can't wait for that is written with the screen lit after a minute (messages) or three:
  // the store then rests as it goes, and a big file stands still while a game or a movement has
  // the screen, 20 s at most (store_writer.h).
  inwSetScreenOn(!dimmer.asleep());
  inwSetMoving(!dimmer.asleep() && ((nav.top() && nav.top()->isGame()) || (nav.drewAt && sinceNoted(millis(), nav.drewAt) < 1500)));
  archive::tick(dimmer.asleep());      // messages leaving history go to the SD card in the dark
  history.tidyTick(dimmer.asleep());
  lap(7);
  // An animation of the whole screen is meant to take its time: left in, waking and unlocking
  // took the one line a minute and what was really slow went unseen.
  static uint32_t playedBefore = 0;
  const uint32_t played = fx::played() - playedBefore;
  playedBefore += played;
  const uint32_t took = millis() - tLoop, total = took > played ? took - played : 0;      // the start's own animation was before this pass
  if (total > 150) {
    // At most one a minute: a slow screen (the lock scene, ~700 ms a frame) wrote one
    // every pass and pushed every other line out of the log (2026-11-19: 48 of 48).
    static uint32_t slowLoggedAt = 0;
    if (!slowLoggedAt || millis() - slowLoggedAt > 60000) {
      slowLoggedAt = millis() | 1;
      // Only the parts that count: with all eight the line was too long and lost its end.
      static const char* const PART[8] = { "in", "gps", "wf", "msh", "tk", "drw", "x", "bk" };
      char l[48];
      int n = snprintf(l, sizeof(l), "slow %lu:", (unsigned long)total);
      for (int i = 0; i < 8; i++)
        if (laps[i] >= 20 && n < (int)sizeof(l)) n += snprintf(l + n, sizeof(l) - n, " %s%u", PART[i], (unsigned)laps[i]);
      if (played && n < (int)sizeof(l)) snprintf(l + n, sizeof(l) - n, " fx%lu", (unsigned long)played);
      logs.add(LOG_WARN, "%s", l);
    }
    extern char g_screenTitle[32];
    if (laps[5] > 150) Serial.printf("[W] draw slow: %ums on '%s'%s\n", laps[5], g_screenTitle, dimmer.asleep() ? " (screen off)" : "");
  }
  // Screen off and nothing playing: poll gently. It used to spin every 2 ms with
  // the screen dark. The radio holds a received packet until it's read, so 30 ms
  // loses nothing and the CPU idles in between. A connected phone keeps the fast
  // pace so syncing stays quick.
  // Screen state is the only CPU policy input. Notifications, sound and radio
  // work all stay at 80 MHz while the screen is off, when saving is enabled.
  power::updateCpu(dimmer.asleep());
  // Keep the original screen-wake policy above: no keyboard/wheel wake here.
  // Motion only blocks sleep during sampling bursts or its explicit fallback.
  const bool peripheralSaving = power::lightSleep() && power::cpuSaving() && dimmer.asleep();
  haptic.idlePower(peripheralSaving);
  const uint32_t now = millis();
  SleepDeadline deadline(now);
  deadline.limit(battery.sleepBudgetMs(now, batteryIntervalMs(
    power::lightSleep() && power::cpuSaving(), dimmer.asleep())));
  deadline.limit(ext::sleepBudgetMs(now));
  deadline.after(s_battFlashAt, 30UL * 60UL * 1000UL + 1);
  if (g_node) deadline.limit(g_node->sleepBudgetMs(now));
  if (s_bootAdvert) deadline.at(s_bootAdvert + 1);
  if (ui_settings.autoAdvertHours)
    deadline.after(s_lastAdvert, ui_settings.autoAdvertHours * 3600000UL + 1);
  if (ui_settings.gpsOn && !power::saver() && !s_gpsRail)
    deadline.limit(1800000UL - now % 1800000UL); // next GPS window
  if (s_hizUntil) deadline.at(s_hizUntil + 1);
  if (g_shotAt) deadline.at(g_shotAt);
  using SleepReason = power::SleepReason;
  const SleepReason foregroundReason = !s_panelOff ? SleepReason::Panel :
    backlight.fading() ? SleepReason::Fade : nav.overlayActive() ? SleepReason::Overlay :
    s_kbFlashUntil ? SleepReason::KeyboardEffect : s_prefsDirtyAt ? SleepReason::PrefsSave :
    s_uiDirtyAt ? SleepReason::UiSave : field::wantsGps() ? SleepReason::Field : SleepReason::Background;
  const bool foreground = !s_panelOff || backlight.fading() || nav.overlayActive() ||
    s_kbFlashUntil || s_prefsDirtyAt || s_uiDirtyAt || field::wantsGps();
  power::sleepDiagnosticContext(foregroundReason);
  const uint8_t meshBlock = g_node ? g_node->radioSleepBlock() : 0;
  const bool radioReceiving = s_radioOk && radio_driver.isInRecvMode();   // no radio found: the driver was never built
  power::sleepDiagnosticMeshContext(meshBlock == 1 ? SleepReason::MeshPoolInvalid :
    meshBlock == 2 ? SleepReason::MeshTxQueue : meshBlock == 3 ? SleepReason::MeshAllocated :
    SleepReason::RadioNotRx);
  power::SleepInputs idle{dimmer.asleep(), jingle.playing() || gsnd::busy(), battery.pluggedIn(),
    bleEnabled(), wifi::enabled() || wifi::switching(), s_gpsRail,
    g_node && (meshBlock != 0 || !radioReceiving), s_radioOk,
    motion::needsFastPolling(), foreground, app::nfcActive(), motion::irqWatch(), now + deadline.ms()};
  const bool candidate = power::lightSleep() && power::cpuSaving() && idle.screenOff &&
    !idle.audio && !idle.bluetooth && !idle.wifi && !idle.gps && idle.radioReady &&
    !idle.meshBusy && !idle.motion && !idle.background && !idle.nfc && deadline.ms() >= 2 && now >= 120000;
  bool storeHeld = false;
  if (candidate) {
    idle.usb = battery.pollVbus() || (bool)Serial;
    if (!idle.usb) {
      idle.bluetooth = !blePrepareLightSleep();
      if (!idle.bluetooth) {
        storeHeld = inwStoreBeginSleep(); idle.background = !storeHeld;
        if (!storeHeld) power::sleepDiagnosticContext(SleepReason::StoreQueue);
      }
    }
  }
  const bool slept = power::idleLightSleep(idle);
  if (storeHeld) inwStoreEndSleep();
  if (!slept) delay(dimmer.asleep() && !jingle.playing() && !gsnd::busy() && !bleConnected() ? 30 : 2);
}
