// Victron WiFi Bridge
// Listens to Victron BLE Instant Readout, decrypts it and sends the values over WiFi to
// the driver "victron-wifi" on a Cerbo GX, which shows every device in the device list.
//
// UDP protocol (JSON, port 18550):
//   bridge -> Cerbo  {"v":1,"t":"hello",...}  every 5 s, broadcast until the Cerbo answers
//   Cerbo -> bridge  {"v":1,"t":"ack","dev":{"<mac>":{"s":"ok","p":"SmartShunt..."}}}
//   bridge -> Cerbo  {"v":1,"t":"dev","mac":..,"role":"battery","d":{"/Soc":87.6,...}}
// A device is only sent when it has just been heard: silence means "no data".
#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <driver/gpio.h>

#include <mutex>
#include <vector>

#include "key_match.h"
#include "mbedtls/aes.h"
#if defined(N2K_ESP32_REG)
#include "n2k_esp32/NMEA2000_esp32x.h"  // the calibrator's register driver (classic ESP32)
using N2kBus = tNMEA2000_esp32;
#else
#include "NMEA2000_twai.h"
using N2kBus = tNMEA2000_twai;
#endif
#include "fw_version.h"
#include "net_update.h"
#include "n2k_map.h"
#include "victron_ble.h"
#include "web_ui.h"

#define HOSTNAME "victronbridge"
#define AP_SSID "Victron-Bridge"
#define AP_PASS "victron123"
#define UDP_PORT 18550
#define VICTRON_COMPANY_ID 0x02E1

constexpr uint32_t SEND_INTERVAL_MS = 1000;    // at most this often per device
constexpr uint32_t HELLO_INTERVAL_MS = 5000;
constexpr uint32_t CERBO_LOST_MS = 20000;
constexpr uint32_t AP_AFTER_MS = 45000;        // no WiFi this long -> open our own network
constexpr uint32_t STA_RETRY_MS = 60000;
constexpr size_t MAX_DEVICES = 16;
constexpr size_t MAX_SEEN = 32;

// ---------------------------------------------------------------- state ----

struct Device {  // configured by the user
  uint64_t mac = 0;
  uint8_t key[16] = {};
  String name;
  bool psu = false;  // Orion XS in power supply mode
  uint8_t instance = 0;  // on NMEA 2000
  uint32_t lastN2k = 0;
  uint8_t pgns = 0;  // bit i: its values give n2k::PGNS[i]
  // runtime
  uint32_t lastSent = 0;
  uint32_t lastOk = 0;
  bool wrongKey = false;
  String cerbo;    // state reported by the Cerbo
  String product;  // product name reported by the Cerbo
  std::string values = "{}";
  const char* role = "";
};

struct Seen {  // every Victron product in range
  uint64_t mac = 0;
  uint8_t raw[40];
  uint8_t len = 0;
  int8_t rssi = 0;
  char name[33] = "";
  uint32_t last = 0;
  uint32_t lastReadout = 0;  // 0: never sent an instant readout
  uint8_t recordType = 0;
  uint16_t pid = 0;
  bool fresh = false;
  vble::Samples samples;  // to check a key against
  uint32_t sampledAt = 0;
};

static std::vector<Device> devices;
static Seen seen[MAX_SEEN];
static std::mutex seenMutex;  // the BLE callback runs in the NimBLE task

static Preferences prefs;
static WebServer server(80);
static DNSServer dns;
static WiFiUDP udp;

static String wifiSsid, wifiPass, cerboManual;
static IPAddress cerboIp;
static bool cerboKnown = false;
static uint32_t lastAck = 0, lastHello = 0;
static String driverVersion, venusVersion;
static bool apOn = false, mdnsOn = false, udpOn = false;
static uint32_t staLostAt = 0, staRetryAt = 0, staUpAt = 0, restartAt = 0;
static String gwId;

// NMEA 2000 is off until it is switched on from the web page: it needs a CAN board
static bool n2kOn = false;
static N2kBus n2kBus((gpio_num_t)CAN_TX, (gpio_num_t)CAN_RX);
static uint32_t n2kSent = 0, n2kHeardAt = 0;
// Who the bridge hears on NMEA 2000 (diagnostics): source address, messages, last PGN
struct HeardNode { uint8_t src; uint32_t count, lastPgn, last; };
static HeardNode heardNodes[24];
static uint32_t ownAddrHeard = 0;  // messages from another node using our address
static uint32_t n2kCount[n2k::PGN_COUNT] = {}, n2kLast[n2k::PGN_COUNT] = {};  // per message
// Raymarine Axiom lists batteries by instance from 0 (Battery 1, 2, ...); one at 10 does not
// show. Where engine gateways already use 0 and 1, the instance is changed on the page.
constexpr uint8_t FIRST_INSTANCE = 0;
constexpr uint32_t N2K_INTERVAL_MS = 1400;   // the standard says 1.5 s

// --------------------------------------------------------------- helpers ----

static String macText(uint64_t m, bool colons) {
  char b[18];
  uint8_t x[6];
  for (int i = 0; i < 6; i++) x[i] = m >> (40 - 8 * i);
  snprintf(b, sizeof(b), colons ? "%02X:%02X:%02X:%02X:%02X:%02X" : "%02x%02x%02x%02x%02x%02x", x[0],
           x[1], x[2], x[3], x[4], x[5]);
  return b;
}

// The BOOT button, free after the start. Pressed 5 times quickly: factory reset.
#if CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C6
constexpr int BOOT_BUTTON = 9;
#else
constexpr int BOOT_BUTTON = 0;
#endif

