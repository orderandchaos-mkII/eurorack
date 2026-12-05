# Orchestral Brass (orch-brass)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`)
- **Acoustic & DSP references**:
  - Neville H. Fletcher & Thomas D. Rossing, *The Physics of Musical Instruments* (Springer, 1998): lip-valve nonlinearity, brass bell cutoff frequency (radiation impedance high-pass / bore low-pass), and brassiness spectral bloom under high blowing pressure (nonlinear wave steepening).
  - Julius O. Smith III, *Physical Audio Signal Processing* — Brass Instruments (CCRMA, 2010): bell flare transmission and dynamic brightness coupling to blowing pressure.
  - John M. Chowning, *The Synthesis of Complex Audio Spectra by Means of Frequency Modulation* (JAES, 1973): classic brass attack-coupled harmonic index envelope (brightness blooms slightly slower than amplitude on French horn and brass swells).
  - Perry R. Cook & Gary P. Scavone, *STK `Brass.cpp`* (1995–2023): lip resonance, breath pressure envelope, and gentle pitch scoop on attack.

## Specifications

### Panel Contract

- **Module ID**: `orch-brass`
- **Display Name**: `BRASS`
- **Plugin**: `orchestra`
- **Category**: `voice` (plugin sub-header `ORCHESTRA`)
- **HP**: `8`
- **Color Token**: `module-color-five`

Knobs (6):
- `pitch` (0..1, default `0.40`): base pitch across 3 octaves relative to instrument register.
- `breath` (0..1, default `0.60`): blowing pressure driving nonlinear harmonic bloom (cuivré brassiness).
- `flare` (0..1, default `0.50`): bell flare cutoff brightness and brass formant presence.
- `attack` (0..1, default `0.35`): brass lip-onset swell time (`15 ms` to `900 ms`) with subtle pitch-scoop stabilization.
- `ensemble` (0..1, default `0.45`): 3-player brass section detuning and stereo stage spread.
- `release` (0..1, default `0.35`): release time (`40 ms` to `2.2 s`).

Switch (1):
- `inst` (`0=HN`, `1=TP`, `2=TB`, `3=TU`, default `0`): French Horn (`F2`), Trumpet (`C4`), Trombone (`F2`), Tuba (`C1`) register and bell formant tuning.

Inputs (4):
- `vOct` (`cv`, -5..+5 V, normal 0 V): 1 V/octave pitch CV.
- `gate` (`gate`, 0..10 V, normal 0 V): brass gate (`>= 1.0 V`).
- `breathCV` (`cv`, -5..+5 V, normal 0 V): bipolar blowing pressure / expression CV.
- `flareCV` (`cv`, -5..+5 V, normal 0 V): bipolar bell brightness CV.

Outputs (2):
- `outL` (`audio`, ±5 V)
- `outR` (`audio`, ±5 V)

LEDs (1):
- `active`: tracks brass envelope level.

### Voltage & Reset Contract

- Audio bounded within `±5.0 V`, DC-blocked.
- Gate `>= 1.0 V` triggers amplitude + lagged brass-bloom envelope and subtle ~18-cent lip-settling pitch scoop.
- `reset()` clears phases, envelopes, SVF bell filters, DC blockers, buffers, and LED.

## DSP Implementation Plan

- **Model**: 3-voice stereo brass section using PolyBLEP sawtooth + brass-phase-shaped harmonic exciter driven into an asymmetric lip-reed saturator (`tanh`), filtered by a dynamic 2-pole resonant bell SVF whose cutoff tracks pitch and a lagged breath-bloom envelope (capturing the unmistakable French horn / orchestral brass crescendo brightness curve), plus an instrument-specific bell resonance peak.
- **Sample-rate invariance**: All envelope rates, pitch-scoop decay, and SVF/peaking filters computed from `sampleRate()`.

## Test Targets

- Silent idle when `gate == 0 V`; finite stereo output within `±5 V` when `gate >= 1 V`.
- `1 V/oct` pitch accuracy across octaves.
- `inst` switch changes register and spectral balance (`TU` lowest/darkest, `TP` highest/brightest).
- Raising `breath` / `breathCV` and `flare` / `flareCV` measurably increases upper harmonic energy.
- `reset()` returns state and outputs to `0 V`; clean across `44.1 / 48 / 96 kHz`.

## Sources

- [Brass Instruments — Physical Audio Signal Processing](https://ccrma.stanford.edu/~jos/pasp/Brass_Instruments.html) — Julius O. Smith III, CCRMA, supports lip-valve excitation and bell radiation filtering.
- [The Synthesis of Complex Audio Spectra by Means of Frequency Modulation](https://doi.org/10.17743/jaes.1973.0001) — John M. Chowning, JAES 1973, supports dynamic brightness bloom lagging amplitude onset.
- [STK Brass.cpp](https://github.com/thestk/stk/blob/master/src/Brass.cpp) — Cook & Scavone, supports breath pressure and attack pitch scoop.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
