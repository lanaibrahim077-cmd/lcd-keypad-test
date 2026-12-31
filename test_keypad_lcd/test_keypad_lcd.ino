#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>
#include <vector>
#include <algorithm>

LiquidCrystal_I2C lcd(0x27, 16, 2); // ganti 0x3F jika alamat I2C berbeda

// Set true kalau mau tes UI scan tanpa Wi-Fi sekitar
const bool SIMULATE_WIFI_SCAN = false;

// ---------------- KEYPAD 4x4 ----------------
const byte ROWS = 4;
const byte COLS = 4;
char keys[ROWS][COLS] = {
  {'1','2','3','A'},
  {'4','5','6','B'},
  {'7','8','9','C'},
  {'*','0','#','D'}
};

byte rowPins[ROWS] = {13, 14, 16, 17}; // D13, D14, RX2, TX2
byte colPins[COLS] = {18, 19, 23, 32}; // D18, D19, D23, D32
Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// ---------------- CUSTOM CHAR LCD ----------------
byte chSignal[8] = {
  0b00001,
  0b00011,
  0b00011,
  0b00111,
  0b00111,
  0b01111,
  0b11111,
  0b00000
};

byte chCross[8] = {
  0b10001,
  0b01010,
  0b00100,
  0b01010,
  0b10001,
  0b00000,
  0b00000,
  0b00000
};

byte chCheck[8] = {
  0b00000,
  0b00001,
  0b00011,
  0b10110,
  0b11100,
  0b01000,
  0b00000,
  0b00000
};

// ---------------- STATE ----------------
enum ScreenMode {
  SCR_MAIN,
  SCR_LIMIT,
  SCR_STATUS,
  SCR_TOKEN_INPUT,
  SCR_WIFI_SCAN,       // Scan & pilih SSID (*=prev, #=next, D=pilih)
  SCR_WIFI_PASS,       // Input PW multi-tap (D=connect, C=batal)
  SCR_WIFI_CONNECTING, // TERKUNCI
  SCR_WIFI_FAIL,       // D=Retry, A=Scan ulang, C=Batal
  SCR_WIFI_OK          // Tampil IP, D/timeout lanjut
};

ScreenMode mode = SCR_MAIN;

struct ScanItem {
  String ssid;
  int rssi;
  bool open;
};

std::vector<ScanItem> scanList;
int scanIdx = 0;
unsigned long scanScrollMs = 0;
int scanScrollOffset = 0;
bool selectedOpen = false;

String tokenBuf   = "";
String passBuf    = "";
String savedSsid  = "SmartMeter_AP";
String savedPass  = "12345678";
String savedIp    = "-";
String failReason = "NO SIGNAL";

// Multi-tap state
char tapKey = 0;
uint8_t tapIdx = 0;
unsigned long tapLastMs = 0;
const unsigned long TAP_COMMIT_MS = 750;
bool upperCase = false;

// Connect state
unsigned long connStartMs = 0;
unsigned long connLastTickMs = 0;
uint8_t connStep = 0;
const unsigned long CONN_TIMEOUT_MS = 10000;
unsigned long okShowUntilMs = 0;
bool wifiBeginSent = false;

// Dummy meter data
bool simTripped = false;
float simV = 220.4f, simI = 0.45f, simP = 99.2f, simE = 0.515f, simLimit = 0.500f;
const float TARIF_PLN = 1444.0f;

unsigned long flashUntil = 0;
String flashL0 = "", flashL1 = "";

// Helper: cetak tepat 16 karakter (rata kiri, padding spasi kanan)
void printRow(int row, const String& text) {
  lcd.setCursor(0, row);
  String s = text;
  if (s.length() > 16) s = s.substring(0, 16);
  lcd.print(s);
  for (int i = s.length(); i < 16; i++) lcd.print(' ');
}

