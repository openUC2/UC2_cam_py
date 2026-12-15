# Offene Punkte — UC2_cam_py

Alles, was bewusst noch nicht umgesetzt oder noch nicht geprüft ist.

- **Gliederung:** nach Dringlichkeit (Hoch / Mittel / Niedrig), darin neueste zuerst.
- **Je Punkt:** wann er aufkam, wie dringend er ist und woher er stammt.
- **Umsetzen** erst nach einem freigegebenen Plan (siehe CLAUDE.md).
- **Erledigt:** Der Punkt kommt aus dieser Datei in einen Eintrag in STATUS.md.

Am 2026-11-29 aus STATUS.md hierher verschoben: §11.2 und §11.3, §13 „Offen / ungeprüft“ und die
noch offenen „Offen“-Zeilen der Plan-Einträge. Dazu kamen die acht Befunde aus
FableEval.md. Erledigtes ist dabei entfallen; es steht in den Plan-Einträgen von
STATUS.md.

STATUS.md, CLAUDE.md und FableEval.md sind lokale Notizen und nicht in Git.

---

## Hoch

### ToupTek am Gerät prüfen (MTR3CMOS09000KMA)

**Aufgenommen:** 2026-12-15 · **Dringlichkeit:** Hoch, sobald die Kamera da ist · **Quelle:** Plan ToupTek, §9

Der Vendor ToupTek ist seit 2026-12-15 eingebaut, aber noch an keiner Kamera gelaufen. Die Tests mit Kamera gibt es
schon, sie überspringen sich bis dahin: `uv run py_tests -m hardware -k touptek` und
`uv run c_tests -R "ToupTek camera"`.

Ohne Kamera und ohne Fake-SDK nicht prüfbar:
- **Bilder:** Kommen sie bitgenau und rechtsbündig an (Mono14, `OPTION_ZERO_PADDING`)?
- **Binning-Stufen:** summiert oder gemittelt, Lage des Ausschnitts (1488 × 1500 statt 1496 × 1500), ROI-Raster.
- **ROI und Binning** während der Aufnahme.
- **Bildrate setzen geht bei der MTR3 noch nicht** (`can_set_frame_rate` ist `False`, Abweichung vom Plan). Sie hat kein
  `PRECISE_FRAMERATE`, und für `OPTION_FRAMERATE` nennt das SDK weder Einheit noch Bereich; setzen lässt es sich nur bei
  stehender Aufnahme. Erst am Gerät messen, dann freischalten.
- **Bildrate lesen:** Stimmt `Toupcam_get_FrameRate` mit den Zeitstempeln im Ring überein? Höchstrate mit Mono8 und
  Mono14, Verluste, Rolle des DDR-Puffers.
- **Belichtung und Gain:** Bereiche, Wirkung von 100 % als 0 dB; die Automatik darf den Gain nicht ändern
  (`OPTION_AUTOEXP_POLICY` = 0). Läuft sie schon nach dem Öffnen? Das Handbuch sagt es nicht.
- **Seriennummer:** Öffnen mit `"sn:<Seriennummer>"`. Die Suche nennt keine; prüfen, ob ein Öffnen nur zum Lesen
  eine laufende Kamera stört oder die Kühlung einschaltet.
- **Abziehen:**
  - ERROR und Ende der Aufnahme.
  - **Wie lange `Toupcam_Stop`/`Toupcam_Close` danach brauchen.** Hängt Close, beendet sich der Kamera-Prozess nach 5 s
    selbst. Hängt schon Stop, greift nur die Frist von 30 s.
  - Wieder öffnen ohne Neustart.
- **Lange Belichtung (z. B. 60 s):** Dauer von `stop()`/`close()`, und ob Getter in der Frist von 5 s antworten.
- **TEC:**
  - Zustand nach dem Öffnen: `OPTION_TEC` steht im SDK auf 1, kühlt die Kamera also sofort?
  - Zielbereich, Toleranz für `is_temperature_reached`.
  - `keep_cooling_on_close` in beiden Werten; was das SDK beim Schließen selbst tut.
- **Suche:** `list_cameras()` während einer Aufnahme; ohne udev-Regel.
- **udev:** Die Modelltabelle führt die MTR3 unter der USB-Hersteller-ID 0547. Die Regel aus dem SDK trifft auch 04b4,
  also jedes Cypress-Gerät, und lässt sich dann auf 0547 beschränken.
- **Pi 5:** Laden mit 16-KB-Seiten, usbfs-Speicher, Bildrate (ARM-Checkliste).
- **Danach:** README „Tested hardware“ ergänzen.

### Daheng auf dem Raspberry Pi 5: SDK lädt nicht mit dem Standardkernel

**Aufgenommen:** 2026-12-14 · **Dringlichkeit:** Hoch · **Quelle:** STATUS-Eintrag „Daheng-Kameras
(Galaxy-SDK) …“

- **Befund:** `liblog4cplus_gx.so` aus dem ARM-Paket 2.4 hat zwei Segmente, deren Lage in der Datei nur
  zu 4-KB-Seiten passt (Offset 0x547000 zu Adresse 0x8c000, Offset 0x557000 zu 0x9c000). Der
  Standardkernel des Pi 5 hat 16-KB-Seiten. Dort lehnt der Lader sie ab: `ELF load command
  address/offset not page-aligned`. `libgxiapi.so`, beide `.cti` und alle MVS-Bibliotheken passen.
- **Aus der Datei geschlossen, am Pi nicht ausprobiert.** Prüfweg:
  [ARM_Checkliste §9.1](Docs/ARM_Checkliste.md). Mit 4-KB-Seiten läuft das ARM-SDK: am 2026-12-14 in einem
  arm64-Container unter qemu mit der echten Kamera geprüft (Suche, Einstellungen, ein 4-Kanal-Bild).
- **Folgen mit Standardkernel:** keine Daheng-Kamera, und `uv run c_tests` bricht beim Bauen von
  `hikcam_daheng_tests` ab, weil der Build das Programm für die Testliste startet.
