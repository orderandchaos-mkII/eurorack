# Orchestral Woodwinds (orch-winds)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`)
- **Acoustic & DSP references**:
  - Neville H. Fletcher & Thomas D. Rossing, *The Physics of Musical Instruments* (Springer, 1998): open-pipe flute (all harmonics, strong fundamental + breath edge jet), closed-cylindrical clarinet (strongly suppressed even harmonics in chalumeau register), and conical double-reed oboe (rich upper nasal formants around `1.1–1.4 kHz` and `2.7–3.1 kHz`).
  - Perry R. Cook & Gary P. Scavone, *STK `Flute.cpp` / `Clarinet.cpp`* (1995–2023): jet/reed cubic nonlinearity, breath noise injection, and embouchure modulation.
  - Julius O. Smith III, *Physical Audio Signal Processing* — Woodwinds (CCRMA, 2010): cylindrical vs. conical bore harmonic structure.

## Specifications

### Panel Contract

- **Module ID**: `orch-winds`
- **Display Name**: `WINDS`
- **Plugin**: `orchestra`
- **Category**: `voice` (plugin sub-header `ORCHESTRA`)
- **HP**: `6`
- **Color Token**: `module-color-three`

Knobs (5):
- `pitch` (0..1, default `0.50`): base pitch across 3 octaves.
- `breath` (0..1, default `0.55`): blowing pressure / overtone brightness.
- `air` (0..1, default `0.30`): chiff & breath-jet noise mix (filtered around the bore resonance).
- `vibrato` (0..1, default `0.30`): natural breath vibrato (~5.2 Hz, modulating both pitch and gentle amplitude).
- `release` (0..1, default `0.25`): note release time (`25 ms` to `1.2 s`).

Switch (1):
- `bore` (`0=FLT`, `1=CLR`, `2=OBO`, default `0`): Concert Flute (sine-dominant + soft 2nd/3rd + airy chiff), B♭ Clarinet (odd-harmonic square-weighted cylindrical bore), Oboe (conical double-reed saw + nasal dual-formant resonators).

Inputs (3):
- `vOct` (`cv`, -5..+5 V, normal 0 V): 1 V/octave pitch CV.
- `gate` (`gate`, 0..10 V, normal 0 V): breath gate (`>= 1.0 V`).
- `breathCV` (`cv`, -5..+5 V, normal 0 V): bipolar breath expression CV.

Outputs (1):
- `out` (`audio`, ±5 V)

LEDs (1):
- `active`: tracks wind amplitude.

### Voltage & Reset Contract

- Audio bounded within `±5.0 V`, DC-blocked.
- Gate `>= 1.0 V` opens smooth breath envelope plus brief attack chiff transient.
- `reset()` clears oscillator phase, noise/chiff filter states, formant biquads, envelope, buffers, and LED.

## DSP Implementation Plan

- **Model**: Mode-switched acoustic bore synthesizer:
  - `FLT`: pure fundamental sine + soft jet-driven 2nd/3rd harmonics + bandpass-filtered breath chiff noise.
  - `CLR`: PolyBLEP 50% pulse (odd harmonics only) gently shaped through a warm reed lowpass + subtle breath turbulence.
  - `OBO`: PolyBLEP sawtooth + double-reed nasal formant pair (`1250 Hz` and `2900 Hz` parallel peaking/bandpass resonators).
- **Sample-rate invariance**: All filter cutoffs, vibrato rate, and attack/chiff envelopes derived from `sampleRate()`.

## Test Targets

- Silent idle when `gate == 0 V`; finite output within `±5 V` when `gate >= 1 V`.
- `1 V/oct` pitch tracking across octaves.
- Each `bore` mode (`FLT`, `CLR`, `OBO`) produces distinct measurable spectral profiles (clarinet suppresses even harmonics vs. oboe's bright formants).
- `air` knob increases high-frequency breath content; `reset()` zeroes all state; stable across `44.1 / 48 / 96 kHz`.

## Sources

- [Woodwind Models — Physical Audio Signal Processing](https://ccrma.stanford.edu/~jos/pasp/Woodwind_Models.html) — Julius O. Smith III, CCRMA, supports cylindrical vs. conical bore harmonics.
- [STK Flute.cpp & Clarinet.cpp](https://github.com/thestk/stk/tree/master/src) — Cook & Scavone, supports jet noise chiff and reed nonlinearity.
- *The Physics of Musical Instruments* — Fletcher & Rossing, Springer 1998, supports flute/clarinet/oboe acoustic spectra and formants.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