// May this pin drive (or read) the CAN board? Flash, PSRAM and USB pins would stop the chip or
// its serial port, at every start, since the choice is kept.
static bool usablePin(int p, bool output) {
  if (p < 0 || p == BOOT_BUTTON || !GPIO_IS_VALID_GPIO(p) || (output && !GPIO_IS_VALID_OUTPUT_GPIO(p))) return false;
#if CONFIG_IDF_TARGET_ESP32
  if (p >= 6 && p <= 11) return false;  // SPI flash
  if (p == 1 || p == 3) return false;   // the serial port to the computer
#elif CONFIG_IDF_TARGET_ESP32C3
  if (p >= 11 && p <= 17) return false;  // SPI flash
  if (p == 18 || p == 19) return false;  // USB
#elif CONFIG_IDF_TARGET_ESP32S3
  if (p >= 26 && p <= 37) return false;  // SPI flash and PSRAM
  if (p == 19 || p == 20) return false;  // USB
#endif
  return true;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  c |= 0x20;
  return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// Reads exactly n bytes of hex; ignores the separators people paste along.
static bool parseHex(const String& s, uint8_t* out, size_t n) {
  size_t nibbles = 0;
  for (char c : s) {
    if (c == ':' || c == '-' || isspace((unsigned char)c)) continue;
    int v = hexVal(c);
    if (v < 0 || nibbles >= 2 * n) return false;
    if (nibbles & 1) out[nibbles / 2] |= v;
    else out[nibbles / 2] = v << 4;
    nibbles++;
  }
  return nibbles == 2 * n;
}

static bool parseMac(const String& s, uint64_t& mac) {
  uint8_t b[6];
  if (!parseHex(s, b, 6)) return false;
  mac = 0;
  for (uint8_t x : b) mac = mac << 8 | x;
  return mac != 0;
}

static Device* findDevice(uint64_t mac) {
  for (auto& d : devices)
    if (d.mac == mac) return &d;
  return nullptr;
}

static uint8_t freeInstance() {
  for (uint8_t i = FIRST_INSTANCE; i < 250; i++) {
    bool taken = false;
    for (auto& d : devices) taken |= d.instance == i;
    if (!taken) return i;
  }
  return 250;
}

// --------------------------------------------------------------- storage ----

static void saveDevices() {
  JsonDocument doc;
  JsonArray a = doc.to<JsonArray>();
  for (auto& d : devices) {
    JsonObject o = a.add<JsonObject>();
    char k[33];
    for (int i = 0; i < 16; i++) snprintf(k + 2 * i, 3, "%02x", d.key[i]);
    o["m"] = macText(d.mac, false);
    o["k"] = String(k);
    o["n"] = d.name;
    if (d.psu) o["p"] = 1;
    o["i"] = d.instance;
  }
  String s;
  serializeJson(doc, s);
  prefs.putBytes("devices", s.c_str(), s.length());
}

static void loadConfig() {
  prefs.begin("brygga", false);
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  cerboManual = prefs.getString("cerbo", "");
  n2kOn = prefs.getBool("n2k", false);
  size_t n = prefs.getBytesLength("devices");
  if (!n) return;
  std::vector<char> buf(n);
  prefs.getBytes("devices", buf.data(), n);
  JsonDocument doc;
  if (deserializeJson(doc, buf.data(), n)) return;
  for (JsonObject o : doc.as<JsonArray>()) {
    Device d;
    if (!parseMac(o["m"] | "", d.mac) || !parseHex(o["k"] | "", d.key, 16)) continue;
    d.name = o["n"] | "";
    d.psu = (o["p"] | 0) == 1;
    d.instance = o["i"].is<int>() ? o["i"].as<int>() : freeInstance();  // saved by 1.1.0: none yet
    devices.push_back(d);
    if (devices.size() >= MAX_DEVICES) break;
  }
}

// ------------------------------------------------------------- bluetooth ----

static void heard(const NimBLEAdvertisedDevice* dev) {
  // A device may send several manufacturer blocks; find Victron's
  const uint8_t* m = nullptr;
  size_t len = 0;
  std::string data;
  for (uint8_t i = 0; i < dev->getManufacturerDataCount(); i++) {
    data = dev->getManufacturerData(i);
    if (data.size() >= 6 && (uint8_t)data[0] == (VICTRON_COMPANY_ID & 0xFF) &&
        (uint8_t)data[1] == (VICTRON_COMPANY_ID >> 8)) {
      m = (const uint8_t*)data.data() + 2;
      len = data.size() - 2;
      break;
    }
  }
  vble::Header h;
  // Only 0x10 is a product advertisement. Devices in a VE.Smart network also send 0x02
  // packets, which are not instant readout.
  if (!m || !vble::parseHeader(m, len, h)) return;

  uint64_t mac = (uint64_t)dev->getAddress();
  uint32_t now = millis();
  if (!now) now = 1;

  std::lock_guard<std::mutex> lock(seenMutex);
  Seen* slot = nullptr;
  for (auto& s : seen)
    if (s.mac == mac) { slot = &s; break; }
  if (!slot) {  // a free place, otherwise the one that has been silent the longest
    for (auto& s : seen) {
      if (!s.mac) { slot = &s; break; }
      if (!slot || now - s.last > now - slot->last) slot = &s;
    }
    if (slot->mac && now - slot->last < 10000) return;  // a crowded marina
    *slot = Seen();
    slot->mac = mac;
  }
  slot->rssi = dev->getRSSI();
  slot->last = now;
  slot->pid = h.productId;
  if (h.readout) {
    vble::Samples& q = slot->samples;
    size_t n = len > sizeof(q.raw[0]) ? sizeof(q.raw[0]) : len;
    if (q.count && (q.raw[0][4] != h.recordType || q.raw[0][7] != h.keyCheck)) q.count = 0;  // new key
    bool known = q.count && now - slot->sampledAt < 800;
    for (int i = 0; i < q.count; i++) known |= !memcmp(q.raw[i] + 5, h.nonce, 2);
    if (!known) {
      if (q.count == vble::MAX_SAMPLES) {
        memmove(q.raw[0], q.raw[1], sizeof(q.raw[0]) * (vble::MAX_SAMPLES - 1));
        memmove(q.len, q.len + 1, vble::MAX_SAMPLES - 1);
        q.count--;
      }
      memcpy(q.raw[q.count], m, n);
      q.len[q.count++] = n;
      slot->sampledAt = now;
    }
    slot->len = len > sizeof(slot->raw) ? sizeof(slot->raw) : len;
    memcpy(slot->raw, m, slot->len);
    slot->recordType = h.recordType;
    slot->lastReadout = now;
    slot->fresh = true;
  }
  std::string name = dev->getName();
  if (!name.empty()) strlcpy(slot->name, name.c_str(), sizeof(slot->name));
}

class ScanCallbacks : public NimBLEScanCallbacks {
  void onDiscovered(const NimBLEAdvertisedDevice* dev) override { heard(dev); }
  void onResult(const NimBLEAdvertisedDevice* dev) override { heard(dev); }  // with the name
};
static ScanCallbacks scanCallbacks;

static bool bleUp = false;
static void startScan() {
  if (!bleUp) return;
  NimBLEScan* scan = NimBLEDevice::getScan();
  if (scan->isScanning()) scan->stop();
  scan->setScanCallbacks(&scanCallbacks, true);
  scan->setActiveScan(true);  // the device name comes in the scan response
  scan->setMaxResults(0);
  scan->setInterval(100);
  // WiFi shares the radio: a long scan window makes the web page and UDP to the Cerbo drop
  // packets. With 45 % a device that advertises about once a second is still heard most seconds.
  scan->setWindow(apOn ? 25 : 45);
  scan->start(0, false, true);
}

// ----------------------------------------------------------------- cerbo ----

static void sendUdp(const String& s, bool broadcast) {
  IPAddress to = broadcast ? WiFi.broadcastIP() : cerboIp;
  if (!udp.beginPacket(to, UDP_PORT)) return;
  udp.write((const uint8_t*)s.c_str(), s.length());
  udp.endPacket();
}

static void sendHello() {
  JsonDocument doc;
  doc["v"] = 1;
  doc["t"] = "hello";
  doc["gw"] = gwId;
  doc["fw"] = FW_VERSION;
  String s;
  serializeJson(doc, s);
  sendUdp(s, !cerboKnown);
}

static void receiveAcks() {
  static char buf[2048];
  while (int n = udp.parsePacket()) {
    n = udp.read((uint8_t*)buf, sizeof(buf));
    JsonDocument doc;
    if (n <= 0 || deserializeJson(doc, (const char*)buf, n)) continue;
    if ((doc["v"] | 0) != 1 || strcmp(doc["t"] | "", "ack")) continue;
    // Keep to one Cerbo: the configured one, or the first that answered
    if (cerboKnown && udp.remoteIP() != cerboIp) continue;
    if (!cerboKnown) {
      cerboIp = udp.remoteIP();
      cerboKnown = true;
    }
    lastAck = millis();
    driverVersion = doc["drv"] | "";
    venusVersion = doc["venus"] | "";
    JsonObject st = doc["dev"];
    for (auto& d : devices) {
      JsonObject o = st[macText(d.mac, false)];
      d.cerbo = o["s"] | "";
      if (o["p"].is<const char*>()) d.product = o["p"].as<const char*>();
    }
  }
}

static bool cerboOnline() { return lastAck && millis() - lastAck < CERBO_LOST_MS; }

static void aesCtr(const uint8_t* key, const uint8_t* nonce, const uint8_t* in, uint8_t* out, size_t n) {
  uint8_t ctr[16] = {nonce[0], nonce[1]}, stream[16];
  size_t off = 0;
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_enc(&aes, key, 128);
  mbedtls_aes_crypt_ctr(&aes, n, &off, ctr, stream, in, out);
  mbedtls_aes_free(&aes);
}

static void startN2k() {
  static unsigned long transmitted[n2k::PGN_COUNT + 1] = {};  // ends with 0
  for (int i = 0; i < n2k::PGN_COUNT; i++) transmitted[i] = n2k::PGNS[i].pgn;
  uint32_t unique = (uint32_t)(ESP.getEfuseMac() >> 16) & 0x1FFFFF;
  // LEN 3 (150 mA): powered from the N2K bus via a 12-5 V converter, with WiFi peaks
  n2kBus.SetProductInformation("VICTRON-BLE", 100, "Victron WiFi Bridge", FW_VERSION, "Victron WiFi Bridge", 3);
  n2kBus.SetDeviceInformation(unique, 170, 35, 2046);  // battery, electrical generation
  n2kBus.SetMode(tNMEA2000::N2km_ListenAndNode, prefs.getUChar("n2kaddr", 42));
  n2kBus.EnableForward(false);
  n2kBus.ExtendTransmitMessages(transmitted);
  n2kBus.SetMsgHandler([](const tN2kMsg& m) {
    uint32_t now = millis() | 1;
    n2kHeardAt = now;
    if (m.Source == n2kBus.GetN2kSource()) ownAddrHeard++;
    HeardNode* slot = nullptr;
    for (auto& h : heardNodes)
      if (h.count && h.src == m.Source) { slot = &h; break; }
    if (!slot)
      for (auto& h : heardNodes)
        if (!h.count || (!slot && now - h.last > 60000)) { slot = &h; break; }
    if (!slot) return;
    if (slot->src != m.Source || !slot->count) *slot = HeardNode{m.Source, 0, 0, 0};
    slot->count++;
    slot->lastPgn = m.PGN;
    slot->last = now;
  });
  int tx = prefs.getUChar("n2ktx", CAN_TX), rx = prefs.getUChar("n2krx", CAN_RX);
  if (!usablePin(tx, true) || !usablePin(rx, false) || tx == rx) tx = CAN_TX, rx = CAN_RX;  // saved by an older version
  n2kBus.setPins((gpio_num_t)tx, (gpio_num_t)rx);
  n2kBus.setTiming(prefs.getUChar("n2ktim", 0));
  n2kBus.setListenOnly(prefs.getBool("n2klom", false));
  n2kBus.Open();
}

static void serviceN2k() {
  if (!n2kOn) return;
  n2kBus.ParseMessages();
  n2kBus.tick();
  if (n2kBus.ReadResetAddressChanged()) prefs.putUChar("n2kaddr", n2kBus.GetN2kSource());
}

static void sendN2k(Device& d, const vble::Decoded& dec) {
  uint32_t now = millis();
  if (d.lastN2k && now - d.lastN2k < N2K_INTERVAL_MS) return;
  d.lastN2k = now | 1;
  static uint8_t sid = 0;
  static tN2kMsg msgs[n2k::MAX_MSG];
  sid = (sid + 1) % 250;
  int n = n2k::build(dec, d.instance, sid, msgs);
  d.pgns = 0;
  for (int i = 0; i < n; i++) {
    int p = n2k::pgnIndex(msgs[i].PGN);
    if (p >= 0) d.pgns |= 1 << p;  // also when NMEA 2000 is off: the page shows what could be sent
    if (!n2kOn || !n2kBus.SendMsg(msgs[i])) continue;
    n2kSent++;
    if (p < 0) continue;
    n2kCount[p]++;
    n2kLast[p] = now | 1;
  }
}

static void serviceDevices() {
  uint32_t now = millis();
  for (auto& d : devices) {
    if (d.lastSent && now - d.lastSent < SEND_INTERVAL_MS) continue;
    Seen s;
    {
      std::lock_guard<std::mutex> lock(seenMutex);
      Seen* p = nullptr;
      for (auto& x : seen)
        if (x.mac == d.mac) p = &x;
      if (!p || !p->fresh) continue;
      p->fresh = false;
      s = *p;
    }
    vble::Header h;
    if (!vble::parseHeader(s.raw, s.len, h) || !h.readout) continue;
    d.wrongKey = h.keyCheck != d.key[0];
    if (d.wrongKey) continue;

    uint8_t plain[32];
    aesCtr(d.key, h.nonce, h.payload, plain, h.payloadLen);
    vble::Decoded dec;
    bool psu = d.psu;
    if (!vble::decode(h.recordType, plain, h.payloadLen, psu, dec)) continue;
    if (psu != d.psu) {
      d.psu = psu;
      saveDevices();
    }
    d.role = dec.role;
    d.values = dec.json();
    d.lastOk = d.lastSent = now ? now : 1;
    sendN2k(d, dec);

    if (!udpOn || !cerboKnown) continue;
    JsonDocument doc;
    doc["v"] = 1;
    doc["t"] = "dev";
    doc["gw"] = gwId;
    doc["mac"] = macText(d.mac, false);
    doc["pid"] = h.productId;
    doc["rt"] = h.recordType;
    doc["role"] = dec.role;
    doc["name"] = d.name;
    doc["rssi"] = s.rssi;
    doc["d"] = serialized(d.values);
    String out;
    serializeJson(doc, out);
    sendUdp(out, false);
  }
}

// -------------------------------------------------------------- web page ----

static void sendJson(int code, JsonDocument& doc) {
  String s;
  serializeJson(doc, s);
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", s);
}

static void reply(int code, const char* error = nullptr) {
  JsonDocument doc;
  if (error) doc["error"] = error;
  else doc["ok"] = true;
  sendJson(code, doc);
}

// Changes need a header that other web sites cannot send from the user's browser
static bool guarded() {
  if (server.header("X-Brygga") == "1") return true;
  reply(403, "Request not allowed");
  return false;
}

static void handleStatus() {
  uint32_t now = millis();
  JsonDocument doc;
  doc["fw"] = FW_VERSION;
  doc["up"] = now / 1000;
  JsonObject w = doc["wifi"].to<JsonObject>();
  bool sta = WiFi.status() == WL_CONNECTED;
  w["ok"] = sta;
  w["ssid"] = wifiSsid;
  if (sta) {
    w["ip"] = WiFi.localIP().toString();
    w["rssi"] = WiFi.RSSI();
  }
  w["ap"] = apOn;
  netupd::json(doc["net"].to<JsonObject>());
  JsonObject c = doc["cerbo"].to<JsonObject>();
  c["ok"] = cerboOnline();
  c["manual"] = cerboManual;
  if (cerboKnown) c["ip"] = cerboIp.toString();
  c["drv"] = driverVersion;
  c["venus"] = venusVersion;

  JsonObject b = doc["n2k"].to<JsonObject>();
  b["on"] = n2kOn;
  b["tx"] = n2kBus.txGpio();
  b["rx"] = n2kBus.rxGpio();
  b["sent"] = n2kSent;
  b["heard"] = n2kHeardAt && now - n2kHeardAt < 30000;
  if (n2kOn) {  // the CAN controller's own view, for finding wiring faults
    JsonObject c = b["can"].to<JsonObject>();
    c["state"] = n2kBus.state;
    c["txErr"] = n2kBus.txErrors;
    c["rxErr"] = n2kBus.rxErrors;
    c["busErr"] = n2kBus.busErrors;
    c["waiting"] = n2kBus.waiting;
    c["txFailed"] = n2kBus.txFailed;
    c["recoveries"] = n2kBus.recoveries;
    c["addr"] = n2kBus.GetN2kSource();
    c["txOk"] = n2kBus.txOk;
#if defined(N2K_ESP32_REG)
    c["kicks"] = n2kBus.kicks;
#endif
    c["arb"] = n2kBus.arbAlerts;
    c["timing"] = n2kBus.timing;
    c["lom"] = n2kBus.listenOnly();
    c["apb"] = (uint32_t)(getApbFrequency() / 1000000);
    c["ownAddr"] = ownAddrHeard;
    JsonArray tn = c["timings"].to<JsonArray>();
    for (int i = 0; i < N2kBus::TIMINGS; i++) tn.add(N2kBus::timingName(i));
    JsonArray hn = c["nodes"].to<JsonArray>();
    for (auto& h : heardNodes) {
      if (!h.count || now - h.last > 60000) continue;
      JsonObject o = hn.add<JsonObject>();
      o["src"] = h.src;
      o["n"] = h.count;
      o["pgn"] = h.lastPgn;
      o["age"] = (now - h.last) / 1000;
    }
  }
  b["next"] = freeInstance();
  JsonArray pg = b["pgn"].to<JsonArray>();
  for (int i = 0; i < n2k::PGN_COUNT; i++) {
    const n2k::PgnInfo& x = n2k::PGNS[i];
    JsonObject o = pg.add<JsonObject>();
    o["p"] = x.pgn;
    o["name"] = x.name;
    o["en"] = x.english;
    o["f"] = x.fields;
    o["from"] = x.devices;
    o["sent"] = n2kCount[i];
    if (n2kLast[i]) o["age"] = (now - n2kLast[i]) / 1000;
  }

  static Seen copy[MAX_SEEN];
  {
    std::lock_guard<std::mutex> lock(seenMutex);
    memcpy((void*)copy, (const void*)seen, sizeof(copy));
  }
  JsonArray a = doc["dev"].to<JsonArray>();
  for (auto& d : devices) {
    JsonObject o = a.add<JsonObject>();
    o["mac"] = macText(d.mac, true);
    o["name"] = d.name;
    o["product"] = d.product;
    o["role"] = d.role;
    o["inst"] = d.instance;
    o["wrongKey"] = d.wrongKey;
    o["cerbo"] = cerboOnline() ? d.cerbo : String("");
    if (d.lastOk) {
      o["age"] = (now - d.lastOk) / 1000;
      o["d"] = serialized(d.values);
      JsonArray p = o["pgn"].to<JsonArray>();
      for (int i = 0; i < n2k::PGN_COUNT; i++)
        if (d.pgns & 1 << i) p.add(n2k::PGNS[i].pgn);
    }
    for (auto& s : copy)
      if (s.mac == d.mac) {
        o["rssi"] = s.rssi;
        o["heard"] = (now - s.last) / 1000;
        o["readout"] = s.lastReadout != 0;
        o["type"] = vble::typeName(s.recordType);
        o["supported"] = !s.lastReadout || vble::supported(s.recordType);
      }
  }
  JsonArray n = doc["near"].to<JsonArray>();
  for (auto& s : copy) {
    if (!s.mac || findDevice(s.mac) || now - s.last > 120000) continue;
    JsonObject o = n.add<JsonObject>();
    o["mac"] = macText(s.mac, true);
    o["name"] = s.name;
    o["rssi"] = s.rssi;
    o["readout"] = s.lastReadout != 0;
    if (s.lastReadout) {
      o["type"] = vble::typeName(s.recordType);
      o["supported"] = vble::supported(s.recordType);
    }
  }
  sendJson(200, doc);
}

static void handleDeviceSave() {
  if (!guarded()) return;
  uint64_t mac;
  if (!parseMac(server.arg("mac"), mac)) return reply(400, "The MAC address must have 12 characters, 0-9 and A-F.");
  Device* d = findDevice(mac);
  String keyText = server.arg("key");
  keyText.trim();
  uint8_t key[16];
  if (keyText.length() || !d) {
    if (!parseHex(keyText, key, 16)) return reply(400, "The key must have 32 characters, 0-9 and A-F.");
    bool foreign = false;
    {
      std::lock_guard<std::mutex> lock(seenMutex);  // not held while answering: Bluetooth waits for it
      for (auto& s : seen) foreign |= s.mac == mac && s.lastReadout && s.raw[7] != key[0];
    }
    if (foreign) return reply(400, "The key does not belong to this device. Copy it again in VictronConnect.");
  }
  int instance = -1;
  if (server.arg("inst").length()) {
    instance = server.arg("inst").toInt();
    if (instance < 0 || instance > 250 || (!instance && server.arg("inst") != "0"))
      return reply(400, "The instance must be a number between 0 and 250.");
    for (auto& x : devices)
      if (x.instance == instance && x.mac != mac) return reply(400, "That instance is already used by another device here.");
  }
  if (!d) {
    if (devices.size() >= MAX_DEVICES) return reply(400, "The bridge handles at most 16 devices.");
    if (instance < 0) instance = freeInstance();
    devices.emplace_back();
    d = &devices.back();
    d->mac = mac;
    memcpy(d->key, key, 16);
  } else if (keyText.length()) {
    memcpy(d->key, key, 16);
  }
  d->wrongKey = false;
  if (instance >= 0) d->instance = instance;
  d->name = server.arg("name");
  d->name.trim();
  if (d->name.length() > 32) d->name.remove(32);
  saveDevices();
  reply(200);
}

// A key read from a screenshot: which device does it belong to, and was it read correctly?
// key = 32 hex digits, alt = "5:8,17:b" (other possible characters), mac = as read, may be wrong
static void handleMatch() {
  if (!guarded()) return;
  uint8_t read[16];
  if (!parseHex(server.arg("key"), read, 16)) return reply(400, "Could not read the key.");
  uint64_t readMac = 0;
  parseMac(server.arg("mac"), readMac);
  vble::Alt alts[10];
  int n = 0;
  String a = server.arg("alt");
  for (int i = 0; i < (int)a.length() && n < 10;) {
    int end = a.indexOf(',', i), colon = a.indexOf(':', i);
    if (end < 0) end = a.length();
    if (colon > i && colon + 1 < end) {
      int pos = a.substring(i, colon).toInt(), v = hexVal(a[colon + 1]);
      if (pos >= 0 && pos < 32 && v >= 0) alts[n++] = {(uint8_t)pos, (uint8_t)v};
    }
    i = end + 1;
  }
  static Seen copy[MAX_SEEN];
  {
    std::lock_guard<std::mutex> lock(seenMutex);
    memcpy((void*)copy, (const void*)seen, sizeof(copy));
  }
  JsonDocument doc;
  const Seen* hit = nullptr;
  const char* state = "silent";  // the device is not heard at all
  uint8_t best[16];
  memcpy(best, read, 16);
  for (auto& s : copy) {
    if (!s.mac || !s.samples.count) {
      if (s.mac && s.mac == readMac) state = "off";  // heard, but instant readout is switched off
      continue;
    }
    uint8_t k[16];
    memcpy(k, read, 16);
    vble::Match m = vble::repairKey(k, alts, n, s.samples, aesCtr);
    if (m == vble::MATCH_OK) {
      hit = &s;
      state = "ok";
      memcpy(best, k, 16);
      break;
    }
    if (s.mac == readMac || m == vble::MATCH_UNSURE) {
      hit = &s;
      // wait: more adverts are needed. wrong: this device does not use this key.
      state = m == vble::MATCH_UNSURE || !vble::supported(s.recordType) || s.samples.count < 2 ? "wait" : "wrong";
    }
  }
  doc["state"] = state;
  char text[33];
  for (int i = 0; i < 16; i++) snprintf(text + 2 * i, 3, "%02x", best[i]);
  doc["key"] = text;
  uint64_t mac = hit ? hit->mac : readMac;
  if (mac) {
    doc["mac"] = macText(mac, true);
    if (Device* d = findDevice(mac)) {
      doc["known"] = true;
      doc["name"] = d->name;
    } else if (hit) {
      doc["name"] = hit->name;
    }
  }
  if (hit) doc["type"] = vble::typeName(hit->recordType);
  if (hit) doc["supported"] = vble::supported(hit->recordType);
  sendJson(200, doc);
}

static void handleDeviceDelete() {
  if (!guarded()) return;
  uint64_t mac;
  if (parseMac(server.arg("mac"), mac))
    for (size_t i = 0; i < devices.size(); i++)
      if (devices[i].mac == mac) {
        devices.erase(devices.begin() + i);
        saveDevices();
        break;
      }
  reply(200);
}

static void handleWifiScan() {
  int n = WiFi.scanComplete();
  JsonDocument doc;
  if (n == WIFI_SCAN_FAILED) WiFi.scanNetworks(true);
  doc["busy"] = n < 0;
  JsonArray a = doc["nets"].to<JsonArray>();
  for (int i = 0; i < n; i++) {
    String ssid = WiFi.SSID(i);
    bool dup = ssid.isEmpty();
    for (JsonObject o : a) dup |= ssid == (o["ssid"] | "");
    if (dup) continue;
    JsonObject o = a.add<JsonObject>();
    o["ssid"] = ssid;
    o["rssi"] = WiFi.RSSI(i);
  }
  if (n >= 0) WiFi.scanDelete();
  sendJson(200, doc);
}

static void handleWifiSave() {
  if (!guarded()) return;
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  if (ssid.isEmpty() || ssid.length() > 32) return reply(400, "Choose a network.");
  if (pass.length() && (pass.length() < 8 || pass.length() > 63))
    return reply(400, "The WiFi password must have 8-63 characters.");
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  reply(200);
  restartAt = millis() + 1000;
}

static void handleCerboSave() {
  if (!guarded()) return;
  String ip = server.arg("ip");
  ip.trim();
  IPAddress parsed;
  if (ip.length() && !parsed.fromString(ip)) return reply(400, "Type an IP address, for example 192.168.1.50.");
  cerboManual = ip;
  prefs.putString("cerbo", ip);
  cerboKnown = ip.length() > 0;
  if (cerboKnown) cerboIp = parsed;
  lastAck = 0;
  lastHello = 0;
  reply(200);
}

static void handleN2kSave() {
  if (!guarded()) return;
  bool on = server.hasArg("on") ? server.arg("on") == "1" : n2kOn;  // a request without it changes nothing
  prefs.putBool("n2k", on);
  if (server.hasArg("timing")) {  // diagnostics: applied at once, no restart
    int t = server.arg("timing").toInt();
    if (t >= 0 && t < N2kBus::TIMINGS) {
      prefs.putUChar("n2ktim", t);
      n2kBus.setTiming(t);
    }
  }
  if (server.hasArg("tx") && server.hasArg("rx")) {  // other pins: applied after a restart
    int tx = server.arg("tx").toInt(), rx = server.arg("rx").toInt();
    if (tx == rx) return reply(400, "Choose two different pins.");
    if (!usablePin(tx, true) || !usablePin(rx, false))
      return reply(400, "That pin cannot be used for the CAN board on this ESP.");
    if (tx != n2kBus.txGpio() || rx != n2kBus.rxGpio()) {
      prefs.putUChar("n2ktx", tx);
      prefs.putUChar("n2krx", rx);
      restartAt = millis() + 1000;
    }
  }
  if (server.hasArg("lom")) {
    bool l = server.arg("lom") == "1";
    prefs.putBool("n2klom", l);
    n2kBus.setListenOnly(l);
  }
  reply(200);
  if (on != n2kOn) restartAt = millis() + 1000;
}

// Everything the bridge has saved: WiFi, Cerbo, devices and keys, NMEA 2000 settings
static void factoryReset() {
  prefs.clear();
  Preferences p;
  if (p.begin("netupd", false)) {
    p.clear();
    p.end();
  }
  Serial.println("Factory reset, restarting");
  Serial.flush();
  delay(200);
  ESP.restart();
}

static uint32_t resetAt = 0;  // after the web page got its answer
static void handleReset() {
  if (!guarded()) return;
  if (server.arg("sure") != "1") return reply(400, "Something went wrong");
  reply(200);
  resetAt = millis() + 1000;
}

// BOOT pressed 5 times within 5 s while running. Not "held down": a serial terminal can hold
// GPIO0 low through a DevKit's auto-reset circuit, and holding it while starting opens the
// chip's download mode instead.
static void serviceBootButton() {
  static bool wasDown = false;
  static uint32_t changedAt = 0, presses[5] = {};
  static uint8_t n = 0;
  uint32_t now = millis();
  bool down = digitalRead(BOOT_BUTTON) == LOW;
  if (down == wasDown || now - changedAt < 30) return;  // unchanged, or contact bounce
  wasDown = down;
  changedAt = now;
  if (!down) return;
  presses[n++ % 5] = now | 1;
  if (n < 5) return;
  uint32_t oldest = presses[n % 5];  // the press 5 back
  if (now - oldest < 5000) factoryReset();
}

static bool updateAllowed = false;
static void handleUpdateChunk() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    updateAllowed = server.header("X-Brygga") == "1";
    if (updateAllowed) {
      if (bleUp) NimBLEDevice::getScan()->stop();
      Update.begin(UPDATE_SIZE_UNKNOWN);
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (updateAllowed && !Update.hasError()) Update.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    if (updateAllowed) Update.end(true);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    if (updateAllowed) Update.abort();
    startScan();
  }
}
static void handleUpdateDone() {
  if (!guarded()) return;
  if (Update.hasError() || !Update.isFinished()) {
    startScan();
    return reply(400, "The file could not be installed. Choose the right update file for your board.");
  }
  reply(200);
  restartAt = millis() + 1000;
}

