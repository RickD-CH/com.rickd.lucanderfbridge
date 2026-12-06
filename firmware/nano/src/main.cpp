// Lucande RF-Bridge, Funkteil auf Arduino Nano 33 BLE Rev2 (nRF52840).
// Direkter Zugriff auf das RADIO-Peripheral (kein BLE-Stack).
//
// Protokoll der Fernbedienung LC001-08 (mit nRF24 ermittelt):
//   1 Mbit/s GFSK, Kanaele 26/50/74 (2426/2450/2474 MHz), Praeambel ...AAAA,
//   danach 20 Byte: A3 10 BC DE D7 42 60 02 00 82 0E + 9 wechselnde Byte.
//
// Empfang: Adresse = AA AA AA (Teil der Praeambel), Nutzlast 32 Byte roh, kein CRC.
//   In den Rohdaten wird bitweise nach A3 10 BC gesucht und ab dort 20 Byte ausgegeben.
// Senden: Adresse AA AA AA, Nutzlast = AA AA + Paket. Modus BLE 1M (+-250 kHz) oder NRF 1M (+-170 kHz).

#include <Arduino.h>
#include "nrf.h"

static const uint8_t HOP[3] = {26, 50, 74};
static const uint8_t SYNC[3] = {0xA3, 0x10, 0xBC};
static const uint8_t PKT_LEN = 20;

static uint8_t rxBuf[32];
static uint8_t txBuf[40];
static bool bleMode = true;  // true: Ble_1Mbit (+-250 kHz), false: Nrf_1Mbit (+-170 kHz)
static int8_t txPower = 8;   // dBm
static String lineBuf;
static bool quietTx = false;  // sendFrame ohne Ausgabe (fuer Folgen)
static bool cmdUnknown = false;
static String line1Buf;  // Eingabe von Serial1 (ESP32)
static bool listening = false;  // Dauerempfang der Original-Fernbedienung (Kanal 74)
static const char* FW_VERSION = "nano-2.0";

// ---------- Radio-Grundlagen ----------

static void radioDisable() {
  listening = false;
  NRF_RADIO->SHORTS = 0;
  NRF_RADIO->EVENTS_DISABLED = 0;
  NRF_RADIO->TASKS_DISABLE = 1;
  while (NRF_RADIO->EVENTS_DISABLED == 0) {
  }
  NRF_RADIO->EVENTS_DISABLED = 0;
}

static void startHfxo() {
  NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
  NRF_CLOCK->TASKS_HFCLKSTART = 1;
  while (NRF_CLOCK->EVENTS_HFCLKSTARTED == 0) {
  }
}

static uint32_t txPowerReg(int8_t dbm) {
  if (dbm >= 8) return RADIO_TXPOWER_TXPOWER_Pos8dBm;
  if (dbm >= 6) return RADIO_TXPOWER_TXPOWER_Pos6dBm;
  if (dbm >= 4) return RADIO_TXPOWER_TXPOWER_Pos4dBm;
  if (dbm >= 0) return RADIO_TXPOWER_TXPOWER_0dBm;
  if (dbm >= -4) return RADIO_TXPOWER_TXPOWER_Neg4dBm;
  if (dbm >= -8) return RADIO_TXPOWER_TXPOWER_Neg8dBm;
  return RADIO_TXPOWER_TXPOWER_Neg12dBm;
}

// Gemeinsame Konfiguration. statLen = feste Nutzlastlaenge.
// balen = Basisadresse in Byte (1..4); Adresse gesamt = balen + 1 Prefix-Byte.
static uint8_t rxBalen = 1;  // Empfang: 2 Byte Adresse AA AA (wie der nRF24-Trick)
static void radioConfig(uint8_t statLen, uint8_t balen = 2) {
  radioDisable();
  NRF_RADIO->MODE = bleMode ? (RADIO_MODE_MODE_Ble_1Mbit << RADIO_MODE_MODE_Pos)
                            : (RADIO_MODE_MODE_Nrf_1Mbit << RADIO_MODE_MODE_Pos);
  NRF_RADIO->TXPOWER = txPowerReg(txPower) << RADIO_TXPOWER_TXPOWER_Pos;
  // Kein S0/LENGTH/S1, 8-Bit-Praeambel.
  NRF_RADIO->PCNF0 = (0 << RADIO_PCNF0_S0LEN_Pos) | (0 << RADIO_PCNF0_LFLEN_Pos) | (0 << RADIO_PCNF0_S1LEN_Pos) |
                     (RADIO_PCNF0_PLEN_8bit << RADIO_PCNF0_PLEN_Pos);
  // Feste Laenge, Basisadresse 2 Byte (+1 Prefix = 3 Byte), Big Endian (MSB zuerst, wie nRF24), kein Whitening.
  NRF_RADIO->PCNF1 = ((uint32_t)statLen << RADIO_PCNF1_MAXLEN_Pos) | ((uint32_t)statLen << RADIO_PCNF1_STATLEN_Pos) |
                     ((uint32_t)balen << RADIO_PCNF1_BALEN_Pos) | (RADIO_PCNF1_ENDIAN_Big << RADIO_PCNF1_ENDIAN_Pos) |
                     (RADIO_PCNF1_WHITEEN_Disabled << RADIO_PCNF1_WHITEEN_Pos);
  // Adresse AA AA AA: in beiden Bitreihenfolgen ein reines 1010-Muster.
  NRF_RADIO->BASE0 = 0xAAAAAAAA;
  NRF_RADIO->PREFIX0 = 0xAA;
  NRF_RADIO->TXADDRESS = 0;
  NRF_RADIO->RXADDRESSES = 1;
  NRF_RADIO->CRCCNF = 0;  // kein CRC
}

