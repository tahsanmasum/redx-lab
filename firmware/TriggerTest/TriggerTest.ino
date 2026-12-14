/*
 * RedX / RoboGuard — sensor + trigger test
 * ESP32 DevKit V1 (30-pin). No Wi-Fi, no screen. Serial Monitor at 115200.
 *
 * What it does
 *   - Reads every sensor and prints a status block every second.
 *   - Learns a clean-air baseline after a warm-up, then watches for rises.
 *   - When a sensor crosses its threshold it prints a ">>> TRIGGER" line and
 *     drives the real outputs: buzzer, alarm LED and exhaust relay.
 *
 * Button (GPIO 15 to GND)
 *   short press during warm-up  -> skip warm-up, calibrate now (clean air only!)
 *   short press after warm-up   -> silence buzzer for 30 s
 *   hold 2 s                    -> re-calibrate baselines from current air
 *
 * How to trigger each sensor
 *   Flame   : lighter flame 10-20 cm in front of an IR eye
 *   MQ-2    : unlit lighter gas near the sensor for 2-3 s
 *   MQ-135  : breathe on it, or alcohol / sanitizer near it
 *   Dust    : a puff of smoke (blown-out match) into the hole
 *   DHT11   : warm it in your hand (temp) or breathe on it (humidity)
 *   PIR     : wave your hand
 *
 * Library: "DHT sensor library" (Adafruit) + "Adafruit Unified Sensor".
 * Keep this file inside a folder named "TriggerTest".
 */

#include <DHT.h>

// ---------------- pins ----------------
const int MQ135_PIN    = 36;   // VP, through divider
const int MQ2_PIN      = 35;   // through divider
const int DUST_VO_PIN  = 34;   // through divider
const int DUST_LED_PIN = 25;   // LOW = IR LED on
const int FLAME_PINS[5] = {16, 32, 33, 26, 27};   // D5 (left) -> D1 (right)
const char* FLAME_NAME[5] = {"D5", "D4", "D3", "D2", "D1"};
const int PIR_PIN      = 14;
const int DHT_PIN      = 13;
const int BTN_PIN      = 15;
const int BUZZER_PIN   = 22;
const int ALARM_LED    = 4;
const int RELAY_PIN    = 17;

// ---------------- settings ----------------
const float DIVIDER_SCALE    = 2.0f;   // 10k + 10k. Use 25.0f/15.0f for 10k + 15k
const int   BUZZER_ON        = HIGH;   // LOW for low-level-trigger buzzer modules
const bool  RELAY_ACTIVE_LOW = false;  // true for low-level-trigger relay modules
const int   FLAME_ACTIVE     = HIGH;
const unsigned long WARMUP_MS = 60000; // 60 s for testing (main firmware uses 3 min)

// thresholds: rise above clean-air baseline, sensor-side mV
const int   MQ135_TRIG_MV = 250;
const int   MQ2_TRIG_MV   = 300;
const int   DUST_TRIG_MV  = 300;
const float HEAT_TRIG_C   = 40.0f;
const float DRY_TRIG_RH   = 30.0f;

// ---------------- state ----------------
DHT dht(DHT_PIN, DHT11);
unsigned long bootMs, tFast = 0, tFlame = 0, tDht = 0, tPrint = 0;
bool calibrated = false;
float base135 = 0, base2 = 0, baseDust = 0;
int mv135 = 0, mv2 = 0, mvDust = 0, r135 = 0, r2 = 0, rDust = 0;
uint8_t flameCnt[5] = {0}; bool flame[5] = {false};
float tempC = NAN, hum = NAN; int dhtFails = 0;
bool motion = false; unsigned long lastMotion = 0;
unsigned long silenceUntil = 0;
bool btnPrev = HIGH; unsigned long btnDownAt = 0; bool longDone = false;

// trigger flags (current and previous, to print only changes)
enum { T_FLAME, T_GAS, T_AIR, T_SMOKE, T_HEAT, T_DRY, T_MOTION, T_N };
const char* T_NAME[T_N] = {"FLAME", "GAS (MQ-2)", "AIR / FUMES (MQ-135)", "SMOKE (dust)", "HIGH TEMP", "DRY AIR", "MOTION"};
bool trig[T_N] = {false}, trigPrev[T_N] = {false};

// ---------------- helpers ----------------
int readAvgMv(int pin, int n) { uint32_t s = 0; for (int i = 0; i < n; i++) s += analogReadMilliVolts(pin); return s / n; }

int readDustMv(int n) {
  uint32_t s = 0;
  for (int i = 0; i < n; i++) {
    digitalWrite(DUST_LED_PIN, LOW); delayMicroseconds(280);
    s += analogReadMilliVolts(DUST_VO_PIN);
    delayMicroseconds(40); digitalWrite(DUST_LED_PIN, HIGH); delayMicroseconds(9680);
  }
  return s / n;
}

