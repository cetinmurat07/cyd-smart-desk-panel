// CYD 3.5" (ESP32-035, ST7796) desk panel
// TFT_eSPI setup: Setup77_ST7796U_ESP32_32E
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <hal/dac_ll.h>
#include <Preferences.h>
#include <SPI.h>
#include <SD.h>
#include <TFT_eSPI.h>
#include <JPEGDEC.h>
#include <ArduinoJson.h>
#include <time.h>
#include "web.h"

#define SD_CS 5
#define SPK 26
#define TFT_LIGHT 27
#define LED_R 4    // on-board RGB LED, LOW = on
#define LED_G 16
#define LED_B 17
#define MAX_ITEMS 40
#define MAX_VIDEOS 30
#define ROWS 4

TFT_eSPI tft;
SPIClass sdSPI(HSPI);
JPEGDEC jpeg;
WebServer server(80);
Preferences prefs;

enum Page { HOME, EV, VIDEOS, PLAY, PITIR, NEFES, HAVA, AYAR, SPOTIFY, MENUPAGE, ISIK, GEMINI };
Page page = HOME;

struct Item { String id, name, state; };
Item items[MAX_ITEMS];
int itemCount = 0, listTop = 0;
String videos[MAX_VIDEOS];
int videoCount = 0, current = 0;

float inT = NAN, inH = NAN, outT = NAN, outH = NAN, pm25 = NAN, pm10 = NAN, aqi = NAN;
float pGrass = NAN, pBirch = NAN, pOlive = NAN, pRag = NAN;
bool sdOk = false, apMode = false, dimmed = false;
unsigned long lastTouch = 0, lastData = 0, lastClock = 0, breathStart = 0;

// ---------- helpers ----------
String cfg(const char *k) { return prefs.getString(k, ""); }

String ascii(String s) {  // screen fonts only have ASCII letters
  const char *from[] = {"ç","Ç","ğ","Ğ","ı","İ","ö","Ö","ş","Ş","ü","Ü"};
  const char *to[]   = {"c","C","g","G","i","I","o","O","s","S","u","U"};
  for (int i = 0; i < 12; i++) s.replace(from[i], to[i]);
  return s;
}

String urlEncode(const String &s) {
  String o;
  for (uint8_t c : s) {
    if (isalnum(c)) o += (char)c;
    else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); o += b; }
  }
  return o;
}

String html(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;");
  s.replace(">", "&gt;");  s.replace("\"", "&quot;");
  return s;
}

void beep(int f, int ms) { if (prefs.getBool("sound", true)) tone(SPK, f, ms); }
void light(int v) { ledcWrite(TFT_LIGHT, v); }
int bright() { return prefs.getInt("bri", 255); }
int ledMode = 0;  // board light mode
const char *LEDS[] = {"Auto", "Off", "White", "Red", "Green", "Blue", "Purple", "Rainbow"};

uint32_t flashColor = 0, ledNow = 0xFFFFFFFF;
unsigned long flashUntil = 0;
void flash(uint32_t rgb, int ms = 600) { flashColor = rgb; flashUntil = millis() + ms; }
void led(uint32_t rgb) {  // 0xRRGGBB, quarter brightness so it does not dazzle
  if (rgb == ledNow) return;
  ledNow = rgb;
  ledcWrite(LED_R, 255 - ((rgb >> 16) & 255) / 4);
  ledcWrite(LED_G, 255 - ((rgb >> 8) & 255) / 4);
  ledcWrite(LED_B, 255 - (rgb & 255) / 4);
}

// ---------- internet ----------
int request(const String &url, const String &body, String &out, const String &token = "") {
  if (WiFi.status() != WL_CONNECTED) return -1;
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(5000);
  if (!http.begin(url)) return -1;
  if (token.length()) http.addHeader("Authorization", "Bearer " + token);
  if (body.length()) http.addHeader("Content-Type", "application/json");
  int code = body.length() ? http.POST(body) : http.GET();
  if (code == 200) out = http.getString();
  http.end();
  return code;
}

float blynk(const char *pinKey) {
  String t = cfg("blynk"), pin = cfg(pinKey), r;
  if (!t.length() || !pin.length()) return NAN;
  if (request("http://blynk.cloud/external/api/get?token=" + t + "&" + pin, "", r) != 200) return NAN;
  return r.length() ? r.toFloat() : NAN;
}

void fetchWeather() {
  if (!cfg("lat").length()) return;
  String where = "latitude=" + cfg("lat") + "&longitude=" + cfg("lon"), r;
  JsonDocument d;
  if (request("http://api.open-meteo.com/v1/forecast?" + where + "&current=temperature_2m,relative_humidity_2m", "", r) == 200
      && !deserializeJson(d, r)) {
    outT = d["current"]["temperature_2m"] | NAN;
    outH = d["current"]["relative_humidity_2m"] | NAN;
  }
  if (request("http://air-quality-api.open-meteo.com/v1/air-quality?" + where +
              "&current=pm2_5,pm10,european_aqi,grass_pollen,birch_pollen,olive_pollen,ragweed_pollen", "", r) == 200
      && !deserializeJson(d, r)) {
    JsonVariant c = d["current"];
    pm25 = c["pm2_5"] | NAN;  pm10 = c["pm10"] | NAN;  aqi = c["european_aqi"] | NAN;
    pGrass = c["grass_pollen"] | NAN;  pBirch = c["birch_pollen"] | NAN;
    pOlive = c["olive_pollen"] | NAN;  pRag = c["ragweed_pollen"] | NAN;
  }
}

void fetchData() {
  inT = blynk("pinT");
  inH = blynk("pinH");
  fetchWeather();
  lastData = millis();
}

// Home Assistant: the template API returns only the lines we need (little RAM)
bool haTemplate(const String &tpl, String &out) {
  if (!cfg("haurl").length() || !cfg("hatok").length()) return false;
  JsonDocument d;
  d["template"] = tpl;
  String body;
  serializeJson(d, body);
  return request(cfg("haurl") + "/api/template", body, out, cfg("hatok")) == 200;
}

// pitir=false: selected devices, pitir=true: entities containing "pitir" (my home robot)
void loadItems(bool pitir) {
  itemCount = 0;
  String tpl, r;
  if (pitir) {
    tpl = "{% for s in states if 'pitir' in s.entity_id %}{{s.entity_id}}|{{s.name}}|{{s.state}}\n{% endfor %}";
  } else {
    String sel = cfg("sel");
    if (!sel.length()) return;
    sel.replace(",", "','");
    tpl = "{% for e in ['" + sel + "'] %}{{e}}|{{state_attr(e,'friendly_name') or e}}|{{states(e)}}\n{% endfor %}";
  }
  if (!haTemplate(tpl, r)) return;
  int from = 0;
  while (from < (int)r.length() && itemCount < MAX_ITEMS) {
    int end = r.indexOf('\n', from);
    if (end < 0) end = r.length();
    String line = r.substring(from, end);
    from = end + 1;
    int a = line.indexOf('|'), b = line.lastIndexOf('|');
    if (a > 0 && b > a) items[itemCount++] = {line.substring(0, a), ascii(line.substring(a + 1, b)), line.substring(b + 1)};
  }
}

bool switchable(const String &id) {
  const char *d[] = {"switch.","light.","fan.","input_boolean.","scene.","script.","cover.","button.","input_button."};
  for (auto p : d) if (id.startsWith(p)) return true;
  return false;
}

void toggle(const String &id) {
  String service = "homeassistant/toggle", r;
  if (id.startsWith("scene.")) service = "scene/turn_on";
  else if (id.startsWith("button.")) service = "button/press";
  else if (id.startsWith("input_button.")) service = "input_button/press";
  request(cfg("haurl") + "/api/services/" + service, "{\"entity_id\":\"" + id + "\"}", r, cfg("hatok"));
}

