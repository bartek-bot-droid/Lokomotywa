/* =========================================================================
   LOKOMOTYWA-BUDZIK v6 (fw=12)  ESP32-S3 N16R8 + GC9A01 + I2S MP3
   =========================================================================
   NOWE W v6 / fw=12:
     * Plan przesuniety o godzine pozniej (domyslne godziny i zapowiedzi)
     * Wylaczanie budzika od dnia do dnia (np. na swieta) — w panelu WWW
       albo zdalnie linia "off=RRRR-MM-DD|RRRR-MM-DD" w budzik.cfg

   NOWE WZGLEDEM v3:
     * Pushover  — wieczorne podsumowanie dnia na telefon rodzica
     * Zdalna aktualizacja z internetu — firmware, konfiguracja i nagrania MP3
       (dziala z dowolnej sieci, bez przekierowania portow u rodzicow)
     * Panel WWW pod http://budzik.local — status, glosnosc, testy, przesuniecia

   -------------------------------------------------------------------------
   USTAWIENIA W ARDUINO IDE (Tools) — bez zmian:
     Board  : ESP32S3 Dev Module     Flash Size : 16MB (128Mb)
     PSRAM  : OPI PSRAM              Partition  : 8M with spiffs (3MB APP/1.5MB SPIFFS)

   BIBLIOTEKI: wszystkie sa juz w rdzeniu ESP32 (WebServer, HTTPClient,
   HTTPUpdate, Preferences) plus Arduino_GFX i ESP8266Audio, ktore masz.
   Nic nowego nie trzeba instalowac.

   -------------------------------------------------------------------------
   UWAGA — W TYM PLIKU NIE MA ZADNYCH HASEL I TAK MA ZOSTAC.
   Haslo Wi-Fi, haslo OTA i klucze Pushover czyta z pliku /secrets.txt lezacego
   na samej plytce (folder data, wgrywany wtyczka LittleFS przez kabel).
   Dzieki temu skompilowana binarka .bin nie zawiera zadnych danych logowania
   i mozna ja bezpiecznie wrzucic do publicznego repozytorium.

   NIGDY nie wrzucaj na GitHuba pliku secrets.txt ani folderu data z tego
   szkicu — do repo ida tylko nagrania mp3 i budzik.cfg.

   -------------------------------------------------------------------------
   JAK WYPUSCIC AKTUALIZACJE Z DOMU (bez jazdy do rodzicow)
     ZMIANA GODZIN / GLOSNOSCI / TEKSTOW  — bez kompilowania:
       edytujesz budzik.cfg w repo, podnosisz "cfg=" o 1. Lokomotywa sprawdza
       plik co godzine i sama sie przestawia.
     NOWE NAGRANIE MP3 — bez kompilowania:
       wrzucasz plik do repo, dopisujesz linie "file=", podnosisz "cfg=".
     ZMIANA SAMEGO PROGRAMU:
       Sketch -> Export Compiled Binary, wrzucasz .bin do repo,
       w budzik.cfg ustawiasz "fw=" na nowy numer i "fwurl=" na adres pliku,
       podnosisz tez "cfg=". Lokomotywa pobierze i wgra sama.
   ========================================================================= */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <WiFiUdp.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <Arduino_GFX_Library.h>
#include <LittleFS.h>
#include <time.h>

#include "AudioFileSourceLittleFS.h"
#include "AudioGeneratorMP3.h"
#include "AudioFileSourceBuffer.h"
#include "AudioOutputI2S.h"

// UWAGA: ten typ musi byc zadeklarowany PRZED pierwsza funkcja w pliku.
// Arduino samo dopisuje deklaracje funkcji tuz przed pierwsza definicja,
// a te uzywaja FaceMode — gdyby enum byl nizej, kompilacja by nie przeszla.
enum FaceMode { FACE_SLEEP, FACE_IDLE, FACE_ALARM, FACE_HAPPY };

// =========================================================================
// KONFIGURACJA
// =========================================================================
#define FW_VERSION   12         // podnies przy kazdym nowym .bin

#define OTA_HOSTNAME "budzik"
#define TZ_INFO      "CET-1CEST,M3.5.0,M10.5.0/3"
#define SECRETS_PATH "/secrets.txt"

// Dane logowania — wczytywane z /secrets.txt, NIE wpisuj ich tutaj.
#define MAX_NETS 3                      // ile sieci Wi-Fi lokomotywa zna
String netSsid[MAX_NETS], netPass[MAX_NETS];
String secOtaPass, secPushToken, secPushUser;
bool   secretsOk = false;
int    activeNet = -1;                  // ktora siec jest aktualnie uzywana
unsigned long lastWifiTry = 0;

// --- Zdalna konfiguracja ---
#define MANIFEST_URL   "https://raw.githubusercontent.com/bartek-bot-droid/Lokomotywa/main/budzik.cfg"
#define CHECK_EVERY_MS (60UL * 60UL * 1000UL)   // co godzine

// --- Zachowanie budzika ---
#define DEFAULT_VOLUME 60      // 0-100, mozna zmienic w panelu WWW
#define REPEATS        3
#define SERIES         2
#define REPEAT_GAP_MS  2500UL
#define PAUSE_MS       (5UL * 60UL * 1000UL)
#define SNOOZE_MIN     15
#define GRACE_MIN      10
#define MSG_MS         4000UL
#define SUMMARY_HOUR   23      // awaryjna godzina wyslania podsumowania (fw12: 22->23, bo plan konczy sie o 22:00)

// --- Piny ---
#define TFT_CS 17
#define TFT_DC 14
#define TFT_RST 18
#define TFT_SCK 12
#define TFT_MOSI 13
#define TFT_MISO -1
#define BTN_STOP 41            // ZROBIONE
#define BTN_PLAY 42            // DRZEMKA
#define I2S_BCLK 10
#define I2S_LRC   9
#define I2S_DOUT 11

// Pin SD_MODE wzmacniacza MAX98357A — sprzetowe wyciszenie miedzy komunikatami.
// -1 = funkcja wylaczona (nic nie trzeba podlaczac).
// Po podlaczeniu przewodu z SD wzmacniacza do wolnego GPIO wpisz tu jego numer,
// np. 16. Kod NIGDY nie podaje na ten pin stanu wysokiego — do odciszenia
// przelacza go w stan wysokiej impedancji, zeby dzielnik na plytce wzmacniacza
// sam ustawil tryb kanalu tak jak dotad.
#define AMP_SD_PIN   16
#define AMP_MUTE_MS  400   // po tylu ms ciszy wzmacniacz idzie w uspienie
#define AMP_WAKE_MS  400   // ile czekac, az wzmacniacz na dobre sie obudzi

// --- Okno edycji sieci Wi-Fi ---------------------------------------------
// Strona z hasłami dziala tylko przez 10 minut po WLACZENIU ZASILANIA.
// Restart z panelu ani restart po aktualizacji okna NIE otwieraja — liczy sie
// wylacznie fizyczne wypiecie i wpiecie wtyczki. Dzieki temu nawet ktos, kto
// zna haslo do panelu, nie zmieni sieci bez dostepu do samej lokomotywy.
#define WIFI_EDIT_WINDOW_MS (10UL * 60UL * 1000UL)
bool wifiEditArmed = false;        // czy ten start byl startem "z gniazdka"

// =========================================================================
// HARMONOGRAM — wartosci domyslne (nadpisywane przez budzik.cfg)
// =========================================================================
#define MAX_TASKS 12
#define MAX_CLIPS 20
#define MAX_FILES 30

struct RTask {
  char     l1[20], l2[20], shortName[16], audio[40];
  uint16_t wdMin, weMin;
};
struct RClip { uint16_t m; char file[40]; };
struct RFile { char path[40]; char url[160]; uint32_t size; };

RTask tasks[MAX_TASKS];
RClip clips[MAX_CLIPS];
RFile pending[MAX_FILES];
int taskCount = 0, clipCount = 0, pendingCount = 0;

#define MIN_OF(h, m) ((uint16_t)((h) * 60 + (m)))

void loadDefaults() {
  struct D { const char *l1, *l2, *s, *a; uint16_t wd, we; };
  static const D d[] = {
    { "PORA NA",       "WITAMINKI",    "WITAMINKI",   "/wit_1.mp3",         MIN_OF(19,30), MIN_OF(20, 0) },
    { "SPRZATAMY",     "ZABAWKI TOSI", "ZABAWKI",     "/zabawki_tosia.mp3", MIN_OF(20, 0), MIN_OF(20,30) },
    { "MYJEMY",        "ZEBY",         "ZEBY",        "/zeby.mp3",          MIN_OF(20,15), MIN_OF(20,45) },
    { "SZYKUJEMY SIE", "DO KAPIELI",   "KAPIEL",      "/kapanie.mp3",       MIN_OF(20,30), MIN_OF(21, 0) },
    { "DRUGIE",        "WITAMINKI",    "WITAMINKI 2", "/wit_2.mp3",         MIN_OF(21, 0), MIN_OF(21,30) },
    { "SZYKUJEMY SIE", "DO SPANIA",    "SPANIE",      "/spanie.mp3",        MIN_OF(21,30), MIN_OF(22, 0) },
  };
  taskCount = sizeof(d) / sizeof(d[0]);
  for (int i = 0; i < taskCount; i++) {
    strncpy(tasks[i].l1, d[i].l1, sizeof(tasks[i].l1) - 1);
    strncpy(tasks[i].l2, d[i].l2, sizeof(tasks[i].l2) - 1);
    strncpy(tasks[i].shortName, d[i].s, sizeof(tasks[i].shortName) - 1);
    strncpy(tasks[i].audio, d[i].a, sizeof(tasks[i].audio) - 1);
    tasks[i].wdMin = d[i].wd;
    tasks[i].weMin = d[i].we;
  }

  struct C { uint16_t m; const char *f; };
  static const C c[] = {
    { MIN_OF(19,30), "/godz_19_30.mp3" }, { MIN_OF(20, 0), "/godz_20_00.mp3" },
    { MIN_OF(20,15), "/godz_20_15.mp3" }, { MIN_OF(20,30), "/godz_20_30.mp3" },
    { MIN_OF(20,45), "/godz_20_45.mp3" }, { MIN_OF(21, 0), "/godz_21_00.mp3" },
    { MIN_OF(21,30), "/godz_21_30.mp3" }, { MIN_OF(22, 0), "/godz_22_00.mp3" },
  };
  clipCount = sizeof(c) / sizeof(c[0]);
  for (int i = 0; i < clipCount; i++) {
    clips[i].m = c[i].m;
    strncpy(clips[i].file, c[i].f, sizeof(clips[i].file) - 1);
  }
}

