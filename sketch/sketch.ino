/*
  ============================================================================
  GPC Smart Depot — all-in-one Wokwi proof of concept   (v2: 5x5 grid + sound)
  IEEE IAS TSYP14 Technical Challenge, Phase 2 (GPC, Sfax)
  ============================================================================
  One ESP32 simulates the prototype:

   1. PICK-TO-LIGHT STORAGE GRID: 5 rows (A..E) x 5 columns (1..5) = 25 bins
      - one WS2812 LED per bin, lit in the project's ticket colour
      - hand sensors on the 3 look-alike breakers (B1, B2, B3)
        -> lit bin = auto-confirm, unlit bin = WRONG PICK alarm
      - "find" lights where a product is, "map" shows stock health
        (green ok / amber low / red empty) on the whole grid
      - stock table for all 25 products, low-stock alerts, shortage check

   2. SMART BIN B2 (AC breaker 20A) on an HX711 load cell
      - counts items by weight and checks the quantity picked

   3. TRUCK GATE: RFID (driver + kit + truck), rules, servo barrier,
      2 lane sensors (OUT / IN + time), tower light

   4. SOUND SYSTEM: one sound per event type, priorities, mute for
      non-critical sounds; optional DFPlayer voice messages on real hardware

  The Serial Monitor is the stock manager's tablet (type "help").
  Events are published over MQTT for the team's dashboard.
  In Wokwi the IR sensors are push buttons (press = hand / truck detected).
  ============================================================================
*/

// Set to 0 to run fully offline (then the PubSubClient library is not needed)
#define USE_WIFI 1
// Set to 1 on real hardware with a DFPlayer Mini / MP3-TF-16P voice module
// (Wokwi has no DFPlayer part, so keep 0 in the simulator)
#define USE_VOICE 0
// Real LED strips are usually wired in a zig-zag: row 1 left->right,
// row 2 right->left... Set to 1 for that. Wokwi's matrix is not zig-zag.
#define SERPENTINE 0

#if USE_WIFI
#include <WiFi.h>
#include <PubSubClient.h>
#endif
#include <SPI.h>
#include <MFRC522.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_NeoPixel.h>
#include <HX711.h>
#include <ESP32Servo.h>
#include <time.h>

// ----------------------------------------------------------------------------
// Configuration
// ----------------------------------------------------------------------------
const char* WIFI_SSID  = "Wokwi-GUEST";
const char* WIFI_PASS  = "";
const char* MQTT_HOST  = "broker.hivemq.com";
const uint16_t MQTT_PORT = 1883;
const char* TOPIC_ROOT = "gpc-tsyp14";  // change to something unique for your team
const long  TZ_OFFSET_S = 3600;         // Tunisia = UTC+1

// ----------------------------------------------------------------------------
// Pins (ESP32 DevKit V1)
// ----------------------------------------------------------------------------
const int PIN_STRIP     = 13;
const int PIN_SERVO     = 14;
const int PIN_BUZZER    = 32;
const int PIN_LED_GREEN = 25;
const int PIN_LED_AMBER = 27;
const int PIN_LED_RED   = 26;
const int PIN_HX_DT     = 16;
const int PIN_HX_SCK    = 17;
const int PIN_RFID_SS   = 5;
const int PIN_RFID_RST  = 4;
const int PIN_SPI_SCK   = 18;
const int PIN_SPI_MISO  = 19;
const int PIN_SPI_MOSI  = 23;
const int PIN_LANE_A    = 34;  // inside (warehouse side), input-only: external pull-up
const int PIN_LANE_B    = 35;  // outside (road side),     input-only: external pull-up
const int PIN_VOICE_TX  = 12;  // only used if USE_VOICE = 1 (see the note in README)
// OLED: SDA = 21, SCL = 22 (default I2C)

// ----------------------------------------------------------------------------
// Storage grid: 5 rows A..E x 5 columns 1..5. Slot number = row*5 + col (1..25)
// ----------------------------------------------------------------------------
const int GRID_ROWS = 5;
const int GRID_COLS = 5;
const int NUM_SLOTS = GRID_ROWS * GRID_COLS;

const char* PRODUCT[NUM_SLOTS + 1] = {
  "",
  // Row A: inverters & drives
  "Inverter 3.6kW", "Inverter 5kW", "Inverter 8kW", "Hybrid inv 5kW", "Pump drive 4kW",
  // Row B: protection (B1..B3 look alike!)
  "DC breaker 16A", "AC breaker 20A", "AC breaker 32A", "DC surge prot.", "AC surge prot.",
  // Row C: cables & connectors
  "Solar cable M", "Solar cable F", "MC4 connectors", "Earth cable", "AC cable 3G6",
  // Row D: boxes & mounting
  "Breaker box", "Inverter box", "Rail 4.2m", "Mid clamps", "End clamps",
  // Row E: consumables & accessories
  "Cable ties", "Cable lugs", "Heat shrink", "Earth rod", "Smart meter"
};

int STOCK[NUM_SLOTS + 1] = {
  0,
  6, 3, 2, 3, 2,
  15, 0, 12, 8, 3,        // B2 is measured by the smart bin
  10, 10, 50, 6, 5,
  5, 2, 30, 80, 40,
  200, 100, 60, 6, 4
};
const int MIN_STOCK[NUM_SLOTS + 1] = {
  0,
  1, 1, 1, 1, 1,
  4, 4, 4, 2, 2,
  3, 3, 10, 2, 2,
  2, 1, 6, 20, 10,
  50, 20, 15, 2, 1
};
bool lowSent[NUM_SLOTS + 1];

struct SlotSensor { uint8_t slot; uint8_t pin; int last; unsigned long t; };
SlotSensor SENSORS[] = {
  {6, 33, HIGH, 0},   // B1 DC breaker 16A
  {7, 15, HIGH, 0},   // B2 AC breaker 20A (smart bin)
  {8,  2, HIGH, 0},   // B3 AC breaker 32A
};
const int NUM_SENSORS = sizeof(SENSORS) / sizeof(SENSORS[0]);

// Smart bin
const int   BIN_SLOT     = 7;       // B2
const float UNIT_GRAMS   = 150.0f;  // weight of one AC breaker 20A
const float HX_SCALE     = 0.42f;   // Wokwi 5 kg cell: 2100 raw = 5000 g

// ----------------------------------------------------------------------------
// Projects (the stock manager only sees the project ID, no client data)
// ----------------------------------------------------------------------------
struct PickLine { uint8_t slot; uint8_t qty; bool picked; uint8_t taken; };

struct Project {
  const char* id;
  uint32_t    color;      // 0xRRGGBB, same colour as the printed ticket
  const char* colorName;
  const char* truck;      // assigned vehicle
  PickLine    lines[8];
  uint8_t     n;
  bool        started;
  bool        kitDone;
  bool        blApproved;
  bool        departed;
  char        departedAt[12];
};

