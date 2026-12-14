/*
 * RedX / RoboGuard — sensor test sketch
 * ESP32 DevKit V1 (30-pin). No Wi-Fi, no screen: every reading goes to the
 * Serial Monitor at 115200 baud, once per second.
 *
 * Press the silence button (GPIO 15) to test the outputs:
 * buzzer 0.5 s, alarm LED blink, relay click on/off.
 *
 * Library: "DHT sensor library" (Adafruit) + "Adafruit Unified Sensor".
 * Keep this file inside a folder named "SensorTest".
 */

#include <DHT.h>

// ---------------- pins (same as the main firmware) ----------------
const int MQ135_PIN    = 36;   // VP, through divider
const int MQ2_PIN      = 35;   // through divider
const int DUST_VO_PIN  = 34;   // through divider
const int DUST_LED_PIN = 25;   // LOW = IR LED on
const int FLAME_PINS[5] = {16, 32, 33, 26, 27};   // D5 (left) -> D1 (right)
const char* FLAME_NAME[5] = {"D5", "D4", "D3", "D2", "D1"};
const int PIR_PIN      = 14;
const int DHT_PIN      = 13;
const int SILENCE_BTN  = 15;   // button to GND
const int BUZZER_PIN   = 22;
const int ALARM_LED    = 4;
const int RELAY_PIN    = 17;

// ---------------- settings ----------------
const float DIVIDER_SCALE = 2.0f;      // 10k + 10k divider. Use 25.0f/15.0f for 10k + 15k
const int   BUZZER_ON     = HIGH;      // LOW for "low-level trigger" buzzer modules
const bool  RELAY_ACTIVE_LOW = false;  // true for "low-level trigger" relay modules
const int   FLAME_ACTIVE  = HIGH;      // your flame board is active-HIGH

DHT dht(DHT_PIN, DHT11);
unsigned long bootMs, lastPrint = 0, lastDht = 0, lastMotionMs = 0;
float tempC = NAN, hum = NAN;
int dhtFails = 0;
bool lastBtn = HIGH;

int readAvgMv(int pin, int n) {
  uint32_t s = 0;
  for (int i = 0; i < n; i++) s += analogReadMilliVolts(pin);
  return s / n;
}

int readDustMv(int n) {
  uint32_t s = 0;
  for (int i = 0; i < n; i++) {
    digitalWrite(DUST_LED_PIN, LOW);
    delayMicroseconds(280);
    s += analogReadMilliVolts(DUST_VO_PIN);
    delayMicroseconds(40);
    digitalWrite(DUST_LED_PIN, HIGH);
    delayMicroseconds(9680);
  }
  return s / n;
}

const char* analogCheck(int pinMv) {
  if (pinMv < 15) return "NO SIGNAL - check wire / 5V power";
  if (pinMv > 3100) return "SATURATED - divider missing?";
  return "ok";
}

void setRelay(bool on) { digitalWrite(RELAY_PIN, (on != RELAY_ACTIVE_LOW) ? HIGH : LOW); }

void outputTest() {
  Serial.println("\n>>> OUTPUT TEST: buzzer, LED, relay");
  digitalWrite(BUZZER_PIN, BUZZER_ON);
  delay(500);
  digitalWrite(BUZZER_PIN, !BUZZER_ON);
  for (int i = 0; i < 6; i++) { digitalWrite(ALARM_LED, i % 2 == 0); delay(150); }
  digitalWrite(ALARM_LED, LOW);
  setRelay(true);  Serial.println(">>> relay ON (should click)");  delay(1000);
  setRelay(false); Serial.println(">>> relay OFF (should click)");
  Serial.println(">>> output test done\n");
}

void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(RELAY_PIN, OUTPUT); setRelay(false);
  pinMode(BUZZER_PIN, OUTPUT); digitalWrite(BUZZER_PIN, !BUZZER_ON);
  pinMode(ALARM_LED, OUTPUT); digitalWrite(ALARM_LED, LOW);
  pinMode(DUST_LED_PIN, OUTPUT); digitalWrite(DUST_LED_PIN, HIGH);
  pinMode(PIR_PIN, INPUT);
  pinMode(SILENCE_BTN, INPUT_PULLUP);
  for (int i = 0; i < 5; i++) pinMode(FLAME_PINS[i], INPUT);
  analogReadResolution(12);
  dht.begin();
  bootMs = millis();

  Serial.println();
  Serial.println("==================================================");
  Serial.println(" RedX sensor test  ·  readings every 1 s");
  Serial.println(" MQ sensors need ~3 min warm-up, PIR ~30 s");
  Serial.println(" Press the silence button to test buzzer/LED/relay");
  Serial.println("==================================================");
}

void loop() {
  unsigned long now = millis();

  // button -> output test
  bool b = digitalRead(SILENCE_BTN);
  if (lastBtn == HIGH && b == LOW) { delay(30); if (digitalRead(SILENCE_BTN) == LOW) outputTest(); }
  lastBtn = b;

  // motion is short, so check it often
  if (digitalRead(PIR_PIN) == HIGH) lastMotionMs = now;

  if (now - lastDht >= 2000) {
    lastDht = now;
    float t = dht.readTemperature(), h = dht.readHumidity();
    if (isnan(t) || isnan(h)) dhtFails++;
    else { tempC = t; hum = h; dhtFails = 0; }
  }

  if (now - lastPrint < 1000) return;
  lastPrint = now;
  unsigned long up = (now - bootMs) / 1000;

  int p135 = readAvgMv(MQ135_PIN, 16);
  int p2   = readAvgMv(MQ2_PIN, 16);
  int pDu  = readDustMv(10);

  Serial.printf("\n---- t = %lus %s----------------------------\n", up, up < 180 ? "(MQ warming up) " : "");

  if (dhtFails >= 3 || isnan(tempC)) Serial.println("DHT11      : NO READING - check DATA on GPIO 13 / 3V3");
  else Serial.printf("DHT11      : %.1f C   %.0f %%RH\n", tempC, hum);

  Serial.printf("MQ-135 air : pin %4d mV  -> sensor %4d mV   %s\n", p135, (int)(p135 * DIVIDER_SCALE), analogCheck(p135));
  Serial.printf("MQ-2 gas   : pin %4d mV  -> sensor %4d mV   %s\n", p2, (int)(p2 * DIVIDER_SCALE), analogCheck(p2));
  Serial.printf("Dust Vo    : pin %4d mV  -> sensor %4d mV   %s\n", pDu, (int)(pDu * DIVIDER_SCALE), analogCheck(pDu));

  Serial.print("Flame      : ");
  bool any = false;
  for (int i = 0; i < 5; i++) {
    bool f = digitalRead(FLAME_PINS[i]) == FLAME_ACTIVE;
    any |= f;
    Serial.printf("%s=%s  ", FLAME_NAME[i], f ? "FIRE" : "-");
  }
  Serial.println(any ? "  <<< FLAME SEEN" : "");

  if (up < 30) Serial.println("PIR        : warming up...");
  else if (digitalRead(PIR_PIN) == HIGH) Serial.println("PIR        : MOTION NOW");
  else if (lastMotionMs) Serial.printf("PIR        : no motion (last %lus ago)\n", (now - lastMotionMs) / 1000);
  else Serial.println("PIR        : no motion yet");

  Serial.printf("Button     : %s\n", digitalRead(SILENCE_BTN) == LOW ? "PRESSED" : "released");
}
