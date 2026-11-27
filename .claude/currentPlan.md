<!-- Stand 2026-11-27: Freigegeben und umgesetzt 2026-11-27, nicht committet. Ergebnis, Zeiten und
     die kleinen Abweichungen: STATUS, oberster Eintrag. Der NEON-Pfad ist nur übersetzt; er läuft
     erst auf dem Pi 5 (Docs/ARM_Checkliste.md §7.1).
     Der vorige Inhalt dieser Datei (Plan „Wait-Modus: Producer bleibt stehen“, Version 2.1.2,
     umgesetzt) steht in git unter Commit ce2cf48. -->

# Plan: `ImgData.to_rgba(scale_width=None)`, Umrechnung in C++ mit SIMD-Intrinsics (x86 + ARM)

## Kontext

`ImgData.data` ist eine kopierfreie Sicht auf den Ring-Slot. Sie ist `(H, W, C)` mit **C ≥ 1**
(`UC2_SessionHeader.channels`) und hat den Typ `uint8` oder `uint16`. Wer das Bild anzeigen will,
braucht ein 8-Bit-RGBA-Bild. Für Web, Qt oder Matplotlib soll es optional auch verkleinert sein.
Heute macht das nur das Debug-Fenster, und zwar in numpy (`_preview.to_display`). Dort wird nur
jedes n-te Pixel genommen, Min/Max je Bild gestreckt, und das Ergebnis ist grau.

**Ziel:** `img.to_rgba(scale_width)` liefert ein neues RGBA-Array `uint8 (H', W', 4)`. Umgerechnet
wird in C++ ohne GIL, mit **zwei parallelen SIMD-Pfaden: SSE4.1 auf x86-64 und NEON auf aarch64**,
dazu ein skalarer Referenzpfad. Die eine Kopie aus dem Ring ist dabei das Ausgabebild selbst. Ein
Zwischenbild in voller Größe entsteht nicht.

**Entscheidungen des Nutzers (2026-11-27):**

- **Bittiefe:** Standard ist ein fester Bereich nach der Bittiefe des Formats. Optional gibt es
  `value_range=(lo, hi)` oder `"auto"`.
- **Größe:** Flächenmittelung.
- **Bayer:** Es wird zu Farbe demosaikt.
- **Kanäle:** Beliebig viele (C ≥ 1) werden unterstützt, über eine Kanalzuordnung.
- **SIMD:** Intrinsics, mit je einem Pfad für x86 und ARM.

## Recherche: effiziente Verfahren

| Aufgabe | Verfahren | Bewertung |
|---|---|---|
| Größe | Nächster Nachbar (heute im Debug-Fenster) | Kosten ~ Ausgangspixel. Erzeugt Aliasing und lässt das volle Rauschen stehen. |
| Größe | **Flächenmittelung** (OpenCV `INTER_AREA`, Pillow `BOX`, libyuv `kFilterBox`) | Jedes Quellpixel zählt mit seinem Flächenanteil, auch bei krummen Faktoren. Kosten ~ Eingangspixel. libyuv nennt Box die beste Qualität beim Verkleinern. |
| Größe | Faltung bilinear/bikubisch/Lanczos (Pillow, stb_image_resize2) | Separabel in zwei Pässen; die Kernelbreite wächst mit dem Faktor. Pillow rechnet in Festkomma (22 Bit). Bessere Qualität, aber mehrfacher Aufwand. |
| Bittiefe | Bitshift | Am billigsten. Gilt aber nur für einen festen Bereich mit Zweierpotenz. |
| Bittiefe | Lookup-Tabelle (64 KB) | Beliebige Kennlinie. Der Gather-Zugriff vektorisiert aber nicht. |
| Bittiefe | **Lineare Abbildung** `(v−lo)·s` mit Clamp | Eine Multiply-Add-Operation, vektorisiert gut. Deckt alle drei Bereichsarten ab. |

### Welche Rolle SIMD spielt

Je Pixel fallen etwa 10 winzige Schritte an: laden, wandeln, Multiply-Add, Clamp, packen,
speichern.