// Helper: untuk teks input panjang (scroll dari kanan, selalu tampil 16 karakter terakhir)
void printRowTail(int row, const String& text) {
  lcd.setCursor(0, row);
  String s = text.length() > 16 ? text.substring(text.length() - 16) : text;
  lcd.print(s);
  for (int i = s.length(); i < 16; i++) lcd.print(' ');
}

// Helper: cetak ikon custom (1 kolom) + spasi (1) + teks (14) = pas 16 kolom
void printRowIcon(int row, byte iconIdx, const String& text) {
  lcd.setCursor(0, row);
  lcd.write(iconIdx);
  lcd.print(' ');
  String s = text;
  if (s.length() > 14) s = s.substring(0, 14);
  lcd.print(s);
  for (int i = s.length(); i < 14; i++) lcd.print(' ');
}

void setFlash(const String& l0, const String& l1, unsigned long ms = 1100) {
  flashL0 = l0;
  flashL1 = l1;
  flashUntil = millis() + ms;
}

const char* multiTapMap(char k) {
  switch (k) {
    case '0': return " _-0";
    case '1': return ".@!#1";
    case '2': return "abc2";
    case '3': return "def3";
    case '4': return "ghi4";
    case '5': return "jkl5";
    case '6': return "mno6";
    case '7': return "pqrs7";
    case '8': return "tuv8";
    case '9': return "wxyz9";
    default:  return "";
  }
}

void commitTap(String& target) {
  if (tapKey == 0) return;
  const char* map = multiTapMap(tapKey);
  size_t len = strlen(map);
  if (len > 0) {
    char ch = map[tapIdx % len];
    if (upperCase && ch >= 'a' && ch <= 'z') ch = ch - 'a' + 'A';
    target += ch;
  }
  tapKey = 0;
  tapIdx = 0;
}

void handleMultiTap(char k, String& target) {
  unsigned long now = millis();
  const char* map = multiTapMap(k);
  if (strlen(map) == 0) return;

  if (tapKey == k && (now - tapLastMs) <= TAP_COMMIT_MS) {
    tapIdx++;
  } else {
    commitTap(target);
    tapKey = k;
    tapIdx = 0;
  }
  tapLastMs = now;
}

String buildPreview(const String& target, bool maskCommitted = false) {
  String out = target;
  if (maskCommitted && out.length() > 0) {
    for (size_t i = 0; i < out.length(); i++) out[i] = '*';
  }
  if (tapKey != 0) {
    const char* map = multiTapMap(tapKey);
    char ch = map[tapIdx % strlen(map)];
    if (upperCase && ch >= 'a' && ch <= 'z') ch = ch - 'a' + 'A';
    out += '[';
    out += ch;
    out += ']';
  }
  return out;
}

// ---------------- ANIMASI STARTUP (16x2 RAPI) ----------------
void showStartup() {
  lcd.clear();
  printRow(0, " POWER MONITOR  ");
  printRow(1, " SMART METER X6 ");
  delay(1200);

  printRow(0, "AP: SmartMeterX6");
  printRow(1, "PW: 12345678    ");
  delay(1400);

  printRow(0, "  INITIALIZING  ");
  printRow(1, "                ");
  for (int i = 0; i < 16; i++) {
    lcd.setCursor(i, 1);
    lcd.print((char)255);
    delay(40);
  }
  delay(200);
  lcd.clear();
}