#define SND_DRZEMKA    "/drzemka.mp3"
#define SND_PO_DRZEMCE "/po_drzemce.mp3"

// Nagrania dodatkowe — sciezki mozna zmienic w budzik.cfg (jingle=, done=).
// Jesli pliku nie ma na dysku, budzik po prostu go pomija i gra dalej.
char sndJingle[40] = "/jingle.mp3";   // muzyczka przed komunikatem
char sndDone[40]   = "/brawo.mp3";    // pochwala po potwierdzeniu zadania
bool jingleEvery   = false;           // false = raz na serie, true = przed kazdym powtorzeniem

// Bufory audio. Wieksze = wieksza odpornosc na chwilowe zajecie procesora
// przez ekran, Wi-Fi czy serwer WWW, czyli mniej przerw i trzaskow.
#define I2S_DMA_BUFFERS  32           // 32 x 128 probek = ok. 90 ms zapasu
#define SRC_BUFFER_BYTES 16384        // bufor odczytu pliku z LittleFS
#define CONFIG_PATH    "/config.txt"

// =========================================================================
// EKRAN
// =========================================================================
Arduino_DataBus *bus = new Arduino_ESP32SPI(TFT_DC, TFT_CS, TFT_SCK, TFT_MOSI, TFT_MISO);
Arduino_GFX     *tft = new Arduino_GC9A01(bus, TFT_RST, 0, true);

#define COL_BG    0x0000
#define COL_EYE   0xFFFF
#define COL_PUPIL 0x0000
#define COL_LID   0x52AA
#define COL_MOUTH 0xFD20
#define COL_TXT1  0xFFE0
#define COL_TXT2  0xFFFF
#define COL_CLOCK 0x9CF3
#define COL_DIM   0x4208

#define SCR_W 240
#define CLOCK_Y 22
#define EYE_LX 80
#define EYE_RX 160
#define EYE_Y 92
#define EYE_R 28
#define PUPIL_R 12
#define MOUTH_CX 120
#define MOUTH_CY 132
#define MOUTH_W 34
#define MOUTH_DEPTH 16
#define LINE1_Y 168
#define LINE2_Y 192

FaceMode faceMode = FACE_SLEEP;   // sam enum jest na gorze pliku, przy #include

char lineBuf1[24] = "", lineBuf2[24] = "", clockShown[8] = "";
bool staticDirty = true, eyesDirty = true, blinking = false;
int  pupilDX = 0, pupilDY = 0, eyeStep = 0;
unsigned long nextEyeStep = 0, nextBlinkAt = 0, blinkUntil = 0;

const int8_t EYE_SEQ[][2] = {
  { 0, 0 }, { -11, 0 }, { -11, 0 }, { 0, 0 }, { 11, 0 }, { 11, 0 },
  { 0, 0 }, { 0, -8 }, { 0, 0 }, { 0, 8 }, { 0, 0 }, { -8, -6 }, { 8, -6 }, { 0, 0 }
};
const int EYE_SEQ_LEN = sizeof(EYE_SEQ) / sizeof(EYE_SEQ[0]);

// =========================================================================
// AUDIO
// =========================================================================
AudioGeneratorMP3       *mp3 = nullptr;
AudioFileSourceLittleFS *src = nullptr;
AudioFileSourceBuffer   *buf = nullptr;
AudioOutputI2S          *out = nullptr;

struct AudioMsg { char path[40]; };
QueueHandle_t audioQueue = nullptr;

volatile uint32_t audioQueued = 0, audioDone = 0;
volatile bool audioFlush = false, otaInProgress = false;
volatile float gainNow = DEFAULT_VOLUME / 100.0f;
volatile bool  gainDirty = false;

volatile bool ampMuted = false;     // czy wzmacniacz jest uspiony
volatile unsigned long ampWakeAt = 0;   // kiedy zostal obudzony
int  ampWakeMs  = AMP_WAKE_MS;      // cfg: amp_wake  (0 = bez czekania)
unsigned long ampSleepMs = AMP_MUTE_MS; // cfg: amp_sleep (0 = nigdy nie usypiaj)
volatile unsigned long lastAudioMs = 0;      // kiedy ostatnio cokolwiek gralo

bool fsReady = false, otaEnabled = false, timeValid = false;

// =========================================================================
// STAN
// =========================================================================
enum AlarmState { ST_IDLE, ST_PLAY, ST_PAUSE, ST_MSG };
enum TaskResult { RES_PENDING = 0, RES_DONE, RES_MISSED, RES_SKIP };   // SKIP = dzien wylaczony

AlarmState state = ST_IDLE;
int  activeTask = -1, repeatDone = 0, seriesDone = 0, shiftMin = 0;
uint8_t  taskResult[MAX_TASKS];
uint16_t taskAtMin[MAX_TASKS];
bool     taskSnoozed[MAX_TASKS];
int  snoozeCount = 0, lastYday = -1;
int  bootMin = -1;                 // o ktorej minucie doby lokomotywa wstala
bool summarySent = false;

unsigned long gapUntil = 0, pauseUntil = 0, msgUntil = 0, lastBtnMs = 0;
unsigned long nextCheckMs = 0;

int  cfgVersion = 0, volumePct = DEFAULT_VOLUME;
char lastCheckInfo[64] = "jeszcze nie sprawdzano";

Preferences prefs;
WebServer  server(80);

// =========================================================================
// WYLACZENIE BUDZIKA OD-DO (np. swieta)
// =========================================================================
// Daty jako liczby RRRRMMDD, 0 = brak. Zakres wlacznie z obiema datami.
// Dwa niezalezne zrodla: panel WWW (zapis w pamieci plytki, przetrwa restart)
// oraz linia "off=" w budzik.cfg (do ustawienia zdalnie z repo).
long panelOffFrom = 0, panelOffTo = 0;
long cfgOffFrom = 0,   cfgOffTo = 0;

long ymdOf(const struct tm &ti) {
  return (long)(ti.tm_year + 1900) * 10000L + (ti.tm_mon + 1) * 100L + ti.tm_mday;
}

// "2026-12-24" -> 20261224, zle dane -> 0
long parseDate(const String &s) {
  String d = s; d.trim(); d.replace("-", ""); d.replace(".", "");
  if (d.length() != 8) return 0;
  for (size_t i = 0; i < d.length(); i++) if (!isDigit(d[i])) return 0;
  long v = d.toInt();
  int mo = (v / 100) % 100, dd = v % 100;
  if (v < 20240101L || v > 20991231L || mo < 1 || mo > 12 || dd < 1 || dd > 31) return 0;
  return v;
}

String fmtDate(long v) {
  char b[12];
  snprintf(b, sizeof(b), "%02ld.%02ld.%04ld", v % 100, (v / 100) % 100, v / 10000);
  return String(b);
}

String isoDate(long v) {
  char b[12];
  snprintf(b, sizeof(b), "%04ld-%02ld-%02ld", v / 10000, (v / 100) % 100, v % 100);
  return String(b);
}

bool inOffRange(long d, long a, long b) { return a > 0 && b > 0 && d >= a && d <= b; }

bool isOffDay(const struct tm &ti) {
  long d = ymdOf(ti);
  return inOffRange(d, panelOffFrom, panelOffTo) || inOffRange(d, cfgOffFrom, cfgOffTo);
}

bool wasOffDay = false;   // czy w poprzednim obiegu loop() dzien byl wylaczony

// =========================================================================
// AUDIO — funkcje
// =========================================================================
// Wzmacniacz: stan niski na SD_MODE = uspienie, wysoka impedancja = praca.
static void ampEnable(bool on) {
  if (AMP_SD_PIN < 0) return;
  if (on) pinMode(AMP_SD_PIN, INPUT);              // oddajemy pin dzielnikowi
  else  { pinMode(AMP_SD_PIN, OUTPUT); digitalWrite(AMP_SD_PIN, LOW); }
}

// Budzi wzmacniacz. Wolane JUZ PRZY KOLEJKOWANIU, zeby MAX98357A mial czas
// wyjsc z uspienia, zanim poleci pierwsza probka — inaczej zjada poczatek
// pierwszego pliku serii (czyli jingla) i brzmi to jak ucieta sekunda.
static void ampWake() {
  if (!ampMuted) return;
  ampEnable(true);
  ampMuted    = false;
  ampWakeAt   = millis();
  lastAudioMs = ampWakeAt;     // zeby watek audio nie uspil go z powrotem
}

// Zwalnia dekoder i plik, ale NIE rusza bufora I2S.
static void releaseDecoder() {
  if (mp3) { if (mp3->isRunning()) mp3->stop(); delete mp3; mp3 = nullptr; }
  if (buf) { delete buf; buf = nullptr; }
  if (src) { delete src; src = nullptr; }
}

// Zerowanie buforow DMA. Bez tego, gdy nic nie gra, DMA w kolko odtwarza
// ostatnia porcje probek i slychac ciche pykanie. Ale samo zerowanie tez jest
// skokiem sygnalu, wiec robimy je TYLKO po wyciszeniu wzmacniacza, nigdy
// miedzy kolejnymi komunikatami jednej zapowiedzi.
static void silenceOutput() {
  if (out) out->stop();
}

static void stopPlayback() {
  releaseDecoder();
  silenceOutput();
}

