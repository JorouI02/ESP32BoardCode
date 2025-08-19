// SdMirror.cpp — debug + нов файл при всяко монтиране; копира само новите редове
#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <LittleFS.h>
#include <time.h>

// --- Твоите SD пинове ---
static const int SD_CS   = 16;
static const int SD_SCK  = 32;
static const int SD_MOSI = 25;
static const int SD_MISO = 23;

// Източници (LittleFS)
static const char* SRC1 = "/thermo_log.csv";
static const char* SRC2 = "/thermo_pretty.log";

// Папка за логове на SD и префикси
static const char* SD_DIR   = "/sdlogs";
static const char* PREFIX1  = "thermo_log_";
static const char* PREFIX2  = "thermo_pretty_";
static const char* CSV_HEADER = "datetime,T1,T2,T3,T4,T5,T6\n";

// Настройки
static const uint32_t SD_FREQ_FAST      = 10000000;  // 10 MHz
static const uint32_t SD_FREQ_SAFE      =  4000000;  // 4  MHz
static const uint32_t FIRST_DELAY_MS    = 2000;      // изчакай след boot
static const uint32_t MIRROR_PERIOD_MS  = 5000;      // 5 s за тест
static const uint32_t REMOUNT_PERIOD_MS = 1000;      // 1 s опит за монтаж, ако липсва

static SPIClass sdSPI(HSPI);
static bool sd_ready = false;
static unsigned long t0 = 0;
static unsigned long lastMirror = 0;
static unsigned long lastRemount = 0;
static const size_t BACKFILL_BYTES = 16 * 1024;  // колко от „опашката“ да копираме при нова сесия

// текущи SD файлове
static String dst1Path, dst2Path;
// от кои байтове нататък копираме
static size_t src1_lastPos = 0;
static size_t src2_lastPos = 0;

static void dbg(const char* s) { Serial.println(s); }

static bool mountSD() {
  pinMode(SD_CS, OUTPUT); digitalWrite(SD_CS, HIGH);
  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);

  dbg("[SDM] Try mount @10MHz");
  if (SD.begin(SD_CS, sdSPI, SD_FREQ_FAST)) return true;
  delay(100);
  dbg("[SDM] Try mount @4MHz");
  return SD.begin(SD_CS, sdSPI, SD_FREQ_SAFE);
}

static String stampFile() {
  struct tm ti;
  if (getLocalTime(&ti, 100)) {
    char buf[20]; strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &ti);
    return String(buf);
  }
  char fb[24]; snprintf(fb, sizeof(fb), "uptime_%lu", (unsigned long)(millis()/1000));
  return String(fb);
}

static void ensureSdDir() {
  if (!SD.exists(SD_DIR)) {
    SD.mkdir(SD_DIR);
    Serial.println("[SDM] Created /sdlogs");
  }
}
// ако тръгваме от средата на файл, премести позицията до следващия нов ред
static size_t seekToNextLine(File &src, size_t pos) {
  if (pos == 0) return 0;
  src.seek(pos);
  while (src.available()) {
    int c = src.read();
    pos++;
    if (c == '\n') break;
  }
  return pos;
}
static bool mirrorTail(const char* srcPath, const String& dstPath, size_t& lastPos, const char* tag) {
  if (!LittleFS.exists(srcPath)) return false;

  File src = LittleFS.open(srcPath, FILE_READ);
  if (!src) { Serial.printf("[SDM] open src FAIL %s\n", srcPath); return false; }

  size_t srcSize = src.size();
  if (srcSize <= lastPos) { src.close(); return false; }

  File dst = SD.open(dstPath.c_str(), FILE_APPEND);
  if (!dst) { src.close(); Serial.printf("[SDM] open dst FAIL %s\n", dstPath.c_str()); return false; }

  src.seek(lastPos);
  size_t toCopy = srcSize - lastPos;
  Serial.printf("[SDM] %s: appending %u bytes\n", tag, (unsigned)toCopy);

  uint8_t buf[1024];
  while (true) {
    size_t n = src.read(buf, sizeof(buf));
    if (!n) break;
    dst.write(buf, n);
    lastPos += n;
  }
  dst.flush();
  dst.close();
  src.close();

  return true;
}

static void startNewSdSession() {
  ensureSdDir();
  String ts = stampFile();

  dst1Path = String(SD_DIR) + "/" + PREFIX1 + ts + ".csv";
  dst2Path = String(SD_DIR) + "/" + PREFIX2 + ts + ".log";

  // нов CSV с header
  if (File f = SD.open(dst1Path.c_str(), FILE_WRITE)) {
    f.print(CSV_HEADER);
    f.close();
  }
  // нов pretty с бележка
  if (File f2 = SD.open(dst2Path.c_str(), FILE_WRITE)) {
    f2.printf("Session started: %s\n", ts.c_str());
    f2.close();
  }

  // вземи размерите на източниците
  size_t s1 = 0, s2 = 0;
  if (File s = LittleFS.open(SRC1, FILE_READ)) { s1 = s.size(); s.close(); }
  if (File s = LittleFS.open(SRC2, FILE_READ)) { s2 = s.size(); s.close(); }

  // lastPos = опашка от BACKFILL_BYTES (или 0), подравнена към следващ '\n'
  src1_lastPos = (s1 > BACKFILL_BYTES) ? (s1 - BACKFILL_BYTES) : 0;
  src2_lastPos = (s2 > BACKFILL_BYTES) ? (s2 - BACKFILL_BYTES) : 0;

  // ако тръгваме от средата — прескочи до следващ ред, за да няма „половин ред“
  if (s1 && src1_lastPos) {
    if (File s = LittleFS.open(SRC1, FILE_READ)) {
      src1_lastPos = seekToNextLine(s, src1_lastPos);
      s.close();
    }
  }
  if (s2 && src2_lastPos) {
    if (File s = LittleFS.open(SRC2, FILE_READ)) {
      src2_lastPos = seekToNextLine(s, src2_lastPos);
      s.close();
    }
  }

  // направи еднократен backfill веднага, за да НЕ останат празни файловете
  mirrorTail(SRC1, dst1Path, src1_lastPos, "CSV");
  mirrorTail(SRC2, dst2Path, src2_lastPos, "PRETTY");
}


// публични
void setupSdMirror() {
  t0 = millis();
  if (mountSD()) {
    sd_ready = true;
    Serial.println("[SDM] Mounted");
    startNewSdSession();
  } else {
    sd_ready = false;
    Serial.println("[SDM] Mount FAIL (no card or wiring)");
  }
}

void loopSdMirror() {
  if (millis() - t0 < FIRST_DELAY_MS) return;

  if (!sd_ready) {
    if (millis() - lastRemount >= REMOUNT_PERIOD_MS) {
      lastRemount = millis();
      if (mountSD()) {
        sd_ready = true;
        Serial.println("[SDM] Mounted (later)");
        startNewSdSession();
      } else {
        // оставаме неготови, ще опитаме пак
      }
    }
    return;
  }

  if (millis() - lastMirror >= MIRROR_PERIOD_MS) {
    lastMirror = millis();
    // копирай само новите редове след поставянето
    bool c1 = mirrorTail(SRC1, dst1Path, src1_lastPos, "CSV");
    bool c2 = mirrorTail(SRC2, dst2Path, src2_lastPos, "PRETTY");
    if (!c1 && !c2) {
      Serial.println("[SDM] Nothing new to mirror");
    }
  }
}
