# Eurorack

A native C++ and Qt Quick modular synthesizer and Eurorack emulator for Omarchy, ported from [eurorack-js](https://github.com/OrderAndCh4oS/eurorack-js).

![Eurorack](screenshot.png)

## Features

- **Studio-Grade Audio Engine**: Native PipeWire real-time streaming (`libpipewire-0.3`, lock-free audio callback, 48 kHz / 96 kHz selectable, 64-bit internal DSP mix bus with per-sample smoothing and soft-knee headroom limiter), live DSP load & XRun telemetry, and MPRIS2 hardware media-key (`XF86AudioPlay`) transport control.
- **Industrial Eurorack Interface**: Faithfully reproduces the `eurorack-js` industrial factory layout (top transport & rack toolbar, searchable 184 px module sidebar with accent stripe, multi-row 84 HP rack rails, flush panels, rotary knobs, 3.5 mm jacks, catenary patch cables, multi-selection with `Ctrl`/`Shift`-click and `Ctrl+C`/`Ctrl+V` copy-paste, and drag-and-drop reordering) while following Omarchy's live theme (`colors.toml`, light/dark mode, Hyprland rounding) and desktop language.
- **Diagnostics, Voltage Probe & Native Audio Analysis**: Live hovered-socket voltage/frequency probe (`V`), rack connection analyzer drawer (`D`), and native C++ stereo Audio Analysis drawer (`I` — peak, RMS, crest, DC offset, stereo correlation/width, ITU-R BS.1770 K-weighted LUFS, and 2048-pt Welch FFT spectrum).
- **Local Desktop MCP Server**: Built-in JSON-RPC 2.0 MCP server over `$XDG_RUNTIME_DIR/eurorack.sock` with a stdio CLI bridge (`eurorack --mcp`), exposing all 11 live tools (`get_rack`, `describe_modules`, `validate_script`, `apply_draft`, `map_midi_cc`, `perform_controls`, `debug_rack`, `measure_audio`, `present_step`, `edit_gate_velocity`, `edit_spacer`) with live activity logging.
- **Plugin-First Module Architecture**: Every built-in and external module registers atomically through `eurorack::PluginRegistry` with strict voltage, port (`octo-link` trunk support), and parameter contract validation. External shared-library plugins (`eurorack_plugin_manifest_v1`) are loaded from `~/.local/share/eurorack/plugins`.
- **Core Modules (`core` plugin — 94 modules, full `eurorack-js` core parity)**:
  - **MIDI & Clocks**: `MIDI-CV`, `MIDI-4`, `MIDI-CC`, `MIDI-CLK`, `MIDI-DRUM`, `MIDI-OUT`, `CLK`, `DIV`, `SWING`, `BURST`, `GATE DLY`, `CASCADE`
  - **Sequencers**: `SEQ`, `ARP`, `EUCLID`, `TURING`, `SEQ SW`, `PROB SEQ`, `GATE SEQ` (interactive 4×16 velocity grid), `CHANGES`, `REFRAIN`, `QUANT` (16 scales + change trigger)
  - **Voices, Sources & Drums**: `VCO`, `NSE`, `WAVETABLE`, `COMPLEX`, `ENSEMBLE`, `PLUCK`, `DRONE`, `KICK`, `BD9`, `SNARE`, `SNARE PRO`, `HAT`, `CLAP`, `ANVIL`, `FOLD PERC`, `SLICE`
  - **Filters**: `VCF`, `ANALOG VCF`, `DJ FILT`, `LPG`, `FORMANT`, `RESBANK`
  - **Modulation**: `ADSR`, `LFO`, `Quad LFO`, `OCHD` (8 organic LFOs), `RND`, `ENVF`, `FUNC`, `CHAOS`, `CMP2`
  - **Effects & Dynamics**: `FOLD`, `SAT`, `WARM`, `CRUSH`, `STRIP`, `TGATE`, `COMP`, `DLY`, `TAPE`, `CHORUS`, `PHASER`, `FLANGER`, `VERB`, `SHIMMER`, `LOOP`, `GRANULITA`, `VOCODER`
  - **Utilities, Routing & Analyzers**: `VCA`, `MIX`, `ATTN`, `SLEW`, `MULT`, `MUTES`, `S+H`, `LOGIC`, `PWM`, `RING`, `MATRIX`, `OCTO TX` / `OCTO RX` (8-lane zero-latency trunk routing), `DB`, `SCOPE` (dual-channel Y-T / Split / X-Y), `SPECTRUM`, `SPECTRO` (scrolling waterfall), `PLOT`, `PITCH`, `JOY` (interactive X/Y pad + gate buttons), `CV REC`, `REC` (24-bit stereo WAV recording via `libsndfile` to `~/Music/Eurorack/`), `SPACER`, `OUT`
- **Factory Patches**: 6 built-in patches (`Starter Patch`, `Ambient Swell`, `Acid Bass`, `Dual Voice`, `Empty Rack`, and `Studio Showcase` demonstrating live Scope, Spectrum, Joystick, DB metering, Shimmer, LPG, Analog VCF, Turing, Euclid, and Quant).
- **ALSA MIDI In/Out & MIDI Learn**: Event-driven ALSA Sequencer input & output (`libasound`) with port selection, MIDI Clock sync, C4–C5 test keyboard (`M`), and one-click MIDI CC Learn on any knob, persisted inside Patch Schema v3 `.json` and `.midi(...)` Patch Script definitions.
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
| `V` | Toggle hovered-socket voltage probe |
| `D` | Toggle Connections diagnostic drawer |
| `I` | Toggle Audio Analysis & MCP Activity drawer |
| `Ctrl+\`` | Toggle patch code workbench |
| `Ctrl+Enter` | Apply patch code |
| `Ctrl+C` / `Ctrl+V` | Copy / paste selected modules & internal cables |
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
