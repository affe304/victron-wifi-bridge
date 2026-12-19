#include "net_update.h"

#include "fw_version.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Update.h>
#include <WiFi.h>

#include <mutex>

#include "github_roots.h"

namespace netupd {

static const char* DOWNLOAD = "https://github.com/" GH_REPO "/releases/latest/download/";
static const uint32_t PROBE_OK_MS = 5 * 60000, PROBE_FAIL_MS = 60000;
static const uint32_t VERSION_EVERY_MS = 6 * 3600000UL, VERSION_RETRY_MS = 10 * 60000;

enum : uint32_t { DO_PROBE = 1, DO_VERSION = 2, DO_INSTALL = 4 };
enum State { IDLE, CHECKING, DOWNLOADING, DONE, FAILED };
static const char* STATE_NAME[] = {"idle", "checking", "downloading", "done", "failed"};

static std::mutex lock;  // guards everything below; the work runs in its own task
static TaskHandle_t task = nullptr;
static uint32_t want = 0;
static int inet = -1;  // -1 not known yet, 0 no, 1 yes
static String latest, error;
static uint32_t checkedAt = 0, probedAt = 0, versionTriedAt = 0;
static State state = IDLE;
static int percent = 0;
static bool wasSta = false;

static void setState(State s, const String& e = "") {
  std::lock_guard<std::mutex> g(lock);
  state = s;
  if (s == FAILED) error = e;
  if (s == CHECKING || s == DOWNLOADING) error = "";
}

static void probe() {
  // DNS and a TCP connection to GitHub: proves internet without TLS (cheap, no BLE pause)
  NetworkClient c;
  bool ok = c.connect("github.com", 443, 4000) == 1;
  c.stop();
  std::lock_guard<std::mutex> g(lock);
  inet = ok;
  probedAt = millis();
}

static bool open(HTTPClient& http, NetworkClientSecure& tls, const String& url, String& err) {
  // The framework's built-in bundle rejects github.com's chain (it checks only the top certificate
  // the server sends, a cross-signed one), so the roots are given here instead
  tls.setCACert(GITHUB_ROOTS);
  tls.setTimeout(20);
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);  // GitHub sends release files from another host
  http.setTimeout(20000);
  http.setUserAgent("victron-wifi-bridge");
  if (!http.begin(tls, url)) {
    err = "Could not open " + url;
    return false;
  }
  int code = http.GET();
  if (code == 200) return true;
  if (code < 0) {
    char tlsErr[100] = "";
    tls.lastError(tlsErr, sizeof(tlsErr));
    err = "No contact with GitHub (" + HTTPClient::errorToString(code) + (tlsErr[0] ? String(", ") + tlsErr : String("")) +
          ", free memory " + String(ESP.getMaxAllocHeap() / 1024) + " kB)";
  } else {
    err = "GitHub answered " + String(code);
  }
  if (code == 404) err = "No release found on GitHub";
  http.end();
  return false;
}

static volatile bool bleOff = false;
void bleIsOff(bool off) { bleOff = off; }

// A TLS connection needs about 45 kB in one piece, which the C3 only has with BLE switched off.
// loop() switches it off when it sees the state, and on again afterwards.
static void holdBle() {
  for (int i = 0; i < 60 && !bleOff; i++) vTaskDelay(pdMS_TO_TICKS(50));
  vTaskDelay(pdMS_TO_TICKS(100));
}

static void fetchVersion() {
  setState(CHECKING);
  holdBle();
  NetworkClientSecure tls;
  HTTPClient http;
  String err, v;
  if (open(http, tls, String(DOWNLOAD) + "version.txt", err)) {
    v = http.getString();
    http.end();
    v.trim();
    bool good = v.length() > 0 && v.length() < 24;
    for (char c : v) good = good && (isalnum((unsigned char)c) || c == '.' || c == '-');
    if (!good) err = "The version file on GitHub is not valid";
  }
  if (err.length()) return setState(FAILED, err);
  std::lock_guard<std::mutex> g(lock);
  latest = v;
  checkedAt = millis();
  inet = 1;
  state = IDLE;
}

