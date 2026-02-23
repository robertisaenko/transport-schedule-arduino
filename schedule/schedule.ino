/*
  ZTM Warsaw Schedule Display
  Arduino Uno R4 WiFi — Real-time tram and bus schedule display
  
  Features:
  - Memory-optimized: Uses char arrays instead of String objects
  - Non-blocking incremental fetching: One line per loop iteration
  - OLED display and web interface
  - Auto-refreshing schedules with smart caching
  
  See README.md for setup instructions.
*/

#include <WiFiS3.h>
#include <WiFiSSLClient.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <U8g2lib.h>
#include <Wire.h>
#include <ArduinoMDNS.h>

// Load configuration (create config.h from config.h.example)
#include "config.h"

// SH1106 128x64 I2C (your 1.3" display)
U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, /* reset=*/ U8X8_PIN_NONE);

// ----------------------------- Data model (Memory-optimized) -----------------------------
struct Entry {
  char line[4];        // "24", "123", etc. (max 3 digits + null)
  char direction[32];  // Truncated direction name
  char hhmmss[9];      // "12:34:56" format
  int minutes;         // Calculated from hhmmss
};

// ----------------------------- Configuration -----------------------------
// Most configuration is in config.h (WiFi, API key, stops, lines)
// REQUEST_ID is constant and doesn't need to be changed

const char* API_HOST   = "api.um.warszawa.pl";
const int   API_PORT   = 443;
const char* API_PATH   = "/api/action/dbtimetable_get";
const char* REQUEST_ID = "e923fa0e-d96c-43f9-ae6e-60518c9f3238";  // Constant for ZTM API

const int TRAM_LINE_COUNT = sizeof(TRAM_LINES) / sizeof(TRAM_LINES[0]);
const int BUS_LINE_COUNT = sizeof(BUS_LINES) / sizeof(BUS_LINES[0]);

// Reduced from 40 to 15 - we only need 2 per line × 6-9 lines
const int MAX_ROWS = 15;
const int MAX_LOOKAHEAD_MIN = 45;  // Only keep entries within 45 minutes
const int TRAM_MIN_OFFSET = 7;  // Skip tram departures less than 7 minutes away
const int BUS_MIN_OFFSET = 4;   // Skip bus departures less than 4 minutes away

// ----------------------------- Time + Network -----------------------------
WiFiUDP udp;
NTPClient timeClient(udp, "pool.ntp.org", 3600, 60 * 1000);
WiFiSSLClient ssl;

// ----------------------------- Web Server -----------------------------
WiFiServer server(80);
WiFiUDP mdnsUdp;  // Separate UDP for mDNS to avoid conflicts with NTP
MDNS mdns(mdnsUdp);
const char* HOSTNAME = "ztm-board";  // Access via http://ztm-board.local/

// Root CA Certificate for api.um.warszawa.pl
// See README.md "SSL Certificate Setup" section for instructions on how to obtain this certificate
// Replace the placeholder below with the actual certificate
// IMPORTANT: Each line of the certificate must end with \\n
const char* root_ca =
"-----BEGIN CERTIFICATE-----\n"
"REPLACE_WITH_YOUR_ROOT_CA_CERTIFICATE_HERE\n"
"Copy each line from your certificate file and add \\n at the end of each line\n"
"See README.md for detailed instructions\n"
"-----END CERTIFICATE-----\n";

// ----------------------------- Globals -----------------------------
Entry tramEntries[MAX_ROWS];
int tramCount = 0;
Entry busEntries[MAX_ROWS];
int busCount = 0;

// Display state
bool showTrams = true;
unsigned long lastSwitchTime = 0;
const unsigned long SWITCH_INTERVAL = 10000;  // 10 seconds

// Fetch state machine (non-blocking incremental fetching)
enum FetchState {
  IDLE,
  FETCHING_TRAMS,
  FETCHING_BUSES
};

FetchState fetchState = IDLE;
int currentTramLine = 0;
int currentBusLine = 0;
unsigned long lastFullFetch = 0;
const unsigned long FETCH_INTERVAL = 90000;  // 90 seconds (reduced frequency)
bool firstFetchDone = false;  // Track if we've done the initial fetch

// Track lines to skip (no arrivals in next 45 mins)
unsigned long tramLineSkipUntil[TRAM_LINE_COUNT] = {0};
unsigned long busLineSkipUntil[BUS_LINE_COUNT] = {0};

// ----------------------------- Forward decls -----------------------------
void connectWiFi();
void syncTime();
void sortEntries(Entry* arr, int n);
void removeDuplicates(Entry* arr, int& n);
int  minutesUntil(const char* hhmmss);
bool fetchLine(const char* line, const char* stopId, const char* stopNr, Entry* outArr, int& outCount, int maxCount, int minOffset);
void refreshEntryTimes(Entry* arr, int& n, int minOffset);
void sanitizeDirection(char* dir, size_t maxLen);
void strncpy_safe(char* dest, const char* src, size_t destSize);
void streamScheduleHtml(WiFiClient& c);
bool readHttpLine(WiFiClient& c, String& out, unsigned long timeoutMs = 500);
static bool waitForIp(unsigned long timeoutMs = 15000);
void handleHttpRequest();

// ----------------------------- Robust IO helpers -----------------------------
static bool readLine(Client& c, char* out, size_t maxLen, unsigned long timeoutMs = 8000) {
  size_t pos = 0;
  unsigned long start = millis();
  while (millis() - start < timeoutMs && pos < maxLen - 1) {
    while (c.available() && pos < maxLen - 1) {
      char ch = (char)c.read();
      if (ch == '\r') continue;
      if (ch == '\n') {
        out[pos] = '\0';
        return true;
      }
      out[pos++] = ch;
    }
    if (!c.connected() && !c.available()) {
      out[pos] = '\0';
      return pos > 0;
    }
    delay(1);
  }
  out[pos] = '\0';
  return pos > 0;
}