// slots: A1=1 ... A5=5, B1=6 ... B5=10, C1=11 ... C5=15, D1=16 ... D5=20, E1=21 ... E5=25
Project PROJECTS[] = {
  {"A00003", 0x00C8C8, "cyan", "V04",       // residential 3.6 kW
   {{1,1,false,0},{6,2,false,0},{7,2,false,0},{11,2,false,0},{12,2,false,0},
    {13,4,false,0},{16,1,false,0},{21,10,false,0}},
   8, false, false, false, false, ""},
  {"A00004", 0x9600FF, "purple", "V04",     // residential 5 kW
   {{2,1,false,0},{8,2,false,0},{6,2,false,0},{10,1,false,0},{14,1,false,0},
    {17,1,false,0},{18,4,false,0},{22,6,false,0}},
   8, false, false, false, false, ""},
  {"A00005", 0xFF7800, "orange", "V04",     // solar pumping
   {{5,1,false,0},{9,1,false,0},{15,1,false,0},{24,1,false,0},{11,2,false,0},
    {12,2,false,0},{13,4,false,0}},
   7, false, false, false, false, ""},
};
const int NUM_PROJECTS = sizeof(PROJECTS) / sizeof(PROJECTS[0]);

// ----------------------------------------------------------------------------
// RFID tags (Wokwi's MFRC522 offers these 6 cards)
// ----------------------------------------------------------------------------
enum TagKind { TAG_EMPLOYEE, TAG_VEHICLE, TAG_KIT };

struct Tag {
  const char* uid;
  TagKind     kind;
  const char* ref;
  const char* label;
  bool        isDriver;
  int         restHours;   // hours since the end of the last trip
};

Tag TAGS[] = {
  {"01:02:03:04",          TAG_EMPLOYEE, "E07",    "E07 driver",     true,  30}, // Blue card
  {"11:22:33:44",          TAG_EMPLOYEE, "E08",    "E08 installer",  false, 30}, // Green card
  {"C0:FF:EE:99",          TAG_EMPLOYEE, "E09",    "E09 driver",     true,  10}, // Key fob
  {"55:66:77:88",          TAG_KIT,      "A00003", "Kit A00003",     false, 0},  // Yellow card
  {"04:11:22:33:44:55:66", TAG_KIT,      "A00004", "Kit A00004",     false, 0},  // NFC tag
  {"AA:BB:CC:DD",          TAG_VEHICLE,  "V04",    "Truck V04",      false, 0},  // Red card
};
const int NUM_TAGS = sizeof(TAGS) / sizeof(TAGS[0]);

// ----------------------------------------------------------------------------
// Sound system: one pattern per event, priorities, mute for non-critical
// ----------------------------------------------------------------------------
enum SoundEvt {
  SND_INFO, SND_OK, SND_KIT_READY, SND_WARN, SND_LOW_STOCK,
  SND_GATE_OK, SND_GATE_REFUSED, SND_WRONG_PICK, SND_ALARM, SND_COUNT
};
struct Note { uint16_t freq; uint16_t ms; };   // freq 0 = silence, ms 0 = end

const Note PAT_INFO[]    = {{1800, 60}, {0, 0}};
const Note PAT_OK[]      = {{2200, 70}, {0, 0}};
const Note PAT_KIT[]     = {{1500, 120}, {0, 40}, {1900, 120}, {0, 40}, {2400, 260}, {0, 0}};
const Note PAT_WARN[]    = {{1000, 180}, {0, 100}, {1000, 180}, {0, 0}};
const Note PAT_LOW[]     = {{1200, 150}, {0, 100}, {1200, 150}, {0, 100}, {900, 400}, {0, 0}};
const Note PAT_GATE_OK[] = {{1600, 150}, {2400, 260}, {0, 0}};
const Note PAT_REFUSED[] = {{900, 250}, {600, 250}, {400, 500}, {0, 0}};
const Note PAT_WRONG[]   = {{350, 400}, {0, 150}, {350, 400}, {0, 150}, {350, 600}, {0, 0}};
const Note PAT_ALARM[]   = {{1400, 250}, {900, 250}, {1400, 250}, {900, 250}, {1400, 250}, {900, 250},
                            {1400, 250}, {900, 250}, {1400, 250}, {900, 250}, {0, 0}};

struct SoundDef {
  const Note* pattern;
  uint8_t     priority;   // a sound never cuts a more important one
  bool        critical;   // plays even when muted
  uint8_t     voiceTrack; // DFPlayer file 000N.mp3 (0 = no voice)
  const char* name;
};

const SoundDef SOUNDS[SND_COUNT] = {
  {PAT_INFO,    1, false, 1, "new pick list"},
  {PAT_OK,      1, false, 0, "pick ok"},
  {PAT_KIT,     2, false, 2, "kit ready"},
  {PAT_WARN,    2, false, 3, "check quantity"},
  {PAT_LOW,     3, false, 4, "low stock"},
  {PAT_GATE_OK, 2, false, 5, "exit authorised"},
  {PAT_REFUSED, 3, true,  6, "exit refused"},
  {PAT_WRONG,   4, true,  7, "wrong bin"},
  {PAT_ALARM,   5, true,  8, "unauthorised exit"},
};

// ----------------------------------------------------------------------------
// Hardware objects
// ----------------------------------------------------------------------------
Adafruit_NeoPixel strip(NUM_SLOTS, PIN_STRIP, NEO_GRB + NEO_KHZ800);
Adafruit_SSD1306  display(128, 64, &Wire, -1);
HX711             scale;
MFRC522           rfid(PIN_RFID_SS, PIN_RFID_RST);
Servo             barrier;
#if USE_WIFI
WiFiClient        wifiClient;
PubSubClient      mqtt(wifiClient);
#endif

// ----------------------------------------------------------------------------
// State
// ----------------------------------------------------------------------------
Project* active = nullptr;          // project being picked

int  binCount = -1;                 // smart-bin stock (pieces)
int  pendingCount = -1;
uint8_t pendingReads = 0;
bool stockArmed = false;            // no bin alert before it is first filled
unsigned long lastScaleRead = 0;

int  wrongSlot = 0;                 // bin blinking red after a wrong pick
unsigned long wrongUntil = 0;
int  mispicksPrevented = 0;
int  findSlot = 0;                  // bin blinking white after "find"
unsigned long findUntil = 0;
unsigned long mapUntil = 0;         // stock-health view on the grid

int  towerFlash = 0;                // 0 green, 1 amber, 2 red
unsigned long towerFlashUntil = 0;

unsigned long msgUntil = 0;         // OLED message pinned until
unsigned long lastIdleDraw = 0;
unsigned long lastStripDraw = 0;

const Note* sndPattern = nullptr;   // sound sequencer
uint8_t sndIndex = 0;
uint8_t sndPriority = 0;
unsigned long sndNoteEnd = 0;
bool muted = false;

struct GateSession { int driver; int kit; int truck; unsigned long started; };
GateSession gs = {-1, -1, -1, 0};
Project* gateOpenFor = nullptr;
int gateDriver = -1;
unsigned long gateOpenUntil = 0;
unsigned long barrierCloseAt = 0;
bool barrierOpen = false;

char laneFirst = 0;
unsigned long laneT = 0;
int laneLastA = HIGH, laneLastB = HIGH;
unsigned long laneDebA = 0, laneDebB = 0;