static bool startFile(const char *path) {
  releaseDecoder();
  ampWake();
  // Dopiero teraz odliczamy reszte czasu rozruchu wzmacniacza. Jesli obudzil
  // sie juz przy kolejkowaniu, ta petla nie czeka wcale.
  while (ampWakeMs > 0 && millis() - ampWakeAt < (unsigned long)ampWakeMs) {
    lastAudioMs = millis();                    // zeby watek nie uspil go z powrotem
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
  lastAudioMs = millis();
  vTaskDelay(2 / portTICK_PERIOD_MS);          // przerwa miedzy plikami jak najkrotsza

  src = new AudioFileSourceLittleFS(path);
  buf = new AudioFileSourceBuffer(src, SRC_BUFFER_BYTES);
  mp3 = new AudioGeneratorMP3();
  if (!mp3->begin(buf, out)) {
    Serial.printf("[AUDIO] blad %s\n", path);
    releaseDecoder();
    return false;
  }
  return true;
}

void audioPlay(const char *path) {
  if (!fsReady || !path || !path[0] || !audioQueue) return;
  if (!LittleFS.exists(path)) { Serial.printf("[AUDIO] brak %s\n", path); return; }
  AudioMsg m;
  strncpy(m.path, path, sizeof(m.path) - 1);
  m.path[sizeof(m.path) - 1] = 0;
  ampWake();                    // rozruch wzmacniacza rownolegle z otwieraniem pliku
  audioQueued++;
  if (xQueueSend(audioQueue, &m, 0) != pdTRUE) audioDone++;
}

bool audioIdle() { return audioDone >= audioQueued; }

void audioStopAll() {
  if (!fsReady) return;
  audioFlush = true;
  unsigned long t0 = millis();
  while (audioFlush && millis() - t0 < 300) delay(5);
}

// ESP8266Audio trzyma wzmocnienie w formacie staloprzecinkowym z 3 bitami
// czesci ulamkowej, czyli ma DOKLADNIE 8 poziomow co 12,5%. Wartosci pomiedzy
// sa po cichu obcinane w dol — dlatego suwak chodzacy co 5% w polowie
// przypadkow nie zmienial niczego. Operujemy wiec poziomami 1-8.
#define VOL_STEPS 8

int volumeStep() {
  int l = (volumePct * VOL_STEPS + 50) / 100;
  if (l < 1) l = 1;
  if (l > VOL_STEPS) l = VOL_STEPS;
  return l;
}

void setVolumeStep(int lvl) {
  if (lvl < 1) lvl = 1;
  if (lvl > VOL_STEPS) lvl = VOL_STEPS;
  volumePct = lvl * 100 / VOL_STEPS;          // 12, 25, 37, 50, 62, 75, 87, 100
  gainNow   = (float)lvl / (float)VOL_STEPS;  // dokladnie to, co biblioteka umie
  gainDirty = true;
  Serial.printf("[AUDIO] Glosnosc %d/%d (%d%%)\n", lvl, VOL_STEPS, volumePct);
  prefs.putUChar("vol", (uint8_t)volumePct);
}

// wejscie z budzik.cfg (vol=0-100) — zaokraglamy do najblizszego realnego poziomu
void setVolume(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  setVolumeStep((pct * VOL_STEPS + 50) / 100);
}


void audioTask(void *) {
  out = new AudioOutputI2S(0, 0, I2S_DMA_BUFFERS);   // port 0, zewnetrzny I2S
  out->SetPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
  out->SetGain(gainNow);

  AudioMsg msg;
  uint32_t spin = 0;

  for (;;) {
    if (gainDirty) { gainDirty = false; out->SetGain(gainNow); }

    if (otaInProgress) {
      stopPlayback(); xQueueReset(audioQueue); audioDone = audioQueued;
      vTaskDelay(100 / portTICK_PERIOD_MS); continue;
    }
    if (audioFlush) {
      stopPlayback(); xQueueReset(audioQueue); audioDone = audioQueued;
      audioFlush = false;
    }

    if (mp3 && mp3->isRunning()) {
      lastAudioMs = millis();
      // koniec pliku — zwalniamy dekoder, ale bufora I2S NIE zerujemy:
      // jesli w kolejce czeka nastepny komunikat, przejscie ma byc bezszwowe
      if (!mp3->loop()) { releaseDecoder(); audioDone++; }
      if ((++spin & 0x1F) == 0) vTaskDelay(1);
    } else if (xQueueReceive(audioQueue, &msg, 0) == pdTRUE) {
      if (!startFile(msg.path)) audioDone++;
    } else {
      // cisza — po chwili uspij wzmacniacz, zeby nie szumial ani nie pykal
      if (!ampMuted && ampSleepMs && millis() - lastAudioMs > ampSleepMs) {
        ampEnable(false);          // najpierw cichnie wzmacniacz...
        ampMuted = true;
        vTaskDelay(10 / portTICK_PERIOD_MS);
        silenceOutput();           // ...a dopiero potem zerujemy bufory
      }
      vTaskDelay(20 / portTICK_PERIOD_MS);
    }
  }
}

// =========================================================================
// EKRAN — rysowanie
// =========================================================================
void drawCentered(const char *s, int y, uint8_t size, uint16_t color) {
  tft->fillRect(0, y - 2, SCR_W, 8 * size + 4, COL_BG);
  if (!s || !s[0]) return;
  int w = (int)strlen(s) * 6 * size;
  tft->setTextSize(size);
  tft->setTextColor(color);
  tft->setCursor((SCR_W - w) / 2, y);
  tft->print(s);
}

void drawMouth(FaceMode m) {
  int depth = MOUTH_DEPTH, w = MOUTH_W;
  uint16_t c = COL_MOUTH;
  if (m == FACE_SLEEP) { depth = 4;  w = 18; c = COL_DIM; }
  if (m == FACE_HAPPY) { depth = 22; w = 42; }
  for (int i = -w; i <= w; i += 2) {
    float t = (float)i / (float)w;
    tft->fillCircle(MOUTH_CX + i, MOUTH_CY + (int)(depth * (1.0f - t * t)), 3, c);
  }
}

void drawEyes(int dx, int dy, bool closed) {
  for (int i = 0; i < 2; i++) {
    int cx = (i == 0) ? EYE_LX : EYE_RX;
    if (closed) {
      tft->fillCircle(cx, EYE_Y, EYE_R, COL_BG);
      for (int k = -EYE_R + 4; k <= EYE_R - 4; k += 2) {
        float t = (float)k / (float)(EYE_R - 4);
        tft->fillCircle(cx + k, EYE_Y + (int)(7 * (1.0f - t * t)), 2, COL_LID);
      }
    } else {
      tft->fillCircle(cx, EYE_Y, EYE_R, COL_EYE);
      tft->fillCircle(cx + dx, EYE_Y + dy, PUPIL_R, COL_PUPIL);
      tft->fillCircle(cx + dx - 4, EYE_Y + dy - 5, 3, COL_EYE);
    }
  }
}

void setFace(FaceMode m, const char *l1, const char *l2) {
  bool changed = (m != faceMode) || strcmp(l1, lineBuf1) || strcmp(l2, lineBuf2);
  faceMode = m;
  strncpy(lineBuf1, l1, sizeof(lineBuf1) - 1); lineBuf1[sizeof(lineBuf1) - 1] = 0;
  strncpy(lineBuf2, l2, sizeof(lineBuf2) - 1); lineBuf2[sizeof(lineBuf2) - 1] = 0;
  if (changed) staticDirty = true;
}

void redrawStatic() {
  staticDirty = false;
  tft->fillScreen(COL_BG);
  drawMouth(faceMode);
  drawCentered(lineBuf1, LINE1_Y, 2, COL_TXT1);
  drawCentered(lineBuf2, LINE2_Y, 2, COL_TXT2);
  clockShown[0] = 0;
  blinking = false;
  pupilDX = pupilDY = 0;
  drawEyes(0, 0, faceMode == FACE_SLEEP);
}

void updateClock() {
  char b[8];
  struct tm ti;
  if (timeValid && getLocalTime(&ti, 5)) snprintf(b, sizeof(b), "%02d:%02d", ti.tm_hour, ti.tm_min);
  else snprintf(b, sizeof(b), "--:--");
  if (strcmp(b, clockShown)) { drawCentered(b, CLOCK_Y, 2, COL_CLOCK); strcpy(clockShown, b); }
}

void animateFace() {
  if (faceMode == FACE_SLEEP) return;
  unsigned long now = millis();
  if (!blinking && now >= nextBlinkAt) { blinking = true; blinkUntil = now + 140; eyesDirty = true; }
  if (blinking && now >= blinkUntil) {
    blinking = false;
    nextBlinkAt = now + ((faceMode == FACE_ALARM) ? random(1400, 2800) : random(3000, 6500));
    eyesDirty = true;
  }
  if (now >= nextEyeStep) {
    if (faceMode == FACE_ALARM) {
      nextEyeStep = now + 340;
      eyeStep = (eyeStep + 1) % EYE_SEQ_LEN;
      pupilDX = EYE_SEQ[eyeStep][0];
      pupilDY = EYE_SEQ[eyeStep][1];
    } else {
      nextEyeStep = now + 1300;
      if (random(100) < 35) { pupilDX = random(-6, 7); pupilDY = random(-4, 5); }
      else { pupilDX = 0; pupilDY = 0; }
    }
    eyesDirty = true;
  }
  if (eyesDirty) { drawEyes(pupilDX, pupilDY, blinking); eyesDirty = false; }
}

void showBanner(const char *l1, const char *l2) {
  tft->fillScreen(COL_BG);
  drawCentered(l1, 96, 2, COL_TXT1);
  drawCentered(l2, 126, 2, COL_TXT2);
  staticDirty = true;
}

// =========================================================================
// CZAS
// =========================================================================
bool nowTm(struct tm &ti) {
  if (!getLocalTime(&ti, 10)) return false;
  return (ti.tm_year + 1900) >= 2024;
}
int  minuteOfDay(const struct tm &ti) { return ti.tm_hour * 60 + ti.tm_min; }
bool isWeekend(const struct tm &ti) { return ti.tm_wday == 0 || ti.tm_wday == 6; }
int  scheduledMin(int i, const struct tm &ti) {
  return (isWeekend(ti) ? tasks[i].weMin : tasks[i].wdMin) + shiftMin;
}
const char *timeClipFor(int m) {
  for (int i = 0; i < clipCount; i++) if (clips[i].m == m) return clips[i].file;
  return nullptr;
}
int parseHM(const String &s) {
  int c = s.indexOf(':');
  if (c < 0) return -1;
  return s.substring(0, c).toInt() * 60 + s.substring(c + 1).toInt();
}

// =========================================================================
// KONFIGURACJA Z PLIKU
// =========================================================================
String part(const String &s, int idx) {
  int start = 0;
  for (int i = 0; i < idx; i++) {
    int p = s.indexOf('|', start);
    if (p < 0) return "";
    start = p + 1;
  }
  int e = s.indexOf('|', start);
  return (e < 0) ? s.substring(start) : s.substring(start, e);
}

void copyTo(char *dst, size_t n, const String &s) {
  strncpy(dst, s.c_str(), n - 1);
  dst[n - 1] = 0;
}

// Wczytuje dane logowania z pliku lezacego wylacznie na plytce.
// Format taki sam jak w budzik.cfg: klucz=wartosc, jedna para na linie.
bool loadSecrets() {
  for (int i = 0; i < MAX_NETS; i++) { netSsid[i] = ""; netPass[i] = ""; }
  secOtaPass = ""; secPushToken = ""; secPushUser = "";

  File f = LittleFS.open(SECRETS_PATH, FILE_READ);
  if (!f) { Serial.println("[SEC] Brak " SECRETS_PATH "!"); return false; }

  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length() || line.startsWith("#")) continue;
    int eq = line.indexOf('=');
    if (eq < 0) continue;
    String k = line.substring(0, eq); k.trim();
    String v = line.substring(eq + 1); v.trim();

    // wifi1_ssid / wifi1_pass ... wifi3_ssid / wifi3_pass
    if (k.startsWith("wifi") && (k.endsWith("_ssid") || k.endsWith("_pass"))) {
      int slot = 0;                                   // "wifi_ssid" bez cyfry = siec 1
      char c = k.charAt(4);
      if (c >= '1' && c <= '9') slot = c - '1';
      if (slot >= 0 && slot < MAX_NETS) {
        if (k.endsWith("_ssid")) netSsid[slot] = v;
        else                     netPass[slot] = v;
      }
      continue;
    }

    if      (k == "ota_pass")   secOtaPass = v;
    else if (k == "push_token") secPushToken = v;
    else if (k == "push_user")  secPushUser = v;
  }
  f.close();

  // Sieci zapisane z panelu WWW maja pierwszenstwo nad plikiem. Leza w pamieci
  // NVS, ktora przezywa nawet wyczyszczenie systemu plikow — dzieki temu
  // lokomotywy zamknietej w obudowie nigdy nie trzeba otwierac dla kabla.
  for (int i = 0; i < MAX_NETS; i++) {
    char key[10];
    snprintf(key, sizeof(key), "ssid%d", i + 1);
    String s = prefs.getString(key, "");
    if (!s.length()) continue;
    netSsid[i] = s;
    snprintf(key, sizeof(key), "pass%d", i + 1);
    netPass[i] = prefs.getString(key, "");
  }

  int n = 0;
  for (int i = 0; i < MAX_NETS; i++) if (netSsid[i].length()) n++;
  secretsOk = (n > 0);

  Serial.printf("[SEC] Sieci: %d", n);
  for (int i = 0; i < MAX_NETS; i++)
    if (netSsid[i].length()) Serial.printf("  [%d] \"%s\"", i + 1, netSsid[i].c_str());
  Serial.printf("\n[SEC] OTA %s, Pushover %s\n",
                secOtaPass.length() ? "tak" : "bez hasla",
                secPushToken.length() ? "skonfigurowany" : "brak kluczy");
  return secretsOk;
}