static long parseHex(const char* s) {
  long v = 0;
  for (size_t i = 0; s[i] != '\0'; i++) {
    char c = s[i];
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else break;
    v = (v << 4) + d;
  }
  return v;
}

static void consumeCRLF(Client& c, unsigned long timeoutMs = 1500) {
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    if (!c.available()) { if (!c.connected()) return; delay(1); continue; }
    int p = c.peek();
    if (p == '\r' || p == '\n') { c.read(); continue; }
    return;
  }
}

// Keep best 2 soonest departures per line (memory-optimized)
// Skips departures less than minOffset minutes away
static void addBest(Entry* arr, int& n, int maxN,
                    const char* line, const char* dir, const char* hhmmss, int mins, int minOffset) {
  if (mins < 0) return;
  if (mins > MAX_LOOKAHEAD_MIN) return;
  if (mins < minOffset) return;  // Skip if less than minOffset minutes away

  // First, check if this exact entry already exists (same line, direction, and time)
  for (int i = 0; i < n; i++) {
    if (strcmp(arr[i].line, line) == 0 &&
        strcmp(arr[i].direction, dir) == 0 &&
        strcmp(arr[i].hhmmss, hhmmss) == 0) {
      // Exact duplicate - don't add
      return;
    }
  }

  // Count how many entries we already have for this line
  int lineCount = 0;
  int lineIndices[2] = {-1, -1};
  for (int i = 0; i < n; i++) {
    if (strcmp(arr[i].line, line) == 0) {
      if (lineCount < 2) {
        lineIndices[lineCount] = i;
      }
      lineCount++;
    }
  }

  // If we have less than 2 entries for this line, add it
  if (lineCount < 2) {
    if (n < maxN) {
      strncpy_safe(arr[n].line, line, sizeof(arr[n].line));
      strncpy_safe(arr[n].direction, dir, sizeof(arr[n].direction));
      strncpy_safe(arr[n].hhmmss, hhmmss, sizeof(arr[n].hhmmss));
      arr[n].minutes = mins;
      n++;
      return;
    } else {
      // Array is full, but we have space for this line
      // Find worst entry for a different line to replace
      int worst = -1;
      int worstMins = -1;
      for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].line, line) != 0) {
          if (worst == -1 || arr[i].minutes > worstMins) {
            worst = i;
            worstMins = arr[i].minutes;
          }
        }
      }
      if (worst >= 0 && mins < worstMins) {
        strncpy_safe(arr[worst].line, line, sizeof(arr[worst].line));
        strncpy_safe(arr[worst].direction, dir, sizeof(arr[worst].direction));
        strncpy_safe(arr[worst].hhmmss, hhmmss, sizeof(arr[worst].hhmmss));
        arr[worst].minutes = mins;
        return;
      }
    }
  } else {
    // We already have 2 entries for this line
    // Check if this new one is better than the worst of the two
    int worstIdx = lineIndices[0];
    int worstMins = arr[lineIndices[0]].minutes;
    if (lineCount >= 2 && arr[lineIndices[1]].minutes > worstMins) {
      worstIdx = lineIndices[1];
      worstMins = arr[lineIndices[1]].minutes;
    }
    if (mins < worstMins) {
      strncpy_safe(arr[worstIdx].line, line, sizeof(arr[worstIdx].line));
      strncpy_safe(arr[worstIdx].direction, dir, sizeof(arr[worstIdx].direction));
      strncpy_safe(arr[worstIdx].hhmmss, hhmmss, sizeof(arr[worstIdx].hhmmss));
      arr[worstIdx].minutes = mins;
    }
  }
}

// ----------------------------- Streaming extractor (Memory-optimized) -----------------------------
struct ZtmExtractor {
  const char* line;
  Entry* outArr;
  int* outCount;
  int maxCount;
  int minOffset;

  const char* patDir  = "\"key\":\"kierunek\",\"value\":\"";
  const char* patTime = "\"key\":\"czas\",\"value\":\"";
  int mDir = 0, mTime = 0;

  enum Cap { NONE, DIR, TIME } cap = NONE;
  bool esc = false;
  char buf[64];
  int  bufPos = 0;

  char curDir[32];
  char curTime[9];
  bool hasDir = false;
  bool hasTime = false;

  ZtmExtractor(const char* ln, Entry* arr, int* cnt, int mx, int offset)
  : line(ln), outArr(arr), outCount(cnt), maxCount(mx), minOffset(offset) {
    curDir[0] = '\0';
    curTime[0] = '\0';
    hasDir = false;
    hasTime = false;
  }

  void startCap(Cap c) { cap = c; esc = false; bufPos = 0; }

  void finishCap() {
    buf[bufPos] = '\0';
    if (cap == DIR) {
      strncpy_safe(curDir, buf, sizeof(curDir));
      sanitizeDirection(curDir, sizeof(curDir));
      hasDir = true;
    }
    if (cap == TIME) {
      strncpy_safe(curTime, buf, sizeof(curTime));
      hasTime = true;
    }
    cap = NONE;

    // Whenever we have both, we can add an entry
    if (hasDir && hasTime) {
      int mins = minutesUntil(curTime);
      addBest(outArr, *outCount, maxCount, line, curDir, curTime, mins, minOffset);
      curDir[0] = '\0';
      curTime[0] = '\0';
      hasDir = false;
      hasTime = false;
    }
  }