char lastUid[32] = "";
unsigned long lastUidT = 0;
unsigned long lastRfidPoll = 0;

String serialBuf;
unsigned long serialLastChar = 0;

unsigned long lastMqttTry = 0;

// ----------------------------------------------------------------------------
// Prototypes (written by hand so default arguments stay in one place)
// ----------------------------------------------------------------------------
String   ts();
void     logLine(const String& msg);
void     notify(const char* who, const String& msg);
void     pub(const char* sub, const String& json, bool retain = false);
String   slotName(int slot);
int      parseSlot(const String& s);
int      pixelIndex(int slot);
int      stockOf(int slot);
void     oledMsg(const String& l1, const String& l2 = "", const String& l3 = "",
                 const String& l4 = "", const String& l5 = "", unsigned long ms = 3500);
void     drawIdle();
void     renderStrip();
void     renderTower();
int      baseTowerState();
void     flashTower(int state, unsigned long ms);
void     playSound(SoundEvt e);
void     updateSound();
void     voicePlay(uint8_t track);
void     voiceVolume(uint8_t vol);
Project* findProject(const String& id);
PickLine* findLine(Project& p, int slot);
int      progressOf(const Project& p);
int      pickedCount(const Project& p);
void     startPicking(Project& p);
void     markPicked(PickLine& l, const char* how);
void     checkKitDone();
void     wrongPick(int slot, const String& why);
void     onHandIn(int slot);
void     pollSensors();
void     pollScale();
void     onBinRemoved(int n);
void     onBinAdded(int n);
void     checkStock(int slot);
void     publishStock(int slot);
void     findProduct(const String& what);
void     printStock();
void     pollRfid();
void     onScan(const char* uid);
int      findTag(const char* uid);
void     resetGateSession();
void     showGateSession();
void     evaluateGate();
void     openBarrier();
void     closeBarrier();
void     pollLane();
void     onLane(char which);
void     onTruckOut();
void     onTruckIn();
void     pollSerial();
void     handleCommand(String line);
void     printHelp();
void     printStatus();
void     resetDemo();
void     connectWifi();
void     ensureMqtt();
void     onMqtt(char* topic, byte* payload, unsigned int len);

// ============================================================================
// Setup / loop
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(200);

  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_AMBER, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  for (int i = 0; i < NUM_SENSORS; i++) pinMode(SENSORS[i].pin, INPUT_PULLUP);
  pinMode(PIN_LANE_A, INPUT);   // GPIO34/35 have no internal pull-up
  pinMode(PIN_LANE_B, INPUT);

  strip.begin();
  strip.setBrightness(80);      // ~30 %: enough to see, keeps current low
  strip.clear();
  strip.show();

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED not found");
  }
  display.setTextColor(SSD1306_WHITE);
  oledMsg("GPC Smart Depot", "IEEE IAS TSYP14", "5x5 storage grid", "Booting...", "", 1500);

  SPI.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, PIN_RFID_SS);
  rfid.PCD_Init();

  scale.begin(PIN_HX_DT, PIN_HX_SCK);
  scale.set_scale(HX_SCALE);
  scale.tare();                 // the bin must be EMPTY at power-up

  ESP32PWM::allocateTimer(0);
  barrier.setPeriodHertz(50);
  barrier.attach(PIN_SERVO, 500, 2400);
  barrier.write(0);             // closed

#if USE_VOICE
  Serial1.begin(9600, SERIAL_8N1, -1, PIN_VOICE_TX);
  delay(500);
  voiceVolume(22);              // 0..30
#endif

#if USE_WIFI
  connectWifi();
#endif

  // boot animation: sweep the grid once
  for (int s = 1; s <= NUM_SLOTS; s++) {
    strip.setPixelColor(pixelIndex(s), 0x003020);
    strip.show();
    delay(25);
  }
  strip.clear();
  strip.show();

  printHelp();
  logLine("System ready. Put 1.50 kg on the HX711 (10 breakers in B2), then type: start A00003");
  playSound(SND_INFO);
}

void loop() {
#if USE_WIFI
  ensureMqtt();
  mqtt.loop();
#endif
  pollSerial();
  pollSensors();
  pollScale();
  pollRfid();
  pollLane();
  updateSound();

  unsigned long now = millis();

  // gate timers
  if (gateOpenFor && now > gateOpenUntil) {
    logLine("Exit window expired, barrier closed");
    gateOpenFor = nullptr;
    closeBarrier();
  }
  if (barrierCloseAt && now > barrierCloseAt) {
    barrierCloseAt = 0;
    closeBarrier();
  }
  if (gs.started && now - gs.started > 30000) {
    logLine("Gate: scan session timed out");
    resetGateSession();
  }

  if (now - lastStripDraw > 50) { lastStripDraw = now; renderStrip(); }
  renderTower();
  if (now > msgUntil && now - lastIdleDraw > 500) { lastIdleDraw = now; drawIdle(); }
}

// ============================================================================
// Helpers: time, log, MQTT, grid addressing
// ============================================================================
String ts() {
  char b[24];
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm t;
    localtime_r(&now, &t);
    strftime(b, sizeof(b), "%H:%M:%S", &t);
  } else {
    unsigned long s = millis() / 1000;
    snprintf(b, sizeof(b), "T+%02lu:%02lu", s / 60, s % 60);
  }
  return String(b);
}

void logLine(const String& msg) {
  Serial.print("[");
  Serial.print(ts());
  Serial.print("] ");
  Serial.println(msg);
}

void notify(const char* who, const String& msg) {
  Serial.print(">>> NOTIFICATION to ");
  Serial.print(who);
  Serial.print(": ");
  Serial.println(msg);
  pub("notify", String("{\"to\":\"") + who + "\",\"msg\":\"" + msg + "\",\"ts\":\"" + ts() + "\"}");
}

void pub(const char* sub, const String& json, bool retain) {
#if USE_WIFI
  if (!mqtt.connected()) return;
  String topic = String(TOPIC_ROOT) + "/" + sub;
  mqtt.publish(topic.c_str(), json.c_str(), retain);
#endif
}

// slot 1..25 -> "A1".."E5"
String slotName(int slot) {
  if (slot < 1 || slot > NUM_SLOTS) return String("?");
  char b[4];
  b[0] = 'A' + (slot - 1) / GRID_COLS;
  b[1] = '1' + (slot - 1) % GRID_COLS;
  b[2] = 0;
  return String(b);
}

// "B2" or "7" -> 7, anything else -> 0
int parseSlot(const String& s) {
  if (s.length() == 2) {
    char r = s.charAt(0), c = s.charAt(1);
    if (r >= 'A' && r < 'A' + GRID_ROWS && c >= '1' && c < '1' + GRID_COLS)
      return (r - 'A') * GRID_COLS + (c - '1') + 1;
  }
  int n = s.toInt();
  return (n >= 1 && n <= NUM_SLOTS) ? n : 0;
}

int pixelIndex(int slot) {
  int r = (slot - 1) / GRID_COLS;
  int c = (slot - 1) % GRID_COLS;
#if SERPENTINE
  if (r % 2) c = GRID_COLS - 1 - c;
#endif
  return r * GRID_COLS + c;
}

