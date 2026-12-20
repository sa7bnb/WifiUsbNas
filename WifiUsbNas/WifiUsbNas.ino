/*
  WifiUsbNas - LilyGo T-Dongle S3 som trådlöst USB-minne och mini-NAS
  ====================================================================

  Utvecklad av SA7BNB, A. Isaksson 2026

  Vad den gör
  -----------
  * USB:   SD-kortet visas som ett vanligt USB-minne för datorn/maskinen
           som stickan sitter i.
  * Nät:   Samma kort delas ut över wifi med WebDAV (ansluts som
           nätverksenhet i Windows/macOS/Linux) och via en webbsida där man
           kan bläddra, ladda upp, ladda ner, radera och skapa mappar.
  * Wifi:  Upp till 6 sparade nätverk. Stickan ansluter automatiskt till det
           starkaste som finns tillgängligt. Hittas inget startas en egen
           accesspunkt (WiFi-USB-xxxx) så att den alltid går att nå.

  Så här hålls kortet helt
  ------------------------
  Två system får aldrig skriva till samma FAT-filsystem samtidigt. Därför:
  * När något skrivs via nätet "dras kortet ur" mot USB-värden (media
    not present), filen skrivs, och kortet "sätts i" igen några sekunder
    senare. Värden läser då om filsystemet och ser de nya filerna.
  * När USB-värden har skrivit monterar stickan om kortet innan nästa
    nätverksåtkomst, så att den ser värdens ändringar.
  * Skriver USB-värden just nu nekas nätverksskrivning (HTTP 423) tills
    den varit tyst i 1,5 s.

  Arduino IDE
  -----------
  Kort:                ESP32S3 Dev Module   (esp32-kärna 3.3 eller nyare,
                                             provkompilerad mot 4.0.0)
  USB Mode:            USB-OTG (TinyUSB)    <-- viktigt
  USB CDC On Boot:     Disabled (rekommenderas: stickan blir då ett rent
                       USB-minne, vilket maskiner/TV-apparater tål bäst.
                       Enabled fungerar också och ger seriell debug över USB,
                       men då syns även en COM-port.)
  Flash Size:          16MB (128Mb)
  Partition Scheme:    16M Flash (3MB APP/9.9MB FATFS)
  PSRAM:               Disabled
  Bibliotek:           Adafruit ST7735 and ST7789 Library (+ Adafruit GFX,
                       Adafruit BusIO som följer med)

  Uppladdning: håll in knappen på stickan medan du sätter i den (då dyker
  en COM-port upp), ladda upp, och dra sedan ur och sätt i stickan igen.

  SD-kort: FAT32 (exFAT stöds inte).

  Knappen: håll in ca 2 s för att tvinga igång accesspunkten.
           Håll in ca 12 s för att återställa admin-lösenordet till standard.

  Inloggning: inställningssidan kräver alltid användare "admin" och
  lösenordet DEFAULT_ADMIN_PASS (byt det på inställningssidan).
*/

#include <Arduino.h>

#if !SOC_USB_OTG_SUPPORTED || ARDUINO_USB_MODE
#error "Välj Tools -> USB Mode -> USB-OTG (TinyUSB) innan du kompilerar"
#endif

#include <WiFi.h>
#include <WiFiMulti.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <USB.h>
#include <USBMSC.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <time.h>
#include "esp_random.h"

// ------------------------------------------------------------------
// Inställningar
// ------------------------------------------------------------------
#define FW_NAME           "WiFi-USB NAS"
#define FW_VERSION        "1.0"
#define FW_CREDIT         "Utvecklad av SA7BNB, A. Isaksson 2026"
#define DEFAULT_HOSTNAME  "wifiusb"       // nås som http://wifiusb.local/
#define DEFAULT_AP_PASS   "wifiusb123"    // WPA2-nyckel för egna accesspunkten. BYT på inställningssidan!
#define ADMIN_USER        "admin"         // användarnamn för inställningssidan
#define DEFAULT_ADMIN_PASS "admin123"     // admin-lösenord från start. BYT på inställningssidan!
#define MAX_NETS          6               // antal sparade wifi-nät
#define SCREEN_ROTATION   1               // 1 eller 3 (vänd skärmen 180 grader)
#define BOOT_ANIMATION    1               // 1 = visa startanimation på skärmen, 0 = hoppa över
#define LED_BRIGHTNESS    3               // 0-31
#define TZ_INFO           "CET-1CEST,M3.5.0,M10.5.0/3"   // svensk tid, för filernas tidsstämplar

#define HOST_QUIET_MS     1500   // USB-värden måste ha varit tyst så här länge innan vi skriver
#define EJECT_MIN_MS      3000   // kortet hålls "urdraget" minst så här länge så att värden hinner märka det
#define REINSERT_IDLE_MS  1500   // väntetid efter sista nätverksskrivning innan kortet "sätts i" igen

// ------------------------------------------------------------------
// Pinnar på T-Dongle S3 (från LilyGos egna exempel)
// ------------------------------------------------------------------
#define PIN_BTN       0
#define PIN_LED_DI    40
#define PIN_LED_CI    39
#define PIN_TFT_CS    4
#define PIN_TFT_MOSI  3
#define PIN_TFT_SCLK  5
#define PIN_TFT_DC    2
#define PIN_TFT_RST   1
#define PIN_TFT_BL    38   // aktivt låg
#define PIN_SD_D0     14
#define PIN_SD_D1     17
#define PIN_SD_D2     21
#define PIN_SD_D3     18
#define PIN_SD_CLK    12
#define PIN_SD_CMD    16

// ------------------------------------------------------------------
// Globala objekt och tillstånd
// ------------------------------------------------------------------
struct Net {
  String ssid;
  String pass;
};

Preferences prefs;
WiFiMulti wifiMulti;
WebServer server(80);
USBMSC msc;
Adafruit_ST7735 tft(&SPI, PIN_TFT_CS, PIN_TFT_DC, PIN_TFT_RST);

Net nets[MAX_NETS];
int netCount = 0;
String cfgHost;
String cfgApPass;
String cfgAdminPass;      // admin-lösenord (inställningar kräver alltid inloggning)
bool cfgFileAuth = false; // true = även filerna kräver inloggning
bool cfgUsbRO = false;    // true = USB-värden får bara läsa

SemaphoreHandle_t sdMutex;
volatile bool sdOk = false;         // kortet är monterat
volatile bool ejected = false;      // kortet är "urdraget" mot USB-värden
volatile bool hostDirty = false;    // USB-värden har skrivit sedan vi senast monterade
volatile uint32_t lastHostWrite = 0;
uint32_t sdSectorSize = 512;
uint32_t sdSectorCount = 0;
uint64_t sdCardBytes = 0;
bool mscStarted = false;

uint32_t ejectedAt = 0;
uint32_t reinsertAt = 0;
bool reinsertPending = false;

bool apActive = false;
bool apForced = false;
String apSsid;
bool staUp = false;
uint32_t staDownSince = 0;
uint32_t lastWifiTry = 0;

// Tillstånd för pågående PUT (WebDAV) och formuläruppladdning (webbsidan)
File putFile;
String putPath;
int putStatus = 0;
bool putBegun = false;
File upFile;
String upPath;
String upErr;
bool upBegun = false;

// ------------------------------------------------------------------
// Texthjälp
// ------------------------------------------------------------------
String htmlEsc(const String &s) {
  String o;
  o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
  return o;
}

// Procentkodar en sökväg (behåller '/')
String urlEncodePath(const String &s) {
  static const char hex[] = "0123456789ABCDEF";
  String o;
  o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
      o += (char)c;
    } else {
      o += '%';
      o += hex[c >> 4];
      o += hex[c & 15];
    }
  }
  return o;
}

// Avkodar %XX i en sökväg ('+' lämnas orört, till skillnad från formulärdata)
String pathDecode(const String &s) {
  String o;
  o.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '%' && i + 2 < s.length() && isxdigit((uint8_t)s[i + 1]) && isxdigit((uint8_t)s[i + 2])) {
      char h[3] = { s[i + 1], s[i + 2], 0 };
      o += (char)strtol(h, NULL, 16);
      i += 2;
    } else {
      o += c;
    }
  }
  return o;
}

bool pathValid(const String &p) {
  if (!p.startsWith("/") || p.length() > 240) return false;
  if (p.indexOf('\\') >= 0 || p.indexOf("//") >= 0) return false;
  for (size_t i = 0; i < p.length(); i++) {
    if ((uint8_t)p[i] < 0x20) return false;
  }
  if (p.indexOf("/../") >= 0 || p.endsWith("/..")) return false;
  if (p.indexOf("/./") >= 0 || p.endsWith("/.")) return false;
  return true;
}

// URI -> sökväg på kortet ("/" eller "/mapp/fil", utan avslutande snedstreck)
String normPath(const String &uri) {
  String p = pathDecode(uri);
  if (!p.startsWith("/")) p = "/" + p;
  while (p.length() > 1 && p.endsWith("/")) p.remove(p.length() - 1);
  return p;
}

String parentOf(const String &p) {
  int i = p.lastIndexOf('/');
  return i <= 0 ? String("/") : p.substring(0, i);
}

String baseName(const String &p) {
  return p.substring(p.lastIndexOf('/') + 1);
}

String joinPath(const String &dir, const String &name) {
  return dir == "/" ? "/" + name : dir + "/" + name;
}

