# Eurorack Performance Architecture & Established Patterns

Eurorack is engineered as a native C++17 / Qt Quick modular synthesizer capable of running **200+ simultaneous modules and 500+ patch cables** at 48 kHz / 96 kHz with studio-grade real-time reliability and responsive UI switching.

Every contributor and coding agent MUST follow the established patterns below across all four subsystems.

---

## 1. Real-Time Audio Thread & Graph Engine (`src/core/dsp.h`, `src/core/dsp.cpp`, `src/core/audiobackend.cpp`)

**Golden Rule**: The PipeWire RT audio thread (`AudioOutputBackend::onPipeWireProcess()` → `RackEngine::renderInterleaved()` → `processBlock()`) MUST execute with **zero locks**, **zero heap allocations**, **zero `QString` operations**, **zero lazy Block-0 table builds** (`rtkit-daemon` enforces Linux `RLIMIT_RTTIME = 200 ms`, sending an immediate unlogged `SIGKILL` if any RT callback stalls!), and **zero blocking syscalls**.

### Established Patterns
- **Non-blocking graph swap**: `renderInterleaved()` uses `m_swapMutex.tryLock()`. If the GUI thread is mid-swap (`applyTopology()`), the RT thread immediately writes silence rather than priority-inverting or stalling PipeWire.
- **Hardware denormal flush**: `ScopedDenormalFlush` (`src/core/dsp_math.h`) enables SSE MXCSR `FTZ|DAZ` (x86_64) or FPCR `FZ` (ARM64) for the entire duration of `renderInterleaved()`, eliminating 100×+ subnormal CPU stalls in filter/reverb/delay tails.
- **Flat compiled execution tables**: `applyTopology()` compiles the directed module graph into contiguous `std::vector` tables (`steps`, `flatRoutes`, `outputSteps`, `feedbackCommits`, `octoMirrors`). `processBlock()` iterates linear pointers with `std::memcpy` — zero graph traversal or `QHash` lookups.
- **Direct pointer-resolved telemetry & master volume**:
  - `LedSlot::directPtr` caches `DspModule::ledPointer(ledId)` so `processBlock()` publishes LEDs via a single pointer dereference + `std::atomic::store(..., relaxed)`.
  - `OutputStep::volumePtr` caches `DspModule::paramPointer("volume")` so master volume ramping never calls `QHash::value()` on the audio thread.
- **Lock-free GUI → RT parameter queue**: Knob/MIDI edits push `ParamCmd` into a fixed-size power-of-2 SPSC ring buffer (`m_paramQueue`), drained at block start.
- **Compiler flags (`CMakeLists.txt`)**: `-O3 -fno-math-errno -fno-trapping-math`. Never enable `-ffast-math` (it breaks `std::isfinite()` NaN/Inf guards required for arbitrary user feedback loops). Never hardcode `-march=native` in CMake (breaks portable Arch/Omarchy packages).

---

## 2. DSP Modules & Plugins (`src/core/module_base.h`, `src/core/dsp_math.h`, `src/modules/*`, `plugins/*`)

**Golden Rule**: Every module's `process()` runs 375–750 times per second (once per 128-sample block). Never allocate heap memory, concatenate `QString`s (`QString::arg()`, `+`), or perform dynamic `QHash` lookups inside `process()`.

### Established Patterns
- **Zero-lookup constructor binding (`CoreModuleBase`)**:
  - Parameters live in a pointer-stable `std::vector<double> m_paramSlots` sized once in `CoreModuleBase`'s constructor.
  - LEDs live in a pointer-stable `std::map<QString, double> m_leds`.
  - Inputs and outputs live in fixed-size `std::vector<float>` buffers.
  - Bind raw pointers once in the module constructor using `bindParam()`, `bindInput()`, `bindOutput()`, and `bindLed()`:
    ```cpp
    MyModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("my-mod"), ui, false, sr, bs),
          m_pCutoff(bindParam(QStringLiteral("cutoff"))),
          m_inAudio(bindInput(QStringLiteral("audio"))),
          m_outAudio(bindOutput(QStringLiteral("out"))),
          m_ledActive(bindLed(QStringLiteral("active"))) {}
    ```
- **Fast deterministic DSP math (`src/core/dsp_math.h`)**:
  - Prefer `fastExp2()`, `fastTanh()`, `fastSinTurns()`, `fastCosTurns()`, and `fastTanPi()` inside per-sample loops (`< 2e-7` error, 5–6× faster than `libm`).
  - Hoist block-invariant math (e.g., `fine` tuning multipliers, filter coefficients when CV/knob is unchanged) outside the `for (int i = 0; i < m_blockSize; ++i)` loop.
  - Cache expensive derived coefficients (`SlewFilter::setTimeMs()` caches `m_lastTimeMs`; filters cache `g` / `pole` when normalized cutoff is unchanged).
  - Use conditional wrap (`if (++idx >= len) idx = 0;`) instead of integer modulo (`% len`) on circular delay buffers.
  - Use complex phasor recurrence for multi-tap windowed trig kernels (see `windowedSincRead()` in `src/modules/drum_synthesis.h`).
