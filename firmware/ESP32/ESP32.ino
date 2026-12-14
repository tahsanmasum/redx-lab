/*
 * ============================================================================
 *  RedX (RoboGuard Sentinel) — Robotics Lab Safety System
 *  ESP32 DevKit V1 (30-pin) firmware  ·  v2.0.0
 *
 *  What it watches for (the lab's own working rules):
 *   FLAME   5-eye array. A short flicker is ignored. Flame held 3 s → FIRE
 *           alarm + siren. 3 or more eyes at once → FIRE - EVACUATE.
 *   GAS     MQ-2: flammable gas leak → ALARM + siren. The fan relay is NOT
 *           switched during a gas leak (a relay spark could ignite it).
 *   FUMES   MQ-135: soldering fumes → ALARM + beeping + exhaust fan.
 *   DUST    Optical sensor: CNC dust / 3D-printer fumes → WARNING
 *           "turn on fans" + exhaust fan.
 *   PEOPLE  PIR, made deliberately insensitive: ignored for the first
 *           minute, and only counts motion that lasts. Real presence →
 *           NOTICE "take a look". Motion most of the last 2 min → crowded.
 *   HUMID   DHT11: humidity above normal room level → WARNING to protect
 *           filament; lower humidity + a crowded lab → WARNING too.
 * ============================================================================
 *  One sketch, two cores:
 *    Core 1 (Arduino loop) : sensors → rule engine → alarm latch → buzzer,
 *                            alarm LED, relay (exhaust fan) → TFT dashboard
 *    Core 0 (commsTask)    : Wi-Fi + hotspot setup portal → MQTT (HiveMQ
 *                            public broker) → encrypted telemetry/events/
 *                            commands with the web dashboard
 *
 *  The safety side never waits for the network: if Wi-Fi or MQTT is down,
 *  the siren, LED, relay and screen keep working.
 *
 *  Everything published to the public broker is AES-256-GCM encrypted.
 *  The key is SHA-256("RGS1|" + DEVICE_ID + "|" + DEVICE_KEY), so only a
 *  dashboard that signed in with the same device key can read or command it.
 *  Your IDs and keys live in secrets.h (copy secrets.example.h), never in git.
 *
 *  Board   : "ESP32 Dev Module" — Arduino-ESP32 core 2.0.14+ or 3.x
 *  Libs    : TFT_eSPI 2.5.43+ (configure User_Setup.h, see README)
 *            DHT sensor library (Adafruit) + Adafruit Unified Sensor
 *            PubSubClient (Nick O'Leary)
 *            ArduinoJson 7.x
 *  Folder  : keep this file inside a folder named "ESP32" (Arduino rule).
 * ============================================================================
 */

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <DHT.h>
#include <time.h>
#include <vector>
#include "mbedtls/gcm.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"
#if __has_include("esp_random.h")
#include "esp_random.h"
#endif
#include "esp_system.h"

// ============================================================================
//  CONFIG — your private values come from secrets.h (not committed to git)
// ============================================================================
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#warning "secrets.h not found - using secrets.example.h. Copy it to secrets.h and set your own keys."
#endif
#define FW_VERSION "2.3.0"
static const char* DEVICE_ID      = RGS_DEVICE_ID;         // = Dashboard > Settings > Device ID
static const char* DEVICE_KEY     = RGS_DEVICE_KEY;        // typed on the dashboard sign-in, never sent anywhere
static const char* MQTT_HOST      = "broker.hivemq.com";   // HiveMQ public broker, no username/password
static const uint16_t MQTT_PORT   = 1883;
static const char* AP_SSID        = "Robotics Lab Safety System";
static const char* AP_PASS        = RGS_AP_PASS;
static const char* HOSTNAME       = "roboguard-sentinel";

// ============================================================================
//  PINS — matches the RoboGuard wiring map (relay added on GPIO 17)
// ============================================================================
static const int MQ135_PIN     = 36;   // VP, via 10k/15k divider
static const int MQ2_PIN       = 35;   // via 10k/15k divider
static const int DUST_VO_PIN   = 34;   // via 10k/15k divider
static const int DUST_LED_PIN  = 25;   // LOW = IR LED on
static const int FLAME_PINS[5] = {16, 32, 33, 26, 27};   // D5 (left) → D1 (right)
static const int FLAME_ACTIVE  = HIGH;
static const char* ZONE_NAME[5] = {"D5", "D4", "D3", "D2", "D1"};
static const int PIR_PIN       = 14;
static const int DHT_PIN       = 13;
static const int SILENCE_BTN   = 15;   // INPUT_PULLUP, pressed = LOW
static const int BUZZER_PIN    = 22;
static const int BUZZER_ON     = HIGH; // set LOW for "low-level trigger" buzzer modules
static const int ALARM_LED     = 4;
static const int HEARTBEAT_LED = 2;    // onboard LED
static const int RELAY_PIN     = 17;   // exhaust-fan relay (3.3 V-trigger module)
static const bool RELAY_ACTIVE_LOW = false;   // true for "low-level trigger" relay boards
static const float DIVIDER_SCALE = 2.0f;   // 10k + 10k divider. Use 25.0f / 15.0f for 10k top + 15k bottom

// ============================================================================
//  RULES — gas/fume/dust values are sensor-side mV above the clean-air baseline
//  learned after warm-up. Tune these to your lab after watching the dashboard.
// ============================================================================
static const uint32_t WARMUP_MS        = 60000;   // MQ heaters warm-up before learning clean air (raise to 180000 for best accuracy)
// flame
static const uint32_t FLAME_CONFIRM_MS = 3000;    // continuous flame before FIRE (raise to 5000 if needed)
static const int      FLAME_EVAC_ZONES = 3;       // this many eyes at the same time → EVACUATE
static const uint32_t FLAME_EVAC_MS    = 1000;    // ...held for 1 s
// flammable gas (MQ-2)
static const int      GAS_ALARM_MV     = 150;    // MQ-2 rise above clean air (sensor-side mV) - tune with GasTest.ino
static const uint32_t GAS_HOLD_MS      = 1500;    // gas must stay high this long (a lighter puff is enough)
static const bool     FAN_ON_GAS       = false;   // keep false: never switch electrics inside a gas leak
// soldering fumes (MQ-135)
static const int      FUME_ALARM_MV    = 150;    // MQ-135 rise above clean air (sensor-side mV) - tune with GasTest.ino
static const uint32_t FUME_HOLD_MS     = 3000;
// dust / 3D-printer fumes (GP2Y1010)
static const int      DUST_WARN_MV     = 300;
static const int      DUST_HEAVY_MV    = 800;
static const uint32_t DUST_HOLD_MS     = 8000;
static const uint32_t SERIAL_STATUS_MS = 2000;    // print every reading to the Serial Monitor this often (0 = off)
// humidity + people
static const float    HUMID_WARN_RH    = 70.0f;   // above normal room humidity → protect filament
static const float    HUMID_CROWD_RH   = 60.0f;   // humid enough to matter when the lab is crowded
static const uint32_t HUMID_HOLD_MS    = 60000;   // humidity must stay high for 1 min
static const float    HEAT_WARN_C      = 40.0f;
// PIR (deliberately insensitive)
static const uint32_t PIR_IGNORE_MS    = 60000;   // ignore the PIR for the first minute after power-on
static const int      MOTION_CONFIRM_S = 12;      // seconds of motion within the last 60 s = real presence
static const int      CROWD_PCT        = 60;      // motion during >= 60 % of the last 2 min = crowded
static const uint32_t OCCUPIED_MS      = 600000;  // "someone was here" for 10 min after real presence
// general
static const uint32_t LATCH_CLEAR_MS   = 30000;
static const uint32_t SILENCE_MS       = 300000;
static const uint32_t RELAY_HOLD_MS    = 60000;   // fan keeps running 1 min after the air clears
static const int ADC_FAULT_LOW_MV      = 15;      // pin-side: wire off / sensor dead
static const int ADC_FAULT_HIGH_MV     = 3100;    // pin-side: saturated / divider missing
static const int DHT_FAIL_LIMIT        = 5;

// ============================================================================
//  TYPES & SHARED STATE
// ============================================================================
enum Level : uint8_t { LV_NORMAL = 0, LV_NOTICE, LV_FAULT, LV_WARNING, LV_ALARM };
static const char* LEVEL_NAME[] = {"NORMAL", "NOTICE", "FAULT", "WARNING", "ALARM"};
enum RelayMode : uint8_t { RM_AUTO = 0, RM_ON, RM_OFF };
static const char* RELAY_MODE_NAME[] = {"AUTO", "ON", "OFF"};
enum NetState : uint8_t { NET_BOOT = 0, NET_CONNECTING, NET_ONLINE, NET_PORTAL };

struct State {
  float tempC = NAN, hum = NAN;
  bool dhtOk = false;
  int mq135 = 0, mq2 = 0, dust = 0;      // sensor-side mV
  int r135 = 0, r2 = 0, rDust = 0;       // rise above baseline
  bool flame[5] = {false, false, false, false, false};
  bool motion = false, occupied = true;
  uint32_t lastMotionAgoS = 0;
  bool warm = false;
  uint32_t warmLeftS = 0;
  Level level = LV_FAULT;
  char reason[40] = "WARMING UP";
  int8_t zone = -1;
  bool latched = false, acked = false;
  uint32_t silenceLeftS = 0;
  bool relayOn = false;
  RelayMode relayMode = RM_AUTO;
  uint32_t uptimeS = 0;
  // v2
  bool present = false, crowded = false, evac = false;
  uint8_t crowdPct = 0, zones = 0;
  uint16_t act = 0;                    // bit mask of active conditions (see ACT_NAME)
};