int stockOf(int slot) {
  if (slot == BIN_SLOT) return binCount < 0 ? 0 : binCount;
  return STOCK[slot];
}

// ============================================================================
// OLED, LED grid, tower light
// ============================================================================
void oledMsg(const String& l1, const String& l2, const String& l3,
             const String& l4, const String& l5, unsigned long ms) {
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(l1);
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);
  display.setCursor(0, 14);
  display.println(l2);
  display.println(l3);
  display.println(l4);
  display.println(l5);
  display.display();
  msgUntil = millis() + ms;
}

void drawIdle() {
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("GPC Smart Depot");
  if (muted) display.print(" [M]");
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);
  display.setCursor(0, 14);
  if (active) {
    display.print("Pick ");
    display.print(active->id);
    display.print("  ");
    display.print(progressOf(*active));
    display.println("%");
    int shown = 0;
    for (int i = 0; i < active->n && shown < 4; i++) {
      PickLine& l = active->lines[i];
      if (l.picked) continue;
      display.print(slotName(l.slot));
      display.print(" x");
      display.print(l.qty);
      display.print(" ");
      display.println(PRODUCT[l.slot]);
      shown++;
    }
  } else {
    display.println("No active pick");
    display.println("Tablet: start A00003");
    display.println("find / map / stock");
  }
  display.setCursor(0, 56);
  display.print("Bin B2: ");
  if (binCount < 0) display.print("--");
  else display.print(binCount);
  display.print(" pcs");
  if (stockArmed && binCount >= 0 && binCount <= MIN_STOCK[BIN_SLOT]) display.print(" LOW");
  display.display();
}

void renderStrip() {
  unsigned long now = millis();
  bool blinkFast = (now / 200) % 2;
  bool blinkSlow = (now / 400) % 2;
  for (int s = 1; s <= NUM_SLOTS; s++) {
    uint32_t c = 0;
    if (now < mapUntil) {
      int st = stockOf(s);
      if (st <= 0) c = 0xFF0000;                       // empty
      else if (st <= MIN_STOCK[s]) c = 0xFF8C00;       // low
      else c = 0x00A000;                               // ok
    } else if (active) {
      PickLine* l = findLine(*active, s);
      if (l && !l->picked) c = active->color;
    }
    if (findSlot == s && now < findUntil) c = blinkSlow ? 0xFFFFFF : 0;
    if (wrongSlot == s && now < wrongUntil) c = blinkFast ? 0xFF0000 : 0;
    strip.setPixelColor(pixelIndex(s), c);
  }
  strip.show();
}

int baseTowerState() {
  bool anyEmpty = false, anyLow = false;
  for (int s = 1; s <= NUM_SLOTS; s++) {
    if (s == BIN_SLOT && !stockArmed) continue;
    int st = stockOf(s);
    if (st <= 0) anyEmpty = true;
    else if (st <= MIN_STOCK[s]) anyLow = true;
  }
  if (anyEmpty) return 2;
  if (anyLow) return 1;
  return 0;
}

void flashTower(int state, unsigned long ms) {
  towerFlash = state;
  towerFlashUntil = millis() + ms;
}

void renderTower() {
  int st = (millis() < towerFlashUntil) ? towerFlash : baseTowerState();
  digitalWrite(PIN_LED_GREEN, st == 0 ? HIGH : LOW);
  digitalWrite(PIN_LED_AMBER, st == 1 ? HIGH : LOW);
  digitalWrite(PIN_LED_RED,   st == 2 ? HIGH : LOW);
}

// ============================================================================
// Sound system
// ============================================================================
void playSound(SoundEvt e) {
  const SoundDef& d = SOUNDS[e];
  if (muted && !d.critical) return;
  if (sndPattern && d.priority < sndPriority) return;   // keep the more important sound
  sndPattern = d.pattern;
  sndIndex = 0;
  sndPriority = d.priority;
  sndNoteEnd = 0;
  pub("sound", String("{\"event\":\"") + d.name + "\"}");
#if USE_VOICE
  if (d.voiceTrack) voicePlay(d.voiceTrack);
#endif
}

void updateSound() {
  if (!sndPattern || millis() < sndNoteEnd) return;
  Note n = sndPattern[sndIndex];
  if (n.ms == 0) {
    noTone(PIN_BUZZER);
    sndPattern = nullptr;
    sndPriority = 0;
    return;
  }
  if (n.freq) tone(PIN_BUZZER, n.freq, n.ms);
  else noTone(PIN_BUZZER);
  sndNoteEnd = millis() + n.ms;
  sndIndex++;
}

// DFPlayer Mini serial protocol (no extra library needed)
void dfCommand(uint8_t cmd, uint16_t param) {
#if USE_VOICE
  uint8_t f[10] = {0x7E, 0xFF, 0x06, cmd, 0x00, (uint8_t)(param >> 8), (uint8_t)(param & 0xFF), 0, 0, 0xEF};
  uint16_t sum = 0;
  for (int i = 1; i < 7; i++) sum += f[i];
  sum = 0 - sum;
  f[7] = sum >> 8;
  f[8] = sum & 0xFF;
  Serial1.write(f, 10);
#endif
}
void voicePlay(uint8_t track) { dfCommand(0x12, track); }   // plays /mp3/000N.mp3
void voiceVolume(uint8_t vol) { dfCommand(0x06, vol); }

// ============================================================================
// Projects and picking
// ============================================================================
Project* findProject(const String& id) {
  for (int i = 0; i < NUM_PROJECTS; i++)
    if (id.equalsIgnoreCase(PROJECTS[i].id)) return &PROJECTS[i];
  return nullptr;
}

PickLine* findLine(Project& p, int slot) {
  for (int i = 0; i < p.n; i++)
    if (p.lines[i].slot == slot) return &p.lines[i];
  return nullptr;
}

int pickedCount(const Project& p) {
  int c = 0;
  for (int i = 0; i < p.n; i++) if (p.lines[i].picked) c++;
  return c;
}

// Progress steps from Chedly's workflow
int progressOf(const Project& p) {
  if (p.departed) return 85;
  if (p.kitDone && p.blApproved) return 70;
  if (p.kitDone) return 55;
  if (p.started) return 5 + (45 * pickedCount(p)) / p.n;
  return 0;
}

