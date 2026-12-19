# Checkliste: erster Lauf auf Linux ARM (Raspberry Pi 5)

`uc2_cam_py` ist für aarch64 vorbereitet, aber bisher nur auf x86 gebaut und getestet worden.
Diese Checkliste führt durch den ersten Lauf auf einem Raspberry Pi 5 mit **Raspberry Pi OS
64-Bit** (Bookworm oder Trixie). Auf anderen aarch64-Linux-Systemen gilt sie sinngemäß, die
Paketnamen können abweichen.

Der wichtigste Punkt ist [§6 Speicherordnung](#6-speicherordnung-kern-der-prüfung). x86 ordnet
Speicherzugriffe streng, aarch64 nicht. Ab Version 2.1.1 sichern Fences den Seqlock des Ring
Buffers dagegen ab ([RingBuff_REF.md §1](RingBuff_REF.md#1-designvertrag)). Ob das auf echter
ARM-Hardware hält, kann nur ein Lauf dort zeigen.

Jeder Punkt hat einen **Befehl**, das **erwartete** Ergebnis und was bei einer Abweichung **sonst**
zu tun ist. Am Ende steht die [Ergebnistabelle](#13-ergebnis) zum Ausfüllen und Zurückmelden.

**Zeitbedarf:** etwa eine Stunde, das meiste davon Kompilieren. Die Hardware-Schritte in §9
brauchen eine HikRobot-Kamera, die in §9.1 eine Daheng-Kamera, die in §9.2 eine ToupTek-Kamera und die
in §12 eine USB-Webcam; ohne Kamera fallen sie weg.

---

## 1. System

```bash
uname -m                        # aarch64
dpkg --print-architecture       # arm64
getconf PAGESIZE                # 16384 oder 4096
gcc --version | head -1         # ≥ 12
cmake --version | head -1       # ≥ 3.25
vcgencmd pmic_read_adc EXT5V_V  # Eingangsspannung, ≈ 5,0–5,1 V
od -An -tu4 --endian=big /proc/device-tree/chosen/power/max_current   # 5000
```

- **Erwartet:** `aarch64` und `arm64`.
- **Netzteil:**
  - `max_current` ist der Strom in mA, den die Firmware dem Netzteil zutraut. Erwartet ist
    `5000`, das liefert das offizielle 27-W-Netzteil (5,1 V / 5 A).
  - `3000` heißt 3 A: Für Bauen und Testen ohne Last reicht das meist.
  - `900` heißt: Das Netzteil kann keine höhere Leistung aushandeln (kein USB Power Delivery, oder
    ein Kabel von USB-A auf USB-C). Damit schaltet der Pi unter Volllast ab. Er ist dann nicht mehr
    erreichbar, und die LED leuchtet dauerhaft rot. So geschehen beim ersten Lauf in §6 mit
    `stress-ng`.
  - Unter 5000 dürfen die USB-Anschlüsse zusammen nur 600 mA abgeben. Das betrifft §9.
  - **Sonst:** Vor §6 mit Last und vor §9 das offizielle Netzteil anschließen und die Werte erneut
    prüfen.
- **Seitengröße:**
  - Der Standard-Kernel des Pi 5 (`kernel_2712.img`) nutzt 16-KB-Seiten, `kernel8.img` 4-KB-Seiten.
  - Bauen und Testen funktionieren mit beiden, außer TSan und valgrind: Sie brauchen 4 KB (§8,
    [Tooling.md §7](Tooling.md#7-raspberry-pi-5)).
  - **Mit Galaxy-SDK (Daheng) braucht es 4 KB**, schon für `uv run c_tests` (§5) und für die Kamera
    selbst (§9.1).
  - Den Wert für die Ergebnistabelle notieren.
- **Sonst:** `armhf` bei `dpkg` heißt 32-Bit-Userland, auch wenn der Kernel 64-Bit ist. Das wird
  nicht unterstützt: Raspberry Pi OS **64-Bit** installieren.

## 2. Pakete und uv

**Kurzweg:** `tools/install_pycam.sh` erledigt §2 bis §4, die udev-Regeln, den USB-Speicher und die
Python-Tests (§7) in einem Lauf (`--help` nennt die Optionen). Das Repository muss dafür schon da sein
(§3, erste Zeilen). Die Schritte von Hand:

```bash
sudo apt update
sudo apt install build-essential cmake ninja-build git libx11-dev python3-dev libgomp1
curl -LsSf https://astral.sh/uv/install.sh | sh     # danach eine neue Shell öffnen
uv --version
```

- **Python:** Das Paket läuft mit 3.12 bis 3.15, entwickelt wird mit 3.13 (`.python-version`).
  Trixie bringt 3.13 schon mit; unter Bookworm (3.11) lädt `uv` die Version in §4 selbst.
- **`python3-dev`:** Unter Trixie baut `uv sync` (§4) die Erweiterung gegen das System-Python
  `/usr/bin/python3.13`. Dessen Header liefert Debian im Paket `python3-dev`. Ohne sie bricht
  `uv sync` beim Konfigurieren ab mit `Could NOT find Python (missing: Development.Module)` und
  `Cannot find the directory "/usr/include/python3.13"`. Unter Bookworm schadet das Paket nicht.
  - **Sonst**, wenn der Fehler schon aufgetreten ist: `sudo apt install python3-dev`, dann
    `rm -rf build/cp313-cp313-linux_aarch64` und `uv sync` erneut.
- **`libgomp1`:** Das Galaxy-SDK für Daheng-Kameras braucht es. Mit `build-essential` ist es schon da.
- **Optional, für §6 und §8:** `sudo apt install stress-ng valgrind`.

## 3. Quellcode und Kamera-SDKs

```bash
git clone git@github.com:openUC2/UC2_cam_py.git
cd UC2_cam_py
git checkout main               # oder der zu prüfende Commit
uv run fetch_drivers            # lädt alle drei SDKs von openUC2 und entpackt sie
ls External/hik/MVS/lib/aarch64/libMvCameraControl.so* External/daheng/Galaxy/aarch64/lib/armv8 \
   External/touptek/Toupcam/linux/arm64/glibc
```

**Woher die Pakete kommen:** aus Releases von openUC2, aufgeführt in
[`External/drivers.toml`](../External/drivers.toml) mit Adresse und SHA-256. Eine andere Version vom
Hersteller kommt von Hand nach `External/<Hersteller>/`, danach `uv run fetch_mvs`, `fetch_daheng` oder
`fetch_touptek`; genommen wird die neueste. Die älteren Pakete im Release `imswitch-master` (MVS 3.0.1,
Galaxy 1.5 für `armhf`) passen nicht: Ihnen fehlen Funktionen, die der Code braucht. Ein nach `/opt/MVS`
installiertes MVS 3.0.1 stört nicht.

Jedes der drei SDKs ist optional: `uv run fetch_drivers hik` holt nur das von HikRobot.

- **Erwartet:**
  - `fetch_mvs` meldet `MVS-…_aarch64_….deb -> External/hik/MVS (aarch64)`.
  - Danach gibt es `External/hik/MVS/lib/aarch64/`.
  - `fetch_daheng` meldet `Galaxy.Linux.ARM.SDK_2.4.2507.zip -> External/daheng/Galaxy/aarch64`. Danach liegen
    in `lib/armv8/` vier Dateien: `libgxiapi.so`, `liblog4cplus_gx.so`, `GxU3VTL.cti`, `GxGVTL.cti`.
  - `fetch_touptek` meldet `Toupcam SDK 60.32226.20260808 (x86_64, aarch64)`. Danach liegt in
    `linux/arm64/glibc/` die Datei `libtoupcam.so`.
- **Hinweis zur Seitengröße:**
  - **MVS:** Die aarch64-Bibliotheken des SDK 5.1.1 sind auf 64 KiB ausgerichtet. Sie laden damit
    auch mit 16-KB-Seiten; am PC ist das mit `readelf -lW` für alle 27 Bibliotheken geprüft.
  - **Galaxy:** `liblog4cplus_gx.so` passt nur zu 4-KB-Seiten (§9.1). Das Python-Paket (§4) baut
    trotzdem, `uv run c_tests` nicht (§5).
  - **Toupcam:** `libtoupcam.so` passt auch zu 16-KB-Seiten; am PC aus der Datei geprüft.
- **Sonst:**
  - Meldet `fetch_mvs`, es gebe kein Paket: Der Dateiname muss unverändert
    `MVS-<Version>_Linux_aarch64_<Datum>.zip` oder `MVS-<Version>_aarch64_<Datum>.deb` lauten ([External/hik/README.md](../External/hik/README.md)).
  - **Ohne SDK** weitermachen geht auch: Dann gibt es nur die simulierte Kamera und USB-Webcams, und §9 entfällt.
    Alles andere ist trotzdem aussagekräftig.

## 4. Python-Paket

```bash
uv sync
uv run python -c "import uc2_cam_py as u; print(u.__version__, u._hik.HAVE_MVS, u._hik.HAVE_DAHENG, u._hik.HAVE_TOUPTEK, u.vendors())"
```

- **Erwartet mit allen drei SDKs:** `4.0.0 True True True ['Daheng', 'HikRobot', 'Simulated', 'ToupTek', 'V4L2']`
  und keine ERROR-Zeile.
- **Ohne MVS:** `HAVE_MVS` ist `False`, `'HikRobot'` fehlt in der Liste, und eine ERROR-Zeile nennt
  den Grund.
- **Ohne Galaxy:** `HAVE_DAHENG` ist `False` und `'Daheng'` fehlt. Eine ERROR-Zeile gibt es dafür
  nicht. Ebenso ohne Toupcam-SDK mit `HAVE_TOUPTEK` und `'ToupTek'`.
- **Sonst:**
  - Kompilierfehler: die Ausgabe von `uv sync -v` sichern.
  - `HAVE_MVS`, `HAVE_DAHENG` oder `HAVE_TOUPTEK` ist `False`, obwohl das SDK da ist:
    `uv run python -c "import uc2_cam_py as u; print(u._hik.MVS_MISSING_REASON, u._hik.DAHENG_MISSING_REASON, u._hik.TOUPTEK_MISSING_REASON)"`
    nennt den Grund.

## 5. C++-Build und Tests (Debug)

```bash
getconf PAGESIZE                # mit Galaxy-SDK (Daheng): muss 4096 sein, siehe unten
uv run c_tests
```

**Mit Galaxy-SDK braucht `c_tests` auf dem Pi 5 den 4-KB-Kernel.**
- Mit dem Standardkernel (16-KB-Seiten) bricht schon der Build ab:

  ```
  FAILED: core/tests/hikcam_daheng_tests …
  …/hikcam_daheng_tests: error while loading shared libraries: liblog4cplus_gx.so: ELF load command address/offset not page-aligned
  CMake Error at …/CatchAddTests.cmake:70 (message): Error running test executable
  ```

- **Grund:** CMake startet das Testprogramm nach dem Linken einmal, um die Testliste zu erstellen, und
  Dahengs `liblog4cplus_gx.so` passt nur zu 4-KB-Seiten (§9.1). Der Code und das kopierte SDK-Paket sind
  in Ordnung.
- **Abhilfe:** auf den 4-KB-Kernel wechseln und `c_tests` noch einmal starten. Am Pi 5 bestätigt
  (2026-12-16).

  ```bash
  ls /boot/firmware/kernel8.img                     # muss vorhanden sein
  tail -5 /boot/firmware/config.txt                 # der letzte Abschnitt sollte [all] sein
  echo 'kernel=kernel8.img' | sudo tee -a /boot/firmware/config.txt
  sudo reboot
  ```

  ```bash
  getconf PAGESIZE                                  # 4096
  uv run c_tests
  ```

  Ist der letzte Abschnitt nicht `[all]`, die Zeile von Hand unter `[all]` eintragen. Zurück zum
  Standardkernel: §8.
- **Ohne Kernelwechsel**, dann ohne Daheng: `cmake --preset debug -DHIK_DAHENG=OFF`, danach
  `uv run c_tests`. CMake merkt sich den Schalter; zurück geht es mit
  `cmake --preset debug -DHIK_DAHENG=AUTO`.

**Ergebnis:**

- **Erwartet:**
  - Beim Konfigurieren meldet CMake `Using MVS library: …/External/hik/MVS/lib/aarch64/libMvCameraControl.so`
    und `Using Galaxy SDK 2.4… : …/External/daheng/Galaxy/aarch64`, dazu
    `Using Toupcam SDK 60.32549.20260908 (bundled): …/External/touptek/Toupcam`.
  - Am Ende steht `100% tests passed`. Die Hardware-Tests stehen ohne Kamera auf „Skipped“.
- **Lock-freie Atomics:** Die `static_assert`s auf lock-freie 32- und 64-Bit-Atomics in
  `UC2_RingBuff.cpp` greifen schon beim Kompilieren. Läuft der Build durch, sind sie erfüllt.
- **Neu konfiguriert:** Meldet `c_tests` `build/debug was configured with …, which no longer
  exists - configuring it afresh`, stammt der Ordner aus einer früheren `.venv`, etwa von vor dem
  Wechsel auf Python 3.13. `c_tests` konfiguriert ihn dann selbst von vorn, das ist kein Fehler.
  Die anderen Build-Ordner (`build/profile`, `build/asan`, `build/tsan`) brauchen in dem Fall
  `cmake --preset <name> --fresh` von Hand.
- **Sonst:** die komplette Ausgabe sichern. `c_tests` zeigt fehlgeschlagene Tests bereits mit ihrer
  Ausgabe (`--output-on-failure`).

## 6. Speicherordnung (Kern der Prüfung)

Geprüft wird, was der Ring Buffer verspricht: Ein Leser, der nach dem Lesen `stillValid()` mit
`true` beantwortet bekommt, hat nie eine Mischung aus zwei Bildern gesehen. Dazu laufen drei Tests
im optimierten Build:
- „a frame that still validates is never torn“
- „readSlot and readLatest are safe from several threads at once“
- „a frame from another process that still validates is never torn“

```bash
cmake --preset profile && cmake --build --preset profile
ctest --preset profile -R "never torn|readSlot and readLatest" --repeat until-fail:200 --output-on-failure
```

- **Erwartet:** keine Fehlermeldung. Am PC dauern 200 Runden etwa 1,5 Minuten, auf dem Pi
  entsprechend länger.
- **Mit Last (optional):** Unter Last werden die Threads öfter unterbrochen und wandern zwischen
  den Kernen. Das erhöht die Chance, dass eine Umordnung sichtbar wird.

  ```bash
  stress-ng --cpu 4 --timeout 15m &
  ctest --preset profile -R "never torn|readSlot and readLatest" --repeat until-fail:200 --output-on-failure
  ```

- **Sonst:** Ein `FAILED` bei `corrupt.load() == 0` bzw. `corrupt == 0` ist genau der Fehler, um
  den es hier geht. Bitte die Ausgabe und `git rev-parse --short HEAD` zurückmelden.

- **Falls hier der RPI einfriert**, also keine neuen Zeilen mehr kommen und nur noch Stromlos-Machen
  hilft:
  - **Vorbeugen:**
    - Ein Netzteil mit 5 V / 5 A (das offizielle 27-W-Netzteil) und eine aktive Kühlung
      verwenden. Unter `stress-ng` laufen alle vier Kerne auf Volllast.
    - Ctrl+C beendet `stress-ng` nicht. Es läuft im Hintergrund weiter, bis seine 15 Minuten um
      sind, und jeder neue Start legt vier weitere Lastprozesse dazu. Nach dem Lauf und vor jedem
      neuen Versuch deshalb `pkill stress-ng` ausführen.
    - An den `ctest`-Aufruf `--timeout 120` anhängen. Die Presets setzen kein Timeout. Ohne diese
      Option liefert ein hängender Test bis zu 25 Minuten lang keine Zeile und sieht dann aus wie
      ein eingefrorener Pi.
  - **Dass es gerade #105 trifft, sagt wenig.** Der Test braucht über 95 % der Laufzeit der drei
    Tests, ein Einfrieren fällt also fast immer zufällig in ihn.
  - **Eingrenzen:**
    1. Die Logs des abgestürzten Laufs ansehen, direkt nach dem nächsten Hochfahren:
       ```bash
       journalctl -b -1 -k --no-pager | grep -iE 'voltage|thermal|throttl|oom|panic|bug|watchdog' | tail -20
       journalctl -b -1 --no-pager | tail -30
       ```
       `Undervoltage detected!` heißt: Das Netzteil reicht nicht. Liefert `-b -1` nichts,
       speichert das System seine Logs nicht über einen Neustart hinweg.
    2. Beim nächsten Hänger vom PC aus prüfen, ob der Pi noch erreichbar ist: `ping <pi-adresse>`
       und `ssh <user>@<pi-adresse>`. Ist er erreichbar, hängt nur der Test. Dann bitte diese
       Ausgaben zurückmelden (`gdb` gegebenenfalls mit `sudo apt install gdb` installieren):
       ```bash
       ps -eo pid,stat,pcpu,etime,args | grep -E 'hikcam|stress' | grep -v grep
       vcgencmd measure_temp; vcgencmd get_throttled
       sudo gdb -p <PID von hikcam_core_tests> -batch -ex 'thread apply all bt' 2>&1 | tail -60
       ```
    3. Die Tests ohne Last laufen lassen, also den ersten `ctest`-Befehl dieses Abschnitts.
    4. Die Last ohne Tests laufen lassen und in einer zweiten Shell mitlesen:
       ```bash
       stress-ng --cpu 4 --timeout 15m &
       watch -n 2 'vcgencmd measure_temp; vcgencmd get_throttled'
       ```
       `get_throttled` sollte `0x0` zeigen. Die einzelnen Bits bedeuten:
       - `0x1`: Unterspannung jetzt; `0x10000`: Unterspannung seit dem Start
       - `0x4`: Takt wird gerade gedrosselt
       - `0x8`: Temperaturgrenze erreicht
  - **Auswertung:**
    - Friert Schritt 4 allein ein, oder melden Schritt 1 bzw. 4 Unterspannung oder Drosselung,
      liegt es an Netzteil oder Kühlung, nicht am Paket.
    - Läuft Schritt 3 durch und friert der Pi nur mit Last ein, gilt dasselbe.
    - Ist der Pi erreichbar und hängt nur der Test, ist es ein Fehler im Paket. Dann bitte die
      Ausgaben aus Schritt 2 zurückmelden.
    - Friert auch Schritt 3 ein und ist der Pi nicht mehr erreichbar, liegt es möglicherweise am
      Kernel. Dann bitte die Logs aus Schritt 1 zurückmelden und den 4-KB-Kernel probieren
      (siehe §8).

**Gegenprobe (optional):** Derselbe Lauf auf dem Stand vor dem Fix, `v2.1.0`, in einem eigenen
Worktree:

```bash
git worktree add ../uc2_v2.1.0 v2.1.0
cd ../uc2_v2.1.0
cmake --preset profile -DHIK_MVS=OFF && cmake --build --preset profile
ctest --preset profile -R "never torn|readSlot and readLatest" --repeat until-fail:500
cd - && git worktree remove --force ../uc2_v2.1.0
```

Wie das Ergebnis zu lesen ist:
- **Schlägt `v2.1.0` fehl und 2.1.1 nicht**, finden die Tests den Fehler, und der Fix wirkt.
- **Bleibt auch `v2.1.0` grün**, sagt das nichts aus: Die Umordnung ist selten und lässt sich
  nicht erzwingen.

## 7. Python-Tests ohne Kamera

```bash
uv run py_tests -m "not hardware"
```

- **Erwartet:** alle bestanden, einige übersprungen. Die `display`-Tests werden ohne Bildschirm
  übersprungen.
- **Was das mit abdeckt:** Die Kamera läuft standardmäßig in einem eigenen Prozess
  (`uc2_cam_worker`). Die Tests prüfen also auch memfd, Versiegelung und den Socket zwischen den
  Prozessen auf ARM.
- **Sonst:** die Ausgabe der fehlgeschlagenen Tests sichern.

### 7.1 NEON-Pfad von `ImgData.to_rgba`

`to_rgba()` rechnet auf aarch64 mit NEON-Intrinsics (`core/src/ImageConvert_neon.cpp`). Auf x86
ist diese Datei nur übersetzt worden, nie gelaufen. Hier läuft sie zum ersten Mal. Das ist die
schnelle Prüfung; ausführlich, mit dem Kamerabild und weiteren Formaten, misst [§11](#11-leistung-messen-characterizeperformancepy).

```bash
uv run python -c "from uc2_cam_py import _hik; print(_hik.convert_kernels())"
./build/debug/core/tests/hikcam_core_tests "[convert]"
uv run pytest tests/test_to_rgba.py -q
uv run python - <<'EOF'
import time, numpy as np
from uc2_cam_py import _hik
src = np.random.default_rng(0).integers(0, 65536, (1200, 1920, 1), dtype=np.uint16)
for k in ("auto", "scalar"):
    for w, h in ((1920, 1200), (960, 600)):
        _hik.to_rgba(src, "channels", (0, 0, 0), w, h, 0.0, 65535.0, False, k)
        t = time.perf_counter()
        for _ in range(50):   # each result is dropped at once, so its memory is reused
            _hik.to_rgba(src, "channels", (0, 0, 0), w, h, 0.0, 65535.0, False, k)
        print(k, w, f"{(time.perf_counter() - t) / 50 * 1e3:.2f} ms")
EOF
```

- **Erwartet:**
  - Die erste Zeile gibt `neon` aus.
  - `[convert]` besteht vollständig, und die beiden `[convert][simd]`-Fälle melden **kein**
    „SKIPPED“. Sie vergleichen jeden NEON-Kernel Bit für Bit mit dem skalaren.
  - Die Zeiten von `auto` liegen deutlich unter denen von `scalar`. Auf x86 (Ryzen 9 5900HX) waren
    es 0,77 ms gegen 2,18 ms in voller Größe und 0,52 ms gegen 0,87 ms bei halber Breite.
- **Sonst:** Eine Abweichung NEON gegen skalar nennt der Test mit Länge, Versatz und Kernel. Diese
  Ausgabe sichern.

## 8. Sanitizer

**ASan** läuft mit dem Standard-Kernel:

```bash
cmake --preset asan && cmake --build --preset asan -j2 && ctest --preset asan
```

**TSan braucht auf dem Pi 5 den 4-KB-Kernel.**
- Mit dem Standard-Kernel scheitert schon `cmake --build --preset tsan`, und zwar beim Schritt
  `Linking CXX executable core/tests/hikcam_core_tests`:

  ```
  FATAL: ThreadSanitizer: unsupported VMA range
  FATAL: Found 47 - Supported 39, 42 and 48
  CMake Error at …/CatchAddTests.cmake:70 (message): Error running test executable
  ```

- Warum das so ist:
  - Der Standard-Kernel (`kernel_2712.img`, 16-KB-Seiten) nutzt einen virtuellen Adressraum von
    47 Bit. Die TSan-Laufzeit von GCC 14 kennt auf aarch64 nur 39, 42 und 48 Bit, deshalb bricht
    jedes TSan-Programm sofort ab.
  - Schon der Build scheitert, weil CMake das frisch gelinkte Testprogramm einmal startet, um die
    Testliste zu erstellen (`catch_discover_tests`).
  - Das liegt am Kernel, nicht am Code.

Ablauf mit dem 4-KB-Kernel (`kernel8.img`, 39 Bit):

```bash
tail -5 /boot/firmware/config.txt                 # der letzte Abschnitt sollte [all] sein
echo 'kernel=kernel8.img' | sudo tee -a /boot/firmware/config.txt
sudo reboot
```

```bash
getconf PAGESIZE                                  # 4096
cmake --preset tsan && cmake --build --preset tsan -j2 && ctest --preset tsan
```

**valgrind** braucht ebenfalls 4-KB-Seiten. Am besten läuft es gleich hier mit, siehe
[Tooling.md §2 und §7](Tooling.md).

**Zurück zum Standard-Kernel:** die Zeile `kernel=kernel8.img` wieder aus
`/boot/firmware/config.txt` entfernen und neu starten. Den Standard-Kernel nutzen die Anwender,
deshalb gehören die übrigen Schritte der Checkliste auf ihn.

`-j2` lässt nur zwei Compiler gleichzeitig laufen. Sanitizer-Builds brauchen viel Arbeitsspeicher,
und ein Build auf allen vier Kernen belastet den Pi wie `stress-ng`. Mit einem schwachen Netzteil
kann er dabei abschalten (§1).

- **Erwartet:** `100% tests passed` in beiden Läufen. Die vier Hardware-Tests stehen auf
  „Skipped“.
- **Ab 2.1.2 behoben:** „stopStreaming finishes although the producer keeps writing“ scheiterte
  bis 2.1.1 unter TSan in etwa einem Viertel der Läufe, am PC wie am Pi. Das war kein
  Timing-Problem des Tests, sondern ein echter Fehler im Wait-Modus: Meldete sich ein Consumer
  an, während der Producer schrieb, konnte der Producer bis `waitTimeoutMs` stehen bleiben
  (CHANGELOG 2.1.2). Tritt der Fehler mit 2.1.2 noch auf, bitte melden, mit der Ausgabe von:

  ```bash
  ctest --preset tsan -R "stopStreaming finishes" --output-on-failure
  ```

- **Sonst:**
  - Bricht ASan mit dem Standard-Kernel beim Start ab, etwa mit „unexpected memory mapping“,
    liegt das ebenfalls am Speicherlayout des Kernels. Dann ASan wie TSan mit `kernel8.img`
    laufen lassen und das in der Ergebnistabelle vermerken.
  - Meldet der Linker `undefined reference` auf praktisch alle Catch2-Funktionen
    (`Catch::AssertionHandler…`, `Catch::StringRef…`), ist der Build-Baum beschädigt. Das kommt
    typischerweise von einem harten Ausfall des Pi, nachdem er Dateien geschrieben hatte (§1,
    Netzteil). `--clean-first` reicht dann nicht. Den Baum ganz löschen und neu bauen; CMake lädt
    Catch2 dabei erneut herunter, es braucht also Netz:

    ```bash
    rm -rf build/tsan                             # bzw. build/asan
    cmake --preset tsan && cmake --build --preset tsan -j2
    ```

## 9. Mit HikRobot-Kamera

**Stromversorgung zuerst:** Eine USB3-Kamera braucht das 5-A-Netzteil, `max_current` muss in §1
also `5000` zeigen. Erkennt der Pi ein schwächeres Netzteil, dürfen alle USB-Anschlüsse zusammen
nur 600 mA abgeben. Die Kamera bekommt dann zu wenig Strom: Sie bricht ab, verliert Bilder oder
wird gar nicht erkannt. Die Grenze mit `usb_max_current_enable=1` aufzuheben hilft dabei nicht,
denn das Netzteil liefert den Strom trotzdem nicht. Eine GigE-Kamera mit eigener Versorgung (PoE
oder Netzteil) betrifft das nicht.

Mit root: HikRobots Skripte für USB3-Kameras. Für GigE-Kameras sind es
`set_rp_filter.sh` und `set_socket_buffer_size.sh`. Die Skripte vor dem Ausführen lesen.

```bash
sudo External/hik/MVS/scripts/set_usb_priority.sh
sudo External/hik/MVS/scripts/set_usbfs_memory_size.sh
```

- **`set_usb_priority.sh`** legt die udev-Regel `/etc/udev/rules.d/80-drivers-SDK-2bdf.rules` an.
  Mit ihr darf ein normaler Benutzer die Kamera öffnen. Sie bleibt erhalten, also einmal je Rechner.
- **`set_usbfs_memory_size.sh`** setzt den usbfs-Speicher auf 2000 MB, aber nur bis zum nächsten
  Neustart (Standard 16 MB). Mit 16 MB wird die Kamera zwar gefunden, verliert aber bei voller
  Bildrate Bilder. Meldet das Skript „Unsupported distribution.“ oder `unexpected operator`, ist
  das harmlos, der Wert wird trotzdem gesetzt. Dauerhaft wird er über die Kernel-Kommandozeile,
  danach neu starten:

  ```bash
  grep -q usbfs_memory_mb /boot/firmware/cmdline.txt ||
    sudo sed -i '1 s/$/ usbcore.usbfs_memory_mb=2000/' /boot/firmware/cmdline.txt
  ```

Danach die Kamera neu einstecken und prüfen:

```bash
lsusb -d 2bdf: | awk '{print "/dev/bus/usb/"$2"/"substr($4,1,3)}' | xargs ls -l   # crw-rw-rw-
cat /sys/module/usbcore/parameters/usbfs_memory_mb                                # 2000
```

Dann die Tests sowie die Live-Ansicht starten:

```bash
uv run pytest -m hardware       # die Python-Tests mit echter Kamera
uv run c_tests                  # jetzt laufen auch die vier Hardware-Tests
uv run main                     # Kamera wählen, Live-Bild; Enter beendet
```

**Aufnahme bei voller Auflösung**, auf eine SSD/NVMe. Eine SD-Karte ist für Rohdaten zu langsam.

```bash
uv run python - <<'EOF'
import logging, time, uc2_cam_py
logging.basicConfig(level=logging.INFO)
with uc2_cam_py.create_camera(store_image_data=True, image_file_path="/mnt/ssd/uc2") as cam:
    cam.start(); time.sleep(10); cam.stop()
EOF
```

- **Erwartet:**
  - Die Hardware-Tests sind bestanden.
  - Die Live-Ansicht läuft flüssig.
  - Die Log-Zeile `Recording to disk stopped: … (N images saved, 0 dropped)` erscheint.
- **Sonst:**
  - **`uv run main` zeigt die Kamera nicht**, obwohl sie Strom hat:
    - `lsusb -d 2bdf:` zeigt nichts: Netzteil (`max_current` in §1) und Kabel prüfen, beim
      Neueinstecken `sudo dmesg -w` mitlaufen lassen (`over-current`, `device descriptor read
      error`).
    - `lsusb -t` zeigt an der Kamera 480M statt 5000M: Sie steckt an einem USB2-Port (schwarz)
      oder das Kabel kann kein USB3.
    - `lsusb` zeigt sie, aber das Gerät gehört `root:root` mit `crw-rw-r--` (Prüfbefehl oben):
      Die udev-Regel fehlt. `set_usb_priority.sh` ausführen und die Kamera neu einstecken.
  - WARNING `HikCamera: the camera dropped N frame(s) …` heißt, der Datenträger kommt nicht mit.
    Seit `full_policy="wait"` Standard ist, wartet die Kamera auf den Writer und verwirft die Bilder
    selbst; `dropped` in der Log-Zeile bleibt dabei 0. Bildrate, Auflösung und Datenträger notieren.
  - Bricht die Kamera ab oder fehlen Bilder in der Live-Ansicht: Prüfen, ob die USB-Skripte oben
    gelaufen sind, und `lost_packets` im Log ansehen (README, „What's the info in
    lost_packets?“).
- **Vorschaufenster:** `uv run pytest -m display` am Desktop des Pi. Unter Wayland läuft das
  Fenster über XWayland.

### 9.1 Mit Daheng-Kamera

**Zuerst der 4-KB-Kernel.** Auf dem Pi 5 mit Standardkernel (16-KB-Seiten) findet das Paket keine
Daheng-Kamera:

- `liblog4cplus_gx.so` aus dem ARM-Paket 2.4 hat zwei Segmente, deren Lage in der Datei nur zu
  4-KB-Seiten passt (`readelf -lW`: Offset 0x547000 zu Adresse 0x8c000, Offset 0x557000 zu 0x9c000).
  Der Lader lehnt sie ab: `ELF load command address/offset not page-aligned`.
- Am Pi 5 bestätigt: `uv run c_tests` bricht mit dem Standardkernel mit genau dieser Meldung ab und läuft
  mit dem 4-KB-Kernel (§5).
- **Optional, noch mit dem Standardkernel:** Was `list_cameras()` dort meldet, ist noch nicht ausprobiert.
  Bitte die Meldung notieren:

  ```bash
  getconf PAGESIZE                                                         # 16384
  uv run python -c "import uc2_cam_py; print(uc2_cam_py.list_cameras())"   # WARNING mit dem Grund
  ```

- Danach `kernel=kernel8.img` eintragen und neu starten, wie in §5 beschrieben. HikRobot, Webcam und
  Simulated laufen mit beiden Kerneln.

**udev-Regel und USB-Speicher**, je Rechner einmal (README, „Daheng cameras are not found“). Der
USB-Speicher ist derselbe Wert wie in §9; steht er dort schon in `cmdline.txt`, entfällt die letzte
Zeile.

```bash
echo 'SUBSYSTEM=="usb", ATTRS{idVendor}=="2ba2", MODE="0666"' | sudo tee /etc/udev/rules.d/99-daheng-usb.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
echo 1000 | sudo tee /sys/module/usbcore/parameters/usbfs_memory_mb      # bis zum nächsten Neustart
```

Daheng liefert für den Speicher ein eigenes Skript (`set_usbfs_memory_size.sh`). Es ändert die
GRUB-Konfiguration, und der Pi hat kein GRUB: hier also nicht verwenden. Die Kamera danach neu
einstecken, an einen blauen Anschluss.

```bash
uv run python -c "import uc2_cam_py; print(uc2_cam_py.list_cameras())"   # Daheng mit Seriennummer
uv run pytest -m hardware -k aheng
uv run c_tests -R "Daheng|Galaxy|gxError|raw mosaic"                     # 13 Tests
uv run main
```

`-R "Daheng"` allein trifft nur 9 der 13 Tests. Es fehlen vier ohne „Daheng“ im Namen, darunter der
Vergleich der vier Polarisationskanäle mit dem Rohbild („… raw mosaic“).

**Verlustfreie Datenrate.** Am PC schafft die MER2-502-79U3M POL 78,8 Bilder/s ohne Verlust (395 MB/s),
am Pi 5 weniger (unten). Je Grenze läuft die Kamera 30 s:

```bash
uv run python - <<'EOF'
import logging, time, uc2_cam_py
logging.basicConfig(level=logging.WARNING)
for limit in (100, 200, 300, 350, 395):
    with uc2_cam_py.create_camera(vendor="Daheng", store_image_data=False,
                                  link_throughput_mb_per_s=limit) as cam:
        cam.exposure_time_ms = 5
        cam.start()
        time.sleep(1)
        first, t = cam.get_last_image().sequence, time.monotonic()
        time.sleep(30)
        last = cam.get_last_image().sequence
        print(f"{limit} MB/s: {(last - first) / (time.monotonic() - t):.1f} Bilder/s")
        cam.stop()                  # nennt die verlorenen Bilder der ganzen Aufnahme (WARNING)
EOF
```

- **Erwartet:**
  - Die Kamera steht mit Seriennummer in der Liste, Tests und Live-Bild laufen.
  - Ohne Verlust am PC: 59,8 Bilder/s bei 300 MB/s und 78,8 bei 395.
  - **Am Pi 5 gemessen** (2026-12-18, MER2-502-79U3M POL, Mono8, vier Kanäle, `kernel8.img`, `max_current`
    900, siehe §1):

    | Grenze | 100 | 200 | 300 | 350 | 395 MB/s |
    |---|---|---|---|---|---|
    | Bilder/s | 19,9 | 39,9 | 59,8 | 69,8 | 77,6 |
    | Verlust | – | – | – | – | etwa 1,2 Bilder/s |

    Bis 350 MB/s also ohne Verlust. Ob bei 395 das Aufteilen in vier Kanäle oder der USB bremst, ist offen
    ([openPoints.md](../openPoints.md), „Daheng: noch nicht geprüft“).
- **Sonst:**
  - WARNING `the camera dropped N frame(s)`: Die Datenrate ist für den Pi zu hoch. Die höchste Grenze
    **ohne** diese Meldung notieren; mit ihr sollte die Kamera dort laufen.
  - Keine Kamera, aber `lsusb -d 2ba2:` zeigt sie: Die udev-Regel fehlt oder wirkt erst nach dem
    Neueinstecken.

**Abziehen.** Das ARM-SDK 2.4 meldet eine abgezogene Kamera nicht, am Pi 5 auch nach 3 Minuten nicht
(2026-12-18). Deshalb fragt `DahengCamera` seitdem selbst nach, wenn 1 s lang kein Bild kommt.

```bash
uv run main                  # 0 eingeben, etwa 10 s laufen lassen, abziehen, keine Taste drücken
echo "Exit-Code: $?"
pgrep -af uc2_cam_worker
journalctl -k --since "-5min" --no-pager | grep -iE 'usb|disconnect'   # wann abgezogen wurde
```

- **Erwartet:**
  - Etwa 2 s nach `USB disconnect` erscheint `ERROR … lost: the camera stopped answering …`, danach
    „The camera stopped delivering images - live view ended.“
  - Exit-Code 1, und `pgrep` gibt nichts aus.
  - Wieder eingesteckt, öffnet `uv run main` die Kamera ohne Neustart.
  - **Am Pi 5 so gesehen** (2026-12-18): ERROR etwa 1,5 s nach dem letzten Bild, danach `GXStreamOff took 4508 ms`.
- **Notieren:** ob `GXStreamOff took N ms` oder `releasing the camera took longer than 5000 ms` im Log steht.
  Über 5 s beendet sich der Kamera-Prozess beim Schließen mit dieser WARNING selbst. Das ist kein Fehler, aber bitte
  zurückmelden ([openPoints.md](../openPoints.md), „Daheng am Pi 5: `GXStreamOff` …“).
- **Sonst:** Kommt kein ERROR, und meldet der Start die WARNING `the camera does not answer a register read`,
  kann `DahengCamera` die Kamera nicht fragen. Dann die Ausgabe zurückmelden.

### 9.2 Mit ToupTek-Kamera

Der Teil für ToupTek ist noch an keiner Kamera gelaufen, auch nicht am PC. Die Prüfungen am Gerät
stehen in [openPoints.md](../openPoints.md), „ToupTek am Gerät prüfen“. **Am besten zuerst am PC, dann
hier.**

**Schon ohne Kamera** zeigt sich, ob das SDK mit dem Standardkernel (16-KB-Seiten) lädt:

```bash
W=$(uv run python -c "from uc2_cam_py import _process; print(_process.worker_path('ToupTek'))")
"$W" --sdk-path          # …/uc2_cam_py/_touptek
uv run pytest tests/test_touptek.py -m "not hardware"
```

**Mit Kamera**, je Rechner einmal die udev-Regel aus der README („USB cameras: udev rules“). Den
USB-Speicher wie in §9 einstellen; ein Bild der MTR3CMOS09000KMA hat in Mono14 18 MB.

```bash
lsusb -d 0547:                                  # die Kamera
uv run main                                     # ToupTek wählen, Live-Bild
uv run pytest -m hardware -k touptek
uv run python - <<'EOF'
import logging, time, uc2_cam_py
logging.basicConfig(level=logging.INFO)
for fmt in ("Mono14", "Mono8"):
    with uc2_cam_py.create_camera(vendor="ToupTek", pixel_format=fmt, store_image_data=False) as cam:
        cam.exposure_time_ms = 1.0
        cam.start(); time.sleep(30)
        print(fmt, cam.image_size, cam.frame_rate_per_sec, "Bilder/s"); cam.stop()
EOF
```

- **Erwartet:**
  - `--sdk-path` nennt das Verzeichnis im Paket, auch mit 16-KB-Seiten.
  - Die Tests mit Kamera sind bestanden, das Live-Bild läuft.
  - Bildrate und ein eventuelles `the camera dropped N frame(s)` im Log notieren.
- **Sonst:**
  - WARNING `… needs a udev rule …`: Die udev-Regel fehlt.
  - `lsusb -t` zeigt 480M statt 5000M: USB2-Port oder Kabel ohne USB3. `connection_type` ist dann `USB2`.

## 10. OME-TIFF-Export

```bash
uv run python Examples/export_recordings.py --demo
uv run python Examples/export_recordings.py /mnt/ssd/uc2        # die Aufnahmen aus §9, falls vorhanden
```

- **Erwartet:** je Aufnahme eine `.ome.tif`. Dazu gibt das Skript Form und dtype der Bilder, die
  Kamera und die ersten Frame-Header aus.

## 11. Leistung messen: `CharacterizePerformance.py`

**Voraussetzungen:**

- Das Paket ist installiert (§4).
- Die Kamera läuft wie in §9 (Netzteil, USB-Skripte).
- Die Befehle laufen im Projektordner.

**Was das Skript misst:**

- **Teil A, Speichern:** Schreiben je Bild, Auslesen je Bild, Bildabstand, `fsync` und Durchsatz.
- **Teil B, `to_rgba`:** SIMD gegen skalar, am Kamerabild in mehreren Breiten und an
  synthetischen Bildern 1920 × 1200 (Mono16, RGB8, BayerRG8).

Ein Lauf dauert etwa eine halbe Minute. Die Aufnahme ersetzt bei jedem Lauf `SampleData.uc2rb`
und `SampleData.json` im Zielordner.

```bash
uv run python Examples/CharacterizePerformance.py                                          # 100 Bilder nach ./Examples (SD-Karte)
uv run python Examples/CharacterizePerformance.py --output /mnt/ssd/uc2/SampleData.uc2rb   # dasselbe auf der SSD
uv run python Examples/CharacterizePerformance.py --output /mnt/ssd/uc2/SampleData.uc2rb --images 3000 --no-rgba
uv run python Examples/CharacterizePerformance.py --simulated                              # ohne Kamera
```

**Der dritte Befehl ist der lange Lauf.** 3000 Bilder Mono8 1920 × 1200 sind etwa 6,9 GB
(6,4 GiB), also mehr als der Page-Cache als „dirty“ zurückhält (Standard: 20 % des RAM). Ab dann
bestimmt die SSD das Tempo.

- Er braucht 7 GB freien Platz und dauert bei etwa 30 Bildern/s knapp 2 Minuten.
- Danach aufräumen: `rm /mnt/ssd/uc2/SampleData.uc2rb /mnt/ssd/uc2/SampleData.json`.

- **Erwartet, gemessen auf x86** (Ryzen 9 5900HX, NVMe, MV-CA023-10UM USB3 Mono8 1920 × 1200,
  20 ms Belichtung; Teil A vom 2026-11-14, Teil B vom 2026-11-29):

  | Teil A | Wert |
  |---|---|
  | write per image | 0,38 ms (0,31–0,62) |
  | readout per image | 0,27 ms |
  | frame interval | 30,5 ms = 32,8 Bilder/s |
  | close (fsync) | 116 ms |
  | dropped | 0 |

  | Teil B, `to_rgba` (Kopfzeile `kernel set: sse4.1`) | SIMD | skalar |
  |---|---|---|
  | Mono8 1920 × 1200, volle Größe (Format der MV-CA023-10UM; synthetisch, 2026-11-27) | 0,70 ms | 2,14 ms |
  | Mono16, volle Größe / halbe Breite | 0,70 / 0,51 ms | 2,15 / 0,87 ms |
  | RGB8, volle Größe / halbe Breite | 1,95 / 1,74 ms | 6,52 / 4,09 ms |
  | BayerRG8, volle Größe / halbe Breite | 2,57 / 2,33 ms | 6,95 / 4,52 ms |
  | memory copy of 9.2 MB | 0,42 ms | |

- **Erwartet auf dem Pi 5. Das ist eine Schätzung, noch nie gemessen;** Abweichungen um den Faktor
  2 sind kein Fehler.
  - **Kurzer Lauf (100 Bilder):**
    - Schreiben etwa 1–3 ms je Bild, auf SD-Karte und SSD ähnlich, denn beides landet zuerst im
      Page-Cache.
    - Auslesen etwa 0,5–1,5 ms.
    - `close (fsync)`: auf der SSD etwa 0,1–0,5 s; auf der SD-Karte einige Sekunden (etwa 220 MiB
      bei 20–80 MB/s).
    - `dropped` ist 0.
  - **Langer Lauf, SSD:** Sobald der Page-Cache voll ist, steigt `write per image` auf einige ms
    (Datenrate der SSD). Das bleibt unter dem Bildabstand von etwa 25–30 ms, `dropped` ist 0.
  - **SD-Karte als Ziel eines langen Laufs:** erwartet `dropped > 0`, denn eine SD-Karte schreibt
    langsamer, als die Kamera liefert (etwa 70–90 MiB/s). Das Skript nimmt dafür ausdrücklich
    `full_policy="overwrite"`. Das ist kein Fehler, sondern der Grund, warum §9 auf eine SSD
    aufnimmt. Am Pi beobachtet (2026-11-29, 3000 Bilder):
    - **Ablauf:** Die ersten paar hundert Bilder fängt der Page-Cache ab. Danach bremst der Kernel
      den Schreiber auf das Tempo der Karte, und der Ring (20 Slots, etwa 0,7 s) läuft über.
    - **Log:** Der erste verlorene Frame kommt sofort als `FileStreamSink: the writer is falling
      behind the camera - frame N …`. Danach folgt höchstens alle 5 s eine Zusammenfassung
      (`… more frames lost in the last 5.0 s (frames A-B), T of them torn …`).
    - **Zerrissene Datensätze:** Hat die Kamera den Slot während des Schreibens neu beschrieben,
      bleibt der Datensatz in der Datei und ist markiert (Bit `kFlagTorn` in `flags`, im
      OME-TIFF-Export `torn`). Die Dateizeile des Skripts zählt sie: `N images (T torn)`.
    - **`stop()` kann an seiner Frist scheitern:** Am Ende wartet `fsync()` auf den ganzen Rückstand
      im Page-Cache. Bei 8 GB RAM ist das gut 1 GB, bei 20–40 MB/s dauert das länger als die 30 s,
      die `stop()` wartet. Dann kommen `no answer to the stop within 30000 ms - process killed` und
      `Measurement failed: … has no write statistics`. Die Aufnahme schreibt der Kernel trotzdem zu
      Ende. Vor dem nächsten Lauf `sync` abwarten. Das ist ein offener Punkt
      ([openPoints.md](../openPoints.md), „Eine überschrittene Antwortfrist …“).
    - **Damit der lange Lauf auf der SD-Karte trotzdem durchläuft:** den Rückstand für die Dauer
      des Laufs begrenzen, dann bleibt das `fsync()` am Ende unter 30 s. Die Verluste beginnen
      dabei früher. Alternativ die Bildrate senken, z. B. `--frame-rate 10` (etwa 23 MB/s).

      ```bash
      sudo sysctl vm.dirty_background_bytes=67108864 vm.dirty_bytes=268435456   # 64 / 256 MiB
      uv run python Examples/CharacterizePerformance.py --images 3000 --no-rgba
      sudo sysctl vm.dirty_background_ratio=10 vm.dirty_ratio=20                 # zurück auf Standard
      ```
    - **Zum Beobachten** in einem zweiten Terminal:
      `watch -n1 "grep -E '^(Dirty|Writeback):' /proc/meminfo"`. Zuerst wächst nur `Dirty`, ab der
      Hintergrund-Schwelle (10 % des Speichers) ist `Writeback` dauerhaft größer als null.
  - **Teil B:**
    - Die Kopfzeile zeigt `kernel set: neon`.
    - Die Zeiten liegen etwa beim 2- bis 3-Fachen der x86-Werte, z. B. Mono16 in voller Größe mit
      SIMD etwa 1,5–2,5 ms.
    - SIMD ist in voller Größe mindestens 1,5× schneller als skalar.
- **Sonst:**
  - **Kopfzeile `kernel set: scalar`:** Der NEON-Satz wurde nicht gebaut. Die Ausgabe von
    `uv run python -c "from uc2_cam_py import _hik; print(_hik.convert_kernels())"` und
    `uname -m` sichern.
  - **SIMD in voller Größe nicht mindestens 1,5× schneller als skalar:** die ganze Ausgabe von
    Teil B sichern.
  - **`dropped > 0` schon im kurzen Lauf auf der SSD:** die USB-Anbindung der SSD und die
    Stromversorgung prüfen (§9), `dmesg | tail` sichern.
  - **`Measurement failed: … has no write statistics`** nach `no answer to the stop within
    30000 ms`: `stop()` hat das `fsync()` nicht in 30 s geschafft. Siehe oben „SD-Karte als Ziel
    eines langen Laufs“: mit begrenztem Rückstand oder auf der SSD wiederholen.
  - **`No HikRobot camera found` oder `no new image within 5 s`:** zurück zu §9. Ohne Kamera
    misst `--simulated` beide Teile mit der simulierten Kamera (Mono16 1920 × 1200).
  - **Ergebnis zurückmelden:** die Ausgaben der drei Kamera-Läufe; sie schließen in
    [openPoints.md](../openPoints.md) die Punkte „Speichermessung: lange Läufe und
    Pi 5“ und „NEON-Pfad von `to_rgba` auf dem Pi 5 ausführen“.

## 12. Mit USB-Webcam (V4L2)

Eine USB-Webcam (Treiber `uvcvideo`) braucht weder SDK noch udev-Regel noch usbfs-Speicher wie
in §9: Der Kernel treibt sie selbst. Nötig ist nur die Gruppe `video`; der Standardnutzer von
Raspberry Pi OS ist darin (`id -nG`). Für 1080p60 YUYV (etwa 250 MB/s) die Kamera an einen
**blauen USB-3-Anschluss** stecken.

```bash
uv run python -c "import uc2_cam_py; print(uc2_cam_py._hik.HAVE_V4L2); \
  print([c for c in uc2_cam_py.list_cameras() if c.vendor == 'V4L2'])"
uv run python Examples/v4l2_raw_frames.py --list
uv run py_tests -m v4l2
build/debug/core/tests/hikcam_core_tests "[v4l2]"   # die C++-Tests der Webcam (Baum aus §5)
```

- **Erwartet:**
  - `HAVE_V4L2` ist `True`. Die Webcam steht mit `connection_type` `USB3` und einem Pfad
    `/dev/v4l/by-id/...` in der Liste.
  - Die CSI-Knoten des Pi (`rp1-cfe`, ISP, Codecs) stehen *nicht* darin: Sie sind keine
    Webcams.
  - `--list` zeigt Formate (meist YUYV und MJPG), Größen, Bildraten und Regler.
  - Die Tests sind grün; Gain, Binning und ROI überspringen sich.
- **Sonst:**
  - `HAVE_V4L2` ist `False`: `linux/videodev2.h` fehlt (`sudo apt install linux-libc-dev`),
    dann das Paket neu installieren.
  - Leere Liste: `ls -l /dev/v4l/by-id/`, die Gruppe `video` prüfen.
  - „not enough USB bandwidth“: Die Kamera hängt an USB 2 (schwarzer Anschluss) oder an einem
    Hub; an einen blauen Anschluss stecken, oder eine kleinere Größe bzw. Bildrate wählen.
- **Aufnahme:** Kurz mit `uv run python Examples/CharacterizePerformance.py` messen geht nur mit
  einer HikRobot-Kamera. Für die Webcam reicht ein Blick in die Datei:

  ```bash
  uv run python -c "
  import time, uc2_cam_py
  cams = [c for c in uc2_cam_py.list_cameras() if c.vendor == 'V4L2']
  with uc2_cam_py.create_camera(vendor='V4L2', device=cams[0].device, image_file_path='/tmp/v4l2rec',
                                start_on_init=True) as cam:
      time.sleep(3)
      print(cam.recording_file)"
  ```

  Eine SD-Karte schafft 250 MB/s nicht; dann verwirft die Kamera Bilder (WARNING „the camera
  dropped“), oder mit `full_policy="overwrite"` fehlen sie in der Datei (WARNING „lost“). Mit SSD
  oder `frame_rate=30` vergleichen.

## 13. Ergebnis

Systemdaten einsammeln:

```bash
{ date -I; tr -d '\0' </proc/device-tree/model; echo; . /etc/os-release; echo "$PRETTY_NAME"
  uname -r; getconf PAGESIZE; gcc --version | head -1; cmake --version | head -1
  vcgencmd pmic_read_adc EXT5V_V; od -An -tu4 --endian=big /proc/device-tree/chosen/power/max_current
  git rev-parse --short HEAD; cat External/hik/MVS/VERSION External/daheng/Galaxy/aarch64/VERSION External/touptek/Toupcam/VERSION; } 2>/dev/null
```

Diese Ausgabe und die ausgefüllte Tabelle zurückmelden. Damit lässt sich in
[openPoints.md](../openPoints.md) der Punkt „ARM-Checkliste: Reste“ schließen.

| § | Punkt | Ergebnis (ok / Fehler / übersprungen) | Bemerkung |
|---|---|---|---|
| 1 | System, Seitengröße, Netzteil (`max_current`) | | |
| 3 | SDKs: MVS `lib/aarch64`, Galaxy `lib/armv8`, Toupcam `linux/arm64/glibc` | | |
| 4 | Import, `HAVE_MVS`, `HAVE_DAHENG`, `HAVE_TOUPTEK` | | |
| 5 | `uv run c_tests` | | |
| 6 | Speicherordnung, 200 Runden | | |
| 6 | dasselbe unter Last | | |
| 6 | Gegenprobe `v2.1.0` | | |
| 7 | `py_tests -m "not hardware"` | | |
| 7.1 | `to_rgba` mit NEON: `[convert]`, Zeiten `auto`/`scalar` | | |
| 8 | ASan | | |
| 8 | TSan (mit `kernel8.img`) | | |
| 9 | Hardware-Tests (Python, C++) | | |
| 9 | Aufnahme: Auflösung, Bildrate, `dropped` | | |
| 9 | Vorschaufenster | | |
| 9.1 | Daheng mit Standardkernel: Meldung | | |
| 9.1 | Daheng mit `kernel8.img`: Liste, Tests, Live-Bild | | |
| 9.1 | Daheng: höchste Datenrate ohne Verlust, Bilder/s | | |
| 9.1 | Daheng: Abziehen (ERROR, Exit-Code 1, wieder öffnen) | | |
| 9.2 | ToupTek ohne Kamera: `--sdk-path` mit 16-KB-Seiten | | |
| 9.2 | ToupTek: Liste, Tests, Live-Bild, Bilder/s in Mono14 und Mono8 | | |
| 10 | OME-TIFF-Export | | |
| 11 | `CharacterizePerformance.py`: SD-Karte, SSD, langer Lauf, `to_rgba` | | |
| 12 | Webcam: Liste, `--list`, `py_tests -m v4l2`, C++ `[v4l2]`, Aufnahme | | |
