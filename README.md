# hururack — a PipeWire audio plugin rack

One virtual sink whose PipeWire `filter-chain` graph is an ordered chain of
LADSPA plugins, so all system audio can run through our own plugins (hurusat,
flexeq, speechfit) and anyone else's LADSPA plugins:

```
apps -> rack.sink -> [slot 0] -> [slot 1] -> ... -> hardware sink
```

```
make
make install                # hururack + hururack-ctl -> ~/.local/bin, seeds rack.conf
hururack-ctl init           # default rack: hurusat_sat, flexeq_eq (if not yet present)
hururack-ctl available      # stereo LADSPA plugins found on this machine
hururack-ctl add amp_stereo
hururack-ctl list
hururack-ctl on             # writes 90-hururack-sink.conf, restarts PipeWire (~2 s)
hururack-ctl off            # revert
bash bin/check-all        # rack_check + ctl-check + chain-check (make check)
bash bin/gui-test           # Qt tests + offscreen window render
```

## How it works

- **State** `~/.config/hururack/rack.conf` (or `$HURURACK_RACK`):

  ```
  slot = hurusat_sat "/var/home/dan/.local/lib/ladspa/hurusat.so"
  control = 0 0
  slot = flexeq_eq "/home/.../.local/lib/ladspa/flexeq.so"
  control = 0 0
  ```

  `control = INDEX VALUE` lines belong to the preceding slot; control indices
  are the LADSPA control ordinals (what PipeWire numbers controls in
  `control = { N = v }`), not port indices. A `generator = 1` line under a
  slot marks a sound-producing plugin: the emitted chain then stays
  non-passive so it runs with no input (set it with `add --generator`;
  labels ending in `_synth` imply it for older state files).
- **Scanner** (`src/hururack_scan.c`): walks `~/.local/lib/ladspa`, `~/.ladspa`,
  `$LADSPA_PATH`, `/usr/local/lib/ladspa`, `/usr/lib64/ladspa`, `/usr/lib/ladspa`;
  `dlopen`s every `.so` and reads descriptors. Only labels with 2 audio inputs
  and 2 outputs are offered (stereo plugins); port names are taken from the
  descriptor, so a plugin with interleaved L/R ports like `amp_stereo`
  ("Input (Left)", "Input (Right)") chains fine.
- **Emitter** (`src/hururack_emit.c`): one `libpipewire-module-filter-chain`
  module, node per slot (`s0`, `s1`, …), `links = [ { output = "s0:Output L"
  input = "s1:Input L" } … ]` between consecutive slots, graph `inputs` from
  slot 0 and `outputs` from the last slot, `node.name = "rack.sink"` capture
  (Audio/Sink, FL FR, passive), playback to the recorded hardware sink. Control
  values come from state, falling back to LADSPA default hints (SAMPLE_RATE
  hints scaled at 48 kHz).
- **`hururack-ctl`**: `on|off|use|unuse|retarget|reload|status` with the same
  restart recipe as the other chains (reset-failed, 2.1 s cadence floor, verify
  all three systemd units active), plus `init|list|available|add|remove|move|set`.
  `on` refuses while an individual sink chain config (`90-hurusat-sink.conf`,
  `90-flexeq-sink.conf`, `90-speechfit-sink.conf`) is present — rack is the one
  sink chain. `HURURACK_CTL_DRYRUN=1` exercises everything without touching the
  session.
- **Live edits vs restarts**: the filter graph is static in the PipeWire config,
  so `add`/`remove`/`move`/`set` rewrite `90-hururack-sink.conf` and restart
  PipeWire when the chain is installed (~2 s silence). Our own plugins keep
  their presets in their own shared mmap files: editing in `hurusat-gui` or
  `flexeq-gui` stays live and click-free, no rack restart. Generic LADSPA
  controls only take effect on the next reload/restart.

## Window (`hururack-gui`)

```
bin/gui-build               # builds in the Qt image (host has no Qt6 -devel)
bin/gui-test                # ctest + offscreen render smoke shot
make install-gui            # hururack-gui -> ~/.local/bin, desktop entry + icon
hururack-gui                # the window (raises the running one)
hururack-gui --status
```