// ---------- Hilfen ----------

static uint8_t getBit(const uint8_t* b, size_t i) { return (b[i >> 3] >> (7 - (i & 7))) & 1; }

static uint8_t getByteAt(const uint8_t* b, size_t bitPos) {
  uint8_t v = 0;
  for (uint8_t k = 0; k < 8; k++) v = (v << 1) | getBit(b, bitPos + k);
  return v;
}

// Sucht SYNC bitweise in buf (len Byte). Gibt Bitposition oder -1 zurueck.
static int findSync(const uint8_t* buf, size_t len) {
  size_t bits = len * 8;
  for (size_t p = 0; p + PKT_LEN * 8 <= bits; p++) {
    if (getByteAt(buf, p) == SYNC[0] && getByteAt(buf, p + 8) == SYNC[1] && getByteAt(buf, p + 16) == SYNC[2])
      return (int)p;
  }
  return -1;
}

static uint8_t rev8(uint8_t v) {
  v = (uint8_t)((v & 0xF0) >> 4 | (v & 0x0F) << 4);
  v = (uint8_t)((v & 0xCC) >> 2 | (v & 0x33) << 2);
  v = (uint8_t)((v & 0xAA) >> 1 | (v & 0x55) << 1);
  return v;
}

// Sucht die Kennung normal und bitgespiegelt. Liefert Bitposition, rev = true wenn gespiegelt.
// Bei Treffer steht das (ggf. gespiegelte) Paket in out.
static int findSyncAny(const uint8_t* buf, size_t len, uint8_t* out, bool* rev) {
  int p = findSync(buf, len);
  const uint8_t* src = buf;
  static uint8_t tmp[32];
  *rev = false;
  if (p < 0) {
    for (size_t i = 0; i < len; i++) tmp[i] = rev8(buf[i]);
    p = findSync(tmp, len);
    if (p < 0) return -1;
    src = tmp;
    *rev = true;
  }
  for (uint8_t k = 0; k < PKT_LEN; k++) out[k] = getByteAt(src, p + k * 8);
  return p;
}

static size_t parseHex(String s, uint8_t* out, size_t maxLen) {
  s.replace(" ", "");
  size_t n = 0;
  for (size_t i = 0; i + 1 < s.length() && n < maxLen; i += 2)
    out[n++] = (uint8_t)strtol(s.substring(i, i + 2).c_str(), nullptr, 16);
  return n;
}

static void printHex(const uint8_t* b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (b[i] < 0x10) Serial.print('0');
    Serial.print(b[i], HEX);
    Serial.print(' ');
  }
}

static bool stopRequested() {
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    return true;
  }
  return false;
}

// ---------- Empfang ----------

// Wartet bis zu timeoutUs auf ein Paket. true = Paket in rxBuf.
static bool receiveOne(uint32_t timeoutUs) {
  NRF_RADIO->EVENTS_END = 0;
  NRF_RADIO->TASKS_START = 1;
  uint32_t t0 = micros();
  while (NRF_RADIO->EVENTS_END == 0) {
    if (micros() - t0 > timeoutUs) return false;
  }
  NRF_RADIO->EVENTS_END = 0;
  return true;
}

static void rxBegin(uint8_t ch) {
  radioConfig(32, rxBalen);
  NRF_RADIO->PACKETPTR = (uint32_t)rxBuf;
  NRF_RADIO->FREQUENCY = ch;
  NRF_RADIO->EVENTS_READY = 0;
  NRF_RADIO->TASKS_RXEN = 1;
  while (NRF_RADIO->EVENTS_READY == 0) {
  }
  NRF_RADIO->EVENTS_READY = 0;
}