bool shrink = false;  // scale portrait (240x426) videos by 3/4 to fit the 320 px height
int shrinkX = 0, shrinkY = 0;

int drawMCU(JPEGDRAW *d) {
  if (!shrink) { tft.pushImage(d->x, d->y, d->iWidth, d->iHeight, d->pPixels); return 1; }
  static uint16_t line[400];
  for (int j = 0; j < d->iHeight; j++) {
    int sy = d->y + j;
    if (sy % 4 == 3) continue;
    int n = 0, first = -1;
    for (int i = 0; i < d->iWidth && n < 400; i++) {
      int sx = d->x + i;
      if (sx % 4 == 3) continue;
      if (first < 0) first = sx - sx / 4;
      line[n++] = d->pPixels[j * d->iWidth + i];
    }
    if (n) tft.pushImage(shrinkX + first, shrinkY + sy - sy / 4, n, 1, line);
  }
  return 1;
}

// ---------- Spotify (through the Home Assistant Spotify integration) ----------
String spId, spState, spTitle, spArtist, spArt, artShown;

// cover art does not fit in RAM, so it is written to the SD card first
File artFile;
void *artOpen(const char *name, int32_t *size) {
  artFile = SD.open(name, FILE_READ);
  if (!artFile) return nullptr;
  *size = artFile.size();
  return &artFile;
}
void artClose(void *) { artFile.close(); }
int32_t artRead(JPEGFILE *, uint8_t *buf, int32_t len) { return artFile.read(buf, len); }
int32_t artSeek(JPEGFILE *, int32_t pos) { return artFile.seek(pos) ? pos : -1; }

bool downloadArt() {
  if (!sdOk || !spArt.startsWith("/")) return false;
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(6000);
  if (!http.begin(cfg("haurl") + spArt)) return false;
  bool ok = false;
  if (http.GET() == 200) {
    File f = SD.open("/kapak.jpg", FILE_WRITE);
    if (f) { ok = http.writeToStream(&f) > 0; f.close(); }
  }
  http.end();
  return ok;
}

// draws into a 240x240 area
bool drawArt(int x, int y) {
  if (!jpeg.open("/kapak.jpg", artOpen, artClose, artRead, artSeek, drawMCU)) return false;
  jpeg.setPixelType(RGB565_BIG_ENDIAN);
  int scale = jpeg.getWidth() >= 600 ? JPEG_SCALE_HALF : 0;
  int w = scale ? jpeg.getWidth() / 2 : jpeg.getWidth();
  shrink = w > 250;
  shrinkX = x; shrinkY = y;
  tft.setViewport(x, y, 240, 240, false);  // clip the overflow
  bool ok = jpeg.decode(shrink ? 0 : x, shrink ? 0 : y, scale);
  tft.resetViewport();
  jpeg.close();
  return ok;
}
float spVol = 0;
unsigned long spRead = 0;

unsigned long volSendAt = 0, volHold = 0, stateHold = 0;

void loadSpotify() {
  String r, part[6];
  spId = "";
  spRead = millis();
  if (!haTemplate("{% set p = states.media_player|selectattr('entity_id','search','spotify')|list %}"
                  "{% if p %}{% set s = p[0] %}{{s.entity_id}}\n{{s.state}}\n{{s.attributes.media_title or ''}}\n"
                  "{{s.attributes.media_artist or ''}}\n{{s.attributes.volume_level or 0}}\n{{s.attributes.entity_picture or ''}}{% endif %}", r)) return;
  int from = 0;
  for (int i = 0; i < 6 && from <= (int)r.length(); i++) {
    int end = r.indexOf('\n', from);
    if (end < 0) end = r.length();
    part[i] = r.substring(from, end);
    from = end + 1;
  }
  spId = part[0];
  if (millis() > stateHold) spState = part[1];  // do not let stale data override a fresh button press
  if (spTitle.length() && spTitle != ascii(part[2])) flash(0xFF00FF, 1500);  // new song: purple
  spTitle = ascii(part[2]); spArtist = ascii(part[3]);
  if (millis() > volHold) spVol = part[4].toFloat();
  spArt = part[5];
}

void spotifyCall(const char *service, const String &extra = "") {
  String r;
  request(cfg("haurl") + "/api/services/media_player/" + service,
          "{\"entity_id\":\"" + spId + "\"" + extra + "}", r, cfg("hatok"));
}

// ---------- SD / video ----------
void scanVideos() {
  videoCount = 0;
  if (!sdOk) return;
  File dir = SD.open("/mjpeg");
  if (!dir) return;
  for (File f = dir.openNextFile(); f && videoCount < MAX_VIDEOS; f = dir.openNextFile()) {
    String n = f.name();
    n = n.substring(n.lastIndexOf('/') + 1);
    String low = n;
    low.toLowerCase();
    if (!n.startsWith(".") && (low.endsWith(".mjpeg") || low.endsWith(".mjpg"))) videos[videoCount++] = n;
  }
}

// ---------- drawing ----------
void text(const String &s, int x, int y, int font, uint16_t color, uint16_t bg = TFT_BLACK, int datum = TL_DATUM) {
  tft.setTextDatum(datum);
  tft.setTextColor(color, bg);
  tft.drawString(s, x, y, font);
}

void button(int x, int y, int w, int h, const String &label, uint16_t bg) {
  tft.fillRoundRect(x, y, w, h, 10, bg);
  text(label, x + w / 2, y + h / 2, 4, TFT_WHITE, bg, MC_DATUM);
}

