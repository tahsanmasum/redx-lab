<p align="center">
  <img src="assets/banner.svg" alt="RedX — robotics lab safety system" width="100%">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/ESP32-DevKit%20V1-26201c?style=for-the-badge&logo=espressif&logoColor=white" alt="ESP32">
  <img src="https://img.shields.io/badge/AES--256--GCM-end--to--end-dc2f2f?style=for-the-badge&logo=letsencrypt&logoColor=white" alt="AES-256-GCM">
  <img src="https://img.shields.io/badge/MQTT-HiveMQ-a91f22?style=for-the-badge&logo=mqtt&logoColor=white" alt="MQTT">
  <img src="https://img.shields.io/badge/Firebase-Auth%20%2B%20Firestore-f08a24?style=for-the-badge&logo=firebase&logoColor=white" alt="Firebase">
  <img src="https://img.shields.io/badge/Vercel-static-000?style=for-the-badge&logo=vercel&logoColor=white" alt="Vercel">
</p>

<h3 align="center">A robotics lab that watches itself — fire, flammable gas, soldering fumes, CNC dust, humidity and people — and tells you the moment something is wrong.</h3>

<p align="center">
  <a href="DEPLOY.md"><b>Deploy guide</b></a> ·
  <a href="docs/WIRING.md"><b>Wiring</b></a> ·
  <a href="#how-it-decides"><b>How it decides</b></a> ·
  <a href="#privacy-by-design"><b>Privacy</b></a>
</p>

---

## How it works

<p align="center"><img src="assets/flow.svg" alt="Sensors to ESP32 to encrypted MQTT to the web app and Firebase" width="100%"></p>

1. **Sensors** sit over the benches: a 5-eye flame array, MQ-2 (flammable gas), MQ-135 (soldering fumes), GP2Y1010 (dust / printer fumes), HC-SR505 PIR and DHT11.
2. **The ESP32 decides on its own.** Siren, LEDs and the exhaust-fan relay react even when Wi-Fi is down.
3. **Everything it sends is AES-256-GCM encrypted** before it leaves the board, so the public HiveMQ broker only ever sees ciphertext.
4. **The web app** (one `index.html` on Vercel) decrypts in your browser with the device key you type at sign-in.
5. **Firebase** handles sign-in and keeps your settings plus an **encrypted** alarm history, sealed to your account.

## What it watches

| Hazard | Sensor | What RedX does |
|---|---|---|
| Open flame | 5-eye flame array | 3 s of flame → **FIRE** alarm with the bench name. 3+ eyes at once → **EVACUATE** |
| Flammable gas | MQ-2 | **GAS LEAK** alarm + siren. The fan relay is frozen so it never sparks inside the gas |
| Soldering fumes | MQ-135 | **FUMES** alarm, exhaust fan on, double beep |
| CNC dust, 3D-printer fumes | GP2Y1010 | **WARNING** — turn on fans (relay on) |
| Wet filament | DHT11 + PIR | High humidity, or humid **and** crowded → seal the filament |
| Someone in the lab | HC-SR505 | Notice only after sustained motion, so a passing shadow is ignored |

## How it decides

```mermaid
flowchart LR
    S["Sensors"] --> C["Signal cleanup<br/>warm-up · flicker filter · baselines"]
    C --> R["Rule engine<br/>hold timers · most serious wins"]
    R --> N(["NORMAL"])
    R --> I(["NOTICE"])
    R --> F(["FAULT"])
    R --> W(["WARNING"])
    R --> A(["ALARM"])
    A --> L["Latches until clean air for 30 s<br/>and someone acknowledges"]
    style A fill:#dc2f2f,color:#fff,stroke:#a91f22
    style W fill:#f08a24,color:#fff,stroke:#c86a10
    style N fill:#e7f4ea,stroke:#3a8a4f
    style I fill:#e6f1fb,stroke:#378add
    style F fill:#eee,stroke:#888
```

<details>
<summary><b>Exact thresholds and timers</b> (firmware v2.3.0)</summary>

| Rule | Trigger | Hold |
|---|---|---|
| Fire | any flame eye HIGH ≥ 150 ms of every 500 ms | 3 s |
| Evacuate | 3+ eyes at once | 1 s |
| Flammable gas (MQ-2) | +150 mV over clean air (+300 mV = instant) | 1.5 s |
| Soldering fumes (MQ-135) | +150 mV over clean air (+300 mV = instant) | 3 s |
| Dust | +300 mV (heavy at +800 mV) | 8 s |
| High humidity | ≥ 70 %RH | 60 s |
| Humid + crowded | ≥ 60 %RH and motion in ≥ 60 % of the last 2 min | 60 s |
| Heat | ≥ 40 °C | — |
| Warm-up | MQ sensors learn clean air | 60 s after power-on |

Tune them at the top of `firmware/ESP32/ESP32.ino`. `firmware/GasTest` shows the real rise of your sensors.
</details>

## Privacy by design

| Where | What is stored | Who can read it |
|---|---|---|
| HiveMQ public broker | AES-256-GCM ciphertext only | Nobody without the device key |
| Firestore `users/{uid}` | Device ID, broker URL, zone names, siren on/off | Only you (rules) |
| Firestore `users/{uid}/events` | Timestamp + **encrypted** level, reason and zone | Only you, and only with the device key |
| Your browser | The device key (this tab, or remembered if you tick the box) | Only you |
| GitHub / Vercel | No keys at all. `secrets.h` is git-ignored | — |

The Firebase web config in `firebase-config.js` is public by design — `firestore.rules` is what locks the data.

## Repository layout

```
index.html              ← the whole web app (landing + sign-in + dashboard), served by Vercel
firebase-config.js      ← paste your Firebase web config here
firestore.rules         ← owner-only security rules
firebase.json           ← lets `firebase deploy --only firestore:rules` find the rules
vercel.json             ← security headers
.vercelignore           ← only the website is served; firmware and docs stay on GitHub
firmware/
  ESP32/ESP32.ino       ← the real firmware
  ESP32/secrets.example.h ← copy to secrets.h, set your device ID and keys
  GasTest/  FlameTest/  SensorTest/  TriggerTest/   ← bench tests
docs/WIRING.md          ← pin map and power
DEPLOY.md               ← step-by-step: Firebase → GitHub → Vercel → ESP32
```

## Quick start

1. Wire it up — [docs/WIRING.md](docs/WIRING.md)
2. Copy `firmware/ESP32/secrets.example.h` → `secrets.h`, set your values, upload `firmware/ESP32`
3. Create the Firebase project, paste the config into `firebase-config.js`, publish `firestore.rules`
4. Push to GitHub, import into Vercel, add the Vercel domain to Firebase **Authorized domains**
5. Open the site → **Open dashboard** → sign in with your email, password and device key

Full walkthrough with every click: **[DEPLOY.md](DEPLOY.md)**.

<details>
<summary><b>Libraries</b></summary>

**ESP32 (Arduino IDE):** Arduino-ESP32 core 2.0.14+ or 3.x · TFT_eSPI · Adafruit DHT sensor library + Adafruit Unified Sensor · PubSubClient · ArduinoJson 7

**Web (CDN, no build step):** GSAP 3.12 + ScrollTrigger · Lenis · Chart.js 4 · mqtt.js 5 · Firebase JS SDK 13.4
</details>

---

<p align="center">Built by <b>Tahsan Masum Fahim</b> · EEE, Independent University Bangladesh · IUB Robotics Team</p>
