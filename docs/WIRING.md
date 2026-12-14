# RedX wiring — ESP32 DevKit V1 (30-pin)

All grounds go to one common GND. Analog sensors that run on 5 V go through a **10k + 10k divider** (output = half the sensor voltage), so the ESP32 pin never sees more than 2.5 V. The firmware multiplies back by `DIVIDER_SCALE = 2.0`.

## Pin map

| Function | ESP32 pin | Notes |
|---|---|---|
| MQ-2 (flammable gas) AO | GPIO 35 | via 10k + 10k divider. DO not connected |
| MQ-135 (soldering fumes) AO | GPIO 36 (VP) | via 10k + 10k divider. DO not connected |
| GP2Y1010 dust Vo | GPIO 34 | via 10k + 10k divider |
| GP2Y1010 dust LED | GPIO 25 | pulsed by the firmware (150 Ω + 220 µF on V-LED, as in the datasheet) |
| Flame D5 (far left) | GPIO 16 (RX2) | **D row** (outer), not the A row |
| Flame D4 | GPIO 32 | |
| Flame D3 (centre) | GPIO 33 | often misprinted "D2" on the board |
| Flame D2 | GPIO 26 | |
| Flame D1 (far right) | GPIO 27 | |
| HC-SR505 PIR OUT | GPIO 14 | PIR on 5 V, output is 3.3 V logic |
| DHT11 DATA | GPIO 13 | 10k pull-up to 3V3 if your module has none |
| Silence / ACK button | GPIO 15 | to GND, internal pull-up |
| Buzzer | GPIO 22 | through a transistor if it draws > 20 mA |
| Alarm LED | GPIO 4 | 330 Ω |
| Heartbeat LED | GPIO 2 | on-board LED |
| Exhaust-fan relay IN | GPIO 17 | relay module with its own driver |
| TFT ILI9341 CS / DC / MOSI / SCK | 5 / 21 / 23 / 18 | RST → EN |

## Power

| Rail | Feeds |
|---|---|
| 5 V (VIN / USB) | MQ-2, MQ-135 (heaters ≈ 150 mA each), PIR, relay module, dust sensor |
| 3V3 | Flame array, DHT11, TFT, LEDs |

Use a 5 V 2 A supply once both MQ heaters are connected. USB from a laptop can brown out.

## Check it

1. Upload `firmware/SensorTest` — every reading prints once a second.
2. Upload `firmware/GasTest` — MQ-2 / MQ-135 rise in mV, 4× a second, no delays.
3. Upload `firmware/FlameTest` — wire check per eye + live HIGH %. Any eye that says `NOT CONNECTED` has a loose wire or sits on the A row.
4. Upload `firmware/ESP32` — the real system. The Serial Monitor (115200) prints a full status block every 2 s.