String fmtSize(uint64_t b) {
  char buf[24];
  if (b < 1024ULL) snprintf(buf, sizeof(buf), "%u B", (unsigned)b);
  else if (b < 1024ULL * 1024) snprintf(buf, sizeof(buf), "%.1f kB", b / 1024.0);
  else if (b < 1024ULL * 1024 * 1024) snprintf(buf, sizeof(buf), "%.1f MB", b / 1048576.0);
  else snprintf(buf, sizeof(buf), "%.2f GB", b / 1073741824.0);
  return String(buf);
}

String fmtLocal(time_t t) {
  struct tm tmv;
  localtime_r(&t, &tmv);
  char buf[24];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
  return String(buf);
}

String httpDate(time_t t) {
  struct tm tmv;
  gmtime_r(&t, &tmv);
  char buf[40];
  strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S GMT", &tmv);
  return String(buf);
}

String isoDate(time_t t) {
  struct tm tmv;
  gmtime_r(&t, &tmv);
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
  return String(buf);
}

const char *mimeFor(const String &name) {
  String n = name;
  n.toLowerCase();
  if (n.endsWith(".htm") || n.endsWith(".html")) return "text/html";
  if (n.endsWith(".txt") || n.endsWith(".log") || n.endsWith(".ini") || n.endsWith(".csv")) return "text/plain";
  if (n.endsWith(".jpg") || n.endsWith(".jpeg")) return "image/jpeg";
  if (n.endsWith(".png")) return "image/png";
  if (n.endsWith(".gif")) return "image/gif";
  if (n.endsWith(".pdf")) return "application/pdf";
  if (n.endsWith(".json")) return "application/json";
  if (n.endsWith(".mp3")) return "audio/mpeg";
  if (n.endsWith(".mp4")) return "video/mp4";
  return "application/octet-stream";
}

// ------------------------------------------------------------------
// RGB-LED (APA102, bit-bangad - behöver inget bibliotek)
// ------------------------------------------------------------------
void ledByte(uint8_t v) {
  for (int i = 7; i >= 0; i--) {
    digitalWrite(PIN_LED_DI, (v >> i) & 1);
    digitalWrite(PIN_LED_CI, HIGH);
    digitalWrite(PIN_LED_CI, LOW);
  }
}

void ledSet(uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 0; i < 4; i++) ledByte(0x00);   // startram
  ledByte(0xE0 | (LED_BRIGHTNESS & 0x1F));
  ledByte(b);
  ledByte(g);
  ledByte(r);
  for (int i = 0; i < 4; i++) ledByte(0xFF);   // slutram
}

// ------------------------------------------------------------------
// Skärm och LED visar aktuellt läge
// ------------------------------------------------------------------
void updateIndicators() {
  static String lastSig;
  String l1, l2, l3, l4;
  bool wifiOk = WiFi.status() == WL_CONNECTED;

  if (wifiOk) {
    l1 = "WiFi: " + WiFi.SSID();
    l2 = "IP: " + WiFi.localIP().toString();
  } else if (apActive) {
    l1 = "AP: " + apSsid;
    l2 = "IP: " + WiFi.softAPIP().toString();
  } else {
    l1 = "WiFi: soker...";
    l2 = "";
  }
  l3 = cfgHost + ".local";
  if (!sdOk) l4 = "Inget SD-kort!";
  else if (ejected) l4 = "USB: urkopplad, skriver";
  else if (cfgUsbRO) l4 = "USB: aktiv (skrivskydd)";
  else l4 = "USB: aktiv";

  String sig = l1 + "|" + l2 + "|" + l3 + "|" + l4;
  if (sig == lastSig) return;
  lastSig = sig;

  // LED: röd = inget kort, blå = nätet skriver, gul = bara egen AP, grön = allt normalt
  if (!sdOk) ledSet(255, 0, 0);
  else if (ejected) ledSet(0, 0, 255);
  else if (!wifiOk) ledSet(255, 160, 0);
  else ledSet(0, 255, 0);

  tft.fillScreen(ST77XX_BLACK);
  tft.fillRect(0, 0, 160, 13, ST77XX_BLUE);
  tft.setTextColor(ST77XX_WHITE);
  tft.setCursor(3, 3);
  tft.print(FW_NAME);
  if (sdOk) {
    String sz = fmtSize(sdCardBytes);
    tft.setCursor(157 - 6 * (int)sz.length(), 3);
    tft.print(sz);
  }
  tft.setTextColor(ST77XX_WHITE);
  tft.setCursor(2, 18);
  tft.print(l1.substring(0, 26));
  tft.setTextColor(ST77XX_YELLOW);
  tft.setCursor(2, 32);
  tft.print(l2);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(2, 46);
  tft.print(l3.substring(0, 26));
  tft.setTextColor(!sdOk ? ST77XX_RED : (ejected ? ST77XX_ORANGE : ST77XX_GREEN));
  tft.setCursor(2, 64);
  tft.print(l4);
}

// ------------------------------------------------------------------
// SD-kort och USB-minne (MSC)
// ------------------------------------------------------------------
bool mountCard() {
  SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, PIN_SD_D1, PIN_SD_D2, PIN_SD_D3);
  if (!SD_MMC.begin("/sdcard", false)) return false;   // false = 4-bitarsläge
  int ss = SD_MMC.sectorSize();
  int sc = SD_MMC.numSectors();
  if (ss <= 0 || sc <= 0) return false;
  sdSectorSize = ss;
  sdSectorCount = sc;
  sdCardBytes = SD_MMC.cardSize();
  return true;
}

// Monterar om kortet så att vi ser det USB-värden har skrivit.
void remountCard() {
  xSemaphoreTake(sdMutex, portMAX_DELAY);
  hostDirty = false;
  SD_MMC.end();
  sdOk = mountCard();
  xSemaphoreGive(sdMutex);
}

// Anropas före varje filåtkomst från nätet.
void refreshFsView() {
  if (!hostDirty) return;
  if (!ejected && millis() - lastHostWrite < HOST_QUIET_MS) return;   // värden skriver fortfarande
  remountCard();
}

// USB-värden läser sektorer (körs i USB-tråden)
static int32_t mscRead(uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
  (void)offset;
  if (!sdOk || ejected) return -1;
  if (xSemaphoreTake(sdMutex, pdMS_TO_TICKS(4000)) != pdTRUE) return -1;
  int32_t result = (int32_t)bufsize;
  if (!sdOk) {
    result = -1;
  } else {
    uint32_t n = bufsize / sdSectorSize;
    for (uint32_t i = 0; i < n; i++) {
      if (!SD_MMC.readRAW((uint8_t *)buffer + i * sdSectorSize, lba + i)) {
        result = -1;
        break;
      }
    }
  }
  xSemaphoreGive(sdMutex);
  return result;
}

// USB-värden skriver sektorer (körs i USB-tråden)
static int32_t mscWrite(uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
  (void)offset;
  if (!sdOk || ejected || cfgUsbRO) return -1;
  if (xSemaphoreTake(sdMutex, pdMS_TO_TICKS(4000)) != pdTRUE) return -1;
  int32_t result = (int32_t)bufsize;
  if (!sdOk || ejected) {
    result = -1;
  } else {
    uint32_t n = bufsize / sdSectorSize;
    for (uint32_t i = 0; i < n; i++) {
      if (!SD_MMC.writeRAW(buffer + i * sdSectorSize, lba + i)) {
        result = -1;
        break;
      }
    }
    hostDirty = true;
    lastHostWrite = millis();
  }
  xSemaphoreGive(sdMutex);
  return result;
}

static bool mscStartStop(uint8_t power_condition, bool start, bool load_eject) {
  (void)power_condition;
  (void)start;
  (void)load_eject;
  return true;
}

bool hostBusy() {
  return hostDirty && (millis() - lastHostWrite < HOST_QUIET_MS);
}

// Börja skriva från nätet: "dra ur" kortet mot USB-värden först.
bool beginWrite() {
  if (!sdOk) return false;
  if (!ejected) {
    if (hostBusy()) return false;
    ejected = true;                 // USB-tråden vägrar nya kommandon direkt
    if (mscStarted) msc.mediaPresent(false);
    ejectedAt = millis();
    delay(150);                     // låt ett ev. pågående USB-kommando bli klart
    updateIndicators();
  }
  reinsertPending = false;
  if (hostDirty) remountCard();     // se värdens senaste ändringar innan vi skriver
  return sdOk;
}

// Klart att skriva: schemalägg att kortet "sätts i" igen.
void endWrite() {
  uint32_t now = millis();
  uint32_t t = now + REINSERT_IDLE_MS;
  if ((int32_t)(ejectedAt + EJECT_MIN_MS - t) > 0) t = ejectedAt + EJECT_MIN_MS;
  reinsertAt = t;
  reinsertPending = true;
}

void serviceReinsert() {
  if (!ejected || !reinsertPending) return;
  if ((int32_t)(millis() - reinsertAt) < 0) return;
  reinsertPending = false;
  if (!sdOk) return;
  ejected = false;
  if (mscStarted) msc.mediaPresent(true);
  updateIndicators();
}

void safeRestart() {
  ejected = true;
  if (mscStarted) msc.mediaPresent(false);
  delay(800);
  xSemaphoreTake(sdMutex, portMAX_DELAY);
  sdOk = false;
  SD_MMC.end();
  xSemaphoreGive(sdMutex);
  ESP.restart();
}

// ------------------------------------------------------------------
// Filhjälp
// ------------------------------------------------------------------
bool isDir(const String &p) {
  File f = SD_MMC.open(p);
  if (!f) return false;
  bool d = f.isDirectory();
  f.close();
  return d;
}