// rec [s] [ch]: Pakete mit Kennung A3 10 BC sammeln und nach Haeufigkeit ausgeben.
static void recordFrames(uint16_t secs, uint8_t ch) {
  struct Fr {
    uint8_t d[PKT_LEN];
    uint16_t n;
    uint32_t first, last;
  };
  static Fr tab[64];
  size_t used = 0;
  uint32_t raw = 0, hits = 0, revHits = 0;
  rxBegin(ch);
  Serial.print(F("Aufnahme "));
  Serial.print(secs);
  Serial.print(F(" s auf Kanal "));
  Serial.print(ch);
  Serial.print(bleMode ? F(" (BLE 1M)") : F(" (NRF 1M)"));
  Serial.println(F(". JETZT Taste druecken..."));
  uint32_t t0 = millis();
  while (millis() - t0 < (uint32_t)secs * 1000) {
    if (!receiveOne(20000)) continue;
    raw++;
    uint8_t f[PKT_LEN];
    bool rev;
    if (findSyncAny(rxBuf, sizeof(rxBuf), f, &rev) < 0) continue;
    hits++;
    if (rev) revHits++;
    size_t i = 0;
    for (; i < used; i++)
      if (memcmp(tab[i].d, f, PKT_LEN) == 0) break;
    uint32_t now = millis() - t0;
    if (i == used) {
      if (used >= 64) continue;
      memcpy(tab[used].d, f, PKT_LEN);
      tab[used].n = 0;
      tab[used].first = now;
      used++;
    }
    tab[i].n++;
    tab[i].last = now;
  }
  radioDisable();
  Serial.print(F("Fertig: "));
  Serial.print(raw);
  Serial.print(F(" Rohpakete, "));
  Serial.print(hits);
  Serial.print(F(" mit Kennung A3 10 BC (davon "));
  Serial.print(revHits);
  Serial.print(F(" bitgespiegelt), "));
  Serial.print(used);
  Serial.println(F(" verschiedene. In zeitlicher Reihenfolge (nur >= 3x, Zeit in ms ab Start):"));
  for (size_t i = 0; i < used; i++) {
    if (tab[i].n < 3) continue;
    Serial.print(F("  "));
    Serial.print(tab[i].first);
    Serial.print(F("-"));
    Serial.print(tab[i].last);
    Serial.print(F("\tx"));
    Serial.print(tab[i].n);
    Serial.print(F("\t"));
    printHex(tab[i].d, PKT_LEN);
    Serial.println();
  }
}

// sniff [ch]: jedes Paket mit Kennung sofort ausgeben, bis eine Taste im Monitor kommt.
static void sniff(uint8_t ch) {
  rxBegin(ch);
  Serial.print(F("Sniff auf Kanal "));
  Serial.print(ch);
  Serial.println(F(". Enter zum Beenden."));
  while (!stopRequested()) {
    if (!receiveOne(20000)) continue;
    uint8_t f[PKT_LEN];
    bool rev;
    int p = findSyncAny(rxBuf, sizeof(rxBuf), f, &rev);
    if (p < 0) continue;
    Serial.print(millis());
    Serial.print(F("  bit"));
    Serial.print(p);
    Serial.print(rev ? F(" R  ") : F("    "));
    printHex(f, PKT_LEN);
    Serial.println();
  }
  radioDisable();
  Serial.println(F("Gestoppt."));
}

// raw [ch]: alle empfangenen Rohpakete (32 Byte) ausgeben, max. 40 Zeilen oder bis Enter.
static void rawDump(uint8_t ch) {
  rxBegin(ch);
  Serial.print(F("Rohdaten Kanal "));
  Serial.print(ch);
  Serial.println(F(", max. 40 Pakete. Jetzt Taste gedrueckt halten. Enter beendet."));
  uint8_t lines = 0;
  uint32_t t0 = millis();
  while (lines < 40 && millis() - t0 < 15000 && !stopRequested()) {
    if (!receiveOne(20000)) continue;
    printHex(rxBuf, sizeof(rxBuf));
    Serial.println();
    lines++;
  }
  radioDisable();
  Serial.println(F("Ende."));
}

// ---------- Dauerempfang: Original-Fernbedienung mitlesen ----------

// Taste aus den 9 Bytes nach der Kennung bestimmen (byte2 = Tastenart, unteres Halbbyte von byte1 = Taste).
static const char* classifyKey(const uint8_t* d) {
  // Bei Tastenpaaren unterscheiden die zwei untersten Bits von d[1]: 01 = erste, 10 = zweite Taste.
  // (Das obere Halbbyte wechselt, deshalb nicht das ganze Halbbyte vergleichen.)
  uint8_t pair = d[1] & 0x03;
  switch (d[2]) {
    case 0x18: return "power";
    case 0x98: return pair == 1 ? "up" : pair == 2 ? "down" : "unknown";
    case 0x58: return pair == 1 ? "cooler" : pair == 2 ? "warmer" : "unknown";
    case 0xD8: return pair == 1 ? "night" : pair == 2 ? "cct" : "unknown";
    case 0xD9:
    case 0xDA: return "cct";
    case 0x59: return "off60";
  }
  return "unknown";
}

