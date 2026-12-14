<!-- Stand 2026-12-14: Freigegeben, umgesetzt und committet (`3a98920`) 2026-12-14. Ergebnis: STATUS, oberster Eintrag.
     Der vorige Inhalt dieser Datei (Plan „Full-Policy aus Python“, umgesetzt) steht in git unter
     Commit 5394ceb. -->

# Plan: MVS-SDK nur noch im Kamera-Prozess

## Kontext

Das MVS-SDK wird heute auch im Hauptprozess geladen: `_hik` linkt `libMvCameraControl.so` fest, und
`import uc2_cam_py` initialisiert es. Folgen (am 2026-12-14 geprüft):

- Ein Absturz des SDK beim Import oder bei der Suche trifft die Anwendung.
- Das FFmpeg des SDK landet in der Anwendung und kann auf OpenCV, PyAV oder Qt treffen.
- Fehlt die Bibliothek zur Laufzeit, scheitert der ganze Import, auch für V4L2 und Simulated.
- **Auch `uc2_cam_worker` linkt das SDK fest.** Selbst der Prozess einer simulierten Kamera lädt es.
  Nur den Hauptprozess zu bereinigen reicht also nicht: Fehlt die Bibliothek, startet auch der
  Prozess der Webcam nicht.

**Ziel:** Nur der Prozess einer HikRobot-Kamera lädt das MVS-SDK. Daheng passt danach ins selbe Muster.

**Entscheidungen des Nutzers (2026-12-14):**
1. HikRobot läuft nur noch im eigenen Prozess; `separate_process=False` ist dort ein Fehler.
   Simulated und V4L2 können weiter beides.
2. `run_connection_test()` entfällt, ebenso `HikStandAlone` und `CaptureApp`. Ersatz: `uv run main`.
3. Von `list_cameras()` und `list_devices()` bleibt nur `list_cameras()`.
4. **Die Version bleibt 3.0.0.** Hochgezogen wird sie erst, wenn die anderen Kameras dabei sind.

**`list_cameras()` / `list_devices()` heute:** `list_cameras()` sucht über alle Hersteller und liefert,
was `create_camera()` braucht. `list_devices()` ist der ältere Weg nur für HikRobot. Zusätzlich liefert
sie nur `user_name` und `ip`; beide kommen in `CameraInfo`.

## Lösung in einem Bild

```
Anwendung: _hik ─→ hikcam_core (ohne SDK)
   ├─ startet uc2_cam_worker      ─→ hikcam_core                  Simulated, V4L2
   └─ startet uc2_cam_worker_mvs  ─→ hikcam_mvs ─→ MVS-SDK        HikRobot: öffnen und suchen
      (später uc2_cam_worker_daheng ─→ hikcam_daheng ─→ Galaxy-SDK)
```

Ein Worker-Programm je SDK statt `dlopen`: Der Linker macht die Arbeit, zwei SDKs treffen nie in einem
Prozess zusammen, und ein fehlendes SDK betrifft nur seinen Hersteller.

## Schritte

### 0. Plan ablegen
Diesen Plan nach `.claude/currentPlan.md` kopieren und in STATUS.md als nächsten Schritt eintragen (vor
Daheng). So übersteht er ein `/clear`.

### 1. CaptureApp und HikStandAlone entfernen
- Löschen: `core/{include/CaptureApp.h,src/CaptureApp.cpp,tests/test_captureoptions.cpp}`,
  `Examples/HikStandalone.cpp`, dazu die Einträge in `Examples/CMakeLists.txt`, `core/CMakeLists.txt`,
  `core/tests/CMakeLists.txt` und `core/cmake/MvsProbe.cmake`.
- `MvsCamera`: Was nur CaptureApp brauchte, entfällt: `displayFrame`, `saveFrame`, `SaveFormat`,
  `preloadRenderLib()`.
- `run_connection_test` aus Bindings, `_hik.pyi` und `__init__.py` entfernen.
- `hik::listDevices()` fällt mit weg. `test_sdk_smoke.cpp` und `test_capture_hw.cpp` nehmen
  `MvsCamera::enumerateDevices()`.

