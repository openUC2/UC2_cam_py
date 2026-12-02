<!-- Stand 2026-12-02: Freigegeben und umgesetzt 2026-12-02, nicht committet. Ergebnis: STATUS,
     oberster Eintrag. Der vorige Inhalt dieser Datei (Plan „ImgData.to_rgba()“, umgesetzt) steht
     in git unter Commit c649027. -->

# Plan: `Camera.start(full_policy=…, wait_timeout_ms=…)` – Full-Policy des Rings aus Python wählbar

## Kontext

Der Ringbuffer kennt `FullPolicy::Overwrite` und `FullPolicy::Wait`. Erreichbar ist das heute
nur für C++-Nutzer, die einen `RingBuffer` selbst bauen. `CameraBase::start()` setzt fest
`Overwrite` ([CameraBase.cpp:308](core/src/CameraBase.cpp#L308)). `BufferConfig` hat kein Feld
dafür, und auch IPC und Bindings kennen den Wert nicht. Wenn die Platte nicht mitkommt, verliert
eine Aufnahme aus Python deshalb immer Frames im Ring.

Ziel: `Camera.start()` bekommt `full_policy` (`"overwrite"` | `"wait"`) und `wait_timeout_ms`.
Beide gelten für jede Datei der Aufnahme, auch nach einem Neustart durch `roi`/`binning`. Sie
funktionieren in beiden Prozessmodellen. Die Docstrings und die Schnittstellen-Spezifikation
werden ergänzt.

**Entscheidungen des Nutzers (2026-12-02):**
1. Das Aufwecken über Prozessgrenzen wird **behoben** (Warten in Scheiben, siehe Schritt 2).
2. Gepinnte Slots bremsen unter `wait` weiterhin. Das bleibt so und wird **dokumentiert**.

Vorlage für den ganzen Durchstich ist `write_stats` (Commit `5c018c3`). Es geht dieselben
Schichten durch: BufferConfig → CameraBase → IPC (Protokoll 3) → Worker → Bindings → `.pyi` →
`Camera.start` → Tests und Doku.

## Schritte

### 1. Core: `BufferConfig` und `CameraBase::start()`
- [CameraBase.h:130](core/include/CameraBase.h#L130): `BufferConfig` bekommt
  `FullPolicy policy = FullPolicy::Overwrite;` und `uint32_t waitTimeoutMs = 1000;`
  (Kommentare wie bei `writeStats`, mit Verweis auf `RingBuffer::Config`).
- [CameraBase.cpp:305-310](core/src/CameraBase.cpp#L305-L310): Die feste Zeile
  `rc.policy = FullPolicy::Overwrite;` wird ersetzt durch `rc.policy = m_cfg.policy;
  rc.waitTimeoutMs = m_cfg.waitTimeoutMs;`.
- Die INFO-Zeile beim Start ([CameraBase.cpp:345](core/src/CameraBase.cpp#L345)) nennt
  zusätzlich `, wait policy (… ms)`, wenn `Wait` aktiv ist. Dann sieht man den Modus im Log.

### 2. Ring: im Wait-Gate auch über Prozessgrenzen aufwachen
Problem: Ein angehängter Leser (`attach()`, also der Python-Prozess bei `separate_process=True`)
gibt seinen Pin frei und ruft dabei sein eigenes, prozesslokales `m_slotFreed.notify_all()` auf.
Den Producer im Kameraprozess erreicht das nicht. Der wartet deshalb die volle
`waitTimeoutMs` ab und überschreibt danach mit einer WARN-Meldung.
- [UC2_RingBuff.cpp:1201-1222](core/src/UC2_RingBuff.cpp#L1201-L1222) `applyFullPolicy()`:
  Bei `m_cfg.sharedMemory` wird in Scheiben gewartet, als Schleife über
  `wait_for(min(kWaitSliceMs, Restzeit), pred)` bis zur Deadline (`steady_clock`). Mit
  `kWaitSliceMs = 2` prüft der Producer das Prädikat (Acks und `pins`) etwa alle 2 ms neu. Das
  passiert nur, solange er tatsächlich blockiert ist.
- Ringe auf dem Heap behalten das eine `wait_for` von heute. Dort ändert sich nichts.
- Das Shared-Memory-Layout ändert sich nicht (kein neuer futex, `kLayoutVersion` bleibt 2).
- Kommentar am Gate und `RingBuff_REF.md` (Zeile zu `Wait`, §„Config“) ergänzen.

### 3. IPC: Protokoll 4
- [CamIpc.h:28](core/include/CamIpc.h#L28): `kProtocolVersion = 4` mit dem Kommentar
  „4: SetBufferConfig carries policy and waitTimeoutMs“. Der Kommentar zu `Op::SetBufferConfig`
  (Zeile 67) beschreibt alle Felder.
- [RemoteCamera.cpp:721](core/src/RemoteCamera.cpp#L721): `.putU32(static_cast<uint32_t>(cfg.policy)).putU32(cfg.waitTimeoutMs)`.
- [CamWorker.cpp:476-484](core/src/CamWorker.cpp#L476-L484): Beide Felder per `u32()` lesen.
  Eine Policy > 1 wird mit `throw MalformedRequest("unknown full policy …")` abgewiesen, nach
  dem vorhandenen Muster in derselben Datei.

### 4. Bindings und Stub
- [hik_py.cpp:388-401](bindings/hik_py.cpp#L388-L401) `set_buffer_config` bekommt zwei neue
  Argumente: `full_policy: str = "overwrite"` und `wait_timeout_ms: int = 1000`. Ein kleiner
  Helfer übersetzt `"overwrite"`/`"wait"` in `hik::FullPolicy`. Jeder andere Wert löst
  `py::value_error` aus. Der Docstring der Bindung wird ergänzt. Da `bindCameraApi` für
  `CameraBase` und `RemoteCamera` gemeinsam ist, gilt das automatisch für beide Prozessmodelle.
- [_hik.pyi:171-174](python/uc2_cam_py/_hik.pyi#L171-L174): Signatur und Einzeiler anpassen.

### 5. Python: `Camera.start()`
[camera.py:869-901](python/uc2_cam_py/camera.py#L869-L901):
```python
def start(
    self,
    write_stats: bool = False,
    full_policy: Literal["overwrite", "wait"] = "overwrite",
    wait_timeout_ms: int = 1000,
) -> None:
```
- Prüfung nach dem Muster von `write_stats`, also vor der Prüfung `is_recording`:
  - `full_policy` ist kein `str` → `TypeError`.
  - `full_policy` ist nicht `"overwrite"`/`"wait"` → `ValueError`.
  - `wait_timeout_ms` ist kein `int` oder ist ein `bool` → `TypeError`.
  - `wait_timeout_ms` liegt nicht in `1 … 10000` → `ValueError`.
- Obergrenze 10 s: Stop, ROI/Binning und Speicherpfad laufen über die IPC mit einer Frist von
  `kSlowMs = 30000`. Läuft sie ab, wird der Kameraprozess beendet. Ein Producer im Gate darf
  diese Frist zusammen mit dem `fsync` beim Stop nicht aufbrauchen.
- Beide Werte gehen an `set_buffer_config(...)`.
- Docstring, Args (englisch, im Stil des Bestands):
  - `full_policy`: Was die Kamera tut, wenn der Slot, den sie als Nächstes beschreiben würde,
    noch ein Bild enthält, das nicht fertig verarbeitet ist.
    - `"overwrite"` (Standard): Die Kamera blockiert nie. Das älteste Bild wird überschrieben.
      Ein langsamer Writer verliert dann Bilder in der Datei (`stream_stats`), und gehaltene
      `ImgData` können ungültig werden (`is_valid()`).
    - `"wait"`: Die Kamera wartet, bis der Disk-Writer das Bild gespeichert hat und kein
      `ImgData` diesen Slot mehr hält. Das dauert höchstens `wait_timeout_ms`, danach wird doch
      überschrieben, mit einer WARNING. Verloren gehen dann Bilder auf der Kameraseite (im
      SDK), nicht in der Datei.
    - Hinweis: Jedes `ImgData`, das man behält, auch über das Debug-Fenster oder den
      Image-Callback, bremst unter `"wait"` die Kamera. Wer Bilder behalten will, kopiert sie
      mit `data.copy()`.
    - Ohne `store_image_data` schützt `"wait"` nur die gehaltenen Bilder.
    - `stop()` kann bis zu `wait_timeout_ms` länger dauern.
    - Gilt wie `write_stats` für jede Datei der Aufnahme, auch nach einem Neustart.
  - `wait_timeout_ms`: Längste Wartezeit pro Bild unter `"wait"`, 1 … 10000 ms. Unter
    `"overwrite"` wird der Wert ignoriert.
  - Raises: `TypeError` und `ValueError` werden ergänzt.
- Im Docstring der Klasse [data.py:30-38](python/uc2_cam_py/data.py#L30-L38) `ImgData` kommt
  ein Satz dazu: Unter `start(full_policy="wait")` recycelt die Kamera einen gehaltenen Slot
  erst nach `wait_timeout_ms`.

### 6. Tests
- **C++ Ring** (`core/tests/test_ringbuffer_shm.cpp`): Neuer Fall „unter Wait weckt ein
  angehängter Leser den Producer, wenn er seinen Pin freigibt“. Aufbau: ein Ring mit
  `sharedMemory`, `Wait`, `waitTimeoutMs = 5000` und `attach()` im selben Prozess (eigene
  Condition Variable). Ablauf:
  1. Ein Leser pinnt Slot 0.
  2. Der Producer-Thread schreibt `slotCount + 1` Frames und blockiert dabei.
  3. Nach etwa 50 ms gibt der Leser frei.
  - Erwartet: Der Producer ist nach weniger als 1 s fertig, und `waitTimeouts() == 0`. Heute
    wären es 5 s und 1 Timeout.
- **C++ Worker** (`core/tests/test_worker.cpp`):
  - Der rohe Request in Zeile 626 bekommt `.putU32(0).putU32(1000)`.
  - Neuer Fall: Policy 7 wird als „malformed“ abgewiesen, der Prozess lebt weiter.
  - Neuer Fall: `Wait` reist über SetBufferConfig. `bufferConfig()` ist nur lokal, deshalb wird
    das Verhalten geprüft: Ein gepinntes Bild bleibt über mehrere Runden gültig.
- **Python** (`tests/test_session.py`, Fixture `recorder` = beide Prozessmodelle):
  - `start(full_policy="wait", wait_timeout_ms=5000)`, ein Bild holen und etwa 0,5 s warten
    (Sim mit 100 fps und 8 Slots, also etwa 6 Runden). Erwartet: `img.is_valid()` ist `True`.
    Danach `del img` und prüfen, dass wieder neue Bilder kommen.
  - Gegenprobe unter `"overwrite"`: Das gehaltene Bild wird ungültig.
  - Aufnahme mit `"wait"`: `stream_stats()` meldet `dropped == 0`.
  - Ungültige Argumente: `full_policy=1` → `TypeError`, `"block"` → `ValueError`,
    `wait_timeout_ms=0`/`10001` → `ValueError`, `True` → `TypeError`. In jedem Fall gilt danach
    `not is_recording`.
  - Die Policy bleibt über einen Neustart durch `roi` erhalten (gehaltenes Bild der zweiten
    Session bleibt gültig).

### 7. Doku
- [Docs/UC2_cam_py_interface.md](Docs/UC2_cam_py_interface.md):
  - Zeile 197 zu `start(...)` mit Parametern, Typen und Fehlern ergänzen.
  - §7.5: Der Punkt „Dropped frames … never from the camera“ wird um den Fall `"wait"` ergänzt,
    ein neuer Unterpunkt „Full policy“ kommt dazu.
  - §10-Liste der Ergänzungen (Zeile 664).
- [Docs/RingBuff_REF.md](Docs/RingBuff_REF.md): Aufwachen in Scheiben bei `sharedMemory`
  (Zeile 135 und §Config), `BufferConfig` falls dort beschrieben.
- `CHANGELOG.md` unter `[Unreleased]`:
  - *Added*: `start(full_policy=…, wait_timeout_ms=…)`.
  - *Fixed*: Das Wait-Gate eines Shared-Memory-Rings wacht auf, wenn ein Leser in einem anderen
    Prozess freigibt.
  - IPC-Protokoll 4.
  - `VERSION` bleibt 2.2.2, die Version wird beim Release vergeben (nächste Minor: 2.4.0).
- `.claude/STATUS.md`: neuer oberster Eintrag (Überschrift, Datum, implementiert?, committet?).
  `.claude/currentPlan.md` wird durch diesen Plan ersetzt, mit dem üblichen Kopfkommentar.

## Kritische Dateien
`core/include/CameraBase.h`, `core/src/CameraBase.cpp`, `core/src/UC2_RingBuff.cpp`,
`core/include/CamIpc.h`, `core/src/RemoteCamera.cpp`, `core/src/CamWorker.cpp`,
`bindings/hik_py.cpp`, `python/uc2_cam_py/_hik.pyi`, `python/uc2_cam_py/camera.py`,
`python/uc2_cam_py/data.py`, Tests in `core/tests/` und `tests/`, Doku wie oben.

## Verifikation
1. `uv run c_tests`: alle CTest-Fälle, darunter der neue Shm-Fall und die Worker-Fälle.
2. `cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan -R "shm|ringbuffer|worker"`,
   weil die Schleife im Gate nebenläufig ist.
3. `uv run py_tests`: alle Python-Tests, darunter die neuen in `test_session.py` für beide
   Prozessmodelle.
4. Beide Konfigurationswege bauen (§4 STATUS): Preset `debug` und der zweite Weg.
5. Von Hand: `uv run main` mit dem Sim, `start(full_policy="wait")` mit `store_image_data`.
   Im Log steht der Modus, `stream_stats()` zeigt 0 Verluste.