static const uint8_t REMOTE_ID[11] = {0xA3, 0x10, 0xBC, 0xDE, 0xD7, 0x42, 0x60, 0x02, 0x00, 0x82, 0x0E};
static uint8_t lastEvData[9];
static uint32_t lastEvMs = 0;

static void handleRemoteFrame(const uint8_t* f) {
  if (memcmp(f, REMOTE_ID, 11) != 0) return;  // nicht unsere Fernbedienung
  const uint8_t* d = f + 11;
  uint32_t now = millis();
  // Dasselbe Paket mehrfach (wiederholt auf demselben Kanal) nur einmal melden.
  if (memcmp(d, lastEvData, 9) == 0 && now - lastEvMs < 400) {
    lastEvMs = now;
    return;
  }
  memcpy(lastEvData, d, 9);
  lastEvMs = now;
  const char* key = classifyKey(d);
  char hex[19];
  for (uint8_t i = 0; i < 9; i++) sprintf(&hex[i * 2], "%02X", d[i]);
  Serial1.print("EV ");
  Serial1.print(key);
  Serial1.print(' ');
  Serial1.println(hex);
  Serial.print(F("[Fernbedienung] "));
  Serial.print(key);
  Serial.print(' ');
  Serial.println(hex);
}

// Nicht blockierend: im Leerlauf auf Kanal 74 lauschen, Pakete der Fernbedienung melden.
static void listenTick() {
  if (!listening) {
    rxBegin(74);
    NRF_RADIO->EVENTS_END = 0;
    NRF_RADIO->TASKS_START = 1;
    listening = true;
    return;
  }
  if (NRF_RADIO->EVENTS_END) {
    NRF_RADIO->EVENTS_END = 0;
    uint8_t f[PKT_LEN];
    bool rev;
    if (findSyncAny(rxBuf, sizeof(rxBuf), f, &rev) >= 0) handleRemoteFrame(f);
    NRF_RADIO->TASKS_START = 1;
  }
}

// ---------- Senden ----------

// pkt = Paket ab A3 (z.B. 20 Byte). pre = Anzahl zusaetzlicher AA-Byte vor dem Paket in der Nutzlast.
static void sendFrame(const uint8_t* pkt, size_t n, uint8_t pre, uint16_t ms) {
  size_t len = pre + n;
  if (len > sizeof(txBuf)) {
    Serial.println(F("Paket zu lang."));
    return;
  }
  for (uint8_t i = 0; i < pre; i++) txBuf[i] = 0xAA;
  memcpy(&txBuf[pre], pkt, n);
  radioConfig((uint8_t)len);
  NRF_RADIO->PACKETPTR = (uint32_t)txBuf;
  NRF_RADIO->SHORTS = RADIO_SHORTS_READY_START_Msk | RADIO_SHORTS_END_DISABLE_Msk;
  uint32_t t0 = millis();
  uint32_t sent = 0;
  while (millis() - t0 < ms) {
    for (uint8_t c = 0; c < 3; c++) {
      NRF_RADIO->FREQUENCY = HOP[c];
      for (uint8_t k = 0; k < 3; k++) {
        NRF_RADIO->EVENTS_DISABLED = 0;
        NRF_RADIO->TASKS_TXEN = 1;
        while (NRF_RADIO->EVENTS_DISABLED == 0) {
        }
        sent++;
        delayMicroseconds(600);
      }
    }
  }
  NRF_RADIO->SHORTS = 0;
  if (quietTx) return;
  Serial.print(F("Gesendet: "));
  Serial.print(sent);
  Serial.print(F(" Pakete in "));
  Serial.print(ms);
  Serial.print(F(" ms ("));
  Serial.print(bleMode ? F("BLE 1M") : F("NRF 1M"));
  Serial.print(F(", "));
  Serial.print(txPower);
  Serial.print(F(" dBm, "));
  Serial.print(pre);
  Serial.println(F("x AA vor dem Paket)."));
}

// ---------- Aufgenommene Tastenfolgen (gehaltene Taste, alle ~210 ms ein neues Paket) ----------

static const uint8_t ID[11] = {0xA3, 0x10, 0xBC, 0xDE, 0xD7, 0x42, 0x60, 0x02, 0x00, 0x82, 0x0E};