// ---------------- SCAN WIFI ----------------
void startWifiScan() {
  printRowIcon(0, 0, "SCANNING... ");
  printRow(1, "CARI SSID       ");

  scanList.clear();
  scanIdx = 0;
  scanScrollOffset = 0;
  scanScrollMs = millis();

  if (SIMULATE_WIFI_SCAN) {
    scanList.push_back({"Kos_Sukolilo_5G", -46, false});
    scanList.push_back({"Warkop_Gratis", -58, true});
    scanList.push_back({"IndiHome_24GHz", -67, false});
    scanList.push_back({"Lab_Elektronika", -75, false});
  } else {
    WiFi.mode(WIFI_AP_STA);
    WiFi.disconnect();
    delay(80);
    int n = WiFi.scanNetworks(false, false);
    for (int i = 0; i < n; i++) {
      String s = WiFi.SSID(i);
      if (s.length() == 0) continue;
      int rssi = WiFi.RSSI(i);
      bool open = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);

      bool dup = false;
      for (auto &it : scanList) {
        if (it.ssid == s) {
          if (rssi > it.rssi) {
            it.rssi = rssi;
            it.open = open;
          }
          dup = true;
          break;
        }
      }
      if (!dup) scanList.push_back({s, rssi, open});
    }
    WiFi.scanDelete();
  }

  std::sort(scanList.begin(), scanList.end(), [](const ScanItem &a, const ScanItem &b) {
    return a.rssi > b.rssi;
  });

  if (scanList.empty()) {
    failReason = "NO WIFI FOUND";
    mode = SCR_WIFI_FAIL;
    return;
  }

  mode = SCR_WIFI_SCAN;
}

void drawWifiScan(unsigned long now) {
  if (scanList.empty()) return;
  const ScanItem &cur = scanList[scanIdx];

  // Baris 0: [ikon] 1/4 -46dB L  (pas 16 kolom)
  char top[15];
  snprintf(top, sizeof(top), "%d/%d %ddB %c",
           scanIdx + 1, (int)scanList.size(), cur.rssi, cur.open ? 'O' : 'L');
  printRowIcon(0, 0, top);

  // Baris 1: >SSID (auto-scroll kalau panjang)
  String body = ">" + cur.ssid;
  if ((int)body.length() <= 16) {
    printRow(1, body);
  } else {
    if (now - scanScrollMs >= 350) {
      scanScrollMs = now;
      scanScrollOffset++;
      if (scanScrollOffset > (int)body.length() - 16 + 3) scanScrollOffset = 0;
    }
    int start = min(scanScrollOffset, (int)body.length() - 16);
    printRow(1, body.substring(start, start + 16));
  }
}

// ---------------- CONNECT LOCK ----------------
void startConnectLock() {
  mode = SCR_WIFI_CONNECTING;
  connStartMs = millis();
  connLastTickMs = 0;
  connStep = 0;
  wifiBeginSent = false;
  Serial.printf("[WIFI] Connecting to %s...\n", savedSsid.c_str());
}

void updateConnectLock(unsigned long now) {
  if (mode != SCR_WIFI_CONNECTING) return;

  if (!SIMULATE_WIFI_SCAN && !wifiBeginSent) {
    wifiBeginSent = true;
    WiFi.mode(WIFI_AP_STA);
    if (selectedOpen || savedPass.length() == 0) WiFi.begin(savedSsid.c_str());
    else                                         WiFi.begin(savedSsid.c_str(), savedPass.c_str());
  }

  if (now - connLastTickMs >= 450) {
    connLastTickMs = now;
    connStep++;

    String dots = "";
    for (uint8_t i = 0; i < (connStep % 4); i++) dots += '.';
    printRowIcon(0, 0, "CONNECTING" + dots);

    String bar = "";
    int filled = (connStep % 14) + 1;
    for (int i = 0; i < 14; i++) bar += (i < filled) ? '#' : '-';
    printRow(1, "[" + bar + "]");
  }

  if (!SIMULATE_WIFI_SCAN && WiFi.status() == WL_CONNECTED) {
    savedIp = WiFi.localIP().toString();
    mode = SCR_WIFI_OK;
    okShowUntilMs = now + 5000;
    Serial.printf("[WIFI] CONNECTED IP=%s\n", savedIp.c_str());
    return;
  }

  if (now - connStartMs >= CONN_TIMEOUT_MS) {
    if (SIMULATE_WIFI_SCAN) {
      bool ok = selectedOpen || (savedPass.length() >= 4);
      if (ok) {
        savedIp = "192.168.1." + String(random(20, 199));
        mode = SCR_WIFI_OK;
        okShowUntilMs = now + 5000;
        return;
      }
      failReason = (savedPass.length() == 0) ? "NO SIGNAL" : "AUTH FAILED";
      mode = SCR_WIFI_FAIL;
      return;
    }

    WiFi.disconnect();
    failReason = "CONN TIMEOUT";
    mode = SCR_WIFI_FAIL;
    Serial.printf("[WIFI] FAIL: %s\n", failReason.c_str());
  }
}

