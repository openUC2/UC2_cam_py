<!-- Stand 2026-12-14: Freigegeben am 2026-12-14, umgesetzt am selben Tag. Ergebnis, Messwerte und Abweichungen
     in STATUS, oberster Eintrag. Überholt ist hier vor allem die Bildrate: 79 fps bei 400 MB/s sind NICHT lückenlos,
     78,8 fps bei 395 MB/s schon.
     Der vorige Inhalt dieser Datei (Plan „MVS-SDK nur noch im Kamera-Prozess“, umgesetzt) steht in git
     unter Commit c8be8ec. -->

# Plan: Daheng-Kameras (Galaxy-SDK) einbinden, mit 4-Kanal-Polarisation

## Kontext

`UC2_cam_py` kennt bisher HikRobot, V4L2 (Webcam) und Simulated. Jetzt kommt Daheng dazu. Ein Python-Programm soll
die Kamera über dieselbe Schnittstelle bedienen (`create_camera`, `list_cameras`, dieselben Eigenschaften), und sie
soll in `uv run main` erscheinen. Angeschlossen ist die polarisationsauflösende MER2-502-79U3M POL.

**Antwort auf die Prüffrage: Ja, das HIK-Konzept passt.** Die Kamera läuft in einem eigenen Prozess, das SDK liefert
Bilder auf seinem eigenen Thread, der C++-Kern schreibt sie in den Ringpuffer, Python liest ohne Kopie. Auch vier
Kanäle passen hinein. Alles Folgende ist an der Kamera gemessen (x86), soweit nicht anders vermerkt.

| Frage | Ergebnis |
|---|---|
| SDK ohne Installation nutzbar? | Ja. 4 Dateien genügen (ca. 11 MB), `Galaxy_camera.run` wird nicht gebraucht. |
| x86 und ARM | Beide SDKs haben alle benötigten Funktionen. Die Header unterscheiden sich aber (x86 2.6, ARM 2.4), deshalb ein SDK-Baum je Architektur. 32-Bit-x86 geht nicht; das unterstützt das Projekt auch für HIK nicht. |
| Vier Kanäle ohne Zusatzkopie? | Ja. Der Sensor liefert ein Mosaik aus 2×2 Pixeln. Das Sortieren in vier Kanäle **ersetzt** das eine `memcpy` in den Ring: 0,56 statt 0,45 ms je Bild (8 Bit). Python liest wie bisher ohne Kopie. |
| Bildrate | 59,8 fps ab Werk, weil die Kamera ihre Datenrate auf 300 MB/s begrenzt. Mit 400 MB/s 79 fps ohne Lücken. |
| Eigenschaften | Belichtung, Gain, Bildrate, ROI, Binning einstellbar, Temperatur lesbar. Keine Kühlung. |
| Binning | **Mischt die vier Winkel** (mittelt direkte Nachbarn, gemessen). Im 4-Kanal-Modus also nicht sinnvoll. |
| Robustheit | Suchen stört eine laufende Aufnahme nicht (298 Bilder, 0 Lücken). Nach `kill -9` lässt sich die Kamera sofort wieder öffnen. |

**Noch offen: welcher Kanal welcher Winkel ist.** Ich gehe von 90°/45° in der oberen und 135°/0° in der unteren
Zeile aus. Das steht in einer Anleitung von Allied Vision, Datenblatt und SDK von Daheng sagen dazu nichts. Die
Testbilder waren fast schwarz, geprüft ist es also nicht (siehe „Was ich von dir brauche“).

**Vom Nutzer entschieden:** Standard sind 4 Kanäle, Form `(1024, 1224, 4)` in der Reihenfolge 0°/45°/90°/135°. Mit
`polarization="mosaic"` gibt es das Rohbild `(2048, 2448, 1)`. Die udev-Regel ist angelegt.

## Lösung in einem Bild

```
Anwendung: _hik ─→ hikcam_core (ohne SDK)
   ├─ uc2_cam_worker         ─→ hikcam_core                      Simulated, V4L2
   ├─ uc2_cam_worker_mvs     ─→ hikcam_mvs    ─→ MVS-SDK         HikRobot
   └─ uc2_cam_worker_daheng  ─→ hikcam_daheng ─→ Galaxy-SDK      Daheng   (neu)
```

Keine Daheng-Datei bindet eine HIK-Datei ein und umgekehrt. Gemeinsam sind nur `CameraBase`, Ringpuffer und
`CamWorker`.

## Verhalten für den Anwender

```python
cam = create_camera(vendor="Daheng")                           # 4 Kanäle
cam = create_camera(vendor="Daheng", polarization="mosaic")    # Rohbild, 1 Kanal
```