// =========================================================================
// WI-FI — probuje po kolei znanych sieci
// =========================================================================
// Najpierw skanuje otoczenie i probuje tylko tych sieci, ktore naprawde sa
// w zasiegu, zaczynajac od najmocniejszej. Dzieki temu po przeniesieniu
// lokomotywy do drugiego domu nie czeka bez sensu na siec, ktorej tam nie ma.
// Na koniec, jesli nic nie wyszlo, probuje wszystkich po kolei — na wypadek
// sieci z ukrytym SSID, ktore w skanie sie nie pokazuja.
bool connectWifi(bool verbose) {
  if (!secretsOk) return false;
  lastWifiTry = millis();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.setHostname(OTA_HOSTNAME);

  int order[MAX_NETS], count = 0;
  bool used[MAX_NETS];
  for (int i = 0; i < MAX_NETS; i++) used[i] = false;

  if (verbose) Serial.println("[WiFi] Skanowanie...");
  int found = WiFi.scanNetworks();

  // widziane sieci, od najmocniejszego sygnalu
  while (true) {
    int best = -1, bestRssi = -999;
    for (int i = 0; i < MAX_NETS; i++) {
      if (used[i] || !netSsid[i].length()) continue;
      for (int j = 0; j < found; j++) {
        if (WiFi.SSID(j) == netSsid[i] && WiFi.RSSI(j) > bestRssi) {
          bestRssi = WiFi.RSSI(j);
          best = i;
        }
      }
    }
    if (best < 0) break;
    used[best] = true;
    order[count++] = best;
    if (verbose) Serial.printf("[WiFi] W zasiegu: \"%s\" (%d dBm)\n", netSsid[best].c_str(), bestRssi);
  }

  // pozostale skonfigurowane sieci (np. ukryte SSID)
  for (int i = 0; i < MAX_NETS; i++)
    if (!used[i] && netSsid[i].length()) order[count++] = i;

  WiFi.scanDelete();

  for (int k = 0; k < count; k++) {
    int i = order[k];
    if (verbose) Serial.printf("[WiFi] Probuje \"%s\"", netSsid[i].c_str());
    WiFi.begin(netSsid[i].c_str(), netPass[i].c_str());

    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 12000) {
      delay(250);
      if (verbose) Serial.print(".");
    }
    if (verbose) Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      activeNet = i;
      Serial.printf("[WiFi] Polaczono z \"%s\", IP %s (%d dBm)\n",
                    netSsid[i].c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
      return true;
    }
    WiFi.disconnect();
  }

  activeNet = -1;
  Serial.println("[WiFi] Zadna ze znanych sieci nie odpowiada.");
  return false;
}

bool applyConfigFile() {
  File f = LittleFS.open(CONFIG_PATH, FILE_READ);
  if (!f) return false;

  int nt = 0, nc = 0;
  bool sawTask = false, sawClip = false;
  cfgOffFrom = cfgOffTo = 0;      // brak linii off= w pliku = brak wylaczenia z cfg
  pendingCount = 0;
  int newCfg = cfgVersion, remoteFw = 0, newVol = -1;
  String fwUrl = "";

  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length() || line.startsWith("#")) continue;
    int eq = line.indexOf('=');
    if (eq < 0) continue;
    String k = line.substring(0, eq); k.trim();
    String v = line.substring(eq + 1); v.trim();

    if (k == "cfg")        newCfg = v.toInt();
    else if (k == "fw")    remoteFw = v.toInt();
    else if (k == "fwurl") fwUrl = v;
    else if (k == "vol")   newVol = v.toInt();
    else if (k == "jingle")       copyTo(sndJingle, sizeof(sndJingle), v);
    else if (k == "done")         copyTo(sndDone,   sizeof(sndDone),   v);
    else if (k == "jingle_every") jingleEvery = (v.toInt() != 0);
    else if (k == "amp_wake")  { ampWakeMs = v.toInt(); if (ampWakeMs < 0) ampWakeMs = 0;
                                 if (ampWakeMs > 3000) ampWakeMs = 3000; }
    else if (k == "amp_sleep") { long a = v.toInt(); if (a < 0) a = 0;
                                 ampSleepMs = (unsigned long)a; }
    else if (k == "off") {
      long a = parseDate(part(v, 0)), b = parseDate(part(v, 1));
      if (a && !b) b = a;
      if (a > b) { long t = a; a = b; b = t; }
      cfgOffFrom = a; cfgOffTo = b;
    }
    else if (k == "task" && nt < MAX_TASKS) {
      sawTask = true;
      copyTo(tasks[nt].l1, sizeof(tasks[nt].l1), part(v, 0));
      copyTo(tasks[nt].l2, sizeof(tasks[nt].l2), part(v, 1));
      copyTo(tasks[nt].shortName, sizeof(tasks[nt].shortName), part(v, 2));
      copyTo(tasks[nt].audio, sizeof(tasks[nt].audio), part(v, 3));
      int a = parseHM(part(v, 4)), b = parseHM(part(v, 5));
      tasks[nt].wdMin = (a >= 0) ? a : 0;
      tasks[nt].weMin = (b >= 0) ? b : tasks[nt].wdMin;
      nt++;
    }
    else if (k == "clip" && nc < MAX_CLIPS) {
      sawClip = true;
      int m = parseHM(part(v, 0));
      if (m >= 0) { clips[nc].m = m; copyTo(clips[nc].file, sizeof(clips[nc].file), part(v, 1)); nc++; }
    }
    else if (k == "file" && pendingCount < MAX_FILES) {
      copyTo(pending[pendingCount].path, sizeof(pending[pendingCount].path), part(v, 0));
      copyTo(pending[pendingCount].url,  sizeof(pending[pendingCount].url),  part(v, 1));
      pending[pendingCount].size = (uint32_t)part(v, 2).toInt();
      pendingCount++;
    }
  }
  f.close();

  bool cfgChanged = (newCfg != cfgVersion);
  if (sawTask && nt > 0) taskCount = nt;
  if (sawClip && nc > 0) clipCount = nc;
  cfgVersion = newCfg;
  // glosnosc z pliku bierzemy tylko przy NOWEJ wersji konfiguracji —
  // inaczej co godzine kasowalaby ustawienie zrobione w panelu WWW
  if (newVol >= 0 && cfgChanged) setVolume(newVol);

  prefs.putInt("cfg", cfgVersion);
  Serial.printf("[CFG] Wersja %d, zadan %d, zapowiedzi %d, plikow %d\n",
                cfgVersion, taskCount, clipCount, pendingCount);

  // firmware — jesli w repo jest nowsza wersja, wgrywamy ja na koniec
  if (remoteFw > FW_VERSION && fwUrl.length() > 8) {
    Serial.printf("[FW] Dostepna wersja %d (mam %d) -> %s\n", remoteFw, FW_VERSION, fwUrl.c_str());
    prefs.putString("fwurl", fwUrl);
    prefs.putInt("fwver", remoteFw);
  } else {
    prefs.remove("fwurl");
  }
  return true;
}