static void handleUpdateCheck() {
  if (!guarded()) return;
  if (WiFi.status() != WL_CONNECTED) return reply(400, "The bridge is not connected to a network with internet.");
  netupd::checkNow();
  reply(200);
}
static void handleUpdateOnline() {
  if (!guarded()) return;
  if (WiFi.status() != WL_CONNECTED) return reply(400, "The bridge is not connected to a network with internet.");
  if (!netupd::install()) return reply(400, "No newer version is known. Check for updates first.");
  reply(200);
}

static void setupWeb() {
  static const char* headers[] = {"X-Brygga"};
  server.collectHeaders(headers, 1);
  server.on("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-cache");
    server.sendHeader("Content-Encoding", "gzip");
    server.send_P(200, "text/html; charset=utf-8", (const char*)INDEX_GZ, sizeof(INDEX_GZ));
  });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/device", HTTP_POST, handleDeviceSave);
  server.on("/api/match", HTTP_POST, handleMatch);
  server.on("/api/device/delete", HTTP_POST, handleDeviceDelete);
  server.on("/api/wifi/scan", HTTP_GET, handleWifiScan);
  server.on("/api/wifi", HTTP_POST, handleWifiSave);
  server.on("/api/cerbo", HTTP_POST, handleCerboSave);
  server.on("/api/n2k", HTTP_POST, handleN2kSave);
  server.on("/api/update", HTTP_POST, handleUpdateDone, handleUpdateChunk);
  server.on("/api/update/check", HTTP_POST, handleUpdateCheck);
  server.on("/api/update/online", HTTP_POST, handleUpdateOnline);
  server.on("/api/reset", HTTP_POST, handleReset);
  server.onNotFound([] {  // also makes phones open the page when they join our network
    server.sendHeader("Location", apOn ? "http://192.168.4.1/" : "/");
    server.send(302, "text/plain", "");
  });
  server.begin();
}

