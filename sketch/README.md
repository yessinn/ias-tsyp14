# GPC Smart Depot – Wokwi simulation v2 (5×5 grid + sound) — IEEE IAS TSYP14, Phase 2

## Run it
1. https://wokwi.com → New project → **ESP32**.
2. Replace `sketch.ino` and `diagram.json` with these files.
3. Add a new file named exactly `libraries.txt` and paste its content.
4. Press ▶. The Serial Monitor is the stock manager's "tablet" (type `help`).

## The storage grid (25 bins)
|   | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|
| **A** inverters | Inverter 3.6kW | Inverter 5kW | Inverter 8kW | Hybrid inv 5kW | Pump drive 4kW |
| **B** protection | DC breaker 16A ✋ | AC breaker 20A ✋⚖️ | AC breaker 32A ✋ | DC surge prot. | AC surge prot. |
| **C** cables | Solar cable M | Solar cable F | MC4 connectors | Earth cable | AC cable 3G6 |
| **D** mounting | Breaker box | Inverter box | Rail 4.2m | Mid clamps | End clamps |
| **E** consumables | Cable ties | Cable lugs | Heat shrink | Earth rod | Smart meter |

✋ = hand sensor (the look-alike breakers) · ⚖️ = smart bin on the load cell

## Demo script (≈3–4 min)
1. Click the HX711 → set **1.50 kg** = 10 breakers in bin B2.
2. `start A00003` → 8 bins light **cyan**; the OLED shows bin + quantity.
3. Press **B3** (wrong look-alike breaker) → bin blinks red + "wrong bin" sound.
4. Press **B1** → confirmed. Press **B2 bin**, then lower the HX711 to **1.20 kg** (−2) → confirmed by weight.
5. `ok A1`, `ok C1`, `ok C2`, `ok C3`, `ok D1`, `ok E1` → KIT READY (55 %) + melody.
6. `map` → the whole grid shows stock health (green / amber / red).
7. `start A00004` → finish it with `ok …` and the **B1/B3** buttons → B5 and D2 drop below minimum → LOW STOCK notifications.
8. `find mc4` → MC4 bin blinks white (helps a new worker find things).
9. Gate: tap **Yellow + Red + Blue** → REFUSED (no bon de livraison). `bl A00003`, then **Yellow + Red + Key fob** → REFUSED (driver rested 10 h). **Yellow + Red + Blue** → barrier opens.
10. **Lane A** then **Lane B** within 15 s → DEPARTURE with time (85 %). Lane A→B with the barrier closed = alarm.

## Sound system
Each event has its own sound, so the worker knows what happened without looking:

| Event | Buzzer pattern | Priority | Critical (plays when muted) | Voice file |
|---|---|---|---|---|
| New pick list | 1 short chirp | 1 | no | 0001.mp3 |
| Pick OK | tiny chirp | 1 | no | – |
| Kit ready | 3 rising notes | 2 | no | 0002.mp3 |
| Check quantity | 2 beeps | 2 | no | 0003.mp3 |
| Low / out of stock | 2 beeps + low tone | 3 | no | 0004.mp3 |
| Exit authorised | 2 rising tones | 2 | no | 0005.mp3 |
| Exit refused | 3 falling tones | 3 | **yes** | 0006.mp3 |
| Wrong bin | 3 long low buzzes | 4 | **yes** | 0007.mp3 |
| Unauthorised exit | siren 2.5 s | 5 | **yes** | 0008.mp3 |

- A sound never cuts a more important one. `mute` silences everything except critical alarms. `sounds` plays them all (handy to present).
- **Voice (real hardware):** MP3-TF-16P / DFPlayer Mini + small speaker. Put files `0001.mp3`…`0008.mp3` in a folder `/mp3` on a FAT32 microSD. Record short messages (2–3 s) in the language the GPC workers use, Tunisian Arabic or French — e.g. "Mauvais casier, prenez dans le casier allumé", "Stock bas", "Sortie refusée". Set `USE_VOICE 1`. Wire module **RX ← ESP32 TX pin through 1 kΩ**, VCC 5 V, GND, SPK1/SPK2 → speaker.
- ⚠️ In this all-in-one sketch the only free pin is GPIO12, a boot-strapping pin: on a real board use the shelf ESP32 (separate node) and a normal pin for `PIN_VOICE_TX`.

## RFID cards in Wokwi
| Card | Means |
|---|---|
| Blue 01:02:03:04 | E07 driver (rested 30 h) |
| Key fob C0:FF:EE:99 | E09 driver (rested 10 h) |
| Green 11:22:33:44 | E08 installer |
| Yellow 55:66:77:88 | Kit tag A00003 |
| NFC 04:11:22:33:44:55:66 | Kit tag A00004 |
| Red AA:BB:CC:DD | Truck V04 |

## MQTT (optional, `USE_WIFI 1`)
`broker.hivemq.com`, root topic `gpc-tsyp14` (change `TOPIC_ROOT`). Published: `w2/pick`, `w2/wrong_pick`, `w2/hand`,
`stock/level/<bin>` (retained), `stock/alert`, `gate/scan`, `gate/decision`, `gate/lane`, `project/progress`, `notify`, `sound`, `status`.
Send any tablet command as text to `gpc-tsyp14/cmd`.

## Real hardware notes
- **25-LED grid:** WS2812B strip cut into 5 rows of 5, wired zig-zag → set `SERPENTINE 1`. The LEDs on a 60/m strip are only 1.7 cm apart, so for real bins cut between LEDs and extend with 3 wires (5V, DIN, GND), or use a pre-wired WS2811 12 mm pixel string.
- Power: 25 LEDs at the sketch's 30 % brightness stay well under 1 A; use a separate 5 V 2 A supply, grounds joined, 330 Ω on DIN, 1000 µF across the strip input.
- Push buttons = FC-51 IR sensors (active LOW, powered from 3.3 V).
- Buzzer through a 2N2222 + 1 kΩ.
- The real build splits shelf, bin and gate across separate ESP32s (N1/N2/N3); this sketch puts everything on one board for the simulation.
- Empty bin B2 at power-up (the scale tares at boot), or type `tare`.