// =========================================================================
// SIEC — pobieranie, aktualizacje, Pushover
// =========================================================================
// raw.githubusercontent.com serwuje pliki przez CDN z buforowaniem na ok. 5 min.
// Zaraz po commicie potrafi wiec oddac STARA wersje pliku i lokomotywa uznaje,
// ze nic sie nie zmienilo. Doklejenie unikalnego parametru omija ten bufor.
String noCache(const String &u) {
  return u + (u.indexOf('?') >= 0 ? "&" : "?") + "nc=" + String(millis());
}

String urlenc(const String &s) {
  String o;
  char b[4];
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') o += c;
    else { snprintf(b, sizeof(b), "%%%02X", (unsigned char)c); o += b; }
  }
  return o;
}

bool httpDownload(const char *url, const char *destPath, uint32_t expected) {
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(15000);

  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(20000);
  if (!http.begin(client, url)) return false;

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("[NET] %s -> HTTP %d\n", url, code);
    http.end();
    return false;
  }

  int len = http.getSize();
  if (len > 0) {
    size_t freeSpace = LittleFS.totalBytes() - LittleFS.usedBytes();
    if ((size_t)len + 8192 > freeSpace && !LittleFS.exists(destPath)) {
      Serial.println("[NET] Za malo miejsca na dysku!");
      http.end();
      return false;
    }
  }

  File f = LittleFS.open("/.dl.tmp", FILE_WRITE);
  if (!f) { http.end(); return false; }
  int written = http.writeToStream(&f);
  f.close();
  http.end();

  if (written <= 0) { LittleFS.remove("/.dl.tmp"); return false; }
  if (expected > 0 && (uint32_t)written != expected) {
    Serial.printf("[NET] %s: pobrano %d B, oczekiwano %u B\n", destPath, written, expected);
    LittleFS.remove("/.dl.tmp");
    return false;
  }

  LittleFS.remove(destPath);
  if (!LittleFS.rename("/.dl.tmp", destPath)) { LittleFS.remove("/.dl.tmp"); return false; }
  Serial.printf("[NET] Zapisano %s (%d B)\n", destPath, written);
  return true;
}

bool pushover(const String &title, const String &message) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (secPushToken.length() < 5 || secPushUser.length() < 5) {
    Serial.println("[PUSH] Brak kluczy w secrets.txt — pomijam powiadomienie.");
    return false;
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(15000);

  HTTPClient http;
  http.setTimeout(20000);
  if (!http.begin(client, "https://api.pushover.net/1/messages.json")) return false;
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");

  String body = "token=" + urlenc(secPushToken) + "&user=" + urlenc(secPushUser)
              + "&title=" + urlenc(title) + "&message=" + urlenc(message);
  int code = http.POST(body);
  http.end();
  Serial.printf("[PUSH] HTTP %d\n", code);
  return code == 200;
}

void fetchPendingFiles() {
  for (int i = 0; i < pendingCount; i++) {
    bool need = !LittleFS.exists(pending[i].path);
    if (!need && pending[i].size > 0) {
      File f = LittleFS.open(pending[i].path, FILE_READ);
      if (f) { need = ((uint32_t)f.size() != pending[i].size); f.close(); }
    }
    if (!need) continue;
    Serial.printf("[NET] Pobieram %s\n", pending[i].path);
    showBanner("POBIERAM", pending[i].path + 1);
    httpDownload(noCache(pending[i].url).c_str(), pending[i].path, pending[i].size);
  }
  pendingCount = 0;
}

void runFirmwareUpdate() {
  String url = prefs.getString("fwurl", "");
  if (url.length() < 8) return;

  Serial.printf("[FW] Aktualizacja z %s\n", url.c_str());
  showBanner("AKTUALIZACJA", "PROGRAMU");
  otaInProgress = true;
  delay(300);

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(20000);

  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(true);
  auto r = httpUpdate.update(client, noCache(url));

  otaInProgress = false;
  staticDirty = true;
  if (r == HTTP_UPDATE_FAILED)
    Serial.printf("[FW] Blad %d: %s\n", httpUpdate.getLastError(), httpUpdate.getLastErrorString().c_str());
  else if (r == HTTP_UPDATE_NO_UPDATES)
    Serial.println("[FW] Brak aktualizacji.");
  prefs.remove("fwurl");
}

void checkRemote(bool manual) {
  nextCheckMs = millis() + CHECK_EVERY_MS;

  if (WiFi.status() != WL_CONNECTED) {
    strcpy(lastCheckInfo, "brak Wi-Fi");
    nextCheckMs = millis() + 60000;          // sprobuj ponownie za minute
    return;
  }
  if (String(MANIFEST_URL).indexOf("ZMIEN_MNIE") >= 0) {
    strcpy(lastCheckInfo, "adres nieustawiony");
    return;
  }

  Serial.println("[NET] Sprawdzam aktualizacje...");
  if (manual) showBanner("SPRAWDZAM", "AKTUALIZACJE");

  if (!httpDownload(noCache(MANIFEST_URL).c_str(), CONFIG_PATH, 0)) {
    strcpy(lastCheckInfo, "blad pobierania");
    staticDirty = true;
    return;
  }

  int before = cfgVersion;
  applyConfigFile();
  fetchPendingFiles();                        // dociaga tylko brakujace/zmienione

  if (cfgVersion != before)
    snprintf(lastCheckInfo, sizeof(lastCheckInfo), "zastosowano konfiguracje v%d", cfgVersion);
  else
    snprintf(lastCheckInfo, sizeof(lastCheckInfo), "bez zmian (v%d)", cfgVersion);
  staticDirty = true;

  if (prefs.getString("fwurl", "").length() > 8) runFirmwareUpdate();
}

// =========================================================================
// PODSUMOWANIE DNIA
// =========================================================================
void sendSummary(const struct tm &ti) {
  if (summarySent) return;
  summarySent = true;

  static const char *DNI[] = { "niedziela", "poniedzialek", "wtorek", "sroda",
                               "czwartek", "piatek", "sobota" };
  int done = 0, missed = 0;
  String msg;

  for (int i = 0; i < taskCount; i++) {
    if (taskResult[i] == RES_DONE) {
      done++;
      char b[16];
      snprintf(b, sizeof(b), "%02d:%02d", taskAtMin[i] / 60, taskAtMin[i] % 60);
      msg += "OK   " + String(tasks[i].shortName) + "  (" + b + ")\n";
    } else if (taskResult[i] == RES_MISSED) {
      missed++;
      msg += "BRAK " + String(tasks[i].shortName) + "  - nikt nie zareagowal\n";
    } else if (taskResult[i] == RES_SKIP) {
      msg += "WYL  " + String(tasks[i].shortName) + "  - budzik wylaczony\n";
    } else {
      msg += "---  " + String(tasks[i].shortName) + "\n";
    }
  }
  msg += "\nZrobione " + String(done) + "/" + String(taskCount);
  if (snoozeCount > 0) msg += ", drzemek: " + String(snoozeCount) + " (+" + String(shiftMin) + " min)";

  // jesli lokomotywa wstala pozniej niz pierwsze zadanie, uprzedz o tym —
  // inaczej "brak reakcji" wyglada jak wina dziecka, a to byla przerwa w pradzie
  int firstMin = 24 * 60;
  for (int i = 0; i < taskCount; i++) {
    int s = tasks[i].wdMin;
    if (isWeekend(ti)) s = tasks[i].weMin;
    if (s < firstMin) firstMin = s;
  }
  if (bootMin > firstMin) {
    char b[16];
    snprintf(b, sizeof(b), "%02d:%02d", bootMin / 60, bootMin % 60);
    msg += "\n\nUwaga: lokomotywa dzialala dopiero od " + String(b)
         + " (restart lub brak pradu), wczesniejsze zadania mogly zostac wykonane bez niej.";
  }

  char title[64];
  snprintf(title, sizeof(title), "Wiktoria %02d.%02d (%s)%s",
           ti.tm_mday, ti.tm_mon + 1, DNI[ti.tm_wday % 7],
           missed ? " - sa zaleglosci" : "");

  pushover(title, msg);
}

// =========================================================================
// HARMONOGRAM
// =========================================================================
void resetDay() {
  shiftMin = 0;
  snoozeCount = 0;
  summarySent = false;
  for (int i = 0; i < MAX_TASKS; i++) { taskResult[i] = RES_PENDING; taskSnoozed[i] = false; taskAtMin[i] = 0; }
  Serial.println("[PLAN] Nowy dzien.");
}

// firstOfSeries = true przy pierwszym odtworzeniu danej serii (wtedy leci jingiel)
void enqueueAnnouncement(int i, const struct tm &ti, bool firstOfSeries) {
  if (sndJingle[0] && (jingleEvery || firstOfSeries)) audioPlay(sndJingle);

  if (taskSnoozed[i]) audioPlay(SND_PO_DRZEMCE);
  else {
    const char *clip = timeClipFor(scheduledMin(i, ti));
    if (clip) audioPlay(clip);
  }
  audioPlay(tasks[i].audio);
}

void startTask(int i, const struct tm &ti) {
  activeTask = i;
  repeatDone = 0;
  seriesDone = 0;
  gapUntil = 0;
  state = ST_PLAY;
  setFace(FACE_ALARM, tasks[i].l1, tasks[i].l2);
  // Ekran przerysowujemy ZANIM ruszy dzwiek — pelne odswiezenie to spory
  // transfer po SPI i w trakcie odtwarzania potrafilo zabrac czas dekoderowi.
  if (staticDirty) redrawStatic();
  enqueueAnnouncement(i, ti, true);
  repeatDone = 1;
  Serial.printf("[ALARM] %s\n", tasks[i].shortName);
}

