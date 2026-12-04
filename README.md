# Eurorack

A native C++ and Qt Quick modular synthesizer and Eurorack emulator for Omarchy, ported from [eurorack-js](https://github.com/OrderAndCh4oS/eurorack-js).

![Eurorack](screenshot.png)

## Features

- **Industrial Eurorack Interface**: Faithfully reproduces the `eurorack-js` industrial factory layout (top transport & rack toolbar, 180 px module sidebar with accent stripe, multi-row 84 HP rack rails, flush panels, rotary knobs, 3.5 mm jacks, and catenary patch cables) while following Omarchy's live theme (`colors.toml`, light/dark mode, Hyprland rounding) and desktop language.
- **Plugin-First Module Architecture**: Every built-in and external module registers atomically through `eurorack::PluginRegistry` with strict voltage, port, and parameter contract validation. External shared-library plugins (`eurorack_plugin_manifest_v1`) are loaded from `~/.local/share/eurorack/plugins`.
- **Core Modules (`core` plugin)**:
  - **MIDI-CV** (3 HP) — Monophonic ALSA MIDI to 1 V/Oct Pitch, Gate (with 5 ms retrigger), Velocity, and Mod Wheel CV with last-note priority, legato, transpose, and pitch bend
  - **CLK** (2 HP) — Exponential voltage-controlled clock generator (0.1 Hz–10 kHz)
  - **SEQ** (4 HP) — 8-step analog CV/Gate sequencer with per-step gates, length, range, and 8 direction modes
  - **VCO** (3 HP) — PolyBLEP analog oscillator (Triangle, Saw, Pulse ±5 V) with V/Oct, FM, PWM, Sync, and glide
  - **VCF** (4 HP) — 24 dB/oct transistor ladder filter (LP, BP, HP) with self-oscillating resonance and CV modulation
  - **ADSR** (4 HP) — 4-stage envelope generator (Env, Inv, EOC) with per-stage CV modulation
  - **VCA** (4 HP) — Dual DC-coupled linear VCA with smoothed CV and peak LEDs
  - **OUT** (3 HP) — Stereo audio output sink with master volume and L/R peak meters
- **ALSA MIDI & MIDI Learn**: Event-driven ALSA Sequencer input (`libasound`) with port selection, C4–C5 test keyboard (`M`), and one-click MIDI CC Learn on any knob, persisted inside Patch Schema v3 `.json` and `.midi(...)` Patch Script definitions.
- **Patch Code Interoperability**: Built-in **Patch Code Workbench** (`Ctrl+\``) parses, evaluates, and exports canonical `eurorack-js` JavaScript Patch Script (`patch().module(...).connect(...).midi(...)`) and Patch Schema v3 `.json` files so patches share seamlessly between this desktop app and [eurorackjs.orderandchaos.xyz](https://eurorackjs.orderandchaos.xyz/).

## Keyboard Shortcuts

| Key | Action |
|---|---|
| `Space` | Start or stop audio |
| `R` | Reset clocks and envelopes |
| `A` | Add a module |
| `P` | Switch or save patch |
| `M` | MIDI input setup & test keys |
| `G` | Show loaded plugins |
| `C` | Dim or show patch cables |
| `Ctrl+\`` | Toggle patch code workbench |
| `Ctrl+Enter` | Apply patch code |
| `[` / `]` | Move selected module left / right |
| `Del` / `Backspace` | Remove selected module |
| `Ctrl+Z` / `Ctrl+Shift+Z` | Undo / Redo |
| `Ctrl+O` / `Ctrl+S` | Open or save patch file (`.json` or `.js`) |
| `?` | Show or hide shortcuts |
| `Q` | Quit |

## Build and Test

```bash
./bin/build
./bin/test
cmake --install build --prefix ~/.local
```

## License

MIT — see [LICENSE](LICENSE).