// Raderar fil eller hel mapp
bool rmTree(const String &p, int depth) {
  File f = SD_MMC.open(p);
  if (!f) return false;
  if (!f.isDirectory()) {
    f.close();
    return SD_MMC.remove(p);
  }
  if (depth > 12) {
    f.close();
    return false;
  }
  while (true) {
    File c = f.openNextFile();
    if (!c) break;
    String cp = joinPath(p, c.name());
    c.close();
    if (!rmTree(cp, depth + 1)) {
      f.close();
      return false;
    }
    f.rewindDirectory();
    yield();
  }
  f.close();
  return SD_MMC.rmdir(p);
}

bool copyFile(const String &src, const String &dst) {
  static uint8_t buf[4096];
  File in = SD_MMC.open(src, FILE_READ);
  if (!in) return false;
  File out = SD_MMC.open(dst, FILE_WRITE);
  if (!out) {
    in.close();
    return false;
  }
  bool ok = true;
  while (true) {
    int n = in.read(buf, sizeof(buf));
    if (n <= 0) break;
    if (out.write(buf, n) != (size_t)n) {
      ok = false;
      break;
    }
    yield();
  }
  in.close();
  out.close();
  if (!ok) SD_MMC.remove(dst);
  return ok;
}

// ------------------------------------------------------------------
// Sparade inställningar
// ------------------------------------------------------------------
void loadConfig() {
  prefs.begin("wifiusb", false);
  netCount = constrain(prefs.getInt("n", 0), 0, MAX_NETS);
  for (int i = 0; i < netCount; i++) {
    nets[i].ssid = prefs.getString(("s" + String(i)).c_str(), "");
    nets[i].pass = prefs.getString(("p" + String(i)).c_str(), "");
  }
  cfgHost = prefs.getString("host", DEFAULT_HOSTNAME);
  cfgApPass = prefs.getString("appw", DEFAULT_AP_PASS);
  cfgAdminPass = prefs.getString("admpw", DEFAULT_ADMIN_PASS);
  if (cfgAdminPass.length() == 0) cfgAdminPass = DEFAULT_ADMIN_PASS;
  cfgFileAuth = prefs.getBool("fauth", false);
  cfgUsbRO = prefs.getBool("usbro", false);
  if (cfgHost.length() == 0) cfgHost = DEFAULT_HOSTNAME;
  if (cfgApPass.length() < 8) cfgApPass = DEFAULT_AP_PASS;
}

void saveNets() {
  prefs.putInt("n", netCount);
  for (int i = 0; i < netCount; i++) {
    prefs.putString(("s" + String(i)).c_str(), nets[i].ssid);
    prefs.putString(("p" + String(i)).c_str(), nets[i].pass);
  }
}

// ------------------------------------------------------------------
// Wifi: flera sparade nät, egen accesspunkt som reserv
// ------------------------------------------------------------------
void startAP() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apSsid.c_str(), cfgApPass.c_str());
  apActive = true;
  Serial.printf("AP startad: %s  IP %s\n", apSsid.c_str(), WiFi.softAPIP().toString().c_str());
}

void stopAP() {
  if (!apActive) return;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;
}

void serviceWifi() {
  uint32_t now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (!staUp) {
      staUp = true;
      Serial.printf("Ansluten till %s  IP %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
      configTzTime(TZ_INFO, "pool.ntp.org", "time.google.com");
    }
    if (apActive && !apForced && WiFi.softAPgetStationNum() == 0) stopAP();
    return;
  }
  if (staUp) {
    staUp = false;
    staDownSince = now;
  }
  if (!apActive && now - staDownSince > 20000) startAP();
  if (netCount == 0 || ejected) return;
  if (apActive && WiFi.softAPgetStationNum() > 0) return;   // stör inte den som är inne och konfigurerar
  if (now - lastWifiTry < 20000) return;
  lastWifiTry = now;
  wifiMulti.run(6000);   // söker och ansluter till det starkaste sparade nätet
}

void serviceButton() {
  static uint8_t held = 0;
  if (digitalRead(PIN_BTN) == LOW) {
    if (held < 255) held++;
    if (held == 4) {   // ca 2 s (anropas 2 ggr/s)
      apForced = true;
      startAP();
    }
    if (held == 24) {  // ca 12 s: återställ admin-lösenordet (kräver att man har stickan i handen)
      prefs.putString("admpw", DEFAULT_ADMIN_PASS);
      prefs.putBool("fauth", false);
      safeRestart();
    }
  } else {
    held = 0;
  }
}