static void doInstall() {
  setState(DOWNLOADING);
  {
    std::lock_guard<std::mutex> g(lock);
    percent = 0;
  }
  holdBle();
  NetworkClientSecure tls;
  HTTPClient http;
  String err;
  if (!open(http, tls, String(DOWNLOAD) + "victron-bridge-" BOARD_ID "-update.bin", err)) return setState(FAILED, err);
  int total = http.getSize();
  if (total <= 0) {
    http.end();
    return setState(FAILED, "GitHub did not give the file size");
  }
  if (!Update.begin(total)) {
    http.end();
    return setState(FAILED, "The update does not fit: " + String(Update.errorString()));
  }
  NetworkClient* in = http.getStreamPtr();
  static uint8_t buf[2048];
  int done = 0;
  uint32_t lastData = millis();
  while (done < total && http.connected() && millis() - lastData < 20000) {
    size_t n = in->available();
    if (!n) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    n = in->readBytes(buf, min(n, sizeof(buf)));
    if (!n) continue;
    if (Update.write(buf, n) != n) break;
    done += n;
    lastData = millis();
    std::lock_guard<std::mutex> g(lock);
    percent = (int)(100LL * done / total);
  }
  http.end();
  if (done != total || !Update.end(true)) {
    String e = Update.hasError() ? String(Update.errorString()) : "the download stopped at " + String(done * 100LL / total) + " %";
    Update.abort();
    return setState(FAILED, "Could not install: " + e);
  }
  setState(DONE);
}

static void run(void*) {
  while (true) {
    uint32_t w;
    {
      std::lock_guard<std::mutex> g(lock);
      w = want;
      want = 0;
      if (!w) {
        task = nullptr;
        break;
      }
    }
    if (w & DO_PROBE) probe();
    if (w & DO_INSTALL) {
      doInstall();
      continue;
    }
    if (w & DO_VERSION) fetchVersion();
  }
  vTaskDelete(nullptr);
}

static void ask(uint32_t what) {
  std::lock_guard<std::mutex> g(lock);
  if (state == DOWNLOADING || state == DONE) return;
  want |= what;
  if (!task && xTaskCreate(run, "netupd", 10240, nullptr, 1, &task) != pdPASS) task = nullptr;
}

void service(bool sta) {
  uint32_t now = millis();
  uint32_t a = 0;
  {
    std::lock_guard<std::mutex> g(lock);
    if (!sta) {
      if (wasSta || inet != 0) inet = 0;  // only our own network: certainly no internet
      wasSta = false;
      return;
    }
    if (!wasSta) {  // just connected: find out now
      wasSta = true;
      inet = -1;
      probedAt = 0;
    }
    if (task || state == DOWNLOADING || state == DONE) return;
    if (!probedAt || now - probedAt > (inet == 1 ? PROBE_OK_MS : PROBE_FAIL_MS)) {
      probedAt = now ? now : 1;
      a |= DO_PROBE;
    }
    if (inet == 1 && (!checkedAt || now - checkedAt > VERSION_EVERY_MS) &&
        (!versionTriedAt || now - versionTriedAt > VERSION_RETRY_MS)) {
      versionTriedAt = now ? now : 1;
      a |= DO_VERSION;
    }
  }
  if (a) ask(a);
}

void checkNow() {
  {
    std::lock_guard<std::mutex> g(lock);
    versionTriedAt = millis();
  }
  ask(DO_PROBE | DO_VERSION);
}

bool install() {
  {
    std::lock_guard<std::mutex> g(lock);
    if (latest.isEmpty() || compareVersions(latest.c_str(), FW_VERSION) <= 0) return false;
  }
  ask(DO_INSTALL);
  return true;
}

bool bleHold() {
  std::lock_guard<std::mutex> g(lock);
  return state == CHECKING || state == DOWNLOADING || state == DONE;
}

bool restartNeeded() {
  std::lock_guard<std::mutex> g(lock);
  return state == DONE;
}

void json(JsonObject o) {
  std::lock_guard<std::mutex> g(lock);
  if (inet >= 0) o["inet"] = inet == 1;
  if (latest.length()) {
    o["latest"] = latest;
    o["newer"] = compareVersions(latest.c_str(), FW_VERSION) > 0;
    o["checked"] = (millis() - checkedAt) / 1000;
  }
  o["st"] = STATE_NAME[state];
  if (state == DOWNLOADING) o["pct"] = percent;
  if (error.length()) o["err"] = error;
  o["repo"] = GH_REPO;
  o["board"] = BOARD_ID;
}

}  // namespace netupd