static const uint8_t SEQ_DOWN[][9] = {
    {0x2F, 0x0E, 0x98, 0x01, 0x00, 0x6C, 0x82, 0x60, 0x00}, {0x2C, 0x8E, 0x98, 0x01, 0x02, 0x6E, 0x28, 0x70, 0x00},
    {0x2E, 0x8E, 0x98, 0x01, 0x01, 0x6D, 0xC6, 0x00, 0x00}, {0x2D, 0x8E, 0x98, 0x01, 0x03, 0x6F, 0x4E, 0xC0, 0x00},
    {0x2F, 0x8E, 0x98, 0x01, 0x00, 0xEC, 0x31, 0x38, 0x00}, {0x2C, 0x4E, 0x98, 0x01, 0x02, 0xEE, 0x8A, 0x40, 0x00},
    {0x2E, 0x4E, 0x98, 0x01, 0x01, 0xED, 0x64, 0x30, 0x00}, {0x2D, 0x4E, 0x98, 0x01, 0x03, 0xEF, 0xEC, 0xF0, 0x00},
    {0x2F, 0x4E, 0x98, 0x01, 0x00, 0x1F, 0xDD, 0xFC, 0x00}, {0x2C, 0xCE, 0x98, 0x01, 0x02, 0x1D, 0x77, 0xEC, 0x00},
    {0x2E, 0xCE, 0x98, 0x01, 0x01, 0x1E, 0x99, 0x9C, 0x00}, {0x2D, 0xCE, 0x98, 0x01, 0x03, 0x1C, 0x11, 0x5C, 0x00},
    {0x2F, 0xCE, 0x98, 0x01, 0x00, 0x9F, 0x6E, 0xA4, 0x00},
};

static const uint8_t SEQ_UP[][9] = {
    {0x2E, 0x2D, 0x98, 0x01, 0x03, 0x9E, 0xBB, 0xA8, 0x00}, {0x2D, 0x2D, 0x98, 0x01, 0x00, 0x5D, 0xC9, 0x34, 0x00},
    {0x2F, 0x2D, 0x98, 0x01, 0x02, 0x5F, 0x04, 0x54, 0x00}, {0x2C, 0xAD, 0x98, 0x01, 0x01, 0x5C, 0x8D, 0x54, 0x00},
    {0x2E, 0xAD, 0x98, 0x01, 0x03, 0x5E, 0x40, 0x34, 0x00}, {0x2D, 0xAD, 0x98, 0x01, 0x00, 0xDD, 0x7A, 0x6C, 0x00},
    {0x2F, 0xAD, 0x98, 0x01, 0x02, 0xDF, 0xB7, 0x0C, 0x00}, {0x2C, 0x6D, 0x98, 0x01, 0x01, 0xDC, 0x2F, 0x64, 0x00},
    {0x2E, 0x6D, 0x98, 0x01, 0x03, 0xDE, 0xE2, 0x04, 0x00}, {0x2D, 0x6D, 0x98, 0x01, 0x00, 0x3F, 0x94, 0xB8, 0x00},
    {0x2F, 0x6D, 0x98, 0x01, 0x02, 0x3D, 0x59, 0xD8, 0x00}, {0x2C, 0xED, 0x98, 0x01, 0x01, 0x3E, 0xD0, 0xD8, 0x00},
    {0x2E, 0xED, 0x98, 0x01, 0x03, 0x3C, 0x1D, 0xB8, 0x00}, {0x2D, 0xED, 0x98, 0x01, 0x00, 0xBF, 0x27, 0xE0, 0x00},
    {0x2F, 0xED, 0x98, 0x01, 0x02, 0xBD, 0xEA, 0x80, 0x00}, {0x2C, 0x1D, 0x98, 0x01, 0x01, 0xBC, 0x5E, 0x44, 0x00},
    {0x2E, 0x1D, 0x98, 0x01, 0x03, 0xBE, 0x93, 0x24, 0x00}, {0x2D, 0x1D, 0x98, 0x01, 0x00, 0x7D, 0xE1, 0xB8, 0x00},
    {0x2F, 0x1D, 0x98, 0x01, 0x02, 0x7F, 0x2C, 0xD8, 0x00}, {0x2C, 0x9D, 0x98, 0x01, 0x01, 0x7C, 0xA5, 0xD8, 0x00},
};

