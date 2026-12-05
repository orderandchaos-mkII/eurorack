# Eurorack Module Queue Workflow (Native C++ / Omarchy)

Use this reference when processing a module from `research/module-queue.md` for either the built-in `core` plugin (`src/modules/`) or an external plugin library (`plugins/<pack>/`).

## Research Gate Checklist

Before moving a queue row from `researching` to `spec-ready`, confirm `research/modules/{moduleId}.md` contains:

- **Primary sources**: hardware manuals/PDFs, acoustic/DSP papers (CCRMA PASP, DAFx, CMJ, STK), or open-source firmware references with title, author/publisher, era/date, URL, and what each source supports.
- **Secondary/context sources**: reviews, demos, ModularGrid cross-checks, or orchestral acoustic references where applicable.
- **Observed behavior, contradictions, and assumptions**: explicitly label every design assumption and explain any trade-offs.
- **Complete panel contract**:
  - `id`, `name`, `hp` (must be in `PluginRegistry::validHpWidths()`), `category` (in `PluginRegistry::categoryOrder()`), `colorToken` (`module-color-one`..`module-color-twelve`).
  - Every knob, switch, button, state param, input, output, LED, and normalization default.
- **Voltage contract**: translated into Eurorack standards (`±5 V` audio, `0/10 V` gates, `5–10 V` triggers, `1 V/oct` pitch CV, explicit comparator thresholds, safe clamping/soft-limiting, and `reset()` contract).
- **DSP plan**: algorithm block diagram, sample-rate invariance formulas, anti-aliasing/smoothing strategy, and real-time CPU/memory bounds (zero allocations in `process()`).
- **Test targets**: initialization, silent idle, output voltage range (`±5 V`), each knob/CV/switch/trigger, pitch tracking (`1 V/oct`), LEDs, `reset()`, finite buffer integrity (no `NaN`/`Inf`), and multi-sample-rate invariance (`44.1 / 48 / 96 kHz`).

## Implementation Plan Checklist

Add an `## Implementation Plan` section to `research/modules/{moduleId}.md` before writing C++ code:

- Module ID, plugin owner (`core` or external plugin ID like `orchestra`), HP width, and category.
- Target files (`src/modules/...` or `plugins/<pack>/...`).
- DSP model, sample-rate invariant parameters, and known assumptions.
- Exact params, inputs, outputs, LEDs, and panel layout fit check.
- Demo/test patch needs and focused test functions in `tests/eurorack_tests.cpp`.
- Validation commands (`./bin/build`, `./bin/test -V`, `qmllint`, `omarchy agent look app`).

## Validation Commands

```bash
./bin/build
./bin/test -V
/usr/lib/qt6/bin/qmllint --unqualified disable src/qml/*.qml
omarchy agent look app -- ./build/eurorack
```

## Post-Implementation Audit

Append a dated `## DSP Audit (YYYY-MM-DD)` section to `research/modules/{moduleId}.md` recording:
- Measured peak/RMS output voltages across nominal and extreme settings.
- Sample-rate consistency (`44.1 / 48 / 96 kHz`).
- Finite output, zero-DC, and `reset()` verification.
- Panel fit check (`allModulesFitWithinProportionalHpBounds()`).
- Next improvement opportunities, if any.
