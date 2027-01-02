# hururack — a PipeWire audio plugin rack

![hururack window](docs/screenshot.png)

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
hururack-ctl sources        # selectable inputs: mics, sink monitors, ...
hururack-ctl sinks          # selectable outputs
hururack-ctl input NAME     # tap that source through the rack (input system = default)
hururack-ctl output NAME    # play the rack to that sink
hururack-ctl bypass         # true bypass: straight to hardware, no restart (use = back in)
hururack-ctl bypass-slot N on|off  # toggle slot N's Bypass live (no restart, needs pwset)
hururack-ctl latency 256    # pin the graph quantum live (latency auto releases)
hururack-ctl rate 48000     # force the graph sample rate (rate auto releases)
hururack-ctl buffer 256     # pin the graph quantum (buffer auto releases)
hururack-ctl tempo 128      # master transport BPM (shared with generator slots)
hururack-ctl swing 0.1      # master transport swing 0..0.75
hururack-ctl play | stop    # start/pause the shared master clock (no restart)
hururack-ctl transport      # print bpm= swing= playing=
hururack-ctl off            # revert (removes the config, restarts PipeWire)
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
  non-passive so it runs with no input. Suite generators are marked
  automatically on `add` and on state load even without the line:
  labels ending in `_synth` (hurukey_synth, hurusynth_synth) plus the two whose labels carry
  no suffix — `autodrums` and `hurusampler`; use `add --generator` for any
  other generator plugin. Without the flag a generator slot sits in a
  passive chain, which PipeWire suspends while nothing feeds `rack.sink`, so
  the instrument is silent until some other audio happens to play.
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
  (Audio/Sink, FL FR, passive), playback to the recorded hardware sink. With
  a source input selected the capture instead taps that source
  (`target.object`, node `rack.capture`) and no virtual sink is presented.
  Both
  chain ends request `node.latency = "256/48000"` by default (~5.3 ms instead
  of PipeWire's 1024-frame default quantum; `$HURURACK_LATENCY` frames, `0`
  disables the request). Control values come from state, falling back to
  LADSPA default hints (SAMPLE_RATE hints scaled at 48 kHz).
- **`hururack-ctl`**: `on|off|use|unuse|bypass|bypass-slot|latency|retarget|output|input|sources|sinks|reload|status` with the same
  restart recipe as the other chains (reset-failed, 2.1 s cadence floor, verify
  all three systemd units active), plus `init|list|available|add|remove|move|set`.
  `bypass`/`use`/`unuse`, `bypass-slot` and `latency` never restart PipeWire
  (see below).
  `on` refuses while an individual sink chain config (`90-hurusat-sink.conf`,
  `90-flexeq-sink.conf`, `90-speechfit-sink.conf`) is present — rack is the one
  sink chain. `HURURACK_CTL_DRYRUN=1` exercises everything without touching the
  session.
- **Live edits vs restarts**: the filter graph is static in the PipeWire config,
  so `add`/`remove`/`move`/`set` rewrite `90-hururack-sink.conf` and restart
  PipeWire when the chain is installed (~2 s silence). Our own plugins keep
  their presets in their own shared mmap files: editing in `hurusat-gui`,
  `flexeq-gui`, or `huruverb-gui` stays live and click-free, no rack restart;
  `speechfit-gui` parameters publish live to the running plugin, while its
  rack.conf slot copy takes effect on the next apply. Per-slot Bypass is
  live through the `pwset` helper (`bypass-slot`) — see the next section.
  Generic LADSPA controls can also be applied live through `pwset`:
  `hururack-ctl set-live N CTRL VALUE` (the window's generic sliders use it
  automatically when `pwset` is available) — no restart; values stay stored
  in `rack.conf` first so a failed send falls back to apply/restart.
  Routing (in/out of the rack) and the graph quantum are live — see the next
  section.

## True bypass and latency

- **True bypass, no restart** (`hururack-ctl bypass`, or the window's
  `bypass:` button): makes the recorded hardware sink the default sink and
  moves every playing stream onto it *now*. No samples enter the filter
  graph — this is not a plugin's Bypass control, which still runs every
  node. The chain config stays installed but idle (its passive nodes get
  no input and do no work, unless a generator slot keeps the chain running
  for its own sound). `hururack-ctl use` (or `unuse` reversed) routes back
  the same instant way; `off` remains the full uninstall, with its restart.
  Streams a player pinned to `rack.sink` by name in another tool stay
  pinned there; the default-sink route and all unpinned streams go direct.