  void feed(char c) {
    if (cap != NONE) {
      if (esc) {
        if (bufPos < (int)sizeof(buf) - 1) buf[bufPos++] = c;
        esc = false;
        return;
      }
      if (c == '\\') { esc = true; return; }
      if (c == '"')  { finishCap(); return; }
      if (bufPos < (int)sizeof(buf) - 1) buf[bufPos++] = c;
      return;
    }

    // match patDir
    if (c == patDir[mDir]) {
      mDir++;
      if (patDir[mDir] == '\0') { mDir = 0; startCap(DIR); return; }
    } else {
      mDir = (c == patDir[0]) ? 1 : 0;
    }

    // match patTime
    if (c == patTime[mTime]) {
      mTime++;
      if (patTime[mTime] == '\0') { mTime = 0; startCap(TIME); return; }
    } else {
      mTime = (c == patTime[0]) ? 1 : 0;
    }
  }
};

static bool readNAndFeed(Client& c, long n, ZtmExtractor& ex, unsigned long timeoutMs = 35000) {
  unsigned long start = millis();
  long got = 0;
  while (got < n && millis() - start < timeoutMs) {
    if (c.available()) {
      int x = c.read();
      if (x >= 0) { ex.feed((char)x); got++; }
    } else {
      if (!c.connected() && !c.available()) break;
      delay(1);
    }
  }
  return got == n;
}

// ----------------------------- Arduino sketch -----------------------------
void setup() {
  Serial.begin(115200);
  oled.begin();
  oled.setFont(u8g2_font_6x10_tr);
  oled.clearBuffer();
  oled.drawStr(0, 12, "ZTM OLED boot...");
  oled.sendBuffer();

  while (!Serial);

  Serial.println("=== Arduino ZTM API Client (OPTIMIZED) ===");
  Serial.println("Board: Arduino Uno R4 WiFi (WiFiS3)");
  Serial.println("Memory-optimized version with char arrays");
  Serial.println();

  connectWiFi();
  syncTime();

  ssl.setCACert(root_ca);
  Serial.println("Certificate set in setup.");

  // Start web server
  Serial.println("\n=== Starting Web Server ===");
  waitForIp(15000);
  IPAddress ip = WiFi.localIP();
  
  Serial.println("========================================");
  Serial.print("WEB SERVER URL: http://");
  Serial.println(ip);
  Serial.println("========================================");
  
  server.begin();
  Serial.println("HTTP server started on port 80");

  // Start mDNS
  if (mdns.begin(ip, HOSTNAME)) {
    mdns.addServiceRecord("_http._tcp", 80, MDNSServiceTCP);
    Serial.print("mDNS: http://");
    Serial.print(HOSTNAME);
    Serial.println(".local/");
    Serial.println("(Try mDNS if IP doesn't work)");
  } else {
    Serial.println("mDNS failed - use IP address above");
  }
  Serial.println("========================================\n");

  Serial.println("Setup complete.");
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi disconnected, reconnecting...");
    connectWiFi();
  }

  timeClient.update();

  unsigned long now = millis();
  
  // Debug: Print status every 5 seconds
  static unsigned long lastDebugPrint = 0;
  if (now - lastDebugPrint >= 5000) {
    Serial.print("Loop running - State: ");
    Serial.print(fetchState == IDLE ? "IDLE" : (fetchState == FETCHING_TRAMS ? "FETCHING_TRAMS" : "FETCHING_BUSES"));
    Serial.print(", Tram count: ");
    Serial.print(tramCount);
    Serial.print(", Bus count: ");
    Serial.println(busCount);
    lastDebugPrint = now;
  }
  
  // Display switching (always smooth, never blocked)
  if (lastSwitchTime == 0 || (now - lastSwitchTime >= SWITCH_INTERVAL)) {
    showTrams = !showTrams;
    lastSwitchTime = now;
  }

  // Refresh times continuously (every second) - no API call needed
  static unsigned long lastTimeRefresh = 0;
  if (now - lastTimeRefresh >= 1000) {
    refreshEntryTimes(tramEntries, tramCount, TRAM_MIN_OFFSET);
    refreshEntryTimes(busEntries, busCount, BUS_MIN_OFFSET);
    lastTimeRefresh = now;
  }

  // Display current view (always show data if available, even during fetch)
  if (showTrams) {
    if (tramCount > 0) {
      char tramTitle[48];
      snprintf(tramTitle, sizeof(tramTitle), "%s %s", TRAM_STOP_NAME, TRAM_STOP_NR);
      drawStopTable(tramTitle, tramEntries, tramCount, 5);
    } else {
      drawStatus("Fetching TRAMS...");
    }
  } else {
    if (busCount > 0) {
      char busTitle[48];
      snprintf(busTitle, sizeof(busTitle), "%s %s", BUS_STOP_NAME, BUS_STOP_NR);
      drawStopTable(busTitle, busEntries, busCount, 5);
    } else {
      drawStatus("Fetching BUSES...");
    }
  }

  // Non-blocking incremental fetching (one line per loop iteration)
  // Start immediately on first run or if we have no data, otherwise wait for interval
  bool shouldStartFetch = false;
  if (!firstFetchDone || (tramCount == 0 && busCount == 0)) {
    // First fetch or no data - start immediately
    shouldStartFetch = (fetchState == IDLE);
  } else {
    // Subsequent fetches - wait for interval
    shouldStartFetch = (now - lastFullFetch >= FETCH_INTERVAL);
  }
  
  if (shouldStartFetch && fetchState == IDLE) {
    fetchState = FETCHING_TRAMS;
    currentTramLine = 0;
    currentBusLine = 0;
    lastFullFetch = now;
    firstFetchDone = true;
    Serial.println("\n=== Starting fetch cycle ===");
  }

  // Process one line fetch per loop iteration
  if (fetchState == FETCHING_TRAMS) {
    // Skip lines that are marked to skip
    while (currentTramLine < TRAM_LINE_COUNT && 
           tramLineSkipUntil[currentTramLine] > now) {
      Serial.print("Tram line ");
      Serial.print(TRAM_LINES[currentTramLine]);
      Serial.println("... SKIPPED");
      currentTramLine++;
    }

    if (currentTramLine < TRAM_LINE_COUNT) {
      Serial.print("Fetching tram line ");
      Serial.print(TRAM_LINES[currentTramLine]);
      Serial.print("... ");
      
      bool ok = fetchLine(TRAM_LINES[currentTramLine], TRAM_STOP_ID, TRAM_STOP_NR, 
                         tramEntries, tramCount, MAX_ROWS, TRAM_MIN_OFFSET);
      Serial.println(ok ? "OK" : "FAILED");
      
      // Check if this line has valid entries
      if (ok) {
        bool hasValidEntries = false;
        for (int j = 0; j < tramCount; j++) {
          if (strcmp(tramEntries[j].line, TRAM_LINES[currentTramLine]) == 0) {
            if (tramEntries[j].minutes >= TRAM_MIN_OFFSET && tramEntries[j].minutes <= 45) {
              hasValidEntries = true;
              break;
            }
          }
        }
        
        if (!hasValidEntries) {
          tramLineSkipUntil[currentTramLine] = now + 1800000;  // Skip for 30 minutes
          Serial.println("  -> No arrivals in 45 mins, skipping for 30 minutes");
        }
      }
      
      sortEntries(tramEntries, tramCount);
      removeDuplicates(tramEntries, tramCount);
      currentTramLine++;
    } else {
      // All tram lines fetched, move to buses
      fetchState = FETCHING_BUSES;
      Serial.println("--- Tram fetch complete, starting buses ---");
    }
  } else if (fetchState == FETCHING_BUSES) {
    // Skip lines that are marked to skip
    while (currentBusLine < BUS_LINE_COUNT && 
           busLineSkipUntil[currentBusLine] > now) {
      Serial.print("Bus line ");
      Serial.print(BUS_LINES[currentBusLine]);
      Serial.println("... SKIPPED");
      currentBusLine++;
    }

    if (currentBusLine < BUS_LINE_COUNT) {
      Serial.print("Fetching bus line ");
      Serial.print(BUS_LINES[currentBusLine]);
      Serial.print("... ");
      
      bool ok = fetchLine(BUS_LINES[currentBusLine], BUS_STOP_ID, BUS_STOP_NR, 
                         busEntries, busCount, MAX_ROWS, BUS_MIN_OFFSET);
      Serial.println(ok ? "OK" : "FAILED");
      
      // Check if this line has valid entries
      if (ok) {
        bool hasValidEntries = false;
        for (int j = 0; j < busCount; j++) {
          if (strcmp(busEntries[j].line, BUS_LINES[currentBusLine]) == 0) {
            if (busEntries[j].minutes >= BUS_MIN_OFFSET && busEntries[j].minutes <= 45) {
              hasValidEntries = true;
              break;
            }
          }
        }
        
        if (!hasValidEntries) {
          busLineSkipUntil[currentBusLine] = now + 1800000;  // Skip for 30 minutes
          Serial.println("  -> No arrivals in 45 mins, skipping for 30 minutes");
        }
      }
      
      sortEntries(busEntries, busCount);
      removeDuplicates(busEntries, busCount);
      currentBusLine++;
    } else {
      // All lines fetched, done
      fetchState = IDLE;
      Serial.println("=== Fetch cycle complete ===");
    }
  }

  // Handle HTTP requests (non-blocking)
  handleHttpRequest();
  
  // Keep mDNS responding
  mdns.run();

  delay(50);  // Small delay to avoid tight loop, allows display updates
}