struct NetInfo {
  NetState st = NET_BOOT;
  bool mqttOk = false;
  int mqttRc = 0;                      // last PubSubClient state code
  char ssid[33] = "";
  char ip[16] = "";
};

// saved Wi-Fi settings (defined up here so Arduino's auto-prototypes can see it)
struct WifiCfg {
  String ssid, pass;
  bool st = false;
  String ip, gw, mask, dns;
};

enum : uint8_t { SC_ACK = 1, SC_SILENCE, SC_RELAY, SC_TEST, SC_RECAL };
struct SenseCmd { uint8_t type; uint8_t arg; };
struct EventMsg { uint8_t level; char reason[40]; int8_t zone; uint32_t upS; };

static State   g_state;
static NetInfo g_net;
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t q_cmd;
static QueueHandle_t q_evt;
static uint8_t aesKey[32];

// ============================================================================
//  CORE 1 — SENSING, RULES, OUTPUTS, SCREEN
// ============================================================================
static TFT_eSPI tft = TFT_eSPI();
static DHT dht(DHT_PIN, DHT11);

static State S;                         // core-1 working copy
static uint32_t bootMs = 0;
static uint32_t tFlame = 0, tFast = 0, tDht = 0, tUi = 0;

// baselines (sensor-side mV)
static float base135 = 0, base2 = 0, baseDust = 0;
static bool baselineSet = false;
static int pk135 = 0, pk2 = 0;          // highest rise since the last Serial print
static bool drop135 = false, drop2 = false;  // reading fell far below clean air (wire on DO?)
static bool fault135 = false, fault2 = false, faultDust = false;
static bool sat135 = false, sat2 = false, satDust = false;

// flame debounce + timers
static uint16_t flameHist[5] = {0, 0, 0, 0, 0};   // last 10 reads (500 ms), 1 = pin HIGH
static bool flameRaw[5] = {false, false, false, false, false};
static uint32_t flameSince = 0, evacSince = 0;
static uint8_t flameZones = 0;

// DHT + heat rate
static int dhtFails = 0;
static float tHist[11];
static uint8_t tHistCount = 0;
static uint32_t tHistLast = 0;

// PIR: 2-minute ring of 0.5 s samples
static uint8_t pirRing[240];
static uint16_t pirIdx = 0, pirSum60 = 0, pirSum120 = 0;
static uint32_t lastMotionMs = 0, lastPresentMs = 0;

// active-condition names, sent to the dashboard as "act"
enum : uint8_t { A_EVAC, A_FIRE, A_GAS, A_FUMES, A_DUST, A_HUMID_CROWD, A_HUMID, A_HEAT, A_FLICKER, A_PRESENT, A_CROWDED, A_N };
static const char* ACT_NAME[A_N] = {"evacuate", "fire", "gas", "fumes", "dust", "humid_crowd", "humid", "heat", "flicker", "present", "crowded"};

// sustained-condition timers
struct Sustain { uint32_t since = 0; };
static Sustain sGas, sFumes, sDust, sHumid, sHumidCrowd;

// alarm latch / silence
static Level activeLevel = LV_FAULT;
static char activeReason[40] = "WARMING UP";
static int8_t activeZone = -1;
static bool latched = false, acked = false;
static char latchReason[40] = "";
static int8_t latchZone = -1;
static uint32_t clearSince = 0;
static uint32_t silenceUntil = 0;
static Level silencedLevel = LV_NORMAL;
static char silencedReason[40] = "";
static Level lastEvtLevel = LV_NORMAL;
static char lastEvtReason[40] = "";

// relay / buzzer test
static RelayMode relayMode = RM_AUTO;
static uint32_t lastVentNeed = 0;
static uint32_t testUntil = 0;

// button
static bool btnRaw = false, btnStable = false;
static uint32_t btnChangeMs = 0;

static inline bool timeReached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

static bool held(bool cond, Sustain& s, uint32_t ms, uint32_t now) {
  if (!cond) { s.since = 0; return false; }
  if (!s.since) s.since = now ? now : 1;
  return now - s.since >= ms;
}

static void copyStr(char* dst, const char* src, size_t n) {
  strncpy(dst, src, n - 1);
  dst[n - 1] = '\0';
}

// ---------------------------------------------------------------- analog ---
static int readPinAvgMv(int pin, int n) {
  uint32_t s = 0;
  for (int i = 0; i < n; i++) s += analogReadMilliVolts(pin);
  return (int)(s / n);
}

static int readDustPinMv(int n) {
  uint32_t s = 0;
  for (int i = 0; i < n; i++) {
    digitalWrite(DUST_LED_PIN, LOW);
    delayMicroseconds(280);
    uint32_t v = analogReadMilliVolts(DUST_VO_PIN);
    delayMicroseconds(40);
    digitalWrite(DUST_LED_PIN, HIGH);
    delayMicroseconds(9680);
    s += v;
  }
  return (int)(s / n);
}

static void captureBaselines() {
  base135  = readPinAvgMv(MQ135_PIN, 40) * DIVIDER_SCALE;
  base2    = readPinAvgMv(MQ2_PIN, 40) * DIVIDER_SCALE;
  baseDust = readDustPinMv(30) * DIVIDER_SCALE;
  baselineSet = true;
  sGas.since = sFumes.since = sDust.since = 0;
  Serial.printf("[sense] baselines  MQ135 %.0f mV  MQ2 %.0f mV  dust %.0f mV\n", base135, base2, baseDust);
}

static void trackBaseline(float& base, int val) {
  // follows cleaner air fast, dirtier air very slowly (≈1 h), so leaks are not absorbed
  if (val < base) base += (val - base) * 0.02f;
  else            base += (val - base) / 7200.0f;
}

static void readAnalog(uint32_t now) {
  int p135 = readPinAvgMv(MQ135_PIN, 8);
  int p2   = readPinAvgMv(MQ2_PIN, 8);
  int pd   = readDustPinMv(5);

  fault135 = p135 < ADC_FAULT_LOW_MV;  sat135 = p135 > ADC_FAULT_HIGH_MV;
  fault2   = p2   < ADC_FAULT_LOW_MV;  sat2   = p2   > ADC_FAULT_HIGH_MV;
  faultDust = pd  < ADC_FAULT_LOW_MV;  satDust = pd  > ADC_FAULT_HIGH_MV;

  S.mq135 = (int)(p135 * DIVIDER_SCALE);
  S.mq2   = (int)(p2 * DIVIDER_SCALE);
  S.dust  = (int)(pd * DIVIDER_SCALE);

  S.warm = now - bootMs >= WARMUP_MS;
  S.warmLeftS = S.warm ? 0 : (WARMUP_MS - (now - bootMs)) / 1000;

  if (S.warm && !baselineSet) captureBaselines();

  if (baselineSet) {
    if (activeLevel <= LV_FAULT) {
      trackBaseline(base135, S.mq135);
      trackBaseline(base2, S.mq2);
      trackBaseline(baseDust, S.dust);
    }
    S.r135  = max(0, (int)(S.mq135 - base135));
    S.r2    = max(0, (int)(S.mq2 - base2));
    pk135 = max(pk135, S.r135); pk2 = max(pk2, S.r2);
    drop135 = S.mq135 < base135 - 300; drop2 = S.mq2 < base2 - 300;
    S.rDust = max(0, (int)(S.dust - baseDust));
  } else {
    S.r135 = S.r2 = S.rDust = 0;
  }
}

// ----------------------------------------------------------------- flame ---
static void pollFlame(uint32_t now) {
  uint8_t n = 0;
  for (int i = 0; i < 5; i++) {
    bool raw = digitalRead(FLAME_PINS[i]) == FLAME_ACTIVE;
    flameRaw[i] = raw;
    // a real flame flickers, so the eye toggles HIGH/LOW: count HIGH reads in the last 500 ms
    flameHist[i] = (uint16_t)(((flameHist[i] << 1) | (raw ? 1 : 0)) & 0x3FF);
    int hits = __builtin_popcount(flameHist[i]);
    if (hits >= 3) S.flame[i] = true;                     // HIGH at least 150 ms of the last 500 ms
    else if (hits == 0) S.flame[i] = false;               // fully dark for 500 ms
    if (S.flame[i]) n++;
  }
  flameZones = n;
  if (n) { if (!flameSince) flameSince = now ? now : 1; } else flameSince = 0;
  if (n >= FLAME_EVAC_ZONES) { if (!evacSince) evacSince = now ? now : 1; } else evacSince = 0;
}

static void flameWireCheck() {
  // a pin that follows the ESP32's own pull-up AND pull-down is not driven by the sensor
  for (int i = 0; i < 5; i++) {
    pinMode(FLAME_PINS[i], INPUT_PULLUP);   delay(3); int up = digitalRead(FLAME_PINS[i]);
    pinMode(FLAME_PINS[i], INPUT_PULLDOWN); delay(3); int dn = digitalRead(FLAME_PINS[i]);
    pinMode(FLAME_PINS[i], INPUT);
    if (up == HIGH && dn == LOW)
      Serial.printf("[flame] %s (GPIO %d) NOT CONNECTED - loose wire, A row, or wrong pin\n", ZONE_NAME[i], FLAME_PINS[i]);
    else
      Serial.printf("[flame] %s (GPIO %d) wire OK\n", ZONE_NAME[i], FLAME_PINS[i]);
  }
}