- **Per-slot Bypass, no restart** (`hururack-ctl bypass-slot N on|off`, or
  a slot card's `bypass:` button): flips that slot's own 0..1 `Bypass`
  control through the running filter-chain node's `SPA_PARAM_Props` params
  (`"s<N>:Bypass"`) using the small native `pwset` helper. The helper is a
  plain libpipewire client (no Qt/glib): it resolves the node by name —
  `rack.sink` in system mode, `rack.capture` in source mode — enumerates its
  current params and refuses an unknown key, so a bad name is an error rather
  than a silent no-op. It needs `pipewire-devel` headers at build time
  (`make` skips it with a note when they are absent); the runtime
  `libpipewire-0.3` is already in the image.
- **Generic controls live, no restart** (`hururack-ctl set-live N CTRL
  VALUE`, or a slot card's generic slider): resolves the control against the
  LADSPA descriptor (same clamping/name lookup as `set`), stores the value in
  `rack.conf`, then sends `"s<N>:<Control Name>"` through the same `pwset`
  helper — e.g. `amp_stereo`'s `s1:Gain`. Integer controls are sent as Prop
  ints, float controls always with a decimal point. `hururack-ctl set` keeps
  its rewrite/restart semantics for scripted edits; `set-live` never restarts
  PipeWire. When `pwset` is missing or the live send fails, the value is
  already stored and the window marks the chain dirty for `apply (restart)`.
- **Persistent low latency**: the emitted chain ends ask for
  `node.latency = "<frames>/<fs>"` (default `256/48000`, ~5.3 ms versus
  PipeWire's 1024-frame/21 ms default). Measured in a private-host A/B (five
  slots, null-sink monitor tap, feeder running): the live graph followed the
  request — the daemon logged `new quantum:1024->256`, and with
  `HURURACK_LATENCY=0` no quantum change at all. The *driver* still owns the
  quantum, and this has not been measured on the live ALSA/RAOP graph, so
  read it back when it matters: `pw-top`'s QUANT column, or
  `keep quantum:<n>` / `new quantum:` in the daemon's own log
  (`PIPEWIRE_DEBUG=4`). Tune the request with
  `HURURACK_LATENCY=512 hururack-ctl on` (re-emit) or disable it with
  `HURURACK_LATENCY=0`. Smaller is not free: every block must finish
  its DSP inside one quantum, so heavy chains (oversampling, convolution,
  many CPU-hungry slots) can xrun at 256 where 512/1024 would be clean.
- **Source-mode bypass needs the node id.** With an input selected there is
  no default-sink routing to move, so bypass mutes `rack.playback` by id.
  The id comes from `wpctl status -n` (then `wpctl inspect -n`, then
  `pw-dump` when it exists) — `wpctl inspect` takes an id only in WirePlumber
  0.5.x, and `pw-dump` belongs to `pipewire-utils`, which a minimal bootc
  image does not carry. On a host where none of the three works, source-mode
  `use`/`bypass` fail with "rack.playback node not found" instead of
  silently doing nothing.
- **Live quantum pin** (`hururack-ctl latency 256` / `latency auto`): sets
  `clock.force-quantum` in PipeWire's settings metadata
  (`pw-metadata -n settings`), session-wide and immediate, cleared by
  `latency auto` or a PipeWire restart. Useful to A/B a quantum without
  re-emitting the chain; it also applies while bypassed. It needs
  `pw-metadata` (`pipewire-utils`) — on an image without it the command says
  which package is missing, and `HURURACK_LATENCY` at emit time is the
  persistent way to set the quantum instead.
- **Persistent clock profile** (`hururack-ctl rate|buffer`, or the window's
  `rate`/`buffer` pickers): stores a forced graph rate and/or a pinned
  quantum in `rack.conf` and emits the owned `90-hururack-clock.conf`
  (`default.clock.rate` + single-entry `allowed-rates`; `quantum = min =
  max`). Choosing 48000 forces every connected device to resample to it —
  pick a rate your output device actually offers. `buffer 256` pins the
  graph at 256 frames with no negotiation and sizes the chain's
  `node.latency` request to match. Each half releases independently
  (`rate auto` / `buffer auto`); auto/auto removes the clock config, and
  `off` removes it too. Selection stores only while the chain is off and
  restarts PipeWire while it is live, like the input/output pickers.

## Master transport (shared musical clock)

`hururack` also owns the musical transport shared by generator slots.
`hururack-ctl tempo|swing|play|stop` (or the window's header transport
buttons / `Space`, `[`/`]`, `{`/`}`) update the persisted `tempo =` / `swing =`
lines in `rack.conf` and the shared runtime clock file
`$XDG_RUNTIME_DIR/hururack-clock-<uid>.shared` (override with
`HURURACK_CLOCK`). None of these touch PipeWire, so they never restart the
graph. `play` is what creates the clock file; a `tempo`/`swing` edit updates it
only while one already exists (no file = no master clock), so a generator keeps
its own tempo until the transport has been started once.

The clock file is a seqlock-protected snapshot with `bpm`, `swing`, `playing`,
an `epoch` counter, and a `CLOCK_MONOTONIC` anchor (`anchor_beat` at
`anchor_mono_ns`). Consumers derive the same absolute beat position from the
anchor instead of counting locally, so they stay phase-locked with no
cumulative drift and can join mid-bar in phase; any writer change (tempo,
swing, play/stop) re-anchors at the current beat and bumps the epoch.
`autodrums` and `hurukey`'s arpeggiator follow it: while the file is active
they take tempo/transport from the clock and lock their step grid to the
anchor; when it is absent/disabled (`hururack-ctl off`) they fall back to
their own standalone parameters. `hururack-ctl play` creates the file,
`stop` freezes the position, and `off` disables/removes it.

## Input and output selection

Like huruamp's footer pickers, the rack chooses what goes in and where it
plays to (`hururack-ctl sources|sinks|input|output`, or the window's
`in:`/`out:` pickers with a refresh button):

- **Input `system`** (default): the rack is the `rack.sink` virtual sink;
  whatever is routed there (by default, everything) is the input, and the
  output is the recorded hardware sink. This is the original mode.
- **Input `<source>`**: the capture stream taps that Pulse source —
  `hururack-ctl sources` lists mics/line-ins and every sink's `.monitor`
  with human descriptions, excluding the rack's own nodes. A mic feeds the
  rack and the result plays to the output sink (huruamp-style live
  monitoring through your slots); a sink monitor taps that sink's audio
  through the rack to the output sink, leaving the system default sink
  untouched. The two are emitted differently, because a `.monitor` name
  exists only inside pipewire-pulse: a mic is a plain `target.object`,
  while a monitor is emitted as the native sink tap WirePlumber links
  without the Pulse layer — `stream.capture.sink = true` with the sink
  itself as `target.object` (the suffix is stripped). Verified against a
  private WirePlumber host: the chain links capture -> sink monitor and
  playback -> the output sink. Route a single app to a null sink and tap
  its monitor to process just that app. No virtual sink is presented in
  this mode.
- **Output `<sink>`** (`hururack-ctl sinks` lists them; `output` with no
  argument shows the current one): the playback pin recorded in the
  emitted config. Works in both input modes.

Selections are validated against the live device list, stored in
`~/.local/state/hururack/input|target`, and take effect by rewriting the
config and restarting PipeWire (~2 s — the pins live in the daemon config,
unlike huruamp's client streams). Two things keep that restart from firing
needlessly: re-selecting the device that is already selected is a no-op
(`output already X (no restart)`), and while the chain is idle a selection
is only recorded (`output recorded: X — enable the chain with hururack-ctl
on`) instead of installing the config and enabling the chain behind your
back. A name pactl does not list is refused before anything is written or
restarted. Bypass stays instant in both modes: in
source mode it mutes the `rack.playback` output (the graph keeps running;
a monitor tap's direct audio still reaches its own sink). Tapping a sink's
monitor while hearing that same sink directly doubles the audio, delayed
by the processed path — choose the output deliberately. Sources are
treated as stereo (the rack is stereo-only); a mono source is upmixed by
the stream format negotiation.

## Window (`hururack-gui`)

```
bin/gui-build               # builds in the Qt image (host has no Qt6 -devel)
bin/gui-test                # ctest + offscreen render smoke shot
make install-gui            # hururack-gui -> ~/.local/bin, desktop entry + icon
hururack-gui                # the window (raises the running one)
hururack-gui --status
```

Keys: `Space` play/stop transport, `[`/`]` tempo ±1, `{`/`}` tempo ±5,
`Ctrl+Z` / `Ctrl+Shift+Z` / `Ctrl+Y` undo/redo, `?` shortcuts overlay,
`Esc` close overlay.

- **Add bar**: scanned stereo LADSPA catalog (ComboBox) + `add`.
- **Slot cards**: `#n`, label, plugin name; a `bypass: on/off` button
  (yellow while bypassed, exactly like the one inside the plugins) for
  every slot whose plugin has a hint-bounded 0..1 Bypass port — it toggles
  that plugin's own Bypass control live (stored in `rack.conf` immediately,
  then sent via `hururack-ctl bypass-slot`, no restart; falls back to
  `apply (restart)` with the value already stored if the live send fails),
  never a 0..1 slider; `edit` on every
  slot (starts hurusat-gui / flexeq-gui / speechfit-gui / huruverb-gui /
  hurukey-gui / hurusynth-gui / huruexciter-gui / hurumeter-gui /
  hurusampler-gui / autodrums-gui / huruecho-gui when that
  plugin is in the rack, or reports that a generic LADSPA has no dedicated
  window), `↑`/`↓` reorder, `remove`. A slot with its own editor window
  shows no generic sliders at all (when its editor binary is installed;
  otherwise the generic sliders remain as the fallback) — speechfit
  included: edit it in speechfit-gui (its parameters publish live to the
  running plugin, and the rack.conf slot copy takes effect on the next
  apply). Only a generic LADSPA slot keeps one slider per control, with
  log or integer handling from the range hints and text readout; moving a
  slider on a live chain sends the value through `pwset` (coalesced, no
  restart) and only falls back to `apply (restart)` when `pwset` is missing
  or the live send fails. The
  window re-reads rack.conf before editing and whenever it changes
  underneath (`hururack set`, a hand edit), merging external edits at the
  next edit; and a running own-plugin's bypass button shows the flag its
  shared file publishes, falling back to the stored value when the plugin
  is stopped.
- **Header transport**: `▶ play`/`■ stop`, tempo and swing controls
  (`Space`, `[`/`]`, `{`/`}`) drive `hururack-ctl tempo|swing|play|stop` and
  reflect the shared clock file live; no PipeWire restart. Demo mode edits
  memory only.
- **Undo/redo**: Ctrl+Z / Ctrl+Shift+Z (Ctrl+Y) and the header ↶/↷ buttons
  step through slot add/remove/reorder, bypass and control edits (a slider
  drag coalesces via gesture begin/end into one undo entry; 64-entry stack).
  Undo/redo rewrites `rack.conf` immediately; on a live chain it marks dirty
  so `apply (restart)` brings the graph in line. External edits clear history.
- **Responsive tiling**: the window adapts like omarchy-rack's tiles — `full`
  (≥900×480), `compact`, `micro` (<600 wide: hides swing/tagline, narrows the
  device pickers and the footer buttons, drops the device `refresh` control and
  true bypass, and lets the two footer status texts elide), and `bar` (short
  wide tile: slim transport deck, hides add bar, slots and device row). The
  footer's status texts are capped in proportion to the window because a
  `Text`'s implicit width is part of its row's minimum — without that the
  footer could not follow the window at all (it clipped from 900 px down,
  cutting the buffer picker off at the default minimum size). True bypass stays
  visible below `full` while it is engaged, since that button is the only way
  back out. `?` opens the keyboard shortcuts overlay (Esc closes).
- **Footer**: `in:`/`out:` device pickers (lists from `hururack-ctl
  sources|sinks`, refresh button; selecting one runs `hururack-ctl
  input|output <name>`, which restarts the chain), `chain: on/off` button
  (runs `hururack-ctl on|off` asynchronously,
  polls `status` every 3 s), a `bypass: on/off` button while the chain is
  installed (runs `hururack-ctl bypass|use` — instant, no restart; the state
  indicator then reads "bypassed — direct to hardware"), `apply (restart)`
  when a control was changed while the chain is live (runs
  `hururack-ctl reload`), chain state indicator, status line. Structural
  edits while live (add/remove/move) stay behind `apply (restart)`.
- `--demo` renders 3 slots in memory without touching the state file.

## Verification (`make check`)

- `tools/rack_check` (74+ checks with the fixture): catalog scans our plugins and system LADSPAs,
  sorted, stereo-only, reads hurusat's port names and Bypass default; state
  add/save/reload/move/set round-trip, atomic save, strict load (non-finite
  and duplicate control lines, unreadable file); emitted config has node names `s0/s1`,
  correct `links`, graph inputs/outputs, stored control values, `nofail` sink
  block, target; one-slot chain has no `links`; empty rack and missing plugin
  fail with named errors. With `$HURURACK_FIXTURE_SO` (built by `make check`
  from `tests/fixture_ladspa.c`): interleaved ports, awkward port names are
  escaped in the emitted config, unbounded-control ranges synthesized;
  `node.latency` request (default 256/48000, `$HURURACK_LATENCY` parsing,
  `0` disables, scales with `$HURURACK_FS`); source-input emission
  (`target.object`, no virtual sink, `system` = legacy mode, escaping);
  a `.monitor` input becoming the native sink tap (`stream.capture.sink`,
  suffix stripped) while a mic stays a plain capture target.
- `bin/ctl-check` (dry run, throwaway HOME): init seeds hurusat+flexeq;
  available includes a system plugin; add off-chain stores state without
  restart; `on` writes a 3-node linked config with target and the
  `node.latency` request; set/move/remove rewrite the config and restart
  only when live; reload/use/unuse/off; `bypass` and `latency` route/pin
  without restarting (bad latency values rejected); device selection
  against a fake `pactl` (`sources`/`sinks` listing with the rack's own
  nodes excluded, `input` switch emitting a capture target with no virtual
  sink, source-mode `use`/`bypass` as output mute/unmute, `output`
  retargeting playback, `input system` restoring sink mode, re-selecting
  the current input/output not restarting, unlisted names refused, and a
  selection made while the chain is off only recorded, never installed;
  source-mode mute resolving `rack.playback` through `wpctl status -n`
  with a stub wpctl that rejects `inspect -n`, so the id resolution works
  on an image with no pw-dump; a sink-monitor input emitted as the native
  sink tap; `bypass-slot` dry-run: on/off print the live `pwset` line with
  `s0:Bypass` 1/0, source mode targets `rack.capture`, a missing slot, bad
  on/off word or a slot with no Bypass control is refused, and a dry-run
  calls neither pwset nor wpctl and leaves `rack.conf` unchanged;
  `set-live`: clamped control name/value/kind resolved read-only, float
  controls sent with a decimal point (`1.0`) and integer controls as ints,
  source mode targeting `rack.capture`, dry-run leaving state untouched,
  stored value surviving a failing pwset, missing slot/control/bad value
  refused, and the live path not restarting PipeWire; master transport
  tempo/swing/play/stop/transport and porcelain fields; porcelain
  reports `bypassed=` and `input=`; refuses while an individual sink chain
  exists; refuses an empty rack; `--no-restart`; unknown option.
- `bin/chain-check`: private PipeWire host (own runtime dir) with the emitted
  5-node chain `hurusat_sat -> flexeq_eq -> speechfit_stereo -> huruverb_reverb -> amp_stereo`
  (plus the source-input and monitor-tap emission shapes, and the
  `node.latency` request):
  every control accepted (incl. speechfit's 19 controls up to port 22
  "Sample Rate"), descriptors and port names mapped (including amp_stereo's
  interleaved "Input (Left)/(Right)" and Gain control), graph logs all six
  `linking s0:… -> s1:… -> s2:… -> s3:…` links, no unexpected host errors.
- `bin/gui-test`: model tests (catalog + add, per-slot bypass as a button
  rather than a slider — incl. speechfit's control 18, generic control edit
  written to state, `externalStateEditSurvivesSave` (watcher reload and
  refresh-on-edit), `externalClockEditSurvivesSave` (no clock restamp over an
  external edit), `pendingTickSurvivesOwnSave` (throttled tick survives the
  watcher event of its own save), `liveBypassFlagWins` (stored value vs live
  bypass cache, seqlock rejection), reorder/remove, demo does not write
  state, chain toggle + dirty/apply against a fake `hururack-ctl`,
  `slotBypassLive` (live `bypass-slot 0 on/off` through a logging fake ctl,
  stored value, and a failing ctl falling back to apply (restart) + dirty
  with the value kept in `rack.conf`), `genericControlLive` (sliders send
  coalesced `pwset` updates with no dirty, float 1 sent as 1.0, failing
  pwset falls back to dirty/apply with the stored value), clock profile,
  transport controls), `undoRedo` (add/remove/move/control round-trips, a
  slider gesture is one undo entry, demo and external-edit history rules),
  QML wiring (controls present incl. header transport and amp's hidden
  bypass button and demo's live-cache defaults, clicking remove drops a
  slot, clicking a slot's bypass button toggles its Bypass control,
  transport buttons wired, responsive tiers + ? shortcuts overlay), offscreen
  render.

## Limits (v1)

- Applying structural edits (add/remove/reorder) restarts PipeWire (~2 s)
  and is batched behind `apply (restart)` in the window. Slot controls are
  live through `pwset` when it is installed: the per-slot `bypass:` button,
  `set-live`, and the window's generic sliders (no restart; fall back to
  apply with the stored value when the helper or the live send fails).
  `hururack-ctl set` still rewrites the config and restarts. The footer's
  true bypass, re-routing, and the live quantum pin never restart; the graph
  itself (node list) still only changes on restart.
  In bypass, a generator slot keeps the idle chain processing its own
  sound (CPU cost only — playback streams are not routed through it).
- Controls of third-party plugins are stored in `rack.conf` and emitted into
  the config; plugins with their own shared-mmap bridge (hurusat, flexeq,
  huruverb) are live without restart, and any slot control port is live
  through `pwset` (`set-live`, per-slot Bypass, the window's generic
  sliders). If `pwset` is absent (no pipewire-devel headers at build time)
  generic changes fall back to apply/restart. speechfit parameters edited in
  speechfit-gui publish live to the running plugin, while its rack.conf slot
  copy takes effect on the next apply.

## Installing / uninstalling

- CLI + ctl: `make install` (`PREFIX`/`DESTDIR` honored; ctl finds the
  `hururack` binary next to itself, then on `PATH`; `pwset` is installed
  when built, needing `pipewire-devel` headers at build time).
- GUI: `make install-gui`, or from the CMake build,
  `cmake --install build` (binary, desktop entry, icon; needs Qt6
  development files, or use `bin/gui-build`'s container).
- Uninstall: `hururack-ctl off`, then remove the installed files
  (`hururack`, `hururack-ctl`, `hururack-gui`, desktop entry, icon) and,
  if wanted, `~/.config/hururack/`, `~/.local/state/hururack/` and
  `~/.config/pipewire/pipewire.conf.d/90-hururack-sink.conf` and, when a
  clock profile was selected, `90-hururack-clock.conf` beside it (`off`
  removes both).
- Mono-only LADSPA labels are not offered (stereo chain only). Source
  inputs are likewise treated as stereo (mono sources upmix).
- Changing input/output restarts PipeWire (~2 s): the capture target and
  playback pin are config-level. The window pickers warn about this in
  their status line before applying.
- Up to 16 slots in one graph with one requested quantum; per-slot latency
  is whatever each plugin reports/processes. SR-scaled control
  defaults/bounds follow the rack's stored forced rate (`rate =` in
  rack.conf, set by `hururack-ctl rate` / the window), and fall back to
  `$HURURACK_FS` (default 48000) when the rate is auto — set it to your
  PipeWire graph rate (e.g. 44100/96000) before adding slots with such
  controls.
- Rack replaces the per-app sinks; disable hurusat-ctl/flexeq-ctl chains first.
