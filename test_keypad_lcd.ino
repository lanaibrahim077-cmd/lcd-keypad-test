#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>

LiquidCrystal_I2C lcd(0x27, 16, 2); // ganti 0x3F kalau modul I2C lu beda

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

String buf = "";
char lastKey = '-';
unsigned long lastPressMs = 0;

void drawScreen() {
  lcd.setCursor(0, 0);
  lcd.printf("KEY:%c  T:%4lu  ", lastKey, (millis() - lastPressMs) / 1000 % 10000);
  lcd.setCursor(0, 1);
  String show = buf.length() > 16 ? buf.substring(buf.length() - 16) : buf;
  lcd.print(show);
  for (int i = show.length(); i < 16; i++) lcd.print(' ');
}

void setup() {
  Serial.begin(115200);
  Wire.begin(22, 21);
  lcd.init();
  lcd.backlight();

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("TEST KP + LCD");
  lcd.setCursor(0, 1);
  lcd.print("Press any key...");
  delay(1000);
  drawScreen();
}

void loop() {
  char k = keypad.getKey();
  if (k) {
    lastKey = k;
    lastPressMs = millis();

    if (k == 'C') {
      buf = ""; // clear
    } else if (k == 'B' && buf.length() > 0) {
      buf.remove(buf.length() - 1); // backspace
    } else if (k == '#') {
      Serial.printf("SUBMIT: %s\n", buf.c_str());
      lcd.setCursor(0, 1);
      lcd.print("SENT->SERIAL    ");
      delay(600);
    } else {
      buf += k;
    }

    Serial.printf("KEY=%c | BUF=%s\n", k, buf.c_str());
    drawScreen();
  }

  static unsigned long lastTick = 0;
  if (millis() - lastTick >= 500) {
    lastTick = millis();
    drawScreen();
  }
}