// ------------------------------------------------------------ DHT + PIR ---
static void readDht(uint32_t now) {
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (isnan(t) || isnan(h)) {
    if (dhtFails < 1000) dhtFails++;
    if (dhtFails >= DHT_FAIL_LIMIT) S.dhtOk = false;
    return;
  }
  dhtFails = 0;
  S.dhtOk = true;
  S.tempC = t;
  S.hum = h;
  if (!tHistLast || now - tHistLast >= 30000) {   // one sample per 30 s, 5-min window
    tHistLast = now;
    if (tHistCount < 11) tHist[tHistCount++] = t;
    else { for (int i = 0; i < 10; i++) tHist[i] = tHist[i + 1]; tHist[10] = t; }
  }
}

static float tempRise5min() {
  if (tHistCount < 11) return 0;
  return tHist[10] - tHist[0];
}

static void readPir(uint32_t now) {   // called every 500 ms
  bool m = digitalRead(PIR_PIN) == HIGH;
  if (now - bootMs < PIR_IGNORE_MS) m = false;
  uint8_t v = m ? 1 : 0;
  pirSum60  += v - pirRing[(pirIdx + 120) % 240];   // sample leaving the 60 s window
  pirSum120 += v - pirRing[pirIdx];                 // sample leaving the 120 s window
  pirRing[pirIdx] = v;
  pirIdx = (pirIdx + 1) % 240;
  S.motion = m;
  if (m) lastMotionMs = now;
  S.present = pirSum60 >= MOTION_CONFIRM_S * 2;     // only sustained motion counts
  if (S.present) lastPresentMs = now;
  S.crowdPct = (uint8_t)(pirSum120 * 100 / 240);
  S.crowded = S.crowdPct >= CROWD_PCT;
  S.occupied = lastPresentMs && now - lastPresentMs < OCCUPIED_MS;
  S.lastMotionAgoS = lastMotionMs ? (now - lastMotionMs) / 1000 : (now - bootMs) / 1000;
}

// ------------------------------------------------------------ rule engine ---
static void emitEventIfChanged(Level lv, const char* rs, int8_t z, uint32_t now) {
  if (lv == lastEvtLevel && strcmp(rs, lastEvtReason) == 0) return;
  lastEvtLevel = lv;
  copyStr(lastEvtReason, rs, sizeof(lastEvtReason));
  EventMsg e;
  e.level = lv;
  copyStr(e.reason, rs, sizeof(e.reason));
  e.zone = z;
  e.upS = now / 1000;
  xQueueSend(q_evt, &e, 0);
  Serial.printf("[event] %s  %s  zone %d\n", LEVEL_NAME[lv], rs, z);
}

static void evaluate(uint32_t now) {
  Level lv = LV_NORMAL;
  char rs[40] = "ALL CLEAR";
  int8_t zone = -1;
  uint16_t act = 0;
  auto raise = [&](Level l, const char* r, int8_t z) {
    if (l > lv) { lv = l; copyStr(rs, r, sizeof(rs)); zone = z; }
  };

  int8_t fz = -1;
  for (int i = 0; i < 5; i++) if (S.flame[i]) { fz = i; break; }
  uint32_t flameMs = flameSince ? now - flameSince : 0;
  bool warm = S.warm && baselineSet;

  bool evac    = evacSince && now - evacSince >= FLAME_EVAC_MS;
  bool fire    = flameMs >= FLAME_CONFIRM_MS;
  bool flicker = flameMs > 0 && !fire && !evac;
  bool gas     = warm && (held(S.r2 >= GAS_ALARM_MV, sGas, GAS_HOLD_MS, now) || S.r2 >= 2 * GAS_ALARM_MV);
  bool fumes   = warm && (held(S.r135 >= FUME_ALARM_MV, sFumes, FUME_HOLD_MS, now) || S.r135 >= 2 * FUME_ALARM_MV);
  bool dust    = warm && held(S.rDust >= DUST_WARN_MV, sDust, DUST_HOLD_MS, now);
  bool dustHvy = dust && S.rDust >= DUST_HEAVY_MV;
  bool humid   = S.dhtOk && held(S.hum >= HUMID_WARN_RH, sHumid, HUMID_HOLD_MS, now);
  bool humidCr = S.dhtOk && held(S.hum >= HUMID_CROWD_RH && S.crowded, sHumidCrowd, HUMID_HOLD_MS, now);
  bool hot     = S.dhtOk && S.tempC >= HEAT_WARN_C;

  if (evac)       act |= 1 << A_EVAC;
  if (fire)       act |= 1 << A_FIRE;
  if (gas)        act |= 1 << A_GAS;
  if (fumes)      act |= 1 << A_FUMES;
  if (dust)       act |= 1 << A_DUST;
  if (humidCr)    act |= 1 << A_HUMID_CROWD;
  if (humid)      act |= 1 << A_HUMID;
  if (hot)        act |= 1 << A_HEAT;
  if (flicker)    act |= 1 << A_FLICKER;
  if (S.present)  act |= 1 << A_PRESENT;
  if (S.crowded)  act |= 1 << A_CROWDED;

  // ALARM — most serious first
  if (evac)  raise(LV_ALARM, "FIRE - EVACUATE NOW", fz);
  if (fire)  raise(LV_ALARM, "FIRE", fz);
  if (gas)   raise(LV_ALARM, "FLAMMABLE GAS LEAK", -1);
  if (fumes) raise(LV_ALARM, "SOLDERING FUMES", -1);
  // WARNING
  if (dustHvy) raise(LV_WARNING, "HEAVY DUST - TURN ON FANS", -1);
  if (dust)    raise(LV_WARNING, "DUST / PRINTER FUMES - FANS", -1);
  if (humidCr) raise(LV_WARNING, "HUMID + CROWDED - FILAMENT", -1);
  if (humid)   raise(LV_WARNING, "HIGH HUMIDITY - SEAL FILAMENT", -1);
  if (hot)     raise(LV_WARNING, "HIGH TEMPERATURE", -1);
  // FAULT
  if (!S.warm) raise(LV_FAULT, "WARMING UP", -1);
  if (dhtFails >= DHT_FAIL_LIMIT) raise(LV_FAULT, "DHT11 NOT RESPONDING", -1);
  if (S.warm) {
    if (fault135)  raise(LV_FAULT, "MQ-135 NO SIGNAL", -1);
    if (fault2)    raise(LV_FAULT, "MQ-2 NO SIGNAL", -1);
    if (faultDust) raise(LV_FAULT, "DUST SENSOR NO SIGNAL", -1);
    if (sat135)    raise(LV_FAULT, "MQ-135 SATURATED", -1);
    if (sat2)      raise(LV_FAULT, "MQ-2 SATURATED", -1);
    if (satDust)   raise(LV_FAULT, "DUST SENSOR SATURATED", -1);
  }
  // NOTICE
  if (flicker)   raise(LV_NOTICE, "FLAME FLICKER - CHECKING", fz);
  if (S.crowded) raise(LV_NOTICE, "LAB IS CROWDED", -1);
  if (S.present) raise(LV_NOTICE, "MOTION IN LAB - TAKE A LOOK", -1);

  activeLevel = lv;
  copyStr(activeReason, rs, sizeof(activeReason));
  activeZone = zone;

  // alarms latch: they stay until clear for 30 s AND acknowledged
  if (lv == LV_ALARM) {
    if (!latched || strcmp(latchReason, rs) != 0) acked = false;
    latched = true;
    copyStr(latchReason, rs, sizeof(latchReason));
    latchZone = zone;
    clearSince = 0;
  } else if (latched) {
    if (!clearSince) clearSince = now ? now : 1;
    if (acked && now - clearSince >= LATCH_CLEAR_MS) { latched = false; acked = false; }
  }

  Level dLevel = latched ? LV_ALARM : lv;
  char dReason[40];
  const char* baseReason = latched ? latchReason : rs;
  if (latched && lv < LV_ALARM) snprintf(dReason, sizeof(dReason), "%.26s CLEARED-ACK", latchReason);
  else copyStr(dReason, rs, sizeof(dReason));
  int8_t dZone = latched ? latchZone : zone;

  // silence ends early if things get worse or change
  if (silenceUntil) {
    if (timeReached(now, silenceUntil) || dLevel > silencedLevel ||
        (dLevel >= LV_WARNING && strcmp(baseReason, silencedReason) != 0)) silenceUntil = 0;
  }

  // exhaust fan: fumes and dust. During a flammable gas leak the relay is
  // frozen in its current state, so it never makes a spark inside the gas.
  bool ventNeed = fumes || dust || (gas && FAN_ON_GAS);
  if (ventNeed) lastVentNeed = now ? now : 1;
  bool relayOn;
  if (relayMode == RM_ON) relayOn = true;
  else if (relayMode == RM_OFF) relayOn = false;
  else if (gas && !FAN_ON_GAS) relayOn = S.relayOn;
  else relayOn = lastVentNeed && (now - lastVentNeed < RELAY_HOLD_MS);

  S.level = dLevel;
  copyStr(S.reason, dReason, sizeof(S.reason));
  S.zone = dZone;
  S.latched = latched;
  S.acked = acked;
  S.silenceLeftS = silenceUntil ? (silenceUntil - now) / 1000 : 0;
  S.relayOn = relayOn;
  S.relayMode = relayMode;
  S.uptimeS = now / 1000;
  S.evac = evac;
  S.zones = flameZones;
  S.act = act;

  emitEventIfChanged(dLevel, dReason, dZone, now);

  portENTER_CRITICAL(&g_mux);
  g_state = S;
  portEXIT_CRITICAL(&g_mux);
}

// --------------------------------------------------------- user actions ---
static void doSilence(uint32_t now) {
  if (S.level < LV_WARNING) return;
  silenceUntil = now + SILENCE_MS;
  if (!silenceUntil) silenceUntil = 1;
  silencedLevel = S.level;
  copyStr(silencedReason, latched ? latchReason : activeReason, sizeof(silencedReason));
}