- **Wege (Entscheidung des Nutzers):**
  1. `kernel=kernel8.img` in `/boot/firmware/config.txt`. Steht so in README und Checkliste.
  2. `fetch_daheng` rückt die zwei Segmente in der Datei auf 16 KB zurecht (Dateipositionen um 4 KB
     verschieben). Die Adressen passen schon, es wäre also machbar und ginge ohne Kernelwechsel. Es
     verändert aber eine Bibliothek des Herstellers.
  3. Daheng nach einem neueren ARM-Paket fragen. Das x86-Paket ist schon bei 2.6.

### V4L2-Vendor (USB-Webcam), Teil B2: Regler-API

**Aufgenommen:** 2026-11-26 · **Dringlichkeit:** Hoch · **Quelle:** STATUS-Eintrag „USB-Kamera
an /dev/video5 … (Teil B)“; B1 erledigt mit 2.5.0 (STATUS-Eintrag „Vendor V4L2 … B1“, 2026-12-02)

**Stand:** Plan vorhanden, wartet auf die ausdrückliche Freigabe. Am 2026-12-14 aus
dem damaligen Plan (Abschnitt B2) hierher übernommen und mit dem Code von
2.6.0 abgeglichen; maßgeblich ist dieser Eintrag. 3.0.0 hat daran nichts geändert.

- **Ziel:** Gain, Helligkeit, Kontrast, Weißabgleich, Fokus usw. einer Webcam aus Python lesen
  und setzen. **Nächstes IPC-Protokoll** (heute 7, seit 2026-12-15 mit `keep_cooling_on_close`). Die Versionsnummer
  hängt davon ab, ob Daheng vorher kommt.
- **Entschieden (Nutzer):** Die Regler laufen in Geräteeinheiten über eine eigene API, nicht über
  `gain_db`.
- **Python:** `camera.controls() -> dict[str, ControlInfo]` und `camera.set_control(name, value)`.
  Die Namen kommen in snake_case aus dem Treiber.
- **C++-Kern:**
  - [CameraBase](core/include/CameraBase.h): `deviceControls()`, `getDeviceControl()` und
    `setDeviceControl()`; Standard: keine Regler. Nicht `= 0`, wie bei der Temperatur, damit die
    anderen Kameras unverändert bleiben.
  - [V4l2Camera](core/include/V4l2Camera.h) überschreibt sie. `queryControl()`, `getControl()`
    und `setControl()` gibt es in [V4l2Device](core/include/V4l2Device.h) schon.
  - **Fehlt noch:** die Aufzählung aller Regler (`V4L2_CTRL_FLAG_NEXT_CTRL`); bisher muss man die
    ID kennen. Vorlage: [v4l2_raw_frames.py](Examples/v4l2_raw_frames.py).
- **Kamera-Prozess:** Ops `ListControls`, `GetControl` und `SetControl` ans Ende von `ipc::Op`
  ([CamIpc.h](core/include/CamIpc.h)), dazu [CamWorker.cpp](core/src/CamWorker.cpp) und
  [RemoteCamera](core/include/RemoteCamera.h).
- **Bindings:** `bindCameraApi()` in [hik_py.cpp](bindings/hik_py.cpp) und
  [_hik.pyi](python/uc2_cam_py/_hik.pyi).
- **Tests:** C++ ohne Gerät (Standard „keine Regler“, Namen in snake_case, IPC-Rundreise), mit
  Gerät `[v4l2]`; Python in beiden Prozessmodellen.
- **Doku:** [Schnittstellen-Doku](Docs/UC2_cam_py_interface.md), README, CHANGELOG,
  `VERSION`.
- **Vor der Umsetzung zu klären:**
  - Erscheinen Belichtung und Belichtungsautomatik auch in `controls()`, obwohl es
    `exposure_time_ms` gibt?
  - Was macht `set_control()` bei unbekanntem Namen, bei Werten außerhalb des Bereichs und bei
    gerade inaktiven Reglern (z. B. Weißabgleich bei laufender Automatik)?
  - Kommen die Regler ins Settings-JSON der Session?
- **Mit T2 zusammenlegen (2026-12-15):** Die API soll auch die ToupTek-Regler tragen (Mittel, „ToupTek-Regler
  (T2)“). Dafür braucht sie neben Zahl und Bool auch:
  - Aufzählungen,
  - reine Lesewerte,
  - Einheiten,
  - die Angabe „braucht Neustart“,
  - Befehle ohne Wert (z. B. Dunkelbild aufnehmen) und
  - Regler, die nur in einem bestimmten Modus wirken.
  Es wird das IPC-Protokoll 8; 7 ist seit 2026-12-15 vergeben.

### Eine überschrittene Antwortfrist beendet auch einen gesunden Kamera-Prozess

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Hoch · **Quelle:**
FableEval.md §4, Befund 1

- **Der Fehler:** Der Kamera-Prozess arbeitet Befehle nacheinander ab, die Frist der Anwendung
  läuft aber ab dem Senden. Sie beträgt 5 s für Abfragen und 30 s für `start`, `stop`, `close` und
  Geometrie. Danach folgt SIGKILL, und die Kamera ist verloren.
- **Auslöser:**
  - Ein Getter aus einem zweiten Thread, während `stop()` noch leert (M1: Kamera nach 5,5 s
    verloren).
  - Langes Leeren auf einem langsamen Datenträger.
- **Empfehlung:**
  - Aufrufe je Kamera nacheinander senden, dann beginnt die Frist erst mit der Bearbeitung.
  - Während des Leerens Lebenszeichen senden.
- **Am Pi beobachtet (2026-11-29):** Pi 5, SD-Karte, `CharacterizePerformance.py --images 3000
  --no-rgba`.
  - `stop()` lief in die 30-s-Frist, und der Kamera-Prozess wurde beendet. Die Sidecar bekam
    keine `writeStats`, das Skript endete mit „has no write statistics“.
  - Ursache: `fsync()` beim Schließen wartet auf den Rückstand im Page-Cache. Der pendelt sich bei
    `vm.dirty_ratio` ein (Standard 20 %), bei 8 GB RAM also gut 1 GB. Bei 20–40 MB/s dauert das
    30–80 s.
  - Umgehung bis dahin: `vm.dirty_bytes` begrenzen oder die Bildrate senken
    ([ARM_Checkliste.md §11](Docs/ARM_Checkliste.md)).