// ------------------------------------------------------------------
// Webbsidor: gemensamma delar
// ------------------------------------------------------------------
static const char PAGE_HEAD[] PROGMEM = R"HTML(<!doctype html><html lang="sv"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>WiFi-USB NAS</title><style>
:root{--bg:#fff;--side:#15171a;--ink:#1b1e22;--mut:#6c737d;--line:#e7e9ec;--hov:#f5f6f7;--fld:#fff;--acc:#1b1e22;--accink:#fff;--ok:#2fbf71;--wrn:#e0a100;--bad:#c93a3a;--lnk:#0b63c9}
@media(prefers-color-scheme:dark){:root{--bg:#1b1d21;--side:#111214;--ink:#eceef0;--mut:#99a1ab;--line:#2d3036;--hov:#24272c;--fld:#15171a;--acc:#eceef0;--accink:#15171a;--bad:#ff7b7b;--lnk:#7db4ff}}
*{box-sizing:border-box}
html{-webkit-text-size-adjust:100%}
body{margin:0;font:14px/1.5 ui-sans-serif,system-ui,"Segoe UI Variable Text","Segoe UI",Roboto,"Helvetica Neue",sans-serif;color:var(--ink);background:var(--bg);font-variant-numeric:tabular-nums}
a{color:inherit;text-decoration:none}
.app{display:grid;grid-template-columns:232px 1fr;min-height:100vh;background:linear-gradient(to right,var(--side) 232px,var(--bg) 232px)}
aside{background:var(--side);color:#e9ebee;display:flex;flex-direction:column;padding:22px 14px;position:sticky;top:0;height:100vh}
.brand{display:flex;align-items:center;gap:10px;font-weight:600;font-size:15px;letter-spacing:-.01em;padding:0 8px 22px}
.brand svg{width:28px;height:28px}
nav{display:flex;flex-direction:column;gap:2px}
nav a{display:flex;align-items:center;gap:10px;padding:8px 10px;border-radius:7px;color:#b3b9c2}
nav a svg{width:18px;height:18px}
nav a:hover{color:#fff;background:#ffffff12}
nav a.on{color:#fff;background:#ffffff1c}
.dev{margin-top:auto;padding:14px 8px 0;border-top:1px solid #ffffff1f;font-size:12.5px;color:#9aa1ab;line-height:1.75}
.dev b{display:block;color:#fff;font-weight:600;font-size:13px}
.dot{display:inline-block;width:7px;height:7px;border-radius:50%;background:var(--ok);margin-right:7px;vertical-align:1px}
.dot.w{background:var(--wrn)}
main{padding:34px 44px 26px;max-width:1040px;width:100%;display:flex;flex-direction:column;min-width:0}
.top{display:flex;align-items:flex-end;gap:16px;flex-wrap:wrap;margin-bottom:24px}
.top>div:first-child{flex:1;min-width:0}
.crumb{color:var(--mut);font-size:13px;margin-bottom:2px}
.crumb a:hover{color:var(--ink)}
.crumb i{font-style:normal;margin:0 6px;opacity:.6}
h1{font-size:24px;line-height:1.2;font-weight:600;letter-spacing:-.02em;margin:0;overflow-wrap:anywhere}
.acts{display:flex;gap:8px;align-items:center}
button,summary.b{font:inherit;font-weight:500;height:34px;padding:0 14px;border:1px solid var(--line);border-radius:7px;background:var(--bg);color:var(--ink);cursor:pointer;display:inline-flex;align-items:center;gap:7px}
button:hover,summary.b:hover{background:var(--hov)}
button.p{background:var(--acc);border-color:var(--acc);color:var(--accink)}
button.p:hover{background:var(--acc);opacity:.86}
button:disabled{opacity:.6;cursor:default}
button svg{width:16px;height:16px}
button.x{border:0;background:none;height:30px;width:30px;padding:0;justify-content:center;color:var(--mut);opacity:0}
tr:hover button.x,button.x:focus-visible,.net button.x{opacity:1}
button.x:hover{color:var(--bad);background:none}
:focus-visible{outline:2px solid var(--lnk);outline-offset:2px}
details.pop{position:relative}
summary.b{list-style:none}
summary.b::-webkit-details-marker{display:none}
details.pop form{position:absolute;right:0;top:40px;z-index:5;background:var(--bg);border:1px solid var(--line);border-radius:9px;padding:10px;display:flex;gap:8px;box-shadow:0 8px 28px #0000001f;width:290px}
table{width:100%;border-collapse:collapse}
th{font-weight:500;color:var(--mut);font-size:12.5px;text-align:left;padding:0 10px 8px;border-bottom:1px solid var(--line)}
td{padding:0 10px;height:46px;border-bottom:1px solid var(--line)}
tbody tr:hover{background:var(--hov)}
.r{text-align:right;white-space:nowrap}
.mut{color:var(--mut)}
.n a{display:flex;align-items:center;gap:12px;font-weight:500;overflow-wrap:anywhere;min-height:46px}
.ic{flex:none;width:20px;height:20px;color:var(--mut)}
.ic.d{color:var(--ink)}
.w1{width:1%}
.empty{padding:56px 0;text-align:center;color:var(--mut)}
input[type=text],input[type=password]{font:inherit;height:34px;padding:0 10px;border:1px solid var(--line);border-radius:7px;background:var(--fld);color:var(--ink);width:100%;max-width:320px}
input[type=text]:focus,input[type=password]:focus{outline:2px solid var(--lnk);outline-offset:-1px;border-color:transparent}
input[type=checkbox]{width:16px;height:16px;accent-color:var(--acc);margin:0;flex:none}
.sec{display:grid;grid-template-columns:250px 1fr;gap:12px 44px;padding:26px 0;border-top:1px solid var(--line)}
.sec h2{font-size:15px;font-weight:600;margin:0 0 4px}
.sec>div:first-child p{margin:0;color:var(--mut);font-size:13px}
label{display:block;font-weight:500;margin:16px 0 6px}
label:first-child{margin-top:0}
label.c{display:flex;gap:9px;align-items:center;font-weight:400;margin:16px 0 0}
.hint{color:var(--mut);font-size:13px;margin:6px 0 0}
.lnk{color:var(--lnk)}
.lnk:hover{text-decoration:underline}
.net{display:flex;align-items:center;height:42px;border-bottom:1px solid var(--line);gap:10px}
.net>span:first-child{flex:1;font-weight:500;overflow-wrap:anywhere}
.note{border-left:3px solid var(--wrn);padding:9px 14px;margin:0 0 22px;background:var(--hov)}
dl{display:grid;grid-template-columns:max-content 1fr;gap:8px 28px;margin:0 0 18px}
dt{color:var(--mut)}
dd{margin:0}
code{font:12.5px ui-monospace,Consolas,monospace;background:var(--hov);padding:2px 6px;border-radius:4px}
.pb{position:fixed;left:0;top:0;right:0;height:3px;z-index:9}
.pb i{display:block;height:100%;width:0;background:var(--lnk);transition:width .2s}
.ov{position:fixed;inset:0;z-index:8;display:none;align-items:center;justify-content:center;background:#15171ad9;color:#fff;font-size:18px;font-weight:500}
.ov.on{display:flex}
footer{margin-top:auto;padding-top:36px;display:flex;justify-content:space-between;gap:6px 16px;flex-wrap:wrap;color:var(--mut);font-size:12.5px}
@media(max-width:760px){.app{display:block;background:var(--bg)}aside{position:static;height:auto;flex-direction:row;align-items:center;padding:10px 12px}.brand{padding:0 4px}nav{flex-direction:row;margin-left:auto}nav a svg{display:none}.dev{display:none}main{padding:22px 16px}.hm{display:none}.sec{grid-template-columns:1fr;gap:12px}button.x{opacity:1}h1{font-size:20px}details.pop form{right:auto;left:0}}
</style></head><body>
<svg width="0" height="0" style="position:absolute"><symbol id="i-d" viewBox="0 0 24 24"><path fill="currentColor" d="M3 6.5A2.5 2.5 0 0 1 5.5 4h3.6c.7 0 1.3.3 1.8.8L12.1 6h6.4A2.5 2.5 0 0 1 21 8.5v9a2.5 2.5 0 0 1-2.5 2.5h-13A2.5 2.5 0 0 1 3 17.5z"/></symbol>
<symbol id="i-f" viewBox="0 0 24 24"><path fill="none" stroke="currentColor" stroke-width="1.6" stroke-linejoin="round" d="M6.5 3.5h7l4 4v12a1 1 0 0 1-1 1h-10a1 1 0 0 1-1-1v-15a1 1 0 0 1 1-1zM13.5 3.5v4h4"/></symbol>
<symbol id="i-x" viewBox="0 0 24 24"><path fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" d="M5 7h14M10 7V5h4v2M7 7l1 12h8l1-12M10.5 10.5v5M13.5 10.5v5"/></symbol>
<symbol id="i-u" viewBox="0 0 24 24"><path fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" d="M12 16V5m0 0-4 4m4-4 4 4M5 19h14"/></symbol>
<symbol id="i-s" viewBox="0 0 24 24"><g fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><path d="M4 7h9M19 7h1M4 17h1M11 17h9"/><circle cx="16" cy="7" r="2.6"/><circle cx="8" cy="17" r="2.6"/></g></symbol></svg>
<div class="app"><aside><a class="brand" href="/"><svg viewBox="0 0 28 28"><rect width="28" height="28" rx="7" fill="#fff"/><rect x="6" y="15" width="16" height="7" rx="2" fill="#15171a"/><circle cx="10" cy="18.5" r="1.3" fill="#2fbf71"/><path d="M9.5 11a6.4 6.4 0 0 1 9 0M11.8 13.2a3.1 3.1 0 0 1 4.4 0" fill="none" stroke="#15171a" stroke-width="1.7" stroke-linecap="round"/></svg>WiFi-USB NAS</a>
)HTML";

// (vanliga strängar i stället för råsträng, så att Arduino inte misstar JavaScript för C-funktioner)
static const char PAGE_UPJS[] PROGMEM =
  "<script>(()=>{const f=document.getElementById('up'),fi=document.getElementById('fi'),ub=document.getElementById('ub'),"
  "pb=document.getElementById('pb'),pi=document.getElementById('pi'),ov=document.getElementById('ov');let n=0;"
  "const done=m=>{pb.hidden=true;pi.style.width=0;ub.disabled=false;ub.lastChild.textContent='Ladda upp';alert(m)};"
  "const send=files=>{if(!files.length)return;const d=new FormData();for(const x of files)d.append('f',x,x.name);"
  "const r=new XMLHttpRequest();r.open('POST',f.action);pb.hidden=false;ub.disabled=true;ub.lastChild.textContent='Laddar upp';"
  "r.upload.onprogress=e=>{if(e.lengthComputable)pi.style.width=(100*e.loaded/e.total)+'%'};"
  "r.onload=()=>{if(r.status<400)location.reload();else done('Uppladdningen nekades. Datorn som stickan sitter i skriver till kortet just nu. Försök igen om en stund.')};"
  "r.onerror=()=>done('Uppladdningen misslyckades.');r.send(d)};"
  "ub.onclick=()=>fi.click();fi.onchange=()=>send(fi.files);"
  "const hasF=e=>e.dataTransfer&&[...e.dataTransfer.types].includes('Files');"
  "addEventListener('dragenter',e=>{if(hasF(e)){e.preventDefault();n++;ov.classList.add('on')}});"
  "addEventListener('dragover',e=>{if(hasF(e))e.preventDefault()});"
  "addEventListener('dragleave',e=>{if(hasF(e)&&--n<=0){n=0;ov.classList.remove('on')}});"
  "addEventListener('drop',e=>{if(hasF(e)){e.preventDefault();n=0;ov.classList.remove('on');send(e.dataTransfer.files)}});"
  "})();</script>";

// Filåtkomst (webbsidans fillista och WebDAV): inloggning bara om det är påslaget
bool authOk() {
  if (!cfgFileAuth) return true;
  return server.authenticate(ADMIN_USER, cfgAdminPass.c_str());
}

bool requireAuth() {
  if (authOk()) return true;
  server.requestAuthentication(BASIC_AUTH, FW_NAME);
  return false;
}

// Inställningar (wifi-nät, namn, lösenord, omstart): kräver ALLTID admin-inloggning
bool requireAdmin() {
  if (server.authenticate(ADMIN_USER, cfgAdminPass.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, FW_NAME " admin");
  return false;
}

String myAddress() {
  if (WiFi.status() == WL_CONNECTED) return WiFi.localIP().toString();
  return WiFi.softAPIP().toString();
}

// nav: 1 = Filer markerad, 2 = Inställningar markerad, 0 = ingen
void beginPage(int code, int nav) {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(code, "text/html; charset=utf-8", "");
  server.sendContent_P(PAGE_HEAD);

  String s = "<nav><a href=\"/\"";
  s += nav == 1 ? " class=\"on\"" : "";
  s += "><svg><use href=\"#i-d\"/></svg>Filer</a><a href=\"/_sys/settings\"";
  s += nav == 2 ? " class=\"on\"" : "";
  s += "><svg><use href=\"#i-s\"/></svg>Inställningar</a></nav>";

  // Enhetsstatus längst ner i sidomenyn
  s += "<div class=\"dev\"><b>" + htmlEsc(cfgHost) + ".local</b><span class=\"dot";
  s += (ejected || !sdOk) ? " w" : "";
  s += "\"></span>";
  if (!sdOk) s += "Inget SD-kort";
  else if (ejected) s += "USB tillfälligt urkopplat";
  else if (cfgUsbRO) s += "USB aktivt, skrivskyddat";
  else s += "USB-minne aktivt";
  s += "<br>";
  if (sdOk) s += "Kort " + fmtSize(sdCardBytes) + "<br>";
  if (WiFi.status() == WL_CONNECTED) s += htmlEsc(WiFi.SSID()) + ", " + String(WiFi.RSSI()) + " dBm<br>";
  else s += "Accesspunkt " + htmlEsc(apSsid) + "<br>";
  s += myAddress() + "</div></aside><main>";
  server.sendContent(s);
}

void endPage() {
  server.sendContent("<footer><span>" FW_NAME ", version " FW_VERSION "</span><span>" FW_CREDIT "</span></footer></main></div></body></html>");
  server.sendContent("");
}

void sendMsg(int code, const String &msg, const String &backUrl) {
  beginPage(code, 0);
  String s = "<div class=\"top\"><div><h1>";
  s += code >= 400 ? "Det gick inte" : "Klart";
  s += "</h1></div></div><p style=\"font-size:15px;max-width:60ch;margin:0 0 18px\">" + htmlEsc(msg) + "</p>";
  if (backUrl.length()) s += "<p style=\"margin:0\"><a class=\"lnk\" href=\"" + htmlEsc(backUrl) + "\">Tillbaka</a></p>";
  server.sendContent(s);
  endPage();
}

void redirectTo(const String &url) {
  server.sendHeader("Location", url);
  server.send(303, "text/plain", "");
}

String dirUrl(const String &path) {
  return path == "/" ? String("/") : urlEncodePath(path) + "/";
}

// ------------------------------------------------------------------
// Webbsida: mapplistning
// ------------------------------------------------------------------
void sendDirPage(const String &path) {
  File dir = SD_MMC.open(path);
  if (!dir || !dir.isDirectory()) {
    sendMsg(404, "Mappen finns inte.", "/");
    return;
  }
  beginPage(200, 1);

  // Rubrik: sökväg till överliggande mappar + aktuell mapp
  String s = "<div class=\"top\"><div>";
  if (path != "/") {
    s += "<div class=\"crumb\"><a href=\"/\">Filer</a>";
    String parent = parentOf(path);
    String acc;
    int start = 1;
    while (start < (int)parent.length()) {
      int end = parent.indexOf('/', start);
      if (end < 0) end = parent.length();
      String part = parent.substring(start, end);
      acc += "/" + part;
      s += "<i>/</i><a href=\"" + dirUrl(acc) + "\">" + htmlEsc(part) + "</a>";
      start = end + 1;
    }
    s += "<i>/</i></div><h1>" + htmlEsc(baseName(path)) + "</h1>";
  } else {
    s += "<h1>Filer</h1>";
  }
  s += "</div><div class=\"acts\"><details class=\"pop\"><summary class=\"b\">Ny mapp</summary><form method=\"post\" action=\"/_sys/mkdir\">";
  s += "<input type=\"hidden\" name=\"dir\" value=\"" + htmlEsc(path) + "\"><input type=\"text\" name=\"name\" maxlength=\"60\" placeholder=\"Mappnamn\" required><button class=\"p\">Skapa</button></form></details>";
  s += "<button class=\"p\" id=\"ub\" type=\"button\"><svg><use href=\"#i-u\"/></svg><span>Ladda upp</span></button></div></div>";
  if (hostBusy()) {
    s += "<div class=\"note\">Datorn som stickan sitter i skriver till kortet just nu. Listan kan vara inaktuell, och uppladdning går först när den är klar.</div>";
  }
  s += "<table><thead><tr><th>Namn</th><th class=\"r\">Storlek</th><th class=\"r hm\">Ändrad</th><th class=\"w1\"></th></tr></thead><tbody>";
  server.sendContent(s);
  s = "";

  int count = 0;
  while (true) {
    File f = dir.openNextFile();
    if (!f) break;
    String name = f.name();
    String full = joinPath(path, name);
    bool d = f.isDirectory();
    s += "<tr><td class=\"n\"><a href=\"";
    s += d ? dirUrl(full) : urlEncodePath(full);
    s += d ? "\"><svg class=\"ic d\"><use href=\"#i-d\"/></svg>" : "\"><svg class=\"ic\"><use href=\"#i-f\"/></svg>";
    s += htmlEsc(name) + "</a></td><td class=\"r mut\">";
    s += d ? String("") : fmtSize(f.size());
    s += "</td><td class=\"r mut hm\">" + fmtLocal(f.getLastWrite()) + "</td><td class=\"r\">";
    s += "<form method=\"post\" action=\"/_sys/delete\" onsubmit=\"return confirm('Radera ' + this.dataset.n + '?')\" data-n=\"" + htmlEsc(name) + "\">";
    s += "<input type=\"hidden\" name=\"path\" value=\"" + htmlEsc(full) + "\"><button class=\"x\" title=\"Radera\" aria-label=\"Radera\"><svg><use href=\"#i-x\"/></svg></button></form></td></tr>";
    f.close();
    count++;
    if (s.length() > 1800) {
      server.sendContent(s);
      s = "";
    }
  }
  dir.close();
  s += "</tbody></table>";
  if (count == 0) s += "<div class=\"empty\">Mappen är tom. Släpp filer här eller välj Ladda upp.</div>";
  s += "<p class=\"hint\" style=\"margin-top:20px\">Nätverksenhet i Windows: <code>net use Z: http://" + myAddress() + "/</code></p>";

  // Uppladdning: dold filväljare, förloppslinje och släpp-yta över hela sidan
  s += "<form id=\"up\" method=\"post\" enctype=\"multipart/form-data\" action=\"" + dirUrl(path) + "\" hidden><input type=\"file\" name=\"f\" id=\"fi\" multiple></form>";
  s += "<noscript><form method=\"post\" enctype=\"multipart/form-data\" action=\"" + dirUrl(path) + "\"><input type=\"file\" name=\"f\" multiple> <button>Ladda upp</button></form></noscript>";
  s += "<div class=\"pb\" id=\"pb\" hidden><i id=\"pi\"></i></div><div class=\"ov\" id=\"ov\">Släpp filerna för att ladda upp</div>";
  server.sendContent(s);
  server.sendContent_P(PAGE_UPJS);
  endPage();
}

// ------------------------------------------------------------------
// Webbsida: inställningar (kräver alltid admin)
// ------------------------------------------------------------------
void handleSettings() {
  if (!requireAdmin()) return;

  // Sökning efter nät görs innan sidan skickas (tar några sekunder).
  // scanN: -3 = ingen sökning begärd, < 0 = misslyckades, annars antal funna nät
  int scanN = -3;
  if (server.hasArg("scan")) {
    WiFi.scanDelete();
    scanN = WiFi.scanNetworks();
    if (scanN < 0) {   // upptaget, t.ex. mitt i ett anslutningsförsök: vänta och prova en gång till
      delay(1500);
      WiFi.scanDelete();
      scanN = WiFi.scanNetworks();
    }
  }

  beginPage(200, 2);
  String s = "<div class=\"top\"><div><h1>Inställningar</h1></div></div>";
  if (cfgAdminPass == DEFAULT_ADMIN_PASS) {
    s += "<div class=\"note\">Standardlösenordet används fortfarande. Byt admin-lösenord under Säkerhet.</div>";
  }

  // Wifi-nät
  s += "<div class=\"sec\" id=\"wifi\"><div><h2>Wifi-nät</h2><p>Stickan ansluter automatiskt till det starkaste sparade nätet inom räckhåll. Upp till " + String(MAX_NETS) + " nät kan sparas.</p></div><div>";
  for (int i = 0; i < netCount; i++) {
    bool cur = WiFi.status() == WL_CONNECTED && WiFi.SSID() == nets[i].ssid;
    s += "<div class=\"net\"><span>" + htmlEsc(nets[i].ssid) + "</span>";
    if (cur) s += "<span class=\"mut\"><span class=\"dot\"></span>Ansluten</span>";
    s += "<form method=\"post\" action=\"/_sys/delnet\" onsubmit=\"return confirm('Ta bort nätet? Stickan startar om.')\"><input type=\"hidden\" name=\"i\" value=\"" + String(i) + "\">";
    s += "<button class=\"x\" title=\"Ta bort\" aria-label=\"Ta bort\"><svg><use href=\"#i-x\"/></svg></button></form></div>";
  }
  server.sendContent(s);
  s = "";
  if (netCount < MAX_NETS) {
    s += "<form method=\"post\" action=\"/_sys/addnet\" style=\"margin-top:18px\"><label>Nätverksnamn</label><input type=\"text\" name=\"ssid\" id=\"ss\" maxlength=\"32\" required>";
    s += "<p class=\"hint\"><a class=\"lnk\" href=\"/_sys/settings?scan=1#wifi\" onclick=\"this.textContent='Söker, vänta några sekunder'\">Sök efter nät i närheten</a></p>";
    if (scanN > 0) {
      // Lista funna nät (starkast först, dubbletter och dolda nät hoppas över)
      int shown = 0;
      for (int i = 0; i < scanN && shown < 15; i++) {
        String ssid = WiFi.SSID(i);
        if (ssid.length() == 0) continue;
        bool dup = false;
        for (int j = 0; j < i; j++) {
          if (WiFi.SSID(j) == ssid) {
            dup = true;
            break;
          }
        }
        if (dup) continue;
        s += "<div class=\"net\"><span>" + htmlEsc(ssid) + "</span><span class=\"mut\">" + String(WiFi.RSSI(i)) + " dBm";
        s += WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? ", öppet" : "";
        s += "</span><button type=\"button\" style=\"height:28px\" data-s=\"" + htmlEsc(ssid) + "\" onclick=\"document.getElementById('ss').value=this.dataset.s;document.getElementById('pw').focus()\">Välj</button></div>";
        shown++;
        if (s.length() > 1800) {
          server.sendContent(s);
          s = "";
        }
      }
      if (shown == 0) s += "<p class=\"hint\">Inga nät hittades. Prova igen.</p>";
    } else if (scanN == 0) {
      s += "<p class=\"hint\">Inga nät hittades. Prova igen.</p>";
    } else if (scanN != -3) {
      s += "<p class=\"hint\">Sökningen misslyckades. Vänta några sekunder och prova igen.</p>";
    }
    WiFi.scanDelete();
    s += "<label>Lösenord</label><input type=\"password\" name=\"pass\" id=\"pw\" maxlength=\"63\"><p style=\"margin:16px 0 0\"><button>Lägg till nät</button></p></form>";
  } else {
    s += "<p class=\"hint\">Max antal nät är sparade. Ta bort ett för att lägga till ett nytt.</p>";
  }
  s += "</div></div>";

  // Enhet + säkerhet (samma formulär)
  s += "<form method=\"post\" action=\"/_sys/save\"><div class=\"sec\"><div><h2>Enhet</h2><p>Namnet på nätverket och hur USB-sidan beter sig.</p></div><div>";
  s += "<label>Enhetsnamn</label><input type=\"text\" name=\"host\" maxlength=\"24\" value=\"" + htmlEsc(cfgHost) + "\"><p class=\"hint\">Nås som namn.local i webbläsaren.</p>";
  s += "<label>Ny nyckel för accesspunkten " + htmlEsc(apSsid) + "</label><input type=\"password\" name=\"appw\" maxlength=\"63\"><p class=\"hint\">Minst 8 tecken. Lämna tomt för att behålla den nuvarande.</p>";
  s += "<label class=\"c\"><input type=\"checkbox\" name=\"usbro\" value=\"1\"" + String(cfgUsbRO ? " checked" : "") + ">Skrivskydda USB-sidan, så att värddatorn bara kan läsa</label>";
  s += "</div></div><div class=\"sec\"><div><h2>Säkerhet</h2><p>Inställningarna kräver alltid inloggning som " ADMIN_USER ".</p></div><div>";
  s += "<label>Nytt admin-lösenord</label><input type=\"password\" name=\"admpw\" maxlength=\"40\"><p class=\"hint\">Minst 6 tecken. Lämna tomt för att behålla det nuvarande.</p>";
  s += "<label class=\"c\"><input type=\"checkbox\" name=\"fauth\" value=\"1\"" + String(cfgFileAuth ? " checked" : "") + ">Kräv inloggning även för filerna och nätverksenheten</label>";
  s += "<p style=\"margin:22px 0 0\"><button class=\"p\">Spara och starta om</button></p></div></div></form>";

  // Status
  s += "<div class=\"sec\"><div><h2>Status</h2><p>Aktuellt läge för stickan.</p></div><div><dl>";
  s += "<dt>SD-kort</dt><dd>" + (sdOk ? fmtSize(sdCardBytes) : String("Saknas")) + "</dd>";
  s += "<dt>Wifi</dt><dd>" + (WiFi.status() == WL_CONNECTED ? htmlEsc(WiFi.SSID()) + ", " + String(WiFi.RSSI()) + " dBm" : String("Ej ansluten")) + "</dd>";
  s += "<dt>IP-adress</dt><dd>" + myAddress() + "</dd>";
  s += "<dt>Accesspunkt</dt><dd>" + String(apActive ? "På" : "Av") + "</dd>";
  s += "<dt>Ledigt minne</dt><dd>" + String(ESP.getFreeHeap() / 1024) + " kB</dd>";
  s += "<dt>Version</dt><dd>" FW_VERSION "</dd></dl>";
  s += "<form method=\"post\" action=\"/_sys/reboot\"><button>Starta om stickan</button></form></div></div>";
  server.sendContent(s);
  endPage();
}

void handleAddNet() {
  if (!requireAdmin()) return;
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  ssid.trim();
  if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 63 || (pass.length() > 0 && pass.length() < 8)) {
    sendMsg(400, "Ogiltigt nätverksnamn eller lösenord (lösenord måste vara 8-63 tecken, eller tomt för öppet nät).", "/_sys/settings");
    return;
  }
  for (int i = 0; i < netCount; i++) {
    if (nets[i].ssid == ssid) {   // befintligt nät: uppdatera lösenordet, kräver omstart
      nets[i].pass = pass;
      saveNets();
      sendMsg(200, "Lösenordet för " + ssid + " är uppdaterat. Stickan startar om.", "/_sys/settings");
      delay(300);
      safeRestart();
      return;
    }
  }
  if (netCount >= MAX_NETS) {
    sendMsg(400, "Max antal nät är redan sparade.", "/_sys/settings");
    return;
  }
  nets[netCount].ssid = ssid;
  nets[netCount].pass = pass;
  netCount++;
  saveNets();
  wifiMulti.addAP(ssid.c_str(), pass.length() ? pass.c_str() : NULL);
  lastWifiTry = millis() - 60000;   // prova att ansluta direkt
  redirectTo("/_sys/settings");
}

void handleDelNet() {
  if (!requireAdmin()) return;
  int idx = server.arg("i").toInt();
  if (!server.hasArg("i") || idx < 0 || idx >= netCount) {
    redirectTo("/_sys/settings");
    return;
  }
  for (int i = idx; i < netCount - 1; i++) nets[i] = nets[i + 1];
  netCount--;
  prefs.remove(("s" + String(netCount)).c_str());
  prefs.remove(("p" + String(netCount)).c_str());
  saveNets();
  sendMsg(200, "Nätet är borttaget. Stickan startar om.", "/_sys/settings");
  delay(300);
  safeRestart();
}

void handleSave() {
  if (!requireAdmin()) return;
  String host = server.arg("host");
  host.trim();
  host.toLowerCase();
  bool hostOk = host.length() >= 1 && host.length() <= 24;
  for (size_t i = 0; hostOk && i < host.length(); i++) {
    char c = host[i];
    if (!(isalnum((uint8_t)c) || c == '-')) hostOk = false;
  }
  String appw = server.arg("appw");
  String admpw = server.arg("admpw");
  if (!hostOk || (appw.length() > 0 && appw.length() < 8) || (admpw.length() > 0 && admpw.length() < 6)) {
    sendMsg(400, "Namnet får bara innehålla a-z, 0-9 och bindestreck. AP-nyckeln måste vara minst 8 tecken och admin-lösenordet minst 6.", "/_sys/settings");
    return;
  }
  prefs.putString("host", host);
  prefs.putBool("usbro", server.hasArg("usbro"));
  if (appw.length() >= 8) prefs.putString("appw", appw);
  prefs.putBool("fauth", server.hasArg("fauth"));
  if (admpw.length() > 0) prefs.putString("admpw", admpw);
  sendMsg(200, "Sparat. Stickan startar om, vänta några sekunder.", "/");
  delay(300);
  safeRestart();
}

void handleReboot() {
  if (!requireAdmin()) return;
  sendMsg(200, "Startar om, vänta några sekunder.", "/");
  delay(300);
  safeRestart();
}

// Radera från webbsidan
void handleUiDelete() {
  if (!requireAuth()) return;
  String path = server.arg("path");
  while (path.length() > 1 && path.endsWith("/")) path.remove(path.length() - 1);
  if (!pathValid(path) || path == "/") {
    sendMsg(400, "Ogiltig sökväg.", "/");
    return;
  }
  String back = dirUrl(parentOf(path));
  if (!beginWrite()) {
    sendMsg(423, "Kan inte skriva just nu: datorn som stickan sitter i använder kortet, eller så saknas kort.", back);
    return;
  }
  bool ok = rmTree(path, 0);
  endWrite();
  if (!ok) {
    sendMsg(500, "Kunde inte radera " + baseName(path) + ".", back);
    return;
  }
  redirectTo(back);
}

// Ny mapp från webbsidan
void handleUiMkdir() {
  if (!requireAuth()) return;
  String dir = server.arg("dir");
  String name = server.arg("name");
  name.trim();
  String path = joinPath(dir, name);
  if (name.length() == 0 || name.indexOf('/') >= 0 || !pathValid(dir) || !pathValid(path)) {
    sendMsg(400, "Ogiltigt mappnamn.", "/");
    return;
  }
  String back = dirUrl(dir);
  if (!beginWrite()) {
    sendMsg(423, "Kan inte skriva just nu: datorn som stickan sitter i använder kortet, eller så saknas kort.", back);
    return;
  }
  bool ok = SD_MMC.mkdir(path);
  endWrite();
  if (!ok) {
    sendMsg(500, "Kunde inte skapa mappen.", back);
    return;
  }
  redirectTo(back);
}

// ------------------------------------------------------------------
// WebDAV
// ------------------------------------------------------------------

// Webbservern läser inte kroppen för PROPFIND/LOCK m.fl. - töm den så att
// anslutningen stängs rent.
void drainBody() {
  if (server.header("Content-Length").toInt() <= 0) return;
  NetworkClient &c = server.client();
  uint8_t buf[256];
  uint32_t start = millis();
  uint32_t last = start;
  while (millis() - last < 30 && millis() - start < 400) {
    int n = c.available();
    if (n > 0) {
      c.read(buf, n > (int)sizeof(buf) ? sizeof(buf) : n);
      last = millis();
    } else {
      delay(1);
    }
  }
}

void davHeaders() {
  server.sendHeader("DAV", "1,2");
  server.sendHeader("MS-Author-Via", "DAV");
}

void appendProp(String &out, const String &path, bool dir, uint64_t size, time_t mtime) {
  String href = urlEncodePath(path);
  if (dir && !href.endsWith("/")) href += "/";
  out += "<D:response><D:href>" + href + "</D:href><D:propstat><D:prop>";
  out += "<D:displayname>" + htmlEsc(path == "/" ? String("/") : baseName(path)) + "</D:displayname>";
  if (dir) {
    out += "<D:resourcetype><D:collection/></D:resourcetype>";
  } else {
    out += "<D:resourcetype/><D:getcontentlength>" + String((unsigned long long)size) + "</D:getcontentlength>";
    out += "<D:getcontenttype>" + String(mimeFor(path)) + "</D:getcontenttype>";
  }
  out += "<D:getlastmodified>" + httpDate(mtime) + "</D:getlastmodified>";
  out += "<D:creationdate>" + isoDate(mtime) + "</D:creationdate>";
  out += "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>";
}

void davPropfind(const String &path) {
  File f = SD_MMC.open(path);
  if (!f) {
    server.send(404, "text/plain", "Not found");
    return;
  }
  bool dir = f.isDirectory();
  bool children = dir && server.header("Depth") != "0";
  davHeaders();
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(207, "application/xml; charset=utf-8", "");
  String out = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">";
  appendProp(out, path, dir, dir ? 0 : f.size(), f.getLastWrite());
  if (children) {
    while (true) {
      File c = f.openNextFile();
      if (!c) break;
      bool cd = c.isDirectory();
      appendProp(out, joinPath(path, c.name()), cd, cd ? 0 : c.size(), c.getLastWrite());
      c.close();
      if (out.length() > 1800) {
        server.sendContent(out);
        out = "";
      }
    }
  }
  f.close();
  out += "</D:multistatus>";
  server.sendContent(out);
  server.sendContent("");
}

// Plockar ut sökvägen ur Destination-huvudet (MOVE/COPY)
String davDestination() {
  String d = server.header("Destination");
  int i = d.indexOf("://");
  if (i >= 0) {
    int j = d.indexOf('/', i + 3);
    d = j >= 0 ? d.substring(j) : String("/");
  }
  return normPath(d);
}

void davMoveCopy(const String &src, bool move) {
  String dst = davDestination();
  if (!pathValid(dst) || src == "/" || dst == "/" || dst == src || dst.startsWith(src + "/")) {
    server.send(403, "text/plain", "Forbidden");
    return;
  }
  if (!SD_MMC.exists(src)) {
    server.send(404, "text/plain", "Not found");
    return;
  }
  if (!move && isDir(src)) {
    server.send(403, "text/plain", "Mappkopiering stods inte");
    return;
  }
  bool existed = SD_MMC.exists(dst);
  if (existed && server.header("Overwrite") == "F") {
    server.send(412, "text/plain", "Precondition failed");
    return;
  }
  if (!SD_MMC.exists(parentOf(dst))) {
    server.send(409, "text/plain", "Conflict");
    return;
  }
  if (!beginWrite()) {
    server.send(423, "text/plain", "USB-vard skriver");
    return;
  }
  bool ok = true;
  if (existed) ok = rmTree(dst, 0);
  if (ok) ok = move ? SD_MMC.rename(src, dst) : copyFile(src, dst);
  endWrite();
  if (!ok) server.send(500, "text/plain", "Failed");
  else server.send(existed ? 204 : 201);
}

void davGet(const String &path, bool headOnly) {
  File f = SD_MMC.open(path);
  if (!f) {
    if (headOnly) server.send(404, "text/plain", "");
    else sendMsg(404, "Filen finns inte.", "/");
    return;
  }
  if (f.isDirectory()) {
    f.close();
    if (headOnly) server.send(200, "text/html; charset=utf-8", "");
    else sendDirPage(path);
    return;
  }
  server.sendHeader("Last-Modified", httpDate(f.getLastWrite()));
  if (headOnly) {
    server.setContentLength(f.size());
    server.send(200, mimeFor(path), "");
  } else {
    server.streamFile(f, mimeFor(path));
  }
  f.close();
}

// Huvudingång för allt som inte ligger under /_sys/
void davHandle(HTTPMethod m, const String &uri) {
  if (m == HTTP_PROPFIND || m == HTTP_PROPPATCH || m == HTTP_LOCK || m == HTTP_UNLOCK
      || m == HTTP_MKCOL || m == HTTP_MOVE || m == HTTP_COPY || m == HTTP_OPTIONS) {
    drainBody();
  }

  if (m == HTTP_OPTIONS) {
    davHeaders();
    server.sendHeader("Allow", "OPTIONS, GET, HEAD, PUT, DELETE, PROPFIND, PROPPATCH, MKCOL, MOVE, COPY, LOCK, UNLOCK");
    server.send(200, "text/plain", "");
    return;
  }

  if (m == HTTP_PUT) {   // själva filen togs emot i davRaw()
    if (putStatus == 401) server.requestAuthentication(BASIC_AUTH, FW_NAME);
    else if (putStatus == 201 || putStatus == 204) server.send(putStatus);
    else server.send(putStatus ? putStatus : 500, "text/plain", "PUT misslyckades");
    return;
  }

  if (m == HTTP_POST) {   // formuläruppladdning från webbsidan, togs emot i davUpload()
    if (upErr == "auth") server.requestAuthentication(BASIC_AUTH, FW_NAME);
    else if (upErr.length()) server.send(423, "text/plain; charset=utf-8", upErr);
    else server.send(200, "text/html; charset=utf-8", "<meta charset=\"utf-8\">Klart. <a href=\"" + urlEncodePath(normPath(uri)) + "\">Tillbaka</a>");
    upErr = "";
    return;
  }

  if (!requireAuth()) return;

  String path = normPath(uri);
  if (!pathValid(path)) {
    server.send(400, "text/plain", "Bad path");
    return;
  }
  refreshFsView();
  if (!sdOk) {
    if (m == HTTP_GET) sendMsg(503, "Inget SD-kort hittades. Sätt i ett FAT32-formaterat kort och starta om.", "/_sys/settings");
    else server.send(503, "text/plain", "No SD card");
    return;
  }

  switch (m) {
    case HTTP_GET:
      davGet(path, false);
      break;
    case HTTP_HEAD:
      davGet(path, true);
      break;
    case HTTP_PROPFIND:
      davPropfind(path);
      break;
    case HTTP_PROPPATCH: {
      davHeaders();
      String x = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>" + urlEncodePath(path)
                 + "</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>";
      server.send(207, "application/xml; charset=utf-8", x);
      break;
    }
    case HTTP_LOCK: {
      // Windows kräver låsstöd för att få skriva. Vi delar ut ett låtsaslås.
      String token = "opaquelocktoken:" + String((uint32_t)esp_random(), HEX) + "-" + String((uint32_t)millis(), HEX);
      String x = "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>"
                 "<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>infinity</D:depth>"
                 "<D:timeout>Second-600</D:timeout><D:locktoken><D:href>" + token + "</D:href></D:locktoken>"
                 "<D:lockroot><D:href>" + urlEncodePath(path) + "</D:href></D:lockroot></D:activelock></D:lockdiscovery></D:prop>";
      davHeaders();
      server.sendHeader("Lock-Token", "<" + token + ">");
      server.send(200, "application/xml; charset=utf-8", x);
      break;
    }
    case HTTP_UNLOCK:
      server.send(204);
      break;
    case HTTP_MKCOL:
      if (SD_MMC.exists(path)) {
        server.send(405, "text/plain", "Exists");
      } else if (!SD_MMC.exists(parentOf(path))) {
        server.send(409, "text/plain", "Conflict");
      } else if (!beginWrite()) {
        server.send(423, "text/plain", "USB-vard skriver");
      } else {
        bool ok = SD_MMC.mkdir(path);
        endWrite();
        if (ok) server.send(201);
        else server.send(500, "text/plain", "Failed");
      }
      break;
    case HTTP_DELETE:
      if (path == "/") {
        server.send(403, "text/plain", "Forbidden");
      } else if (!SD_MMC.exists(path)) {
        server.send(404, "text/plain", "Not found");
      } else if (!beginWrite()) {
        server.send(423, "text/plain", "USB-vard skriver");
      } else {
        bool ok = rmTree(path, 0);
        endWrite();
        if (ok) server.send(204);
        else server.send(500, "text/plain", "Failed");
      }
      break;
    case HTTP_MOVE:
      davMoveCopy(path, true);
      break;
    case HTTP_COPY:
      davMoveCopy(path, false);
      break;
    default:
      server.sendHeader("Allow", "OPTIONS, GET, HEAD, PUT, DELETE, PROPFIND, PROPPATCH, MKCOL, MOVE, COPY, LOCK, UNLOCK");
      server.send(405, "text/plain", "Method not allowed");
      break;
  }
}

// Tar emot filinnehållet vid WebDAV PUT, bit för bit
void davRaw(const String &uri, HTTPRaw &raw) {
  if (server.method() != HTTP_PUT) return;
  switch (raw.status) {
    case RAW_START: {
      putStatus = 0;
      putBegun = false;
      if (!authOk()) {
        putStatus = 401;
        return;
      }
      String p = normPath(uri);
      if (!pathValid(p) || p == "/") {
        putStatus = 403;
        return;
      }
      if (!beginWrite()) {
        putStatus = sdOk ? 423 : 503;
        return;
      }
      putBegun = true;
      if (isDir(p)) {
        putStatus = 405;
        return;
      }
      if (!SD_MMC.exists(parentOf(p))) {
        putStatus = 409;
        return;
      }
      bool existed = SD_MMC.exists(p);
      putFile = SD_MMC.open(p, FILE_WRITE);
      if (!putFile) {
        putStatus = 500;
        return;
      }
      putPath = p;
      putStatus = existed ? 204 : 201;
      break;
    }
    case RAW_WRITE:
      if (putFile && putFile.write(raw.buf, raw.currentSize) != raw.currentSize) {
        putFile.close();
        SD_MMC.remove(putPath);
        putStatus = 507;   // kortet är fullt eller skrivfel
      }
      break;
    case RAW_END:
      if (putFile) putFile.close();
      if (putBegun) endWrite();
      putBegun = false;
      break;
    case RAW_ABORTED:
      if (putFile) {
        putFile.close();
        SD_MMC.remove(putPath);
      }
      if (putBegun) endWrite();
      putBegun = false;
      break;
  }
}

// Tar emot filer från webbsidans uppladdningsformulär
void davUpload(const String &uri, HTTPUpload &up) {
  switch (up.status) {
    case UPLOAD_FILE_START: {
      if (upBegun) {   // föregående fil i samma formulär avslutades inte rent
        if (upFile) upFile.close();
        endWrite();
        upBegun = false;
      }
      upErr = "";
      if (!authOk()) {
        upErr = "auth";
        return;
      }
      String name = up.filename;
      name.replace('\\', '/');
      name = baseName(name);
      String dir = normPath(uri);
      String p = joinPath(dir, name);
      if (name.length() == 0 || !pathValid(p)) {
        upErr = "Ogiltigt filnamn.";
        return;
      }
      if (!beginWrite()) {
        upErr = "Kan inte skriva just nu: datorn som stickan sitter i använder kortet, eller så saknas kort.";
        return;
      }
      upBegun = true;
      if (!isDir(dir)) {
        upErr = "Mappen finns inte.";
        return;
      }
      upPath = p;
      upFile = SD_MMC.open(p, FILE_WRITE);
      if (!upFile) upErr = "Kunde inte skapa filen.";
      break;
    }
    case UPLOAD_FILE_WRITE:
      if (upFile && upFile.write(up.buf, up.currentSize) != up.currentSize) {
        upFile.close();
        SD_MMC.remove(upPath);
        upErr = "Skrivfel, är kortet fullt?";
      }
      break;
    case UPLOAD_FILE_END:
      if (upFile) upFile.close();
      if (upBegun) endWrite();
      upBegun = false;
      break;
    case UPLOAD_FILE_ABORTED:
      if (upFile) {
        upFile.close();
        SD_MMC.remove(upPath);
      }
      if (upBegun) endWrite();
      upBegun = false;
      break;
  }
}

// Kopplar in WebDAV-funktionerna i webbservern för alla adresser utom /_sys/
class DavHandler : public RequestHandler {
public:
  bool canHandle(WebServer &srv, HTTPMethod method, const String &uri) override {
    (void)srv;
    (void)method;
    return !uri.startsWith("/_sys/");
  }
  bool canUpload(WebServer &srv, const String &uri) override {
    (void)srv;
    return !uri.startsWith("/_sys/");
  }
  bool canRaw(WebServer &srv, const String &uri) override {
    (void)srv;
    return !uri.startsWith("/_sys/");
  }
  bool handle(WebServer &srv, HTTPMethod method, const String &uri) override {
    (void)srv;
    davHandle(method, uri);
    return true;
  }
  void upload(WebServer &srv, const String &uri, HTTPUpload &up) override {
    (void)srv;
    davUpload(uri, up);
  }
  void raw(WebServer &srv, const String &uri, HTTPRaw &r) override {
    (void)srv;
    davRaw(uri, r);
  }
};

// ------------------------------------------------------------------
// Startanimation: logotypen byggs upp del för del (ca 1,7 s)
// ------------------------------------------------------------------

// Ritar en 2 px tjock båge runt (cx, cy). Vinklar i grader, 0 = rakt upp.
void drawArc(int cx, int cy, int r, int a0, int a1, uint16_t col) {
  for (int a = a0; a <= a1; a++) {
    float t = a * DEG_TO_RAD;
    for (int k = 0; k < 2; k++) {
      tft.drawPixel(cx + (int)lroundf((r + k) * sinf(t)), cy - (int)lroundf((r + k) * cosf(t)), col);
    }
  }
}

void bootAnimation() {
  const int cx = 80;
  const uint16_t gray = tft.color565(120, 128, 138);
  tft.fillScreen(ST77XX_BLACK);

  // 1. Enheten växer fram från mitten
  for (int w = 4; w <= 44; w += 5) {
    tft.fillRoundRect(cx - w / 2, 30, w, 16, 4, ST77XX_WHITE);
    delay(18);
  }

  // 2. Lysdioden tänds
  tft.fillCircle(cx - 13, 38, 2, gray);
  delay(130);
  tft.fillCircle(cx - 13, 38, 2, ST77XX_GREEN);
  delay(90);

  // 3. Wifi-bågarna sveper ut åt båda håll
  const int radii[2] = { 8, 15 };
  for (int i = 0; i < 2; i++) {
    for (int a = 2; a <= 50; a += 2) {
      drawArc(cx, 28, radii[i], a - 2, a, ST77XX_WHITE);
      drawArc(cx, 28, radii[i], -a, -a + 2, ST77XX_WHITE);
      delay(6);
    }
  }

  // 4. Namnet skrivs fram bokstav för bokstav
  const char *name = FW_NAME;
  int len = strlen(name);
  tft.setTextColor(ST77XX_WHITE);
  tft.setCursor(cx - len * 3, 54);
  for (int i = 0; i < len; i++) {
    tft.print(name[i]);
    delay(28);
  }

  // 5. Utvecklarrad
  delay(120);
  const char *credit = "SA7BNB  A. Isaksson";
  tft.setTextColor(gray);
  tft.setCursor(cx - (int)strlen(credit) * 3, 68);
  tft.print(credit);
  delay(600);
}

// ------------------------------------------------------------------
// setup / loop
// ------------------------------------------------------------------
void setup() {
  Serial.begin(115200);

  pinMode(PIN_BTN, INPUT_PULLUP);
  pinMode(PIN_LED_DI, OUTPUT);
  pinMode(PIN_LED_CI, OUTPUT);
  ledSet(40, 40, 40);

  // Skärm
  pinMode(PIN_TFT_BL, OUTPUT);
  digitalWrite(PIN_TFT_BL, HIGH);   // släckt (aktivt låg)
  SPI.begin(PIN_TFT_SCLK, -1, PIN_TFT_MOSI, PIN_TFT_CS);
  tft.initR(INITR_MINI160x80_PLUGIN);
  tft.setRotation(SCREEN_ROTATION);
  tft.setTextWrap(false);
  tft.setTextSize(1);
  tft.fillScreen(ST77XX_BLACK);
  digitalWrite(PIN_TFT_BL, LOW);

  loadConfig();
  sdMutex = xSemaphoreCreateMutex();

  // SD-kort + USB-minne först, så att värddatorn ser enheten direkt
  sdOk = mountCard();
  USB.productName(FW_NAME);
  USB.manufacturerName("LilyGo");
  if (sdOk) {
    msc.vendorID("LilyGo");          // max 8 tecken
    msc.productID("WiFi-USB NAS");   // max 16 tecken
    msc.productRevision("1.0");
    msc.onStartStop(mscStartStop);
    msc.onRead(mscRead);
    msc.onWrite(mscWrite);
    msc.isWritable(!cfgUsbRO);
    msc.mediaPresent(true);
    mscStarted = msc.begin(sdSectorCount, sdSectorSize);
  }
  USB.begin();

  // Startanimation (USB-minnet är redan igång, så värddatorn behöver inte vänta på den)
  if (BOOT_ANIMATION) bootAnimation();

  // Wifi
  uint8_t mac[6];
  WiFi.setHostname(cfgHost.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.macAddress(mac);
  char suffix[8];
  snprintf(suffix, sizeof(suffix), "%02X%02X", mac[4], mac[5]);
  apSsid = String("WiFi-USB-") + suffix;
  for (int i = 0; i < netCount; i++) {
    wifiMulti.addAP(nets[i].ssid.c_str(), nets[i].pass.length() ? nets[i].pass.c_str() : NULL);
  }
  staDownSince = millis();
  if (netCount > 0) {
    tft.fillRect(0, 64, 160, 16, ST77XX_BLACK);
    tft.setTextColor(tft.color565(120, 128, 138));
    tft.setCursor(80 - 13 * 3, 68);
    tft.print("Soker wifi...");
    wifiMulti.run(8000);
    lastWifiTry = millis();
  }
  if (WiFi.status() != WL_CONNECTED) startAP();
  MDNS.begin(cfgHost.c_str());
  MDNS.addService("http", "tcp", 80);

  // Webbserver: systemsidor först, sedan WebDAV för allt annat
  server.collectAllHeaders();
  server.on("/_sys/settings", HTTP_GET, handleSettings);
  server.on("/_sys/addnet", HTTP_POST, handleAddNet);
  server.on("/_sys/delnet", HTTP_POST, handleDelNet);
  server.on("/_sys/save", HTTP_POST, handleSave);
  server.on("/_sys/reboot", HTTP_POST, handleReboot);
  server.on("/_sys/delete", HTTP_POST, handleUiDelete);
  server.on("/_sys/mkdir", HTTP_POST, handleUiMkdir);
  server.addHandler(new DavHandler());
  server.onNotFound([]() {
    server.send(404, "text/plain", "Not found");
  });
  server.begin();

  updateIndicators();
}

void loop() {
  server.handleClient();
  serviceReinsert();

  static uint32_t tSlow = 0;
  if (millis() - tSlow >= 500) {
    tSlow = millis();
    serviceButton();
    serviceWifi();
    updateIndicators();
  }
  delay(1);
}
