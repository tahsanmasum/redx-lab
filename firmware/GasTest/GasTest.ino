/*
  RedX - GAS SENSOR TEST (MQ-2 + MQ-135 only)
  ------------------------------------------------------------------
  Board : ESP32 DevKit V1 (30-pin)      Serial Monitor: 115200 baud
  Wiring: MQ-2   AO -> 10k/10k divider -> GPIO 35
          MQ-135 AO -> 10k/10k divider -> GPIO 36 (VP)
          Both modules VCC -> 5V (VIN), GND -> GND
  NO hold time, NO alarm logic: every reading is printed 4x per second.
  "rise" = how far the sensor is above clean air.

  Serial commands (type + Enter):
    r  = re-learn clean air now (do this in clean air)
    p  = reset the peak values
  ------------------------------------------------------------------
*/
#include <Arduino.h>

const int   MQ2_PIN       = 35;
const int   MQ135_PIN     = 36;
const float DIVIDER_SCALE = 2.0f;    // 10k + 10k divider
const int   DETECT_MV     = 150;     // rise (sensor side) printed as GAS
const uint32_t WARMUP_MS  = 20000;   // quick test warm-up (full accuracy needs 2-3 min heating)
const uint32_t PRINT_MS   = 250;

struct Ch {
  const char* name; int pin;
  float base = 0; int now = 0, rise = 0, peak = 0, minV = 99999, maxV = 0;
};
Ch ch[2] = { {"MQ-2  ", MQ2_PIN}, {"MQ-135", MQ135_PIN} };
bool baseSet = false;
uint32_t bootMs, tPrint = 0, tLine = 0;

int readSensorMv(int pin) {                 // 16-sample average, converted to the sensor's own voltage
  uint32_t s = 0;
  for (int i = 0; i < 16; i++) s += analogReadMilliVolts(pin);
  return (int)((s / 16) * DIVIDER_SCALE);
}

void learnBase() {
  for (auto& c : ch) {
    uint32_t s = 0;
    for (int i = 0; i < 20; i++) { s += readSensorMv(c.pin); delay(10); }
    c.base = s / 20.0f; c.peak = 0; c.minV = 99999; c.maxV = 0;
  }
  baseSet = true;
  Serial.printf("\n>>> CLEAN AIR LEARNED   MQ-2 %.0f mV   MQ-135 %.0f mV\n", ch[0].base, ch[1].base);
  Serial.println(">>> Now bring gas (lighter, unlit) near MQ-2, solder smoke near MQ-135.\n");
}

const char* health(int mv) {
  int pin = mv / DIVIDER_SCALE;
  if (pin < 15)   return " !! NO SIGNAL: AO wire loose / divider bottom only / sensor unpowered";
  if (pin > 3100) return " !! SATURATED: divider missing or sensor at max";
  return "";
}

void setup() {
  Serial.begin(115200);
  delay(300);
  analogReadResolution(12);
  analogSetPinAttenuation(MQ2_PIN, ADC_11db);
  analogSetPinAttenuation(MQ135_PIN, ADC_11db);
  bootMs = millis();
  Serial.println("\n=== RedX GAS SENSOR TEST ===");
  Serial.printf("Heating sensors for %lu s, keep them in CLEAN air...\n", (unsigned long)(WARMUP_MS / 1000));
}

void loop() {
  uint32_t now = millis();

  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') learnBase();
    if (c == 'p' || c == 'P') { for (auto& x : ch) { x.peak = 0; x.minV = 99999; x.maxV = 0; } Serial.println(">>> peaks reset"); }
  }

  for (auto& c : ch) {
    c.now = readSensorMv(c.pin);
    c.minV = min(c.minV, c.now); c.maxV = max(c.maxV, c.now);
    if (baseSet) { c.rise = c.now - (int)c.base; c.peak = max(c.peak, c.rise); }
  }

  if (!baseSet) {
    if (now - tPrint >= 1000) {
      tPrint = now;
      Serial.printf("warm-up %2lus left   MQ-2 %4d mV   MQ-135 %4d mV%s%s\n",
        (unsigned long)((WARMUP_MS - min(WARMUP_MS, now - bootMs)) / 1000), ch[0].now, ch[1].now, health(ch[0].now), health(ch[1].now));
    }
    if (now - bootMs >= WARMUP_MS) learnBase();
    delay(20);
    return;
  }

  if (now - tPrint >= PRINT_MS) {
    tPrint = now;
    if (now - tLine >= 10000) {           // header every 10 s
      tLine = now;
      Serial.println("sensor  |  now mV | clean mV |  rise  |  peak  | status");
    }
    for (auto& c : ch) {
      const char* st = c.rise >= DETECT_MV ? "<<< GAS DETECTED"
                     : c.rise <= -300      ? "<<< DROPPED! wire is on DO, move it to AO"
                     : c.rise >= DETECT_MV / 2 ? "rising..." : "clean";
      Serial.printf("%s  |  %5d  |  %5.0f   | %+5d  | %+5d  | %s%s\n",
        c.name, c.now, c.base, c.rise, c.peak, st, health(c.now));
    }
  }
  delay(20);
}
