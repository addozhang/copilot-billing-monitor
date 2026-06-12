#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClient.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <math.h>

// ===== Constants =====
#define CONFIG_MAGIC 0xC0B1C0B1
#define AP_SSID "FuBo-Copilot"
#define AP_PASS "12345678"
#define DNS_PORT 53
#define WEB_PORT 80
#define REFRESH_INTERVAL 300000  // 5 minutes

// ===== Colors =====
#define BG_COLOR      0x0000
#define RING_BG       0x2104
#define RING_MONTH    0x07FF
#define RING_TODAY    0xFD20
#define TEXT_PRIMARY  0xFFFF
#define TEXT_DIM      0x8410
#define TEXT_ACCENT   0x07E0
#define TEXT_WARN     0xFD20

// ===== Config struct =====
struct Config {
  uint32_t magic;
  char ssid[32];
  char password[64];
  char apiUrl[128];
};

// ===== Globals =====
TFT_eSPI tft = TFT_eSPI();
ESP8266WebServer webServer(WEB_PORT);
DNSServer dnsServer;
Config config;
bool apMode = false;
unsigned long lastFetch = 0;

struct BillingData {
  float monthGross;
  float monthAmount;
  float todayGross;
  float todayAmount;
  bool valid;
};
BillingData billing = {0, 0, 0, 0, false};

// ===== EEPROM =====
void loadConfig() {
  EEPROM.begin(512);
  EEPROM.get(0, config);
  EEPROM.end();

  if (config.magic != CONFIG_MAGIC) {
    memset(&config, 0, sizeof(config));
    config.magic = CONFIG_MAGIC;
    strncpy(config.apiUrl, "http://YOUR_SERVER_IP:8080/billing", sizeof(config.apiUrl));
  }
}

void saveConfig() {
  config.magic = CONFIG_MAGIC;
  EEPROM.begin(512);
  EEPROM.put(0, config);
  EEPROM.commit();
  EEPROM.end();
}

