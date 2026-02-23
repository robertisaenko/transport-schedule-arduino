# ZTM Warsaw Schedule Display

Arduino Uno R4 WiFi project that displays live tram and bus schedules from Warsaw's ZTM API on an OLED display and web interface.

## Features

- 🚊 Real-time tram and bus schedules
- 📱 Web interface accessible from iPhone/any device  
- 🖥️ OLED display (SH1106 128x64)
- ⚡ Memory-optimized for Arduino Uno R4 WiFi
- 🔄 Auto-refreshing schedules (90s fetch, 1s time updates)
- 🌐 mDNS support (`http://ztm-board.local/`)

## Hardware Requirements

- Arduino Uno R4 WiFi
- SH1106 128x64 OLED display (I2C)
- WiFi connection

## Quick Start

### 1. Get ZTM API Key

Visit [ZTM Warsaw API](https://api.um.warszawa.pl/), register, and obtain your API key.

### 2. Find Your Stops and Lines

Use the provided Postman collection (`ZTM_Warsaw_API.postman_collection.json`) to discover your stops and lines. The collection includes **API Utilities** with a 3-step process:

**Step 1: Get List of All Stops**
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/
  ?id=ab75c33d-3a26-4342-b36a-6e5fef0a3ac3
  &apikey=YOUR_API_KEY
```
Returns all stops with IDs (`zespol`), pole numbers (`slupek`), names, and coordinates.

**Step 2: Get Available Lines for a Stop**
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/
  ?id=88cd555f-6f31-43ca-9de4-66c479ad5942
  &busstopId=YOUR_STOP_ID
  &busstopNr=YOUR_STOP_NR
  &apikey=YOUR_API_KEY
```
Returns all line numbers available at your stop.

**Step 3: Get Departure Times** (for testing)
```
GET https://api.um.warszawa.pl/api/action/dbtimetable_get/
  ?id=e923fa0e-d96c-43f9-ae6e-60518c9f3238
  &busstopId=YOUR_STOP_ID
  &busstopNr=YOUR_STOP_NR
  &line=YOUR_LINE
  &apikey=YOUR_API_KEY
```

**Note:** All `REQUEST_ID` values are constants. See `postman_requests.md` for detailed documentation.

### 3. Configure the Project

1. **Create config.h:**
   ```bash
   cd schedule
   cp config.h.example config.h
   ```

2. **Edit config.h** with your:
   - WiFi SSID and password
   - ZTM API key
   - Tram/bus stop IDs and numbers (from Step 1 - use `zespol` and `slupek` fields)
   - **Stop names** (from Step 1 - use `nazwa_zespolu` field from the API response)
   - Lines to monitor (from Step 2)

   **Finding stop names:**
   - Use the "Get List of Stops" API call from the Postman collection
   - Search the response for your stop ID (`zespol` value)
   - Copy the `nazwa_zespolu` value (the stop name) and set it in `schedule/config.h` as `TRAM_STOP_NAME` or `BUS_STOP_NAME`
   - Example: If you find `"zespol":"2005","nazwa_zespolu":"Praga-Pld. Ratusz"`, set `TRAM_STOP_NAME = "Praga-Pld. Ratusz"`

3. **Get SSL Certificate** (required for HTTPS):
   - Open `schedule/schedule.ino`
   - Find `root_ca` constant (around line 65)
   - See [SSL Certificate Setup](#ssl-certificate-setup) below
   - Replace placeholder with actual certificate

### 4. Install Libraries

Via Arduino Library Manager:
- `U8g2lib` - OLED display
- `ArduinoMDNS` - mDNS support
- `NTPClient` - Time synchronization (usually included)

### 5. Upload and Run

1. Open `schedule/schedule.ino` in Arduino IDE
2. Select board: **Arduino Uno R4 WiFi**
3. Upload the sketch
4. Open Serial Monitor (115200 baud) to see IP address
5. Access web interface at displayed IP or `http://ztm-board.local/`

## Configuration

### config.h Explained

The `config.h` file is included at **compile time** using `#include "config.h"`. Constants you define become part of the compiled program:

```cpp
// In config.h
const char* WIFI_SSID = "MyNetwork";
const char* API_KEY = "my-key";

// In schedule/schedule.ino (uses values from config.h)
WiFi.begin(WIFI_SSID, WIFI_PASS);
String path = "...&apikey=" + API_KEY;
```

**Important:**
- `schedule/config.h` is gitignored (your secrets stay local)
- You must create it from `schedule/config.h.example` before compiling
- Never commit `schedule/config.h` to git

### SSL Certificate Setup

The ZTM API uses HTTPS, so you need the root CA certificate to verify the connection.

#### Method 1: Browser (Easiest)

1. Open https://api.um.warszawa.pl/ in your browser
2. Click padlock icon → "Certificate"
3. Go to "Certification Path" tab
4. Select the **root certificate** (usually "Certum Trusted Root CA")
5. Click "View Certificate" → "Details" → "Copy to File"
6. Choose "Base-64 encoded X.509 (.CER)"
7. Open the file and copy the entire certificate
8. Replace `root_ca` placeholder in `schedule.ino`

#### Method 2: OpenSSL (Command Line)

**Step 1: Get the full certificate chain:**
```bash
openssl s_client -showcerts -connect api.um.warszawa.pl:443 </dev/null 2>/dev/null > chain.pem
```

**Step 2: Identify which certificate you need:**

Look at the beginning of `chain.pem`. You'll see a summary like this:

```
Certificate chain
 0 s:C=PL, ..., CN=*.um.warszawa.pl
   i:C=PL, ..., CN=Certum OV TLS G2 R39 CA
   ← Certificate 0: Server certificate (NOT what you need)

 1 s:C=PL, ..., CN=Certum OV TLS G2 R39 CA
   i:C=PL, ..., CN=Certum Trusted Root CA
   ← Certificate 1: Intermediate certificate (NOT what you need)

 2 s:C=PL, ..., CN=Certum Trusted Root CA
   i:C=PL, ..., CN=Certum Trusted Network CA
   ← Certificate 2: This is the one you need for Arduino!
```

**For Arduino, you need Certificate 2** (the one with Subject containing "Certum Trusted Root CA"). This is the certificate that signs the intermediate certificate.

**Step 3: Extract Certificate 2 (the root CA):**

**Manual extraction (recommended):**
1. Open `chain.pem` in a text editor
2. Search for ` 2 s:` to find where certificate 2 starts
3. Look for the `-----BEGIN CERTIFICATE-----` that appears **after** the line ` 2 s:CN=Certum Trusted Root CA`
4. Copy everything from that `-----BEGIN CERTIFICATE-----` line to the corresponding `-----END CERTIFICATE-----` line
5. Save as `root_ca.pem`

**Command-line extraction:**
```bash
# Extract the 3rd certificate block (certificate 2)
# This finds the 3rd BEGIN and extracts until the 3rd END
awk '/BEGIN CERTIFICATE/ {count++; if (count == 3) start=1} start {print} /END CERTIFICATE/ {if (start && count == 3) exit}' chain.pem > root_ca.pem
```

**Verify the extraction worked:**
```bash
openssl x509 -in root_ca.pem -text -noout | grep "Subject:"
```
Should show: `Subject: CN = Certum Trusted Root CA`

**Step 4: Verify it's correct:**
```bash
openssl x509 -in root_ca.pem -text -noout | grep "Subject:"
```
Should show: `Subject: CN = Certum Trusted Root CA`

**Note:** Method 1 (Browser) is recommended as it's simpler. Use OpenSSL only if you prefer command-line tools.

#### Format in Code

```cpp
const char* root_ca =
"-----BEGIN CERTIFICATE-----\n"
"MIIFwDCCA6igAwIBAgIQHr9ZULjJgDdMBvfrVU+17TANBgkqhkiG9w0BAQ0FADB6\n"
"... (more lines) ...\n"
"-----END CERTIFICATE-----\n";
```

**Important:** Each line must end with `\n`, keep the BEGIN/END markers.

## How It Works

- Fetches schedules from ZTM API every 90 seconds (non-blocking)
- Displays up to 2 soonest departures per line
- Updates times continuously (every 1 second) without refetching
- Shows data on both OLED display and web interface

### Departure Time Offsets

The system filters out departures that are too soon to be useful:
- **Trams**: Skips departures less than **7 minutes** away
- **Buses**: Skips departures less than **4 minutes** away

This ensures you only see departures you can realistically catch. These offsets are configurable in `schedule.ino`:
- `TRAM_MIN_OFFSET = 7` (around line 51 in `schedule/schedule.ino`)
- `BUS_MIN_OFFSET = 4` (around line 52 in `schedule/schedule.ino`)

Only departures within **45 minutes** are kept (`MAX_LOOKAHEAD_MIN`).

## Web Interface

Access from any device on your network:
- Mobile-friendly responsive design
- Auto-refreshes every 30 seconds
- Shows line number, minutes until arrival, and direction
- Access via IP address or `http://ztm-board.local/` (mDNS)

## Troubleshooting

| Issue | Solution |
|-------|----------|
| **No web page** | Check Serial Monitor for IP address, try IP instead of mDNS |
| **No schedules** | Verify API key and stop IDs in `schedule/config.h` |
| **WiFi issues** | Check WiFi credentials in `schedule/config.h` |
| **SSL errors** | Verify SSL certificate in `schedule/schedule.ino` is correct |
| **Compile error: config.h not found** | Create `schedule/config.h` from `schedule/config.h.example` |

## Project Structure

```
schedule_arduino/
├── schedule/
│   ├── schedule.ino                 # Main Arduino sketch
│   ├── config.h.example            # Configuration template (safe to commit)
│   └── config.h                     # Your config (gitignored - never commit!)
├── README.md                        # This file
├── LICENSE                          # MIT License
├── .gitignore                       # Protects secrets
├── ZTM_Warsaw_API.postman_collection.json  # Postman collection for API testing
└── postman_requests.md              # API reference documentation
```

## License

MIT License - Open source, feel free to modify and use as needed.
