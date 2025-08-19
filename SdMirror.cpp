// SdMirror.cpp — нова сесия при всяко монтиране + огледало само на новите байтове
// + ДРЕНИРАНЕ: след успешен mirror LittleFS се „изпразва“ (CSV пази header).
#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <LittleFS.h>
#include <time.h>

// --- SD пинове (твоите) ---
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
static const uint32_t SD_FREQ_FAST     = 10000000;  // 10 MHz
static const uint32_t SD_FREQ_SAFE     =  4000000;  // 4  MHz
static const uint32_t FIRST_DELAY_MS   = 5000;      // изчакай след boot
static const uint32_t MIRROR_PERIOD_MS = 30000;     // колко често да огледалваме

static SPIClass sdSPI(HSPI);
static bool sd_ready = false;
static unsigned long t0 = 0;
static unsigned long lastMirror = 0;

// Динамични пътища за SD файловете (сменят се при всяко монтиране)
static String dst1Path, dst2Path;

// От кой байт нататък копираме (за да НЕ копираме назад)
static size_t src1_lastPos = 0;
static size_t src2_lastPos = 0;

// ---------- помощни ----------
static bool mountSD() {
  pinMode(SD_CS, OUTPUT); digitalWrite(SD_CS, HIGH);
  sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (SD.begin(SD_CS, sdSPI, SD_FREQ_FAST)) return true;
  delay(100);
  return SD.begin(SD_CS, sdSPI, SD_FREQ_SAFE);
}

// YYYYMMDD_HHMMSS за имена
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
  if (!SD.exists(SD_DIR)) SD.mkdir(SD_DIR);
}

// Създай НОВИ SD файлове и започни копиране само от „опашката“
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
  // нов pretty файл с бележка за старт
  if (File f2 = SD.open(dst2Path.c_str(), FILE_WRITE)) {
    f2.printf("Session started: %s\n", ts.c_str());
    f2.close();
  }

  // започваме да копираме само новите байтове (след текущия край)
  src1_lastPos = 0; src2_lastPos = 0;
  if (File s1 = LittleFS.open(SRC1, FILE_READ)) { src1_lastPos = s1.size(); s1.close(); }
  if (File s2 = LittleFS.open(SRC2, FILE_READ)) { src2_lastPos = s2.size(); s2.close(); }
}

// Копирай само новите байтове; върни true ако сме „дренирали“ до края
static bool mirrorTail(const char* srcPath, const String& dstPath, size_t& lastPos) {
  if (!LittleFS.exists(srcPath)) return false;

  File src = LittleFS.open(srcPath, FILE_READ);
  if (!src) return false;

  size_t srcSize = src.size();
  if (srcSize <= lastPos) { src.close(); return false; }  // няма нови данни

  File dst = SD.open(dstPath.c_str(), FILE_APPEND);
  if (!dst) { src.close(); sd_ready = false; return false; }

  src.seek(lastPos);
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

  // Дрениран ли е източникът (копирано до неговия край)?
  return (lastPos >= srcSize);
}

// Занули LittleFS източника след успешен drain.
// CSV: създай отново с header; pretty: празен файл.
static void truncateLittleFsSource(const char* path, bool keepCsvHeader) {
  LittleFS.remove(path);
  File f = LittleFS.open(path, FILE_WRITE);
  if (f) {
    if (keepCsvHeader) f.print(CSV_HEADER);
    f.close();
  }
}

// ---------- API, които .ino вика ----------
void setupSdMirror() {
  t0 = millis();
  sd_ready = mountSD();
  if (sd_ready) startNewSdSession();   // нови SD файлове при първо монтиране
}

void loopSdMirror() {
  // изчакай малко след boot, за да има първи редове в LittleFS
  if (millis() - t0 < FIRST_DELAY_MS) return;

  if (!sd_ready) {
    // SD може да е извадена — опитай ремоунт
    sd_ready = mountSD();
    if (sd_ready) startNewSdSession(); // нови SD файлове при всяко ново монтиране
    else return;
  }

  unsigned long now = millis();
  if (now - lastMirror < MIRROR_PERIOD_MS) return;
  lastMirror = now;

  // 1) CSV
  bool drained1 = mirrorTail(SRC1, dst1Path, src1_lastPos);
  if (drained1) {
    // източникът е изцяло копиран -> занули LittleFS и измести lastPos до новия край
    truncateLittleFsSource(SRC1, /*keepCsvHeader=*/true);
    if (File s1 = LittleFS.open(SRC1, FILE_READ)) { src1_lastPos = s1.size(); s1.close(); }
    else src1_lastPos = 0;
  }

  // 2) Pretty
  bool drained2 = mirrorTail(SRC2, dst2Path, src2_lastPos);
  if (drained2) {
    truncateLittleFsSource(SRC2, /*keepCsvHeader=*/false);
    if (File s2 = LittleFS.open(SRC2, FILE_READ)) { src2_lastPos = s2.size(); s2.close(); }
    else src2_lastPos = 0;
  }
}
