# Concert Hall Reverb (orch-hall)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`)
- **Acoustic & DSP references**:
  - Jean-Marc Jot & Antoine Chaigne, *Digital Delay Networks for Designing Artificial Reverberators* (AES 90th Convention, 1991): lossless unitary Feedback Delay Network (FDN) with Hadamard mixing matrix and frequency-dependent absorptive damping filters.
  - Jon Dattorro, *Effect Design Part 1: Reverberator and Other Filters* (JAES, 1997): input diffusion allpasses and subtle delay-line modulation to eliminate metallic ringing in long concert-hall tails.
  - Leo Beranek, *Concert Halls and Opera Houses* (Springer, 2nd ed., 2004): Musikverein / Symphony Hall acoustics — early lateral reflections (`15–65 ms`) establishing stage depth and envelopment before the diffuse reverberant tail (`RT60` `1.2–4.5 s`).

## Specifications

### Panel Contract

- **Module ID**: `orch-hall`
- **Display Name**: `HALL`
- **Plugin**: `orchestra`
- **Category**: `effect` (plugin sub-header `ORCHESTRA`)
- **HP**: `6`
- **Color Token**: `module-color-nine`

Knobs (5):
- `size` (0..1, default `0.65`): room dimensions from intimate chamber hall to grand symphony hall.
- `decay` (0..1, default `0.60`): reverberation `RT60` (`0.6 s` to `8.0 s`, strictly bounded `< 1.0` loop gain).
- `damp` (0..1, default `0.45`): air and audience high-frequency absorption (`1.2 kHz` warm hall to `12 kHz` bright stone hall).
- `stage` (0..1, default `0.40`): stage position — balances early lateral reflections and pre-delay (`5 ms` front-row directness to `45 ms` rear-hall immersion).
- `mix` (0..1, default `0.40`): equal-power dry/wet blend.

Inputs (4):
- `inL` (`audio`, ±5 V, normal 0 V): left audio input (normalled to `inR` when `inR` is silent/unpatched so mono voices bloom into full stereo!).
- `inR` (`audio`, ±5 V, normal 0 V): right audio input.
- `decayCV` (`cv`, -5..+5 V, normal 0 V): bipolar decay time modulation.
- `mixCV` (`cv`, -5..+5 V, normal 0 V): bipolar wet/dry mix modulation.

Outputs (2):
- `outL` (`audio`, ±5 V)
- `outR` (`audio`, ±5 V)

LEDs (1):
- `active`: tracks wet hall tail energy.

### Voltage & Reset Contract

- Stereo outputs bounded within `±5.0 V`, DC-blocked.
- Unity dry level at `mix = 0.0`; smooth wet tail with zero metallic buildup or runaway feedback at `decay = 1.0`.
- `reset()` clears pre-delay, early-reflection taps, all 4 FDN delay lines, diffusion allpasses, damping filters, DC blockers, buffers, and LED.

## DSP Implementation Plan

- **Model**: Stereo Concert Hall processor:
  1. **Pre-delay + lateral early reflections**: 6 stereo-crossed reflection taps (`11, 19, 27, 37, 49, 61 ms` scaled by `size` and `stage`) providing instant acoustic stage placement.
  2. **4-channel Hadamard FDN**: mutually prime delay lengths scaled by `sampleRate()` and `size` (`29.7, 37.1, 43.9, 53.3 ms` base), with gentle quadrature sine delay modulation (`±0.4 ms` at `0.3–0.5 Hz`) to prevent metallic modes, per-line one-pole HF damping (`damp`), and orthogonal Hadamard feedback matrix (`0.5 * H4`) guaranteeing unconditional stability.
  3. **Equal-power stereo wet/dry mix** + soft limiting.
- **Zero RT allocations**: All delay buffers pre-allocated in constructor / `onSampleRateChanged()`.

## Test Targets

- Silent input stays silent; impulse response decays smoothly without NaN or runaway gain even at `decay = 1.0`.
- `mix = 0.0` passes dry stereo input cleanly; `mix = 1.0` outputs pure hall reflections/tail.
- Mono input on `inL` produces wide decorrelated stereo tail on `outL` and `outR`.
- Higher `decay` / `decayCV` measurably extends tail RMS; higher `damp` lowers tail high-frequency energy.
- `reset()` immediately clears the reverberant tail; invariant across `44.1 / 48 / 96 kHz`.

## Sources

- *Digital Delay Networks for Designing Artificial Reverberators* — Jot & Chaigne, AES 1991, supports unitary Hadamard FDN and per-delay absorptive damping.
- *Effect Design Part 1: Reverberator and Other Filters* — Jon Dattorro, JAES 1997, supports modulated reverb delay lines and input diffusion.
- *Concert Halls and Opera Houses* — Leo Beranek, Springer 2004, supports early lateral reflection timing and symphony hall `RT60` ranges.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