- **Skalar** sind das bei 1920×1200 etwa 25 Mio. Instruktionen, also etwa 5–8 ms.
- **SIMD mit 128 Bit** verarbeitet 4 floats, 8 × u16 oder 16 × u8 je Instruktion. Die Umrechnung
  ist dann nur noch durch den Speicher begrenzt: etwa 1 ms für 4,6 MB lesen und 9,2 MB schreiben.

Intrinsics bringen gegenüber Auto-Vektorisierung vor allem die Teile, die der Compiler nicht
erkennt: das Entflechten von RGB (`pshufb` bzw. `vld3q`), das Packen mit Sättigung, das
RGBA-Verschränken (`unpack` bzw. `vst4q`) und die Paritätsauswahl beim Bayer-Demosaicing
(konstante Blend-Masken).

**Befehlssatz:**

- **x86-64: SSE4.1.** NumPy 2.5.5, eine Pflichtabhängigkeit, setzt hier bereits **x86-64-v2**
  (SSE4.2) als Baseline voraus (`np.show_runtime()`: `baseline: X86_V2`). Ein älterer Prozessor kann
  das Paket also ohnehin nicht laden. SSE4.1 liefert `pshufb`, `packus_epi32` und
  `cvtepu8/16_epi32`, die SSE2 fehlen. Trotzdem gibt es einmalig eine Laufzeitprüfung
  `__builtin_cpu_supports("sse4.1")` mit Rückfall auf den skalaren Pfad.
- **aarch64: NEON.** Es ist auf aarch64 Pflicht, der Pi 5 hat es also immer.
- **Kein AVX2.** Beide Pfade sind 128 Bit breit und deshalb symmetrisch. AVX2 ließe sich später als
  dritter Eintrag in derselben Dispatch-Tabelle ergänzen.
- **Keine Threads.** Mit SIMD ist die Umrechnung durch den Speicher begrenzt. Ohne GIL kann Python
  ohnehin mehrere Bilder parallel umrechnen.