// Schneeflocke gehalten: kaelter
static const uint8_t SEQ_COOLER[][9] = {
    {0x2D, 0xF9, 0x58, 0x01, 0x00, 0x66, 0x43, 0x4C, 0x00}, {0x2F, 0xF9, 0x58, 0x01, 0x02, 0x64, 0x8E, 0x2C, 0x00},
    {0x2C, 0x05, 0x58, 0x01, 0x01, 0x66, 0x81, 0xA0, 0x00}, {0x2E, 0x05, 0x58, 0x01, 0x03, 0x64, 0x4C, 0xC0, 0x00},
    {0x2D, 0x05, 0x58, 0x01, 0x00, 0xE7, 0x76, 0x98, 0x00}, {0x2F, 0x05, 0x58, 0x01, 0x02, 0xE5, 0xBB, 0xF8, 0x00},
    {0x2C, 0x85, 0x58, 0x01, 0x01, 0xE6, 0x32, 0xF8, 0x00}, {0x2E, 0x85, 0x58, 0x01, 0x03, 0xE4, 0xFF, 0x98, 0x00},
    {0x2D, 0x85, 0x58, 0x01, 0x00, 0x14, 0x8B, 0x34, 0x00}, {0x2F, 0x85, 0x58, 0x01, 0x02, 0x16, 0x46, 0x54, 0x00},
    {0x2C, 0x45, 0x58, 0x01, 0x01, 0x15, 0xDE, 0x3C, 0x00}, {0x2E, 0x45, 0x58, 0x01, 0x03, 0x17, 0x13, 0x5C, 0x00},
    {0x2D, 0x45, 0x58, 0x01, 0x00, 0x94, 0x29, 0x04, 0x00}, {0x2F, 0x45, 0x58, 0x01, 0x02, 0x96, 0xE4, 0x64, 0x00},
    {0x2C, 0xC5, 0x58, 0x01, 0x01, 0x95, 0x6D, 0x64, 0x00}, {0x2E, 0xC5, 0x58, 0x01, 0x03, 0x97, 0xA0, 0x04, 0x00},
    {0x2D, 0xC5, 0x58, 0x01, 0x00, 0x54, 0xD2, 0x98, 0x00}, {0x2F, 0xC5, 0x58, 0x01, 0x02, 0x56, 0x1F, 0xF8, 0x00},
};

// Sonne gehalten: waermer
static const uint8_t SEQ_WARMER[][9] = {
    {0x2C, 0x26, 0x58, 0x01, 0x02, 0x54, 0x24, 0x84, 0x00}, {0x2E, 0x26, 0x58, 0x01, 0x01, 0x57, 0xCA, 0xF4, 0x00},
    {0x2D, 0x26, 0x58, 0x01, 0x03, 0x55, 0x42, 0x34, 0x00}, {0x2F, 0x26, 0x58, 0x01, 0x00, 0xD6, 0x3D, 0xCC, 0x00},
    {0x2C, 0xA6, 0x58, 0x01, 0x02, 0xD4, 0x97, 0xDC, 0x00}, {0x2E, 0xA6, 0x58, 0x01, 0x01, 0xD7, 0x79, 0xAC, 0x00},
    {0x2D, 0xA6, 0x58, 0x01, 0x03, 0xD5, 0xF1, 0x6C, 0x00}, {0x2F, 0xA6, 0x58, 0x01, 0x00, 0x34, 0xC2, 0x70, 0x00},
    {0x2C, 0x66, 0x58, 0x01, 0x02, 0x36, 0x79, 0x08, 0x00}, {0x2E, 0x66, 0x58, 0x01, 0x01, 0x35, 0x97, 0x78, 0x00},
    {0x2D, 0x66, 0x58, 0x01, 0x03, 0x37, 0x1F, 0xB8, 0x00}, {0x2F, 0x66, 0x58, 0x01, 0x00, 0xB4, 0x60, 0x40, 0x00},
    {0x2C, 0xE6, 0x58, 0x01, 0x02, 0xB6, 0xCA, 0x50, 0x00}, {0x2E, 0xE6, 0x58, 0x01, 0x01, 0xB5, 0x24, 0x20, 0x00},
    {0x2D, 0xE6, 0x58, 0x01, 0x03, 0xB7, 0xAC, 0xE0, 0x00}, {0x2F, 0xE6, 0x58, 0x01, 0x00, 0x74, 0x9B, 0xDC, 0x00},
    {0x2C, 0x16, 0x58, 0x01, 0x02, 0x74, 0x0C, 0x08, 0x00}, {0x2E, 0x16, 0x58, 0x01, 0x01, 0x77, 0xE2, 0x78, 0x00},
    {0x2D, 0x16, 0x58, 0x01, 0x03, 0x75, 0x6A, 0xB8, 0x00},
};

// Einzelne Tasten (je ein aufgenommenes Paket, 9 Byte nach der Kennung). Alle per Funk getestet.
struct Key {
  const char* name;
  uint8_t d[9];
};
static const Key KEYS[] = {
    {"power", {0x2E, 0xC6, 0x18, 0x01, 0x01, 0xE4, 0x08, 0xDC, 0x00}},  // Ein/Aus (Umschalten)
    {"night", {0x2F, 0x9D, 0xD8, 0x03, 0x02, 0x80, 0x10, 0x04, 0x00}},  // Nachtlicht
    {"cct1", {0x2C, 0xBE, 0xD8, 0x03, 0x02, 0x20, 0x8D, 0x68, 0x00}},   // Weisston, Paket 1
    {"cct2", {0x2E, 0xBE, 0xDA, 0x03, 0x03, 0x21, 0xC8, 0x50, 0x00}},   // Weisston, Paket 2
    {"cct3", {0x2D, 0xBE, 0xD9, 0x03, 0x02, 0xA0, 0x2F, 0xF4, 0x00}},   // Weisston, Paket 3
    {"off60", {0x2D, 0xB0, 0x59, 0xA9, 0x00, 0x94, 0x57, 0x8C, 0x00}},  // Aus in 60 s
};
static uint8_t cctNext = 0;