// ------------------------------------------------------------------ wifi ----

// Many ESP32-C3 Super Mini boards cannot connect at full WiFi power (antenna matching and
// supply). They start at 8.5 dBm; every other attempt uses full power, for boards that can.
static void setWifiPower(bool full) {
#ifdef WEAK_WIFI_SUPPLY
  WiFi.setTxPower(full ? WIFI_POWER_19_5dBm : WIFI_POWER_8_5dBm);
#else
  (void)full;
#endif
}

static void startAp() {
  if (apOn) return;
  apOn = true;
  // No constant reconnecting: it would keep hopping away from our own network's channel
  WiFi.setAutoReconnect(false);
  WiFi.disconnect();
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  setWifiPower(false);
  dns.start(53, "*", WiFi.softAPIP());
  startScan();
}

static void stopAp() {
  if (!apOn) return;
  apOn = false;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  startScan();
}

static void serviceWifi() {
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    staLostAt = 0;
    if (!staUpAt) {
      staUpAt = now ? now : 1;
      if (!apOn) WiFi.setAutoReconnect(true);
      udpOn = udp.begin(UDP_PORT);
      if (!mdnsOn) mdnsOn = MDNS.begin(HOSTNAME) && MDNS.addService("http", "tcp", 80);
      lastHello = 0;
    }
    if (apOn && now - staUpAt > 30000) stopAp();
    return;
  }
  staUpAt = 0;
  if (udpOn) {
    udp.stop();
    udpOn = false;
  }
  if (!staLostAt) staLostAt = now ? now : 1;
  if (wifiSsid.isEmpty()) return startAp();
  if (now - staLostAt > AP_AFTER_MS) startAp();
  // Searching for the WiFi disturbs our own network, so not while somebody uses it
  if (now - staRetryAt > STA_RETRY_MS && !(apOn && WiFi.softAPgetStationNum())) {
    staRetryAt = now;
    static bool full = false;
    full = !full && !apOn;
    setWifiPower(full);
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
}

