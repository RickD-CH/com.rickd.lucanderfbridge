// Lucande RF-Bridge: WLAN-Bruecke (ESP32) fuer den Funkteil (Arduino Nano 33 BLE).
//
// Verkabelung: ESP32 GPIO17 (TX2) -> Nano D0 (RX), Nano D1 (TX) -> ESP32 GPIO16 (RX2), GND - GND.
//              Dauerbetrieb zusaetzlich ESP32 VIN -> Nano VIN (nur ein Netzteil).
//
// WLAN: Beim ersten Start (oder ohne bekanntes WLAN) oeffnet der ESP32 den Zugangspunkt
//       "Lucande-Setup". Mit dem Handy verbinden, WLAN waehlen, Passwort eingeben.
//
// HTTP (http://lucande.local oder IP):
//   GET  /                     Bedienseite mit Knoepfen
//   GET|POST /cmd/<befehl>     power | night | cct | cct1..3 | off60 | up | down | cooler | warmer
//            ?n=<pakete>       nur fuer up/down/cooler/warmer (1 Paket ~ 210 ms gehalten)
//   GET  /status               JSON mit Zustand
//   POST /update               Firmware-Datei (.bin) hochladen (ueber /settings)
//   GET  /info                 Status und letzte Tasten der Fernbedienung
//   GET  /settings             Netzwerk-Einstellungen (WLAN wechseln, feste IP, Neustart)
// OTA: Hostname "lucande" (PlatformIO: upload_protocol = espota, upload_port = lucande.local)

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFiManager.h>

static const int NANO_RX = 16;  // ESP32 empfaengt (an Nano D1/TX)
static const int NANO_TX = 17;  // ESP32 sendet (an Nano D0/RX)
static const char* HOSTNAME = "lucande";

HardwareSerial nano(2);
WebServer server(80);

static String lastCmd;
static String lastReply;
static uint32_t cmdCount = 0;
static String usbLine;

static const char* FW_VERSION = "esp32-2.0";
static String authPass;  // leer = kein Passwortschutz fuer /settings, /update und OTA

// Tasten der Original-Fernbedienung (vom Nano gemeldet: "EV <taste> <9 Byte hex>")
struct RemoteEvent {
  uint32_t ms;
  char key[10];
  char raw[19];
};
static const uint32_t EV_RING = 32;
static RemoteEvent evRing[EV_RING];
static uint32_t evCount = 0;     // Anzahl bisher gemeldeter Events (= naechste ID)
static uint32_t nanoSeenMs = 0;  // letzte Lebenszeichen vom Nano
static String nanoLine;

static void pushEvent(const String& line) {
  int a = line.indexOf(' ');
  int b = line.indexOf(' ', a + 1);
  if (a < 0 || b < 0) return;
  RemoteEvent& e = evRing[evCount % EV_RING];
  e.ms = millis();
  line.substring(a + 1, b).toCharArray(e.key, sizeof(e.key));
  line.substring(b + 1).toCharArray(e.raw, sizeof(e.raw));
  evCount++;
  nanoSeenMs = millis();
  Serial.println("Fernbedienung: " + line.substring(3));
}

// Leerlauf: Zeilen vom Nano lesen (Events der Fernbedienung, uebrige Antworten verwerfen).
static void pollNano() {
  while (nano.available()) {
    char c = (char)nano.read();
    if (c == '\n' || c == '\r') {
      nanoLine.trim();
      if (nanoLine.startsWith("EV ")) pushEvent(nanoLine);
      else if (nanoLine.startsWith("OK ") || nanoLine.startsWith("ERR ")) nanoSeenMs = millis();
      nanoLine = "";
    } else if (nanoLine.length() < 80) {
      nanoLine += c;
    }
  }
}

static const char* SIMPLE_CMDS[] = {"power", "night", "cct", "cct1", "cct2", "cct3", "off60"};
static const char* HOLD_CMDS[] = {"up", "down", "cooler", "warmer"};

// ---------------------------------------------------------------------------
// Netzwerk-Einstellungen (Seite /settings)
// ---------------------------------------------------------------------------
struct NetCfg {
  bool useStatic = false;
  IPAddress ip, gw, mask, dns;
};
static NetCfg netCfg;
static bool staticPending = false;       // feste IP gespeichert, aber noch nicht bestaetigt
static String netNote;                    // Hinweis aus dem letzten Neustart
static uint32_t restartAt = 0;
static bool pendingWifi = false;
static String pendWifiSsid, pendWifiPass;
static uint32_t pendWifiAt = 0;
static const uint32_t STATIC_CONFIRM_MS = 150000;  // so lange auf eine erste Anfrage warten

static void loadNetCfg() {
  Preferences p;
  p.begin("net", true);
  netCfg.useStatic = p.getBool("static", false);
  netCfg.ip = IPAddress(p.getUInt("ip", 0));
  netCfg.gw = IPAddress(p.getUInt("gw", 0));
  netCfg.mask = IPAddress(p.getUInt("mask", 0));
  netCfg.dns = IPAddress(p.getUInt("dns", 0));
  staticPending = p.getBool("pending", false);
  netNote = p.getString("note", "");
  authPass = p.getString("pw", "");
  p.end();
}