- **Add bar**: scanned stereo LADSPA catalog (ComboBox) + `add`.
- **Slot cards**: `#n`, label, plugin name; `edit` (starts hurusat-gui /
  flexeq-gui / speechfit-gui / huruverb-gui when that plugin is in the rack;
  hurusat, flexeq and huruverb edits go live through their shared mmap,
  speechfit-gui writes the slot's controls + reloads the rack), `↑`/`↓` reorder, `remove`; one slider per LADSPA control, with
  log or integer handling from the range hints and text readout.
- **Footer**: `chain: on/off` button (runs `hururack-ctl on|off` asynchronously,
  polls `status` every 3 s), `apply (restart)` when a generic control was
  changed while the chain is live (runs `hururack-ctl reload`), chain state
  indicator, status line. Structural edits while live (add/remove/move) reload
  automatically.
- `--demo` renders 3 slots in memory without touching the state file.

## Verification (`make check`)

- `tools/rack_check` (45 checks, +5 with the fixture): catalog scans our plugins and system LADSPAs,
  sorted, stereo-only, reads hurusat's port names and Bypass default; state
  add/save/reload/move/set round-trip, atomic save, strict load (non-finite
  and duplicate control lines, unreadable file); emitted config has node names `s0/s1`,
  correct `links`, graph inputs/outputs, stored control values, `nofail` sink
  block, target; one-slot chain has no `links`; empty rack and missing plugin
  fail with named errors. With `$HURURACK_FIXTURE_SO` (built by `make check`
  from `tests/fixture_ladspa.c`): interleaved ports, awkward port names are
  escaped in the emitted config, unbounded-control ranges synthesized.
- `bin/ctl-check` (dry run, throwaway HOME): init seeds hurusat+flexeq;
  available includes a system plugin; add off-chain stores state without
  restart; `on` writes a 3-node linked config with target; set/move/remove
  rewrite the config and restart only when live; reload/use/unuse/off;
  refuses while an individual sink chain exists; refuses an empty rack;
  `--no-restart`; unknown option.
- `bin/chain-check`: private PipeWire host (own runtime dir) with the emitted
  5-node chain `hurusat_sat -> flexeq_eq -> speechfit_stereo -> huruverb_reverb -> amp_stereo`:
  every control accepted (incl. speechfit's 19 controls up to port 22
  "Sample Rate"), descriptors and port names mapped (including amp_stereo's
  interleaved "Input (Left)/(Right)" and Gain control), graph logs all six
  `linking s0:… -> s1:… -> s2:… -> s3:…` links, no unexpected host errors.
- `bin/gui-test`: model tests (catalog + add, generic control edit written to
  state, reorder/remove, demo does not write state, chain toggle + dirty/apply
  against a fake `hururack-ctl`), QML wiring (controls present, clicking remove
  drops a slot), offscreen render.

## Limits (v1)

- Applying edits restarts PipeWire (~2 s): add/remove/reorder and generic
  control changes are batched behind `apply (restart)` in the window.
- Controls of third-party plugins are stored in `rack.conf` and emitted into
  the config; only plugins with their own shared-mmap bridge (hurusat,
  flexeq, huruverb) are live without restart. speechfit edits rewrite the
  slot's controls and take effect on the next apply.

## Installing / uninstalling

- CLI + ctl: `make install` (`PREFIX`/`DESTDIR` honored; ctl finds the
  `hururack` binary next to itself, then on `PATH`).
- GUI: `make install-gui`, or from the CMake build,
  `cmake --install build` (binary, desktop entry, icon; needs Qt6
  development files, or use `bin/gui-build`'s container).
- Uninstall: `hururack-ctl off`, then remove the installed files
  (`hururack`, `hururack-ctl`, `hururack-gui`, desktop entry, icon) and,
  if wanted, `~/.config/hururack/`, `~/.local/state/hururack/` and
  `~/.config/pipewire/pipewire.conf.d/90-hururack-sink.conf`.
- Mono-only LADSPA labels are not offered (stereo chain only).
- Up to 16 slots; latency is the sum of slot latencies. SR-scaled control
  defaults/bounds assume the graph rate from `$HURURACK_FS` (default
  48000) — set it to your PipeWire graph rate (e.g. 44100/96000) before
  adding slots with such controls.
- Rack replaces the per-app sinks; disable hurusat-ctl/flexeq-ctl chains first.