void startPicking(Project& p) {
  if (active && active != &p) {
    logLine(String("Finish or cancel ") + active->id + " first");
    return;
  }
  if (p.kitDone) {
    logLine(String(p.id) + " kit is already complete");
    return;
  }
  active = &p;
  p.started = true;
  mapUntil = 0;
  for (int i = 0; i < p.n; i++) {
    p.lines[i].picked = false;
    p.lines[i].taken = 0;
  }
  logLine(String("Picking started for ") + p.id + " (" + p.colorName + " ticket)");
  String shortage = "";
  for (int i = 0; i < p.n; i++) {
    int s = p.lines[i].slot;
    Serial.printf("   %s  x%-3d %-16s stock %d%s\n", slotName(s).c_str(), p.lines[i].qty, PRODUCT[s],
                  stockOf(s), s == BIN_SLOT ? "  (smart bin: checked by weight)" : "");
    if (stockOf(s) < p.lines[i].qty)
      shortage += slotName(s) + " " + PRODUCT[s] + " (have " + stockOf(s) + ", need " + p.lines[i].qty + ") ";
  }
  notify("stock manager", String("Prepare kit ") + p.id + ", " + p.n + " bins, " + p.colorName + " lights");
  if (shortage.length()) {
    notify("purchasing + project manager", String("SHORTAGE for ") + p.id + ": " + shortage);
    playSound(SND_LOW_STOCK);
  } else {
    playSound(SND_INFO);
  }
  pub("project/progress", String("{\"id\":\"") + p.id + "\",\"progress\":" + progressOf(p) + ",\"state\":\"picking\"}");
  oledMsg(String("Pick ") + p.id, String(p.n) + " bins, " + p.colorName,
          "Take items from", "lit bins only", shortage.length() ? "!! SHORTAGE !!" : "", 2500);
}

void markPicked(PickLine& l, const char* how) {
  l.picked = true;
  if (l.slot != BIN_SLOT) {                       // the bin is counted by its scale
    STOCK[l.slot] = max(0, STOCK[l.slot] - (int)l.qty);
  }
  logLine(String("OK ") + slotName(l.slot) + " x" + l.qty + " " + PRODUCT[l.slot] + " (" + how +
          ")  stock left " + stockOf(l.slot));
  pub("w2/pick", String("{\"project\":\"") + active->id + "\",\"bin\":\"" + slotName(l.slot) +
                 "\",\"qty\":" + l.qty + ",\"how\":\"" + how + "\",\"ts\":\"" + ts() + "\"}");
  oledMsg(String("OK ") + slotName(l.slot), String("x") + l.qty + " " + PRODUCT[l.slot],
          String(pickedCount(*active)) + "/" + active->n + " bins done", "", "", 1500);
  playSound(SND_OK);
  if (l.slot != BIN_SLOT) { publishStock(l.slot); checkStock(l.slot); }
  checkKitDone();
}

void checkKitDone() {
  if (!active) return;
  if (pickedCount(*active) < active->n) return;
  Project& p = *active;
  p.kitDone = true;
  active = nullptr;
  logLine(String("KIT COMPLETE ") + p.id + " -> " + progressOf(p) + "%");
  notify("project manager", String("Kit ") + p.id + " ready (" + progressOf(p) + "%). Waiting for bon de livraison.");
  pub("project/progress", String("{\"id\":\"") + p.id + "\",\"progress\":" + progressOf(p) + ",\"state\":\"kit_ready\"}");
  oledMsg(String("KIT READY ") + p.id, String(progressOf(p)) + "% - print ticket",
          "Stick " + String(p.colorName) + " label", "Next: bon de", "livraison approval", 4000);
  flashTower(0, 2000);
  playSound(SND_KIT_READY);
}

void wrongPick(int slot, const String& why) {
  wrongSlot = slot;
  wrongUntil = millis() + 3000;
  mispicksPrevented++;
  logLine(String("WRONG PICK prevented at ") + slotName(slot) + " (" + PRODUCT[slot] + "): " + why +
          "  [total prevented: " + mispicksPrevented + "]");
  pub("w2/wrong_pick", String("{\"bin\":\"") + slotName(slot) + "\",\"product\":\"" + PRODUCT[slot] +
                       "\",\"project\":\"" + (active ? active->id : "none") + "\",\"ts\":\"" + ts() + "\"}");
  oledMsg("!! WRONG BIN !!", slotName(slot) + " " + PRODUCT[slot], why, "Take from the", "LIT bins only", 3000);
  flashTower(2, 3000);
  playSound(SND_WRONG_PICK);
}

void onHandIn(int slot) {
  pub("w2/hand", String("{\"bin\":\"") + slotName(slot) + "\",\"ts\":\"" + ts() + "\"}");
  if (!active) {
    logLine(String("Hand in ") + slotName(slot) + " (no active pick: restock/inventory)");
    return;
  }
  PickLine* l = findLine(*active, slot);
  if (!l) { wrongPick(slot, String("not in ") + active->id); return; }
  if (l->picked) { wrongPick(slot, "already picked"); return; }
  if (slot == BIN_SLOT) {
    oledMsg(String("Smart bin ") + slotName(slot), String("Take ") + l->qty + " pcs", "weighing...", "", "", 2000);
    return;  // confirmed by the weight change
  }
  markPicked(*l, "IR sensor");
}

void pollSensors() {
  unsigned long now = millis();
  for (int i = 0; i < NUM_SENSORS; i++) {
    int r = digitalRead(SENSORS[i].pin);
    if (r != SENSORS[i].last && now - SENSORS[i].t > 40) {
      SENSORS[i].t = now;
      SENSORS[i].last = r;
      if (r == LOW) onHandIn(SENSORS[i].slot);
    }
  }
}

// ============================================================================
// Smart bin (HX711) and stock
// ============================================================================
void pollScale() {
  if (millis() - lastScaleRead < 400) return;
  lastScaleRead = millis();
  if (!scale.is_ready()) return;
  float g = scale.get_units(2);
  if (g < 0) g = 0;
  int c = (int)lroundf(g / UNIT_GRAMS);

  if (c != pendingCount) { pendingCount = c; pendingReads = 1; return; }
  if (pendingReads < 255) pendingReads++;
  if (pendingReads < 2 || c == binCount) return;   // wait for a stable reading

  int prev = binCount;
  binCount = c;
  if (binCount > MIN_STOCK[BIN_SLOT]) stockArmed = true;
  if (prev < 0) {
    logLine(String("Smart bin B2: ") + binCount + " x " + PRODUCT[BIN_SLOT]);
  } else if (c < prev) {
    onBinRemoved(prev - c);
  } else {
    onBinAdded(c - prev);
  }
  publishStock(BIN_SLOT);
  if (stockArmed) checkStock(BIN_SLOT);
}

void onBinRemoved(int n) {
  logLine(String("Bin B2: -") + n + "  (stock now " + binCount + ")");
  if (!active) {
    logLine("  Removed without an active project: unplanned withdrawal logged");
    flashTower(1, 2000);
    playSound(SND_WARN);
    return;
  }
  PickLine* l = findLine(*active, BIN_SLOT);
  if (!l || l->picked) {
    wrongPick(BIN_SLOT, l ? "already picked" : String("not in ") + active->id);
    return;
  }
  l->taken += n;
  if (l->taken == l->qty) {
    markPicked(*l, "weight");
  } else if (l->taken < l->qty) {
    oledMsg("Smart bin B2", String("Took ") + l->taken + "/" + l->qty,
            String("Take ") + (l->qty - l->taken) + " more", "", "", 2500);
  } else {
    int extra = l->taken - l->qty;
    logLine(String("  TOO MANY taken: ") + l->taken + " instead of " + l->qty);
    oledMsg("!! TOO MANY !!", String("Took ") + l->taken + ", need " + l->qty, String("Put back ") + extra, "", "", 4000);
    flashTower(1, 3000);
    playSound(SND_WARN);
  }
}