static void saveNetCfg(bool pending, const String& note) {
  Preferences p;
  p.begin("net", false);
  p.putBool("static", netCfg.useStatic);
  p.putUInt("ip", (uint32_t)netCfg.ip);
  p.putUInt("gw", (uint32_t)netCfg.gw);
  p.putUInt("mask", (uint32_t)netCfg.mask);
  p.putUInt("dns", (uint32_t)netCfg.dns);
  p.putBool("pending", pending);
  p.putString("note", note);
  p.end();
}

// Jede eingehende Anfrage beweist, dass die (neue feste) IP erreichbar ist.
static void confirmReachable() {
  if (!staticPending) return;
  staticPending = false;
  saveNetCfg(false, "");
}

static bool needAuth() {
  if (authPass.length() == 0) return false;
  if (server.authenticate("admin", authPass.c_str())) return false;
  server.requestAuthentication(BASIC_AUTH, "Lucande", "Benutzer admin und das gesetzte Passwort");
  return true;
}

static String jsonEsc(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

static String htmlEsc(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else o += c;
  }
  return o;
}

static String ipStr(const IPAddress& ip) { return ip == IPAddress(0, 0, 0, 0) ? String("") : ip.toString(); }

static bool isIn(const String& s, const char* const* list, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (s == list[i]) return true;
  return false;
}

// Befehl an den Nano senden und auf "OK <befehl>" / "ERR <befehl>" warten.
// Rueckgabe: Antwortzeile oder "" bei Zeitueberschreitung.
static String sendToNano(const String& cmd, uint32_t timeoutMs) {
  pollNano();  // Reste verarbeiten (Events nicht verlieren)
  nano.print(cmd);
  nano.print('\n');
  String line;
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    while (nano.available()) {
      char c = (char)nano.read();
      if (c == '\n' || c == '\r') {
        line.trim();
        if (line.startsWith("EV ")) pushEvent(line);
        else if (line.startsWith("OK ") || line.startsWith("ERR ")) {
          nanoSeenMs = millis();
          return line;
        }
        line = "";
      } else if (line.length() < 120) {
        line += c;
      }
    }
    delay(1);
  }
  return "";
}

// Fuehrt einen Bridge-Befehl aus. httpCode/json werden fuer die Antwort gesetzt.
static void runCommand(const String& name, int n, int& httpCode, String& json) {
  String cmd;
  uint32_t timeout = 3000;
  if (isIn(name, SIMPLE_CMDS, sizeof(SIMPLE_CMDS) / sizeof(SIMPLE_CMDS[0]))) {
    cmd = name;
  } else if (isIn(name, HOLD_CMDS, sizeof(HOLD_CMDS) / sizeof(HOLD_CMDS[0]))) {
    cmd = name;
    if (n > 0) cmd += " " + String(n);
    int packets = n > 0 ? n : 20;
    timeout = 2000 + (uint32_t)packets * 260;
  } else {
    httpCode = 404;
    json = "{\"ok\":false,\"error\":\"unbekannter Befehl\"}";
    return;
  }
  Serial.print(F("-> Nano: "));
  Serial.println(cmd);
  String reply = sendToNano(cmd, timeout);
  lastCmd = cmd;
  lastReply = reply.length() ? reply : String("TIMEOUT");
  cmdCount++;
  Serial.print(F("<- Nano: "));
  Serial.println(lastReply);
  if (reply.startsWith("OK ")) {
    httpCode = 200;
    json = "{\"ok\":true,\"cmd\":\"" + cmd + "\"}";
  } else if (reply.length() == 0) {
    httpCode = 504;
    json = "{\"ok\":false,\"cmd\":\"" + cmd + "\",\"error\":\"keine Antwort vom Nano\"}";
  } else {
    httpCode = 502;
    json = "{\"ok\":false,\"cmd\":\"" + cmd + "\",\"error\":\"Nano: " + reply + "\"}";
  }
}

static void handleCmd() {
  confirmReachable();
  String uri = server.uri();  // /cmd/<name>
  String name = uri.substring(5);
  name.toLowerCase();
  int n = server.hasArg("n") ? server.arg("n").toInt() : 0;
  if (n < 0) n = 0;
  if (n > 60) n = 60;
  int code;
  String json;
  runCommand(name, n, code, json);
  server.send(code, "application/json", json);
}

static void handleStatus() {
  confirmReachable();
  String json = "{";
  json += "\"host\":\"" + String(HOSTNAME) + "\",";
  json += "\"version\":\"" + String(FW_VERSION) + "\",";
  json += String("\"nano_ok\":") + ((nanoSeenMs && millis() - nanoSeenMs < 150000) ? "true" : "false") + ",";
  json += "\"remote_events\":" + String(evCount) + ",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"ssid\":\"" + jsonEsc(WiFi.SSID()) + "\",";
  json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
  json += String("\"static_ip\":") + (netCfg.useStatic ? "true" : "false") + ",";
  json += "\"uptime_s\":" + String(millis() / 1000) + ",";
  json += "\"commands\":" + String(cmdCount) + ",";
  json += "\"last_cmd\":\"" + lastCmd + "\",";
  json += "\"last_reply\":\"" + lastReply + "\"";
  json += "}";
  server.send(200, "application/json", json);
}