static void doAck() { if (latched) acked = true; }

static void saveRelayMode() {
  Preferences p;
  p.begin("rgs-dev", false);
  p.putUChar("relay", (uint8_t)relayMode);
  p.end();
}

static void loadRelayMode() {
  Preferences p;
  p.begin("rgs-dev", true);
  uint8_t m = p.getUChar("relay", RM_AUTO);
  p.end();
  relayMode = m <= RM_OFF ? (RelayMode)m : RM_AUTO;
}

static void pollButton(uint32_t now) {
  bool raw = digitalRead(SILENCE_BTN) == LOW;
  if (raw != btnRaw) { btnRaw = raw; btnChangeMs = now; }
  if (now - btnChangeMs > 30 && raw != btnStable) {
    btnStable = raw;
    if (btnStable) {
      if (latched && activeLevel < LV_ALARM) doAck();
      doSilence(now);
    }
  }
}

static void processSenseCmds(uint32_t now) {
  SenseCmd c;
  while (xQueueReceive(q_cmd, &c, 0) == pdTRUE) {
    switch (c.type) {
      case SC_ACK: doAck(); break;
      case SC_SILENCE: doSilence(now); break;
      case SC_RELAY: if (c.arg <= RM_OFF) { relayMode = (RelayMode)c.arg; saveRelayMode(); } break;
      case SC_TEST: testUntil = now + 2000; break;
      case SC_RECAL: if (S.warm) captureBaselines(); break;
    }
  }
}

// ------------------------------------------------------- serial status ---
static uint32_t tSerial = 0;
static void printStatus(uint32_t now) {
  NetInfo n;
  portENTER_CRITICAL(&g_mux);
  n = g_net;
  portEXIT_CRITICAL(&g_mux);
  Serial.printf("\n---- %lus  %s: %s", (unsigned long)(now / 1000), LEVEL_NAME[S.level], S.reason);
  if (S.zone >= 0) Serial.printf(" @ %s", ZONE_NAME[S.zone]);
  Serial.println(" ----");
  if (!S.warm) Serial.printf("warm-up    : %lus left, gas/fume/dust rises show 0 until then\n", (unsigned long)S.warmLeftS);
  if (S.dhtOk) Serial.printf("DHT11      : %.1f C  %.0f %%RH\n", S.tempC, S.hum);
  else Serial.println("DHT11      : no reading");
  Serial.printf("MQ-2 gas   : %4d mV  clean %4.0f  rise +%-4d peak +%-4d (alarm at +%d)%s\n", S.mq2, base2, S.r2, pk2, GAS_ALARM_MV,
                fault2 ? "  NO SIGNAL" : sat2 ? "  SATURATED" : drop2 ? "  DROPPED - wire on DO? move to AO" : "");
  Serial.printf("MQ-135 fume: %4d mV  clean %4.0f  rise +%-4d peak +%-4d (alarm at +%d)%s\n", S.mq135, base135, S.r135, pk135, FUME_ALARM_MV,
                fault135 ? "  NO SIGNAL" : sat135 ? "  SATURATED" : drop135 ? "  DROPPED - wire on DO? move to AO" : "");
  pk2 = pk135 = 0;
  Serial.printf("Dust       : %4d mV  rise +%-4d (warn at +%d)%s\n", S.dust, S.rDust, DUST_WARN_MV, faultDust ? "  NO SIGNAL" : satDust ? "  SATURATED" : "");
  Serial.print("Flame      : ");
  for (int i = 0; i < 5; i++) Serial.printf("%s=%s ", ZONE_NAME[i], S.flame[i] ? "FIRE" : "-");
  Serial.print("  (pins now: ");
  for (int i = 0; i < 5; i++) Serial.print(flameRaw[i] ? "1" : "0");
  Serial.println(")");
  Serial.printf("People     : motion %s, %u%% of last 2 min%s%s\n", S.motion ? "NOW" : "no", S.crowdPct,
                S.present ? ", present" : "", S.crowded ? ", CROWDED" : "");
  Serial.printf("Fan relay  : %s (%s)   buzzer %s\n", S.relayOn ? "ON" : "off", RELAY_MODE_NAME[S.relayMode], S.silenceLeftS ? "muted" : "armed");
  switch (n.st) {
    case NET_ONLINE:
      if (n.mqttOk) Serial.printf("Network    : Wi-Fi %s  IP %s  MQTT connected -> dashboard is receiving\n", n.ssid, n.ip);
      else Serial.printf("Network    : Wi-Fi %s  IP %s  MQTT NOT connected (rc %d) -> dashboard gets nothing\n", n.ssid, n.ip, n.mqttRc);
      break;
    case NET_PORTAL: Serial.printf("Network    : HOTSPOT mode -> join '%s' (password = RGS_AP_PASS), open 192.168.4.1\n", AP_SSID); break;
    case NET_CONNECTING: Serial.printf("Network    : connecting to %s ...\n", n.ssid); break;
    default: Serial.println("Network    : starting"); break;
  }
}