// ----------------------------- Core fetch -----------------------------
bool fetchLine(const char* line,
               const char* stopId,
               const char* stopNr,
               Entry* outArr,
               int& outCount,
               int maxCount,
               int minOffset) {

  unsigned long fetchStart = millis();
  const unsigned long MAX_FETCH_TIME_MS = 40000;

  // Build path (using String for convenience, but only temporarily)
  String path = String(API_PATH)
              + "/?id=" + REQUEST_ID
              + "&busstopId=" + stopId
              + "&busstopNr=" + stopNr
              + "&line=" + line
              + "&apikey=" + API_KEY;

  // New TLS session each request
  if (ssl.connected()) ssl.stop();
  delay(250);
  
  if (millis() - fetchStart > MAX_FETCH_TIME_MS) {
    Serial.print("[FETCH_TIMEOUT_START]");
    return false;
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.print("[WIFI_LOST]");
    return false;
  }

  ssl.setCACert(root_ca);
  ssl.setTimeout(8000);

  if (!ssl.connect(API_HOST, API_PORT)) {
    Serial.print("[SSL_CONNECT_FAIL]");
    ssl.stop();
    return false;
  }
  
  delay(80);

  // Send request
  String req = "GET " + path + " HTTP/1.1\r\n";
  req += "Host: " + String(API_HOST) + "\r\n";
  req += "Cache-Control: no-cache\r\n";
  req += "Connection: close\r\n";
  req += "User-Agent: Arduino/1.0\r\n";
  req += "Accept: application/json\r\n";
  req += "\r\n";

  ssl.print(req);
  ssl.flush();

  // Read status line
  char statusLine[256];
  unsigned long remainingTime = MAX_FETCH_TIME_MS - (millis() - fetchStart);
  if (remainingTime < 3000) remainingTime = 3000;
  if (!readLine(ssl, statusLine, sizeof(statusLine), remainingTime)) {
    Serial.print("[NO_STATUS]");
    ssl.stop();
    return false;
  }

  int statusCode = 0;
  char* sp1 = strchr(statusLine, ' ');
  if (sp1) {
    char* sp2 = strchr(sp1 + 1, ' ');
    if (sp2) {
      statusCode = atoi(sp1 + 1);
    }
  }

  if (statusCode != 200) {
    Serial.print("[HTTP ");
    Serial.print(statusCode);
    Serial.print("]");
    ssl.stop();
    return false;
  }

  // Read headers
  bool isChunked = false;
  long contentLength = -1;
  char headerLine[256];

  while (true) {
    if (millis() - fetchStart > MAX_FETCH_TIME_MS) {
      Serial.print("[FETCH_TIMEOUT_IN_HEADERS]");
      ssl.stop();
      return false;
    }
    
    remainingTime = MAX_FETCH_TIME_MS - (millis() - fetchStart);
    if (remainingTime < 2000) remainingTime = 2000;
    
    if (!readLine(ssl, headerLine, sizeof(headerLine), remainingTime)) {
      Serial.print("[HDR_TIMEOUT]");
      ssl.stop();
      return false;
    }
    
    if (headerLine[0] == '\0') break;

    // Check for chunked encoding (case-insensitive check)
    char lower[256];
    int len = strlen(headerLine);
    if (len < 256) {
      for (int i = 0; i < len; i++) {
        lower[i] = tolower(headerLine[i]);
      }
      lower[len] = '\0';
      
      if (strstr(lower, "transfer-encoding:") != NULL && strstr(lower, "chunked") != NULL) {
        isChunked = true;
      }
      if (strstr(lower, "content-length:") != NULL) {
        char* clPos = strstr(lower, "content-length:");
        if (clPos) {
          contentLength = atol(clPos + 15);
        }
      }
    }
  }

  // Stream parse body
  int before = outCount;
  ZtmExtractor ex(line, outArr, &outCount, maxCount, minOffset);

  if (isChunked) {
    // Decode chunked body
    while (true) {
      if (millis() - fetchStart > MAX_FETCH_TIME_MS) {
        Serial.print("[FETCH_TIMEOUT_IN_CHUNKS]");
        ssl.stop();
        return false;
      }
      
      remainingTime = MAX_FETCH_TIME_MS - (millis() - fetchStart);
      if (remainingTime < 2000) remainingTime = 2000;
      
      char chunkLine[64];
      if (!readLine(ssl, chunkLine, sizeof(chunkLine), remainingTime)) {
        Serial.print("[CHUNK_LEN_TIMEOUT]");
        ssl.stop();
        return false;
      }
      
      if (chunkLine[0] == '\0') continue;

      long chunkSize = parseHex(chunkLine);
      if (chunkSize <= 0) {
        // Consume trailers
        while (true) {
          char t[256];
          if (!readLine(ssl, t, sizeof(t), 3000)) break;
          if (t[0] == '\0') break;
        }
        break;
      }

      remainingTime = MAX_FETCH_TIME_MS - (millis() - fetchStart);
      if (remainingTime < 2000) {
        Serial.print("[FETCH_TIMEOUT_BEFORE_CHUNK_DATA]");
        ssl.stop();
        return false;
      }
      
      if (!readNAndFeed(ssl, chunkSize, ex, remainingTime)) {
        Serial.print("[CHUNK_DATA_TIMEOUT]");
        ssl.stop();
        return false;
      }
      consumeCRLF(ssl);
    }
  } else if (contentLength >= 0) {
    remainingTime = MAX_FETCH_TIME_MS - (millis() - fetchStart);
    if (remainingTime < 2000) {
      Serial.print("[FETCH_TIMEOUT_BEFORE_BODY]");
      ssl.stop();
      return false;
    }
    
    if (!readNAndFeed(ssl, contentLength, ex, remainingTime)) {
      Serial.print("[BODY_TIMEOUT]");
      ssl.stop();
      return false;
    }
  } else {
    // Unknown length: read until close/idle
    unsigned long start = millis();
    unsigned long last  = millis();
    unsigned long maxReadTime = MAX_FETCH_TIME_MS - (millis() - fetchStart);
    if (maxReadTime < 2000) maxReadTime = 2000;
    
    while (millis() - start < maxReadTime) {
      if (millis() - fetchStart > MAX_FETCH_TIME_MS) {
        Serial.print("[FETCH_TIMEOUT_IN_UNKNOWN_BODY]");
        ssl.stop();
        return false;
      }
      while (ssl.available()) {
        int x = ssl.read();
        if (x >= 0) { ex.feed((char)x); last = millis(); }
      }
      if (!ssl.connected() && !ssl.available()) break;
      if (millis() - last > 4000) break;
      delay(1);
    }
  }

  ssl.stop();

  int added = outCount - before;
  Serial.print("[OK added=");
  Serial.print(added);
  Serial.print("]");
  return true;
}