- **Zu bewerten** (Nutzer, nächster Schritt; nichts davon ist entschieden):
  - Lebenszeichen des Kamera-Prozesses, solange er leert, statt einer festen Frist.
  - `stop()` antwortet früh, das Schließen mit `fsync` läuft im Hintergrund.
  - Den Rückstand während der Aufnahme begrenzen: `sync_file_range()` alle paar MB, dazu
    `posix_fadvise(POSIX_FADV_DONTNEED)`.
  - `O_DIRECT` (am Page-Cache vorbei; verlangt ausgerichtete Puffer und Längen).
  - Nur dokumentieren: `vm.dirty_bytes` bzw. `vm.dirty_background_bytes`.
  - **Einwand des Nutzers:** Eine Writeback-Begrenzung könnte das Auslesen der Kamera bremsen.
    Das soll vor einer Entscheidung geklärt werden. Unter `Overwrite` wartet der Producer nie auf
    den Writer, unter `Wait` schon. Zu messen sind Speicherbandbreite und CPU auf dem Pi.
- **Lange Belichtungen (2026-12-15, ToupTek):** Eine gekühlte Schwachlichtkamera belichtet oft länger als die Fristen
  (5 s / 30 s). Wartet das SDK bei `stop()` oder bei einem Getter auf das Ende der Belichtung, beendet die Frist einen
  gesunden Kamera-Prozess.
  - **Erledigt am 2026-12-15 für das Freigeben:** `close()` antwortet, sobald die Aufnahme beendet und gespeichert ist.
    Hängt danach das Freigeben der Kamera, beendet sich der Kamera-Prozess nach 5 s selbst.
  - **Offen:** die Fristen an die Belichtungszeit binden, für `stop()` und die Getter.

---

## Mittel

### ToupTek-Regler (T2)

**Aufgenommen:** 2026-12-15 (geplant seit 2026-12-14) · **Dringlichkeit:** Mittel · **Quelle:** Plan ToupTek, T2;
Entscheidungen des Nutzers vom 2026-12-14 und 2026-12-15

- **Ziel:** kameraspezifische Einstellungen über die allgemeine Regler-API, zusammengelegt mit V4L2-B2 (Hoch).
  **Die Auswahl trifft der Nutzer.**
- **Schon über die Schnittstelle abgedeckt, nicht T2:**
  - Belichtung, Gain, Bildrate, ROI, Hardware-Binning.
  - Sensortemperatur, Zieltemperatur, Kühlung ein/aus und `keep_cooling_on_close` (umgesetzt am 2026-12-15).
- **Spalte „MTR3“:** laut Modelltabelle des SDK (`0547:141e`, ohne Kamera gelesen). „Gerät“ heißt, das zeigt erst die Kamera.

| Gruppe | Regler | SDK | Werte | MTR3 |
|---|---|---|---|---|
| Kühlung | Lüfter | `OPTION_FAN` | 0 aus, 1 … max, −1 Standard | ja, nur aus/an |
| | TEC-Spannung (lesen) | `OPTION_TEC_VOLTAGE` | 0,1 V | Gerät |
| | Grenze der TEC-Spannung | `OPTION_TEC_VOLTAGE_MAX`, `…_MAX_RANGE` | 0,1 V | Gerät |
| | Heizung gegen Beschlag | `OPTION_HEAT`, `OPTION_HEAT_MAX` | 0 … max | ja |
| | Stromsparmodus | `OPTION_LOW_POWERCONSUMPTION` | 0/1 | Gerät |
| Sensor | Conversion Gain | `OPTION_CG` | 0 LCG, 1 HCG (2 HDR nur mit Flag `CGHDR`) | LCG/HCG |
| | Black Level | `OPTION_BLACKLEVEL`, `OPTION_BLACKLEVEL_AUTOADJUST` | 0 … 31·2^(Bit−8), bei 14 Bit 0 … 1984 | ja |
| | Low Noise (weniger Rauschen, niedrigere Bildrate) | `OPTION_LOW_NOISE` | 0/1 | ja |
| | High Full Well | `OPTION_HIGH_FULLWELL` | 0/1 | nein |
| | Auslesemodus | `OPTION_READOUT_MODE` | IWR/ITR | Gerät |
| | Global Reset | `OPTION_GLOBAL_RESET_MODE` | 0/1 | Gerät (Rolling Shutter) |
| | Digitales Binning (im SDK, CPU) | `OPTION_BINNING` | 2 … 8; Summe mit/ohne Sättigung, Mittel. Neustart | ja |
| | **Defektpixel-Korrektur** | `OPTION_DEFECT_PIXEL` | 0/1, **Standard an** (Nutzer, 2026-12-15) | ja |
| Korrekturen, nur mit `OPTION_RAW = −1` | Flat Field | `OPTION_FFC`, `Toupcam_FfcOnce`, `…Import` | an/aus/zurück, Mittelung 1 … 255 | Gerät |
| | Dunkelbild (für lange Belichtungen) | `OPTION_DFC`, `Toupcam_DfcOnce`, `…Import` | ebenso | Gerät |
| | Festmusterrauschen | `OPTION_FPNC`, `Toupcam_FpncOnce` | | Gerät |
| Übertragung, Geometrie | Geschwindigkeitsstufe | `put_Speed` | 0 … max | 0 … 2 |
| | Bandbreite | `OPTION_BANDWIDTH` | 1 … 100 % | nein (kein `PRECISE_FRAMERATE`) |
| | Spiegeln | `put_HFlip`/`put_VFlip`, `OPTION_UPSIDE_DOWN` | 0/1 | Gerät |
| | Drehen | `OPTION_ROTATE` | 0/90/180/270, Neustart | Gerät |
| | Testbild | `OPTION_TESTPATTERN` | | Gerät |
| | Puffer | `OPTION_FRONTEND_DEQUE_LENGTH` (2 … 1024, Standard 4), `OPTION_DDR_DEPTH`, `OPTION_FLUSH` | | DDR ja |
| Belichtungsautomatik (niedrig) | Ziel, Bereich, AE-ROI, Policy, Dämpfung | `put_AutoExpoTarget`, `put_AutoExpoRange`, `put_AEAuxRect`, `OPTION_AUTOEXP_POLICY`, `…_THRESHOLD`, `OPTION_AUTOEXPOSURE_PERCENT`, `…_EXPOTIME_DAMP`, `…_GAIN_DAMP`, `OPTION_OVEREXP_POLICY` | | ja |
| Nur lesen | Diagnose | `OPTION_NUMBER_DROP_FRAME` (geht schon in T1 ins Verlust-Log), `OPTION_FRONTEND_DEQUE_CURRENT`, `OPTION_UPTIME`, `OPTION_LINE_TIME`; Firmware- und Hardware-Version (T1: Log beim Öffnen) | | ja |

