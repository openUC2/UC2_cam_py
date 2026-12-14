
# Todos and next steps
- Currently MIT Licensed -> should that stay?
- ~~Logging~~ (erledigt 2026-10-18: C++-Meldungen gehen über eine Queue an Python `logging`, siehe STATUS §13)
    - ~~Set up package for proper logging (using python logging and feed log functions in c - parts -> done via import)~~
    - ~~replace log message~~
- Triggering
    - implement trigger option for the camera
- ~~Ring Buffering~~ (erledigt; seit 2026-10-18 mit der Kamera verbunden, siehe STATUS §13)
    - ~~Implement Ring buffer~~
- Connect everything to newswitch

- Review units of exposure time and gain
    - Gain in dB, Exp time in us?

- Test for different plattforms (ARM, IOS)
    - ARM (aarch64): das SDK (MVS 5.1.1) wird von `uv run fetch_mvs` nach `External/hik/MVS/lib/aarch64`
      eingespielt und von CMake auf ARM ausgewählt, ist aber noch nirgends gebaut oder getestet.
      Auf dem Raspberry Pi: `uv run fetch_mvs && uv run all_tests`, dann `uv run py_tests -m hardware`.

- Windows-Unterstützung: Paket `External/hik/MVS_Win_STD_5.1.1_261015.zip` liegt bereit, wird aber noch
  nicht genutzt (`fetch_mvs`, CMake-Suche, DT_RPATH/`dladdr`, `/proc/self/maps`-Test und `ImageWindow`
  sind Linux-spezifisch).

- SDK 4.9 (MVS 5.1.1) an der HikRobot-Kamera prüfen (bisher nur ohne Kamera getestet):
  `uv run py_tests -m hardware`, `uv run c_tests`, `uv run main`. Dabei mit `LD_DEBUG=libs` prüfen, dass auch
  die beim Öffnen einer Kamera nachgeladenen SDK-Teile aus `uc2_cam_py/_mvs` kommen.

- Lizenz: vor dem Veröffentlichen von Wheels (enthalten die HikRobot-Bibliotheken in `uc2_cam_py/_mvs`)
  klären, ob HikRobot die Weitergabe erlaubt.

- Threading
    - ~~currently "waitForFrame" blocks the caling thread~~ (erledigt: Aufnahme läuft im C++-Thread, Python liest aus dem Ring Buffer)
    - ~~Jede Kamera in einem eigenen Prozess~~ (erledigt 2026-10-27: `uc2_cam_worker`, `create_camera(separate_process=True)`, STATUS-Eintrag)
    - CPU-Affinität je Kamera-Prozess: `create_camera(..., cpu_affinity=None | "auto" | [Kerne])`,
      `"auto"` verteilt die Kamera-Prozesse reihum auf die Kerne (vor dem Laden des SDK setzen, dann
      erben alle SDK-Threads sie). **Erst nach einer Messung auf dem Pi 5** - ohne Bindung verteilt
      der Kernel die Prozesse bereits selbst. Ersetzt den alten Punkt "Pin reading thread to core".
    - ~~SDK nur noch im Kamera-Prozess laden~~ (erledigt 2026-12-14: `uc2_cam_worker_mvs`, auch für die
      Suche; STATUS-Eintrag)
    - VS Code "Debug C++": erreicht nur noch die Anwendungsseite; den Kamera-Code nur mit
      `gdb -p <process_id>` (Simulated und V4L2 auch mit `separate_process=False`). Evtl. gdb mit `detach-on-fork off`
      konfigurieren oder `python -m uc2_cam_py` einen Schalter geben.

- Add Pixel sizes for hik Cam (if not given automatically)
An der Kamera prüfen: pytest -m hardware und UC2_DISPLAY_SECONDS=30 pytest -m "display and hardware". Das konnte ich hier nicht testen:
HikRobot-Knotennamen und Einheiten,
Binning-Werte (ich nehme an, der Enum-Wert ist der Binning-Faktor),
die Sensorgröße,
die Umstellung gepackter Pixelformate,
die Auswahl per Seriennummer.