void showMessage(const char *l1, const char *l2, FaceMode m) {
  setFace(m, l1, l2);
  msgUntil = millis() + MSG_MS;
  state = ST_MSG;
}

void goIdle(const struct tm &ti) {
  activeTask = -1;
  state = ST_IDLE;
  int nextIdx = -1, nextMin = 24 * 60 + 1, nowMin = minuteOfDay(ti);
  for (int i = 0; i < taskCount; i++) {
    if (taskResult[i] != RES_PENDING) continue;
    int s = scheduledMin(i, ti);
    if (s + GRACE_MIN < nowMin) continue;
    if (s < nextMin) { nextMin = s; nextIdx = i; }
  }
  if (nextIdx < 0 || nowMin < nextMin - 90) setFace(FACE_SLEEP, "Z z z", "");
  else {
    char l1[24];
    snprintf(l1, sizeof(l1), "O %02d:%02d", nextMin / 60, nextMin % 60);
    setFace(FACE_IDLE, l1, tasks[nextIdx].shortName);
  }
}

bool allResolved() {
  for (int i = 0; i < taskCount; i++) if (taskResult[i] == RES_PENDING) return false;
  return true;
}

// =========================================================================
// PRZYCISKI
// =========================================================================
bool pressed(int pin) {
  if (digitalRead(pin) != LOW) return false;
  if (millis() - lastBtnMs < 400) return false;
  lastBtnMs = millis();
  return true;
}

void markDone(int i, const struct tm &ti) {
  taskResult[i] = RES_DONE;
  taskAtMin[i] = minuteOfDay(ti);
  taskSnoozed[i] = false;
  audioPlay(sndDone);            // "Brawo, zadanie wykonane"
}

void handleDone(const struct tm &ti) {
  audioStopAll();
  if (activeTask >= 0) { markDone(activeTask, ti); Serial.printf("[ALARM] Zrobione: %s\n", tasks[activeTask].shortName); }
  showMessage("BRAWO!", "ZROBIONE", FACE_HAPPY);
}

void handleSnooze(const struct tm &ti) {
  if (activeTask < 0) return;
  audioStopAll();
  int base = isWeekend(ti) ? tasks[activeTask].weMin : tasks[activeTask].wdMin;
  int ns = minuteOfDay(ti) + SNOOZE_MIN - base;
  if (ns > shiftMin) shiftMin = ns;
  snoozeCount++;
  taskSnoozed[activeTask] = true;
  taskResult[activeTask] = RES_PENDING;
  Serial.printf("[ALARM] Drzemka, przesuniecie %d min\n", shiftMin);
  audioPlay(SND_DRZEMKA);
  showMessage("DRZEMKA", "15 MINUT", FACE_HAPPY);
}

// =========================================================================
// PANEL WWW
// =========================================================================
const char *PAGE_CSS =
  "<style>body{font-family:system-ui,sans-serif;background:#14161a;color:#e8e8ea;margin:0;padding:18px;}"
  "h1{font-size:20px;margin:0 0 4px}h2{font-size:14px;color:#9aa0a6;font-weight:500;margin:18px 0 8px}"
  ".card{background:#1e2126;border-radius:12px;padding:14px;margin-bottom:12px}"
  ".row{display:flex;justify-content:space-between;align-items:center;padding:8px 0;border-bottom:1px solid #2a2e35}"
  ".row:last-child{border:0}.ok{color:#5ed17a}.bad{color:#ff7a7a}.wait{color:#9aa0a6}"
  ".btn{display:inline-block;background:#2f6fed;color:#fff;text-decoration:none;padding:9px 14px;"
  "border-radius:8px;margin:4px 6px 4px 0;font-size:14px;border:0;cursor:pointer;"
  "font-family:inherit}.btn.grey{background:#33383f}"
  "input[type=range]{width:100%}.big{font-size:34px;font-weight:600}"
  ".volrow{display:flex;align-items:center;gap:16px}"
  ".volrow input[type=range]{flex:1;width:auto;accent-color:#2f6fed}"
  ".volval{font-size:24px;font-weight:600;min-width:74px;white-space:nowrap}"
  ".hint{font-size:12px;color:#9aa0a6;margin-top:10px}"
  "input[type=text],input[type=password]{width:100%;box-sizing:border-box;"
  "padding:10px;margin:4px 0 12px;border-radius:8px;border:1px solid #33383f;"
  "background:#14161a;color:#e8e8ea;font-size:15px;font-family:inherit}"
  "label{font-size:12px;color:#9aa0a6}</style>";

// Nazwy sieci potrafia zawierac apostrofy i znaki specjalne — bez tego
// jeden taki znak rozwalilby cala strone.
String htmlEsc(const String &s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if      (c == '&')  o += "&amp;";
    else if (c == '<')  o += "&lt;";
    else if (c == '>')  o += "&gt;";
    else if (c == '"')  o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
  return o;
}

String htmlHeader(const String &title) {
  return "<!doctype html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>" + title + "</title>" + String(PAGE_CSS) + "</head><body>";
}

// Czy okno edycji sieci jest jeszcze otwarte.
bool wifiEditOpen() {
  return wifiEditArmed && millis() < WIFI_EDIT_WINDOW_MS;
}

int wifiEditMinutesLeft() {
  if (!wifiEditOpen()) return 0;
  return (int)((WIFI_EDIT_WINDOW_MS - millis()) / 60000UL) + 1;
}

void handleRoot() {
  struct tm ti;
  bool ok = nowTm(ti);

  String h = htmlHeader("Lokomotywa");
  h += "<h1>Lokomotywa Wiktorii</h1>";

  char clk[16] = "--:--";
  if (ok) snprintf(clk, sizeof(clk), "%02d:%02d", ti.tm_hour, ti.tm_min);
  h += "<div class='card'><div class='big'>" + String(clk) + "</div>";
  h += "<div class='wait'>" + String(ok && isWeekend(ti) ? "weekend" : "dzien roboczy");
  if (shiftMin) h += " &middot; przesuniete o " + String(shiftMin) + " min";
  h += "</div></div>";

  h += "<h2>Dzisiejszy plan</h2><div class='card'>";
  for (int i = 0; i < taskCount; i++) {
    int s = ok ? scheduledMin(i, ti) : tasks[i].wdMin;
    char t[8]; snprintf(t, sizeof(t), "%02d:%02d", s / 60, s % 60);
    String cls = "wait", txt = "czeka";
    if (taskResult[i] == RES_DONE) {
      cls = "ok";
      char d[8]; snprintf(d, sizeof(d), "%02d:%02d", taskAtMin[i] / 60, taskAtMin[i] % 60);
      txt = "zrobione " + String(d);
    } else if (taskResult[i] == RES_MISSED) { cls = "bad"; txt = "pominiete"; }
    else if (taskResult[i] == RES_SKIP) { cls = "wait"; txt = "wylaczone"; }
    else if (i == activeTask) { cls = "ok"; txt = "TERAZ DZWONI"; }

    h += "<div class='row'><div><b>" + String(t) + "</b> &nbsp; " + String(tasks[i].shortName) + "</div>";
    h += "<div class='" + cls + "'>" + txt + " &nbsp; <a class='btn grey' href='/test?i=" + String(i) + "'>test</a>";
    if (taskResult[i] == RES_PENDING) h += "<a class='btn grey' href='/done?i=" + String(i) + "'>odhacz</a>";
    h += "</div></div>";
  }
  h += "</div>";

  // Suwak zapisuje sie sam po puszczeniu — przycisk pokazuje sie tylko wtedy,
  // gdy przegladarka ma wylaczony JavaScript.
  h += "<h2>Glosnosc</h2><div class='card'><form action='/vol'>"
       "<div class='volrow'><span class='volval'><span id='vv'>"
     + String(volumeStep()) + "</span> / " + String(VOL_STEPS) + "</span>"
       "<input type='range' min='1' max='" + String(VOL_STEPS)
     + "' step='1' name='v' value='" + String(volumeStep())
     + "' oninput='vv.textContent=this.value' onchange='this.form.submit()'></div>"
       "<noscript><button class='btn'>Zapisz</button></noscript>"
       "<div class='hint'>Osiem poziomow co 12,5 procent — tyle rozroznia "
       "wzmacniacz, wiec kazdy krok jest slyszalny.</div></form></div>";

  // --- wylaczenie od-do ---
  h += "<h2>Wylaczenie budzika (np. swieta)</h2><div class='card'>";
  if (ok && isOffDay(ti)) h += "<div class='bad'><b>Dzis budzik jest WYLACZONY.</b></div>";
  if (panelOffFrom) h += "<div class='row'><div>Z panelu</div><div class='wait'>" + fmtDate(panelOffFrom)
                       + " - " + fmtDate(panelOffTo) + " &nbsp; <a class='btn grey' href='/off?clear=1'>Anuluj</a></div></div>";
  if (cfgOffFrom)   h += "<div class='row'><div>Z budzik.cfg</div><div class='wait'>" + fmtDate(cfgOffFrom)
                       + " - " + fmtDate(cfgOffTo) + "</div></div>";
  h += "<form action='/off'>Od <input type='date' name='od' value='" + (panelOffFrom ? isoDate(panelOffFrom) : String(""))
     + "'> do <input type='date' name='do' value='" + (panelOffTo ? isoDate(panelOffTo) : String(""))
     + "'> <button class='btn'>Zapisz</button></form>"
       "<div class='hint'>Obie daty wlacznie. W te dni lokomotywa nie mowi zadnych komunikatow "
       "i nie wysyla podsumowania. Wylaczenie z budzik.cfg mozna zmienic tylko w repo.</div></div>";

  h += "<h2>Sterowanie</h2><div class='card'>"
       "<a class='btn' href='/shift?m=15'>Przesun dzis o 15 min</a>"
       "<a class='btn' href='/shift?m=30'>o 30 min</a>"
       "<a class='btn grey' href='/shift?m=0'>Cofnij przesuniecie</a><br>"
       "<a class='btn grey' href='/reset'>Zresetuj dzisiejszy plan</a>"
       "<a class='btn grey' href='/update'>Sprawdz aktualizacje</a>"
       "<a class='btn grey' href='/reboot'>Restart</a>"
       "<a class='btn grey' href='/wifi'>Sieci Wi-Fi</a></div>";

  h += "<h2>Stan urzadzenia</h2><div class='card'>";
  h += "<div class='row'><div>Program</div><div class='wait'>v" + String(FW_VERSION) + "</div></div>";
  h += "<div class='row'><div>Konfiguracja</div><div class='wait'>v" + String(cfgVersion) + "</div></div>";
  h += "<div class='row'><div>Ostatnie sprawdzenie</div><div class='wait'>" + String(lastCheckInfo) + "</div></div>";
  h += "<div class='row'><div>Wi-Fi</div><div class='wait'>";
  if (WiFi.status() == WL_CONNECTED)
    h += htmlEsc(WiFi.SSID()) + " &middot; siec " + String(activeNet + 1) + " (" + String(WiFi.RSSI()) + " dBm)";
  else
    h += "brak polaczenia";
  h += "</div></div>";
  h += "<div class='row'><div>Edycja sieci</div><div class='"
     + String(wifiEditOpen() ? "ok" : "wait") + "'>"
     + (wifiEditOpen() ? "otwarta jeszcze " + String(wifiEditMinutesLeft()) + " min"
                       : "zamknieta - wymaga wypiecia zasilania")
     + "</div></div>";
  h += "<div class='row'><div>Dysk</div><div class='wait'>" + String((unsigned)(LittleFS.usedBytes() / 1024))
       + " / " + String((unsigned)(LittleFS.totalBytes() / 1024)) + " kB</div></div>";
  h += "<div class='row'><div>Wolna pamiec</div><div class='wait'>" + String((unsigned)(ESP.getFreeHeap() / 1024)) + " kB</div></div>";
  h += "</div></body></html>";

  server.send(200, "text/html; charset=utf-8", h);
}

