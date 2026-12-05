# Eurorack (Omarchy Native C++ / Qt Quick)

Native C++17 and Qt Quick modular synthesizer and Eurorack emulator for Omarchy, ported from [eurorack-js](https://github.com/OrderAndCh4oS/eurorack-js). Modules pass voltages; sound is heard only at the audio output module (`out`).

## Voltage Standards

- **Audio**: `±5 V` (`10 Vpp`) | **Gates**: `0 / 10 V` | **Triggers**: `5–10 ms` pulse at `5–10 V`
- **Pitch CV**: `1 V/octave` (`0 V` = base pitch, `+1 V` = +1 octave)
- **Thresholds**: Follow the modeled hardware's comparator spec when known (e.g., `arp >= 0.4 V`, `pause` / `granulita > 2.0 V`, CMOS / `logic > 2.5 V`, `seq` / `fold-perc >= 3.0 V`); otherwise default to Gates/Triggers `>= 1.0 V` and Clocks `> 2.5 V`.
- **Internal audio bus**: 64-bit floating-point stereo mix bus with per-sample smoothing and soft-knee headroom limiting, streamed via PipeWire (`libpipewire-0.3`) with `QAudioSink` fallback.

## Architecture

```text
src/
├── app/
│   ├── main.cpp              # CLI (--help, --version, check, --mcp) + QGuiApplication bootstrap
│   ├── backend.{h,cpp}       # Authoritative QObject state, undo/redo, patch libraries, settings
│   ├── rackgraphics.{h,cpp}  # Batched C++ SceneGraph visuals (RackDialItem, RackJackItem, CableOverlayItem)
│   ├── theme.{h,cpp}         # Live Omarchy colors.toml + Hyprland rounding event socket
│   ├── translator.{h,cpp}    # Live ~/.config/omarchy/language + RTL mirroring
│   ├── filepicker.h          # Abstract file/folder picker for tests
│   ├── portalfilepicker.*    # XDG Desktop Portal FileChooser over D-Bus
│   ├── mprisservice.*        # MPRIS2 media key play/pause transport
│   └── mcpserver.*           # Local JSON-RPC 2.0 MCP server ($XDG_RUNTIME_DIR/eurorack.sock)
├── core/
│   ├── pluginregistry.{h,cpp}# Atomic plugin & module contract registry + dlopen loader
│   ├── module_base.h         # Base DspModule helper (buffers, params, smoothing, LEDs)
│   ├── dsp.{h,cpp}           # Compiled SCC graph (topological sort + 1-block feedback delay)
│   ├── dsp_math.h            # PolyBLEP, soft limiting, filters, slew, math helpers
│   ├── audiobackend.*        # Lock-free PipeWire real-time audio stream + fallback
│   ├── midiservice.*         # Event-driven ALSA Sequencer MIDI In/Out
│   ├── diagnostics.*         # Rack wiring analyzer + socket voltage probe
│   └── audio_analysis.*      # Native C++ LUFS, peak/RMS, stereo width, 2048-pt Welch FFT
├── modules/                  # Built-in `core` plugin (94 modules)
├── patch/                    # Patch Schema v3 JSON + eurorack-js Patch Script parser/emitter
├── qml/                      # Qt Quick Material UI (batched C++ SceneGraph dials/jacks/cables, CurveText)
└── i18n/                     # Plain JSON translation catalogs (en.json source of truth)

plugins/
└── orchestra/                # First external shared-library plugin (libeurorack_orchestra.so)

research/                     # Imported eurorack-js research corpus + new plugin module specs
├── README.md                 # Research standard and canonical module record index
├── module-queue.md           # Candidate backlog (candidate -> researching -> spec-ready -> implementing -> done)
├── sound-engineering-review.md
├── modules/                  # One cited spec/audit doc per module ID
└── topics/                   # Cross-cutting DSP and panel layout guides

tests/
└── eurorack_tests.cpp        # Headless QtTest suite (DSP, contracts, UI, i18n, MCP, plugins)
```

## Module Processing Order

Production processing order is compiled in `RackEngine::compileGraph()` (`src/core/dsp.cpp`):
- Sources process before destinations using topological sort of strongly connected components (Tarjan SCC).
- Ties break by plugin/module registration order, rack order, then instance ID.
- Every edge inside a feedback cycle (including self-feedback) uses an explicit one-block delay.
- Each input accepts at most one source; output fan-out is legal.
- Patch Schema v3 validates plugin versions, module ownership, parameter ranges, and exact port directions atomically.

## Researching a Module (Mandatory Pattern)

Follow the `eurorack-js` research-first workflow for **every new module and every sound/behavior change to an existing module**. See `research/README.md`, `docs/creating-modules.md`, and `.agents/skills/module-research/SKILL.md`.

Before writing DSP or UI code:
1. **Create or update `research/modules/{moduleId}.md`** with a dated research and implementation plan. Never rely on memory or a single product listing.
2. **Primary sources first**: manufacturer manuals/PDFs, schematics, open-source firmware (e.g. Mutable Instruments), academic acoustics/DSP papers (CCRMA Physical Audio Signal Processing, DAFx, CMJ, STK), and standards.
3. **Cross-check secondary sources & observed behavior**: ModularGrid, demos, reviews, and known contradictions (document which source wins and why).
4. **Full panel & voltage contract**: HP width, category, color token, knobs, switches, buttons, state params, audio/CV/gate/trigger inputs, outputs, LEDs, normalization defaults, thresholds, and reset behavior.
5. **DSP model & trade-offs**: document algorithmic options, CPU/oversampling/interpolation trade-offs, anti-aliasing strategy, and expected audible character.
6. **Define test targets before coding**: initialization, idle silence, voltage bounds (`±5 V` audio, `0/10 V` gate), knob/CV sweeps, trigger/gate edge detection, switch modes, LEDs, `reset()`, NaN/Inf safety, and 44.1 / 48 / 96 kHz sample-rate invariance.
7. **Update `research/module-queue.md`**: move items cleanly through `candidate` → `researching` → `spec-ready` → `implementing` → `done` (or `blocked`). Never implement before `spec-ready`.
8. **Record results after implementation**: add a dated `## DSP Audit (YYYY-MM-DD)` section with measured levels, timing/stability checks, and test references.

## External Plugin Libraries (`eurorack_plugin_manifest_v1`)

Additional module suites (starting with `plugins/orchestra/`) are built as external shared libraries exporting:

```cpp
extern "C" const eurorack::PluginManifest *eurorack_plugin_manifest_v1();
```

- `PluginRegistry::loadPluginsFromDirectory()` loads `.so` libraries atomically via `QLibrary`, validating `apiVersion`, module IDs, HP widths, ports, controls, and DSP factory contracts before activating.
- Installed plugins are discovered from `<prefix>/share/eurorack/plugins`, `~/.local/share/eurorack/plugins`, and (when running from a build directory) `./plugins`.
- Patches using plugin modules automatically record plugin version dependencies in Patch Schema v3 (`plugins: { core: 1, orchestra: 1 }`).

## Sound Engineering Philosophy

1. **No audible artifacts** — eliminate aliasing (PolyBLEP / band-limiting), clicks (per-sample parameter smoothing, zero-crossing/enveloped gates), and zipper noise.
2. **Sample-rate invariance** — derive all filter cutoffs, slew rates, and decay coefficients from physical time constants and `sampleRate()` so 44.1 / 48 / 96 kHz sound consistent.
3. **Musical parameter ranges** — knobs must feel useful across their entire travel.
4. **Real-time audio thread safety** — never allocate heap memory, concatenate `QString`s, lock mutexes, or touch Qt/file I/O inside `process()`. Follow `docs/performance-patterns.md`: bind parameter/port/LED pointers once in constructors (`bindParam`/`bindInput`/`bindOutput`/`bindLed`), rely on `ScopedDenormalFlush` + `fastExp2`/`fastTanh`/`fastSinTurns`/`fastTanPi`, and use `flushBackgroundIo()` for any disk work.
5. **Omarchy desktop & UI performance discipline** — zero compiler warnings (`-Wall -Wextra`), zero QML warnings (`qmllint`), batched C++ Scene Graph visuals (`Eurorack 1.0`), lightweight `Text` + lazy `Loader`s on faceplates, live Omarchy theme & i18n parity, atomic `QSaveFile` (`setDirectWriteFallback(false)`), and pause UI polling timers when the window is inactive. See `docs/performance-patterns.md`.

## Build & Validation Commands

```bash
./bin/build                              # Release CMake build (app, plugins, tests)
./bin/test -V                            # Full offscreen QtTest suite
/usr/lib/qt6/bin/qmllint --unqualified disable src/qml/*.qml
./build/eurorack check <patch.json>      # Headless patch validator
omarchy agent look app -- ./build/eurorack
omarchy agent look app --theme catppuccin-latte -- ./build/eurorack
omarchy agent look app --language da -- ./build/eurorack
omarchy agent look app --language ar -- ./build/eurorack
```

## Contributing Translations

All UI strings live in `src/i18n/en.json`. To add a language:
1. Copy `src/i18n/en.json` to `src/i18n/<code>.json` and translate the values (preserving `%1`/`%Ln` placeholders and plural objects).
2. Register `i18n/<code>.json` in `src/resources.qrc`.
3. Add `Name[<code>]` and `Comment[<code>]` to `share/eurorack.desktop`.
4. Run `./bin/test -V` — `catalogsMatchTheEnglishOne()` validates every key and placeholder automatically.