### 2. Bibliothek teilen: `hikcam_core` und `hikcam_mvs`
- [core/CMakeLists.txt](../core/CMakeLists.txt): neue statische Bibliothek `hikcam_mvs` (`MvsCamera`,
  `MvsError`, `HikCamera`). Include-Pfad, SDK-Bibliothek und `--disable-new-dtags` wandern von
  `hikcam_core` dorthin.
- `HIK_HAVE_MVS` ist kein öffentliches Define des Core mehr; `_hik` bekommt es privat für `HAVE_MVS`.
- `_hik` und `uc2_cam_worker` brauchen keinen RPATH zum SDK mehr.

### 3. Ein Worker je SDK
- [CamWorker.h](../core/include/CamWorker.h): Struktur `WorkerVendor` (Name, `open`, `list`, `shutdown` als
  Funktionszeiger) und `cameraWorkerMain(argc, argv, const WorkerVendor* sdk = nullptr)`. Die Prüfungen
  aus dem heutigen `main()` ziehen dorthin um.
- [CamWorker.cpp](../core/src/CamWorker.cpp): alle `#if HIK_HAVE_MVS` entfallen. Mit `sdk` bedient der
  Prozess nur diesen Hersteller, ohne `sdk` Simulated und V4L2.
- Neu `core/worker/uc2_cam_worker_mvs.cpp`: der `WorkerVendor` für HikRobot. Dazu `--sdk-path` als Ersatz
  für `_hik.sdk_path()`; damit lässt sich ohne Kamera prüfen, welches SDK geladen wird.
- [CMakeLists.txt](../CMakeLists.txt): `uc2_cam_worker_mvs` nach `uc2_cam_py/` installieren, mit
  `INSTALL_RPATH $ORIGIN/_mvs/lib/<arch>`.

### 4. Suche über den Worker (IPC-Protokoll 6)
- [CamIpc.h](../core/include/CamIpc.h): `Op::ListDevices` ans Ende. Antwort: Anzahl, je Gerät die fünf Felder
  von `DeviceSummary`.
- [RemoteCamera](../core/include/RemoteCamera.h): statisch `listDevices(workerPath, vendor, environment)`.
  Start, Hello und Versionsprüfung wandern aus dem Konstruktor in einen privaten, an den delegiert wird.
  - **Achtung:** Danach läuft bei einer Ausnahme der Destruktor. Der Fehlerpfad beim Öffnen darf nicht
    doppelt schließen und nicht in die 30-s-Frist laufen.
- `spawn()` bekommt zusätzliche Umgebungsvariablen nur für das Kind.
- Ein Worker mit anderem Protokoll wird sofort abgewiesen, mit einer Meldung, die „reinstall uc2_cam_py“
  nennt. Heute verwirft `receiveLoop()` sein Hello nur als fehlerhaft, und der Konstruktor wartet 30 s,
  bevor er „did not start“ meldet.
- Exit-Code 127 erklärt die Fehlermeldung: „eine gemeinsame Bibliothek fehlt“.

### 5. Python
- [_process.py](../python/uc2_cam_py/_process.py): `worker_path(vendor)` wählt das Programm; neu
  `list_devices(vendor)`.
- [_sdk_env.py](../python/uc2_cam_py/_sdk_env.py): setzt nichts mehr in `os.environ`, sondern liefert die
  Variablen für den MVS-Worker. Die Umgebung der Anwendung bleibt unberührt.
- [hikrobot.py](../python/uc2_cam_py/hikrobot.py): `_discover()` über den Worker. `separate_process=False` →
  `ValueError` mit Hinweis auf `gdb -p`, auch wenn der Wert aus `defaults` kommt.
- [camera.py](../python/uc2_cam_py/camera.py): `CameraInfo` bekommt `user_name: str = ""` und `ip: str = ""`.
- [__init__.py](../python/uc2_cam_py/__init__.py): keine Initialisierung beim Import. Es entfallen
  `list_devices`, `run_connection_test`, `initialize`, `finalize`, `DeviceInfo`; in `_hik` zusätzlich
  `HikCamera` und `sdk_path`.
- Die Meldung ohne SDK („nur die simulierte Kamera“) gleich berichtigen; V4L2 geht auch.

### 6. Tests
- **C++:** eigenes Programm `hikcam_mvs_tests` für alles mit SDK (`test_mvserror`, `test_roi_align`,
  `test_sdk_smoke`, `test_capture_hw`, der PFNC-Vergleich aus `test_camera_helpers`), dazu
  `test_worker_mvs.cpp`: Suche liefert eine Liste, ungültiger Anschluss → `invalid_argument`.
  `hikcam_core_tests` läuft ohne SDK.
