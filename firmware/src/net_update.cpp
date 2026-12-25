#include "net_update.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>

#include <mutex>

#include "fw_version.h"
#include "github_roots.h"

// A TLS connection to GitHub needs about 45 kB of memory in one piece. With Bluetooth running the C3
// does not have that, and switching Bluetooth off and on while running is not reliable. So GitHub is
// only contacted right after a start, before Bluetooth is switched on: at every start, and when the
// user asks (the bridge restarts to do it).

namespace netupd {

static const char* DOWNLOAD = "https://github.com/" GH_REPO "/releases/latest/download/";
static const uint32_t PROBE_OK_MS = 5 * 60000, PROBE_FAIL_MS = 60000;
enum : uint8_t { MODE_NORMAL = 0, MODE_CHECK = 1, MODE_INSTALL = 2 };

static std::mutex lock;  // the internet probe runs in its own task
static TaskHandle_t task = nullptr;
static int inet = -1;  // -1 not known yet, 0 no, 1 yes
static String latest, error;
static uint32_t checkedAt = 0, probedAt = 0;
static bool checked = false, wasSta = false;
static uint8_t requested = MODE_NORMAL;
static uint32_t requestedAt = 0;

static uint8_t readMode() {
  Preferences p;
  p.begin("netupd", false);
  uint8_t m = p.getUChar("mode", MODE_NORMAL);
  if (m != MODE_NORMAL) p.putUChar("mode", MODE_NORMAL);  // once only, so a failure cannot loop
  p.end();
  return m;
}

static void writeMode(uint8_t m) {
  Preferences p;
  p.begin("netupd", false);
  p.putUChar("mode", m);
  p.end();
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
  if (code == 404) {
    err = "No release found on GitHub";
  } else if (code < 0) {
    char tlsErr[100] = "";
    tls.lastError(tlsErr, sizeof(tlsErr));
    err = "No contact with GitHub (" + HTTPClient::errorToString(code) + (tlsErr[0] ? String(", ") + tlsErr : String("")) + ")";
  } else {
    err = "GitHub answered " + String(code);
  }
  http.end();
  return false;
}

static bool fetchVersion(String& v, String& err) {
  NetworkClientSecure tls;
  HTTPClient http;
  if (!open(http, tls, String(DOWNLOAD) + "version.txt", err)) return false;
  v = http.getString();
  http.end();
  v.trim();
  bool good = v.length() > 0 && v.length() < 24;
  for (char c : v) good = good && (isalnum((unsigned char)c) || c == '.' || c == '-');
  if (!good) err = "The version file on GitHub is not valid";
  return good;
}

static bool download(String& err) {
  NetworkClientSecure tls;
  HTTPClient http;
  if (!open(http, tls, String(DOWNLOAD) + "victron-bridge-" BOARD_ID "-update.bin", err)) return false;
  int total = http.getSize();
  if (total <= 0) {
    http.end();
    err = "GitHub did not give the file size";
    return false;
  }
  if (!Update.begin(total)) {
    http.end();
    err = "The update does not fit: " + String(Update.errorString());
    return false;
  }
  NetworkClient* in = http.getStreamPtr();
  static uint8_t buf[2048];
  int done = 0;
  uint32_t lastData = millis();
  // The server may close the connection while the end of the file still waits in our buffer
  while (done < total && millis() - lastData < 20000) {
    size_t n = in->available();
    if (!n) {
      if (!http.connected()) break;
      delay(5);
      continue;
    }
    n = in->readBytes(buf, min(n, sizeof(buf)));
    if (!n) continue;
    if (Update.write(buf, n) != n) break;
    done += n;
    lastData = millis();
  }
  http.end();
  if (done != total || !Update.end(true)) {
    err = "Could not install: " + (Update.hasError() ? String(Update.errorString())
                                                     : "the download stopped at " + String(done * 100LL / total) + " %");
    Update.abort();
    return false;
  }
  return true;
}

void atStart(uint32_t waitMs) {
  uint8_t mode = readMode();
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < waitMs) delay(100);
  if (WiFi.status() != WL_CONNECTED) {
    if (mode != MODE_NORMAL) error = "The bridge could not connect to the WiFi network.";
    return;
  }
  Serial.printf("GitHub: looking for a newer version (free memory %u kB)\n", (unsigned)(ESP.getMaxAllocHeap() / 1024));
  String v, err;
  bool ok = fetchVersion(v, err);
  {
    std::lock_guard<std::mutex> g(lock);
    probedAt = millis();
    wasSta = true;
    if (ok) {
      latest = v;
      checked = true;
      checkedAt = millis();
      inet = 1;
    } else {
      error = err;
    }
  }
  Serial.printf("GitHub: %s\n", ok ? ("latest is " + v).c_str() : err.c_str());
  if (mode != MODE_INSTALL || !ok) return;
  if (compareVersions(v.c_str(), FW_VERSION) <= 0) {
    error = "There is no newer version on GitHub.";
    return;
  }
  Serial.printf("GitHub: installing %s\n", v.c_str());
  if (download(err)) {
    Serial.println("GitHub: installed, restarting");
    delay(300);
    ESP.restart();
  }
  error = err;
  Serial.printf("GitHub: %s\n", err.c_str());
}

static void probe(void*) {
  // DNS and a TCP connection to GitHub: proves internet with little memory
  NetworkClient c;
  bool ok = c.connect("github.com", 443, 4000) == 1;
  c.stop();
  {
    std::lock_guard<std::mutex> g(lock);
    inet = ok;
    probedAt = millis();
    task = nullptr;
  }
  vTaskDelete(nullptr);
}

void service(bool sta) {
  uint32_t now = millis();
  std::lock_guard<std::mutex> g(lock);
  if (requested && now - requestedAt > 800) {  // after the web page got its answer
    writeMode(requested);
    ESP.restart();
  }
  if (!sta) {
    inet = 0;  // only our own network: certainly no internet
    wasSta = false;
    return;
  }
  if (!wasSta) {
    wasSta = true;
    inet = -1;
    probedAt = 0;
  }
  if (task) return;
  if (!probedAt || now - probedAt > (inet == 1 ? PROBE_OK_MS : PROBE_FAIL_MS)) {
    probedAt = now ? now : 1;
    if (xTaskCreate(probe, "inet", 4096, nullptr, 1, &task) != pdPASS) task = nullptr;
  }
}

void checkNow() {
  std::lock_guard<std::mutex> g(lock);
  requested = MODE_CHECK;
  requestedAt = millis();
}

bool install() {
  std::lock_guard<std::mutex> g(lock);
  if (latest.isEmpty() || compareVersions(latest.c_str(), FW_VERSION) <= 0) return false;
  requested = MODE_INSTALL;
  requestedAt = millis();
  return true;
}

void json(JsonObject o) {
  std::lock_guard<std::mutex> g(lock);
  if (inet >= 0) o["inet"] = inet == 1;
  if (checked) {
    o["latest"] = latest;
    o["newer"] = compareVersions(latest.c_str(), FW_VERSION) > 0;
    o["checked"] = (millis() - checkedAt) / 1000;
  }
  o["st"] = requested == MODE_INSTALL ? "installing" : requested == MODE_CHECK ? "checking" : "idle";
  if (error.length()) o["err"] = error;
  o["repo"] = GH_REPO;
  o["board"] = BOARD_ID;
}

}  // namespace netupd
