# Orchestral Strings (orch-strings)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`) — first external shared-library plugin (`libeurorack_orchestra.so`).
- **Acoustic & DSP references**:
  - Julius O. Smith III, *Physical Audio Signal Processing* — Bowed Strings & Violin Body Resonances (CCRMA / W3K, 2010): Helmholtz slip-stick friction curve, bridge admittance, and violin/cello corpus resonances (A0 air mode, B1-/B1+ main wood modes).
  - Neville H. Fletcher & Thomas D. Rossing, *The Physics of Musical Instruments* (Springer, 2nd ed., 1998): bowed-string harmonic rolloff (~-6 dB/octave), bow-force spectral tilt, and ensemble pitch/phase decorrelation across string sections.
  - Perry R. Cook & Gary P. Scavone, *Synthesis ToolKit (STK)* `Bowed.cpp` (1995–2023): relative-velocity bow-table nonlinearity and bridge low-pass damping.
  - Analog string-machine context: ARP Solina / Eminent 310 ensemble chorus modulation (multi-phase low-rate detuning for section width).

## Specifications

### Panel Contract

- **Module ID**: `orch-strings`
- **Display Name**: `STRINGS`
- **Plugin**: `orchestra`
- **Category**: `voice` (plugin sub-header `ORCHESTRA`)
- **HP**: `8`
- **Color Token**: `module-color-eight`

Knobs (6):
- `pitch` (0..1, default `0.45`): base pitch across 4 octaves relative to section register.
- `bow` (0..1, default `0.55`): bow pressure & harmonic brightness (controls slip-stick friction drive and high-frequency harmonic energy).
- `vibrato` (0..1, default `0.35`): expressive delayed pitch vibrato depth (~5.4 Hz with gentle onset delay).
- `ensemble` (0..1, default `0.55`): multi-voice string section detuning and stereo spread.
- `body` (0..1, default `0.50`): wooden instrument corpus resonance depth (section-specific A0/B1 resonant peaks).
- `release` (0..1, default `0.45`): bow-lift release decay time (`40 ms` to `3.2 s`).

Switch (1):
- `section` (`0=VN`, `1=VA`, `2=VC`, `3=CB`, default `0`): selects Violin (`C4`), Viola (`F3`), Cello (`C3`), or Contrabass (`C2`) base register and corpus formant frequencies.

Inputs (4):
- `vOct` (`cv`, -5..+5 V, normal 0 V): 1 V/octave pitch CV.
- `gate` (`gate`, 0..10 V, normal 0 V): held bow gate (`>= 1.0 V` sustains bow envelope; unpatched silent).
- `expr` (`cv`, -5..+5 V, normal 0 V): bipolar bow pressure / dynamics modulation (`±5 V` shifts bow intensity).
- `vibCV` (`cv`, -5..+5 V, normal 0 V): bipolar vibrato depth modulation.

Outputs (2):
- `outL` (`audio`, ±5 V)
- `outR` (`audio`, ±5 V)

LEDs (1):
- `active`: tracks bow envelope amplitude.

### Voltage & Reset Contract

- Audio outputs bounded within `±5.0 V` via `softLimitVoltage`, DC-blocked.
- Gate comparator threshold `>= 1.0 V`; rising gate initiates smooth bow attack (`25–180 ms` scaled by bow pressure) so notes never click.
- `reset()` clears all oscillator phases, corpus biquad states, vibrato LFO, envelope, rosin noise state, DC blockers, buffers, and LED.

## DSP Implementation Plan

- **Model**: 4-voice stereo bowed-string ensemble using PolyBLEP sawtooth cores shaped by a slip-stick rosin friction nonlinearity + gentle band-limited bow noise, routed through a 3-band parallel acoustic corpus filter (A0 Helmholtz air mode, B1 main wood mode, bridge hill) tuned per `section` (`VN`/`VA`/`VC`/`CB`), with stereo cross-panning and section detuning.
- **Trade-offs**: Multi-voice PolyBLEP + acoustic corpus bank gives warm, stable ensemble sustain across all 4 registers at very low CPU without waveguide tuning drift at 96 kHz, while preserving realistic bow-pressure spectral tilt and wooden body character.
- **Sample-rate invariance**: All attack/release time constants, vibrato phase increments, and biquad corpus filters derive from `sampleRate()` (`44.1 / 48 / 96 kHz`).

## Test Targets

- Silent idle when `gate` is unpatched/0 V; audible stereo output within `±5 V` when `gate >= 1 V`.
- `1 V/oct` pitch tracking doubles frequency at `+1 V`.
- Each `section` (`VN`, `VA`, `VC`, `CB`) shifts fundamental register and corpus brightness appropriately.
- Higher `bow` / positive `expr` increases RMS and high-frequency spectral content.
- `ensemble > 0` creates measurable stereo decorrelation (`outL != outR`).
- `reset()` clears envelope, phases, filters, and output to `0 V`; zero `NaN`/`Inf` across `44.1 / 48 / 96 kHz`.

## Sources

- [Bowed Strings — Physical Audio Signal Processing](https://ccrma.stanford.edu/~jos/pasp/Bowed_Strings.html) — Julius O. Smith III, CCRMA, supports slip-stick friction model and bridge filtering.
- [STK Bowed.cpp](https://github.com/thestk/stk/blob/master/src/Bowed.cpp) — Perry R. Cook & Gary P. Scavone, supports bow velocity/pressure expression and vibrato behavior.
- *The Physics of Musical Instruments* — Neville H. Fletcher & Thomas D. Rossing, Springer 1998, supports violin/viola/cello/bass corpus A0/B1 modes and spectral rolloff.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