void onBinAdded(int n) {
  if (active) {
    PickLine* l = findLine(*active, BIN_SLOT);
    if (l && !l->picked && l->taken > l->qty) {
      int back = min(n, (int)(l->taken - l->qty));
      l->taken -= back;
      logLine(String("Bin B2: +") + back + " returned");
      if (l->taken == l->qty) markPicked(*l, "weight, after return");
      return;
    }
  }
  logLine(String("Bin B2: +") + n + " restocked (stock now " + binCount + ")");
  oledMsg("Restock B2", String("+") + n + " " + PRODUCT[BIN_SLOT], String("Stock: ") + binCount, "", "", 2000);
}

void checkStock(int slot) {
  int st = stockOf(slot);
  int mn = MIN_STOCK[slot];
  if (st <= mn && !lowSent[slot]) {
    lowSent[slot] = true;
    int order = mn * 3 + 2 - st;
    notify("stock manager + purchasing",
           String(st == 0 ? "OUT OF STOCK " : "LOW STOCK ") + slotName(slot) + " " + PRODUCT[slot] + ": " + st +
           " left (min " + mn + "). Suggested order: " + order + " pcs");
    pub("stock/alert", String("{\"bin\":\"") + slotName(slot) + "\",\"product\":\"" + PRODUCT[slot] +
                       "\",\"count\":" + st + ",\"min\":" + mn + ",\"suggest\":" + order + "}");
    oledMsg(st == 0 ? "!! OUT OF STOCK !!" : "!! LOW STOCK !!", slotName(slot) + " " + PRODUCT[slot],
            String(st) + " left (min " + mn + ")", String("Order ") + order + " pcs", "Purchasing notified", 4000);
    playSound(SND_LOW_STOCK);
  }
  if (st > mn + 1) lowSent[slot] = false;   // hysteresis
}

void publishStock(int slot) {
  pub((String("stock/level/") + slotName(slot)).c_str(),
      String("{\"bin\":\"") + slotName(slot) + "\",\"product\":\"" + PRODUCT[slot] +
      "\",\"count\":" + stockOf(slot) + ",\"min\":" + MIN_STOCK[slot] + ",\"ts\":\"" + ts() + "\"}", true);
}

void findProduct(const String& what) {
  int slot = parseSlot(what);
  if (!slot) {
    for (int s = 1; s <= NUM_SLOTS; s++) {
      String name = PRODUCT[s];
      name.toUpperCase();
      if (name.indexOf(what) >= 0) { slot = s; break; }
    }
  }
  if (!slot) { logLine(String("Not found: ") + what); return; }
  findSlot = slot;
  findUntil = millis() + 6000;
  logLine(String("FOUND ") + PRODUCT[slot] + " in bin " + slotName(slot) + " (stock " + stockOf(slot) + ")");
  oledMsg("FIND", PRODUCT[slot], String("Bin ") + slotName(slot) + " (white)", String("Stock: ") + stockOf(slot), "", 6000);
  playSound(SND_INFO);
}

void printStock() {
  Serial.println("---- Stock (bin  product  count / min) ----");
  for (int s = 1; s <= NUM_SLOTS; s++) {
    int st = stockOf(s);
    Serial.printf(" %s  %-16s %4d / %-3d %s\n", slotName(s).c_str(), PRODUCT[s], st, MIN_STOCK[s],
                  st <= 0 ? "EMPTY" : (st <= MIN_STOCK[s] ? "LOW" : ""));
  }
}

// ============================================================================
// Gate: RFID + rules + barrier + lane sensors
// ============================================================================
void pollRfid() {
  if (millis() - lastRfidPoll < 100) return;
  lastRfidPoll = millis();
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;

  char uid[32];
  int p = 0;
  for (byte i = 0; i < rfid.uid.size && p < (int)sizeof(uid) - 4; i++)
    p += snprintf(uid + p, sizeof(uid) - p, "%s%02X", i ? ":" : "", rfid.uid.uidByte[i]);
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  if (strcmp(uid, lastUid) == 0 && millis() - lastUidT < 2000) return;  // same tag twice
  strncpy(lastUid, uid, sizeof(lastUid) - 1);
  lastUidT = millis();
  onScan(uid);
}

int findTag(const char* uid) {
  for (int i = 0; i < NUM_TAGS; i++)
    if (strcmp(uid, TAGS[i].uid) == 0) return i;
  return -1;
}

void resetGateSession() {
  gs.driver = gs.kit = gs.truck = -1;
  gs.started = 0;
}

void showGateSession() {
  oledMsg("GATE - scan 3 tags",
          String(gs.driver >= 0 ? "[x] " : "[ ] ") + (gs.driver >= 0 ? TAGS[gs.driver].label : "driver badge"),
          String(gs.kit    >= 0 ? "[x] " : "[ ] ") + (gs.kit    >= 0 ? TAGS[gs.kit].label    : "kit tag"),
          String(gs.truck  >= 0 ? "[x] " : "[ ] ") + (gs.truck  >= 0 ? TAGS[gs.truck].label  : "truck tag"),
          "", 30000);
}

void onScan(const char* uid) {
  pub("gate/scan", String("{\"uid\":\"") + uid + "\",\"ts\":\"" + ts() + "\"}");
  int t = findTag(uid);
  if (t < 0) {
    logLine(String("Gate: unknown tag ") + uid);
    oledMsg("GATE", "Unknown tag", uid, "", "", 2500);
    flashTower(2, 2000);
    playSound(SND_GATE_REFUSED);
    return;
  }
  logLine(String("Gate scan: ") + TAGS[t].label + " (" + uid + ")");
  if (!gs.started) gs.started = millis();

  if (TAGS[t].kind == TAG_EMPLOYEE) {
    if (TAGS[t].isDriver) gs.driver = t;
    else logLine(String("  crew member ") + TAGS[t].ref + " checked in");
  } else if (TAGS[t].kind == TAG_KIT) {
    gs.kit = t;
  } else {
    gs.truck = t;
  }
  playSound(SND_OK);
  showGateSession();
  if (gs.driver >= 0 && gs.kit >= 0 && gs.truck >= 0) evaluateGate();
}

