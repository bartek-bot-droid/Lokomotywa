# Lokomotywa-budzik

Budzik w kształcie ciuchci na ESP32-S3. Wieczorem prowadzi dziecko przez plan dnia:
mówi, co teraz trzeba zrobić, pokazuje to na okrągłym ekranie z animowaną buzią
i czeka, aż ktoś naciśnie przycisk „zrobione”. Rodzic dostaje wieczorem
podsumowanie dnia na telefon.

To repozytorium jest **publiczne celowo**: lokomotywa sama pobiera stąd konfigurację,
nagrania i nowy program, bez logowania. Dlatego **nigdy nie ma tu haseł**
(Wi-Fi, OTA, Pushover). Leżą wyłącznie na płytce, w pliku `secrets.txt`.

---

## Co jest w repozytorium

| Ścieżka | Co to jest | Czy lokomotywa to czyta |
|---|---|---|
| `budzik.cfg` | plan dnia, zapowiedzi, głośność, lista nagrań, wersja programu | **tak, co godzinę** (adres wpisany na stałe w programie, nie przenosić!) |
| `kod_V6_BUDZIK.ino.bin` | skompilowany program v6 (fw=12), wskazany w `fwurl=` | tak, gdy `fw=` w cfg jest wyższe niż wersja na płytce |
| `kod_V4_BUDZIK.ino.bin` | poprzedni program (fw=11), archiwalny (lokomotywa wgrywa tylko WYŻSZE fw, więc nie da się do niego wrócić samym cfg) | nie |
| `data/*.mp3` | nagrania głosowe | tak, według linii `file=` w cfg |
| `src/kod_V6_BUDZIK/kod_V6_BUDZIK.ino` | kod źródłowy najnowszej wersji (v6, fw=12) | nie, to dla ludzi |
| `secrets.example.txt` | wzór pliku z hasłami, **bez wartości** | nie |

---

## Sprzęt

| Element | Piny |
|---|---|
| ESP32-S3 N16R8 (16 MB flash, 8 MB PSRAM) | |
| Ekran okrągły GC9A01 240×240 (SPI) | CS 17, DC 14, RST 18, SCK 12, MOSI 13 |
| Wzmacniacz I2S MAX98357A + głośnik | BCLK 10, LRC 9, DIN 11, SD (usypianie) 16 |
| Przycisk ZROBIONE | 41 (do masy) |
| Przycisk DRZEMKA | 42 (do masy) |

---

## Jak działa

* Czas z internetu (NTP), strefa Polska z automatyczną zmianą czasu.
* O porze zadania: jingiel → zapowiedź godziny → komunikat zadania. Seria leci 3 razy,
  potem 5 minut ciszy, potem jeszcze 3 razy. Bez reakcji zadanie jest pomijane do jutra
  (po 10 minutach spóźnienia też).
* **ZROBIONE** (pin 41): potwierdza zadanie, gra „brawo”.
  **DRZEMKA** (pin 42): 15 minut przerwy, cała reszta wieczoru przesuwa się o tyle samo.
  W spoczynku DRZEMKA od razu uruchamia najbliższe zadanie.
* Po ostatnim zadaniu (awaryjnie o 23:00) idzie podsumowanie dnia przez Pushover.
* Zna do 3 sieci Wi-Fi i sam łączy się z najsilniejszą (np. dom i dom rodziców).

### Plan dnia (od cfg=7)

| Zadanie | Pon–Pt | Sob–Nd | Nagranie |
|---|---|---|---|
| Witaminki | 19:30 | 20:00 | `wit_1.mp3` |
| Sprzątanie zabawek Tosi | 20:00 | 20:30 | `zabawki_tosia.mp3` |
| Mycie zębów | 20:15 | 20:45 | `zeby.mp3` |
| Szykowanie do kąpieli | 20:30 | 21:00 | `kapanie.mp3` |
| Drugie witaminki | 21:00 | 21:30 | `wit_2.mp3` |
| Szykowanie do spania | 21:30 | 22:00 | `spanie.mp3` |

Zapowiedzi godzin są dobierane **po porze**, nie po zadaniu: o 20:15 lokomotywa szuka
linii `clip=20:15|...`. Jeśli nagrania na daną porę nie ma, mówi sam komunikat.

---

## Panel WWW: http://budzik.local

Działa tylko w tej samej sieci Wi-Fi co lokomotywa (z internetu nie jest dostępny).

* zegar, dzisiejszy plan ze statusem i godziną odhaczenia, przyciski `test` i `odhacz`
* głośność (8 poziomów, zapisywana w pamięci płytki)
* przesunięcie wieczoru o 15 / 30 min na dziś, reset planu, restart, „Sprawdź aktualizacje”
* **wyłączenie budzika od dnia do dnia** (od fw=12, patrz niżej)
* wersja programu i konfiguracji, stan Wi-Fi, pamięć
* `/wifi`: edycja sieci, dostępna tylko przez 10 minut po fizycznym włączeniu zasilania
  (login `budzik`, hasło = `ota_pass` z `secrets.txt`)

---

## Zmiany zdalnie, przez to repozytorium

Lokomotywa sprawdza `budzik.cfg` co godzinę i 20 s po starcie.
**Po każdej zmianie w `budzik.cfg` podnieś `cfg=` o 1**, inaczej zmiana zostanie zignorowana.