void drawLCD() {
  unsigned long now = millis();
  if (mode == SCR_WIFI_CONNECTING) return; // terkunci di updateConnectLock()

  if (now < flashUntil) {
    printRow(0, flashL0);
    printRow(1, flashL1);
    return;
  }

  if (mode == SCR_WIFI_SCAN) {
    drawWifiScan(now);
    return;
  }

  char l0[17];
  char l1[17];

  switch (mode) {
    case SCR_MAIN:
      if (simTripped) {
        printRow(0, "TRIP! Tekan #   ");
        snprintf(l1, sizeof(l1), "E:%.3f kWh D:OK", simE);
        printRow(1, l1);
      } else {
        snprintf(l0, sizeof(l0), "V:%5.1f  I:%5.2f", simV, simI);
        snprintf(l1, sizeof(l1), "P:%3dW  E:%6.3f", (int)simP, simE);
        printRow(0, l0);
        printRow(1, l1);
      }
      break;

    case SCR_LIMIT:
      snprintf(l0, sizeof(l0), "Lim:%6.3f kWh", simLimit);
      snprintf(l1, sizeof(l1), "Rp %-7d[A:WF]", (int)(simLimit * TARIF_PLN));
      printRow(0, l0);
      printRow(1, l1);
      break;

    case SCR_STATUS:
      printRow(0, simTripped ? "STATUS: TRIPPED " : "STATUS: NORMAL  ");
      printRow(1, "IP:" + savedIp);
      break;

    case SCR_TOKEN_INPUT:
      printRow(0, "TOKEN [D:OK C:X]");
      printRowTail(1, tokenBuf.length() ? tokenBuf : "_");
      break;

    case SCR_WIFI_PASS:
      printRow(0, upperCase ? "PASS [ABC]" : "PASS [abc]");
      printRowTail(1, buildPreview(passBuf, true));
      break;

    case SCR_WIFI_FAIL:
      printRowIcon(0, 1, failReason);
      printRow(1, "D:Retry A:Scan C");
      break;

    case SCR_WIFI_OK:
      printRowIcon(0, 2, "CONNECTED");
      printRow(1, "IP:" + savedIp);
      break;

    default:
      break;
  }
}

void setup() {
  Serial.begin(115200);
  randomSeed(esp_random());

  Wire.begin(22, 21);
  lcd.init();
  lcd.backlight();
  lcd.createChar(0, chSignal);
  lcd.createChar(1, chCross);
  lcd.createChar(2, chCheck);

  showStartup();
  drawLCD();
}