static bool sendKey(const String& name) {
  String n = name;
  if (n == "cct") {  // reihum Paket 1, 2, 3
    n = String("cct") + String(cctNext + 1);
    cctNext = (cctNext + 1) % 3;
  }
  for (const Key& k : KEYS) {
    if (n == k.name) {
      uint8_t pkt[PKT_LEN];
      memcpy(pkt, ID, 11);
      memcpy(&pkt[11], k.d, 9);
      quietTx = true;
      sendFrame(pkt, PKT_LEN, 2, 400);
      quietTx = false;
      Serial.print(F("Taste "));
      Serial.print(n);
      Serial.println(F(" gesendet."));
      return true;
    }
  }
  return false;
}

// Spielt eine Folge ab: jedes Paket stepMs lang (hoppend), wie eine gehaltene Taste.
static void playSeq(const uint8_t (*seq)[9], size_t count, size_t n, uint16_t stepMs, const __FlashStringHelper* name) {
  if (n == 0 || n > count) n = count;
  uint8_t pkt[PKT_LEN];
  memcpy(pkt, ID, 11);
  quietTx = true;
  for (size_t i = 0; i < n; i++) {
    memcpy(&pkt[11], seq[i], 9);
    sendFrame(pkt, PKT_LEN, 2, stepMs);
  }
  quietTx = false;
  Serial.print(name);
  Serial.print(F(": "));
  Serial.print(n);
  Serial.print(F(" Pakete a "));
  Serial.print(stepMs);
  Serial.println(F(" ms gesendet."));
}

// ---------- Befehle ----------

static void printHelp() {
  Serial.println(F("Tasten: power | night | cct (reihum) | cct1..3 | off60"));
  Serial.println(F("  gehalten: up | down | cooler | warmer  [n Pakete] [ms je Paket]"));
  Serial.println(F("  (gleiche Befehle auch ueber Serial1 = Pins D0/D1, 115200, Antwort OK/ERR)"));
  Serial.println(F("Befehle:"));
  Serial.println(F("  rec [s] [ch]      Fernbedienung aufnehmen (Standard 8 s, Kanal 74)"));
  Serial.println(F("  sniff [ch]        Pakete laufend anzeigen, Enter beendet"));
  Serial.println(F("  raw [ch]          Rohdaten zeigen (max. 40 Pakete)"));
  Serial.println(F("  alen 2..5         Laenge der Empfangsadresse AA.. (Standard 2)"));
  Serial.println(F("  tx <hex> [ms]     Paket ab A3 senden (Standard 400 ms auf 26/50/74, 2x AA davor)"));
  Serial.println(F("  txp <n> <hex>     wie tx, aber mit n AA-Byte davor (0..8)"));
  Serial.println(F("  down [n] [ms]     Dunkler halten: n Pakete der Aufnahme (max 13), je ms (Standard 210)"));
  Serial.println(F("  up [n] [ms]       Heller halten: n Pakete der Aufnahme (max 20), je ms (Standard 210)"));
  Serial.println(F("  mode ble|nrf     Modulation: BLE 1M (+-250 kHz, Standard) oder NRF 1M (+-170 kHz)"));
  Serial.println(F("  pwr <dBm>         Sendeleistung (-12..8, Standard 8)"));
  Serial.println(F("  status | help"));
}

static void printStatus() {
  Serial.print(F("Modus "));
  Serial.print(bleMode ? F("BLE 1M") : F("NRF 1M"));
  Serial.print(F(", Leistung "));
  Serial.print(txPower);
  Serial.println(F(" dBm"));
}