// ----------------------------- Utilities -----------------------------
void connectWiFi() {
  Serial.print("WiFi Connect...");
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(400);
    Serial.print(".");
    if (millis() - start > 30000) {
      Serial.println("\nWiFi connect timeout; retrying...");
      start = millis();
    }
  }

  Serial.println(" Done.");
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());
  Serial.print("RSSI: ");
  Serial.println(WiFi.RSSI());
}

void syncTime() {
  timeClient.begin();
  Serial.print("NTP Sync...");
  int retry = 0;
  while (!timeClient.update() && retry < 20) {
    delay(300);
    retry++;
    Serial.print(".");
  }
  Serial.println(" Done.");
}

void sortEntries(Entry* arr, int n) {
  for (int i = 0; i < n - 1; i++) {
    int best = i;
    for (int j = i + 1; j < n; j++) {
      if (arr[j].minutes < arr[best].minutes) best = j;
    }
    if (best != i) {
      Entry tmp = arr[i];
      arr[i] = arr[best];
      arr[best] = tmp;
    }
  }
}

// Remove duplicate entries (same line, direction, and time)
void removeDuplicates(Entry* arr, int& n) {
  int writeIdx = 0;
  for (int i = 0; i < n; i++) {
    bool isDuplicate = false;
    // Check if this entry is a duplicate of any entry we've already kept
    for (int j = 0; j < writeIdx; j++) {
      if (strcmp(arr[i].line, arr[j].line) == 0 &&
          strcmp(arr[i].direction, arr[j].direction) == 0 &&
          strcmp(arr[i].hhmmss, arr[j].hhmmss) == 0) {
        isDuplicate = true;
        break;
      }
    }
    if (!isDuplicate) {
      if (writeIdx != i) {
        arr[writeIdx] = arr[i];
      }
      writeIdx++;
    }
  }
  n = writeIdx;
}