void loop() {
  unsigned long now = millis();

  if (mode == SCR_WIFI_CONNECTING) {
    updateConnectLock(now);
    yield();
    return;
  }

  if (mode == SCR_WIFI_OK && now >= okShowUntilMs) {
    mode = SCR_MAIN;
    drawLCD();
  }

  if (tapKey != 0 && (now - tapLastMs) > TAP_COMMIT_MS) {
    if (mode == SCR_WIFI_PASS) commitTap(passBuf);
    drawLCD();
  }

  char k = keypad.getKey();
  if (k) {
    if (mode == SCR_WIFI_SCAN) {
      if (k == '*') {
        if (scanIdx > 0) {
          scanIdx--;
          scanScrollOffset = 0;
          scanScrollMs = now;
        }
        drawWifiScan(now);
      } else if (k == '#') {
        if (scanIdx < (int)scanList.size() - 1) {
          scanIdx++;
          scanScrollOffset = 0;
          scanScrollMs = now;
        }
        drawWifiScan(now);
      } else if (k == 'D') {
        savedSsid = scanList[scanIdx].ssid;
        selectedOpen = scanList[scanIdx].open;
        passBuf = "";
        tapKey = 0;
        tapIdx = 0;
        upperCase = false;
        if (selectedOpen) {
          savedPass = "";
          startConnectLock();
        } else {
          mode = SCR_WIFI_PASS;
          drawLCD();
        }
      } else if (k == 'C') {
        mode = SCR_MAIN;
        drawLCD();
      }
      return;
    }

    if (mode == SCR_WIFI_FAIL) {
      if (k == 'D') {
        startConnectLock();
      } else if (k == 'A') {
        startWifiScan();
        drawLCD();
      } else if (k == 'C') {
        mode = SCR_MAIN;
        drawLCD();
      }
      return;
    }

    if (mode == SCR_WIFI_OK && k == 'D') {
      mode = SCR_MAIN;
      drawLCD();
      return;
    }

    if (k == 'C') {
      tapKey = 0; tapIdx = 0;
      tokenBuf = ""; passBuf = "";
      mode = SCR_MAIN;
      setFlash("DIBATALKAN", "Menu Utama", 700);
      drawLCD();
    } else if (k == 'B') {
      if (tapKey != 0) {
        tapKey = 0; tapIdx = 0;
      } else if (mode == SCR_TOKEN_INPUT && tokenBuf.length()) {
        tokenBuf.remove(tokenBuf.length() - 1);
      } else if (mode == SCR_WIFI_PASS && passBuf.length()) {
        passBuf.remove(passBuf.length() - 1);
      } else if (mode == SCR_MAIN || mode == SCR_STATUS) {
        mode = SCR_LIMIT;
      }
      drawLCD();
    } else if (k == '#') {
      tokenBuf = "";
      mode = SCR_TOKEN_INPUT;
      drawLCD();
    } else if (k == 'A') {
      if (mode == SCR_WIFI_PASS) {
        upperCase = !upperCase;
      } else {
        startWifiScan();
      }
      drawLCD();
    } else if (k == 'D') {
      if (mode == SCR_TOKEN_INPUT) {
        float addKwh = tokenBuf.toFloat();
        if (addKwh <= 0) addKwh = 0.250f;
        simLimit += addKwh;
        simTripped = false;
        setFlash("TOKEN OK", "+" + String(addKwh, 3) + " kWh", 1200);
        tokenBuf = "";
        mode = SCR_MAIN;
      } else if (mode == SCR_WIFI_PASS) {
        commitTap(passBuf);
        savedPass = passBuf;
        startConnectLock();
      } else {
        mode = (ScreenMode)((mode + 1) % 3);
      }
      drawLCD();
    } else if (k == '*') {
      if (mode == SCR_MAIN || mode == SCR_LIMIT || mode == SCR_STATUS) {
        simTripped = !simTripped;
        setFlash("SIMULASI TRIP", simTripped ? "AKTIF" : "OFF", 800);
      }
      drawLCD();
    } else {
      if (mode == SCR_TOKEN_INPUT) {
        if (isDigit(k)) tokenBuf += k;
      } else if (mode == SCR_WIFI_PASS) {
        handleMultiTap(k, passBuf);
      } else if (k == '1') mode = SCR_MAIN;
      else if (k == '2') mode = SCR_LIMIT;
      else if (k == '3') mode = SCR_STATUS;
      drawLCD();
    }
  }

  static unsigned long lastDummy = 0;
  if (now - lastDummy >= 900) {
    lastDummy = now;
    simV = random(2160, 2260) / 10.0f;
    simI = simTripped ? 0.0f : random(15, 160) / 100.0f;
    simP = simV * simI;
    drawLCD();
  }
}