void evaluateGate() {
  Project* p = findProject(TAGS[gs.kit].ref);
  String reason = "";
  if (!p) {
    reason = "Kit not linked";
  } else if (p->departed) {
    reason = "Already left";
  } else if (!p->kitDone) {
    for (int i = 0; i < p->n; i++)
      if (!p->lines[i].picked) {
        reason = String("Kit incomplete: ") + slotName(p->lines[i].slot) + " " + PRODUCT[p->lines[i].slot];
        break;
      }
    if (reason.length() == 0) reason = "Kit not picked";
  } else if (!p->blApproved) {
    reason = "Bon de livraison not approved";
  } else if (strcmp(p->truck, TAGS[gs.truck].ref) != 0) {
    reason = String("Wrong truck (need ") + p->truck + ")";
  } else if (TAGS[gs.driver].restHours < 24) {
    reason = String("Driver rested ") + TAGS[gs.driver].restHours + "h (<24h)";
  }

  String pid = p ? p->id : TAGS[gs.kit].ref;
  if (reason.length() == 0) {
    logLine(String("GATE OK: ") + pid + ", " + TAGS[gs.truck].label + ", " + TAGS[gs.driver].label);
    pub("gate/decision", String("{\"result\":\"ok\",\"project\":\"") + pid + "\",\"truck\":\"" +
                         TAGS[gs.truck].ref + "\",\"driver\":\"" + TAGS[gs.driver].ref + "\",\"ts\":\"" + ts() + "\"}");
    oledMsg("EXIT AUTHORISED", pid, TAGS[gs.truck].label, TAGS[gs.driver].label, "Drive through gate", 6000);
    flashTower(0, 2000);
    playSound(SND_GATE_OK);
    gateOpenFor = p;
    gateDriver = gs.driver;
    gateOpenUntil = millis() + 15000;
    openBarrier();
  } else {
    logLine(String("GATE REFUSED: ") + pid + " -> " + reason);
    pub("gate/decision", String("{\"result\":\"reject\",\"project\":\"") + pid + "\",\"reason\":\"" + reason +
                         "\",\"ts\":\"" + ts() + "\"}");
    oledMsg("EXIT REFUSED", pid, reason, "", "Barrier stays closed", 5000);
    flashTower(2, 3000);
    playSound(SND_GATE_REFUSED);
  }
  resetGateSession();
}

void openBarrier() {
  barrier.write(90);
  barrierOpen = true;
  barrierCloseAt = 0;
  logLine("Barrier OPEN");
}

void closeBarrier() {
  barrier.write(0);
  if (barrierOpen) logLine("Barrier CLOSED");
  barrierOpen = false;
}

void pollLane() {
  unsigned long now = millis();
  int a = digitalRead(PIN_LANE_A);
  int b = digitalRead(PIN_LANE_B);
  if (a != laneLastA && now - laneDebA > 40) { laneDebA = now; laneLastA = a; if (a == LOW) onLane('A'); }
  if (b != laneLastB && now - laneDebB > 40) { laneDebB = now; laneLastB = b; if (b == LOW) onLane('B'); }
}

// A = inside sensor, B = outside sensor. A then B = truck leaving, B then A = arriving.
void onLane(char which) {
  if (laneFirst == 0 || millis() - laneT > 5000) {
    laneFirst = which;
    laneT = millis();
    return;
  }
  if (laneFirst == which) { laneT = millis(); return; }
  bool out = (laneFirst == 'A' && which == 'B');
  laneFirst = 0;
  if (out) onTruckOut();
  else onTruckIn();
}

void onTruckOut() {
  if (!gateOpenFor) {
    logLine("ALERT: vehicle crossed the gate OUTWARD without authorisation!");
    notify("project manager", "Unauthorised exit detected at the gate");
    pub("gate/lane", String("{\"dir\":\"out\",\"authorised\":false,\"ts\":\"") + ts() + "\"}");
    oledMsg("!! ALERT !!", "Unauthorised exit", ts(), "Manager notified", "", 5000);
    flashTower(2, 5000);
    playSound(SND_ALARM);
    return;
  }
  Project& p = *gateOpenFor;
  p.departed = true;
  strncpy(p.departedAt, ts().c_str(), sizeof(p.departedAt) - 1);
  if (gateDriver >= 0) TAGS[gateDriver].restHours = 0;  // rest counter restarts with this trip
  logLine(String("DEPARTURE ") + p.id + " at " + p.departedAt + " -> " + progressOf(p) + "%");
  notify("project manager", String(p.id) + " left the warehouse at " + p.departedAt + " (" + progressOf(p) + "%)");
  pub("gate/lane", String("{\"dir\":\"out\",\"authorised\":true,\"project\":\"") + p.id + "\",\"ts\":\"" + ts() + "\"}");
  pub("project/progress", String("{\"id\":\"") + p.id + "\",\"progress\":" + progressOf(p) + ",\"state\":\"en_route\"}");
  oledMsg("DEPARTED", p.id, String("at ") + p.departedAt, String(progressOf(p)) + "% - en route", "", 4000);
  gateOpenFor = nullptr;
  barrierCloseAt = millis() + 1500;
}

void onTruckIn() {
  logLine("Vehicle ARRIVED at the warehouse");
  pub("gate/lane", String("{\"dir\":\"in\",\"ts\":\"") + ts() + "\"}");
  oledMsg("ARRIVAL", "Vehicle entered", ts(), "", "", 2500);
  playSound(SND_INFO);
}

// ============================================================================
// Serial "tablet" commands (also accepted on MQTT topic <root>/cmd)
// ============================================================================
void pollSerial() {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    serialLastChar = millis();
    if (ch == '\n' || ch == '\r') {
      if (serialBuf.length()) handleCommand(serialBuf);
      serialBuf = "";
    } else {
      serialBuf += ch;
    }
  }
  // some terminals send no newline: run the command after a short pause
  if (serialBuf.length() && millis() - serialLastChar > 600) {
    handleCommand(serialBuf);
    serialBuf = "";
  }
}