- **Optionen:** `polarization="channels"|"mosaic"` (nur bei POL-Modellen, sonst `ValueError`),
  `pixel_format="Mono8"|"Mono10"`, `link_throughput_mb_per_s=35…400`. Ohne Angabe bleiben Format und Datenrate, wie
  die Kamera sie hat. 79 fps gibt es also mit `link_throughput_mb_per_s=400`.
- **4-Kanal-Modus:** `pixel_format` heißt `"PolarMono8"`/`"PolarMono10"`. `can_set_binning` ist `False`; beim Öffnen
  werden Binning und Dezimierung auf 1 und die Spiegelungen ausgeschaltet. Im Mosaik-Modus ist Binning erlaubt.
- **ROI** bleibt in Sensorpixeln. Das Raster der Kamera (x 8, y 2) trifft immer ganze 2×2-Blöcke.
- **Neu an `Camera`:** `polarization_angles_deg` → `(0, 45, 90, 135)` oder `None`.
- **Anzeige:** `to_rgba()` und das Live-Fenster zeigen das Mittel der vier Kanäle. `channels=k` zeigt einen,
  `channels=(r, g, b)` drei.
- **`frame_rate_per_sec`** liest die tatsächlich erreichte Rate. Die Obergrenze in `range_…` ist die erreichbare Rate,
  nicht der unbrauchbare Wert 10000 der Kamera.
- **`separate_process=False`** ist wie bei HikRobot ein `ValueError`.
- **SDK fehlt:** kein ERROR beim Import (sonst bekäme ihn jeder reine HIK-Nutzer), nur INFO. `create_camera` nennt den
  Grund und den Weg. Fehlt die udev-Regel, warnt die Suche und nennt sie.

**SDK-Pfad genau wie bei HIK:**

| | HikRobot | Daheng |
|---|---|---|
| Pfad | `MVS_ROOT` | `DAHENG_ROOT` (Ordner mit `inc/` und `lib/x86_64` bzw. `lib/armv8`) |
| Schalter | `HIK_MVS=AUTO\|ON\|OFF` | `HIK_DAHENG=AUTO\|ON\|OFF` |
| Standard | `External/hik/MVS` | `External/daheng/Galaxy/<x86_64\|aarch64>` |
| Füllen | `uv run fetch_mvs` | `uv run fetch_daheng` |
| Kopie im Paket | `_mvs/` | `_daheng/` |
| Anzeige | `uc2_cam_worker_mvs --sdk-path` | `uc2_cam_worker_daheng --sdk-path` |

## Umsetzung

### 1. SDK holen und finden
- `tools/devtasks/src/uc2_devtasks/daheng.py` (`fetch_daheng`): Vorlage `mvs.py`. Liest `Galaxy_camera.run` aus dem ZIP,
  entpackt das `tar.gz` hinter `__ARCHIVE_FOLLOWS__` mit dem Filter `data`, übernimmt nur `inc/`, `License/` und die
  Laufzeitdateien und schreibt `External/daheng/Galaxy/VERSION`. Führt nichts aus dem Paket aus.
- `core/cmake/DahengSdk.cmake` (suchen) und `DahengProbe.cmake` (Probe-Übersetzung, Vorlage `MvsProbe.cmake`). Der
  HIK-Block in `core/CMakeLists.txt` bleibt unverändert.
- `CMakeLists.txt`: `HAVE_DAHENG`/`DAHENG_MISSING_REASON`, Installation von Programm und `_daheng/`, RPATH als DT_RPATH
  (sonst findet das SDK seine eigenen Bibliotheken nicht). `pyproject.toml`: cache-key auf die neue `VERSION`.
- `.gitignore`: Ausnahme für `External/daheng/README.md`.

### 2. Vier Kanäle im Kern, ohne SDK
- `core/include|src/PolarMosaic.*`: sortiert 2×2-Blöcke in vier Kanäle, für 8 und 16 Bit, mit dem Winkelmuster an
  genau einer Stelle. Reines C++, läuft auf x86 und ARM; der Kern ist schon gemessen und pixelgenau geprüft.
- `CameraBase`: Pixelformate `PolarMono8/10/12` (eigene Codes) in `pixelLayout()` → 4 Kanäle. `deliverFrame()` bekommt
  eine Variante, die statt `memcpy` eine Kopierfunktion aufruft. HIK, V4L2 und Simulated nutzen weiter `memcpy`.
- `SimCamera`: Format `"PolarMono8"` mit bekanntem Polarisationswinkel. Damit laufen alle 4-Kanal-Tests ohne Kamera.
- `ImageConvert`: Graubild als Mittel aller Kanäle.

