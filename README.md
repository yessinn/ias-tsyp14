# GPC Smart Depot — IEEE IAS TSYP14 Technical Challenge (Phase 2)

Prototype of a smart stock & depot system for **GPC (Green Power Company, Sfax)**, built for the IEEE IAS TSYP14 Technical Challenge.
It fixes real problems from GPC's warehouse: workers picking the wrong look-alike breaker, stock-outs found too late, and trucks leaving without a complete kit or approved delivery note.

One ESP32 runs the whole proof of concept:

| Part | What it does |
|---|---|
| **5×5 pick-to-light grid** (25 bins, A1–E5) | Lights the bins of a project in its ticket colour. Hand sensors on the look-alike breakers catch a **wrong pick** instantly. `find` shows where a product is, `map` shows stock health on the grid. |
| **Smart bin B2** (load cell) | Counts breakers by weight, checks the quantity picked, updates stock automatically. |
| **Stock alerts** | Low / out-of-stock notifications for all 25 products, shortage check when a project starts. |
| **Truck gate** (RFID + barrier) | Opens only if the kit is complete, the *bon de livraison* is approved, the truck is right and the driver rested ≥ 24 h. Lane sensors log departure / arrival times. |
| **Sound system** | A different sound per event, priorities, mute for non-critical sounds; optional voice messages on real hardware. |
| **MQTT** | Every event is published so the team's dashboard can follow live. |

---

## Repository

```
sketch/
  sketch.ino        ← the program (ESP32, Arduino)
  diagram.json      ← Wokwi wiring (all parts already connected)
  libraries.txt     ← libraries Wokwi installs automatically
  README.md         ← full details: grid map, demo script, sounds, RFID cards, MQTT topics
tools/
  install-gpc-tools.ps1   ← installs every tool on Windows in one go
```

---

## Option 1 — Try it in the browser (Wokwi, nothing to install)

1. Go to **https://wokwi.com** → sign in (free) → **New project** → **ESP32**.
2. For **each** of the 3 files below, open the tab with the same name in Wokwi, click inside it, press **Ctrl+A** then **Delete** so it is completely empty, and paste the content from this repo:
   - `sketch/sketch.ino` → tab **sketch.ino**
   - `sketch/diagram.json` → tab **diagram.json**
   - `sketch/libraries.txt` → create it: arrow ▾ next to the tabs → **New file…** → name it exactly `libraries.txt`
3. Press **▶**. The first compile can take ~1 minute (free build queue).
4. Use the **Serial Monitor** at the bottom as the stock manager's tablet: type `help`.

> ⚠️ If the Simulation panel stays black, `diagram.json` was pasted on top of Wokwi's default diagram. Ctrl+A → Delete → paste again: the file must end with `"dependencies": {}` and one `}`.

**Quick demo**

1. Click the load-cell (HX711) → set **1.50 kg** (= 10 breakers in bin B2).
2. Type `start A00003` → 8 bins light up in cyan.
3. Press the **B3** button (wrong look-alike breaker) → red blink + alarm.
4. Press **B1** → confirmed. Press **B2 bin**, set the load cell to **1.20 kg** (−2 pieces) → confirmed by weight.
5. Type `ok A1`, `ok C1`, `ok C2`, `ok C3`, `ok D1`, `ok E1` → **KIT READY**.
6. Click the RFID reader and tap **Yellow** (kit) + **Red** (truck) + **Blue** (driver) → **refused** (no bon de livraison).
7. Type `bl A00003`, tap the 3 cards again → **barrier opens** → press **Lane A** then **Lane B** → departure logged.

Full demo, grid map and every command: **[sketch/README.md](sketch/README.md)**.

---

## Option 2 — Run it on the real ESP32

### 1. Install the tools (Windows)
Open **PowerShell as administrator** (Start → type PowerShell → right-click → *Run as administrator*):

```powershell
Set-ExecutionPolicy -Scope Process Bypass -Force
& ".\tools\install-gpc-tools.ps1"      # run it from the repo folder
```

It installs the Arduino IDE, the ESP32 boards, all libraries, the CH9102X USB driver, the Mosquitto MQTT broker (+ firewall rule) and MQTT Explorer, then prints your laptop's IP address.

Prefer doing it by hand? Arduino IDE 2 → *File → Preferences → Additional Boards Manager URLs*:
`https://espressif.github.io/arduino-esp32/package_esp32_index.json` → *Boards Manager* → install **esp32 by Espressif Systems** → *Library Manager* → install the 7 libraries listed in `sketch/libraries.txt`.

### 2. Configure and upload
1. Open `sketch/sketch.ino` in the Arduino IDE.
2. At the top of the file, change:
   - `WIFI_SSID` / `WIFI_PASS` → your router (or travel router)
   - `MQTT_HOST` → the laptop's IP (from the script, or `ipconfig`) — or keep `broker.hivemq.com` for a quick test
   - `TOPIC_ROOT` → a unique name for your team
   - `SERPENTINE 1` if your LED rows are wired zig-zag
   - `USE_VOICE 1` only if the DFPlayer / MP3-TF-16P voice module is connected
3. *Tools → Board → esp32 → **ESP32 Dev Module***, pick the COM port, click **Upload**.
   If it says *Failed to connect*, hold the **BOOT** button on the ESP32 while it shows *Connecting…*.
4. Open the Serial Monitor at **115200** baud and type `help`.

Wiring, power and real-hardware notes are in **[sketch/README.md](sketch/README.md#real-hardware-notes)** (buttons become FC-51 IR sensors, LED strip and servo on their own 5 V supply, etc.).

### 3. Watch the messages
Open **MQTT Explorer** → connect to your broker (`localhost:1883`, or `broker.hivemq.com`) → open the `gpc-tsyp14` topic.
You can also send any tablet command as text to `gpc-tsyp14/cmd`.

---

## Tablet commands (Serial Monitor)

| Command | What it does |
|---|---|
| `list` | projects and their progress |
| `start A00003` | light the bins of a project (A00003, A00004, A00005) |
| `ok C1` | confirm a bin that has no hand sensor |
| `cancel` | stop the current pick |
| `find mc4` / `find D3` | light where a product is (white) |
| `map` | stock health on the grid (green / amber / red) |
| `stock` · `restock C3 50` | stock table · add stock to a bin |
| `bl A00003` | commercial lead approves the bon de livraison |
| `rest E09 30` | set a driver's rest hours |
| `mute` · `sounds` | mute non-critical sounds · play every sound |
| `tare` · `reset` | zero the empty bin scale · restart the demo |

---

## Working on it together

- Anyone can **view and download** this repo (it is public): green **Code** button → *Download ZIP*, or `git clone https://github.com/yessinn/ias-tsyp14`.
- To **push changes**, ask Yassine to add you as a collaborator (*Settings → Collaborators*). Then work on your own branch and open a Pull Request:
  ```bash
  git checkout -b my-change
  git add . && git commit -m "Describe the change"
  git push -u origin my-change
  ```
- Never commit real WiFi or broker passwords.