static void handleCommand(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;
  String lc = cmd;
  lc.toLowerCase();
  if (sendKey(lc)) {
    return;
  } else if (lc == "ver") {
    Serial.println(FW_VERSION);
  } else if (lc == "help") {
    printHelp();
  } else if (lc == "status") {
    printStatus();
  } else if (lc.startsWith("mode")) {
    if (lc.indexOf("nrf") > 0) bleMode = false;
    else if (lc.indexOf("ble") > 0) bleMode = true;
    printStatus();
  } else if (lc.startsWith("pwr")) {
    txPower = (int8_t)constrain(cmd.substring(3).toInt(), -12, 8);
    printStatus();
  } else if (lc.startsWith("rec")) {
    String rest = cmd.substring(3);
    rest.trim();
    int secs = rest.toInt();
    int sp = rest.indexOf(' ');
    int ch = sp >= 0 ? rest.substring(sp + 1).toInt() : 0;
    if (secs < 1 || secs > 60) secs = 8;
    if (ch < 1 || ch > 100) ch = 74;
    recordFrames((uint16_t)secs, (uint8_t)ch);
  } else if (lc.startsWith("down") || lc.startsWith("up") || lc.startsWith("cooler") || lc.startsWith("warmer")) {
    int sp0 = lc.indexOf(' ');
    String name = sp0 >= 0 ? lc.substring(0, sp0) : lc;
    String rest = sp0 >= 0 ? cmd.substring(sp0 + 1) : String("");
    rest.trim();
    int n = rest.toInt();
    int sp = rest.indexOf(' ');
    int step = sp >= 0 ? rest.substring(sp + 1).toInt() : 210;
    if (step < 20 || step > 2000) step = 210;
    if (n < 0) n = 0;
    if (name == "down")
      playSeq(SEQ_DOWN, sizeof(SEQ_DOWN) / 9, n, (uint16_t)step, F("Dunkler"));
    else if (name == "up")
      playSeq(SEQ_UP, sizeof(SEQ_UP) / 9, n, (uint16_t)step, F("Heller"));
    else if (name == "cooler")
      playSeq(SEQ_COOLER, sizeof(SEQ_COOLER) / 9, n, (uint16_t)step, F("Kaelter"));
    else if (name == "warmer")
      playSeq(SEQ_WARMER, sizeof(SEQ_WARMER) / 9, n, (uint16_t)step, F("Waermer"));
    else {
      cmdUnknown = true;
      Serial.println(F("Unbekannt."));
    }
  } else if (lc.startsWith("raw")) {
    int ch = cmd.substring(3).toInt();
    if (ch < 1 || ch > 100) ch = 74;
    rawDump((uint8_t)ch);
  } else if (lc.startsWith("alen")) {
    int a = cmd.substring(4).toInt();
    if (a >= 2 && a <= 5) rxBalen = (uint8_t)(a - 1);
    Serial.print(F("Empfangsadresse: "));
    Serial.print(rxBalen + 1);
    Serial.println(F(" Byte AA"));
  } else if (lc.startsWith("sniff")) {
    int ch = cmd.substring(5).toInt();
    if (ch < 1 || ch > 100) ch = 74;
    sniff((uint8_t)ch);
  } else if (lc.startsWith("txp")) {
    String rest = cmd.substring(3);
    rest.trim();
    int sp = rest.indexOf(' ');
    if (sp < 0) {
      Serial.println(F("txp <n> <hex>"));
      return;
    }
    int pre = constrain(rest.substring(0, sp).toInt(), 0, 8);
    uint8_t f[32];
    size_t n = parseHex(rest.substring(sp + 1), f, sizeof(f));
    if (n < 4) {
      Serial.println(F("txp <n> <hex>"));
      return;
    }
    sendFrame(f, n, (uint8_t)pre, 400);
  } else if (lc.startsWith("tx")) {
    String rest = cmd.substring(2);
    rest.trim();
    int sp = rest.indexOf(' ');
    String hex = sp >= 0 ? rest.substring(0, sp) : rest;
    int ms = sp >= 0 ? rest.substring(sp + 1).toInt() : 400;
    if (ms < 50 || ms > 5000) ms = 400;
    uint8_t f[32];
    size_t n = parseHex(hex, f, sizeof(f));
    if (n < 4) {
      Serial.println(F("tx <hex> [ms], z.B. tx A310BCDED742600200820E2E4618010164BB8400"));
      return;
    }
    sendFrame(f, n, 2, (uint16_t)ms);
  } else {
    cmdUnknown = true;
    Serial.println(F("Unbekannt. help zeigt die Befehle."));
  }
}

void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 4000) {
  }
  Serial1.begin(115200);
  startHfxo();
  Serial.println();
  Serial.println(F("== Lucande RF-Bridge: nRF52840 =="));
  printStatus();
  printHelp();
}

void loop() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      handleCommand(lineBuf);
      lineBuf = "";
    } else if (lineBuf.length() < 160) {
      lineBuf += c;
    }
  }
  // Befehle vom ESP32 ueber Serial1 (D0 = RX, D1 = TX). Antwort: OK <befehl> bzw. ERR <befehl>.
  while (Serial1.available()) {
    char c = (char)Serial1.read();
    if (c == '\n' || c == '\r') {
      String cmd = line1Buf;
      line1Buf = "";
      cmd.trim();
      if (cmd.length() == 0) continue;
      Serial.print(F("[ESP32] "));
      Serial.println(cmd);
      cmdUnknown = false;
      handleCommand(cmd);
      Serial1.print(cmdUnknown ? "ERR " : "OK ");
      Serial1.println(cmd);
    } else if (line1Buf.length() < 160) {
      line1Buf += c;
    }
  }
  listenTick();
}
