# =============================================================================
#  GPC Smart Depot - install all programming tools (Windows 10/11)
#  Run in PowerShell AS ADMINISTRATOR:
#    Set-ExecutionPolicy -Scope Process Bypass -Force
#    & "$env:USERPROFILE\Downloads\ias tsyp\install-gpc-tools.ps1"
# =============================================================================
$ErrorActionPreference = "Continue"
$ESP32_URL = "https://espressif.github.io/arduino-esp32/package_esp32_index.json"
$LIBS = @(
  "Adafruit NeoPixel", "Adafruit GFX Library", "Adafruit SSD1306",
  "HX711 Arduino Library", "MFRC522", "ESP32Servo", "PubSubClient",
  "Adafruit Thermal Printer Library"
)

function Step($t) { Write-Host "`n=== $t ===" -ForegroundColor Cyan }

# --- 0. Admin check ----------------------------------------------------------
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host "Please run PowerShell as Administrator." -ForegroundColor Red; exit 1 }

# --- 1. Programs with winget -------------------------------------------------
Step "1/6 Arduino IDE, Mosquitto, MQTT Explorer (winget)"
$apps = @("ArduinoSA.IDE.stable", "EclipseFoundation.Mosquitto", "thomasnordquist.MQTT-Explorer")
foreach ($a in $apps) {
  winget install --id $a -e --accept-package-agreements --accept-source-agreements
}

# --- 2. USB driver for the ESP32 (CH9102X chip) ------------------------------
Step "2/6 CH9102X USB driver (WCH CH343SER)"
$zip = "$env:TEMP\CH343SER.ZIP"
$dir = "$env:TEMP\CH343SER"
try {
  Invoke-WebRequest "https://cdn-learn.adafruit.com/assets/assets/000/120/907/original/CH343SER.ZIP" -OutFile $zip
  Expand-Archive $zip -DestinationPath $dir -Force
  $setup = Get-ChildItem $dir -Recurse -Include "SETUP.EXE","DRVSETUP64.exe" | Select-Object -First 1
  if ($setup) {
    Write-Host "A window opens: click INSTALL, then close it." -ForegroundColor Yellow
    Start-Process $setup.FullName -Wait
  } else { Write-Host "Setup not found in $dir - open that folder and run SETUP.EXE" -ForegroundColor Yellow }
} catch {
  Write-Host "Driver download failed. Get CH343SER.ZIP from https://www.wch-ic.com/downloads/CH343SER_ZIP.html" -ForegroundColor Yellow
}

# --- 3. Find the arduino-cli that ships inside the Arduino IDE ---------------
Step "3/6 Locate arduino-cli (bundled with Arduino IDE)"
$roots = @("$env:ProgramFiles\Arduino IDE", "$env:LOCALAPPDATA\Programs\Arduino IDE", "${env:ProgramFiles(x86)}\Arduino IDE")
$cli = $null
foreach ($r in $roots) {
  if (Test-Path $r) {
    $cli = Get-ChildItem $r -Recurse -Filter "arduino-cli.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cli) { break }
  }
}
if (-not $cli) {
  Write-Host "arduino-cli.exe not found. Open the Arduino IDE once, then run this script again." -ForegroundColor Red
  Write-Host "(Or add the boards and libraries by hand: see README step 2 and 4.)"
} else {
  $cli = $cli.FullName
  Write-Host "Using $cli"

  # --- 4. ESP32 boards -------------------------------------------------------
  Step "4/6 ESP32 boards (esp32 by Espressif Systems) - large download, be patient"
  & $cli core update-index --additional-urls $ESP32_URL
  & $cli core install esp32:esp32 --additional-urls $ESP32_URL
  & $cli core list

  # --- 5. Libraries ----------------------------------------------------------
  Step "5/6 Libraries"
  foreach ($l in $LIBS) { & $cli lib install "$l" }
  & $cli lib list
}

# --- 6. Mosquitto: listen on the network, service, firewall ------------------
Step "6/6 Mosquitto broker setup"
$mq = "$env:ProgramFiles\mosquitto"
$conf = "$mq\mosquitto.conf"
if (Test-Path $conf) {
  if (-not (Select-String -Path $conf -Pattern "^listener 1883" -Quiet)) {
    Add-Content -Path $conf -Value "`r`n# GPC demo`r`nlistener 1883`r`nallow_anonymous true"
    Write-Host "Added 'listener 1883' + 'allow_anonymous true' to $conf"
  }
  if (-not (Get-Service mosquitto -ErrorAction SilentlyContinue)) { & "$mq\mosquitto.exe" install }
  Set-Service mosquitto -StartupType Automatic
  Restart-Service mosquitto
  Get-Service mosquitto
  if (-not (Get-NetFirewallRule -DisplayName "Mosquitto MQTT 1883" -ErrorAction SilentlyContinue)) {
    New-NetFirewallRule -DisplayName "Mosquitto MQTT 1883" -Direction Inbound -Protocol TCP -LocalPort 1883 -Action Allow -Profile Private | Out-Null
    Write-Host "Firewall: port 1883 opened on PRIVATE networks (set your WiFi to Private)."
  }
} else {
  Write-Host "Mosquitto not found in $mq - re-run: winget install --id EclipseFoundation.Mosquitto -e" -ForegroundColor Yellow
}

Step "Done"
Write-Host "Your laptop IP for MQTT_HOST:" -ForegroundColor Green
Get-NetIPAddress -AddressFamily IPv4 | Where-Object { $_.IPAddress -notlike "127.*" -and $_.IPAddress -notlike "169.*" } | Select-Object InterfaceAlias, IPAddress | Format-Table
Write-Host "Test the broker in two windows:"
Write-Host "  & `"$mq\mosquitto_sub.exe`" -h localhost -t `"gpc/#`" -v"
Write-Host "  & `"$mq\mosquitto_pub.exe`" -h localhost -t gpc/test -m hello"
Write-Host "In Arduino IDE: Tools > Board > esp32 > ESP32 Dev Module, then pick the COM port."