void redirectHome() {
  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "ok");
}

// Strona z haslami jest chroniona haslem OTA (uzytkownik: budzik).
// Bez ustawionego ota_pass zostaje otwarta — panel i tak dziala tylko w LAN.
bool wifiPageAuth() {
  if (!secOtaPass.length()) return true;
  if (server.authenticate("budzik", secOtaPass.c_str())) return true;
  server.requestAuthentication();
  return false;
}

// Strona pokazywana, gdy ktos wejdzie na /wifi po zamknieciu okna.
void wifiEditClosedPage() {
  String h = htmlHeader("Edycja sieci zamknieta");
  h += "<h1>Edycja sieci zamknieta</h1><div class='card'>"
       "<p>Ze wzgledow bezpieczenstwa formularz z sieciami Wi-Fi dziala tylko "
       "przez <b>10 minut po wlaczeniu zasilania</b>.</p>"
       "<p><b>Zeby go otworzyc:</b> wyjmij wtyczke lokomotywy z gniazdka, wloz "
       "z powrotem i wroc na te strone.</p>"
       "<div class='hint'>Restart z panelu ani restart po aktualizacji programu "
       "nie otwieraja tego okna — liczy sie tylko odciecie zasilania. Dzieki temu "
       "nikt nie zmieni sieci zdalnie, nawet znajac haslo do panelu.</div>"
       "<a class='btn' href='/'>Wroc do panelu</a></div></body></html>";
  server.send(403, "text/html; charset=utf-8", h);
}

void setupWeb() {
  server.on("/", handleRoot);

  server.on("/vol", []() {
    if (server.hasArg("v")) setVolumeStep(server.arg("v").toInt());   // 1-8
    redirectHome();
  });

  server.on("/test", []() {
    int i = server.arg("i").toInt();
    struct tm ti;
    if (i >= 0 && i < taskCount && nowTm(ti)) { audioStopAll(); enqueueAnnouncement(i, ti, true); }
    redirectHome();
  });

  server.on("/done", []() {
    int i = server.arg("i").toInt();
    struct tm ti;
    if (i >= 0 && i < taskCount && nowTm(ti)) {
      if (i == activeTask) { audioStopAll(); activeTask = -1; state = ST_IDLE; }
      markDone(i, ti);
    }
    redirectHome();
  });

  server.on("/shift", []() {
    shiftMin = server.arg("m").toInt();
    if (shiftMin < 0) shiftMin = 0;
    if (shiftMin > 180) shiftMin = 180;
    redirectHome();
  });

  server.on("/off", []() {
    long a = 0, b = 0;
    if (!server.hasArg("clear")) {
      a = parseDate(server.arg("od"));
      b = parseDate(server.arg("do"));
      if (a && !b) b = a;
      if (!a && b) a = b;
      if (a > b) { long t = a; a = b; b = t; }
    }
    panelOffFrom = a; panelOffTo = b;
    prefs.putLong("offFrom", panelOffFrom);
    prefs.putLong("offTo",   panelOffTo);
    // przywrocenie zadan po anulowaniu robi loop() (restoreSkipped)
    redirectHome();
  });

  server.on("/reset", []() {
    audioStopAll();
    activeTask = -1;
    state = ST_IDLE;
    resetDay();
    redirectHome();
  });

  server.on("/update", []() {
    redirectHome();
    if (state == ST_IDLE && audioIdle()) checkRemote(true);   // nigdy w trakcie alarmu
  });

  server.on("/reboot", []() {
    server.send(200, "text/html", "<meta http-equiv='refresh' content='6;url=/'>Restartuje...");
    delay(400);
    ESP.restart();
  });

  // --- edytor sieci Wi-Fi: pozwala dodac siec bez otwierania obudowy ---
  server.on("/wifi", HTTP_GET, []() {
    if (!wifiEditOpen()) { wifiEditClosedPage(); return; }
    if (!wifiPageAuth()) return;
    String h = htmlHeader("Sieci Wi-Fi");
    h += "<h1>Sieci Wi-Fi</h1><div class='card'><form method='post' action='/wifi'>";
    for (int i = 0; i < MAX_NETS; i++) {
      h += "<label>Siec " + String(i + 1) + (i == 0 ? " (glowna)" : "") + "</label>";
      h += "<input type='text' name='s" + String(i + 1) + "' value='" + htmlEsc(netSsid[i])
         + "' placeholder='nazwa sieci'>";
      h += "<input type='password' name='p" + String(i + 1)
         + "' placeholder='" + String(netPass[i].length() ? "haslo zapisane - zostaw puste, by nie zmieniac"
                                                          : "haslo") + "'>";
    }
    h += "<div class='hint'>Okno edycji zamknie sie za " + String(wifiEditMinutesLeft()) + " min.</div>"
         "<button class='btn'>Zapisz</button>"
         "<a class='btn grey' href='/'>Wroc</a>"
         "<div class='hint'>Hasla zapisuja sie w pamieci plytki i nie trafiaja nigdzie indziej. "
         "Puste pole hasla oznacza: zostaw dotychczasowe. Pusta nazwa sieci kasuje wpis.<br>"
         "Nowa siec zostanie uzyta, gdy lokomotywa straci obecne polaczenie albo przy restarcie "
         "— dodanie jej teraz nie zrywa tego, na ktorym wlasnie pracuje.</div>"
         "</form></div></body></html>";
    server.send(200, "text/html; charset=utf-8", h);
  });

  server.on("/wifi", HTTP_POST, []() {
    if (!wifiEditOpen()) { wifiEditClosedPage(); return; }
    if (!wifiPageAuth()) return;
    int changed = 0;
    for (int i = 0; i < MAX_NETS; i++) {
      String ssid = server.arg(String("s") + String(i + 1));
      String pass = server.arg(String("p") + String(i + 1));
      ssid.trim();
      char key[10];

      if (!ssid.length()) {                       // pusta nazwa = skasuj wpis
        if (netSsid[i].length()) changed++;
        netSsid[i] = ""; netPass[i] = "";
        snprintf(key, sizeof(key), "ssid%d", i + 1); prefs.remove(key);
        snprintf(key, sizeof(key), "pass%d", i + 1); prefs.remove(key);
        continue;
      }

      if (ssid != netSsid[i] || pass.length()) changed++;
      netSsid[i] = ssid;
      if (pass.length()) netPass[i] = pass;       // puste = zostaw stare haslo
      snprintf(key, sizeof(key), "ssid%d", i + 1); prefs.putString(key, netSsid[i]);
      snprintf(key, sizeof(key), "pass%d", i + 1); prefs.putString(key, netPass[i]);
    }

    int n = 0;
    for (int i = 0; i < MAX_NETS; i++) if (netSsid[i].length()) n++;
    secretsOk = (n > 0);
    Serial.printf("[SEC] Panel zapisal sieci: %d (zmian: %d)\n", n, changed);

    String h = htmlHeader("Zapisano");
    h += "<h1>Zapisano</h1><div class='card'><p>Znane sieci: <b>" + String(n) + "</b></p>"
         "<div class='hint'>Lokomotywa nadal siedzi na dotychczasowym polaczeniu. "
         "Nowa siec zostanie wyprobowana dopiero, gdy to obecne zniknie — czyli po "
         "przewiezieniu jej pod inny router.</div>"
         "<a class='btn' href='/'>Wroc do panelu</a></div></body></html>";
    server.send(200, "text/html; charset=utf-8", h);
  });

  server.onNotFound(redirectHome);
  server.begin();
}