int minutesUntil(const char* hhmmss) {
  int h, m, s;
  if (sscanf(hhmmss, "%d:%d:%d", &h, &m, &s) != 3) return -1;

  int nowH = timeClient.getHours();
  int nowM = timeClient.getMinutes();
  int nowS = timeClient.getSeconds();

  long nowSec = (long)nowH * 3600 + (long)nowM * 60 + nowS;
  long depSec = (long)h * 3600 + (long)m * 60 + s;
  long delta = depSec - nowSec;

  if (delta < 0) delta += 86400; // next day
  int mins = (int)(delta / 60);
  if (mins > 1440) return -1;
  return mins;
}

static void drawStopTable(const char* title, Entry* arr, int n, int maxRowsToShow) {
  oled.clearBuffer();

  // Title
  oled.setFont(u8g2_font_6x10_tr);
  oled.drawStr(0, 10, title);

  // Divider line
  oled.drawHLine(0, 12, 128);

  if (n == 0) {
    oled.drawStr(0, 28, "No data / API fail");
    oled.sendBuffer();
    return;
  }

  int rows = n;
  if (rows > maxRowsToShow) rows = maxRowsToShow;

  int y = 24;
  for (int i = 0; i < rows; i++) {
    // Left: line number
    oled.setFont(u8g2_font_6x10_tr);
    oled.setCursor(0, y);
    oled.print(arr[i].line);

    // Middle: minutes
    oled.setCursor(30, y);
    if (arr[i].minutes < 1) {
      oled.print("<1m");
    } else {
      oled.print(arr[i].minutes);
      oled.print("m");
    }

    // Right: direction (truncate to fit)
    char dir[32];
    strncpy_safe(dir, arr[i].direction, sizeof(dir));
    while (oled.getStrWidth(dir) > 76 && strlen(dir) > 0) {
      dir[strlen(dir) - 1] = '\0';
    }
    oled.setCursor(52, y);
    oled.print(dir);

    y += 10;
    if (y > 64) break;
  }

  oled.sendBuffer();
}

static void drawStatus(const char* msg) {
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x10_tr);
  oled.drawStr(0, 12, "ZTM Warsaw");
  oled.drawHLine(0, 14, 128);
  oled.drawStr(0, 32, msg);
  oled.sendBuffer();
}

void refreshEntryTimes(Entry* arr, int& n, int minOffset) {
  if (n == 0) return;
  
  // Recalculate minutes from stored hhmmss
  for (int i = 0; i < n; i++) {
    int newMins = minutesUntil(arr[i].hhmmss);
    if (newMins >= 0) {
      arr[i].minutes = newMins;
    } else {
      arr[i].minutes = -1;  // Mark as expired
    }
  }
  
  // Filter out expired entries, entries < minOffset, and entries > 45 minutes
  int writeIdx = 0;
  for (int i = 0; i < n; i++) {
    if (arr[i].minutes >= minOffset && arr[i].minutes <= 45) {
      if (writeIdx != i) {
        arr[writeIdx] = arr[i];
      }
      writeIdx++;
    }
  }
  n = writeIdx;
  
  // Re-sort after updating times
  sortEntries(arr, n);
  removeDuplicates(arr, n);
}

// Helper function to replace Unicode escape sequence (uXXXX) with a character
static void replaceUnicodeEscape(char* str, const char* escape, char replacement) {
  char* pos = strstr(str, escape);
  while (pos != NULL) {
    // Replace "uXXXX" (5 chars) with single character
    size_t len = strlen(pos + 5);
    memmove(pos + 1, pos + 5, len + 1);
    *pos = replacement;
    pos = strstr(str, escape);
  }
}

// Helper function to replace URL-encoded sequence (%XX%XX) with a character
static void replaceUrlEncoded(char* str, const char* encoded, char replacement) {
  char* pos = strstr(str, encoded);
  while (pos != NULL) {
    // Replace "%XX%XX" (6 chars) with single character
    size_t len = strlen(pos + 6);
    memmove(pos + 1, pos + 6, len + 1);
    *pos = replacement;
    pos = strstr(str, encoded);
  }
}