// ---------------------------------------------------------------- outputs ---
static void setRelay(bool on) {
  digitalWrite(RELAY_PIN, (on != RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

static void driveOutputs(uint32_t now) {
  bool silenced = silenceUntil != 0;
  bool buzz = false;
  if (testUntil && !timeReached(now, testUntil)) buzz = true;
  else if (!silenced) {
    uint16_t a = S.act;
    if (a & (1 << A_EVAC)) buzz = (now / 120) % 2 == 0;                              // evacuate: fast siren
    else if (a & ((1 << A_FIRE) | (1 << A_GAS))) buzz = (now / 250) % 2 == 0;       // fire / gas: siren
    else if (a & (1 << A_FUMES)) buzz = (now % 2000) < 150 || ((now % 2000) >= 300 && (now % 2000) < 450);  // fumes: beep-beep
    else if (S.level == LV_ALARM) buzz = (now % 10000) < 150;                       // cleared, waiting for ACK
    else if (a & (1 << A_DUST)) buzz = (now % 30000) < 150;                         // dust: chirp every 30 s
  }
  digitalWrite(BUZZER_PIN, buzz ? BUZZER_ON : !BUZZER_ON);

  bool led = false;
  if (S.level == LV_ALARM) led = (now / 200) % 2 == 0;
  else if (S.level == LV_WARNING) led = (now / 1000) % 2 == 0;
  else if (S.level == LV_FAULT) led = (now % 2000) < 100;
  digitalWrite(ALARM_LED, led ? HIGH : LOW);

  setRelay(S.relayOn);

  NetState ns;
  bool mq;
  portENTER_CRITICAL(&g_mux);
  ns = g_net.st;
  mq = g_net.mqttOk;
  portEXIT_CRITICAL(&g_mux);
  bool hb = false;
  if (ns == NET_ONLINE && mq) hb = (now % 2000) < 80;
  else if (ns == NET_PORTAL) hb = (now / 500) % 2 == 0;
  else if (ns == NET_CONNECTING || ns == NET_ONLINE) hb = (now / 150) % 2 == 0;
  digitalWrite(HEARTBEAT_LED, hb ? HIGH : LOW);
}

// ---------------------------------------------------------------- screen ---
#define COL_HEADER 0x18C3
#define COL_CARD   0x2104
#define COL_FOOT   0x10A2
#define COL_GREY   0x7BEF
#define COL_BLUE   0x3D9F
#define COL_ACCENT 0xFAC5   // #ff5a2c-ish

static const int CARD_X[3] = {4, 110, 216};
static const int CARD_Y[2] = {36, 96};
static Level uiLevel = (Level)255;
static bool uiFlame[5] = {true, true, true, true, true};
static String uiFoot1 = "#", uiFoot2 = "#";

static uint16_t levelColor(Level l) {
  switch (l) {
    case LV_ALARM: return TFT_RED;
    case LV_WARNING: return TFT_ORANGE;
    case LV_FAULT: return COL_GREY;
    case LV_NOTICE: return COL_BLUE;
    default: return TFT_DARKGREEN;
  }
}

static void drawStatic() {
  tft.fillScreen(TFT_BLACK);
  tft.fillRect(0, 0, 320, 30, COL_HEADER);
  tft.setTextColor(TFT_WHITE, COL_HEADER);
  tft.drawString("RED", 8, 7, 2);
  tft.setTextColor(TFT_RED, COL_HEADER);
  tft.drawString("X", 36, 7, 2);
  tft.setTextColor(TFT_LIGHTGREY, COL_HEADER);
  tft.drawString("LAB SAFETY", 56, 9, 1);
  const char* labels[6] = {"TEMP / HUMIDITY", "FUMES  MQ-135", "GAS  MQ-2", "DUST", "PEOPLE", "EXHAUST FAN"};
  for (int r = 0; r < 2; r++)
    for (int c = 0; c < 3; c++) {
      tft.drawRoundRect(CARD_X[c], CARD_Y[r], 100, 56, 6, COL_CARD);
      tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
      tft.drawString(labels[r * 3 + c], CARD_X[c] + 6, CARD_Y[r] + 5, 1);
    }
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString("FLAME ZONES  LEFT -> RIGHT", 6, 156, 1);
  tft.fillRoundRect(2, 204, 316, 34, 4, COL_FOOT);
  uiLevel = (Level)255;
  for (int i = 0; i < 5; i++) uiFlame[i] = !S.flame[i];
  uiFoot1 = uiFoot2 = "#";
}

static void drawCard(int idx, const char* big, uint16_t col, const char* sub) {
  int x = CARD_X[idx % 3] + 6, y = CARD_Y[idx / 3];
  tft.setTextPadding(90);
  tft.setTextColor(col, TFT_BLACK);
  tft.drawString(big, x, y + 16, 4);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawString(sub, x, y + 44, 1);
  tft.setTextPadding(0);
}

static void drawUi(uint32_t now) {
  if (S.level != uiLevel) {
    uiLevel = S.level;
    uint16_t c = levelColor(S.level);
    tft.fillRoundRect(204, 4, 112, 22, 4, c);
    tft.setTextColor(TFT_WHITE, c);
    tft.drawCentreString(LEVEL_NAME[S.level], 260, 7, 2);
  }

  char a[24], b[32];
  if (S.dhtOk) { snprintf(a, sizeof(a), "%.1fC", S.tempC); snprintf(b, sizeof(b), "RH %.0f%%", S.hum); }
  else { snprintf(a, sizeof(a), "--"); snprintf(b, sizeof(b), "DHT11 waiting"); }
  drawCard(0, a, S.dhtOk && S.hum >= HUMID_WARN_RH ? TFT_ORANGE : TFT_WHITE, b);

  if (!S.warm) {
    snprintf(b, sizeof(b), "warm-up %lus", (unsigned long)S.warmLeftS);
    drawCard(1, "...", COL_GREY, b);
    drawCard(2, "...", COL_GREY, b);
    drawCard(3, "...", COL_GREY, b);
  } else {
    snprintf(a, sizeof(a), "+%d", S.r135);
    snprintf(b, sizeof(b), "mV  %s", S.r135 >= FUME_ALARM_MV ? "FUMES" : "OK");
    drawCard(1, a, S.r135 >= FUME_ALARM_MV ? TFT_RED : TFT_GREEN, b);
    snprintf(a, sizeof(a), "+%d", S.r2);
    snprintf(b, sizeof(b), "mV  %s", S.r2 >= GAS_ALARM_MV ? "LEAK" : "OK");
    drawCard(2, a, S.r2 >= GAS_ALARM_MV ? TFT_RED : TFT_GREEN, b);
    snprintf(a, sizeof(a), "+%d", S.rDust);
    snprintf(b, sizeof(b), "mV  %s", S.rDust >= DUST_HEAVY_MV ? "HEAVY" : S.rDust >= DUST_WARN_MV ? "DUSTY" : "CLEAR");
    drawCard(3, a, S.rDust >= DUST_HEAVY_MV ? TFT_RED : S.rDust >= DUST_WARN_MV ? TFT_ORANGE : TFT_CYAN, b);
  }

  snprintf(b, sizeof(b), "motion %u%% of 2 min", S.crowdPct);
  drawCard(4, S.crowded ? "CROWD" : S.present ? "IN" : S.occupied ? "IN" : "EMPTY",
           S.crowded ? TFT_ORANGE : (S.present || S.occupied) ? TFT_YELLOW : TFT_LIGHTGREY, b);

  snprintf(b, sizeof(b), "mode %s", RELAY_MODE_NAME[S.relayMode]);
  drawCard(5, S.relayOn ? "ON" : "OFF", S.relayOn ? COL_ACCENT : TFT_LIGHTGREY, b);

  for (int i = 0; i < 5; i++) {
    if (S.flame[i] == uiFlame[i]) continue;
    uiFlame[i] = S.flame[i];
    int bx = 4 + i * 63;
    uint16_t c = S.flame[i] ? TFT_RED : COL_CARD;
    tft.fillRoundRect(bx, 166, 59, 32, 5, c);
    tft.setTextColor(TFT_WHITE, c);
    tft.drawCentreString(S.flame[i] ? "FIRE" : ZONE_NAME[i], bx + 29, 174, 2);
  }

  NetInfo n;
  portENTER_CRITICAL(&g_mux);
  n = g_net;
  portEXIT_CRITICAL(&g_mux);

  char f1[64], f2[64];
  if (S.zone >= 0) snprintf(f1, sizeof(f1), "%s  @ %s", S.reason, ZONE_NAME[S.zone]);
  else snprintf(f1, sizeof(f1), "%s", S.reason);
  if (S.silenceLeftS) {
    size_t l = strlen(f1);
    snprintf(f1 + l, sizeof(f1) - l, "  (muted %lum)", (unsigned long)(S.silenceLeftS / 60 + 1));
  }
  switch (n.st) {
    case NET_ONLINE: snprintf(f2, sizeof(f2), "WiFi %s  %s  MQTT %s", n.ssid, n.ip, n.mqttOk ? "OK" : "..."); break;
    case NET_PORTAL: snprintf(f2, sizeof(f2), "SETUP: Robotics Lab Safety System / 192.168.4.1"); break;
    case NET_CONNECTING: snprintf(f2, sizeof(f2), "Connecting to %s ...", n.ssid); break;
    default: snprintf(f2, sizeof(f2), "Starting network ..."); break;
  }
  String s1(f1), s2(f2);
  if (s1 != uiFoot1) {
    uiFoot1 = s1;
    tft.setTextPadding(306);
    tft.setTextColor(S.level >= LV_WARNING ? levelColor(S.level) : TFT_WHITE, COL_FOOT);
    if (S.level == LV_ALARM) tft.setTextColor(TFT_WHITE, COL_FOOT);
    tft.drawString(f1, 8, 209, 1);
    tft.setTextPadding(0);
  }
  if (s2 != uiFoot2) {
    uiFoot2 = s2;
    tft.setTextPadding(306);
    tft.setTextColor(TFT_CYAN, COL_FOOT);
    tft.drawString(f2, 8, 224, 1);
    tft.setTextPadding(0);
  }
  (void)now;
}

// ============================================================================
//  CRYPTO — AES-256-GCM envelope {"v":1,"iv":b64(12),"d":b64(ciphertext||tag16)}
// ============================================================================
static void deriveKey() {
  String m = String("RGS1|") + DEVICE_ID + "|" + DEVICE_KEY;
  mbedtls_sha256((const unsigned char*)m.c_str(), m.length(), aesKey, 0);
}

static String b64enc(const uint8_t* src, size_t n) {
  size_t dl = 4 * ((n + 2) / 3) + 1, ol = 0;
  std::vector<uint8_t> out(dl);
  if (mbedtls_base64_encode(out.data(), dl, &ol, src, n) != 0) return String();
  out[ol] = 0;
  return String((const char*)out.data());
}

static bool b64dec(const char* s, std::vector<uint8_t>& out) {
  size_t sl = strlen(s), ol = 0;
  out.assign(sl, 0);
  if (mbedtls_base64_decode(out.data(), out.size(), &ol, (const uint8_t*)s, sl) != 0) return false;
  out.resize(ol);
  return true;
}

static bool seal(const String& plain, String& env) {
  uint8_t iv[12];
  esp_fill_random(iv, sizeof(iv));
  size_t n = plain.length();
  std::vector<uint8_t> buf(n + 16);
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, aesKey, 256);
  if (rc == 0)
    rc = mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, iv, sizeof(iv), nullptr, 0,
                                   (const uint8_t*)plain.c_str(), buf.data(), 16, buf.data() + n);
  mbedtls_gcm_free(&g);
  if (rc != 0) return false;
  env = String("{\"v\":1,\"iv\":\"") + b64enc(iv, 12) + "\",\"d\":\"" + b64enc(buf.data(), buf.size()) + "\"}";
  return true;
}

static bool openEnvelope(const char* json, size_t len, String& plain) {
  JsonDocument env;
  if (deserializeJson(env, json, len)) return false;
  const char* ivs = env["iv"] | "";
  const char* ds = env["d"] | "";
  std::vector<uint8_t> iv, d;
  if (!b64dec(ivs, iv) || !b64dec(ds, d) || iv.size() != 12 || d.size() < 17) return false;
  size_t n = d.size() - 16;
  std::vector<uint8_t> out(n + 1);
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  int rc = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, aesKey, 256);
  if (rc == 0) rc = mbedtls_gcm_auth_decrypt(&g, n, iv.data(), 12, nullptr, 0, d.data() + n, 16, d.data(), out.data());
  mbedtls_gcm_free(&g);
  if (rc != 0) return false;
  out[n] = 0;
  plain = String((const char*)out.data());
  return true;
}

// ============================================================================
//  CORE 0 — WI-FI, HOTSPOT PORTAL, MQTT
// ============================================================================
static WiFiClient netClient;
static PubSubClient mqtt(netClient);
static WebServer server(80);
static DNSServer dnsServer;

static WifiCfg saved, pendingCfg;
static volatile bool pendingFlag = false;
static uint8_t portalPhase = 0;          // 0 idle, 1 trying, 2 ok, 3 failed
static String portalMsg;
static bool portalActive = false;
static uint32_t portalCloseAt = 0;
static uint32_t lastWifiOk = 0, lastRetry = 0, lastMqttTry = 0, lastTelem = 0, lastNetUpd = 0;
static bool ntpStarted = false;
static String pendingReply;              // plain JSON, sent after (re)connect
static String cmdBuf;
static volatile bool cmdPending = false;
static int64_t lastCmdTs = 0;
static String tTelem, tEvent, tCmd, tReply, tStatus;

static void setNet(NetState st, const char* ssid, const char* ip) {
  portENTER_CRITICAL(&g_mux);
  g_net.st = st;
  copyStr(g_net.ssid, ssid, sizeof(g_net.ssid));
  copyStr(g_net.ip, ip, sizeof(g_net.ip));
  portEXIT_CRITICAL(&g_mux);
}

static void setMqttOk(bool ok) {
  portENTER_CRITICAL(&g_mux);
  g_net.mqttOk = ok;
  portEXIT_CRITICAL(&g_mux);
}

