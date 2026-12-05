# Orchestral Choir (orch-choir)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`)
- **Acoustic & DSP references**:
  - Gordon E. Peterson & Harold L. Barney, *Control Methods Used in a Study of the Vowels* (JASA, 1952) and Johan Sundberg, *The Science of the Singing Voice* (1987): measured F1, F2, F3 vocal-tract formant frequencies and bandwidths across Soprano, Alto, Tenor, and Bass singers for `/a/ (Ah)`, `/e/ (Eh)`, `/i/ (Ee)`, `/o/ (Oh)`, `/u/ (Oo)`.
  - Gunnar Fant, *Acoustic Theory of Speech Production* (1960): source-filter model (glottal pulse train + aspiration noise feeding parallel vocal-tract bandpass formants).
  - Classic Mellotron / choral pad practice: subtle multi-singer pitch/vibrato desynchronization creating organic choral shimmer without harsh phasing.

## Specifications

### Panel Contract

- **Module ID**: `orch-choir`
- **Display Name**: `CHOIR`
- **Plugin**: `orchestra`
- **Category**: `voice` (plugin sub-header `ORCHESTRA`)
- **HP**: `8`
- **Color Token**: `module-color-eleven`

Knobs (6):
- `pitch` (0..1, default `0.45`): base pitch across 3 octaves relative to voice range.
- `vowel` (0..1, default `0.25`): continuous vowel morph `Ah (0.0) → Eh (0.25) → Ee (0.50) → Oh (0.75) → Oo (1.0)`.
- `breath` (0..1, default `0.30`): glottal aspiration air noise through the vocal tract.
- `ensemble` (0..1, default `0.60`): 4-singer choral pitch/vibrato spread and stereo width.
- `attack` (0..1, default `0.45`): choral swell onset (`40 ms` to `1.8 s`).
- `release` (0..1, default `0.50`): choral release tail (`60 ms` to `3.0 s`).

Switch (1):
- `voice` (`0=SOP`, `1=ALT`, `2=TEN`, `3=BAS`, default `0`): Soprano, Alto, Tenor, or Bass register & vocal-tract formant table scaling.

Inputs (4):
- `vOct` (`cv`, -5..+5 V, normal 0 V): 1 V/octave pitch CV.
- `gate` (`gate`, 0..10 V, normal 0 V): choir sustain gate (`>= 1.0 V`).
- `vowelCV` (`cv`, -5..+5 V, normal 0 V): bipolar vowel morph CV (`±5 V` sweeps full `A–E–I–O–U` range).
- `expr` (`cv`, -5..+5 V, normal 0 V): dynamics / crescendo expression CV.

Outputs (2):
- `outL` (`audio`, ±5 V)
- `outR` (`audio`, ±5 V)

LEDs (1):
- `active`: tracks choral envelope amplitude.

### Voltage & Reset Contract

- Stereo audio outputs bounded within `±5.0 V`, DC-blocked.
- Gate `>= 1.0 V` initiates smooth choral swell; zero clicks on attack/release.
- `reset()` clears all singer phases, LFOs, parallel formant biquads, envelope, DC blockers, buffers, and LED.

## DSP Implementation Plan

- **Model**: 4-singer stereo source-filter choir:
  - Glottal excitation: 4 detuned PolyBLEP sawtooth/glottal-shaped oscillators with independent slow vibrato LFOs (`4.6–5.8 Hz`) + soft aspiration noise (`breath`), split into stereo L/R choral pairs.
  - Parallel 3-bandpass vocal-tract formant filter bank (F1, F2, F3) per stereo channel with smoothly interpolated center frequencies and gains from Peterson-Barney / Sundberg vowel tables (`A, E, I, O, U`), scaled by `voice` (`SOP`/`ALT`/`TEN`/`BAS`).
- **Sample-rate invariance**: All biquad formant filters clamped safely below `0.42 * sampleRate()` and recomputed cleanly from `sampleRate()`.

## Test Targets

- Silent idle when `gate == 0 V`; stereo output within `±5 V` when `gate >= 1 V`.
- `1 V/oct` pitch tracking across octaves.
- Sweeping `vowel` / `vowelCV` from `Ah` (`0.0`) to `Ee` (`0.5`) to `Oo` (`1.0`) measurably shifts formant spectral centroid.
- `voice` switch (`SOP` vs `BAS`) shifts register and formant brightness.
- `reset()` clears all filter/envelope state; zero `NaN`/`Inf` across `44.1 / 48 / 96 kHz`.

## Sources

- *Control Methods Used in a Study of the Vowels* — Peterson & Barney, JASA 1952, supports F1/F2/F3 vowel frequency tables.
- *The Science of the Singing Voice* — Johan Sundberg, Northern Illinois Univ. Press 1987, supports soprano/alto/tenor/bass formant scaling and singer's formant.
- [Formant Synthesis — CCRMA](https://ccrma.stanford.edu/~jos/pasp/Formant_Filtering_Example.html) — Julius O. Smith III, supports parallel bandpass vocal-tract filter banks.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