- **Python, neu:**
  - Nach Import, `list_cameras()` und einer simulierten Kamera steht keine MVS-Bibliothek in
    `/proc/self/maps`, auch nicht beim Prozess der simulierten Kamera.
  - Paketkopie ohne `_mvs`: Import geht, Simulated geht, `list_cameras()` warnt nur.
  - Der Import ändert `os.environ` nicht.
  - `uc2_cam_worker_mvs --sdk-path` zeigt ins Paket, auch mit `LD_LIBRARY_PATH=/opt/MVS/lib/64`.
  - HikRobot mit `separate_process=False` → `ValueError`.
- **Anpassen:** `conftest.py` (`hik_camera_connected`), `test_hik.py`, `test_init.py`,
  `test_api_surface.py`, `test_worker.cpp`.

### 7. Doku
- `VERSION` bleibt unverändert. CHANGELOG unter `[Unreleased]`, mit Tabelle alt → neu.
- In STATUS.md festhalten: Das nächste Release wird nach der README-Regel ein MAJOR-Schritt (4.0.0), weil
  öffentliche Funktionen entfallen. Es kommt zusammen mit den neuen Kameras.
- Ein alter Worker und das neue Paket melden damit beide 3.0.0. Unterscheiden kann sie nur die
  Protokollnummer (Schritt 4). Ein Test prüft das mit `fake_worker.cpp`.
- `Docs/UC2_cam_py_interface.md` (§2 `index`, §7.9, §8, §9), README (Aufbau, Diagramm, Abschnitt
  „C++ standalone“, Debugging), Kommentar in `.vscode/launch.json` und `pyproject.toml`.
- `Todos.md`: SDK-Punkt abhaken; den Abschnitt „Framegrabber und captureApp“ entfernen, der Code ist weg.
- `openPoints.md`:
  - Erledigt: „MVS-SDK im Hauptprozess“, „`CaptureApp`: `getchar()`-Thread“.
  - Anpassen: Daheng (neues Muster, neue Vorlage), „Debug C++“, „Randfälle von `separate_process=False`“,
    „Hardware-Prüfungen“, „Veraltete Doku-Stellen“.
- STATUS.md: neuer Eintrag oben, §1 Schichtung, §3 Fallstricke (Umgebung des MVS-Installers), §4.

## Bewusst nicht in diesem Plan
- Daheng selbst (eigener Plan danach).
- Suche für V4L2 und Simulated im Worker: Beide haben kein SDK.
- Umbenennen des Namensraums `hik` und weitere ungenutzte Getter in `MvsCamera`.

## Kosten und Risiken
- **Suche:** HikRobot-Suche heute 101 ms im Hauptprozess. Im Worker rechne ich mit rund 130 ms (so lange
  dauert heute der vergebliche Versuch, im Worker eine HikRobot-Kamera zu öffnen).
- **Hängt die Suche,** endet sie nach 30 s mit einer Warnung. Heute blockiert sie unbegrenzt.
- **Keine HikRobot-Kamera zur Hand:** Öffnen, Aufnahme und Suche bei bereits geöffneter Kamera bleiben
  ungeprüft, bis eine angeschlossen ist. Das muss vor dem nächsten Release nachgeholt sein.

## Verifikation
1. `uv sync`, dann `readelf -d` auf `_hik*.so` und `uc2_cam_worker`: kein `libMvCameraControl`; nur
   `uc2_cam_worker_mvs` hat sie.
2. `uv run all_tests` und `uv run py_versions`.
3. Beide Konfigurationswege: `build/core` und `build/core-nomvs` (`-DHIK_MVS=OFF`).
4. `ctest --preset asan`, `ctest --preset tsan -R "worker|shm|ring|camera"`.
5. `uvx ruff check python tests tools Examples`; keine Compiler-Warnungen.
6. `uv run main`: Webcam und simulierte Kamera öffnen.
7. Wheel bauen: beide Worker enthalten und ausführbar.
8. **Mit HikRobot-Kamera (Nutzer):** `uv run py_tests -m hardware`, `uv run main`, `list_cameras()` während
   die Kamera aufnimmt.