| Chcę zmienić | Co zrobić |
|---|---|
| godziny, teksty na ekranie | linie `task=`, potem `cfg=` +1 |
| zapowiedź godziny | linia `clip=GG:MM|/godz_GG_MM.mp3` + nagranie |
| nowe / poprawione nagranie | plik do `data/`, linia `file=/nazwa.mp3|<adres raw>|<rozmiar w bajtach>`, `cfg=` +1 |
| wyłączyć budzik na urlop/święta (fw≥12) | linia `off=2026-12-24|2027-01-01`, `cfg=` +1 |
| program | patrz „Nowa wersja programu” |

Rozmiar w `file=` = „Rozmiar” z właściwości pliku w Windows (nie „Rozmiar na dysku”).
`0` = pobierz tylko, jeśli pliku nie ma. Wrzucaj **najpierw nagrania, potem cfg**.

Po commicie `raw.githubusercontent.com` może przez ok. 5 minut oddawać starą wersję pliku.

### Wyłączanie na święta (od fw=12)

Dwa niezależne sposoby, wystarczy jeden:

* **Panel WWW** → „Wyłączenie budzika”: daty od/do, „Zapisz”. Pamiętane po restarcie,
  „Anuluj” wyłącza.
* **`budzik.cfg`** → linia `off=RRRR-MM-DD|RRRR-MM-DD` (obie daty włącznie). Usunięcie linii
  (i `cfg=` +1) przywraca budzik.

W dni wyłączone: brak komunikatów, ekran śpi z napisem SWIETA, brak podsumowania.
Jeśli wyłączenie skończy się w trakcie dnia, wracają tylko zadania, które są jeszcze przed nami.

### Nowa wersja programu

1. W kodzie podnieś `#define FW_VERSION` **przed** eksportem.
2. Arduino IDE: **Sketch → Export Compiled Binary**.
3. Wrzuć do repo plik `*.ino.bin` (ok. 1,3 MB). **Nigdy `merged.bin`** (16 MB): to obraz
   całego flasha i przez OTA zepsułby płytkę.
4. W `budzik.cfg`: `fw=` nowy numer, `fwurl=` adres pliku, `cfg=` +1.

Nazwa binarki bierze się z nazwy folderu ze szkicem (`kod_V6_BUDZIK` → `kod_V6_BUDZIK.ino.bin`),
więc `fwurl` musi do niej pasować. Nowy program zawsze najpierw testuj przez kabel:
lokomotywa wgrywa go od razu, a nie ma automatycznego powrotu do starej wersji.

---

## Pierwsze wgranie przez kabel

Ustawienia Arduino IDE (core esp32 3.3.x):

| | |
|---|---|
| Board | ESP32S3 Dev Module |
| **Flash Size** | **16MB (128Mb)** |
| **Partition Scheme** | **8M with spiffs (3MB APP/1.5MB SPIFFS)** |
| **PSRAM** | **OPI PSRAM** |
| Flash Mode | QIO 80MHz |
| USB CDC On Boot | Disabled |

Biblioteki: GFX Library for Arduino (Arduino_GFX), ESP8266Audio. Reszta jest w rdzeniu ESP32.

1. Wgraj szkic z `src/kod_V6_BUDZIK/`.
2. Obok szkicu utwórz folder `data` z nagraniami z `data/` tego repo **i** własnym
   `secrets.txt` (wzór: `secrets.example.txt`).
3. `Ctrl+Shift+P` → *Upload LittleFS*. Uwaga: czyści całą partycję, więc folder musi być kompletny.

Zła Flash Size → pętla restartów. Zła partycja → „Partition entry not found” albo brak dźwięku.

---

## Nagrania

ElevenLabs, żeby nowe brzmiały jak stare: głos **Lily – Velvety Actress**,
Eleven Multilingual v2, prędkość 0.91, stabilność 50%, podobieństwo 75%, styl 0%,
wzmocnienie głośnika włączone, MP3 44,1 kHz 128 kbps.

---

## Historia wersji

| Wersja | fw | Co nowego |
|---|---|---|
| V1–V2 | – | odtwarzanie MP3 z LittleFS przez I2S, ekran GC9A01, przyciski |
| V3 | – | pierwszy budzik: plan dnia, powtórki, drzemka, Wi-Fi + OTA |
| V4 | 4 | Pushover, zdalna konfiguracja/nagrania/program z GitHuba, panel WWW |
| V5 | 9 | do 3 sieci Wi-Fi, 8 poziomów głośności, płynne przejścia, jingiel, „brawo” |
| V4 (OTA) | 10 | edycja Wi-Fi tylko 10 min po włączeniu prądu |
| V4 | 11 | wzmacniacz budzony wcześniej (nie ucina jingla), `amp_wake`/`amp_sleep` w cfg |
| **V6** | **12** | plan +1 h, wyłączanie od–do (panel + `off=` w cfg), podsumowanie awaryjnie o 23:00 |

## Bezpieczeństwo

* `secrets.txt` jest w `.gitignore`. Nie dodawaj go ręcznie (`git add -f`).
* Do repo trafiają tylko: `budzik.cfg`, nagrania, `*.ino.bin` i kod źródłowy bez haseł.
* Stare szkice testowe (V1–V3, `kod_OTA`) miały hasła wpisane w kod, dlatego ich tu nie ma.