- **Hinweise:**
  - Die Korrekturen (FFC, DFC, FPNC) wirken nur mit `OPTION_RAW = −1`. Das weicht von „immer roh“ ab und braucht eine
    eigene Entscheidung.
  - `Toupcam_DfcOnce` usw. sind Befehle ohne Wert, `…Import` erwartet einen Dateipfad.
- **Gehört zu T3 (Trigger), nicht hierher:** `OPTION_TRIGGER`, `Toupcam_Trigger`, `Toupcam_IoControl`,
  `OPTION_EXPOSURE_PRE/POST_DELAY`, `OPTION_TRIGGER_CANCEL_MODE`, `OPTION_TIMED_TRIGGER_*`, `OPTION_AUTOEXPO_TRIGGER`,
  Hardware-Ereignisse.
- **Nicht geplant:**
  - Nur im ISP-Modus, also gegen „immer roh“: Weißabgleich, `OPTION_CURVE`/`LINEAR`, Kontrast, Sättigung,
    `OPTION_DEMOSAIC`, `OPTION_DENOISE`, `OPTION_SHARPENING`.
  - Nur bei bestimmten Modellen; die MTR3 hat keines davon: Lichtquelle, Filterrad, Fokussierer, Rücklicht, LED,
    mechanischer Verschluss.

### Daheng: noch nicht geprüft oder bewusst offen

**Aufgenommen:** 2026-12-14 · **Dringlichkeit:** Mittel · **Quelle:** STATUS-Eintrag „Daheng-Kameras
(Galaxy-SDK) …“

- **Raspberry Pi:** SDK-Start, Bildrate und Verluste: [ARM_Checkliste §9.1](Docs/ARM_Checkliste.md).
- **GigE und Farbkameras** sind mitgebaut, aber ohne Kamera nicht geprüft. Bei GigE setzt der
  Code die größte Paketgröße, die das Netz verträgt; auch das ist ungeprüft. Farbe kommt als Bayer, wie bei HikRobot.
- **Modelltabelle** (`MODELS` in [daheng.py](python/uc2_cam_py/daheng.py)): Andere Modelle haben
  `pixel_pitch_um = None`, bis ihr Wert aus dem Datenblatt eingetragen ist.
- **400 MB/s:** Das ist mehr, als USB3 trägt, die Kamera verliert dann etwa jedes 1090. Bild. Das ist
  dokumentiert und wird gewarnt, aber nicht verhindert. Verlustfrei gemessen sind 395 MB/s (78,8
  Bilder/s).
- **Auswertung der Polarisation** (Grad und Winkel) macht das Paket nicht; ein Beispiel steht in der
  README.

### HikRobot-TEC: Knotennamen an einem gekühlten Modell bestätigen

**Aufgenommen:** 2026-12-04 · **Dringlichkeit:** Mittel · **Quelle:** STATUS-Eintrag
„Sensortemperatur und Kühlung (TEC) …“, Entscheidung des Nutzers

- Für HikRobot gibt es bisher nur den Messwert (`DeviceTemperature`, Selector `Sensor`).
  `can_set_temperature` ist dort immer `False`.
- Das MVS-SDK im Projekt nennt keine Knoten für die Kühlung. Geprüft wurden die Header, die
  Entwicklerdoku und `工业相机SDK可配置化参数表.xlsx`; Treffer gab es nur im Infrarot-Demo.
- **Zu tun, sobald ein gekühltes Modell da ist:**
  - Im Feature-Baum des MVS-Clients die Knoten für Sollwert, Ein/Aus und Status ablesen.
  - Diese Hooks in `HikCamera` überschreiben: `canSetTemperature`,
    `temperatureSetpointRangeC`, `getTemperatureSetpointC`, `setTemperatureSetpointC`,
    `disableCooling` und `getTemperatureReached`. Ein Status-Knoten hat dabei Vorrang vor einer
    Toleranz.
  - Spec §8/§11 und `[hardware]`-Test nachziehen.
- Ebenfalls ungeprüft: Gibt es `DeviceTemperature` und den Eintrag `Sensor` an den bisherigen
  Modellen wirklich?

### V4L2: noch nicht geprüft oder bewusst offen

**Aufgenommen:** 2026-12-02 · **Dringlichkeit:** Mittel · **Quelle:** STATUS-Eintrag „Vendor V4L2
… B1“

- **Abziehen im Betrieb** ist nicht am Gerät geprüft. Der Weg (`waitFrame` → Fehler →
  `reportDeviceLost()`) ist gebaut; der Nutzer kann ihn mit einer laufenden Aufnahme prüfen:
  ERROR im Log, `wait_for_image()` kehrt sofort mit `None` zurück, `is_recording` wird False.
- **Raspberry Pi** nicht geprüft: [ARM-Checkliste §12](Docs/ARM_Checkliste.md). Dort auch, ob
  die Aufzählung die CSI-/ISP-/Codec-Knoten wirklich auslässt.
- **Formate außer YUYV** (GREY, Y16, RGB3, Bayer) nur über die Abbildungstabelle getestet; keine
  Kamera mit diesen Formaten zur Hand.
- **MJPG** als Option (für USB 2 oder eine SD-Karte) passt nicht in die Slots fester Größe; wäre
  ein eigener Schritt.
- Die YUV-Umrechnung in `to_rgba` hat keinen SIMD-Code (2,7 ms für 1920×1200 auf x86); erst, wenn
  eine Messung es verlangt.

### macOS auf Apple Silicon (M2 und neuer) unterstützen

**Aufgenommen:** 2026-11-27 · **Dringlichkeit:** Mittel · **Quelle:** Frage des Nutzers im Chat ·
**Stand:** nur Befund, kein Plan