// ===== Captive portal HTML =====
const char PORTAL_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>FuBo Copilot Setup</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:-apple-system,sans-serif;background:#0a0a0a;color:#e0e0e0;padding:20px}
.container{max-width:400px;margin:0 auto}
h1{color:#07ffe0;font-size:1.4em;margin-bottom:20px;text-align:center}
.field{margin-bottom:16px}
label{display:block;font-size:0.85em;color:#888;margin-bottom:4px}
input,select{width:100%;padding:12px;border:1px solid #333;border-radius:8px;background:#1a1a1a;color:#fff;font-size:1em}
input:focus{outline:none;border-color:#07ffe0}
.btn{width:100%;padding:14px;border:none;border-radius:8px;background:#07ffe0;color:#000;font-size:1em;font-weight:bold;cursor:pointer;margin-top:10px}
.btn:active{background:#05ccb0}
.status{text-align:center;margin-top:16px;color:#888;font-size:0.9em}
#networks{margin-bottom:16px}
.net-item{padding:10px;border:1px solid #333;border-radius:6px;margin-bottom:6px;cursor:pointer;display:flex;justify-content:space-between}
.net-item:hover{border-color:#07ffe0}
.signal{color:#07ffe0;font-size:0.85em}
</style>
</head>
<body>
<div class="container">
<h1>// FuBo Copilot Setup</h1>
<div id="networks"><div class="status">Scanning WiFi...</div></div>
<form id="form" onsubmit="return save()">
<div class="field">
<label>WiFi SSID</label>
<input id="ssid" name="ssid" required placeholder="Select or type">
</div>
<div class="field">
<label>WiFi Password</label>
<input id="pass" name="pass" type="password" placeholder="Enter password">
</div>
<div class="field">
<label>API URL</label>
<input id="api" name="api" value="http://YOUR_SERVER_IP:8080/billing">
</div>
<button class="btn" type="submit">Save & Connect</button>
</form>
<div class="status" id="msg"></div>
</div>
<script>
fetch('/scan').then(r=>r.json()).then(list=>{
  let el=document.getElementById('networks');
  if(!list.length){el.innerHTML='<div class="status">No networks found</div>';return;}
  el.innerHTML='';
  list.forEach(n=>{
    let d=document.createElement('div');
    d.className='net-item';
    d.innerHTML='<span>'+n.ssid+'</span><span class="signal">'+n.rssi+' dBm</span>';
    d.onclick=()=>{document.getElementById('ssid').value=n.ssid};
    el.appendChild(d);
  });
});
function save(){
  let data={ssid:document.getElementById('ssid').value,
            pass:document.getElementById('pass').value,
            api:document.getElementById('api').value};
  document.getElementById('msg').innerText='Connecting...';
  fetch('/save',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(data)})
    .then(r=>r.json()).then(j=>{
      document.getElementById('msg').innerText=j.ok?'Connected! Rebooting...':'Failed: '+j.msg;
    });
  return false;
}
</script>
</body>
</html>
)rawliteral";

// ===== Web routes =====
void handlePortal() {
  webServer.send_P(200, "text/html", PORTAL_HTML);
}

void handleScan() {
  int n = WiFi.scanNetworks();
  String json = "[";
  for (int i = 0; i < n; i++) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + WiFi.SSID(i) + "\",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
  }
  json += "]";
  webServer.send(200, "application/json", json);
}

void handleSave() {
  String body = webServer.arg("plain");
  JsonDocument doc;
  deserializeJson(doc, body);

  String ssid = doc["ssid"].as<String>();
  String pass = doc["pass"].as<String>();
  String api  = doc["api"].as<String>();

  // Try connecting
  WiFi.begin(ssid.c_str(), pass.c_str());
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    strncpy(config.ssid, ssid.c_str(), sizeof(config.ssid) - 1);
    strncpy(config.password, pass.c_str(), sizeof(config.password) - 1);
    strncpy(config.apiUrl, api.c_str(), sizeof(config.apiUrl) - 1);
    saveConfig();
    webServer.send(200, "application/json", "{\"ok\":true}");
    delay(1000);
    ESP.restart();
  } else {
    WiFi.disconnect();
    webServer.send(200, "application/json", "{\"ok\":false,\"msg\":\"Connection failed\"}");
  }
}

// ===== AP provisioning mode =====
void startAPMode() {
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);

  dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());

  webServer.on("/", handlePortal);
  webServer.on("/scan", handleScan);
  webServer.on("/save", HTTP_POST, handleSave);
  webServer.onNotFound(handlePortal);
  webServer.begin();

  // Show provisioning screen
  tft.fillScreen(BG_COLOR);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(RING_MONTH, BG_COLOR);
  tft.drawString("WiFi Setup", 120, 60, 4);
  tft.setTextColor(TEXT_PRIMARY, BG_COLOR);
  tft.drawString("Connect to:", 120, 100, 2);
  tft.setTextColor(TEXT_ACCENT, BG_COLOR);
  tft.drawString(AP_SSID, 120, 125, 2);
  tft.setTextColor(TEXT_DIM, BG_COLOR);
  tft.drawString("Pass: " AP_PASS, 120, 150, 2);
  tft.drawString(WiFi.softAPIP().toString(), 120, 180, 2);
}

// ===== STA mode connection =====
bool connectSTA() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(config.ssid, config.password);

  tft.fillScreen(BG_COLOR);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TEXT_DIM, BG_COLOR);
  tft.drawString("Connecting...", 120, 110, 2);
  tft.drawString(config.ssid, 120, 135, 2);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    attempts++;
  }

  return WiFi.status() == WL_CONNECTED;
}

// ===== Fetch billing data =====
bool fetchBilling() {
  if (WiFi.status() != WL_CONNECTED) return false;

  WiFiClient client;
  HTTPClient http;
  http.begin(client, config.apiUrl);
  http.setTimeout(10000);

  int code = http.GET();
  if (code != 200) {
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();

  JsonDocument doc;
  if (deserializeJson(doc, payload)) return false;

  billing.monthGross  = doc["month"]["gross"].as<float>();
  billing.monthAmount = doc["month"]["amount"].as<float>();
  billing.todayGross  = doc["today"]["gross"].as<float>();
  billing.todayAmount = doc["today"]["amount"].as<float>();
  billing.valid = true;

  return true;
}

// ===== Drawing: Cyberpunk PCB-trace UI =====

// Additional colors
#define CLR_CIRCUIT   0x0A4A  // Dark cyan (circuit traces)
#define CLR_NODE_CYAN 0x07FF  // Cyan node
#define CLR_NODE_ORG  0xFB20  // Orange node
#define CLR_HEX_FRAME 0x0555  // Hexagon frame dark
#define CLR_TITLE     0x07EF  // Title cyan

// Draw a two-segment circuit trace
void drawCircuitTrace(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color) {
  tft.drawLine(x0, y0, x1, y1, color);
  tft.drawLine(x1, y1, x2, y2, color);
}

// Draw a glowing node
void drawNode(int x, int y, int r, uint16_t color) {
  tft.fillCircle(x, y, r, color);
  tft.drawCircle(x, y, r + 1, tft.color565(
    ((color >> 11) & 0x1F) * 4,
    ((color >> 5) & 0x3F) * 2,
    (color & 0x1F) * 4
  ));
}

// Draw hexagon
void drawHexagon(int cx, int cy, int r, uint16_t color) {
  int px[6], py[6];
  for (int i = 0; i < 6; i++) {
    float angle = (-90 + i * 60) * DEG_TO_RAD;
    px[i] = cx + r * cos(angle);
    py[i] = cy + r * sin(angle);
  }
  for (int i = 0; i < 6; i++) {
    tft.drawLine(px[i], py[i], px[(i+1)%6], py[(i+1)%6], color);
  }
}

// Draw progress bar
void drawProgressBar(int x, int y, int w, int h, float ratio, uint16_t bgColor, uint16_t fgColor) {
  tft.fillRoundRect(x, y, w, h, h/2, bgColor);
  int fillW = (int)(w * min(ratio, 1.0f));
  if (fillW > 0) {
    tft.fillRoundRect(x, y, fillW, h, h/2, fgColor);
  }
}

String formatCredits(float value) {
  if (value >= 10000) return String(value / 1000, 1) + "K";
  if (value >= 1000) return String((int)value);
  return String((int)value);
}

String formatAmount(float value) {
  if (value >= 1000) return "$" + String((int)value);
  return "$" + String(value, 1);
}

void drawUI() {
  tft.fillScreen(BG_COLOR);

  // === Circuit trace decorations ===
  // Top-left
  drawCircuitTrace(0, 20, 12, 20, 18, 26, CLR_CIRCUIT);
  drawCircuitTrace(0, 28, 8, 28, 14, 34, CLR_CIRCUIT);
  drawNode(40, 26, 2, CLR_NODE_CYAN);
  drawNode(32, 34, 1, CLR_NODE_CYAN);

  // Top-right
  drawCircuitTrace(240, 22, 228, 22, 222, 28, CLR_CIRCUIT);
  drawCircuitTrace(240, 30, 232, 30, 226, 36, CLR_CIRCUIT);
  drawNode(200, 28, 2, CLR_NODE_CYAN);
  drawNode(208, 36, 1, CLR_NODE_CYAN);

  // Bottom-left
  drawCircuitTrace(0, 200, 15, 200, 21, 194, CLR_CIRCUIT);
  drawCircuitTrace(0, 208, 10, 208, 16, 202, CLR_CIRCUIT);
  drawNode(45, 194, 2, CLR_NODE_ORG);
  drawNode(35, 202, 1, CLR_NODE_ORG);

  // Bottom-right
  drawCircuitTrace(240, 196, 225, 196, 219, 202, CLR_CIRCUIT);
  drawCircuitTrace(240, 204, 230, 204, 224, 210, CLR_CIRCUIT);
  drawNode(195, 202, 2, CLR_NODE_ORG);
  drawNode(205, 210, 1, CLR_NODE_ORG);

  // Vertical traces
  tft.drawLine(20, 45, 20, 60, CLR_CIRCUIT);
  tft.drawLine(20, 60, 26, 66, CLR_CIRCUIT);
  tft.drawLine(26, 66, 26, 88, CLR_CIRCUIT);
  tft.drawLine(220, 45, 220, 55, CLR_CIRCUIT);
  tft.drawLine(220, 55, 214, 61, CLR_CIRCUIT);
  tft.drawLine(214, 61, 214, 83, CLR_CIRCUIT);
  drawNode(26, 88, 1, CLR_NODE_CYAN);
  drawNode(214, 83, 1, CLR_NODE_CYAN);

  // === Top title ===
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(CLR_TITLE, BG_COLOR);
  tft.drawString("COPILOT.BILLING", 120, 14, 1);
  tft.drawLine(30, 21, 210, 21, tft.color565(2, 8, 6));

  // === Hexagonal frame (month area) ===
  drawHexagon(120, 85, 56, CLR_HEX_FRAME);
  drawHexagon(120, 85, 50, tft.color565(2, 5, 4));

  // Scan line texture
  for (int y = 60; y < 110; y += 8) {
    tft.drawLine(75, y, 165, y, tft.color565(1, 3, 3));
  }

  // === Month label ===
  tft.setTextColor(CLR_TITLE, BG_COLOR);
  tft.drawString("MONTH", 120, 48, 1);

  // === Month amount (main number) ===
  tft.setTextColor(TEXT_ACCENT, BG_COLOR);
  tft.drawString(formatAmount(billing.monthAmount), 120, 78, 6);

  // === Month credits ===
  tft.setTextColor(CLR_TITLE, BG_COLOR);
  tft.drawString(formatCredits(billing.monthGross) + " CREDITS", 120, 100, 2);

  // === Month progress bar ===
  float monthRatio = billing.monthGross / 100000.0f;
  drawProgressBar(78, 112, 84, 4, monthRatio, tft.color565(2, 5, 8), RING_MONTH);
  tft.setTextColor(CLR_TITLE, BG_COLOR);
  tft.drawString(String((int)(monthRatio * 100)) + "%", 172, 114, 1);

  // === Connector lines (month → today) ===
  tft.drawLine(100, 135, 100, 145, tft.color565(4, 4, 4));
  tft.drawLine(100, 145, 85, 145, tft.color565(4, 4, 4));
  tft.drawLine(85, 145, 85, 155, tft.color565(4, 4, 4));
  tft.drawLine(140, 135, 140, 145, tft.color565(4, 4, 4));
  tft.drawLine(140, 145, 155, 145, tft.color565(4, 4, 4));
  tft.drawLine(155, 145, 155, 155, tft.color565(4, 4, 4));
  drawNode(85, 155, 1, CLR_NODE_ORG);
  drawNode(155, 155, 1, CLR_NODE_ORG);

  // === Today area frame ===
  tft.drawRoundRect(35, 152, 170, 58, 3, tft.color565(12, 20, 0));
  tft.drawRoundRect(38, 155, 164, 52, 2, tft.color565(6, 10, 0));

  // === Today label ===
  tft.setTextColor(tft.color565(16, 24, 0), BG_COLOR);
  tft.drawString("TODAY.USAGE", 120, 163, 1);

  // === Today amount ===
  tft.setTextColor(TEXT_WARN, BG_COLOR);
  tft.drawString(formatAmount(billing.todayAmount), 90, 186, 4);

  // === Today credits ===
  tft.setTextColor(TEXT_DIM, BG_COLOR);
  tft.drawString(formatCredits(billing.todayGross), 170, 181, 2);
  tft.setTextColor(tft.color565(8, 12, 8), BG_COLOR);
  tft.drawString("credits", 170, 195, 1);

  // === Today progress bar ===
  float todayRatio = billing.todayGross / 5000.0f;
  drawProgressBar(45, 203, 150, 3, todayRatio, tft.color565(4, 4, 0), TEXT_WARN);

  // === Bottom status bar ===
  tft.drawLine(15, 220, 225, 220, tft.color565(3, 3, 3));

  // WiFi status indicator
  tft.fillCircle(22, 230, 2, TEXT_ACCENT);
  tft.setTextColor(tft.color565(6, 8, 6), BG_COLOR);
  tft.setTextDatum(ML_DATUM);
  tft.drawString("STA", 28, 230, 1);

  // Refresh cycle
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(tft.color565(5, 8, 5), BG_COLOR);
  tft.drawString("5m cycle", 120, 230, 1);

  // Signal strength
  tft.setTextDatum(MR_DATUM);
  int rssi = WiFi.RSSI();
  tft.drawString(String(rssi) + "dBm", 225, 230, 1);

  // Reset text alignment
  tft.setTextDatum(MC_DATUM);
}

void drawError(const char* msg) {
  tft.fillScreen(BG_COLOR);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(0xF800, BG_COLOR);
  tft.drawString("ERROR", 120, 100, 4);
  tft.setTextColor(TEXT_DIM, BG_COLOR);
  tft.drawString(msg, 120, 135, 2);
}

// ===== Setup =====
void setup() {
  Serial.begin(115200);

  // Backlight PWM: 30% brightness to reduce heat
  pinMode(TFT_BL, OUTPUT);
  analogWriteRange(1023);
  analogWriteFreq(10000);  // 10KHz eliminates visible flicker
  analogWrite(TFT_BL, 720);  // ~30% brightness

  tft.init();
  tft.setRotation(0);
  tft.fillScreen(BG_COLOR);

  loadConfig();

  // Saved WiFi exists → try connecting
  if (strlen(config.ssid) > 0) {
    if (connectSTA()) {
      Serial.println("WiFi connected: " + WiFi.localIP().toString());
      // Enable WiFi power saving (Light Sleep)
      WiFi.setSleepMode(WIFI_LIGHT_SLEEP);
      if (fetchBilling()) {
        drawUI();
      } else {
        drawError("API fetch failed");
      }
      lastFetch = millis();
      return;
    }
  }

  // No config or connection failed → enter AP provisioning mode
  startAPMode();
}

// ===== Loop =====
void loop() {
  if (apMode) {
    dnsServer.processNextRequest();
    webServer.handleClient();
    delay(10);
    return;
  }

  // STA mode: periodic refresh
  if (millis() - lastFetch >= REFRESH_INTERVAL) {
    if (WiFi.status() != WL_CONNECTED) {
      connectSTA();
    }
    if (fetchBilling()) {
      drawUI();
    }
    lastFetch = millis();
  }

  delay(2000);
}