void setRelay(bool on) { digitalWrite(RELAY_PIN, (on != RELAY_ACTIVE_LOW) ? HIGH : LOW); }

void calibrate() {
  base135  = readAvgMv(MQ135_PIN, 64) * DIVIDER_SCALE;
  base2    = readAvgMv(MQ2_PIN, 64) * DIVIDER_SCALE;
  baseDust = readDustMv(40) * DIVIDER_SCALE;
  calibrated = true;
  Serial.printf("\n*** CALIBRATED  baseline  MQ-135 %.0f mV  |  MQ-2 %.0f mV  |  dust %.0f mV\n\n", base135, base2, baseDust);
}

// ---------------- setup ----------------
void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(RELAY_PIN, OUTPUT); setRelay(false);
  pinMode(BUZZER_PIN, OUTPUT); digitalWrite(BUZZER_PIN, !BUZZER_ON);
  pinMode(ALARM_LED, OUTPUT); digitalWrite(ALARM_LED, LOW);
  pinMode(DUST_LED_PIN, OUTPUT); digitalWrite(DUST_LED_PIN, HIGH);
  pinMode(PIR_PIN, INPUT);
  pinMode(BTN_PIN, INPUT_PULLUP);
  for (int i = 0; i < 5; i++) pinMode(FLAME_PINS[i], INPUT);
  analogReadResolution(12);
  dht.begin();
  bootMs = millis();

  // short beep + blink so you know the outputs are alive
  digitalWrite(BUZZER_PIN, BUZZER_ON); digitalWrite(ALARM_LED, HIGH); delay(120);
  digitalWrite(BUZZER_PIN, !BUZZER_ON); digitalWrite(ALARM_LED, LOW);

  Serial.println("\n==========================================================");
  Serial.println(" RedX trigger test");
  Serial.printf (" Warm-up %lu s, then baselines are learned. Keep the air clean.\n", WARMUP_MS / 1000);
  Serial.println(" Button: short = skip warm-up / silence 30 s, hold 2 s = re-calibrate");
  Serial.println("==========================================================");
}