static void loadCfg(WifiCfg& c) {
  Preferences p;
  p.begin("rgs-net", true);
  c.ssid = p.getString("ssid", "");
  c.pass = p.getString("pass", "");
  c.st = p.getBool("st", false);
  c.ip = p.getString("ip", "");
  c.gw = p.getString("gw", "");
  c.mask = p.getString("mask", "255.255.255.0");
  c.dns = p.getString("dns", "8.8.8.8");
  p.end();
}

static void saveCfg(const WifiCfg& c) {
  Preferences p;
  p.begin("rgs-net", false);
  p.putString("ssid", c.ssid);
  p.putString("pass", c.pass);
  p.putBool("st", c.st);
  p.putString("ip", c.ip);
  p.putString("gw", c.gw);
  p.putString("mask", c.mask);
  p.putString("dns", c.dns);
  p.end();
}

static bool validIp(const String& s) {
  IPAddress a;
  return s.length() && a.fromString(s);
}

static bool cfgValid(const WifiCfg& c, String& why) {
  if (!c.ssid.length() || c.ssid.length() > 32) { why = "Wi-Fi name must be 1-32 characters"; return false; }
  if (c.pass.length() > 0 && (c.pass.length() < 8 || c.pass.length() > 63)) { why = "Password must be 8-63 characters (or empty for open Wi-Fi)"; return false; }
  if (c.st) {
    if (!validIp(c.ip)) { why = "Invalid IP address"; return false; }
    if (!validIp(c.gw)) { why = "Invalid gateway"; return false; }
    if (!validIp(c.mask)) { why = "Invalid subnet mask"; return false; }
    if (c.dns.length() && !validIp(c.dns)) { why = "Invalid DNS"; return false; }
  }
  return true;
}

static void applyIpConfig(const WifiCfg& c) {
  if (c.st) {
    IPAddress ip, gw, mask, d;
    ip.fromString(c.ip);
    gw.fromString(c.gw);
    mask.fromString(c.mask);
    if (!d.fromString(c.dns)) d = gw;
    WiFi.config(ip, gw, mask, d);
  } else {
    WiFi.config(IPAddress((uint32_t)0), IPAddress((uint32_t)0), IPAddress((uint32_t)0));
  }
}

static void servicePortal() {
  if (!portalActive) return;
  dnsServer.processNextRequest();
  server.handleClient();
}

static bool connectSta(const WifiCfg& c, uint32_t timeoutMs) {
  if (!c.ssid.length()) return false;
  setNet(portalActive ? NET_PORTAL : NET_CONNECTING, c.ssid.c_str(), "");
  WiFi.disconnect(false);
  vTaskDelay(pdMS_TO_TICKS(150));
  applyIpConfig(c);
  WiFi.begin(c.ssid.c_str(), c.pass.length() ? c.pass.c_str() : nullptr);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    servicePortal();
    vTaskDelay(pdMS_TO_TICKS(40));
  }
  bool ok = WiFi.status() == WL_CONNECTED;
  Serial.printf("[wifi] %s \"%s\"\n", ok ? "connected to" : "could not join", c.ssid.c_str());
  return ok;
}

static void scanInto(JsonArray a, int maxN) {
  int n = WiFi.scanNetworks(false, false);
  if (n > 0) {
    std::vector<int> idx(n);
    for (int i = 0; i < n; i++) idx[i] = i;
    for (int i = 1; i < n; i++) {                   // sort by signal, strongest first
      int k = idx[i], j = i - 1;
      while (j >= 0 && WiFi.RSSI(idx[j]) < WiFi.RSSI(k)) { idx[j + 1] = idx[j]; j--; }
      idx[j + 1] = k;
    }
    std::vector<String> seen;
    for (int i = 0; i < n && (int)a.size() < maxN; i++) {
      String s = WiFi.SSID(idx[i]);
      if (!s.length()) continue;
      bool dup = false;
      for (auto& x : seen) if (x == s) { dup = true; break; }
      if (dup) continue;
      seen.push_back(s);
      JsonObject o = a.add<JsonObject>();
      o["s"] = s;
      o["r"] = WiFi.RSSI(idx[i]);
      o["l"] = WiFi.encryptionType(idx[i]) != WIFI_AUTH_OPEN;
    }
  }
  WiFi.scanDelete();
}

static String scanJson(int maxN) {
  JsonDocument d;
  scanInto(d.to<JsonArray>(), maxN);
  String out;
  serializeJson(d, out);
  return out;
}

