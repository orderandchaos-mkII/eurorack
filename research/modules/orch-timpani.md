# Orchestral Timpani (orch-timpani)

## Acoustic & Hardware Reference

- **Plugin**: `orchestra` (`plugins/orchestra/`)
- **Acoustic & DSP references**:
  - Thomas D. Rossing, *Acoustics of Timpani* (Physics Today, 1982) & Fletcher & Rossing, *The Physics of Musical Instruments* (Springer, 1998): air loading by the copper kettle shifts the preferred circular membrane modes `(1,1), (2,1), (3,1), (4,1), (5,1)` into near-harmonic pitched ratios `1.00 : 1.50 : 1.98 : 2.44 : 2.91` (giving timpani its unmistakable pitched fundamental + fifth + octave partials) while the `(0,1)` axisymmetric mode decays quickly as the low "thump".
  - Jean-Marie Adrien, *The Missing Link: Modal Synthesis* (MIT Press, 1991): parallel damped 2-pole modal resonator bank driven by a mallet contact impulse.
  - Pitch drop on loud strikes: membrane tension momentarily rises under large displacement, causing a brief downward pitch bend (`~2–6%`) during the first `40–90 ms`.

## Specifications

### Panel Contract

- **Module ID**: `orch-timpani`
- **Display Name**: `TIMPANI`
- **Plugin**: `orchestra`
- **Category**: `voice` (plugin sub-header `ORCHESTRA`)
- **HP**: `6`
- **Color Token**: `module-color-seven`

Knobs (5):
- `pitch` (0..1, default `0.35`): pedal tuning (`55 Hz` A1 to `220 Hz` A3 — covers full orchestral 32" to 20" timpani set).
- `decay` (0..1, default `0.60`): head ring duration (`0.18 s` to `4.5 s`).
- `mallet` (0..1, default `0.45`): mallet felt-to-wood hardness (shapes contact impulse width and upper modal excitation).
- `tension` (0..1, default `0.40`): strike tension pitch-drop depth on loud hits.
- `kettle` (0..1, default `0.50`): copper bowl low-end air-cavity body bloom (`(0,1)` thump + bowl resonance).

Button (1):
- `strike` (momentary): manual strike audition button.

Inputs (4):
- `trig` (`trigger`, 0..10 V, normal 0 V): rising edge (`>= 1.0 V`) strikes the drum.
- `vOct` (`cv`, -5..+5 V, normal 0 V): pedal 1 V/octave pitch CV (tracked live even during ring, enabling authentic timpani pedal glissandi!).
- `accent` (`cv`, 0..10 V, normal 5 V): strike velocity (`0..10 V` scales mallet energy and tension pitch bend).
- `damp` (`gate`, 0..10 V, normal 0 V): hand-muffler damping (`>= 1.0 V` rapidly damps all membrane modes).

Outputs (1):
- `out` (`audio`, ±5 V)

LEDs (1):
- `hit`: flashes on strike and decays with membrane energy.

### Voltage & Reset Contract

- Audio bounded within `±5.0 V`, DC-blocked.
- Rising trigger `>= 1.0 V` (or `strike` button) excites the modal bank; sustained high trigger does not retrigger until low.
- Active `damp >= 1.0 V` shortens modal decay time constant to ~`35 ms` (realistic hand dampening).
- `reset()` clears all modal resonator states, strike exciter, pitch-drop envelope, trigger latch, buffers, and LED.

## DSP Implementation Plan

- **Model**: 6-mode damped sinusoidal/resonant modal bank:
  - Mode 0: `(0,1)` kettle thump at `0.84 × f0` (fast decay, controlled by `kettle`).
  - Modes 1–5: pitched membrane modes at `1.00, 1.50, 1.98, 2.44, 2.91 × f0` with progressively shorter decay times for higher modes.
  - Mallet exciter: short shaped raised-cosine + lowpassed noise contact burst (`1.5–10 ms` controlled by `mallet`) so soft felt mallets emphasize low modes and hard wooden sticks excite upper modes.
  - Real-time pedal tracking: `vOct` smoothly updates modal frequencies during ring for authentic timpani glissandi.

## Test Targets

- Silent idle without triggers; finite output within `±5 V` on strike.
- Trigger rising-edge detection (sustained high does not retrigger).
- `vOct` pedal tracking changes pitch during sustained ring (`+1 V` doubles frequency).
- `damp >= 1 V` rapidly reduces RMS compared to undamped ring.
- Higher `mallet` increases high-frequency transient energy; `reset()` zeroes all state; stable across `44.1 / 48 / 96 kHz`.

## Sources

- *The Acoustics of Timpani* — Thomas D. Rossing, Physics Today / Springer, supports air-loaded modal ratios `1.0 : 1.50 : 1.98 : 2.44 : 2.91` and `(0,1)` damping.
- *The Missing Link: Modal Synthesis* — Jean-Marie Adrien, Representations of Musical Signals, MIT Press 1991, supports modal bank architecture.
- *The Physics of Musical Instruments* — Fletcher & Rossing, Springer 1998, supports mallet contact duration and tension pitch bend.

## DSP Audit (2026-12-05)

- **Runtime matrix**: Verified at 44.1, 48, and 96 kHz (`128`-sample blocks) in `EurorackTests::orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp()` via external shared-library loading (`libeurorack_orchestra.so`).
- **Contracts**: Bounded `±5 V` finite outputs, zero `NaN`/`Inf`, clean `reset()`, proportional HP fit verified with zero cropped sockets, and Danish (`da`) plugin translation catalog verified live in `Translator`.
- **Sidebar placement**: Grouped under standard functional category (`voice` / `effect`) beneath the `ORCHESTRA` plugin sub-header.