void sanitizeDirection(char* dir, size_t maxLen) {
  // Replace Unicode escape sequences (uXXXX format) with actual Polish characters
  // Lowercase
  replaceUnicodeEscape(dir, "u0105", 'ą');  // ą (a with ogonek)
  replaceUnicodeEscape(dir, "u0107", 'ć');  // ć (c with acute)
  replaceUnicodeEscape(dir, "u0119", 'ę');  // ę (e with ogonek)
  replaceUnicodeEscape(dir, "u0142", 'ł');  // ł (l with stroke)
  replaceUnicodeEscape(dir, "u0144", 'ń');  // ń (n with acute)
  replaceUnicodeEscape(dir, "u00f3", 'ó');  // ó (o with acute)
  replaceUnicodeEscape(dir, "u015b", 'ś');  // ś (s with acute)
  replaceUnicodeEscape(dir, "u017a", 'ź');  // ź (z with acute)
  replaceUnicodeEscape(dir, "u017c", 'ż');  // ż (z with dot above)
  
  // Uppercase
  replaceUnicodeEscape(dir, "u0104", 'Ą');  // Ą
  replaceUnicodeEscape(dir, "u0106", 'Ć');  // Ć
  replaceUnicodeEscape(dir, "u0118", 'Ę');  // Ę
  replaceUnicodeEscape(dir, "u0141", 'Ł');  // Ł
  replaceUnicodeEscape(dir, "u0143", 'Ń');  // Ń
  replaceUnicodeEscape(dir, "u00d3", 'Ó');  // Ó
  replaceUnicodeEscape(dir, "u015a", 'Ś');  // Ś
  replaceUnicodeEscape(dir, "u0179", 'Ź');  // Ź
  replaceUnicodeEscape(dir, "u017b", 'Ż');  // Ż
  
  // Replace URL-encoded sequences (%XX%XX format) with actual Polish characters
  // Lowercase
  replaceUrlEncoded(dir, "%C4%85", 'ą');  // ą
  replaceUrlEncoded(dir, "%C4%87", 'ć');  // ć
  replaceUrlEncoded(dir, "%C4%99", 'ę');  // ę
  replaceUrlEncoded(dir, "%C5%82", 'ł');  // ł
  replaceUrlEncoded(dir, "%C5%84", 'ń');  // ń
  replaceUrlEncoded(dir, "%C3%B3", 'ó');  // ó
  replaceUrlEncoded(dir, "%C5%9B", 'ś');  // ś
  replaceUrlEncoded(dir, "%C5%BA", 'ź');  // ź
  replaceUrlEncoded(dir, "%C5%BC", 'ż');  // ż
  
  // Uppercase
  replaceUrlEncoded(dir, "%C4%84", 'Ą');  // Ą
  replaceUrlEncoded(dir, "%C4%86", 'Ć');  // Ć
  replaceUrlEncoded(dir, "%C4%98", 'Ę');  // Ę
  replaceUrlEncoded(dir, "%C5%81", 'Ł');  // Ł
  replaceUrlEncoded(dir, "%C5%83", 'Ń');  // Ń
  replaceUrlEncoded(dir, "%C3%93", 'Ó');  // Ó
  replaceUrlEncoded(dir, "%C5%9A", 'Ś');  // Ś
  replaceUrlEncoded(dir, "%C5%B9", 'Ź');  // Ź
  replaceUrlEncoded(dir, "%C5%BB", 'Ż');  // Ż
  
  // Ensure null termination
  if (strlen(dir) >= maxLen) {
    dir[maxLen - 1] = '\0';
  }
}

void strncpy_safe(char* dest, const char* src, size_t destSize) {
  if (destSize == 0) return;
  size_t i = 0;
  while (i < destSize - 1 && src[i] != '\0') {
    dest[i] = src[i];
    i++;
  }
  dest[i] = '\0';
}

// ----------------------------- Web Server Functions -----------------------------
static bool waitForIp(unsigned long timeoutMs) {
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    IPAddress ip = WiFi.localIP();
    if (ip[0] != 0 || ip[1] != 0 || ip[2] != 0 || ip[3] != 0) return true;
    delay(200);
  }
  return false;
}

bool readHttpLine(WiFiClient& c, String& out, unsigned long timeoutMs) {
  out = "";
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    while (c.available()) {
      char ch = (char)c.read();
      if (ch == '\r') continue;
      if (ch == '\n') return true;
      out += ch;
      if (out.length() > 400) return true;
    }
    if (!c.connected()) return out.length() > 0;
    delay(0);
  }
  return out.length() > 0;
}