// ---------------- loop ----------------
void loop() {
  unsigned long now = millis();
  bool warm = calibrated;

  // button
  bool b = digitalRead(BTN_PIN);
  if (btnPrev == HIGH && b == LOW) { btnDownAt = now; longDone = false; }
  if (b == LOW && !longDone && now - btnDownAt > 2000) {
    longDone = true;
    Serial.println("\n*** Button held: re-calibrating from current air...");
    calibrate();
  }
  if (btnPrev == LOW && b == HIGH && !longDone && now - btnDownAt > 30) {
    if (!calibrated) { Serial.println("\n*** Warm-up skipped by button"); calibrate(); }
    else { silenceUntil = now + 30000; Serial.println("\n*** Buzzer silenced for 30 s"); }
  }
  btnPrev = b;

  if (!calibrated && now - bootMs >= WARMUP_MS) calibrate();

  // flame: every 50 ms, must be seen 3 reads in a row
  if (now - tFlame >= 50) {
    tFlame = now;
    for (int i = 0; i < 5; i++) {
      bool raw = digitalRead(FLAME_PINS[i]) == FLAME_ACTIVE;
      if (raw && flameCnt[i] < 3) flameCnt[i]++;
      if (!raw && flameCnt[i] > 0) flameCnt[i]--;
      if (flameCnt[i] >= 3) flame[i] = true; else if (flameCnt[i] == 0) flame[i] = false;
    }
  }

  // analog + PIR: every 500 ms
  if (now - tFast >= 500) {
    tFast = now;
    mv135  = readAvgMv(MQ135_PIN, 16) * DIVIDER_SCALE;
    mv2    = readAvgMv(MQ2_PIN, 16) * DIVIDER_SCALE;
    mvDust = readDustMv(5) * DIVIDER_SCALE;
    r135  = warm ? max(0, (int)(mv135 - base135)) : 0;
    r2    = warm ? max(0, (int)(mv2 - base2)) : 0;
    rDust = warm ? max(0, (int)(mvDust - baseDust)) : 0;
    motion = (now - bootMs > 30000) && digitalRead(PIR_PIN) == HIGH;
    if (motion) lastMotion = now;
  }

  // DHT: every 2 s
  if (now - tDht >= 2000) {
    tDht = now;
    float t = dht.readTemperature(), h = dht.readHumidity();
    if (isnan(t) || isnan(h)) dhtFails++; else { tempC = t; hum = h; dhtFails = 0; }
  }

  // ---- triggers ----
  bool anyFlame = false; int zone = -1;
  for (int i = 0; i < 5; i++) if (flame[i]) { anyFlame = true; if (zone < 0) zone = i; }
  trig[T_FLAME]  = anyFlame;
  trig[T_GAS]    = warm && r2 >= MQ2_TRIG_MV;
  trig[T_AIR]    = warm && r135 >= MQ135_TRIG_MV;
  trig[T_SMOKE]  = warm && rDust >= DUST_TRIG_MV;
  trig[T_HEAT]   = !isnan(tempC) && tempC >= HEAT_TRIG_C;
  trig[T_DRY]    = !isnan(hum) && hum < DRY_TRIG_RH;
  trig[T_MOTION] = motion;

  for (int i = 0; i < T_N; i++) {
    if (trig[i] != trigPrev[i]) {
      trigPrev[i] = trig[i];
      if (trig[i]) {
        Serial.printf(">>> %6.1fs  TRIGGER  %s", (now - bootMs) / 1000.0, T_NAME[i]);
        if (i == T_FLAME) Serial.printf("  at zone %s", FLAME_NAME[zone]);
        if (i == T_GAS)   Serial.printf("  +%d mV", r2);
        if (i == T_AIR)   Serial.printf("  +%d mV", r135);
        if (i == T_SMOKE) Serial.printf("  +%d mV", rDust);
        if (i == T_HEAT)  Serial.printf("  %.1f C", tempC);
        if (i == T_DRY)   Serial.printf("  %.0f %%RH", hum);
        Serial.println();
      } else {
        Serial.printf("<<< %6.1fs  cleared  %s\n", (now - bootMs) / 1000.0, T_NAME[i]);
      }
    }
  }

  // ---- levels and outputs ----
  bool alarm = trig[T_FLAME] || trig[T_GAS] || (trig[T_SMOKE] && trig[T_AIR]);
  bool warning = !alarm && (trig[T_SMOKE] || trig[T_AIR] || trig[T_HEAT]);
  bool vent = trig[T_GAS] || trig[T_SMOKE] || trig[T_AIR];
  bool silenced = silenceUntil && now < silenceUntil;

  bool buzz = false;
  if (!silenced) {
    if (alarm) buzz = (now / 250) % 2 == 0;           // siren
    else if (warning) buzz = (now % 3000) < 120;      // chirp
  }
  digitalWrite(BUZZER_PIN, buzz ? BUZZER_ON : !BUZZER_ON);
  digitalWrite(ALARM_LED, alarm ? ((now / 200) % 2 == 0) : warning ? ((now / 1000) % 2 == 0) : LOW);
  setRelay(vent);

  // ---- status every second ----
  if (now - tPrint >= 1000) {
    tPrint = now;
    unsigned long up = (now - bootMs) / 1000;
    const char* lvl = alarm ? "ALARM" : warning ? "WARNING" : !calibrated ? "WARMING UP" : "NORMAL";
    Serial.printf("\n---- %lus  LEVEL: %s%s ----\n", up, lvl, silenced ? "  (buzzer silenced)" : "");
    if (!calibrated) Serial.printf("warm-up    : %lus left (press button to skip)\n", (WARMUP_MS - (now - bootMs)) / 1000);
    if (dhtFails >= 3 || isnan(tempC)) Serial.println("DHT11      : NO READING");
    else Serial.printf("DHT11      : %.1f C %s   %.0f %%RH %s\n", tempC, trig[T_HEAT] ? "[HOT]" : "", hum, trig[T_DRY] ? "[DRY]" : "");
    Serial.printf("MQ-135 air : %4d mV  rise +%-4d %s\n", mv135, r135, trig[T_AIR] ? "[TRIGGERED]" : "");
    Serial.printf("MQ-2 gas   : %4d mV  rise +%-4d %s\n", mv2, r2, trig[T_GAS] ? "[TRIGGERED]" : "");
    Serial.printf("Dust/smoke : %4d mV  rise +%-4d %s\n", mvDust, rDust, trig[T_SMOKE] ? "[TRIGGERED]" : "");
    Serial.print ("Flame      : ");
    for (int i = 0; i < 5; i++) Serial.printf("%s=%s ", FLAME_NAME[i], flame[i] ? "FIRE" : "-");
    Serial.println(trig[T_FLAME] ? "[TRIGGERED]" : "");
    if (up < 30) Serial.println("PIR        : warming up");
    else Serial.printf("PIR        : %s\n", motion ? "MOTION [TRIGGERED]" : lastMotion ? "no motion" : "no motion yet");
    Serial.printf("Outputs    : buzzer %s | LED %s | relay %s\n",
                  silenced ? "muted" : alarm ? "SIREN" : warning ? "chirp" : "off",
                  alarm ? "fast" : warning ? "slow" : "off", vent ? "ON" : "off");
  }
}