// ------------------------------------------------------------------ main ----

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  // USB serial (C3, S3): plugged into something that does not read it, every line would wait
  // for it and hold up WiFi, Bluetooth and NMEA 2000. Lines nobody reads are dropped instead.
  Serial.setTxTimeoutMs(0);
#endif
  pinMode(BOOT_BUTTON, INPUT_PULLUP);
  loadConfig();
  if (cerboManual.length() && cerboIp.fromString(cerboManual)) cerboKnown = true;

  WiFi.persistent(false);
  WiFi.setHostname(HOSTNAME);
  WiFi.mode(WIFI_STA);
  gwId = WiFi.macAddress();
  gwId.replace(":", "");
  gwId.toLowerCase();
  setWifiPower(false);
  if (wifiSsid.length()) {
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
    staRetryAt = millis();
  }
  setupWeb();
  if (wifiSsid.length()) netupd::atStart(12000);  // GitHub needs the memory Bluetooth takes
  NimBLEDevice::init("");
  bleUp = true;
  startScan();
  if (n2kOn) startN2k();
  Serial.printf("\nVictron WiFi Bridge %s, %u devices\n", FW_VERSION, (unsigned)devices.size());
}

// Serial console (diagnostics without the web page): n = NMEA 2000 on, o = off, s = status.
// While NMEA 2000 is on, a status line is also printed every 5 s.
static void serialStatus() {
  uint32_t now = millis();
  Serial.printf("[%lus] wifi %s ssid=%s ip=%s gw=%s rssi=%d ap=%d heap=%u\n", (unsigned long)(now / 1000),
                WiFi.status() == WL_CONNECTED ? "ok" : "down", WiFi.SSID().c_str(),
                WiFi.localIP().toString().c_str(), WiFi.gatewayIP().toString().c_str(), WiFi.RSSI(), apOn,
                (unsigned)ESP.getFreeHeap());
  if (!n2kOn) {
    Serial.println("  n2k off (send n to switch it on)");
    return;
  }
  n2kBus.tick();
  int nodes = 0;
  for (auto& h : heardNodes)
    if (h.count && now - h.last < 60000) nodes++;
  Serial.printf("  n2k state=%d txErr=%u rxErr=%u busErr=%u txOk=%u waiting=%u addr=%u sent=%u nodes=%d",
                (int)n2kBus.state, (unsigned)n2kBus.txErrors, (unsigned)n2kBus.rxErrors,
                (unsigned)n2kBus.busErrors, (unsigned)n2kBus.txOk, (unsigned)n2kBus.waiting,
                (unsigned)n2kBus.GetN2kSource(), (unsigned)n2kSent, nodes);
#if defined(N2K_ESP32_REG)
  Serial.printf(" kicks=%u", (unsigned)n2kBus.kicks);
#endif
  Serial.println();
  for (auto& h : heardNodes)
    if (h.count && now - h.last < 60000)
      Serial.printf("    node %u: %u msgs, last pgn %u\n", h.src, (unsigned)h.count, (unsigned)h.lastPgn);
}

