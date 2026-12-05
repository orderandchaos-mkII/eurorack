# Eurorack

A native C++17 and Qt Quick modular synthesizer and Eurorack emulator for Omarchy, ported from [eurorack-js](https://github.com/OrderAndCh4oS/eurorack-js).

![Eurorack](screenshot.png)

## Features

- **Studio-Grade Audio Engine**: Native PipeWire real-time streaming (`libpipewire-0.3`, lock-free audio callback, 48 kHz / 96 kHz selectable, 64-bit internal DSP mix bus with per-sample smoothing and soft-knee headroom limiter), live DSP load & XRun telemetry, and MPRIS2 hardware media-key (`XF86AudioPlay`) transport control.
- **Industrial Eurorack Interface**: True proportional 84 HP rack layout (up to 16 stacked rows, edge-to-edge rails, analytical GPU `CurveRenderer` knobs/cables and `CurveTextRendering` silkscreen, multi-selection with `Ctrl`/`Shift`-click, `Ctrl+C`/`Ctrl+V` copy-paste, drag-and-drop reordering, and 6-print generative `SPACER` panels) following Omarchy's live theme (`colors.toml`, light/dark mode, Hyprland rounding) and desktop language.
- **Plugin-First Architecture & Orchestra Plugin Pack**: Every built-in and external module registers atomically through `eurorack::PluginRegistry` with strict voltage, port (`octo-link` trunk support), parameter, and translation catalog contracts (`eurorack_plugin_manifest_v1`). Ships with the first external shared-library plugin pack, **`Orchestra`** (`libeurorack_orchestra.so` — 7 acoustic-modeled orchestral modules grouped cleanly under standard sidebar categories with plugin sub-headers):
  - **Voices**: `STRINGS` (4-voice bowed string section: VN/VA/VC/CB), `BRASS` (Horn/Trumpet/Trombone/Tuba with lip-reed bloom), `WINDS` (Flute/Clarinet/Oboe bore models), `TIMPANI` (6-mode kettledrum with live pedal glissando & hand damp), `HARP` (4-voice stereo Extended Karplus-Strong), `CHOIR` (4-singer continuous A–E–I–O–U vocal-tract formants)
  - **Effects**: `HALL` (concert hall lateral early reflections + modulated 4-channel Hadamard FDN)
- **Core Modules (`core` plugin — 94 modules, full `eurorack-js` core parity)**:
  - **MIDI & Clocks**: `MIDI-CV`, `MIDI-4`, `MIDI-CC`, `MIDI-CLK`, `MIDI-DRUM`, `MIDI-OUT`, `CLK`, `DIV`, `SWING`, `BURST`, `GATE DLY`, `CASCADE`
  - **Sequencers**: `SEQ`, `ARP`, `EUCLID`, `TURING`, `SEQ SW`, `PROB SEQ`, `GATE SEQ` (interactive 4×16 velocity grid), `CHANGES`, `REFRAIN`, `QUANT` (16 scales + change trigger)
  - **Voices, Sources & Drums**: `VCO`, `NSE`, `WAVETABLE`, `COMPLEX`, `ENSEMBLE`, `PLUCK`, `DRONE`, `KICK`, `BD9`, `SNARE`, `SNARE PRO`, `HAT`, `CLAP`, `ANVIL`, `FOLD PERC`, `SLICE`
  - **Filters**: `VCF`, `ANALOG VCF`, `DJ FILT`, `LPG`, `FORMANT`, `RESBANK`
  - **Modulation**: `ADSR`, `LFO`, `Quad LFO`, `OCHD` (8 organic LFOs), `RND`, `ENVF`, `FUNC`, `CHAOS`, `CMP2`
  - **Effects & Dynamics**: `FOLD`, `SAT`, `WARM`, `CRUSH`, `STRIP`, `TGATE`, `COMP`, `DLY`, `TAPE`, `CHORUS`, `PHASER`, `FLANGER`, `VERB`, `SHIMMER`, `LOOP`, `GRANULITA`, `VOCODER`
  - **Utilities, Routing & Analyzers**: `VCA`, `MIX`, `ATTN`, `SLEW`, `MULT`, `MUTES`, `S+H`, `LOGIC`, `PWM`, `RING`, `MATRIX`, `OCTO TX` / `OCTO RX`, `DB`, `SCOPE`, `SPECTRUM`, `SPECTRO`, `PLOT`, `PITCH`, `JOY`, `CV REC`, `REC` (24-bit stereo WAV recording via `libsndfile` to `~/Music/Eurorack/`), `SPACER`, `OUT`
- **User Patch Libraries & 99 Built-in Patches**: Register any number of local folders in **Patches (`P`)** via the native XDG Desktop Portal folder picker (persisted atomically and watched live). Scoped tabs (`My Libraries`, `Featured`, `Module Demos`, `All`) keep your personal patch libraries cleanly separated from single-module demo patches.
- **Diagnostics, Voltage Probe & Native Audio Analysis**: Live hovered-socket voltage/frequency probe (`V`), rack connection analyzer drawer (`D`), and native C++ stereo Audio Analysis drawer (`I` — peak, RMS, crest, DC offset, stereo correlation/width, ITU-R BS.1770 K-weighted LUFS, and 2048-pt Welch FFT spectrum).
- **Local Desktop MCP Server & Headless CLI**: Built-in JSON-RPC 2.0 MCP server over `$XDG_RUNTIME_DIR/eurorack.sock` (`eurorack --mcp`) exposing 11 live tools, plus display-free CLI commands (`eurorack check <patch> [--json]`, `--help`, `--version`).
- **ALSA MIDI In/Out & MIDI Learn**: Event-driven ALSA Sequencer input & output (`libasound`) with port selection, MIDI Clock sync, C4–C5 test keyboard (`M`), and one-click MIDI CC Learn persisted in Patch Schema v3 `.json` and `.midi(...)` Patch Script definitions.
- **Patch Code Interoperability**: Built-in **Patch Code Workbench** (`Ctrl+\``) parses, evaluates, and exports canonical `eurorack-js` JavaScript Patch Script and Patch Schema v3 `.json` files.

## Keyboard Shortcuts

| Key | Action |
|---|---|
| `Space` | Start or stop audio |
| `R` | Reset clocks and envelopes |
| `A` | Quick-add a module |
| `P` | Open Patch Libraries & built-in patches |
| `M` | MIDI input setup & test keys |
| `G` | Show loaded plugins |
| `C` | Dim or show patch cables |
| `Ctrl+N` | Create a new empty rack |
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

## Build, Test, and CLI

```bash
./bin/build
./bin/test -V
cmake --install build --prefix ~/.local
eurorack check path/to/patch.json --json
```

## Module Research & Contributing

- **Research-first DSP**: Every module follows the cited specification and audit process in [AGENTS.md](AGENTS.md), [research/README.md](research/README.md), and [docs/creating-modules.md](docs/creating-modules.md).
- **Translations**: UI strings live in `src/i18n/en.json`. Copy to `src/i18n/<code>.json`, add to `src/resources.qrc` and `share/eurorack.desktop`, and run `./bin/test -V` to validate keys and placeholders automatically. External plugins can bundle their own inline or `<pluginId>.i18n/<code>.json` catalogs.

## License

MIT — see [LICENSE](LICENSE).