// Escape HTML special characters
String htmlEscape(const char* s) {
  String out;
  while (*s) {
    char c = *s++;
    if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '&') out += "&amp;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

void streamScheduleHtml(WiFiClient& c) {
  IPAddress ip = WiFi.localIP();
  String ipStr = ip.toString();
  
  // Helper to stream chunks
  auto stream = [&](const char* s) {
    if (c.connected()) {
      c.print(s);
      c.flush();
    }
  };
  
  stream("<!doctype html><html lang='en'><head>");
  stream("<meta charset='utf-8'>");
  stream("<meta name='viewport' content='width=device-width, initial-scale=1, viewport-fit=cover'>");
  stream("<meta http-equiv='refresh' content='30'>");  // Auto-refresh every 30 seconds
  stream("<title>ZTM Warsaw Schedules</title>");
  stream("<style>");
  stream(":root{--bg:#0b1020;--card:#121a33;--muted:#93a4c7;--text:#e9efff;--accent:#6ee7ff;--accent2:#a78bfa;--ok:#34d399;}");
  stream("*{box-sizing:border-box}");
  stream("body{margin:0;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Helvetica,Arial;background:radial-gradient(1200px 800px at 20% 10%, rgba(110,231,255,.18), transparent 55%), radial-gradient(900px 700px at 80% 20%, rgba(167,139,250,.18), transparent 55%), var(--bg);color:var(--text);}");
  stream(".wrap{max-width:900px;margin:0 auto;padding:18px 16px 40px}");
  stream(".top{display:flex;gap:12px;align-items:center;justify-content:space-between;flex-wrap:wrap;margin-bottom:20px}");
  stream(".title h1{margin:0;font-size:22px;letter-spacing:.2px}");
  stream(".sub{color:var(--muted);font-size:13px;margin-top:4px}");
  stream(".pill{display:inline-flex;align-items:center;gap:8px;padding:10px 12px;border-radius:14px;background:rgba(255,255,255,.06);border:1px solid rgba(255,255,255,.08)}");
  stream(".dot{width:10px;height:10px;border-radius:999px;background:var(--ok);box-shadow:0 0 0 4px rgba(52,211,153,.18)}");
  stream(".grid{display:grid;grid-template-columns:1fr;gap:14px}");
  stream("@media(min-width:780px){.grid{grid-template-columns:1fr 1fr}}");
  stream(".card{background:rgba(18,26,51,.72);border:1px solid rgba(255,255,255,.10);border-radius:18px;padding:16px;backdrop-filter:blur(10px)}");
  stream(".card h2{margin:0 0 12px;font-size:16px;color:#dbe6ff;border-bottom:1px solid rgba(255,255,255,.1);padding-bottom:8px}");
  stream(".table{width:100%;border-collapse:collapse}");
  stream(".table tr{border-bottom:1px solid rgba(255,255,255,.08)}");
  stream(".table tr:last-child{border-bottom:none}");
  stream(".table td{padding:10px 8px;font-size:14px}");
  stream(".table td:first-child{font-weight:700;color:var(--accent);width:50px}");
  stream(".table td:nth-child(2){font-weight:600;color:var(--ok);width:60px;text-align:right}");
  stream(".table td:last-child{color:var(--text)}");
  stream(".empty{text-align:center;color:var(--muted);padding:20px;font-size:14px}");
  stream(".status{font-size:12px;color:var(--muted);margin-top:8px}");
  stream("</style>");
  stream("</head><body>");
  stream("<div class='wrap'>");
  
  stream("<div class='top'>");
  stream("  <div class='title'>");
  stream("    <h1>ZTM Warsaw Schedules</h1>");
  stream("    <div class='sub'>Live tram and bus departures</div>");
  stream("  </div>");
  stream("  <div class='pill'><span class='dot'></span><div>");
  stream("    <div style='font-weight:700'>Online</div>");
  c.print("    <div class='sub'>http://");
  c.print(ipStr);
  stream("/</div>");
  stream("  </div></div>");
  stream("</div>");
  
  stream("<div class='grid'>");
  
  // Tram schedule
  stream("<div class='card'>");
  c.print("  <h2>🚊 ");
  c.print(htmlEscape(TRAM_STOP_NAME));
  c.print(" ");
  c.print(TRAM_STOP_NR);
  stream("</h2>");
  if (tramCount > 0) {
    stream("  <table class='table'>");
    int rowsToShow = (tramCount < 10) ? tramCount : 10;
    for (int i = 0; i < rowsToShow; i++) {
      stream("    <tr>");
      c.print("      <td>");
      c.print(tramEntries[i].line);
      stream("</td>");
      c.print("      <td>");
      if (tramEntries[i].minutes < 1) {
        stream("&lt;1m");
      } else {
        c.print(tramEntries[i].minutes);
        stream("m");
      }
      stream("</td>");
      c.print("      <td>");
      c.print(htmlEscape(tramEntries[i].direction));
      stream("</td>");
      stream("    </tr>");
    }
    stream("  </table>");
  } else {
    stream("  <div class='empty'>No tram data available</div>");
  }
  stream("  <div class='status'>");
  c.print("    ");
  c.print(tramCount);
  stream(" departures");
  stream("  </div>");
  stream("</div>");
  
  // Bus schedule
  stream("<div class='card'>");
  c.print("  <h2>🚌 ");
  c.print(htmlEscape(BUS_STOP_NAME));
  c.print(" ");
  c.print(BUS_STOP_NR);
  stream("</h2>");
  if (busCount > 0) {
    stream("  <table class='table'>");
    int rowsToShow = (busCount < 10) ? busCount : 10;
    for (int i = 0; i < rowsToShow; i++) {
      stream("    <tr>");
      c.print("      <td>");
      c.print(busEntries[i].line);
      stream("</td>");
      c.print("      <td>");
      if (busEntries[i].minutes < 1) {
        stream("&lt;1m");
      } else {
        c.print(busEntries[i].minutes);
        stream("m");
      }
      stream("</td>");
      c.print("      <td>");
      c.print(htmlEscape(busEntries[i].direction));
      stream("</td>");
      stream("    </tr>");
    }
    stream("  </table>");
  } else {
    stream("  <div class='empty'>No bus data available</div>");
  }
  stream("  <div class='status'>");
  c.print("    ");
  c.print(busCount);
  stream(" departures");
  stream("  </div>");
  stream("</div>");
  
  stream("</div>");
  stream("</div></body></html>");
}

void handleHttpRequest() {
  WiFiClient c = server.available();
  if (!c) return;
  
  c.setTimeout(2000);
  
  // Read request line
  String line;
  if (!readHttpLine(c, line, 300)) { c.stop(); return; }
  line.trim();
  
  int sp1 = line.indexOf(' ');
  int sp2 = line.indexOf(' ', sp1 + 1);
  String method = (sp1 > 0) ? line.substring(0, sp1) : "";
  String path = (sp2 > sp1) ? line.substring(sp1 + 1, sp2) : "/";
  
  // Skip remaining headers
  unsigned long headerStart = millis();
  while (millis() - headerStart < 2000) {
    String h;
    if (!readHttpLine(c, h, 300)) break;
    h.trim();
    if (h.length() == 0) break;
  }
  
  // Handle GET /
  if (method == "GET" && path == "/") {
    if (!c.connected()) { c.stop(); return; }
    
    c.print("HTTP/1.0 200 OK\r\n");
    c.print("Content-Type: text/html; charset=utf-8\r\n");
    c.print("Connection: close\r\n");
    c.print("Cache-Control: no-store\r\n\r\n");
    c.flush();
    
    streamScheduleHtml(c);
    c.stop();
    return;
  }
  
  // 404
  c.print("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\nNot Found");
  c.stop();
}