static void serviceSerial() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c == 'n' || c == 'o') {
      prefs.putBool("n2k", c == 'n');
      Serial.printf("NMEA 2000 %s, restarting\n", c == 'n' ? "on" : "off");
      restartAt = millis() + 500;
    } else if (c == 's') {
      serialStatus();
    }
  }
  static uint32_t last = 0;
  if (n2kOn && millis() - last > 5000) {
    last = millis();
    serialStatus();
  }
}

void loop() {
  uint32_t now = millis();
  if (resetAt && (int32_t)(now - resetAt) > 0) factoryReset();
  if (restartAt && (int32_t)(now - restartAt) > 0) ESP.restart();

  serviceWifi();
  if (apOn) dns.processNextRequest();
  server.handleClient();

  if (udpOn) {
    receiveAcks();
    if (cerboManual.isEmpty() && cerboKnown && now - lastAck > CERBO_LOST_MS) cerboKnown = false;  // look again
    if (!lastHello || now - lastHello > HELLO_INTERVAL_MS) {
      lastHello = now ? now : 1;
      sendHello();
    }
  }
  serviceDevices();
  serviceN2k();
  serviceSerial();
  serviceBootButton();
  netupd::service(WiFi.status() == WL_CONNECTED);

  static uint32_t scanCheck = 0;
  if (now - scanCheck > 5000) {
    scanCheck = now;
    if (bleUp && !Update.isRunning() && !NimBLEDevice::getScan()->isScanning()) startScan();
    static bool told = false;
    if (WiFi.status() == WL_CONNECTED && !told) {
      told = true;
      Serial.printf("WiFi ok: http://%s/  or  http://%s.local/\n", WiFi.localIP().toString().c_str(), HOSTNAME);
    }
  }
  delay(2);
}