// =========================================================================
// SETUP
// =========================================================================
void setup() {
  Serial.begin(115200);
  delay(600);
  Serial.printf("\n=== LOKOMOTYWA-BUDZIK v%d ===\n", FW_VERSION);

  // Okno edycji sieci otwiera sie WYLACZNIE po fizycznym wlaczeniu zasilania.
  // ESP.restart() z panelu i restart po aktualizacji daja ESP_RST_SW — wtedy
  // okno pozostaje zamkniete i nikt nie zmieni sieci zdalnie.
  {
    esp_reset_reason_t rr = esp_reset_reason();
    wifiEditArmed = (rr == ESP_RST_POWERON || rr == ESP_RST_EXT ||
                     rr == ESP_RST_BROWNOUT || rr == ESP_RST_UNKNOWN);
    Serial.printf("[SEC] Powod startu: %d, edycja sieci: %s\n",
                  (int)rr, wifiEditArmed ? "OTWARTA na 10 min" : "zamknieta");
  }

  pinMode(BTN_STOP, INPUT_PULLUP);
  pinMode(BTN_PLAY, INPUT_PULLUP);

  prefs.begin("budzik", false);
  volumePct = prefs.getUChar("vol", DEFAULT_VOLUME);
  gainNow = (float)volumeStep() / (float)VOL_STEPS;   // realny poziom, nie surowe %
  cfgVersion = prefs.getInt("cfg", 0);
  panelOffFrom = prefs.getLong("offFrom", 0);
  panelOffTo   = prefs.getLong("offTo",   0);

  if (!tft->begin()) Serial.println("BLAD EKRANU!");
  showBanner("LOKOMOTYWA", "START...");

  loadDefaults();

  if (!LittleFS.begin(false)) {
    Serial.println("!!! BLAD LittleFS — sprawdz Partition Scheme.");
  } else {
    fsReady = true;
    Serial.printf("[FS] %u / %u B\n", (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes());
    loadSecrets();
    if (LittleFS.exists(CONFIG_PATH)) applyConfigFile();
  }

  // Callbacki OTA rejestrujemy zawsze, niezaleznie od tego czy Wi-Fi jest
  // od razu — inaczej po opoznionym polaczeniu aktualizacja szlaby bez
  // wyciszenia audio i bez odmontowania systemu plikow.
  ArduinoOTA.onStart([]() {
    otaInProgress = true;
    delay(200);
    if (ArduinoOTA.getCommand() == U_SPIFFS) LittleFS.end();
    showBanner("AKTUALIZACJA", "");
  });
  ArduinoOTA.onProgress([](unsigned int p, unsigned int t) {
    static int last = -1;
    if (!t) return;
    int pct = p / (t / 100);
    if (pct != last) { last = pct; char b[8]; snprintf(b, sizeof(b), "%d%%", pct); drawCentered(b, 126, 3, COL_TXT2); }
  });
  ArduinoOTA.onError([](ota_error_t e) { otaInProgress = false; staticDirty = true; Serial.printf("Blad OTA[%u]\n", e); });

  if (!secretsOk) {
    showBanner("BRAK", "SECRETS.TXT");
    Serial.println("!!! Wgraj folder data z plikiem secrets.txt (wtyczka LittleFS).");
    delay(3000);
  }

  if (secretsOk) {
    showBanner("LACZENIE", "WI-FI");
    connectWifi(true);
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("[WiFi] IP: "); Serial.println(WiFi.localIP());

    configTzTime(TZ_INFO, "pl.pool.ntp.org", "pool.ntp.org", "time.google.com");
    struct tm ti;
    for (int i = 0; i < 20 && !timeValid; i++) { timeValid = nowTm(ti); delay(500); }
    if (timeValid) Serial.printf("[NTP] %04d-%02d-%02d %02d:%02d\n",
                                 ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday, ti.tm_hour, ti.tm_min);

    ArduinoOTA.setHostname(OTA_HOSTNAME);
    if (secOtaPass.length()) ArduinoOTA.setPassword(secOtaPass.c_str());
    ArduinoOTA.begin();
    otaEnabled = true;

    MDNS.addService("http", "tcp", 80);
    Serial.println("[WWW] http://" OTA_HOSTNAME ".local/");
  } else {
    Serial.println("[WiFi] Brak sieci — budzik dziala dalej, sprobuje co minute.");
  }

  setupWeb();
  nextCheckMs = millis() + 20000;     // pierwsze sprawdzenie po 20 s od startu

  audioQueue = xQueueCreate(10, sizeof(AudioMsg));
  if (fsReady) xTaskCreatePinnedToCore(audioTask, "AudioTask", 16384, NULL, 1, NULL, 1);

  for (int i = 0; i < MAX_TASKS; i++) { taskResult[i] = RES_PENDING; taskSnoozed[i] = false; }
  randomSeed(esp_random());
  staticDirty = true;
}

// =========================================================================
// LOOP
// =========================================================================
void loop() {
  if (otaEnabled) ArduinoOTA.handle();
  server.handleClient();
  if (otaInProgress) { delay(5); return; }

  struct tm ti;
  if (nowTm(ti)) {
    timeValid = true;
    if (bootMin < 0) bootMin = minuteOfDay(ti);
  }

  if (!timeValid) {
    setFace(FACE_SLEEP, "BRAK", "ZEGARA");
    if (staticDirty) redrawStatic();
    updateClock();
    delay(50);
    return;
  }

  if (ti.tm_yday != lastYday) { lastYday = ti.tm_yday; resetDay(); }
  int nowMin = minuteOfDay(ti);

  // --- dzien wylaczony (swieta): zadnych komunikatow, zadnego podsumowania ---
  bool offNow = isOffDay(ti);
  if (wasOffDay && !offNow) {
    // wylaczenie anulowane w trakcie dnia (panel albo zmiana budzik.cfg):
    // wracaja zadania, ktore sa jeszcze przed nami, reszta zostaje "wylaczone"
    for (int i = 0; i < taskCount; i++)
      if (taskResult[i] == RES_SKIP && scheduledMin(i, ti) + GRACE_MIN >= nowMin)
        taskResult[i] = RES_PENDING;
    summarySent = false;
    Serial.println("[PLAN] Koniec wylaczenia, budzik znow dziala.");
  }
  if (offNow && !wasOffDay) Serial.println("[PLAN] Dzien wylaczony (swieta) - bez komunikatow.");
  wasOffDay = offNow;
  if (offNow) {
    if (state != ST_IDLE || activeTask >= 0) { audioStopAll(); activeTask = -1; state = ST_IDLE; }
    for (int i = 0; i < taskCount; i++) if (taskResult[i] == RES_PENDING) taskResult[i] = RES_SKIP;
    summarySent = true;
    setFace(FACE_SLEEP, "SWIETA", "BUDZIK WYLACZONY");
  }

  if (!offNow) {
  // --- przyciski ---
  bool btnDone = pressed(BTN_STOP);
  bool btnSnooze = pressed(BTN_PLAY);

  if (state == ST_PLAY || state == ST_PAUSE) {
    if (btnDone) handleDone(ti);
    else if (btnSnooze) handleSnooze(ti);
  } else if (state == ST_IDLE && btnSnooze) {
    int best = -1, bestMin = 24 * 60 + 1;
    for (int i = 0; i < taskCount; i++) {
      if (taskResult[i] != RES_PENDING) continue;
      int s = scheduledMin(i, ti);
      if (s + GRACE_MIN < nowMin) continue;
      if (s < bestMin) { bestMin = s; best = i; }
    }
    if (best >= 0) startTask(best, ti);
  }

  // --- maszyna stanow ---
  switch (state) {
    case ST_IDLE:
      for (int i = 0; i < taskCount; i++) {
        if (taskResult[i] != RES_PENDING) continue;
        int s = scheduledMin(i, ti);
        if (nowMin >= s && nowMin <= s + GRACE_MIN) { startTask(i, ti); break; }
        if (nowMin > s + GRACE_MIN) {
          taskResult[i] = RES_MISSED;
          Serial.printf("[PLAN] Przespane: %s\n", tasks[i].shortName);
        }
      }
      if (state == ST_IDLE) goIdle(ti);
      break;

    case ST_PLAY:
      if (audioIdle()) {
        if (gapUntil == 0) gapUntil = millis() + REPEAT_GAP_MS;
        else if (millis() >= gapUntil) {
          gapUntil = 0;
          if (repeatDone < REPEATS) { enqueueAnnouncement(activeTask, ti, false); repeatDone++; }
          else {
            seriesDone++;
            repeatDone = 0;
            if (seriesDone < SERIES) { pauseUntil = millis() + PAUSE_MS; state = ST_PAUSE; }
            else {
              taskResult[activeTask] = RES_MISSED;
              Serial.printf("[ALARM] Brak reakcji: %s\n", tasks[activeTask].shortName);
              activeTask = -1;
              goIdle(ti);
            }
          }
        }
      } else gapUntil = 0;
      break;

    case ST_PAUSE:
      if (millis() >= pauseUntil) {
        repeatDone = 0; gapUntil = 0;
        enqueueAnnouncement(activeTask, ti, true);
        repeatDone = 1;
        state = ST_PLAY;
      }
      break;

    case ST_MSG:
      if (millis() >= msgUntil && audioIdle()) { activeTask = -1; goIdle(ti); }
      break;
  }

  // --- podsumowanie dnia na telefon ---
  if (!summarySent && state == ST_IDLE && (allResolved() || ti.tm_hour >= SUMMARY_HOUR)) {
    if (nowMin > 12 * 60) sendSummary(ti);       // nie wysylamy nad ranem
  }
  }   // !offNow

  // --- utrata Wi-Fi: co minute probuj od nowa wszystkich znanych sieci ---
  // Dzieki temu po przeniesieniu lokomotywy do drugiego domu sama sie tam
  // zaloguje, bez podlaczania kabla i bez zmiany czegokolwiek.
  if (state == ST_IDLE && audioIdle() && secretsOk &&
      WiFi.status() != WL_CONNECTED && millis() - lastWifiTry > 60000) {
    Serial.println("[WiFi] Brak polaczenia — szukam znanych sieci...");
    if (connectWifi(false) && !otaEnabled) {
      // pierwsze udane polaczenie po starcie bez sieci: dokonfiguruj uslugi
      configTzTime(TZ_INFO, "pl.pool.ntp.org", "pool.ntp.org", "time.google.com");
      ArduinoOTA.setHostname(OTA_HOSTNAME);
      if (secOtaPass.length()) ArduinoOTA.setPassword(secOtaPass.c_str());
      ArduinoOTA.begin();
      MDNS.addService("http", "tcp", 80);
      otaEnabled = true;
      nextCheckMs = millis() + 10000;
    }
  }

  // --- cykliczne sprawdzanie aktualizacji (tylko gdy budzik nie dzwoni) ---
  if (state == ST_IDLE && audioIdle() && nextCheckMs && millis() >= nextCheckMs)
    checkRemote(false);

  // --- ekran ---
  if (staticDirty) redrawStatic();
  updateClock();
  animateFace();

  delay(10);
}