// ------------------------------------------------------- hotspot portal ---
static const char PORTAL_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>RedX Wi-Fi setup</title>
<style>
:root{--bg:#0b0705;--card:#160e0a;--line:#2a1b14;--ink:#f6eee9;--mut:#b49f94;--acc:#dc2f2f;--ok:#3ddc84;--bad:#ff4d4d}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:16px/1.5 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;padding:20px}
main{max-width:460px;margin:0 auto}h1{font-size:28px;line-height:1.1;margin:8px 0 4px}h1 b{color:var(--acc)}p{color:var(--mut);margin:0 0 18px}
.card{background:var(--card);border:1px solid var(--line);border-radius:16px;padding:18px;margin-bottom:14px}
label{display:block;font-size:14px;color:var(--mut);margin:12px 0 6px}input,select{width:100%;font:inherit;font-size:16px;color:var(--ink);background:#0f0907;border:1px solid var(--line);border-radius:10px;padding:12px}
input:focus,select:focus{outline:2px solid var(--acc);border-color:transparent}
button{font:inherit;font-weight:700;border:0;border-radius:10px;padding:13px 16px;min-height:46px;cursor:pointer;transition:transform .15s cubic-bezier(.2,.8,.2,1)}
button:active{transform:scale(.97)}.pri{background:var(--acc);color:#1a0700;width:100%;margin-top:16px}.ghost{background:#24160f;color:var(--ink)}
.row{display:flex;gap:10px;align-items:center;justify-content:space-between}.list{margin-top:12px;display:grid;gap:6px;max-height:260px;overflow:auto}
.net{display:flex;justify-content:space-between;align-items:center;background:#0f0907;border:1px solid var(--line);border-radius:10px;padding:10px 12px;cursor:pointer;width:100%;color:var(--ink);text-align:left}
.net.sel{border-color:var(--acc)}.sig{font-size:13px;color:var(--mut)}.chk{display:flex;gap:8px;align-items:center;margin-top:10px;color:var(--mut);font-size:14px}.chk input{width:auto}
#st{display:none;margin-top:14px;padding:12px;border-radius:10px;background:#0f0907;border:1px solid var(--line)}#st.ok{border-color:var(--ok)}#st.bad{border-color:var(--bad)}
.hide{display:none}.small{font-size:13px;color:var(--mut)}
</style></head><body><main>
<p class="small">RedX lab safety · ID __ID__</p>
<h1>Connect to <b>Wi-Fi</b></h1>
<p>The safety monitor couldn't reach its saved network. Pick the lab Wi-Fi below. Alarms keep working while you do this.</p>
<div class="card"><div class="row"><strong>Networks nearby</strong><button class="ghost" id="scan" type="button">Scan</button></div>
<div class="list" id="list"><span class="small">Tap Scan to look for networks.</span></div></div>
<form class="card" id="f" autocomplete="off">
<label for="ssid">Wi-Fi name (SSID)</label><input id="ssid" name="ssid" maxlength="32" required>
<label for="pass">Password</label><input id="pass" name="pass" type="password" maxlength="63">
<label class="chk"><input type="checkbox" id="show"> Show password</label>
<label for="mode">IP address</label><select id="mode" name="mode"><option value="dhcp">Automatic (DHCP)</option><option value="static">Static IP</option></select>
<div id="stat" class="hide"><label for="ip">IP address</label><input id="ip" name="ip" placeholder="192.168.1.50" inputmode="decimal">
<label for="gw">Gateway</label><input id="gw" name="gw" placeholder="192.168.1.1" inputmode="decimal">
<label for="mask">Subnet mask</label><input id="mask" name="mask" value="255.255.255.0" inputmode="decimal">
<label for="dns">DNS</label><input id="dns" name="dns" value="8.8.8.8" inputmode="decimal"></div>
<button class="pri" id="go" type="submit">Save and connect</button><div id="st"></div></form>
<p class="small">Hotspot: Robotics Lab Safety System · 192.168.4.1</p>
</main><script>
const $=id=>document.getElementById(id);let poll=null;
$('show').onchange=()=>{$('pass').type=$('show').checked?'text':'password'};
$('mode').onchange=()=>{$('stat').classList.toggle('hide',$('mode').value!=='static')};
function bars(r){return r>-55?'strong':r>-67?'good':r>-78?'fair':'weak'}
$('scan').onclick=async()=>{const L=$('list');L.textContent='Scanning…';try{const r=await fetch('/scan');const a=await r.json();L.textContent='';
if(!a.length){L.textContent='No networks found. Try again.';return}
a.forEach(n=>{const b=document.createElement('button');b.type='button';b.className='net';const s=document.createElement('span');s.textContent=n.s+(n.l?'  🔒':'');
const g=document.createElement('span');g.className='sig';g.textContent=bars(n.r)+' · '+n.r+' dBm';b.append(s,g);
b.onclick=()=>{document.querySelectorAll('.net').forEach(x=>x.classList.remove('sel'));b.classList.add('sel');$('ssid').value=n.s;$('pass').focus()};L.append(b)})}
catch(e){L.textContent='Scan failed. Try again.'}};
function show(t,c){const s=$('st');s.style.display='block';s.className=c||'';s.textContent=t}
$('f').onsubmit=async e=>{e.preventDefault();$('go').disabled=true;show('Sending…');
try{const r=await fetch('/save',{method:'POST',body:new URLSearchParams(new FormData($('f')))});const j=await r.json();
if(!j.ok){show(j.msg||'Check the form.','bad');$('go').disabled=false;return}
show('Trying to join “'+$('ssid').value+'”… this takes up to 20 seconds.');clearInterval(poll);poll=setInterval(check,1500)}
catch(err){show('Could not reach the device. Stay on this hotspot and retry.','bad');$('go').disabled=false}};
async function check(){try{const r=await fetch('/status');const j=await r.json();
if(j.phase===2){clearInterval(poll);show('Connected to '+j.ssid+'  ·  IP '+j.ip+'. The hotspot will close shortly; reconnect your phone to the lab Wi-Fi and open the dashboard.','ok')}
else if(j.phase===3){clearInterval(poll);show(j.msg,'bad');$('go').disabled=false}}catch(e){}}
</script></body></html>)rawliteral";

static void portalRoutes() {
  server.on("/", HTTP_GET, []() {
    String page = FPSTR(PORTAL_HTML);
    page.replace("__ID__", DEVICE_ID);
    server.send(200, "text/html", page);
  });
  server.on("/scan", HTTP_GET, []() { server.send(200, "application/json", scanJson(20)); });
  server.on("/save", HTTP_POST, []() {
    WifiCfg c;
    c.ssid = server.arg("ssid");
    c.ssid.trim();
    c.pass = server.arg("pass");
    c.st = server.arg("mode") == "static";
    c.ip = server.arg("ip");
    c.gw = server.arg("gw");
    c.mask = server.arg("mask");
    c.dns = server.arg("dns");
    c.ip.trim(); c.gw.trim(); c.mask.trim(); c.dns.trim();
    if (!c.mask.length()) c.mask = "255.255.255.0";
    String why;
    if (!cfgValid(c, why)) {
      JsonDocument d;
      d["ok"] = false;
      d["msg"] = why;
      String o;
      serializeJson(d, o);
      server.send(200, "application/json", o);
      return;
    }
    pendingCfg = c;
    portalPhase = 1;
    pendingFlag = true;
    server.send(200, "application/json", "{\"ok\":true}");
  });
  server.on("/status", HTTP_GET, []() {
    JsonDocument d;
    d["phase"] = portalPhase;
    d["msg"] = portalMsg;
    d["ssid"] = WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String();
    d["ip"] = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String();
    String o;
    serializeJson(d, o);
    server.send(200, "application/json", o);
  });
  server.onNotFound([]() {   // captive portal: every unknown URL → setup page
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    server.send(302, "text/plain", "");
  });
}

static void startPortal() {
  if (portalActive) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  vTaskDelay(pdMS_TO_TICKS(200));
  dnsServer.start(53, "*", WiFi.softAPIP());
  server.begin();
  portalActive = true;
  portalPhase = 0;
  portalCloseAt = 0;
  setNet(NET_PORTAL, saved.ssid.c_str(), "");
  Serial.printf("[wifi] hotspot \"%s\" on %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

static void stopPortal() {
  if (!portalActive) return;
  server.stop();
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  portalActive = false;
  portalCloseAt = 0;
  Serial.println("[wifi] hotspot closed");
}

static void handlePortalSave() {
  if (!pendingFlag) return;
  pendingFlag = false;
  mqtt.disconnect();
  setMqttOk(false);
  WifiCfg c = pendingCfg;
  if (connectSta(c, 20000)) {
    saved = c;
    saveCfg(saved);
    portalPhase = 2;
    portalMsg = String("Connected. IP ") + WiFi.localIP().toString();
    portalCloseAt = millis() + 15000;
    lastWifiOk = millis();
  } else {
    portalPhase = 3;
    portalMsg = String("Could not join \"") + c.ssid + "\". Check the name and password, then try again.";
    WiFi.disconnect(false);
    lastRetry = millis();
  }
}

// ------------------------------------------------------------------- MQTT ---
static void publishSealed(const String& topic, JsonDocument& d) {
  String plain, env;
  serializeJson(d, plain);
  if (seal(plain, env)) mqtt.publish(topic.c_str(), env.c_str(), false);
}

static void publishSealedPlain(const String& topic, const String& plain) {
  String env;
  if (seal(plain, env)) mqtt.publish(topic.c_str(), env.c_str(), false);
}

static State snapshot() {
  State s;
  portENTER_CRITICAL(&g_mux);
  s = g_state;
  portEXIT_CRITICAL(&g_mux);
  return s;
}

static void publishTelemetry() {
  State s = snapshot();
  JsonDocument d;
  d["t"] = (uint32_t)time(nullptr);
  d["up"] = s.uptimeS;
  d["lv"] = LEVEL_NAME[s.level];
  d["rs"] = s.reason;
  d["z"] = (int)s.zone;
  d["lat"] = s.latched;
  d["ack"] = s.acked;
  d["sil"] = s.silenceLeftS;
  d["warm"] = s.warm;
  d["wl"] = s.warmLeftS;
  if (s.dhtOk) { d["tc"] = roundf(s.tempC * 10) / 10.0f; d["rh"] = (int)roundf(s.hum); }
  else { d["tc"] = nullptr; d["rh"] = nullptr; }
  d["m135"] = s.mq135; d["r135"] = s.r135;
  d["m2"] = s.mq2;     d["r2"] = s.r2;
  d["md"] = s.dust;    d["rd"] = s.rDust;
  JsonArray fl = d["fl"].to<JsonArray>();
  for (int i = 0; i < 5; i++) fl.add(s.flame[i] ? 1 : 0);
  d["pir"] = s.motion;
  d["occ"] = s.occupied;
  d["lm"] = s.lastMotionAgoS;
  d["rel"] = s.relayOn;
  d["rm"] = RELAY_MODE_NAME[s.relayMode];
  d["rssi"] = WiFi.RSSI();
  // v2 extras (older dashboards ignore them)
  d["prs"] = s.present;
  d["crowd"] = s.crowded;
  d["mpct"] = s.crowdPct;
  d["zn"] = s.zones;
  d["evac"] = s.evac;
  JsonArray act = d["act"].to<JsonArray>();
  for (int i = 0; i < A_N; i++) if (s.act & (1 << i)) act.add(ACT_NAME[i]);
  publishSealed(tTelem, d);
}

static void publishInfo(const char* id) {
  JsonDocument d;
  d["re"] = "info";
  if (id && *id) d["id"] = id;
  d["ok"] = true;
  d["fw"] = FW_VERSION;
  d["dev"] = DEVICE_ID;
  d["mac"] = WiFi.macAddress();
  d["ssid"] = WiFi.SSID();
  d["ip"] = WiFi.localIP().toString();
  d["gw"] = WiFi.gatewayIP().toString();
  d["mask"] = WiFi.subnetMask().toString();
  d["dns"] = WiFi.dnsIP().toString();
  d["static"] = saved.st;
  d["rssi"] = WiFi.RSSI();
  d["heap"] = ESP.getFreeHeap();
  d["up"] = millis() / 1000;
  JsonObject th = d["th"].to<JsonObject>();
  th["m135w"] = FUME_ALARM_MV;
  th["m2w"] = GAS_ALARM_MV;
  th["m2a"] = GAS_ALARM_MV;
  th["dw"] = DUST_WARN_MV;
  th["da"] = DUST_HEAVY_MV;
  th["heat"] = HEAT_WARN_C;
  th["dry"] = 0;
  th["hum"] = HUMID_WARN_RH;
  th["humc"] = HUMID_CROWD_RH;
  th["flms"] = FLAME_CONFIRM_MS;
  th["evz"] = FLAME_EVAC_ZONES;
  publishSealed(tReply, d);
}

static void reply(const char* re, const char* id, bool ok, const String& msg) {
  JsonDocument d;
  d["re"] = re;
  if (id && *id) d["id"] = id;
  d["ok"] = ok;
  d["msg"] = msg;
  publishSealed(tReply, d);
}

static void onMqtt(char* topic, byte* payload, unsigned int len) {
  if (tCmd != topic || cmdPending) return;
  cmdBuf = String();
  cmdBuf.reserve(len + 1);
  for (unsigned int i = 0; i < len; i++) cmdBuf += (char)payload[i];
  cmdPending = true;
}

static void sendSense(uint8_t type, uint8_t arg) {
  SenseCmd c{type, arg};
  xQueueSend(q_cmd, &c, 0);
}

static void doWifiChange(JsonDocument& j, const char* id) {
  WifiCfg c;
  c.ssid = (const char*)(j["ssid"] | "");
  c.ssid.trim();
  c.pass = (const char*)(j["pass"] | "");
  c.st = String((const char*)(j["mode"] | "dhcp")) == "static";
  c.ip = (const char*)(j["ip"] | "");
  c.gw = (const char*)(j["gw"] | "");
  c.mask = (const char*)(j["mask"] | "255.255.255.0");
  c.dns = (const char*)(j["dns"] | "8.8.8.8");
  String why;
  if (!cfgValid(c, why)) { reply("wifi", id, false, why); return; }

  {
    JsonDocument d;
    d["re"] = "wifi"; d["id"] = id; d["ok"] = true; d["phase"] = "trying";
    d["msg"] = String("Switching to \"") + c.ssid + "\"…";
    publishSealed(tReply, d);
  }
  for (int i = 0; i < 5; i++) { mqtt.loop(); vTaskDelay(pdMS_TO_TICKS(60)); }
  mqtt.disconnect();
  setMqttOk(false);

  JsonDocument r;
  r["re"] = "wifi";
  r["id"] = id;
  if (connectSta(c, 20000)) {
    saved = c;
    saveCfg(saved);
    r["ok"] = true;
    r["phase"] = "done";
    r["ssid"] = c.ssid;
    r["ip"] = WiFi.localIP().toString();
    r["msg"] = String("Connected to \"") + c.ssid + "\" · IP " + WiFi.localIP().toString();
  } else {
    bool back = connectSta(saved, 20000);
    r["ok"] = false;
    r["phase"] = "failed";
    r["msg"] = String("Could not join \"") + c.ssid + "\". " +
               (back ? String("Back on \"") + saved.ssid + "\"." : String("Saved Wi-Fi unreachable; hotspot will open."));
  }
  lastWifiOk = millis();
  pendingReply = String();
  serializeJson(r, pendingReply);
}

static void processCmd() {
  if (!cmdPending) return;
  String env = cmdBuf;
  cmdPending = false;
  String plain;
  if (!openEnvelope(env.c_str(), env.length(), plain)) {
    Serial.println("[mqtt] rejected command: bad key or corrupted");
    return;
  }
  JsonDocument j;
  if (deserializeJson(j, plain)) return;
  const char* cmd = j["cmd"] | "";
  String idS = (const char*)(j["id"] | "");
  const char* id = idS.c_str();

  time_t nowS = time(nullptr);
  if (nowS < 1700000000) { reply(cmd, id, false, "Device clock not synced yet, try again in a few seconds"); return; }
  uint32_t tsS = j["ts"] | (uint32_t)0;          // seconds since epoch
  uint32_t tsMs = j["ms"] | (uint32_t)0;         // millisecond part, for strict ordering
  int64_t ts = (int64_t)tsS * 1000 + (tsMs % 1000);
  if (llabs((int64_t)tsS - (int64_t)nowS) > 120 || ts <= lastCmdTs) {
    reply(cmd, id, false, "Rejected: stale or repeated command (check your computer's clock)");
    return;
  }
  lastCmdTs = ts;

  if (!strcmp(cmd, "ack")) { sendSense(SC_ACK, 0); reply(cmd, id, true, "Acknowledged"); }
  else if (!strcmp(cmd, "silence")) { sendSense(SC_SILENCE, 0); reply(cmd, id, true, "Buzzer muted for 5 minutes"); }
  else if (!strcmp(cmd, "relay")) {
    String m = (const char*)(j["mode"] | "auto");
    m.toLowerCase();
    uint8_t v = m == "on" ? RM_ON : m == "off" ? RM_OFF : RM_AUTO;
    sendSense(SC_RELAY, v);
    reply(cmd, id, true, String("Relay mode ") + RELAY_MODE_NAME[v]);
  }
  else if (!strcmp(cmd, "test")) { sendSense(SC_TEST, 0); reply(cmd, id, true, "Buzzer test, 2 seconds"); }
  else if (!strcmp(cmd, "recal")) {
    State s = snapshot();
    if (!s.warm) reply(cmd, id, false, "Still warming up");
    else { sendSense(SC_RECAL, 0); reply(cmd, id, true, "Baselines re-captured from current air"); }
  }
  else if (!strcmp(cmd, "info")) publishInfo(id);
  else if (!strcmp(cmd, "scan")) {
    JsonDocument d;
    d["re"] = "scan"; d["id"] = id; d["ok"] = true;
    scanInto(d["nets"].to<JsonArray>(), 15);
    publishSealed(tReply, d);
  }
  else if (!strcmp(cmd, "wifi")) doWifiChange(j, id);
  else if (!strcmp(cmd, "reboot")) {
    reply(cmd, id, true, "Rebooting");
    for (int i = 0; i < 5; i++) { mqtt.loop(); vTaskDelay(pdMS_TO_TICKS(60)); }
    ESP.restart();
  }
  else reply(cmd, id, false, "Unknown command");
}

static void mqttService(uint32_t now) {
  if (!mqtt.connected()) {
    setMqttOk(false);
    if (now - lastMqttTry < 5000 && lastMqttTry) return;
    lastMqttTry = now;
    String cid = String(DEVICE_ID) + "-" + String((uint32_t)esp_random(), HEX);
    if (mqtt.connect(cid.c_str(), nullptr, nullptr, tStatus.c_str(), 1, true, "{\"online\":false}")) {
      String st = String("{\"online\":true,\"fw\":\"") + FW_VERSION + "\"}";
      mqtt.publish(tStatus.c_str(), st.c_str(), true);
      mqtt.subscribe(tCmd.c_str(), 1);
      setMqttOk(true);
      Serial.println("[mqtt] connected");
      publishInfo("");
      if (pendingReply.length()) { publishSealedPlain(tReply, pendingReply); pendingReply = String(); }
    } else {
      int rc = mqtt.state();
      portENTER_CRITICAL(&g_mux); g_net.mqttRc = rc; portEXIT_CRITICAL(&g_mux);
      Serial.printf("[mqtt] connect to %s:%u failed, rc=%d (-2 = network blocks MQTT / no internet)\n", MQTT_HOST, MQTT_PORT, rc);
    }
    return;
  }
  mqtt.loop();
  processCmd();
  if (!mqtt.connected()) return;
  if (now - lastTelem >= 2000) { lastTelem = now; publishTelemetry(); }
  EventMsg e;
  while (xQueueReceive(q_evt, &e, 0) == pdTRUE) {
    JsonDocument d;
    d["t"] = (uint32_t)time(nullptr);
    d["up"] = e.upS;
    d["lv"] = LEVEL_NAME[e.level];
    d["rs"] = e.reason;
    d["z"] = (int)e.zone;
    publishSealed(tEvent, d);
  }
}

static void commsTask(void*) {
  WiFi.persistent(false);
  WiFi.setHostname(HOSTNAME);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  portalRoutes();
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(2048);
  mqtt.setKeepAlive(30);
  mqtt.setCallback(onMqtt);

  loadCfg(saved);
  bool ok = saved.ssid.length() && connectSta(saved, 20000);
  if (ok) {
    setNet(NET_ONLINE, WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    lastWifiOk = millis();
  } else {
    startPortal();
    lastRetry = millis();
  }

  for (;;) {
    uint32_t now = millis();
    servicePortal();
    handlePortalSave();

    if (WiFi.status() == WL_CONNECTED) {
      lastWifiOk = now;
      if (now - lastNetUpd >= 1000) {
        lastNetUpd = now;
        setNet(portalActive ? NET_PORTAL : NET_ONLINE, WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
      }
      if (!ntpStarted) { configTime(0, 0, "pool.ntp.org", "time.google.com"); ntpStarted = true; }
      if (portalActive && portalPhase != 1) {
        if (!portalCloseAt) portalCloseAt = now + (WiFi.softAPgetStationNum() > 0 ? 60000 : 5000);
        if (timeReached(now, portalCloseAt)) {
          stopPortal();
          setNet(NET_ONLINE, WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
        }
      }
      mqttService(now);
    } else {
      setMqttOk(false);
      if (!portalActive && now - lastWifiOk > 60000) startPortal();
      if (!portalActive && now - lastNetUpd >= 1000) { lastNetUpd = now; setNet(NET_CONNECTING, saved.ssid.c_str(), ""); }
      bool apBusy = portalActive && WiFi.softAPgetStationNum() > 0;
      if (saved.ssid.length() && !apBusy && portalPhase != 1 && now - lastRetry > 60000) {
        lastRetry = now;
        applyIpConfig(saved);
        WiFi.begin(saved.ssid.c_str(), saved.pass.length() ? saved.pass.c_str() : nullptr);
      }
      if (uxQueueMessagesWaiting(q_evt) > 8) { EventMsg drop; xQueueReceive(q_evt, &drop, 0); }
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ============================================================================
//  SETUP / LOOP
// ============================================================================
void setup() {
  Serial.setTxBufferSize(2048);   // status prints never stall the sensor loop
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  setRelay(false);
  pinMode(DUST_LED_PIN, OUTPUT);
  digitalWrite(DUST_LED_PIN, HIGH);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, !BUZZER_ON);
  pinMode(ALARM_LED, OUTPUT);
  pinMode(HEARTBEAT_LED, OUTPUT);
  pinMode(PIR_PIN, INPUT);
  pinMode(SILENCE_BTN, INPUT_PULLUP);
  for (int i = 0; i < 5; i++) pinMode(FLAME_PINS[i], INPUT);
  flameWireCheck();
  analogReadResolution(12);
  dht.begin();
  loadRelayMode();

  tft.init();
  tft.setRotation(1);
  drawStatic();

  bootMs = millis();
  lastMotionMs = bootMs;   // someone just powered it on

  q_cmd = xQueueCreate(8, sizeof(SenseCmd));
  q_evt = xQueueCreate(12, sizeof(EventMsg));
  deriveKey();

  String base = String("roboguard/") + DEVICE_ID;
  tTelem = base + "/telemetry";
  tEvent = base + "/event";
  tCmd = base + "/cmd";
  tReply = base + "/reply";
  tStatus = base + "/status";

  Serial.printf("\nRedX lab safety %s  ·  device %s\n", FW_VERSION, DEVICE_ID);
  xTaskCreatePinnedToCore(commsTask, "comms", 12288, nullptr, 1, nullptr, 0);
}

void loop() {
  uint32_t now = millis();
  pollButton(now);
  processSenseCmds(now);
  if (now - tFlame >= 50) { tFlame = now; pollFlame(now); }
  if (now - tFast >= 500) { tFast = now; readAnalog(now); readPir(now); evaluate(now); }
  if (now - tDht >= 2000) { tDht = now; readDht(now); }
  driveOutputs(now);
  if (now - tUi >= 250) { tUi = now; drawUi(now); }
  if (SERIAL_STATUS_MS && now - tSerial >= SERIAL_STATUS_MS) { tSerial = now; printStatus(now); }
  delay(2);
}
