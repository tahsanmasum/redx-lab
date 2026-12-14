/*
  RedX - FLAME ARRAY TEST (5 eyes only)
  ------------------------------------------------------------------
  Board : ESP32 DevKit V1 (30-pin)      Serial Monitor: 115200 baud
  Wiring (use the D row = outer/bottom row of the flame board, NOT the A row):
     D5 (far left)  -> GPIO 16  (labelled RX2 on the DevKit)
     D4             -> GPIO 32
     D3 (centre)    -> GPIO 33  (this pin is MISPRINTED "D2" on many boards)
     D2             -> GPIO 26
     D1 (far right) -> GPIO 27
     VCC -> 3V3, GND -> GND

  What it does:
   1. At start it checks each wire: a wire that is loose / on the wrong pin
      shows "NOT CONNECTED".
   2. Then 4x per second it prints every eye: the pin level, how much of
      the time it was HIGH, and the pin voltage.
   3. The moment an eye turns ON or OFF a line is printed.
  Hold a lighter 10-20 cm in front of ONE eye at a time.
  Type  w  + Enter to run the wire check again.
  ------------------------------------------------------------------
*/
#include <Arduino.h>

const int   PINS[5]  = {16, 32, 33, 26, 27};
const char* NAMES[5] = {"D5", "D4", "D3", "D2", "D1"};
const int   ACTIVE   = HIGH;          // this flame board outputs HIGH when it sees flame
const uint32_t PRINT_MS = 250;

uint16_t samples[5], highs[5];
bool on[5];
uint32_t tSample = 0, tPrint = 0, tHeader = 0;

// pin can be read as a voltage? (GPIO 16 has no ADC; 26/27 are fine while Wi-Fi is off)
bool hasAdc(int pin) { return pin == 32 || pin == 33 || pin == 26 || pin == 27; }

void wireCheck() {
  Serial.println("\n--- WIRE CHECK (keep flames AWAY from the sensor) ---");
  for (int i = 0; i < 5; i++) {
    pinMode(PINS[i], INPUT_PULLUP);   delay(5); int up = digitalRead(PINS[i]);
    pinMode(PINS[i], INPUT_PULLDOWN); delay(5); int dn = digitalRead(PINS[i]);
    pinMode(PINS[i], INPUT);
    const char* verdict;
    if (up == HIGH && dn == LOW) verdict = "NOT CONNECTED - wire loose, on the A row, or on the wrong ESP32 pin";
    else if (up == LOW && dn == LOW) verdict = "OK (connected, no flame)";
    else verdict = "OK (connected, reads HIGH = sees flame / IR now)";
    Serial.printf("  %s  GPIO %2d : %s\n", NAMES[i], PINS[i], verdict);
  }
  Serial.println("----------------------------------------------------\n");
}

void setup() {
  Serial.begin(115200);
  delay(300);
  analogReadResolution(12);
  Serial.println("\n=== RedX FLAME ARRAY TEST ===");
  wireCheck();
}

void loop() {
  uint32_t now = millis();

  if (Serial.available()) { char c = Serial.read(); if (c == 'w' || c == 'W') wireCheck(); }

  if (now - tSample >= 5) {               // sample every 5 ms (catches flicker)
    tSample = now;
    for (int i = 0; i < 5; i++) {
      bool h = digitalRead(PINS[i]) == ACTIVE;
      samples[i]++; if (h) highs[i]++;
      if (h != on[i]) {                   // print every change, but not chatter faster than 100 ms
        static uint32_t tChange[5];
        if (now - tChange[i] >= 100) {
          tChange[i] = now; on[i] = h;
          Serial.printf(">>> %s (GPIO %d) %s\n", NAMES[i], PINS[i], h ? "FLAME ON" : "off");
        }
      }
    }
  }

  if (now - tPrint >= PRINT_MS) {
    tPrint = now;
    if (now - tHeader >= 10000) {
      tHeader = now;
      Serial.println("eye  GPIO | level | HIGH % | pin volts | verdict");
    }
    for (int i = 0; i < 5; i++) {
      int pct = samples[i] ? (int)(highs[i] * 100UL / samples[i]) : 0;
      int mv = -1;
      if (hasAdc(PINS[i])) { mv = analogReadMilliVolts(PINS[i]); pinMode(PINS[i], INPUT); }
      const char* v = pct >= 30 ? "FLAME"
                    : pct > 0   ? "flicker (only part of the time)"
                    : (mv >= 600 && mv < 2400) ? "WEAK: voltage too low for HIGH - check D row / sensitivity knob"
                    : "-";
      char volts[12];
      if (mv < 0) snprintf(volts, sizeof(volts), "  n/a  ");
      else snprintf(volts, sizeof(volts), "%5.2f V", mv / 1000.0f);
      Serial.printf("%s   %2d  |  %s  |  %3d%%  |  %s  | %s\n",
                    NAMES[i], PINS[i], digitalRead(PINS[i]) == ACTIVE ? "HIGH" : "low ", pct, volts, v);
      samples[i] = highs[i] = 0;
    }
    Serial.println();
  }
}