- **Mono-to-stereo short-circuit**: Stereo processors (`analog-vcf`, `sat`) track `m_inRConnected` via `onInputConnected`/`onInputDisconnected`. When `inR` is unplugged, process only channel 0 and duplicate `yR = yL` (copying channel 0 state into channel 1 when `inR` is plugged in) — cutting CPU in half for mono voices.
- **Oversampler**: `Oversampler2x` uses compile-time `static constexpr` halfband FIR taps (zero function-local `static` `__cxa_guard` overhead).
- **Plugin ABI discipline**: External shared-library plugins (`libeurorack_*.so`) inherit `DspModule` / `CoreModuleBase`. Any binary layout change to `CoreModuleBase` or `DspModule` requires rebuilding installed plugins (`cmake --install build --prefix ~/.local`) or bumping `kPluginApiVersion`.

---

## 3. Qt Quick Scene Graph & Faceplate UI (`src/app/rackgraphics.h/.cpp`, `src/qml/*`)

**Golden Rule**: A single rack patch can display **200+ modules, 1,100+ knobs, 1,600+ jacks, and 500+ cables**. Keep QObject counts minimal and batch repetitive GPU geometry in C++.

### Established Patterns
- **Single-node batched C++ Scene Graph items (`Eurorack 1.0`)**:
  - **`CableOverlayItem`**: Renders ALL patch cables (shadow, silicone body, specular highlight, plug collars, and dashed preview cable) in **ONE `QSGGeometryNode`** (`QSGVertexColorMaterial` with analytical 0.7px AA feathering). Coordinates are resolved on the GUI thread via `QQuickItem::polish()` / `updatePolish()` (auto-coalesced once per frame!) and stored in a `QHash<QString, QPointer<QQuickItem>>` jack registry (zero dangling pointers, zero JS dictionary overhead, zero texture-size limits on 16-row racks).
  - **`RackDialItem`** & **`RackJackItem`**: Render each knob and 3.5mm jack as a single `QSGGeometryNode` (automatically batched by Qt Scene Graph into minimal GPU draw calls). Never use `QtQuick.Shapes.Shape` (`Shape.CurveRenderer`) inside per-knob or per-cable `Repeater` delegates!
- **Lightweight faceplate controls**:
  - Use `QtQuick`'s `Text` (NOT `QtQuick.Controls.Material`'s `Label`) inside `RackModulePanel.qml`, `RackKnob.qml`, and `RackJack.qml` to avoid instantiating thousands of `QQuickMaterialStyle` attached objects.
  - Lazy-load per-knob `ToolTip` popups via `Loader { active: dragArea.containsMouse || dragArea.pressed }`.
  - Lazy-load specialized module subtrees (`spacerArtCanvas`, `analyzerCanvas`, `gateSeqGrid`, `probSeqGrid`, `dbMeter`, `joyPad`, `seqGrid`) via `Loader { active: panel.moduleData.type === "..." }` so ordinary modules instantiate **zero** `Canvas` items or hidden grids.
- **Instant modal dismissal**: Heavy action dialogs (`patchDialog`) set `exit: Transition {}` and defer the rack load by 1 frame (`Timer { interval: 20 }`) so Wayland composites the closed frame immediately before swapping the rack.
- **Post-switch memory reclamation**: `Backend::patchLoaded()` triggers a coalesced 60ms single-shot `QQmlEngine::collectGarbage()` + `malloc_trim(0)` (on glibc) in `src/app/main.cpp` so switching between 100+ module patches keeps RSS bounded.

---

## 4. Backend Caching & Telemetry (`src/app/backend.h`, `src/app/backend.cpp`, `src/qml/Main.qml`)

### Established Patterns
- **Split, change-filtered telemetry**:
  - `Backend::refreshTelemetryNow()` runs at 25 Hz (40 ms), quantizes LED values to 0.02 steps, and only emits `ledsChanged()` when values actually change.
  - `moduleTracesChanged()` is only computed and emitted when `m_hasAnalyzerModules` is true (`scope`, `spectrum`, `spectrogram`, `plot`).
  - `Main.qml` uses shared frozen `win.emptyMap` / `win.emptyList` fallbacks (never inline `|| ({})` or `|| []`, which allocate fresh JS objects on every binding evaluation and fire spurious change signals!).
  - Only bind `moduleLeds` on modules with LEDs, and `moduleTrace` on analyzer modules.
- **Invalidated topology caches**: `modules()`, `cables()` (O(M + C) via `typeById` hash), and `diagnosticReport()` are cached on `Backend` and invalidated cleanly in `invalidateTopologyCaches()` inside `notifyRackChanged()`. Hidden drawers (`debugDrawer`, `codeWorkbench`) bind lazily only when open.
- **Metadata-cached patch library scanning**: `scanPatchLibraries()` caches parsed `UserLibraryPatch` metadata keyed by `(path, mtimeMs, size)`, so opening the Patches dialog (`P`) stat-checks files in `< 1 ms` without re-parsing unchanged JSON/JS files.

---

## 5. Profiling & Regression Verification

- **UI patch-switching & RSS profile**:
  ```bash
  QT_QPA_PLATFORM=offscreen EURORACK_PROFILE_SWITCH=1 ./build/eurorack_tests livePatchSwitchingWhileAudioPlayingNeverCrashes
  ```
- **Full automated test suite (39 tests, DSP + UI + plugins + i18n + MCP)**:
  ```bash
  ./bin/build && ./bin/test -V
  ```
- **Visual inspection (dark & light themes)**:
  ```bash
  omarchy agent look app
  ```