static const char SETTINGS_HEAD[] PROGMEM = R"HTML(<!doctype html>
<html lang="de"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Lucande: Einstellungen</title>
<link rel="icon" href="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64'%3E%3Cellipse cx='32' cy='44' rx='27' ry='8' fill='none' stroke='%23c8a24a' stroke-width='5'/%3E%3Cpath d='M25 4 10 41M39 4l15 37' stroke='%23c8a24a' stroke-width='2'/%3E%3C/svg%3E">
<style>
body{font-family:system-ui,sans-serif;margin:0;padding:16px;background:#f4f4f2;color:#222;max-width:460px}
h1{font-size:20px;margin:0 0 4px}h2{font-size:16px;margin:22px 0 8px}nav{display:flex;gap:6px;margin:0 0 14px}nav a{flex:1;text-align:center;padding:9px 4px;border-radius:10px;background:#fff;box-shadow:0 1px 3px #0002;text-decoration:none;color:#222;font-size:14px}nav a.a{background:#c8a24a;color:#fff}@media(prefers-color-scheme:dark){nav a{background:#2d2f35;color:#e6e6e3;box-shadow:none}nav a.a{background:#c8a24a;color:#fff}}
a{color:#7a5d1e}
table{width:100%;border-collapse:collapse;background:#fff;border-radius:10px;overflow:hidden;box-shadow:0 1px 3px #0002}
td{padding:7px 10px;border-bottom:1px solid #eee;font-size:14px}td:first-child{color:#666;width:40%}
tr:last-child td{border:0}
.box{background:#fff;border-radius:10px;box-shadow:0 1px 3px #0002;padding:12px}
label{display:block;font-size:13px;color:#666;margin:10px 0 3px}
input,select{width:100%;box-sizing:border-box;font-size:16px;padding:9px;border:1px solid #ccc;border-radius:8px;background:#fff}
button{font-size:16px;padding:12px 14px;border:0;border-radius:10px;background:#c8a24a;color:#fff;cursor:pointer;margin-top:12px}
button.s{background:#fff;color:#222;box-shadow:0 1px 3px #0003}button.d{background:#b3402e}
.note{background:#fff3cd;border-radius:10px;padding:10px;margin:12px 0;font-size:14px}
#m{margin-top:12px;font-size:14px;min-height:1.2em}.row{display:flex;gap:8px}.row>*{flex:1}
@media(prefers-color-scheme:dark){body{background:#16171a;color:#e6e6e3}table,.box{background:#212227;box-shadow:none}td{border-color:#2e3036}td:first-child,label{color:#9a9a96}input,select{background:#16171a;color:#e6e6e3;border-color:#3a3c42}button.s{background:#2d2f35;color:#e6e6e3;box-shadow:none}.note{background:#4a3f1e}a{color:#e0b85c}}
</style></head><body>
<nav><a href="/">Bedienung</a><a href="/info">Status</a><a href="/settings" class="a">Einstellungen</a></nav>
<h1>Lucande: Einstellungen</h1>
)HTML";

static const char SETTINGS_SCRIPT[] PROGMEM = R"HTML(
<div id="m"></div>
<script>
const $=id=>document.getElementById(id);
function msg(t){$('m').textContent=t;window.scrollTo(0,document.body.scrollHeight)}
async function post(url,data){const r=await fetch(url,{method:'POST',body:new URLSearchParams(data||{})});return r.json()}
function toggleStatic(){$('st').style.display=$('mode').value==='static'?'block':'none'}
$('mode').addEventListener('change',toggleStatic);toggleStatic();
async function scan(){msg('Suche Netzwerke …');
 try{const r=await fetch('/settings/scan');const l=await r.json();const s=$('ssidlist');s.innerHTML='';
 l.forEach(n=>{const o=document.createElement('option');o.value=n.ssid;o.textContent=n.ssid+'  ('+n.rssi+' dBm'+(n.enc?', gesichert':'')+')';s.appendChild(o)});
 msg(l.length+' Netzwerke gefunden.');if(l.length)$('ssid').value=l[0].ssid;}catch(e){msg('Suche fehlgeschlagen.')}}
$('ssidlist').addEventListener('change',e=>{$('ssid').value=e.target.value});
async function saveWifi(){
 if(!$('ssid').value){msg('Bitte ein Netzwerk wählen.');return}
 if(!confirm('Mit "'+$('ssid').value+'" verbinden? Die Seite ist danach evtl. unter einer neuen IP erreichbar.'))return;
 try{const j=await post('/settings/wifi',{ssid:$('ssid').value,pass:$('pass').value});
 msg(j.ok?'Verbinde … Das dauert bis 40 s. Bei Erfolg startet der ESP32 neu (Seite dann unter der neuen Adresse, z. B. http://lucande.local). Misslingt es, bleibt das alte WLAN aktiv.':(j.error||'Fehler'));}
 catch(e){msg('Verbinde … (Verbindung unterbrochen, das ist normal.)')}}
async function saveIp(){
 const d={mode:$('mode').value,ip:$('ip').value,gw:$('gw').value,mask:$('mask').value,dns:$('dns').value};
 if(!confirm('Einstellung speichern? Der ESP32 startet neu.'))return;
 try{const j=await post('/settings/ip',d);
 msg(j.ok?'Gespeichert, Neustart … Bei einer festen IP gilt: ist sie nach 2,5 min nicht erreichbar, fällt der ESP32 selbst auf DHCP zurück.':(j.error||'Fehler'))}
 catch(e){msg('Neustart …')}}
async function setPw(){try{const j=await post('/settings/password',{pw:$('pw').value});msg(j.ok?'Gespeichert. Beim nächsten Aufruf fragt der Browser nach dem Passwort. Für OTA-Updates in platformio.ini upload_flags = --auth=<Passwort> setzen.':(j.error||'Fehler'))}catch(e){msg('Fehler.')}}
function upd(){const f=$('fw').files[0];if(!f){msg('Bitte firmware.bin wählen.');return}
 if(!confirm('Firmware '+f.name+' installieren? Der ESP32 startet danach neu.'))return;
 const x=new XMLHttpRequest();x.open('POST','/update');
 x.upload.onprogress=e=>{if(e.lengthComputable)msg('Lade hoch … '+Math.round(e.loaded*100/e.total)+' %')};
 x.onload=()=>{try{const j=JSON.parse(x.responseText);msg(j.ok?'Installiert. Neustart … Seite in ca. 20 s neu laden.':(j.error||'Fehler'))}catch(e){msg('Antwort unklar.')}};
 x.onerror=()=>msg('Verbindung unterbrochen.');
 const d=new FormData();d.append('firmware',f);x.send(d)}
async function act(url,q){if(!confirm(q))return;try{await post(url);msg('Ausgeführt.')}catch(e){msg('Ausgeführt (Verbindung getrennt).')}}
</script></body></html>)HTML";

static void handleSettings() {
  if (needAuth()) return;
  confirmReachable();
  String ssid = WiFi.SSID();
  int rssi = WiFi.RSSI();
  const char* q = rssi > -60 ? "sehr gut" : rssi > -70 ? "gut" : rssi > -80 ? "mittel" : rssi > -88 ? "schwach" : "sehr schwach";
  String h;
  h.reserve(6000);
  h += FPSTR(SETTINGS_HEAD);
  if (netNote.length()) {
    h += "<div class=\"note\">" + htmlEsc(netNote) + "</div>";
    Preferences p;
    p.begin("net", false);
    p.putString("note", "");
    p.end();
    netNote = "";
  }
  h += "<h2>Aktuell</h2><table>";
  auto row = [&](const char* k, const String& v) { h += "<tr><td>" + String(k) + "</td><td>" + htmlEsc(v) + "</td></tr>"; };
  row("WLAN", ssid);
  row("Signal", String(rssi) + " dBm (" + q + ")");
  row("Kanal", String(WiFi.channel()));
  row("Access Point (BSSID)", WiFi.BSSIDstr());
  row("IP-Adresse", WiFi.localIP().toString());
  row("Gateway", WiFi.gatewayIP().toString());
  row("Subnetz", WiFi.subnetMask().toString());
  row("DNS", WiFi.dnsIP().toString());
  row("MAC", WiFi.macAddress());
  row("Hostname", String(HOSTNAME) + ".local");
  row("Adressvergabe", netCfg.useStatic ? "Feste IP" : "DHCP");
  row("Firmware", String(FW_VERSION));
  row("Nano (Funkteil)", (nanoSeenMs && millis() - nanoSeenMs < 150000) ? "antwortet" : "keine Antwort");
  if (evCount) {
    const RemoteEvent& le = evRing[(evCount - 1) % EV_RING];
    row("Letzte Taste der Fernbedienung", String(le.key) + " (vor " + String((millis() - le.ms) / 1000) + " s)");
  }
  row("Laufzeit", String(millis() / 3600000UL) + " h " + String((millis() / 60000UL) % 60) + " min");
  h += "</table>";

  h += "<h2>WLAN wechseln</h2><div class=\"box\">";
  h += "<button class=\"s\" style=\"margin:0\" onclick=\"scan()\">Netzwerke suchen</button>";
  h += "<label>Gefundene Netzwerke</label><select id=\"ssidlist\"></select>";
  h += "<label>Netzwerkname (SSID)</label><input id=\"ssid\" value=\"" + htmlEsc(ssid) + "\" autocapitalize=\"off\">";
  h += "<label>Passwort (leer = offenes Netz)</label><input id=\"pass\" type=\"password\" autocomplete=\"off\">";
  h += "<button onclick=\"saveWifi()\">Verbinden</button></div>";

  h += "<h2>IP-Adresse</h2><div class=\"box\"><label>Adressvergabe</label><select id=\"mode\">";
  h += String("<option value=\"dhcp\"") + (netCfg.useStatic ? "" : " selected") + ">DHCP (automatisch)</option>";
  h += String("<option value=\"static\"") + (netCfg.useStatic ? " selected" : "") + ">Feste IP</option></select>";
  String ip = netCfg.useStatic ? ipStr(netCfg.ip) : WiFi.localIP().toString();
  String gw = netCfg.useStatic ? ipStr(netCfg.gw) : WiFi.gatewayIP().toString();
  String mk = netCfg.useStatic ? ipStr(netCfg.mask) : WiFi.subnetMask().toString();
  String dn = netCfg.useStatic ? ipStr(netCfg.dns) : WiFi.dnsIP().toString();
  h += "<div id=\"st\" style=\"display:none\"><label>IP-Adresse</label><input id=\"ip\" value=\"" + ip + "\" inputmode=\"decimal\">";
  h += "<label>Gateway (Router)</label><input id=\"gw\" value=\"" + gw + "\" inputmode=\"decimal\">";
  h += "<label>Subnetzmaske</label><input id=\"mask\" value=\"" + mk + "\" inputmode=\"decimal\">";
  h += "<label>DNS</label><input id=\"dns\" value=\"" + dn + "\" inputmode=\"decimal\"></div>";
  h += "<button onclick=\"saveIp()\">Speichern und neu starten</button></div>";

  h += "<h2>Firmware-Update (ESP32)</h2><div class=\"box\">";
  h += "<label>Datei firmware.bin</label><input id=\"fw\" type=\"file\" accept=\".bin\">";
  h += "<button onclick=\"upd()\">Hochladen und installieren</button></div>";

  h += "<h2>Passwort</h2><div class=\"box\"><label>Passwort für Einstellungen, Update und OTA (Benutzer: admin; leer = kein Schutz)</label>";
  h += String("<input id=\"pw\" type=\"password\" autocomplete=\"new-password\" placeholder=\"") + (authPass.length() ? "gesetzt" : "nicht gesetzt") + "\">";
  h += "<button onclick=\"setPw()\">Speichern</button></div>";

  h += "<h2>Wartung</h2><div class=\"row\">";
  h += "<button class=\"s\" onclick=\"act('/settings/restart','ESP32 neu starten?')\">Neustart</button>";
  h += "<button class=\"d\" onclick=\"act('/settings/forget','WLAN-Daten löschen? Danach öffnet der ESP32 den Zugangspunkt Lucande-Setup.')\">WLAN vergessen</button></div>";
  h += FPSTR(SETTINGS_SCRIPT);
  server.send(200, "text/html", h);
}

static void handleScan() {
  if (needAuth()) return;
  confirmReachable();
  int n = WiFi.scanNetworks();
  String j = "[";
  for (int i = 0; i < n; i++) {
    if (i) j += ",";
    j += "{\"ssid\":\"" + jsonEsc(WiFi.SSID(i)) + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
         ",\"enc\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true") + "}";
  }
  j += "]";
  WiFi.scanDelete();
  server.send(200, "application/json", j);
}

static void sendErr(int code, const char* msg) {
  server.send(code, "application/json", String("{\"ok\":false,\"error\":\"") + msg + "\"}");
}

static void handleWifiSave() {
  if (needAuth()) return;
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  if (ssid.length() == 0 || ssid.length() > 32) return sendErr(400, "SSID ungueltig");
  if (pass.length() != 0 && (pass.length() < 8 || pass.length() > 63)) return sendErr(400, "Passwort: 8 bis 63 Zeichen");
  pendWifiSsid = ssid;
  pendWifiPass = pass;
  pendWifiAt = millis();
  pendingWifi = true;
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleIpSave() {
  if (needAuth()) return;
  String mode = server.arg("mode");
  if (mode == "dhcp") {
    netCfg.useStatic = false;
    saveNetCfg(false, "");
  } else if (mode == "static") {
    IPAddress ip, gw, mask, dns;
    if (!ip.fromString(server.arg("ip")) || !gw.fromString(server.arg("gw")) ||
        !mask.fromString(server.arg("mask")) || !dns.fromString(server.arg("dns")))
      return sendErr(400, "Ungueltige Adresse");
    if (((uint32_t)ip & (uint32_t)mask) != ((uint32_t)gw & (uint32_t)mask))
      return sendErr(400, "IP und Gateway liegen nicht im selben Subnetz");
    netCfg.useStatic = true;
    netCfg.ip = ip; netCfg.gw = gw; netCfg.mask = mask; netCfg.dns = dns;
    saveNetCfg(true, "");
  } else {
    return sendErr(400, "Modus ungueltig");
  }
  server.send(200, "application/json", "{\"ok\":true}");
  restartAt = millis() + 800;
}

static void handlePassword() {
  if (needAuth()) return;
  String pw = server.arg("pw");
  if (pw.length() != 0 && (pw.length() < 4 || pw.length() > 40)) return sendErr(400, "Passwort: 4 bis 40 Zeichen (oder leer = kein Schutz)");
  Preferences p;
  p.begin("net", false);
  p.putString("pw", pw);
  p.end();
  authPass = pw;
  server.send(200, "application/json", "{\"ok\":true}");
}

// Events der Original-Fernbedienung: /events?since=<n> (ohne since nur die aktuelle Zaehlung)
static void handleEvents() {
  confirmReachable();
  uint32_t since = evCount;
  bool all = server.hasArg("since");
  if (all) since = (uint32_t)strtoul(server.arg("since").c_str(), nullptr, 10);
  if (since > evCount) since = 0;  // ESP32 wurde neu gestartet
  uint32_t from = evCount > EV_RING ? evCount - EV_RING : 0;
  if (since > from) from = since;
  String j = "{\"now_ms\":" + String(millis()) + ",\"last\":" + String(evCount) + ",\"events\":[";
  bool first = true;
  if (all) {
    for (uint32_t id = from; id < evCount; id++) {
      const RemoteEvent& e = evRing[id % EV_RING];
      if (!first) j += ",";
      first = false;
      j += "{\"id\":" + String(id) + ",\"ms\":" + String(e.ms) + ",\"key\":\"" + e.key + "\",\"raw\":\"" + e.raw + "\"}";
    }
  }
  j += "]}";
  server.send(200, "application/json", j);
}

static bool updateOk = true;
static void handleUpdateDone() {
  if (needAuth()) return;
  confirmReachable();
  if (updateOk && !Update.hasError()) {
    server.send(200, "application/json", "{\"ok\":true}");
    restartAt = millis() + 1000;
  } else {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Update fehlgeschlagen\"}");
  }
}
static void handleUpdateUpload() {
  HTTPUpload& u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    bool authOk = authPass.length() == 0 || server.authenticate("admin", authPass.c_str());
    updateOk = authOk && Update.begin(UPDATE_SIZE_UNKNOWN);
    Serial.println("Web-Update: " + u.filename);
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (updateOk && Update.write(u.buf, u.currentSize) != u.currentSize) updateOk = false;
  } else if (u.status == UPLOAD_FILE_END) {
    if (updateOk && !Update.end(true)) updateOk = false;
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    updateOk = false;
  }
}

static void handleRestart() {
  if (needAuth()) return;
  server.send(200, "application/json", "{\"ok\":true}");
  restartAt = millis() + 800;
}

static void handleForget() {
  if (needAuth()) return;
  server.send(200, "application/json", "{\"ok\":true}");
  delay(300);
  WiFiManager wm;
  wm.resetSettings();
  restartAt = millis() + 300;
}

// Neues WLAN ausprobieren; bei Misserfolg das alte wieder verwenden.
static void applyWifi() {
  String oldSsid = WiFi.SSID();
  String oldPass = WiFi.psk();
  Serial.println("WLAN-Wechsel zu '" + pendWifiSsid + "' ...");
  WiFi.begin(pendWifiSsid.c_str(), pendWifiPass.length() ? pendWifiPass.c_str() : nullptr);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("WLAN-Wechsel ok, IP " + WiFi.localIP().toString());
    Preferences p; p.begin("net", false);
    p.putString("note", "Verbunden mit '" + pendWifiSsid + "'."); p.end();
  } else {
    Serial.println("WLAN-Wechsel fehlgeschlagen, zurueck zu '" + oldSsid + "'");
    WiFi.begin(oldSsid.c_str(), oldPass.length() ? oldPass.c_str() : nullptr);
    t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(250);
    Preferences p; p.begin("net", false);
    p.putString("note", "Verbindung zu '" + pendWifiSsid + "' ist fehlgeschlagen (Passwort richtig? Signal?). Das alte WLAN '" + oldSsid + "' bleibt aktiv."); p.end();
  }
  delay(300);
  ESP.restart();
}


static const char PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="de"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Lucande</title>
<link rel="icon" href="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64'%3E%3Cellipse cx='32' cy='44' rx='27' ry='8' fill='none' stroke='%23c8a24a' stroke-width='5'/%3E%3Cpath d='M25 4 10 41M39 4l15 37' stroke='%23c8a24a' stroke-width='2'/%3E%3C/svg%3E">
<style>
body{font-family:system-ui,sans-serif;margin:0;padding:16px;background:#f4f4f2;color:#222;max-width:420px}
h1{font-size:20px;margin:0 0 12px}nav{display:flex;gap:6px;margin:0 0 14px}nav a{flex:1;text-align:center;padding:9px 4px;border-radius:10px;background:#fff;box-shadow:0 1px 3px #0002;text-decoration:none;color:#222;font-size:14px}nav a.a{background:#c8a24a;color:#fff}@media(prefers-color-scheme:dark){nav a{background:#2d2f35;color:#e6e6e3;box-shadow:none}nav a.a{background:#c8a24a;color:#fff}}
.g{display:grid;grid-template-columns:1fr 1fr;gap:10px}
button{font-size:16px;padding:16px 8px;border:0;border-radius:10px;background:#fff;box-shadow:0 1px 3px #0002;cursor:pointer}
button:active{background:#e6e6e3}
#s{margin-top:14px;font-size:13px;color:#666;min-height:1em}
#i{margin-top:6px;font-size:12px;color:#888}
@media(prefers-color-scheme:dark){body{background:#16171a;color:#e6e6e3}button{background:#2d2f35;color:#e6e6e3;box-shadow:none}button:active{background:#3a3c42}#s,#i{color:#9a9a96}a{color:#e0b85c}}
</style></head><body>
<nav><a href="/" class="a">Bedienung</a><a href="/info">Status</a><a href="/settings">Einstellungen</a></nav>
<h1>Lucande Leuchte</h1>
<div class="g">
<button onclick="c('power')">Ein / Aus</button><button onclick="c('cct')">Weisston</button>
<button onclick="c('up')">Heller</button><button onclick="c('cooler')">Kälter</button>
<button onclick="c('down')">Dunkler</button><button onclick="c('warmer')">Wärmer</button>
<button onclick="c('night')">Nachtlicht</button><button onclick="c('off60')">Aus in 60 s</button>
</div>
<div id="s"></div>
<div id="i"></div>
<script>
async function st(){try{const j=await (await fetch('/status')).json();document.getElementById('i').textContent=j.ssid+' · '+j.rssi+' dBm · Nano '+(j.nano_ok?'ok':'keine Antwort')+' · '+j.version}catch(e){}}
st();setInterval(st,10000);
async function c(x){const s=document.getElementById('s');s.textContent=x+' …';
try{const r=await fetch('/cmd/'+x,{method:'POST'});const j=await r.json();s.textContent=x+': '+(j.ok?'OK':j.error);}
catch(e){s.textContent=x+': Fehler';}}
</script></body></html>)HTML";

static const char INFO_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="de"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Lucande: Status</title>
<link rel="icon" href="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 64 64'%3E%3Cellipse cx='32' cy='44' rx='27' ry='8' fill='none' stroke='%23c8a24a' stroke-width='5'/%3E%3Cpath d='M25 4 10 41M39 4l15 37' stroke='%23c8a24a' stroke-width='2'/%3E%3C/svg%3E">
<style>
body{font-family:system-ui,sans-serif;margin:0;padding:16px;background:#f4f4f2;color:#222;max-width:460px}
h1{font-size:20px;margin:0 0 4px}h2{font-size:16px;margin:22px 0 8px}
nav{display:flex;gap:6px;margin:0 0 14px}nav a{flex:1;text-align:center;padding:9px 4px;border-radius:10px;background:#fff;box-shadow:0 1px 3px #0002;text-decoration:none;color:#222;font-size:14px}nav a.a{background:#c8a24a;color:#fff}@media(prefers-color-scheme:dark){nav a{background:#2d2f35;color:#e6e6e3;box-shadow:none}nav a.a{background:#c8a24a;color:#fff}}
table{width:100%;border-collapse:collapse;background:#fff;border-radius:10px;overflow:hidden;box-shadow:0 1px 3px #0002}
td{padding:7px 10px;border-bottom:1px solid #eee;font-size:14px}td:first-child{color:#666;width:42%}tr:last-child td{border:0}
td.m{font-family:ui-monospace,monospace;font-size:12px;word-break:break-all}
.ok{color:#2e7d32}.bad{color:#b3402e}.small{font-size:12px;color:#888;margin-top:8px}.small a{color:inherit}
@media(prefers-color-scheme:dark){body{background:#16171a;color:#e6e6e3}table{background:#212227;box-shadow:none}td{border-color:#2e3036}td:first-child{color:#9a9a96}.ok{color:#7bd17f}.bad{color:#ef8a7a}}
</style></head><body>
<nav><a href="/">Bedienung</a><a href="/info" class="a">Status</a><a href="/settings">Einstellungen</a></nav>
<h1>Lucande: Status</h1>
<h2>Brücke</h2><table id="st"></table>
<h2>Fernbedienung (letzte Tasten)</h2><table id="ev"></table>
<div class="small">Aktualisiert alle 2 s. Rohdaten: <a href="/status">/status</a> · <a href="/events?since=0">/events</a></div>
<script>
const $=id=>document.getElementById(id);
function cls(h){const d=[];for(let i=0;i<18;i+=2)d.push(parseInt(h.substr(i,2),16));if(d.length!==9||d.some(isNaN)||d[8])return null;
 const p=d[1]&3;switch(d[2]){case 0x18:return'Ein/Aus';case 0x98:return p==1?'Heller':p==2?'Dunkler':null;case 0x58:return p==1?'Kälter':p==2?'Wärmer':null;
 case 0xD8:return p==1?'Nachtlicht':p==2?'Weisston':null;case 0xD9:case 0xDA:return'Weisston';case 0x59:return'Aus in 60 s'}return null}
function age(ms,now){const s=Math.max(0,Math.round((now-ms)/1000));return s<90?s+' s':Math.round(s/60)+' min'}
function row(k,v,c){return'<tr><td>'+k+'</td><td'+(c?' class="'+c+'"':'')+'>'+v+'</td></tr>'}
async function tick(){
 try{const j=await(await fetch('/status')).json();
  const up=j.uptime_s,h=Math.floor(up/3600),m=Math.floor(up/60)%60;
  $('st').innerHTML=row('Firmware',j.version)+row('WLAN',j.ssid+' ('+j.rssi+' dBm)',j.rssi<-85?'bad':'')+row('IP-Adresse',j.ip+(j.static_ip?' (fest)':' (DHCP)'))
   +row('Nano (Funkteil)',j.nano_ok?'antwortet':'keine Antwort',j.nano_ok?'ok':'bad')+row('Laufzeit',h+' h '+m+' min')
   +row('Befehle gesendet',j.commands)+row('Letzter Befehl',j.last_cmd?j.last_cmd+' → '+j.last_reply:'–')+row('Events der Fernbedienung',j.remote_events);
 }catch(e){$('st').innerHTML=row('Status','nicht erreichbar','bad')}
 try{const j=await(await fetch('/events?since=0')).json();const ev=j.events.slice().reverse();
  $('ev').innerHTML=ev.length?ev.slice(0,20).map(e=>{const k=cls(e.raw);return'<tr><td>'+age(e.ms,j.now_ms)+'</td><td class="m">'+(k?'<b>'+k+'</b> ':'<span style="opacity:.6">Rauschen</span> ')+e.raw+'</td></tr>'}).join(''):row('Noch keine Taste empfangen','');
 }catch(e){}
}
tick();setInterval(tick,2000);
</script></body></html>)HTML";

static void handleInfo() {
  confirmReachable();
  server.send_P(200, "text/html", INFO_PAGE);
}

static void handleRoot() {
  confirmReachable();
  server.send_P(200, "text/html", PAGE);
}

static void setupWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setSleep(false);  // stabiler bei schwachem Empfang
  WiFiManager wm;
  if (netCfg.useStatic) wm.setSTAStaticIPConfig(netCfg.ip, netCfg.gw, netCfg.mask, netCfg.dns);
  wm.setConfigPortalTimeout(300);  // Portal nach 5 min ohne Eingabe schliessen, dann neu starten
  Serial.println(F("WLAN verbinden (sonst Zugangspunkt 'Lucande-Setup' oeffnen)..."));
  if (!wm.autoConnect("Lucande-Setup")) {
    if (netCfg.useStatic) {  // feste IP passt nicht: zurueck auf DHCP
      netCfg.useStatic = false;
      saveNetCfg(false, "Die feste IP hat nicht funktioniert, zurueck auf DHCP.");
    }
    Serial.println(F("Kein WLAN, Neustart."));
    delay(1000);
    ESP.restart();
  }
  Serial.print(F("WLAN ok, IP "));
  Serial.println(WiFi.localIP());
}

void setup() {
  Serial.begin(115200);
  nano.begin(115200, SERIAL_8N1, NANO_RX, NANO_TX);
  delay(200);
  Serial.println();
  Serial.println(F("== Lucande RF-Bridge: ESP32 =="));

  loadNetCfg();
  setupWifi();

  if (MDNS.begin(HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    MDNS.addService("lucande", "tcp", 80);  // Homey-Erkennung
    MDNS.addServiceTxt("lucande", "tcp", "id", WiFi.macAddress());
    MDNS.addServiceTxt("lucande", "tcp", "fw", FW_VERSION);
    Serial.println(F("mDNS: http://lucande.local"));
  }

  ArduinoOTA.setHostname(HOSTNAME);
  if (authPass.length()) ArduinoOTA.setPassword(authPass.c_str());
  ArduinoOTA.begin();

  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/info", HTTP_GET, handleInfo);
  server.on("/settings", HTTP_GET, handleSettings);
  server.on("/settings/scan", HTTP_GET, handleScan);
  server.on("/settings/wifi", HTTP_POST, handleWifiSave);
  server.on("/settings/ip", HTTP_POST, handleIpSave);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.on("/settings/password", HTTP_POST, handlePassword);
  server.on("/events", HTTP_GET, handleEvents);
  server.on("/settings/restart", HTTP_POST, handleRestart);
  server.on("/settings/forget", HTTP_POST, handleForget);
  server.onNotFound([]() {
    if (server.uri().startsWith("/cmd/")) {
      handleCmd();
    } else {
      server.send(404, "application/json", "{\"ok\":false,\"error\":\"nicht gefunden\"}");
    }
  });
  server.begin();
  Serial.println(F("HTTP-Server laeuft. Test ueber USB: Befehl eintippen (z.B. power), 'ping' prueft den Nano."));
}

void loop() {
  server.handleClient();
  ArduinoOTA.handle();
  pollNano();

  // WLAN-Waechter: alle 10 s pruefen, neu verbinden, nach 5 min ohne WLAN neu starten.
  static uint32_t wdLast = 0, wdDownSince = 0, nanoPing = 0;
  if (millis() - wdLast > 10000) {
    wdLast = millis();
    if (WiFi.status() == WL_CONNECTED) {
      wdDownSince = 0;
    } else {
      if (!wdDownSince) wdDownSince = millis();
      Serial.println(F("WLAN weg, verbinde neu ..."));
      WiFi.reconnect();
      if (millis() - wdDownSince > 300000) ESP.restart();
    }
  }
  // Nano-Lebenszeichen: bei Stille alle 60 s anpingen.
  if (millis() - nanoPing > 60000 && (!nanoSeenMs || millis() - nanoSeenMs > 60000)) {
    nanoPing = millis();
    sendToNano("status", 1500);
  }

  if (restartAt && (int32_t)(millis() - restartAt) >= 0) ESP.restart();
  if (pendingWifi && millis() - pendWifiAt > 600) {
    pendingWifi = false;
    applyWifi();
  }
  // Neue feste IP: kam in 150 s keine Anfrage, ist sie nicht erreichbar -> zurueck auf DHCP
  if (staticPending && millis() > STATIC_CONFIRM_MS) {
    netCfg.useStatic = false;
    saveNetCfg(false, "Die feste IP war nicht erreichbar, zurueck auf DHCP.");
    ESP.restart();
  }

  // Befehle ueber USB zum Testen: wie HTTP, 'ping' = Verbindungstest zum Nano.
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      String line = usbLine;
      usbLine = "";
      line.trim();
      line.toLowerCase();
      if (line.length() == 0) continue;
      if (line == "ping") {
        String r = sendToNano("status", 2000);
        Serial.println(r.length() ? "Nano antwortet: " + r : String("Keine Antwort vom Nano. Kabel TX/RX pruefen."));
        continue;
      }
      if (line == "pwreset") {
        Preferences p;
        p.begin("net", false);
        p.putString("pw", "");
        p.end();
        authPass = "";
        Serial.println(F("Passwort geloescht."));
        continue;
      }
      if (line == "ip") {
        Serial.println(WiFi.localIP());
        continue;
      }
      if (line == "wifireset") {
        WiFiManager wm;
        wm.resetSettings();
        Serial.println(F("WLAN-Daten geloescht, Neustart."));
        delay(500);
        ESP.restart();
      }
      int sp = line.indexOf(' ');
      String name = sp >= 0 ? line.substring(0, sp) : line;
      int n = sp >= 0 ? line.substring(sp + 1).toInt() : 0;
      int code;
      String json;
      runCommand(name, n, code, json);
      Serial.println(json);
    } else if (usbLine.length() < 80) {
      usbLine += c;
    }
  }
}