**Befund:** nur aus dem Code gelesen, ohne Mac.

- **`to_rgba` (SIMD) ist bereit.**
  - CMake meldet auf Apple Silicon den Prozessor `arm64`, damit wird der NEON-Pfad gewählt.
  - AppleClang bekommt `-ffp-contract=off`, weil `"Clang"` auch auf `AppleClang` passt.
  - Am 2026-11-27 lokal geprüft: `clang++ --target=arm64-apple-macos13 -ffreestanding -c
    core/src/ImageConvert_neon.cpp` übersetzt ohne Warnung, und die Assembly enthält kein
    `fmla`/`fmadd`.
  - Ausgeführt wurde der Code nie.
- **Der Core übersetzt nicht.** Drei Dateien werden immer gebaut und nutzen Linux-Schnittstellen
  ohne Guard:

  | Datei | Problem auf macOS |
  |---|---|
  | [CamWorker.cpp:14](core/src/CamWorker.cpp#L14), `:276`, `:354` | `<sys/prctl.h>` und `prctl(PR_SET_NAME)` fehlen |
  | [RemoteCamera.cpp:241](core/src/RemoteCamera.cpp#L241) | `SOCK_CLOEXEC` fehlt. `SOCK_SEQPACKET` für `AF_UNIX` gibt es meines Wissens auch nicht (ungeprüft). |
  | [CamIpc.cpp:329](core/src/CamIpc.cpp#L329) | `MSG_CMSG_CLOEXEC` fehlt |

- **Kamera im eigenen Prozess:** geht unter macOS nicht. Die drei Dateien oben setzen sie um, und
  der Shared Memory des Ring Buffers braucht `memfd_create` mit Seals.
  - In [UC2_RingBuff.cpp:336](core/src/UC2_RingBuff.cpp#L336) ist das sauber mit `__linux__`
    geschützt.
  - [_process.py:40](python/uc2_cam_py/_process.py#L40) lehnt `separate_process=True`
    außerhalb von Linux schon ab.
  - Der Standard `defaults.SEPARATE_PROCESS` ist aber `True`.
- **Ring Buffer im selben Prozess:** portabel. Ohne Futex fragt das Warten jede 1 ms ab
  (`futexWait`-Rückfall). Das funktioniert, verzögert aber um bis zu 1 ms.
- **HikRobot:** Im Projekt liegen nur die Linux-Bibliotheken des MVS-SDK (`lib/64`,
  `lib/aarch64`, [core/CMakeLists.txt:78](core/CMakeLists.txt#L78)). `--disable-new-dtags`
  ([core/CMakeLists.txt:315](core/CMakeLists.txt#L315)) versteht nur der GNU-Linker. Ohne SDK
  baut CMake „nur Simulated“. Ob es ein passendes MVS-SDK für macOS gibt, ist ungeprüft.
- **Debug-Fenster:** braucht X11. Ohne X11 baut CMake ohne Fenster; das ist schon vorhanden.
- **Universal2-Build** (arm64 + x86_64 in einem Durchgang) bricht ab. CMake sieht nur einen
  Prozessor, deshalb würde `ImageConvert_sse41.cpp` mit `-msse4.1` auch für die ARM-Hälfte
  übersetzt. Die Abhilfe wäre, den Satz nach Compiler-Makros zu wählen (`__SSE4_1__`/`__aarch64__`)
  statt nach `CMAKE_SYSTEM_PROCESSOR`. Wheels je Architektur sind davon nicht betroffen.
- **Intel-Mac:** Dort liefe der SSE4.1-Pfad. Dass `__builtin_cpu_supports` unter AppleClang
  funktioniert, ist ungeprüft.

**Vorschlag, Stufe 1: Minimalport für Simulated, im selben Prozess, `to_rgba`:**

1. `CamWorker.cpp`, `RemoteCamera.cpp`, `CamIpc.cpp` und `uc2_cam_worker` außerhalb von Linux
   nicht bauen, oder hinter `#if defined(__linux__)` stellen. `RemoteCamera` meldet dann beim
   Öffnen einen klaren Fehler.
2. `defaults.SEPARATE_PROCESS` außerhalb von Linux auf `False`.
3. Tests, die den Kamera-Prozess brauchen, außerhalb von Linux überspringen (C++ und pytest).
4. Prüfen auf einem Mac (M2+): Build, `ctest`, `py_tests`, `[convert][simd]` (NEON bitgleich) und
   die Zeitmessung aus [ARM_Checkliste §7.1](Docs/ARM_Checkliste.md).

**Stufe 2: Kamera im eigenen Prozess auf macOS.** Das ist deutlich größer:

- Shared Memory über `shm_open`/`mmap` statt memfd.
- Ein Socket-Protokoll mit `SOCK_STREAM` und eigener Nachrichtengrenze statt `SOCK_SEQPACKET`.
- CLOEXEC über `posix_spawn` mit `POSIX_SPAWN_CLOEXEC_DEFAULT` statt `SOCK_CLOEXEC` und
  `MSG_CMSG_CLOEXEC`.
- Optional ein Ersatz für den Futex (`os_sync_wait_on_address` ab macOS 14.4).

**Voraussetzung:** ein Mac mit Apple Silicon zum Testen. Hier lässt sich nur der freistehende
NEON-Teil übersetzen, nicht das ganze Projekt, denn es gibt kein macOS-SDK.

### NEON-Pfad von `to_rgba` auf dem Pi 5 ausführen

**Aufgenommen:** 2026-11-27 · **Dringlichkeit:** Mittel · **Quelle:** STATUS-Eintrag
„`ImgData.to_rgba(scale_width)` …“

- Die NEON-Kernel sind nur übersetzt (clang für aarch64, ohne FMA), nie ausgeführt.
- Auf dem Pi 5 [ARM_Checkliste §7.1](Docs/ARM_Checkliste.md) abarbeiten:
  - `convert_kernels()` gibt `neon` aus.
  - `[convert]` ist grün, und die `[convert][simd]`-Fälle werden nicht übersprungen.
  - Die Zeiten von `auto` und `scalar` werden festgehalten.

### Speichermessung: lange Läufe und Pi 5

**Aufgenommen:** 2026-11-14 · **Dringlichkeit:** Mittel · **Quelle:** STATUS-Kopf, Eintrag
„Schreibstatistik auf Wunsch und Messskript — Version 2.2.1“

- Das Skript (seit 2026-11-29 [Examples/CharacterizePerformance.py](Examples/CharacterizePerformance.py),
  vorher `MeasureSaveTime.py`) lief bisher nur kurz: 100 Bilder, MV-CA023-10UM, NVMe, Schreiben
  0,38 ms je Bild.
- Offen sind lange Läufe über die Dirty-Grenze des Page-Cache hinaus (dann bestimmt die Platte das
  Tempo) und der Pi 5 mit SD-Karte bzw. SSD.
- Die Befehle stehen in [ARM_Checkliste §11](Docs/ARM_Checkliste.md), auch der lange Lauf.
- Der Nutzer nimmt die Messung später wieder auf. Verwandt mit Befund 6 (Kernverteilung).

### Ohne `close()` hält der Destruktor den GIL bis zu 30 s

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Mittel · **Quelle:**
FableEval.md §4, Befund 2

- Wer eine Kamera ohne `close()` und ohne `with` verwirft, hält alle Python-Threads an, bis der
  Kamera-Prozess antwortet. Der Destruktor des Bindings gibt den GIL nicht frei.
- M2: 30 010 ms Stillstand, gegenüber 11 ms mit `close()`.
- Empfehlung: `Camera.__del__` ruft `close()`, dazu ein Deleter, der den GIL freigibt.

### Die Aufnahmedatei: Schreibfehler werden übergangen

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Mittel · **Quelle:**
FableEval.md §4, Befund 3

- **Erledigt 2026-11-30, der Teil zu beschädigten Datensätzen:** Ein zerrissener Datensatz bleibt
  in der `.uc2rb` und ist mit `kFlagTorn` markiert. Nach Wahl des Nutzers wird er markiert statt per
  `ftruncate()` entfernt. Siehe STATUS-Eintrag „Zerrissene Datensätze markieren …“.
- **Offen, Schreibfehler:** Nach einem Fehler, etwa bei voller Platte, schreibt er weiter, und
  `camera.py` verwirft das Fehlerflag.
- **Empfehlung:**
  - Nach einem Schreibfehler das Speichern beenden.
  - Gespeicherte und verlorene Bilder und den Fehlerzustand als Eigenschaft der Kamera anbieten.

### Kopierfreie Bilder verlangen vom Anwender ein Prüfprotokoll

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Mittel · **Quelle:**
FableEval.md §4, Befund 4

- Bei 16 Slots und 100 Bildern/s gehört der Speicher eines Bildes nach 160 ms einem anderen Bild.
  Der Anwender muss danach `is_valid()` prüfen oder vorher kopieren.
- Empfehlung: eine sichere Variante, etwa `get_last_image(copy=True)`, die kopiert, die Gültigkeit
  prüft und bei Bedarf wiederholt.

### Die Kernverteilung ist nicht steuerbar und auf dem Pi 5 nicht gemessen

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Mittel · **Quelle:**
FableEval.md §4, Befund 6, `Todos.md` („CPU-Affinität“)

- Heute verteilt der Kernel die Kamera-Prozesse. Affinität und Priorität lassen sich nicht setzen.
- Empfehlung: erst auf dem Pi 5 messen, dann entscheiden. Gemessen werden eine bis vier Kameras
  bei voller Auflösung mit Speichern auf SSD: Bildrate, verlorene Bilder, Last je Kern.
- Ein Entwurf für `cpu_affinity=` steht in `Todos.md`.

### Trigger ist nur ein Platzhalter

**Aufgenommen:** 2026-10-18 · **Dringlichkeit:** Mittel · **Quelle:** bisher STATUS §13,
Schnittstellen-Doku §11, `Todos.md` („Triggering“)

- Die Kamera läuft immer freilaufend; `can_set_trigger` ist nur vorbereitet.
- **T3 (2026-12-15, aus dem ToupTek-Plan):** Herstellerübergreifend `trigger` statt Platzhalter: Software- und externer
  Trigger, Quelle, Flanke, Verzögerung, Strobe/Ausgang. **Die Schnittstelle legt der Nutzer fest.**
  - **ToupTek:** `OPTION_TRIGGER` (Video, Software, extern, beides, selbst), `Toupcam_Trigger`, `Toupcam_IoControl`,
    Verzögerungen, Hardware-Ereignisse (Belichtung Start/Ende).
  - **Die MTR3CMOS09000KMA kann nur Software-Trigger:** kein externer Trigger, keine I/O-Leitungen, aber
    Hardware-Ereignisse.
  - **HikRobot und Daheng:** `TriggerMode`/`TriggerSource`. Daheng setzt beim Öffnen alle Trigger aus.

### Das X11-Fenster kann beim Öffnen hängen

**Aufgenommen:** 2026-09-03 · **Dringlichkeit:** Mittel · **Quelle:** Review 2026-09-03 (bisher
STATUS §11.3, P2), FableEval.md Befund 8

- `ImageWindow` wartet mit `XNextEvent` ohne Timeout
  ([ImageWindow.cpp:53](core/src/ImageWindow.cpp#L53)). Der Konstruktor kann so endlos hängen,
  und der Headless-Fallback greift an dieser Stelle nicht.
- Das trifft `debug_window=True` in beiden Prozessmodi.

---

## Niedrig

### Ohne MVS-SDK meldet der Import einen ERROR

**Aufgenommen:** 2026-12-15 · **Dringlichkeit:** Niedrig · **Quelle:** Prüfung des ToupTek-Plans gegen die Vorgabe
des Nutzers vom 2026-12-15

- **Vorgabe:** Fehlende Kameras oder SDKs führen nicht zu Fehlern.
- **Heute:** Fehlt das MVS-SDK, loggt `import uc2_cam_py` einen ERROR (`__init__.py`, seit 2026-10-27 so gewollt, als
  HikRobot der einzige Hersteller mit SDK war). Bei Daheng und ToupTek ist es INFO.
- **Zu entscheiden:** HikRobot ebenfalls auf INFO setzen? Das betrifft auch `test_hik.py` und die Schnittstellen-Doku.

### `to_rgba`: Parameter `out=` zum Wiederverwenden eines Puffers

**Aufgenommen:** 2026-11-27 · **Dringlichkeit:** Niedrig · **Quelle:** STATUS-Eintrag
„`ImgData.to_rgba(scale_width)` …“ (Beobachtung)

- Wer viele Ergebnisse gleichzeitig hält, zahlt für jedes neue Array die Seitenfehler frischen
  Speichers. Bei 1920×1200 brauchten 50 gehaltene Bilder 2,1 ms statt 0,8 ms je Bild.
- Ein optionales `out=` würde einen vorhandenen Puffer füllen.

### `to_rgba`: zurückgestellte Optimierungen

**Aufgenommen:** 2026-11-27 · **Dringlichkeit:** Niedrig · **Quelle:** Plan `to_rgba`
(`currentPlan.md` im Commit `c649027`, „Bewusst nicht in diesem Plan“)

- AVX2 als dritter x86-Satz.
- SIMD für C = 4 (`vld4q` bzw. `pshufb`).
- SIMD für den Horizontalpass bei krummen Faktoren.
- Ein Superpixel-Pfad für Bayer ab Faktor 2.
- Alles erst, wenn eine Messung es verlangt. Die heutigen Zeiten stehen im STATUS-Eintrag.

### Das Debug-Fenster auf `to_rgba` umstellen

**Aufgenommen:** 2026-11-27 · **Dringlichkeit:** Niedrig · **Quelle:** STATUS-Eintrag
„`ImgData.to_rgba(scale_width)` …“

- `_preview.to_display` arbeitet in numpy, grau und mit nächstem Nachbarn (0,97 ms bei
  1920×1200).
- `to_rgba` wäre schneller und mittelt über die Fläche.
- Für Farbe bräuchte `ImageWindow` eine RGBA-Ausgabe; heute gibt es nur `show_gray8`.

### `ctest -j8` mit Kamera: `RESOURCE_LOCK` für die `HikCamera`-Tests

**Aufgenommen:** 2026-11-14 · **Dringlichkeit:** Niedrig · **Quelle:** STATUS-Eintrag
„Schreibstatistik … 2.2.1“ (Nebenbefund)

- Mit angeschlossener Kamera scheitern unter `ctest -j8` zwei `HikCamera`-Tests, weil sie die
  Kamera gleichzeitig öffnen. Einzeln und über `uv run all_tests` laufen sie.
- Abhilfe: die CTest-Property `RESOURCE_LOCK` für die `[hardware]`-Tests.

### `fork()` in der Anwendung ist nicht abgesichert

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Niedrig · **Quelle:**
FableEval.md §4, Befund 7

- Kindprozesse aus `fork()` erben die Socket-Enden. Der Kamera-Prozess bemerkt das Ende der
  Anwendung dann erst, wenn auch die Kinder beendet sind.
- `fork()` ist bei `multiprocessing` unter Linux bis Python 3.13 der Standard; ab 3.14 ist es
  `forkserver`.
- Empfehlung: ein Hinweis in der Doku und ein Fork-Handler, der die Sockets im Kind schließt.

### Randfälle von `separate_process=False`

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Niedrig · **Quelle:**
FableEval.md §4, Befund 8

- `get_last_image()` hält den GIL, solange ein paralleles `stop()` läuft.
- **Entfallen 2026-12-14:** `HikCamera` ohne eigene Sperre gegen gleichzeitige Aufrufe. HikRobot läuft
  nur noch im Kamera-Prozess, und der arbeitet Befehle nacheinander ab. Der Modus gilt nur noch für
  Simulated und V4L2.
- Empfehlung: den Modus als Debughilfe bezeichnen.
- Der X11-Teil des Befunds ist ein eigener Punkt unter Mittel.

### Veraltete Doku-Stellen und fehlende Hinweise für Anwender

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Niedrig · **Quelle:**
FableEval.md §5, am 2026-11-27 nachgeprüft, STATUS.md am
2026-12-14 berichtigt

- **Noch veraltet:**
  - `README.md:29`: aarch64 „not yet run on hardware“.
  - `Docs/Tooling.md` §6: den Mehrprozess-Betrieb als Zukunft.
- **Fehlende Hinweise für Anwender:** das Verhalten aus Befund 1, `fork()` (Befund 7) und ein
  Beispiel mit mehreren Kameras.

### ARM-Checkliste: Reste

**Aufgenommen:** 2026-11-13 · **Dringlichkeit:** Niedrig · **Quelle:** bisher STATUS §11.2
Punkt 6, Eintrag „ARM-Checkliste: Abschnitt …“ (2026-11-12)

- **Nicht ausgeführt** ([Docs/ARM_Checkliste.md](Docs/ARM_Checkliste.md)):
  - §10, der zweite Befehl (Export der Aufnahmen aus §9).
  - §12 (bis 2026-11-29 §11): Systemdaten und Ergebnistabelle; die Tabelle ist leer.
- **Nicht festgehalten:** ob das offizielle 27-W-Netzteil `max_current` 5000 zeigt und ob §6 unter
  Last und §9 damit wiederholt wurden. Ausgehandelt waren 900 mA.
- Der neue Punkt §7.1 (NEON) steht unter Mittel.

### Sichtprüfungen von Hand

**Aufgenommen:** 2026-10-29 · **Dringlichkeit:** Niedrig · **Quelle:** STATUS-Einträge
„Flush-Marke … Poisson-Rauschen“ (2026-10-27) und „OME-TIFF-Export“ (2026-10-29)

- Das Debug-Fenster ansehen (`uv run main`): Ist das Rauschen sichtbar?
- Die Laufzeit des Display-Tests auf dem Pi 5 bei 1920×1200.
- Eine Export-Datei in Fiji öffnen (Bio-Formats, „Display OME-XML metadata“).

### VS Code „Debug C++“ erreicht den Kamera-Code nicht

**Aufgenommen:** 2026-10-27 · **Dringlichkeit:** Niedrig · **Quelle:** STATUS-Eintrag „Jede
Kamera in einem eigenen Prozess“, `Todos.md` („Threading“)

- Der Debugger erreicht nur noch die Anwendungsseite. Den Kamera-Code erreicht man mit
  `gdb -p <process_id>`, bei Simulated und V4L2 auch mit `separate_process=False` (README „Debugging“).
- Ideen: gdb mit `detach-on-fork off`, oder ein Schalter für `python -m uc2_cam_py`.

### Hardware-Prüfungen, die noch nicht belegt sind

**Aufgenommen:** 2026-10-18 · **Dringlichkeit:** Niedrig · **Quelle:** bisher STATUS §13,
Einträge „HikRobot-SDK im Projekt“ (2026-10-25) und „Jede Kamera in einem eigenen Prozess“
(2026-10-27)

- **Belegt:**
  - `uv run all_tests` mit den Hardware-Tests an der MV-CA023-10UM (x86, USB3, SDK 4.9,
    Kamera-Prozess) am 2026-11-13 und 2026-11-14.
  - Dasselbe am 2026-12-15 mit `uc2_cam_worker_mvs` (MVS 5.1.1, SDK 4.9.0.3), dazu Abziehen im Betrieb,
    Verlustwarnung (`nFrameNum`) und `list_cameras()` während einer Aufnahme.
  - Auf dem Pi 5 laut ARM-Checkliste §9.
- **Offen:**
  - Eine GigE-Kamera.
  - Mehrere Kameras: Reihenfolge in `list_cameras()` (je Anschlussart) = `index`.
  - An weiteren Modellen: Binning-Enum-Wert = Faktor und die Umstellung gepackter Pixelformate.

### Geräte-Zeitstempel und `lost_packets` fehlen

**Aufgenommen:** 2026-10-18 · **Dringlichkeit:** Niedrig · **Quelle:** bisher STATUS §13,
Schnittstellen-Doku §11

- Der Zeitstempel der Kamera (Belichtungsbeginn) wird nicht erfasst; `time_before_ns` ist die
  Ankunft am Host. Ein V4L2-Treiber liefert ihn ebenfalls (monoton, Belichtungsbeginn); er bräuchte
  ein Feld im Frame-Header (Dateiformat). Am 2026-12-02 bewusst nicht in `time_before_ns` gelegt:
  §7.3 der Schnittstelle und die Kopierzeit von `CharacterizePerformance.py` hängen daran.
- `lost_packets` ist nicht mehr nach außen sichtbar.
- **ToupTek (2026-12-15):** `ToupcamFrameInfoV3` liefert je Bild Sequenznummer und Zeitstempel (µs), je nach Modell auch
  Belichtung, Gain und Black Level. Das gehört in dasselbe neue Feld im Frame-Header (Layout-Version 3).

### Temperatur je Bild im Frame-Header

**Aufgenommen:** 2026-12-04 · **Dringlichkeit:** Niedrig · **Quelle:** STATUS-Eintrag
„Sensortemperatur und Kühlung (TEC) …“

- Die Temperatur steht nur einmal je Session im Kommentar (`temperature_c`,
  `temperature_setpoint_c` beim Start), nicht je Bild.
- Je Bild bräuchte es ein Feld im Frame-Header, also eine Änderung am Dateiformat. Das ließe sich
  mit „Geräte-Zeitstempel“ (oben) bündeln.
- Außerdem wäre eine Abfrage je Bild teuer, über GenICam bzw. die IPC. Sinnvoll wäre höchstens
  eine Abtastung in festen Abständen.

### C++-Logs ohne Kamerabezug bei mehreren Kameras im selben Prozess

**Aufgenommen:** 2026-10-18 · **Dringlichkeit:** Niedrig · **Quelle:** bisher STATUS §13,
Schnittstellen-Doku §11

- Mit `separate_process=False` haben C++-Meldungen keinen Kamerabezug. Bei mehreren Kameras gehen
  sie an den Logger der zuletzt erzeugten Kamera.
- In Kamera-Prozessen erreicht jede Kamera ihren eigenen Logger.

### `hikrobot.MODELS` ist leer

**Aufgenommen:** 2026-10-18 · **Dringlichkeit:** Niedrig · **Quelle:** bisher STATUS §13,
`Todos.md` („Add Pixel sizes“)

- Ohne Eintrag in [hikrobot.py:14](python/uc2_cam_py/hikrobot.py#L14) ist `pixel_pitch_um` für
  HikRobot-Kameras `None`.
- Abhilfe: Werte aus dem Datenblatt eintragen, zuerst für die MV-CA023-10UM.

### PyCapsule-Hook für `UC2_SinkOps`

**Aufgenommen:** 2026-09-17 · **Dringlichkeit:** Niedrig · **Quelle:** bisher STATUS §11.2
Punkt 2

- `UC2_SinkOps` ([UC2_RingBuff.h:291](core/include/UC2_RingBuff.h#L291)) ist dafür vorbereitet;
  `destroy` ist die Stelle für den Capsule-Destruktor.
- Eine Implementierung gibt es noch nicht.

### Lizenz: `LICENSE` fehlt, Weitergabe der HikRobot-, Daheng- und ToupTek-Bibliotheken ungeklärt

**Aufgenommen:** 2026-09-03 · **Dringlichkeit:** Niedrig · **Quelle:** Review 2026-09-03 (bisher
STATUS §11.3, P4), FableEval.md §5, `Todos.md`

- `pyproject.toml` nennt MIT, eine `LICENSE`-Datei fehlt. Soll es MIT bleiben?
- Vor dem Veröffentlichen von Wheels klären, ob HikRobot die Weitergabe der Bibliotheken in
  `uc2_cam_py/_mvs` erlaubt, und Daheng die der Bibliotheken in `uc2_cam_py/_daheng`.
- **ToupTek (2026-12-15):** `libtoupcam.so` kommt wie die anderen nach `uc2_cam_py/_touptek` (Entscheidung des Nutzers).
  Das SDK enthält keine Lizenzdatei, die Weitergabe ist also ebenso zu klären.

### Keine CI

**Aufgenommen:** 2026-09-03 · **Dringlichkeit:** Niedrig · **Quelle:** Review 2026-09-03 (bisher
STATUS §11.3, P4), FableEval §7 Empfehlung 4

- Es gibt kein `.github/`. Alle Tests laufen nur lokal (Stand 2026-12-15: 244 C++- und 795 Python-Tests).