### 3. Daheng-Kamera
- `core/include|src/GxDevice.*` (dünne Hülle um das SDK), `GxError.*` (Fehlertexte), `DahengCamera.*` (`CameraBase`),
  `core/worker/uc2_cam_worker_daheng.cpp` (Vorlage `uc2_cam_worker_mvs.cpp`).
- Bilder über `GXRegisterCaptureCallback` (gibt es in beiden SDK-Versionen) → `deliverFrame()`. Unvollständige Bilder →
  `countRejected()`, Sprünge der Bildnummer → vorhandenes `FrameGapLog`.
- Offline-Callback → `reportDeviceLost()` unter der Sperre, die auch `doStopStream()` nimmt.
- `ExposureAuto`/`GainAuto` über den Namen setzen: Die Zahlenwerte bedeuten bei Daheng etwas anderes als bei HIK.
- Nach einer Binning-Änderung die gewünschte ROI neu setzen (sonst bleibt die Breite bei 2432 statt 2448).

### 4. Python
- `python/uc2_cam_py/daheng.py`: `DahengCamera`, Vendor `"Daheng"`, Vorlage `hikrobot.py`. Modelltabelle mit dem
  Pixelabstand 3,45 µm aus dem Datenblatt. Durch `@register_vendor` erscheint die Kamera in `list_cameras()` und
  `uv run main`.
- `_process.py`: ein Eintrag in `SDK_WORKERS`. `_sdk_env.py`: `daheng_environment()` (schaltet die Meldungen von
  log4cplus ab).
- **Zu klären:** Das SDK hat beim Testen eine `.cache`-Datei (40 KB) neben seine Bibliothek geschrieben. Ich prüfe, ob
  sie sich nach `~/.cache/uc2_cam_py` umleiten lässt und ob es mit schreibgeschütztem Paketordner läuft.
- `data.py`, `camera.py`, `exporter.py` (Pixelgröße ×2 im 4-Kanal-Modus), `_preview.py`, `__init__.py`, `_hik.pyi`.
- Das IPC-Protokoll bleibt voraussichtlich bei 6.

### 5. Tests und Dokumentation
- C++: `test_polar_mosaic.cpp`, `test_worker_daheng.cpp`, Hardwaretest für die Kamera.
- Python: `test_daheng.py`, dazu Daheng in den Tests, die Hersteller aufzählen (`conftest.py`, `test_properties.py`,
  `test_api_surface.py`, `test_init.py`, `test_devtasks.py`).
- README (Voraussetzungen, udev-Regel, FAQ zum SDK-Pfad), `External/daheng/README.md`, `Docs/UC2_cam_py_interface.md`,
  `Docs/ARM_Checkliste.md`, CHANGELOG `[Unreleased]`, `openPoints.md`, neuer Eintrag oben in `STATUS.md`,
  `currentPlan.md`.

## Prüfung

1. `uv run all_tests`, ohne neue Warnungen, in drei Varianten: mit beiden SDKs, nur MVS, ohne SDK.
2. An der Kamera `uv run pytest -m hardware`: alle Eigenschaften, 4 Kanäle gegen Mosaik (gleiche Pixel), ROI,
   Aufnahme auf Platte und TIFF-Export, 10 Minuten Dauerlauf mit 79 fps und Lückenzähler.
3. `uv run main`: Die Daheng-Kamera erscheint und zeigt ein Live-Bild.
4. `DAHENG_ROOT` auf eine andere Kopie, auf einen falschen Pfad und zurück auf den Standard.
5. Getrennte SDKs: Kein Prozess lädt Bibliotheken des anderen Herstellers, die Anwendung lädt keine.
6. ARM: übersetzen, C++-Tests und SDK-Start in einem arm64-Container (Docker ist vorhanden, lädt ein Debian-Image).
   Bildaufnahme auf dem Raspberry Pi kann ich hier nicht prüfen; sie kommt in die ARM-Checkliste.

## Was ich von dir brauche

- **Winkel prüfen (ca. 5 Minuten):** Objektivdeckel ab und auf eine weiße Fläche eines LCD-Monitors richten, dann die
  Kamera um 45° und 90° drehen. Ich werte aus, welcher Kanal hell und welcher dunkel wird.
- **USB-Kabel einmal ziehen**, während eine Aufnahme läuft. Das prüft die Meldung „Kamera verloren“.
- Committen. Die Befehle bekommst du von mir.

Beides kann am Ende kommen. Bis dahin steht die Winkelreihenfolge in der Doku als „nicht geprüft“.

## Nicht enthalten

- Trigger (bei allen Herstellern noch ein Platzhalter), Auswertung wie Polarisationsgrad und -winkel.
- Daheng über GigE wird mitgebaut, ist ohne Kamera aber ungeprüft.
- Die Version bleibt 3.0.0, wie am 2026-12-14 entschieden.