void handleCommand(String line) {
  line.trim();
  if (line.length() == 0) return;
  int sp = line.indexOf(' ');
  String cmd = sp < 0 ? line : line.substring(0, sp);
  String arg = sp < 0 ? String("") : line.substring(sp + 1);
  cmd.toLowerCase();
  arg.trim();
  arg.toUpperCase();
  Serial.print("> ");
  Serial.println(line);

  if (cmd == "help" || cmd == "?") {
    printHelp();
  } else if (cmd == "list" || cmd == "status") {
    printStatus();
  } else if (cmd == "start") {
    Project* p = findProject(arg);
    if (p) startPicking(*p);
    else logLine("Unknown project. Try: start A00003");
  } else if (cmd == "ok") {
    int slot = parseSlot(arg);
    if (!active) { logLine("No active pick"); return; }
    if (!slot) { logLine("Which bin? Example: ok C1"); return; }
    PickLine* l = findLine(*active, slot);
    if (!l) { wrongPick(slot, String("not in ") + active->id); return; }
    if (l->picked) { logLine("Already picked"); return; }
    markPicked(*l, "tablet");
  } else if (cmd == "cancel") {
    if (active) { logLine(String("Picking cancelled for ") + active->id); active = nullptr; }
  } else if (cmd == "find") {
    findProduct(arg);
  } else if (cmd == "map") {
    mapUntil = millis() + 8000;
    logLine("Stock map on the grid for 8 s: green ok, amber low, red empty");
    oledMsg("STOCK MAP", "green  = ok", "amber  = low", "red    = empty", "", 8000);
  } else if (cmd == "stock") {
    printStock();
  } else if (cmd == "restock") {           // restock C3 50
    int sp2 = arg.indexOf(' ');
    int slot = parseSlot(sp2 < 0 ? arg : arg.substring(0, sp2));
    int n = sp2 < 0 ? 0 : arg.substring(sp2 + 1).toInt();
    if (!slot || n <= 0) { logLine("Example: restock C3 50"); return; }
    if (slot == BIN_SLOT) { logLine("B2 is counted by its scale: add weight with the HX711 slider"); return; }
    STOCK[slot] += n;
    findSlot = slot;
    findUntil = millis() + 3000;
    logLine(String("Restocked ") + slotName(slot) + " " + PRODUCT[slot] + " +" + n + " -> " + STOCK[slot]);
    publishStock(slot);
    checkStock(slot);
    playSound(SND_OK);
  } else if (cmd == "bl") {
    Project* p = findProject(arg);
    if (!p) { logLine("Unknown project. Try: bl A00003"); return; }
    p->blApproved = true;
    logLine(String("Bon de livraison APPROVED for ") + p->id + " by the commercial lead");
    notify("project manager", String("Bon de livraison approved for ") + p->id + " (" + progressOf(*p) + "%)");
    pub("project/progress", String("{\"id\":\"") + p->id + "\",\"progress\":" + progressOf(*p) + ",\"state\":\"bl_approved\"}");
    oledMsg("BL APPROVED", p->id, String(progressOf(*p)) + "%", "", "", 2500);
    playSound(SND_OK);
  } else if (cmd == "rest") {
    int sp2 = arg.indexOf(' ');
    String who = sp2 < 0 ? arg : arg.substring(0, sp2);
    int h = sp2 < 0 ? 24 : arg.substring(sp2 + 1).toInt();
    for (int i = 0; i < NUM_TAGS; i++)
      if (who.equalsIgnoreCase(TAGS[i].ref)) {
        TAGS[i].restHours = h;
        logLine(String(TAGS[i].label) + " rest set to " + h + " h");
        return;
      }
    logLine("Unknown employee. Try: rest E09 30");
  } else if (cmd == "mute") {
    muted = !muted;
    logLine(muted ? "Sound MUTED (critical alarms still sound)" : "Sound ON");
  } else if (cmd == "sounds") {           // demo every sound, one after the other
    logLine("Playing: info, ok, kit ready, warn, low stock, gate ok, refused, wrong bin, alarm");
    for (int e = 0; e < SND_COUNT; e++) {
      playSound((SoundEvt)e);
      while (sndPattern) { updateSound(); delay(5); }
      delay(400);
    }
  } else if (cmd == "tare") {
    scale.tare();
    binCount = -1;
    pendingCount = -1;
    logLine("Scale tared (bin must be empty)");
  } else if (cmd == "reset") {
    resetDemo();
  } else {
    logLine("Unknown command. Type: help");
  }
}

void printHelp() {
  Serial.println();
  Serial.println("============== GPC Smart Depot - tablet commands ==============");
  Serial.println(" list              projects, progress");
  Serial.println(" start A00003      light the bins of a project (A00003/4/5)");
  Serial.println(" ok C1             confirm a bin that has no hand sensor");
  Serial.println(" cancel            stop the current pick");
  Serial.println(" find mc4 | find D3   light where a product is (white)");
  Serial.println(" map               stock health on the grid (8 s)");
  Serial.println(" stock             stock table of the 25 bins");
  Serial.println(" restock C3 50     add stock to a bin");
  Serial.println(" bl A00003         commercial lead approves bon de livraison");
  Serial.println(" rest E09 30       set a driver's rest hours");
  Serial.println(" mute | sounds     mute non-critical sounds | play all sounds");
  Serial.println(" tare | reset      zero the empty bin scale | restart the demo");
  Serial.println("---------------------------------------------------------------");
  Serial.println(" Grid rows: A inverters  B protection  C cables  D mounting  E consumables");
  Serial.println(" Buttons B1/B2/B3 = hand in bin    Lane A/B = truck sensors");
  Serial.println(" HX711 slider = bin B2 weight (150 g per AC breaker 20A)");
  Serial.println(" RFID: Blue=E07 driver  Key fob=E09 driver (tired)  Green=E08 crew");
  Serial.println("       Yellow=Kit A00003  NFC=Kit A00004  Red=Truck V04");
  Serial.println("===============================================================");
}

void printStatus() {
  Serial.println("---- Projects ----");
  for (int i = 0; i < NUM_PROJECTS; i++) {
    Project& p = PROJECTS[i];
    Serial.printf(" %s  %-6s %3d%%  kit:%-7s BL:%-3s %s%s\n", p.id, p.colorName, progressOf(p),
                  p.kitDone ? "ready" : (p.started ? "picking" : "waiting"),
                  p.blApproved ? "yes" : "no",
                  p.departed ? "left at " : "", p.departed ? p.departedAt : "");
  }
  Serial.printf("---- Bin B2: %d pcs | wrong picks prevented: %d | sound: %s\n",
                binCount, mispicksPrevented, muted ? "muted" : "on");
#if USE_WIFI
  Serial.printf("---- WiFi: %s | MQTT: %s (root topic %s)\n",
                WiFi.status() == WL_CONNECTED ? "ok" : "off",
                mqtt.connected() ? "ok" : "off", TOPIC_ROOT);
#endif
}

void resetDemo() {
  for (int i = 0; i < NUM_PROJECTS; i++) {
    Project& p = PROJECTS[i];
    p.started = p.kitDone = p.blApproved = p.departed = false;
    p.departedAt[0] = 0;
    for (int j = 0; j < p.n; j++) { p.lines[j].picked = false; p.lines[j].taken = 0; }
  }
  active = nullptr;
  gateOpenFor = nullptr;
  closeBarrier();
  resetGateSession();
  mispicksPrevented = 0;
  TAGS[0].restHours = 30;
  TAGS[2].restHours = 10;
  logLine("Demo reset (stock levels kept)");
}

// ============================================================================
// WiFi + MQTT
// ============================================================================
#if USE_WIFI
void connectWifi() {
  Serial.print("WiFi connecting");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS, 6);   // channel 6 = faster on Wokwi
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) {
    delay(250);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(" ok");
    configTime(TZ_OFFSET_S, 0, "pool.ntp.org");
    mqtt.setServer(MQTT_HOST, MQTT_PORT);
    mqtt.setCallback(onMqtt);
    mqtt.setBufferSize(512);
  } else {
    Serial.println(" failed: running offline");
  }
}

void ensureMqtt() {
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;
  if (millis() - lastMqttTry < 5000) return;
  lastMqttTry = millis();
  String id = String("gpc-demo-") + String((uint32_t)random(0xFFFFFF), HEX);
  String will = String(TOPIC_ROOT) + "/status";
  if (mqtt.connect(id.c_str(), will.c_str(), 0, true, "{\"online\":false}")) {
    mqtt.publish(will.c_str(), "{\"online\":true}", true);
    String cmdTopic = String(TOPIC_ROOT) + "/cmd";
    mqtt.subscribe(cmdTopic.c_str());
    logLine(String("MQTT connected: ") + MQTT_HOST + "  (commands on " + cmdTopic + ")");
    for (int s = 1; s <= NUM_SLOTS; s++) publishStock(s);
  }
}

void onMqtt(char* topic, byte* payload, unsigned int len) {
  String s;
  for (unsigned int i = 0; i < len; i++) s += (char)payload[i];
  handleCommand(s);
}
#else
void connectWifi() {}
void ensureMqtt() {}
void onMqtt(char* topic, byte* payload, unsigned int len) {}
#endif