Quellen: [Uploadcare: The fastest image resize](https://uploadcare.com/blog/the-fastest-image-resize/),
[Uploadcare: How to accelerate image resizing](https://uploadcare.com/blog/how-to-accelerate-image-resizing-without-screwing-up/),
[Pillow-SIMD](https://github.com/liuguoyou/pillow-simd),
[libyuv filtering.md](https://chromium.googlesource.com/libyuv/libyuv/+/master/docs/filtering.md),
[stb_image_resize2](https://handmade.network/snippet/2534),
[Function multi-versioning (MaskRay)](https://maskray.me/blog/2023-02-05-function-multi-versioning),
[Gillespy: 16→8-Bit-Anzeige per LUT](https://link.springer.com/article/10.1007/BF03168474).

## Python-API (`python/uc2_cam_py/data.py`)

```python
def to_rgba(self, scale_width: int | None = None, *,
            value_range: tuple[float, float] | Literal["auto"] | None = None,
            channels: int | tuple[int | None, int | None, int | None] | None = None,
            pixel_format: str | None = None) -> np.ndarray:
```

- **Rückgabe:** neues, beschreibbares, C-zusammenhängendes `uint8 (H', W', 4)` in der Reihenfolge
  R, G, B, A. Alpha ist immer 255.
- **`scale_width`:**
  - `None` oder `== W` bedeutet keine Skalierung.
  - Sonst ein `int` von 1 bis `8 * W`. Vergrößern ergibt Pixelwiederholung mit gemittelten
    Randpixeln.
  - `H' = max(1, round(H · scale_width / W))`.
  - `TypeError` für `bool`/`float`, `ValueError` außerhalb des Bereichs.
- **`channels`:**
  - `k` ergibt ein Graubild aus Kanal k.
  - `(r, g, b)` legt die Eingangskanäle für R, G und B fest; `None` steht für schwarz.
  - Der Standard `None` richtet sich nach dem Format: `RGB8` → `(0,1,2)`, `BGR8` → `(2,1,0)`.
    Ohne Format: C = 1 grau; C = 2 grau aus Kanal 0 (bei YUYV die Helligkeit Y); C ≥ 3 `(0,1,2)`.
  - Ein Index ≥ C gibt `ValueError`. Bei Bayer-Formaten ist `channels` nicht erlaubt.
- **`value_range`:**
  - `None` heißt `(0, 2**bits − 1)` nach dem Format, sonst nach dem dtype.
  - `(lo, hi)` muss endlich sein mit `hi > lo`; Werte außerhalb werden abgeschnitten.
  - `"auto"` nimmt Min/Max des umgerechneten Bildes über die gewählten Kanäle. Ist das Bild flach,
    ist alles 0.
- **`pixel_format`:**
  - `None` bei einem Kamerabild: Der Wert kommt aus dem Session-Kommentar (JSON
    `"pixel_format"`), gelesen über die neue Eigenschaft `ImageHandle.comment`. Ein `lru_cache`
    sorgt dafür, dass `json.loads` einmal je Session läuft.
  - Bei selbst gebauten `ImgData`: Entscheidung nach C und dtype.
  - Bekannt sind `Mono8/10/12/16`, `Bayer{RG,GR,GB,BG}{8,10,12,16}`, `RGB8` und `BGR8`.
  - Ein unbekannter Name führt zu einem WARNING und dem Ersatz nach C. Ein bekannter Name, der nicht
    zu dtype oder C passt, gibt `ValueError`.
- **dtype:** Ein anderer als uint8/uint16 gibt `TypeError`. Ein 2D-`data` gilt als C = 1.
- **Docstring:** Bei Überschreib-Modus nach `to_rgba()` mit `is_valid()` prüfen. Die Umrechnung
  liest den Slot ohne GIL.

## Aufbau in C++

```
core/include/ImageConvert.h          öffentlich: RgbaJob, convertToRgba(), convertKernelName()
core/src/ImageConvert.cpp            Pipeline: Prüfung, Achsengewichte, Zeilen-Cache, Auto-Bereich, Dispatch
core/src/ImageConvertKernels.h       intern: Tabelle der Kernel-Funktionszeiger; nur C-Header (stdint/stddef)
core/src/ImageConvert_scalar.cpp     Referenz-Kernel (immer gebaut; Rückfall und Testmaßstab)
core/src/ImageConvert_sse41.cpp      x86-64: SSE4.1-Kernel (nur dort gebaut, Datei-Option -msse4.1)
core/src/ImageConvert_neon.cpp       aarch64: NEON-Kernel (nur dort gebaut)
```

```cpp
enum class ColorLayout : uint8_t { Channels, BayerRG, BayerGR, BayerGB, BayerBG };
struct RgbaJob {
    const void* src; PixelDepth depth; uint32_t width, height, channels;   // channels >= 1
    ColorLayout layout = ColorLayout::Channels;
    int channelMap[3] = {0, 0, 0};       // Eingangskanal für R, G, B; -1 = schwarz
    uint32_t outWidth, outHeight; double lo, hi; bool autoRange = false;
    bool forceScalar = false;            // Tests und Messung: SIMD gegen skalar
};
bool convertToRgba(const RgbaJob& job, uint8_t* dst, std::string* error = nullptr);
const char* convertKernelName();        // "sse4.1" | "neon" | "scalar"
```

**Pipeline** (`ImageConvert.cpp`, skalar, ruft nur Kernel auf):

- **Ebenen statt verschränkter Zeilen:** Alles nach dem Laden arbeitet auf float-Ebenen, eine
  Zeile je Farbkanal. Dann gibt es außer „Laden“ und „RGBA schreiben“ nur Einkanal-Kernel, und jeder
  Kernel existiert genau einmal je Befehlssatz.
- **Laden je Quellzeile:**
  - C = 1: `load1`.
  - C = 3: `load3`, das in drei Ebenen entflicht. Jede Zuordnung mit Indizes in 0–2 nimmt dann
    einfach die passenden Ebenen. BGR ist also nur vertauschte Zeiger, schwarz ist eine Null-Ebene.
  - Jedes andere C: `loadStrided`, skalar in allen Sätzen, der generische Pfad.
  - Bayer: Die Zeilen y−1, y, y+1 werden per `load1` geladen (Ring aus 3 Zeilen), dann folgt
    `demosaicRow` in float. Am Rand wird gespiegelt (reflect-101, die Farbparität bleibt). Die Spalten
    0 und W−1 laufen skalar.
- **Vertikal:** `scaleRow` für die erste beitragende Zeile, `axpy` für die weiteren. Ein
  Zeilen-Cache sorgt dafür, dass eine Randzeile für zwei Zielzeilen nur einmal geladen wird.
- **Horizontal:** `hsum2`/`hsum4` bei ganzzahligem Faktor 2 bzw. 4 (SIMD). Jeder andere Faktor
  läuft über die Spannentabelle, skalar.
- Bei gleicher Größe entfallen Vertikal- und Horizontal-Schritt.
- **Schreiben:** `storeGray` (eine Ebene → R = G = B) oder `storeRgb` (drei Ebenen):
  `clamp((v−lo)·s + 0.5, 0, 255)`, abgeschnitten → u8, A = 255.
- **`"auto"`:** Ein erster Durchlauf mit `minmax` statt des Schreibens, dann der zweite. Das kostet
  doppelte Rechenzeit, aber keinen Zusatzspeicher.
- **Speicher:** O(W) Zeilenpuffer plus Ausgabe.

**Kernel-Tabelle (je ein Satz skalar, SSE4.1, NEON):**

| Kernel | x86-64 SSE4.1 | aarch64 NEON |
|---|---|---|
| `load1_u8/u16` | `_mm_cvtepu8_epi32`/`_mm_cvtepu16_epi32` → `_mm_cvtepi32_ps` | `vmovl_u8`/`vmovl_u16` → `vcvtq_f32_u32` |
| `load3_u8/u16` (entflechten) | `_mm_shuffle_epi8` (pshufb) | `vld3q_u8` / `vld3q_u16` |
| `scaleRow`, `axpy` | `_mm_mul_ps` + `_mm_add_ps` | `vmulq_f32` + `vaddq_f32` (bewusst kein `vfmaq`) |
| `hsum2`, `hsum4` | `_mm_shuffle_ps` / `_MM_TRANSPOSE4_PS` | `vuzpq_f32` / `vld4q_f32` |
| `minmax` | `_mm_min_ps` / `_mm_max_ps` | `vminq_f32` / `vmaxq_f32` |
| `storeGray`, `storeRgb` | `_mm_cvttps_epi32`, `_mm_packus_epi32`, `_mm_packus_epi16`, `_mm_unpack{lo,hi}_epi8/16` | `vcvtq_u32_f32`, `vqmovn_u32`, `vqmovn_u16`, `vst4q_u8` |
| `demosaicRow` | `_mm_loadu_ps` (Nachbarn), `_mm_blend_ps` mit konstanten Paritätsmasken | `vextq_f32`, `vbslq_f32` |
| `loadStrided`, Spannen-Horizontalpass | skalar (gemeinsame Funktion) | skalar |

**Regeln, die die Pfade bitgleich halten** (die Tests verlangen exakte Gleichheit):

- Jeder Kernel rechnet dieselben float-Operationen in derselben Reihenfolge, z. B. `t = v − lo;
  t = t·s; t = t + 0.5`, dann max 0, dann min 255.
- Gewandelt wird überall durch Abschneiden (`cvtt` / `vcvtq_u32` / `static_cast`).
- Es gibt keine fusionierten Multiply-Adds. Dafür sorgt die Datei-Option `-ffp-contract=off` für
  alle `ImageConvert*.cpp`; GCC würde sonst auf aarch64 auch den skalaren Code zu `fmadd`
  zusammenziehen.
- Restelemente am Zeilenende rechnet jeder SIMD-Kernel mit der skalaren Funktion.
- Kein SIMD-Kernel liest über das Zeilenende hinaus. Das prüft ASan.

**Weitere Regel: kein STL in den SIMD-Dateien.** Sie binden nur `stdint.h`, `stddef.h`,
`ImageConvertKernels.h` und `smmintrin.h` bzw. `arm_neon.h` ein. Sonst könnte der Linker eine mit
`-msse4.1` übersetzte Inline-Funktion aus einem Header auch für andere Dateien wählen.

**Dispatch:** Er läuft einmal, function-static.

- aarch64 → NEON.
- x86-64 → SSE4.1, wenn `__builtin_cpu_supports("sse4.1")`.
- Sonst skalar, ebenso bei `forceScalar`.

**CMake** (`core/CMakeLists.txt`):

- `ImageConvert.cpp` und `ImageConvert_scalar.cpp` kommen immer dazu.
- `_sse41.cpp` nur bei `CMAKE_SYSTEM_PROCESSOR` x86_64/AMD64, mit `COMPILE_OPTIONS -msse4.1`.
- `_neon.cpp` nur bei aarch64/arm64.
- Alle bekommen `-ffp-contract=off`.

## Übrige Dateien

- **`bindings/hik_py.cpp`:**
  - `to_rgba(src, layout, channel_map, out_width, out_height, lo, hi, auto_range, kernels="auto")`.
    Das Array muss 3D, C-zusammenhängend und u8/u16 sein. Die Ausgabe wird vorher angelegt,
    `convertToRgba` läuft unter `py::gil_scoped_release`, bei `false` kommt `ValueError`.
    `kernels="scalar"` ist intern und dient der Messung.
  - `convert_kernels()` gibt den aktiven Satz zurück.
  - `ImageHandle.comment` (str).
- **`python/uc2_cam_py/_hik.pyi`:** Stubs mit Docstrings.
- **`python/uc2_cam_py/data.py`:**
  - `ImgData.to_rgba()`: prüft, ermittelt Format, Zuordnung und Bereich, ruft
    `np.ascontiguousarray` (bei Ring-Sichten ohne Kopie), dann `_hik.to_rgba`.
  - `_parse_pixel_format()` per Regex.
  - Keine neuen Felder in der Dataclass.

## Tests

- **C++ `core/tests/test_image_convert.cpp`**, Tag `[convert]`:
  - **Semantik**, jeweils mit dem besten Satz und mit `forceScalar`:
    - Gray8 1:1.
    - Mono12: 4095 → 255 und 2048 → 128.
    - Eigener Bereich mit Clamp.
    - Kanalzuordnung: BGR; C = 2 grau und `(0,1,−1)`; C = 5 `(4,2,0)`.
    - 4×4 → 2×2 gleich den Blockmitteln, für C = 1, 3 und 5.
    - 3 → 2 mit Anteilsgewichten: `[0, 90, 180]` → `[30, 150]`.
    - Vergrößern 2 → 4 und 2 → 3.
    - Jedes Bayer-Muster: eine einfarbige Szene ergibt überall die Farbe, auch am Rand.
    - `"auto"`, ein flaches Bild, Alpha = 255.
    - Ungültige Aufträge geben `false`.
  - **`[convert][simd]`**, SIMD gegen skalar:
    - Jeder Kernel des aktiven SIMD-Satzes gegen den skalaren, **bitgleich** (`memcmp`).
      Zufallsdaten mit 0 und Maximalwert, Längen 0–70 (alle Reste), Startversatz 0–3 (nicht
      ausgerichtet).
    - Dazu Ende-zu-Ende `convertToRgba` mit und ohne `forceScalar` auf Zufallsbildern:
      Breiten 1–33, alle Bayer-Muster, Faktor 2, 4 und krumm, Vergrößern, `"auto"`.
    - Ohne SIMD-Satz meldet der Test `SKIP()`.
  - Den Test-Target bekommt `core/src` als private Include-Pfad für `ImageConvertKernels.h`.
- **pytest `tests/test_to_rgba.py`:**
  - Simulated Mono8/Mono16, `separate_process` True/False: Form, dtype, Kontiguität, beschreibbar,
    kein gemeinsamer Speicher, R = G = B.
  - Werte gegen eine numpy-Referenz, Abweichung höchstens 1.
  - Krumme Breite und Vergrößern.
  - Selbst gebaute `ImgData`: Mono12, BGR8, Bayer, C = 2/4/5.
  - `value_range` als Tupel und als `"auto"`.
  - Unbekanntes Format.
  - Alle Fehlerfälle.
  - Gleichheit `kernels="auto"` gegen `"scalar"` über `_hik.to_rgba`.
  - Ein Fall mit der Fixture `camera` (auch HikRobot, Marker `hardware`).

## Dokumentation

- `Docs/UC2_cam_py_interface.md` §6: Methode `to_rgba(...)` mit kurzem Absatz.
- `Docs/ARM_Checkliste.md`: ein Punkt „NEON-Pfad von `to_rgba`“ (ctest `[convert]`, pytest,
  Messung auf dem Pi 5).
- `CHANGELOG.md` `[Unreleased]` → Added. Keine Versionserhöhung; 2.4.0 wird beim Release vergeben.
- `.claude/STATUS.md`:
  - Neuer Eintrag oben (Überschrift, Datum, implementiert?, committet?).
  - §1: die `ImageConvert*`-Dateien.
  - §3, Fallstrick: „SIMD-Dateien ohne STL, `-ffp-contract=off`, Pfade bitgleich“.
  - §4: Testzahlen und Tag `[convert]`.

## Verifikation

1. `cmake --build --preset debug && ctest --preset debug`, ausdrücklich
   `hikcam_core_tests "[convert]"`. Auf diesem Ryzen 5900HX läuft dabei SSE4.1 gegen skalar.
2. `ctest --preset asan`: Lesen und Schreiben über das Zeilenende in den SIMD-Resten und
   Randindizes beim Demosaicing.
3. Core ohne MVS (`-DHIK_MVS=OFF`). Beide Konfigurationswege grün, keine Warnungen unter
   `-Wall -Wextra`.
4. **NEON lokal übersetzen:**
   `clang++ --target=aarch64-linux-gnu -ffreestanding -std=c++17 -O2 -Wall -Wextra -ffp-contract=off -c core/src/ImageConvert_neon.cpp`.
   Das geht, weil die Datei nur freistehende Header nutzt; clang 22 bringt `arm_neon.h` mit. Es
   gibt hier weder aarch64-Sysroot noch -Linker, laufen lassen ist lokal also nicht möglich.
   **Ausgeführt und auf Bitgleichheit geprüft wird NEON auf dem Pi 5** (Checklisten-Punkt).
5. `uv pip install -e . --no-build-isolation`, `uv run py_tests -q -m "not hardware"`,
   `uvx ruff check python/ tests/`.
6. **Zeitmessung** (Release-Build des Wheels) mit einem Skript im Scratchpad. Fälle: 1920×1200
   Mono16 1:1, `/2`, `/4`, Breite 700, `"auto"`, RGB8, C = 5, BayerRG8 1:1 und `/2`. Jeweils
   SSE4.1 gegen `kernels="scalar"`, Median über 50 Läufe. Die Tabelle kommt in STATUS.
7. Mit HikRobot-Kamera: `uv run py_tests -q -m hardware -k to_rgba`.

## Bewusst nicht in diesem Plan (offene Punkte)

- **YUV422 (YUYV/UYVY) zu Farbe:** kommt mit Teil B des V4L2-Plans. Bis dahin zeigt C = 2 die
  Helligkeit. Ein `load2`-/YUV-Kernel passt in die Tabelle.
- **AVX2** als dritter x86-Eintrag: erst, wenn die Messung es verlangt.
- **SIMD für C = 4** (`load4`: `vld4q` bzw. `pshufb`) ist billig nachrüstbar. Bis dahin läuft C = 4
  über den generischen Pfad.
- **SIMD für krumme Horizontalfaktoren:** Sie bleiben skalar und kosten nur 1/Faktor des
  vertikalen Passes.
- **Kein Superpixel-Pfad für Bayer**, keine Gamma-/LUT-Kennlinie, kein float64, kein Alpha aus den
  Quelldaten.
- **Das Debug-Fenster** bleibt bei `_preview.to_display`.
