// SdMirror.cpp  — нова логика: нови SD файлове при всяко монтиране + append-от-текущ момент
#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <LittleFS.h>
#include <time.h>

// --- SD пинове (както ги ползваш) ---
static const int SD_CS   = 16;
static const int SD_SCK  = 32;
static const int SD_MOSI = 25;
static const int SD_MISO = 23;

// Източници (в LittleFS)
static const char* SRC1 = "/thermo_log.csv";
static const char* SRC2 = "/thermo_pretty.log";

// Папка за логове на SD и префикси
static const char* SD_DIR   = "/sdlogs";
static const char* PREFIX1  = "thermo_log_";
static const char* PREFIX2  = "thermo_pretty_";

// Настройки
static const uint32_t SD_FREQ_FAST   = 10000000; // 10 MHz
static const uint32_t SD_FREQ_SAFE   =  4000000; // 4  MHz
static const uint32_t FIRST_DELAY_MS = 5000;     // изчакай преди първото огледало
static const uint32_t MIRROR_PERIOD_MS = 30000;  // през колко да огледалваме

static SPIClass sdSPI(HSPI);
static bool sd_ready = false;
static unsigned long t0 = 0;
static unsigned long lastMirror = 0;

// Динамични пътеки за SD файловете (сменят се при всяко монтиране)
static String dst1Path;
static String dst2Path;

// Запомняме „откъде нататък“ да копираме (за да НЕ копираме назад)
static size_t src1_lastPos = 0;
static size_t src2_lastPos = 0;

// ---------- помощни ----------

static bool mountSD() {
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);

  if (SD.begin(SD_CS, sdSPI, SD_FREQ_FAST)) return true;
  delay(100);
  return SD.begin(SD_CS, sdSPI, SD_FREQ_SAFE);
}

// форматиране на timestamp за имена: YYYYMMDD_HHMMSS
static String stampFile() {
  struct tm ti;
  if (getLocalTime(&ti, 100)) {
    char buf[20];
    strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &ti);
    return String(buf);
  }
  // fallback без NTP
  char fb[24];
  snprintf(fb, sizeof(fb), "uptime_%lu", (unsigned long)(millis()/1000));
  return String(fb);
}

static void ensureSdDir() {
  if (!SD.exists(SD_DIR)) {
    SD.mkdir(SD_DIR);
  }
}

// Създай НОВИ файлове на SD и позиционирай lastPos в края на източника
static void startNewSdSession() {
  ensureSdDir();
  String ts = stampFile();

  dst1Path = String(SD_DIR) + "/" + PREFIX1 + ts + ".csv";
  dst2Path = String(SD_DIR) + "/" + PREFIX2 + ts + ".log";

  // 1) за CSV — сложи хедър веднъж
  if (File f = SD.open(dst1Path.c_str(), FILE_WRITE)) {
    f.println("datetime,T1,T2,T3,T4,T5,T6");
    f.close();
  }

  // 2) pretty файл — по желание можеш да сложиш начало на сесия
  if (File f2 = SD.open(dst2Path.c_str(), FILE_WRITE)) {
    f2.printf("Session started: %s\n", stampFile().c_str());
    f2.close();
  }

  // 3) важна част: не копираме назад — започваме от текущия край на източниците
  src1_lastPos = 0;
  src2_lastPos = 0;

  // ако има източници, позиционирай lastPos на текущия им размер
  if (File s1 = LittleFS.open(SRC1, FILE_READ)) { src1_lastPos = s1.size(); s1.close(); }
  if (File s2 = LittleFS.open(SRC2, FILE_READ)) { src2_lastPos = s2.size(); s2.close(); }
}

// Копирай само НОВИТЕ байтове след lastPos; актуализирай lastPos
static void mirrorTail(const char* srcPath, const String& dstPath, size_t& lastPos) {
  if (!LittleFS.exists(srcPath)) return;

  File src = LittleFS.open(srcPath, FILE_READ);
  if (!src) return;

  size_t srcSize = src.size();
  if (srcSize <= lastPos) { src.close(); return; }  // няма нови данни

  File dst = SD.open(dstPath.c_str(), FILE_APPEND);
  if (!dst) { src.close(); sd_ready = false; return; }

  src.seek(lastPos);
  uint8_t buf[1024];
  while (true) {
    size_t n = src.read(buf, sizeof(buf));
    if (n == 0) break;
    dst.write(buf, n);
    lastPos += n;
  }
  dst.flush();
  dst.close();
  src.close();
}

// ---------- API, които .ino вика ----------

void setupSdMirror() {
  t0 = millis();
  sd_ready = mountSD();
  if (sd_ready) {
    startNewSdSession();  // <-- ключово: нови SD файлове при ПЪРВО монтиране
  }
}

void loopSdMirror() {
  // изчакай малко след boot, за да има вече първи записи в LittleFS
  if (millis() - t0 < FIRST_DELAY_MS) return;

  if (!sd_ready) {
    // SD може да е била извадена — опитай ремоунт
    sd_ready = mountSD();
    if (sd_ready) {
      startNewSdSession();  // <-- НОВИ SD файлове при всяко НОВО монтиране
    } else {
      return;
    }
  }

  unsigned long now = millis();
  if (now - lastMirror >= MIRROR_PERIOD_MS) {
    lastMirror = now;
    // копирай само новите редове от момента на монтиране нататък
    mirrorTail(SRC1, dst1Path, src1_lastPos);
    mirrorTail(SRC2, dst2Path, src2_lastPos);
  }
}