void header(const String &title) {
  tft.fillScreen(TFT_BLACK);
  button(4, 4, 70, 40, "<", TFT_DARKGREY);
  text(title, 240, 24, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
}

String num(float v, int dec = 0) { return isnan(v) ? String("--") : String(v, dec); }

String airWord() {
  if (isnan(aqi)) return "--";
  return aqi <= 40 ? "good" : aqi <= 60 ? "fair" : aqi <= 80 ? "poor" : "very poor";
}

// rough classes for the screen (grains/m3); not a medical threshold
String pollenWord(float v) {
  if (isnan(v)) return "--";
  return v < 1 ? "none" : v < 20 ? "low" : v < 80 ? "medium" : "high";
}

float maxPollen() { return fmaxf(fmaxf(pGrass, pBirch), fmaxf(pOlive, pRag)); }

void drawClock() {
  struct tm t;
  if (!getLocalTime(&t, 10)) return;
  char a[6], b[16];
  strftime(a, sizeof a, "%H:%M", &t);
  strftime(b, sizeof b, "%d.%m.%Y", &t);
  tft.setTextPadding(200);
  text(a, 120, 6, 7, TFT_WHITE, TFT_BLACK, TC_DATUM);
  text(b, 120, 64, 4, TFT_LIGHTGREY, TFT_BLACK, TC_DATUM);
  tft.setTextPadding(0);
}

const char *MENU[] = {"Home", "Videos", "Pitir", "Breathe", "Air", "Settings"};

void drawHome() {
  tft.fillScreen(TFT_BLACK);
  drawClock();
  text("Air: " + airWord(), 360, 26, 4, TFT_YELLOW, TFT_BLACK, MC_DATUM);
  text("Pollen: " + pollenWord(maxPollen()), 360, 62, 4, TFT_YELLOW, TFT_BLACK, MC_DATUM);
  const char *names[] = {"INDOOR", "OUTDOOR"};
  float temps[] = {inT, outT}, hums[] = {inH, outH};
  for (int i = 0; i < 2; i++) {
    int x = 6 + i * 237;
    tft.fillRoundRect(x, 96, 231, 92, 10, TFT_NAVY);
    text(names[i], x + 115, 108, 2, TFT_CYAN, TFT_NAVY, MC_DATUM);
    text(num(temps[i], 1) + " C", x + 115, 136, 4, TFT_WHITE, TFT_NAVY, MC_DATUM);
    text("Hum %" + num(hums[i]), x + 115, 170, 2, TFT_WHITE, TFT_NAVY, MC_DATUM);
  }
  for (int i = 0; i < 6; i++)
    button(6 + (i % 4) * 118, 206 + (i / 4) * 58, 114, 52, MENU[i], TFT_DARKGREEN);
  button(242, 264, 114, 52, "Spotify", TFT_DARKGREEN);
  button(360, 264, 114, 52, "Gemini", TFT_DARKGREEN);
  if (apMode) text("WiFi: CYD-Panel  ->  192.168.4.1", 240, 197, 2, TFT_ORANGE, TFT_BLACK, MC_DATUM);
}

// ---------- home screen faces (chosen in Settings) ----------
const char *FACES[] = {"Menu", "Analog clock", "Big clock", "Weather"};
int face() { return apMode ? 0 : prefs.getInt("face", 0) % 4; }
int lastSec = -1;
float oldA[3] = {-1, -1, -1};

void hand(float a, int len, float width, uint16_t color) {  // a: degrees, clockwise from 12
  float r = radians(a);
  tft.drawWideLine(160, 160, 160 + sin(r) * len, 160 - cos(r) * len, width, color, TFT_BLACK);
}

void drawSpotifyClock() {
  struct tm t;
  if (!getLocalTime(&t, 10)) return;
  char a[6];
  strftime(a, sizeof a, "%H:%M", &t);
  tft.setTextPadding(80);
  text(a, 474, 12, 4, TFT_WHITE, TFT_BLACK, TR_DATUM);
  tft.setTextPadding(0);
}

// the part that changes every second
void tickFace() {
  struct tm t;
  if (!getLocalTime(&t, 10) || t.tm_sec == lastSec) return;
  lastSec = t.tm_sec;
  if (face() == 1) {
    float a[3] = {(t.tm_hour % 12) * 30 + t.tm_min * 0.5f, t.tm_min * 6.0f, t.tm_sec * 6.0f};
    if (oldA[2] >= 0) hand(oldA[2], 125, 3, TFT_BLACK);
    if (oldA[1] >= 0 && oldA[1] != a[1]) hand(oldA[1], 115, 7, TFT_BLACK);
    if (oldA[0] >= 0 && oldA[0] != a[0]) hand(oldA[0], 78, 9, TFT_BLACK);
    hand(a[0], 78, 8, TFT_WHITE);
    hand(a[1], 115, 6, TFT_CYAN);
    hand(a[2], 125, 2, TFT_RED);
    tft.fillSmoothCircle(160, 160, 8, TFT_WHITE, TFT_BLACK);
    memcpy(oldA, a, sizeof a);
  } else {
    char hm[6], d[16];
    strftime(hm, sizeof hm, "%H:%M", &t);
    strftime(d, sizeof d, "%d.%m.%Y", &t);
    if (face() == 2) {
      tft.setTextSize(2);
      tft.setTextPadding(360);
      text(hm, 240, 40, 7, TFT_WHITE, TFT_BLACK, TC_DATUM);
      tft.setTextPadding(0);
      tft.setTextSize(1);
      tft.fillRect(60, 158, t.tm_sec * 6, 6, TFT_CYAN);
      tft.fillRect(60 + t.tm_sec * 6, 158, 360 - t.tm_sec * 6, 6, TFT_NAVY);
      text(d, 240, 190, 4, TFT_LIGHTGREY, TFT_BLACK, MC_DATUM);
    } else if (face() == 3) {
      text(hm, 16, 14, 4, TFT_WHITE);
      text(d, 464, 14, 4, TFT_LIGHTGREY, TFT_BLACK, TR_DATUM);
    }
  }
}

void drawFace() {
  tft.fillScreen(TFT_BLACK);
  lastSec = -1;
  oldA[0] = oldA[1] = oldA[2] = -1;
  String in = num(inT, 1) + " C", out = num(outT, 1) + " C";
  if (face() == 1) {
    for (int i = 0; i < 60; i++) {
      float r = radians(i * 6.0);
      int len = i % 5 ? 6 : 16;
      tft.drawWideLine(160 + sin(r) * 150, 160 - cos(r) * 150, 160 + sin(r) * (150 - len), 160 - cos(r) * (150 - len),
                       i % 5 ? 1 : 4, i % 5 ? TFT_DARKGREY : TFT_WHITE, TFT_BLACK);
    }
    text("Indoor", 400, 34, 2, TFT_CYAN, TFT_BLACK, MC_DATUM);
    text(in, 400, 62, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
    text("Outdoor", 400, 128, 2, TFT_CYAN, TFT_BLACK, MC_DATUM);
    text(out, 400, 156, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
    text("Air", 400, 222, 2, TFT_CYAN, TFT_BLACK, MC_DATUM);
    text(airWord(), 400, 250, 4, TFT_YELLOW, TFT_BLACK, MC_DATUM);
  } else if (face() == 2) {
    text("In " + in, 130, 260, 4, TFT_CYAN, TFT_BLACK, MC_DATUM);
    text("Out " + out, 350, 260, 4, TFT_YELLOW, TFT_BLACK, MC_DATUM);
  } else {
    const char *names[] = {"INDOOR", "OUTDOOR"};
    String temps[] = {in, out}, hums[] = {num(inH), num(outH)};
    for (int i = 0; i < 2; i++) {
      int x = 8 + i * 236;
      tft.fillRoundRect(x, 52, 228, 150, 14, TFT_NAVY);
      text(names[i], x + 114, 72, 4, TFT_CYAN, TFT_NAVY, MC_DATUM);
      tft.setTextSize(2);
      text(temps[i], x + 114, 122, 4, TFT_WHITE, TFT_NAVY, MC_DATUM);
      tft.setTextSize(1);
      text("Hum %" + hums[i], x + 114, 178, 4, TFT_WHITE, TFT_NAVY, MC_DATUM);
    }
    text("Air quality: " + airWord() + "  (PM2.5 " + num(pm25) + ")", 240, 236, 4, TFT_YELLOW, TFT_BLACK, MC_DATUM);
    text("Pollen: " + pollenWord(maxPollen()), 240, 280, 4, TFT_GREEN, TFT_BLACK, MC_DATUM);
  }
  tickFace();
}

void drawHomeScreen() {
  if (page == HOME && face() > 0) drawFace();
  else drawHome();
}

// ---------- light control ----------
String lId, lName, lState, lModes, lEffect, lEffects;
int lBri = 0, lKel = 0, lMin = 2700, lMax = 6500;
Page lightFrom = EV;
const uint32_t COLORS[] = {0xFF0000, 0xFF6000, 0xFFC000, 0x40FF00, 0x00FF80, 0x00FFFF, 0x0060FF, 0x4000FF, 0xC000FF, 0xFF0060};

bool canColor() { return lModes.indexOf("hs") >= 0 || lModes.indexOf("rgb") >= 0 || lModes.indexOf("xy") >= 0; }
bool canKelvin() { return lModes.indexOf("color_temp") >= 0; }
bool canDim() { return lModes.length() && lModes != "onoff"; }

void loadLight() {
  String r, part[8];
  lState = "?"; lModes = ""; lEffects = ""; lEffect = "";
  if (!haTemplate("{% set s = states['" + lId + "'] %}{{s.state}}\n{{s.attributes.brightness or 0}}\n"
                  "{{(s.attributes.supported_color_modes or [])|join(',')}}\n{{s.attributes.color_temp_kelvin or 0}}\n"
                  "{{s.attributes.min_color_temp_kelvin or 2700}}\n{{s.attributes.max_color_temp_kelvin or 6500}}\n"
                  "{{s.attributes.effect or ''}}\n{{(s.attributes.effect_list or [])|join('|')}}", r)) return;
  int from = 0;
  for (int i = 0; i < 8 && from <= (int)r.length(); i++) {
    int end = r.indexOf('\n', from);
    if (end < 0) end = r.length();
    part[i] = r.substring(from, end);
    from = end + 1;
  }
  lState = part[0]; lBri = part[1].toInt(); lModes = part[2]; lKel = part[3].toInt();
  lMin = part[4].toInt(); lMax = part[5].toInt(); lEffect = part[6]; lEffects = part[7];
}

void lightCall(const String &extra, const char *service = "turn_on") {
  String r;
  request(cfg("haurl") + "/api/services/light/" + service, "{\"entity_id\":\"" + lId + "\"" + extra + "}", r, cfg("hatok"));
}

void drawPower() { button(6, 50, 150, 48, lState == "on" ? "Turn off" : "Turn on", lState == "on" ? TFT_ORANGE : TFT_DARKGREY); }

void drawBri() {
  int pct = lState == "on" ? lBri * 100 / 255 : 0, w = 468 * pct / 100;
  tft.fillRect(6, 108, w, 40, TFT_YELLOW);
  tft.fillRect(6 + w, 108, 468 - w, 40, TFT_DARKGREY);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_BLACK);
  tft.drawString("Brightness %" + String(pct), 240, 128, 4);
}

void drawEffect() {
  button(6, 268, 70, 46, "<", TFT_NAVY);
  button(404, 268, 70, 46, ">", TFT_NAVY);
  tft.fillRect(80, 268, 320, 46, TFT_BLACK);
  String t = lEffect.length() && lEffect != "None" ? ascii(lEffect) : String("Pick effect");
  text(t.substring(0, 22), 240, 291, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
}

void drawLight() {
  header(lName.substring(0, 20));
  if (lState == "?" || lState == "unavailable") {
    text("Light unavailable", 240, 170, 4, TFT_ORANGE, TFT_BLACK, MC_DATUM);
    return;
  }
  drawPower();
  String what = String(canColor() ? "Color " : "") + (canKelvin() ? "White " : "") + (lEffects.length() ? "Effect" : "");
  text(what, 468, 74, 2, TFT_LIGHTGREY, TFT_BLACK, MR_DATUM);
  if (canDim()) drawBri();
  if (canKelvin())  // warm yellow on the left to cool white on the right
    for (int x = 0; x < 468; x += 12)
      tft.fillRect(6 + x, 158, 12, 40, tft.color565(255, 147 + x * 100 / 468, 40 + x * 215 / 468));
  if (canColor())
    for (int i = 0; i < 10; i++)
      tft.fillRoundRect(6 + i * 47, 208, 44, 50, 8, tft.color565(COLORS[i] >> 16, (COLORS[i] >> 8) & 255, COLORS[i] & 255));
  if (lEffects.length()) drawEffect();
}

// next/previous effect in the list
void stepEffect(int dir) {
  int count = 1, index = -1, from = 0;
  for (char c : lEffects) count += c == '|';
  for (int i = 0; i < count; i++) {
    int end = lEffects.indexOf('|', from);
    if (end < 0) end = lEffects.length();
    if (lEffects.substring(from, end) == lEffect) index = i;
    from = end + 1;
  }
  index = index < 0 ? (dir > 0 ? 0 : count - 1) : (index + dir + count) % count;
  from = 0;
  for (int i = 0; i < index; i++) from = lEffects.indexOf('|', from) + 1;
  int end = lEffects.indexOf('|', from);
  lEffect = lEffects.substring(from, end < 0 ? lEffects.length() : end);
  String safe = lEffect;
  safe.replace("\\", "\\\\");
  safe.replace("\"", "\\\"");
  lState = "on";
  drawEffect();
  drawPower();
  lightCall(",\"effect\":\"" + safe + "\"");
}

void tapLight(int x, int y) {
  if (lState == "?" || lState == "unavailable") return;
  if (y >= 50 && y < 100 && x < 160) {
    lState = lState == "on" ? "off" : "on";
    lightCall("", lState == "on" ? "turn_on" : "turn_off");
  } else if (y >= 104 && y < 152 && canDim()) {
    int pct = constrain((x - 6) * 100 / 460, 1, 100);
    lBri = (pct * 255 + 99) / 100;
    lState = "on";
    lightCall(",\"brightness_pct\":" + String(pct));
  } else if (y >= 156 && y < 202 && canKelvin()) {
    lKel = lMin + (lMax - lMin) * constrain(x - 6, 0, 468) / 468;
    lState = "on";
    lightCall(",\"color_temp_kelvin\":" + String(lKel));
  } else if (y >= 206 && y < 262 && canColor()) {
    uint32_t c = COLORS[constrain((x - 6) / 47, 0, 9)];
    lState = "on";
    lightCall(",\"rgb_color\":[" + String(c >> 16) + "," + String((c >> 8) & 255) + "," + String(c & 255) + "]");
  } else if (y >= 266 && lEffects.length() && (x < 90 || x > 390)) {
    stepEffect(x < 90 ? -1 : 1);
    return;
  } else return;
  drawPower();
  if (canDim()) drawBri();
}

// ---------- Gemini (typed questions) ----------
extern const uint8_t caStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t caEnd[] asm("_binary_x509_crt_bundle_end");
String gemAnswer;
int gemFrom = 0, gemNext = 0;

// returns the answer, or an error message
String askGemini(const String &question) {
  if (!cfg("gem").length()) return "First enter your Gemini key from your phone.";
  if (WiFi.status() != WL_CONNECTED) return "No internet.";
  JsonDocument d;
  d["systemInstruction"]["parts"][0]["text"] = "Answer briefly in English: at most 35 words, plain text, no emoji, no bullet points.";
  d["contents"][0]["parts"][0]["text"] = question;
  String body;
  serializeJson(d, body);
  // fast light model first; the other one if busy
  const char *models[] = {"gemini-flash-lite-latest", "gemini-flash-latest"};
  int code = 0;
  String r;
  for (const char *model : models) {
    NetworkClientSecure client;
    client.setCACertBundle(caStart, caEnd - caStart);
    HTTPClient http;
    http.setTimeout(20000);
    if (!http.begin(client, "https://generativelanguage.googleapis.com/v1beta/models/" + String(model) + ":generateContent")) return "Connection failed.";
    http.addHeader("x-goog-api-key", cfg("gem"));
    http.addHeader("Content-Type", "application/json");
    unsigned long asked = millis();
    code = http.POST(body);
    r = code > 0 ? http.getString() : String();
    Serial.printf("GEM %s kod=%d sure=%lu ms\n", model, code, millis() - asked);
    http.end();
    if (code > 0 && code != 500 && code != 503 && code != 404 && code != 429) break;  // also fall back on timeout
  }
  if (code == 429) return "Quota exceeded, try again later.";
  if (code == 400 || code == 403) return "Key was rejected.";
  if (code != 200) return "Gemini did not answer (" + String(code) + ").";
  JsonDocument filter, answer;
  filter["candidates"][0]["content"]["parts"][0]["text"] = true;
  if (deserializeJson(answer, r, DeserializationOption::Filter(filter))) return "Could not read the answer.";
  String out;
  for (JsonVariant part : answer["candidates"][0]["content"]["parts"].as<JsonArray>()) out += part["text"] | "";
  out.trim();
  return out.length() ? out : "Empty answer.";
}

// ---------- spoken answers: Home Assistant makes a WAV, saved to SD, played by the DAC (GPIO26) ----------
// timer interrupt instead of DMA: one DAC sample every 45 us
static uint8_t ring[4096];
volatile uint32_t ringIn = 0, ringOut = 0;
void IRAM_ATTR audioTick() {
  if (ringOut != ringIn) { dac_ll_update_output_value(DAC_CHAN_1, ring[ringOut & 4095]); ringOut = ringOut + 1; }
}

String toSpeak;  // answer to a phone question: spoken from loop()
void playWav(const char *path) {
  File f = SD.open(path, FILE_READ);
  if (!f) return;
  uint8_t head[128];
  int n = f.read(head, sizeof head), start = 44;
  for (int i = 12; i + 8 < n; i++)
    if (!memcmp(head + i, "data", 4)) { start = i + 8; break; }
  f.seek(start);
  noTone(SPK);
  delay(30);
  dacWrite(SPK, 128);  // enable the DAC
  ringIn = ringOut = 0;
  hw_timer_t *timer = timerBegin(1000000);
  timerAttachInterrupt(timer, audioTick);
  timerAlarm(timer, 45, true, 0);  // ~22 kHz
  static int16_t in[512];
  uint16_t x, y;
  unsigned long began = millis(), lastCheck = 0;
  uint32_t played = 0;
  while ((n = f.read((uint8_t *)in, sizeof in)) > 1) {
    for (int i = 0; i < n / 2; i++) {
      while (ringIn - ringOut >= sizeof ring) delay(1);
      ring[ringIn & 4095] = (in[i] >> 8) + 128;
      ringIn = ringIn + 1;
      played++;
    }
    if (millis() - lastCheck > 100) {
      lastCheck = millis();
      if (tft.getTouch(&x, &y, 180)) break;  // tap to stop
      server.handleClient();
      if (toSpeak.length()) break;           // a new question arrived
    }
  }
  while (ringOut != ringIn) delay(1);
  timerEnd(timer);
  dacDisable(SPK);
  f.close();
  Serial.printf("SES calinan=%u sure=%lu ms\n", played, millis() - began);
}

void speak(String t) {
  if (!prefs.getBool("sound", true) || !sdOk) return;
  t.replace("*", "");
  String engine, r;
  if (!haTemplate("{{ states.tts|map(attribute='entity_id')|list|first }}", engine)) return;
  JsonDocument d, res;
  d["engine_id"] = engine;
  d["message"] = t;
  d["language"] = "en";
  d["options"]["preferred_format"] = "wav";
  d["options"]["preferred_sample_rate"] = 22050;
  d["options"]["preferred_sample_channels"] = 1;
  d["options"]["preferred_sample_bytes"] = 2;
  String body;
  serializeJson(d, body);
  int code = request(cfg("haurl") + "/api/tts_get_url", body, r, cfg("hatok"));
  Serial.printf("SES motor=%s url=%d\n", engine.c_str(), code);
  if (code != 200 || deserializeJson(res, r)) return;
  HTTPClient http;
  http.setTimeout(20000);
  if (!http.begin(cfg("haurl") + String(res["path"] | ""))) return;
  code = http.GET();
  int got = 0;
  if (code == 200) {
    File f = SD.open("/ses.wav", FILE_WRITE);
    if (f) { got = http.writeToStream(&f); f.close(); }
  }
  http.end();
  Serial.printf("SES indir=%d bayt=%d\n", code, got);
  if (got > 100) playWav("/ses.wav");
}

// writes what fits on screen, "More" button for the rest
void drawAnswer() {
  tft.fillRect(0, 100, 480, 220, TFT_BLACK);
  String t = ascii(gemAnswer), clean;
  t.replace("\n", " ");
  t.replace("\xE2\x80\x99", "'");
  for (char c : t) if ((uint8_t)c >= 32 && (uint8_t)c < 127 && c != '*') clean += c;
  int pos = gemFrom;
  for (int line = 0; line < 6 && pos < (int)clean.length(); line++) {
    int end = pos, last = pos;
    while (end < (int)clean.length() && tft.textWidth(clean.substring(pos, end + 1), 4) <= 456) {
      if (clean[end] == ' ') last = end;
      end++;
    }
    if (end < (int)clean.length() && last > pos) end = last;
    text(clean.substring(pos, end), 12, 104 + line * 28, 4, TFT_WHITE);
    pos = end;
    while (pos < (int)clean.length() && clean[pos] == ' ') pos++;
  }
  gemNext = pos < (int)clean.length() ? pos : 0;
  if (gemNext || gemFrom) button(300, 274, 174, 42, gemNext ? "More >" : "Start over", TFT_DARKGREY);
}

void drawGemini() {
  header("Gemini");
  button(6, 50, 152, 44, "Advice", TFT_DARKGREEN);
  button(164, 50, 152, 44, "Fact", TFT_NAVY);
  button(322, 50, 152, 44, "Joke", TFT_NAVY);
  if (!gemAnswer.length()) gemAnswer = "Tap a button, or on your phone open " + WiFi.localIP().toString() + "/sor and type.";
  drawAnswer();
}

void tapGemini(int x, int y) {
  if (y >= 274 && x >= 300 && (gemNext || gemFrom)) { gemFrom = gemNext; drawAnswer(); return; }
  if (y < 50 || y >= 98) return;
  String q = x < 160 ? "Indoors it is " + num(inT, 1) + " degrees C, humidity percent " + num(inH) + ", outdoors " + num(outT, 1) +
                       " degrees C, air quality " + airWord() + ", pollen " + pollenWord(maxPollen()) + ". Give short advice for today."
           : x < 320 ? "Tell me a lesser-known, interesting and true fact on a random topic, number " + String(esp_random() % 1000) + "."
                     : "Tell a short, clean joke. Number " + String(esp_random() % 1000) + ".";
  gemFrom = 0;
  gemAnswer = "Thinking...";
  drawAnswer();
  gemAnswer = askGemini(q);
  drawAnswer();
  speak(gemAnswer);
  lastTouch = millis();
}

void drawList() {
  header(page == EV ? "Home" : page == PITIR ? "Pitir" : "Videos");
  int count = page == VIDEOS ? videoCount : itemCount;
  if (!count) {
    String msg = page == VIDEOS ? (sdOk ? "/mjpeg folder is empty" : "No SD card")
               : page == EV ? "Pick devices from your phone" : "No Pitir device found";
    text(msg, 240, 150, 4, TFT_ORANGE, TFT_BLACK, MC_DATUM);
    if (page != VIDEOS) text("Address: " + WiFi.localIP().toString() + "/ha", 240, 190, 2, TFT_LIGHTGREY, TFT_BLACK, MC_DATUM);
    return;
  }
  for (int r = 0; r < ROWS && listTop + r < count; r++) {
    int i = listTop + r, y = 52 + r * 66;
    bool on = page != VIDEOS && (items[i].state == "on" || items[i].state == "open");
    uint16_t bg = on ? TFT_ORANGE : TFT_NAVY;
    tft.fillRoundRect(6, y, 400, 60, 8, bg);
    String label = page == VIDEOS ? videos[i] : items[i].name;
    text(label.substring(0, 28), 16, y + 10, 4, TFT_WHITE, bg);
    if (page != VIDEOS) text(items[i].state, 16, y + 40, 2, TFT_WHITE, bg);
    if (page != VIDEOS && items[i].id.startsWith("light.")) button(318, y + 6, 82, 48, "Edit", TFT_DARKGREY);
  }
  if (count > ROWS) {
    button(414, 52, 60, 126, "^", TFT_DARKGREY);
    button(414, 184, 60, 126, "v", TFT_DARKGREY);
  }
}

void drawHava() {
  header("Air");
  String rows[][2] = {
    {"Quality", airWord() + " (" + num(aqi) + ")"}, {"PM2.5", num(pm25, 1)}, {"PM10", num(pm10, 1)},
    {"Grass pollen", pollenWord(pGrass)}, {"Birch pollen", pollenWord(pBirch)},
    {"Olive pollen", pollenWord(pOlive)}, {"Ragweed", pollenWord(pRag)}};
  for (int i = 0; i < 7; i++) {
    int y = 56 + i * 34;
    text(rows[i][0], 40, y, 4, TFT_CYAN);
    text(rows[i][1], 440, y, 4, TFT_WHITE, TFT_BLACK, TR_DATUM);
  }
  text("Source: Open-Meteo / CAMS (model forecast)", 240, 306, 2, TFT_DARKGREY, TFT_BLACK, MC_DATUM);
}

void drawAyar() {
  header("Settings");
  text("On your phone: " + (apMode ? String("192.168.4.1") : WiFi.localIP().toString()), 20, 54, 4, TFT_WHITE);
  text(apMode ? "WiFi: CYD-Panel  Password: cydpanel" : "WiFi: " + WiFi.SSID(), 20, 84, 2, TFT_LIGHTGREY);
  button(20, 108, 190, 46, prefs.getBool("sound", true) ? "Sound: on" : "Sound: off", TFT_NAVY);
  button(220, 108, 240, 46, "LED: " + String(LEDS[ledMode]), TFT_NAVY);
  button(20, 160, 440, 46, "Home: " + String(FACES[prefs.getInt("face", 0) % 4]), TFT_DARKGREEN);
  button(20, 212, 80, 46, "-", TFT_NAVY);
  text("Brightness %" + String(bright() * 100 / 255), 240, 235, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
  button(380, 212, 80, 46, "+", TFT_NAVY);
  button(20, 264, 440, 46, "Calibrate touch", TFT_NAVY);
}

// wraps text into lines of at most 17 characters
int wrap(String t, int y, int maxLines, uint16_t color) {
  for (int l = 0; l < maxLines && t.length(); l++) {
    int cut = t.length() <= 17 ? t.length() : t.lastIndexOf(' ', 17);
    if (cut < 6) cut = min(17, (int)t.length());
    String line = t.substring(0, cut);
    t = t.substring(cut);
    t.trim();
    if (l == maxLines - 1 && t.length()) line += "..";
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(color, TFT_BLACK);
    tft.drawString(line, 256, y, 4);
    y += 27;
  }
  return y;
}

// full: whole screen (with cover); otherwise only the right side
void drawSpotify(bool full) {
  if (full) { header("Spotify"); artShown = "-"; drawSpotifyClock(); }
  if (!spId.length()) {
    text("Spotify not found", 240, 150, 4, TFT_ORANGE, TFT_BLACK, MC_DATUM);
    text("Add Spotify to Home Assistant", 240, 190, 2, TFT_LIGHTGREY, TFT_BLACK, MC_DATUM);
    return;
  }
  if (spArt != artShown) {
    artShown = spArt;
    tft.fillRect(6, 62, 240, 240, TFT_BLACK);
    if (!downloadArt() || !drawArt(6, 62)) {
      tft.fillRoundRect(6, 62, 240, 240, 12, TFT_DARKGREY);
      text("No cover", 126, 182, 4, TFT_WHITE, TFT_DARKGREY, MC_DATUM);
    }
  }
  tft.fillRect(250, 50, 230, 270, TFT_BLACK);
  int y = wrap(spTitle.length() ? spTitle : String("Nothing playing"), 56, 2, TFT_WHITE);
  wrap(spArtist, y + 4, 1, TFT_GREEN);
  button(254, 146, 107, 48, "-10 s", TFT_NAVY);
  button(367, 146, 107, 48, "+10 s", TFT_NAVY);
  button(254, 202, 70, 58, "|<<", TFT_DARKGREY);
  button(329, 202, 70, 58, spState == "playing" ? "||" : ">", TFT_DARKGREEN);
  button(404, 202, 70, 58, ">>|", TFT_DARKGREY);
  button(254, 266, 70, 48, "-", TFT_NAVY);
  text("%" + String((int)round(spVol * 100)), 364, 290, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
  button(404, 266, 70, 48, "+", TFT_NAVY);
}

// read the playback position from Home Assistant and seek from there
void seekBy(int sec) {
  String r;
  if (!haTemplate("{% set s = states['" + spId + "'] %}{{ ((s.attributes.media_position or 0) + "
                  "((now() - s.attributes.media_position_updated_at).total_seconds() if s.state == 'playing' "
                  "and s.attributes.media_position_updated_at else 0))|int }}", r)) return;
  spotifyCall("media_seek", ",\"seek_position\":" + String(max(0L, r.toInt() + sec)));
}

void drawVolume() {
  tft.setTextPadding(72);
  text("%" + String((int)round(spVol * 100)), 364, 290, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
  tft.setTextPadding(0);
}

// update the screen first, then send the command
void tapSpotify(int x, int y) {
  if (!spId.length() || x < 250) return;
  if (y >= 144 && y < 198) seekBy(x < 364 ? -10 : 10);
  else if (y >= 202 && y < 262) {
    if (x >= 327 && x <= 401) {
      spState = spState == "playing" ? "paused" : "playing";
      stateHold = millis() + 4000;
      button(329, 202, 70, 58, spState == "playing" ? "||" : ">", TFT_DARKGREEN);
      spotifyCall("media_play_pause");
    } else spotifyCall(x < 327 ? "media_previous_track" : "media_next_track");
    spRead = millis() - 3800;  // refresh after about 1 s
  } else if (y >= 266 && (x < 327 || x > 401)) {
    spVol = constrain(spVol + (x < 327 ? -0.05 : 0.05), 0.0, 1.0);
    drawVolume();
    volSendAt = millis() + 350;  // repeated presses become one command
    volHold = millis() + 6000;
  }
}

void show(Page p) {
  page = p;
  listTop = 0;
  if (p == HOME || p == MENUPAGE) drawHomeScreen();
  else if (p == EV || p == PITIR) { header("Loading"); loadItems(p == PITIR); drawList(); }
  else if (p == VIDEOS) { scanVideos(); drawList(); }
  else if (p == HAVA) drawHava();
  else if (p == GEMINI) { gemFrom = 0; drawGemini(); }
  else if (p == SPOTIFY) { header("Loading"); loadSpotify(); drawSpotify(true); }
  else if (p == AYAR) drawAyar();
  else if (p == NEFES) { header("Breathe 4-4"); breathStart = millis(); }
}

void calibrate(bool force) {
  uint16_t cal[5];
  if (!force && prefs.getBytes("cal4", cal, sizeof cal) == sizeof cal) { tft.setTouch(cal); return; }
  tft.fillScreen(TFT_BLACK);
  text("Tap the arrows in the corners", 240, 160, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
  tft.calibrateTouch(cal, TFT_WHITE, TFT_BLACK, 18);
  prefs.putBytes("cal4", cal, sizeof cal);
}

// 4 s in, 4 s hold, 4 s out, 4 s rest
void breathe() {
  static int lastPhase = -1, lastR = 0;
  unsigned long ms = (millis() - breathStart) % 16000;
  int phase = ms / 4000;
  float f = (ms % 4000) / 4000.0;
  int r = phase == 0 ? 35 + 75 * f : phase == 1 ? 110 : phase == 2 ? 110 - 75 * f : 35;
  if (phase != lastPhase) {
    const char *w[] = {"Breathe in", "Hold", "Breathe out", "Rest"};
    tft.setTextPadding(280);
    text(w[phase], 240, 300, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
    tft.setTextPadding(0);
    beep(phase == 0 ? 880 : phase == 2 ? 440 : 660, 120);
    lastPhase = phase;
  }
  if (r < lastR) tft.fillCircle(240, 165, lastR + 1, TFT_BLACK);
  if (r != lastR) tft.fillCircle(240, 165, r, TFT_DARKCYAN);
  lastR = r;
}

// ---------- video playback ----------

bool touched(uint16_t &x, uint16_t &y) { return tft.getTouch(&x, &y, 180); }
void waitRelease() { uint16_t x, y; while (touched(x, y)) delay(10); }

// left third: previous, right third: next, middle: exit
void playVideo(int index) {
  const size_t CAP = 40000;
  uint8_t *frame = (uint8_t *)malloc(CAP);
  if (!frame) return;
  static uint8_t chunk[2048];
  current = index;
  page = PLAY;
  while (page == PLAY) {
    File f = SD.open("/mjpeg/" + videos[current]);
    if (!f) break;
    tft.fillScreen(TFT_BLACK);
    size_t len = 0;
    uint8_t prev = 0;
    bool inFrame = false;
    int next = -1;
    unsigned long frameAt = millis();
    while (next < 0 && page == PLAY) {
      int n = f.read(chunk, sizeof chunk);
      if (n <= 0) { next = (current + 1) % videoCount; break; }
      for (int i = 0; i < n; i++) {
        uint8_t c = chunk[i];
        if (!inFrame) {
          if (prev == 0xFF && c == 0xD8) { inFrame = true; frame[0] = 0xFF; frame[1] = 0xD8; len = 2; }
        } else if (len >= CAP) {
          inFrame = false;  // frame too large, skip
        } else {
          frame[len++] = c;
          if (prev == 0xFF && c == 0xD9) {
            inFrame = false;
            if (jpeg.openRAM(frame, len, drawMCU)) {
              jpeg.setPixelType(RGB565_BIG_ENDIAN);
              shrink = jpeg.getHeight() > 320;
              shrinkX = (480 - jpeg.getWidth() * 3 / 4) / 2;
              shrinkY = 0;
              int x = shrink ? 0 : max(0, (480 - jpeg.getWidth()) / 2), y = shrink ? 0 : (320 - jpeg.getHeight()) / 2;
              jpeg.decode(x, y, 0);
              jpeg.close();
            }
            while (millis() - frameAt < 66) delay(1);  // 15 fps max
            frameAt = millis();
            uint16_t tx, ty;
            if (touched(tx, ty)) {
              waitRelease();
              if (tx < 160) next = (current + videoCount - 1) % videoCount;
              else if (tx > 320) next = (current + 1) % videoCount;
              else page = VIDEOS;
              break;
            }
            server.handleClient();
            if (page != PLAY) break;
          }
        }
        prev = c;
      }
    }
    f.close();
    if (next >= 0) current = next;
  }
  free(frame);
  lastTouch = millis();
  show(VIDEOS);
}

// ---------- web ----------
void sendPage(const String &body) { server.send(200, "text/html; charset=utf-8", String(FPSTR(PAGE_HEAD)) + body); }

// secret fields are never written back to the page; leaving them empty keeps the old value
String field(const char *key, const char *label, bool secret = false) {
  return String("<label>") + label + "<input name=" + key + (secret ? " type=password" : "") +
         " value=\"" + (secret ? String("") : html(cfg(key))) + "\"" +
         (secret && cfg(key).length() ? " placeholder=\"saved (leave empty to keep)\"" : "") + "></label>";
}

void webRoot() {
  sendPage("<h2>Settings</h2><form method=post action=/save>" +
    field("ssid", "WiFi name") + field("pass", "WiFi password", true) +
    field("city", "City (for outdoor weather)") +
    field("blynk", "Blynk Auth Token", true) + field("pinT", "Blynk temperature pin (e.g. v0)") +
    field("pinH", "Blynk humidity pin (e.g. v1)") +
    field("haurl", "Home Assistant address (e.g. http://192.168.1.10:8123)") +
    field("hatok", "Home Assistant long-lived access token", true) +
    field("gem", "Gemini API key", true) +
    "<button>Save</button></form>");
}

void webSave() {
  String oldCity = cfg("city");
  const char *keys[] = {"ssid","pass","city","blynk","pinT","pinH","haurl","hatok","gem"};
  for (auto k : keys) {
    String v = server.arg(k);
    v.trim();
    bool secret = !strcmp(k, "pass") || !strcmp(k, "blynk") || !strcmp(k, "hatok") || !strcmp(k, "gem");
    if (secret && !v.length()) continue;
    if (!strcmp(k, "haurl")) while (v.endsWith("/")) v.remove(v.length() - 1);
    prefs.putString(k, v);
  }
  if (cfg("city") != oldCity) { prefs.remove("lat"); prefs.remove("lon"); }
  sendPage("<p>Saved. The device is restarting.</p>");
  delay(800);
  ESP.restart();
}

void webHa() {
  String r;
  if (!haTemplate("{% for s in states if s.domain in ['switch','light','fan','input_boolean','scene','script',"
                  "'cover','button','input_button','sensor'] %}{{s.entity_id}}|{{s.name}}\n{% endfor %}", r)) {
    sendPage("<p>Cannot reach Home Assistant. Check the address and token.</p>");
    return;
  }
  String sel = "," + cfg("sel") + ",";
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", FPSTR(PAGE_HEAD));
  server.sendContent("<h2>Show on screen</h2><form method=post action=/sel><button>Save</button>");
  int from = 0;
  while (from < (int)r.length()) {
    int end = r.indexOf('\n', from);
    if (end < 0) end = r.length();
    int a = r.indexOf('|', from);
    if (a > 0 && a < end) {
      String id = r.substring(from, a);
      server.sendContent("<label><input type=checkbox name=e value=\"" + html(id) + "\"" +
        (sel.indexOf("," + id + ",") >= 0 ? " checked" : "") + ">" + html(r.substring(a + 1, end)) + "</label>");
    }
    from = end + 1;
  }
  server.sendContent("<button>Save</button></form>");
  server.sendContent("");
}

void webSel() {
  String sel;
  int count = 0;
  for (int i = 0; i < server.args() && count < MAX_ITEMS; i++) {
    String v = server.arg(i);
    // only Home Assistant ID characters (they go into a template)
    bool ok = server.argName(i) == "e" && v.length();
    for (char c : v) ok = ok && (isalnum((unsigned char)c) || c == '_' || c == '.');
    if (!ok) continue;
    if (sel.length()) sel += ',';
    sel += v;
    count++;
  }
  prefs.putString("sel", sel);
  sendPage("<p>Saved (" + String(count) + " devices).</p>");
}

File upFile;
bool upOk = false;

void webUpload() {
  HTTPUpload &u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    String n = u.filename.substring(u.filename.lastIndexOf('/') + 1);
    upOk = sdOk && n.endsWith(".mjpeg") && !n.startsWith(".");
    if (upOk) {
      SD.mkdir("/mjpeg");
      upFile = SD.open("/mjpeg/" + n, FILE_WRITE);
      upOk = upFile;
    }
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (upOk && upFile.write(u.buf, u.currentSize) != u.currentSize) upOk = false;
  } else if (upFile) {
    if (u.status == UPLOAD_FILE_ABORTED) upOk = false;
    upFile.close();
  }
}

void webAsk() {
  String q = server.arg("q"), a;
  q.trim();
  if (server.method() == HTTP_POST && q.length()) {
    a = askGemini(q.substring(0, 600));
    gemAnswer = a;
    gemFrom = 0;
    lastTouch = millis();
    if (dimmed) { light(bright()); dimmed = false; }
    if (page != PLAY) show(GEMINI);
  }
  sendPage("<h2>Ask Gemini</h2><form method=post action=/sor><textarea name=q rows=4 style='width:100%;font:inherit'>" + html(q) +
           "</textarea><button>Ask</button></form><p style='white-space:pre-wrap'>" + html(a) + "</p>");
  toSpeak = a;
}

void startWeb() {
  server.on("/sor", webAsk);
  server.on("/", webRoot);
  server.on("/save", HTTP_POST, webSave);
  server.on("/ha", webHa);
  server.on("/sel", HTTP_POST, webSel);
  server.on("/video", []() { sendPage(FPSTR(PAGE_VIDEO)); });
  server.on("/upload", HTTP_POST, []() {
    server.send(200, "text/plain; charset=utf-8", upOk ? "Uploaded." : "Upload failed (check SD card / free space).");
  }, webUpload);
  server.begin();
}

void findCity() {
  if (cfg("lat").length() || !cfg("city").length()) return;
  String r;
  JsonDocument d;
  if (request("http://geocoding-api.open-meteo.com/v1/search?count=1&language=en&name=" + urlEncode(cfg("city")), "", r) == 200
      && !deserializeJson(d, r) && d["results"][0]["latitude"].is<float>()) {
    prefs.putString("lat", String(d["results"][0]["latitude"].as<float>(), 4));
    prefs.putString("lon", String(d["results"][0]["longitude"].as<float>(), 4));
  }
}

// ---------- main ----------
void setup() {
  Serial.begin(115200);
  prefs.begin("panel");
  tft.init();
  tft.setRotation(3);  // landscape: USB on the left, SD slot on top
  ledcAttach(TFT_LIGHT, 5000, 8);
  light(255);
  for (int pin : {LED_R, LED_G, LED_B}) ledcAttach(pin, 5000, 8);
  led(0);
  ledMode = prefs.getInt("ledm", 0) % 8;
  light(bright());
  calibrate(false);

  sdSPI.begin(18, 19, 23, SD_CS);
  sdOk = SD.begin(SD_CS, sdSPI, 20000000);

  tft.fillScreen(TFT_BLACK);
  text("Connecting...", 240, 160, 4, TFT_WHITE, TFT_BLACK, MC_DATUM);
  if (cfg("ssid").length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(cfg("ssid").c_str(), cfg("pass").c_str());
    for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  }
  if (WiFi.status() != WL_CONNECTED) {
    apMode = true;
    WiFi.mode(WIFI_AP);
    WiFi.softAP("CYD-Panel", "cydpanel");
  }
  startWeb();
  configTzTime("<+03>-3"  /* your time zone (this is UTC+3) */, "pool.ntp.org", "time.google.com");
  findCity();
  fetchData();
  lastTouch = millis();
  show(HOME);
}

void tap(int x, int y) {
  beep(1500, 20);
  if (page != HOME && page != MENUPAGE && x < 80 && y < 50) { show(page == AYAR || !face() ? HOME : MENUPAGE); return; }  // leaving Settings shows the chosen face
  if (page == ISIK) { if (x < 80 && y < 50) show(lightFrom); else tapLight(x, y); return; }
  if (page == HOME && face()) { show(MENUPAGE); return; }  // tap the face: menu
  if (page == HOME || page == MENUPAGE) {
    if (y < 196) { fetchData(); drawHomeScreen(); return; }  // tap the top: refresh
    const Page p[] = {EV, VIDEOS, PITIR, NEFES, HAVA, AYAR};
    if (y < 206) return;
    int i = (y - 206) / 58 * 4 + min(x / 118, 3);
    show(i < 6 ? p[i] : x < 358 ? SPOTIFY : GEMINI);
  } else if (page == EV || page == PITIR || page == VIDEOS) {
    int count = page == VIDEOS ? videoCount : itemCount;
    if (x >= 410 && y >= 52 && count > ROWS) {
      int next = listTop + (y < 181 ? -ROWS : ROWS);
      if (next >= 0 && next < count) { listTop = next; drawList(); }
    } else if (x < 410 && y >= 52 && y < 52 + ROWS * 66) {
      int i = listTop + (y - 52) / 66;
      if (i >= count) return;
      if (page == VIDEOS) playVideo(i);
      else if (items[i].id.startsWith("light.") && x >= 310) {
        lId = items[i].id; lName = items[i].name; lightFrom = page; page = ISIK;
        header("Loading"); loadLight(); drawLight();
      }
      else if (switchable(items[i].id)) {
        toggle(items[i].id);
        flash(0xFFFFFF);  // command sent
        delay(400);
        int top = listTop;
        loadItems(page == PITIR);
        listTop = top;
        drawList();
      }
    }
  } else if (page == GEMINI) {
    tapGemini(x, y);
  } else if (page == SPOTIFY) {
    tapSpotify(x, y);
  } else if (page == AYAR) {
    if (y >= 108 && y < 156) {
      if (x < 215) prefs.putBool("sound", !prefs.getBool("sound", true));
      else { ledMode = (ledMode + 1) % 8; prefs.putInt("ledm", ledMode); }
    } else if (y >= 160 && y < 208) prefs.putInt("face", (prefs.getInt("face", 0) + 1) % 4);
    else if (y >= 212 && y < 260 && (x < 120 || x > 360)) {
      prefs.putInt("bri", constrain(bright() + (x < 120 ? -25 : 25), 30, 255));
      light(bright());
    } else if (y >= 264) calibrate(true);
    else return;
    drawAyar();
  }
}

// home: air quality, Spotify: playback state, Breathe: phase color
void updateLed() {
  uint32_t c = 0;
  const uint32_t fixed[] = {0, 0, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0x8000FF};
  if (ledMode == 1 || page == PLAY) c = 0;
  else if (ledMode >= 2 && ledMode <= 6) c = dimmed ? 0 : fixed[ledMode];
  else if (ledMode == 7) {  // rainbow
    int h = (millis() / 20) % 768, v = h % 256;
    c = dimmed ? 0 : h < 256 ? ((255 - v) << 16) | (v << 8) : h < 512 ? ((255 - v) << 8) | v : (v << 16) | (255 - v);
  }
  else if (millis() < flashUntil) c = flashColor;
  else if (page == NEFES) {
    const uint32_t phase[] = {0x0060FF, 0xFFFFFF, 0x00FF40, 0x400080};
    c = phase[((millis() - breathStart) % 16000) / 4000];
  } else if (dimmed) c = 0;
  else if (page == SPOTIFY) c = spState == "playing" ? 0x00FF00 : 0xFF6000;
  else if (!isnan(aqi)) c = aqi <= 40 ? 0x00FF00 : aqi <= 60 ? 0xFFA000 : 0xFF0000;
  led(c);
}

void loop() {
  if (toSpeak.length()) { String t = toSpeak; toSpeak = ""; speak(t); }
  updateLed();
  server.handleClient();
  uint16_t x, y;
  if (touched(x, y)) {
    lastTouch = millis();
    bool wasDim = dimmed;
    if (dimmed) { light(bright()); dimmed = false; }
    waitRelease();
    if (!wasDim) tap(x, y);
  }
  if (!dimmed && page != NEFES && !(page == SPOTIFY && spState == "playing") && millis() - lastTouch > 120000) { light(min(40, bright())); dimmed = true; }
  if (page == NEFES) breathe();
  if (volSendAt && millis() > volSendAt) {
    volSendAt = 0;
    spotifyCall("volume_set", ",\"volume_level\":" + String(spVol, 2));
  }
  if (page == SPOTIFY && !volSendAt && millis() - spRead > 5000 && millis() - lastTouch > 800) {
    bool had = spId.length();
    if (had) {  // HA polls only every ~30 s; ask it to update now
      String r;
      request(cfg("haurl") + "/api/services/homeassistant/update_entity", "{\"entity_id\":\"" + spId + "\"}", r, cfg("hatok"));
    }
    String before = spId + spState + spTitle + spArt + String(spVol);
    loadSpotify();
    if (before != spId + spState + spTitle + spArt + String(spVol)) drawSpotify(!had);
  }
  if (page == MENUPAGE && millis() - lastTouch > 30000) show(HOME);  // return to the home face
  if (page == HOME && face()) tickFace();
  else if ((page == HOME || page == MENUPAGE || page == SPOTIFY) && millis() - lastClock > 1000) {
    if (page == SPOTIFY) drawSpotifyClock(); else drawClock();
    lastClock = millis();
  }
  if (millis() - lastData > 600000) { findCity(); fetchData(); if (page == HOME || page == MENUPAGE) drawHomeScreen(); }
  delay(10);
}
