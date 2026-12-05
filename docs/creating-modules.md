# Creating Modules & External Plugins

Every module in **Eurorack** — whether built into `core` (`src/modules/`) or shipped in an external shared-library plugin (`plugins/<name>/`) — obeys the exact same `eurorack::ModuleDefinition` contract and real-time DSP rules.

## 1. Research First

Before writing any code:
1. Add the module to [research/module-queue.md](../research/module-queue.md).
2. Write a cited specification in `research/modules/{moduleId}.md` following [research/README.md](../research/README.md) and `.agents/skills/module-research/SKILL.md`.
3. Verify the spec reaches `spec-ready` (citations, panel contract, voltage contract, DSP plan, assumptions, and test targets).

## 2. Implementing the DSP (`ModuleBase`)

Subclass `eurorack::ModuleBase` (`src/core/module_base.h`):
- Declare every input, output, parameter, and LED in the constructor to match the `UiContract` 1:1.
- Allocate all delay lines and state buffers in the constructor or `onSampleRateChanged()` — **never allocate or lock inside `process()`**.
- Compute filter/envelope coefficients from `sampleRate()` using physical time constants (`1 - exp(-1 / (tau * sr))`) so `44.1`, `48`, and `96 kHz` stay consistent.
- Bound audio outputs safely within `±5.0 V` (`clampVoltage` / `softLimitVoltage`), remove DC offsets where needed, and guard against `NaN`/`Inf`.
- Implement `reset()` to clear all delay lines, phase accumulators, filter states, trigger latches, and LEDs.

## 3. Declaring the Module Contract (`ModuleDefinition`)

Define a `eurorack::ModuleDefinition` (`src/core/pluginregistry.h`):
- `id`: lowercase hyphenated unique ID (e.g., `orch-strings`).
- `name`: short uppercase faceplate title (`STRINGS`).
- `hp`: width from `PluginRegistry::validHpWidths()` (`1, 2, 3, 4, 6, 8, 10, 12, 14, 16, 20, 24`). All controls and sockets must fit cleanly inside `hp * 20 px × 380 px` (`allModulesFitWithinProportionalHpBounds()` checks every registered module automatically).
- `category`: one of `PluginRegistry::categoryOrder()`.
- `colorToken`: `module-color-one` through `module-color-twelve`.
- `ui`: exact `knobs`, `switches`, `buttons`, `state`, `inputs`, `outputs`, `leds`, and optional `socketColumns`.
- `createDsp`: lambda returning `std::make_unique<YourModule>(sampleRate, blockSize)`.

## 4. Packaging as an External Plugin Library

To build a standalone `.so` plugin (see `plugins/orchestra/` as the canonical reference):

```cpp
#include "pluginregistry.h"

extern "C" const eurorack::PluginManifest *eurorack_plugin_manifest_v1() {
    static const eurorack::PluginManifest manifest = [] {
        eurorack::PluginManifest m;
        m.id = QStringLiteral("my-pack");
        m.name = QStringLiteral("My Pack");
        m.version = QStringLiteral("1.0.0");
        m.apiVersion = eurorack::kPluginApiVersion;
        m.patchVersion = 1;
        // Optional inline translations (or ship <pluginDir>/<pluginId>.i18n/<code>.json)
        m.translations.insert(QStringLiteral("da"), {
            {QStringLiteral("My Pack"), QStringLiteral("Min pakke")},
        });
        m.modules = { /* ... */ };
        return m;
    }();
    return &manifest;
}
```

External plugin modules appear inside their standard functional sidebar categories (`voice`, `effect`, `filter`, etc.) beneath a dedicated plugin sub-header (e.g. `ORCHESTRA`), and their translation catalogs merge automatically into `Translator` when loaded.

Build as a CMake `MODULE` target linking `Qt6::Core` against `src/core` headers, install into `${CMAKE_INSTALL_DATADIR}/eurorack/plugins` (system) or `~/.local/share/eurorack/plugins` (user), and `Backend` loads and validates it automatically at startup.

## 5. Testing & Validation

1. Add focused tests in `tests/eurorack_tests.cpp` verifying initialization, voltage bounds, every knob/CV/switch/trigger, pitch tracking, `reset()`, NaN safety, multi-rate stability (`44.1 / 48 / 96 kHz`), and external plugin loading.
2. Run `./bin/build && ./bin/test -V`.
3. Record measured results in `research/modules/{moduleId}.md` under `## DSP Audit (YYYY-MM-DD)` and mark the queue row `done`.
