# Concert Harp (orch-harp)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`)
- **Acoustic & DSP references**:
  - Kevin Karplus & Alex Strong, *Digital Synthesis of Plucked-String and Drum Timbres* (Computer Music Journal, 1983).
  - David A. Jaffe & Julius O. Smith III, *Extensions of the Karplus-Strong Plucked-String Algorithm* (Computer Music Journal, 1983): fractional delay tuning, pick-position comb filtering, and dynamic brightness damping.
  - Neville H. Fletcher & Thomas D. Rossing, *The Physics of Musical Instruments* (Springer, 1998): concert harp soundboard resonance (broad warm mid-bass bloom ~`180–450 Hz`) and overlapping sympathetic string sustain across arpeggios and glissandi.

## Specifications

### Panel Contract

- **Module ID**: `orch-harp`
- **Display Name**: `HARP`
- **Plugin**: `orchestra`
- **Category**: `voice` (plugin sub-header `ORCHESTRA`)
- **HP**: `6`
- **Color Token**: `module-color-four`

Knobs (4):
- `pitch` (0..1, default `0.45`): base pitch across 4 octaves (`C2` to `C6`).
- `decay` (0..1, default `0.65`): harp string sustain time (`0.15 s` to `8.0 s`, bounded strictly `< 1.0` loop gain).
- `damp` (0..1, default `0.55`): string warmth/brightness (gut-like warm lows to crisp upper wire strings).
- `body` (0..1, default `0.50`): spruce soundboard warmth and stereo sympathetic resonance spread.

Button (1):
- `pluck` (momentary): manual pluck audition button.

Inputs (3):
- `trig` (`trigger`, 0..10 V, normal 0 V): rising edge (`>= 1.0 V`) plucks next voice in 4-voice polyphonic round-robin pool.
- `vOct` (`cv`, -5..+5 V, normal 0 V): 1 V/octave pitch CV sampled at pluck time per string so glissandi ring into rich chords!
- `dampCV` (`cv`, -5..+5 V, normal 0 V): bipolar brightness/damping modulation.

Outputs (2):
- `outL` (`audio`, ±5 V)
- `outR` (`audio`, ±5 V)

LEDs (1):
- `active`: tracks summed output amplitude.

### Voltage & Reset Contract

- Stereo audio outputs bounded within `±5.0 V`, DC-blocked.
- 4-voice polyphony with gentle stereo panning across strings (lower notes slightly left, upper notes slightly right, scaled by `body`).
- `reset()` clears all 4 waveguide delay lines, damping filters, soundboard resonators, trigger latch, buffers, and LED.

## DSP Implementation Plan

- **Model**: 4-voice Extended Karplus-Strong stereo harp:
  - Pre-allocated delay lines (`4096` samples per voice, safely supporting down to `25 Hz` even at `96 kHz` with zero RT allocations).
  - Plucked finger excitation: warm low-passed noise burst shaped with a finger-pluck position comb (soft round fundamental, gentle upper overtones).
  - Sample-rate-invariant one-pole loop damping and `RT60`-derived loop gain `g = 10^(-3 / (rt60 * f0))` clamped `<= 0.9994`.
  - Shared spruce soundboard body shelf/peak filter (`260 Hz` warmth + `1.8 kHz` air) mixed by `body`.

## Test Targets

- Silent idle without trigger; stereo output within `±5 V` when triggered.
- 4-voice overlapping polyphony sustains chords without clicking or clipping.
- `1 V/oct` pitch tracking doubles frequency at `+1 V`.
- Higher `damp` / positive `dampCV` brightens spectrum; higher `decay` lengthens ring time.
- `reset()` clears all delay buffers and outputs; finite across `44.1 / 48 / 96 kHz`.

## Sources

- [The Extended Karplus-Strong Algorithm](https://ccrma.stanford.edu/~jos/pasp/Extended_Karplus_Strong_Algorithm.html) — Julius O. Smith III, CCRMA, supports waveguide string synthesis, pick-position comb, and damping.
- *Extensions of the Karplus-Strong Plucked-String Algorithm* — Jaffe & Smith, CMJ 1983, supports fractional delay and decay scaling.
- *The Physics of Musical Instruments* — Fletcher & Rossing, Springer 1998, supports concert harp soundboard coupling and gut/wire string decay.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
