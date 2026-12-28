/* hururack_emit.h - turn the rack state into a PipeWire filter-chain config. */
#ifndef HURURACK_EMIT_H
#define HURURACK_EMIT_H

#include <stdio.h>

#include "hururack_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Emits the libpipewire-module-filter-chain module block for the rack: one
 * LADSPA node per slot, linked s0 -> s1 -> ... in order. Returns 0, or -1 with
 * err set when a slot is missing, not stereo, or the rack is empty. */
int hr_emit_conf(FILE *out, const HrRack *r, const char *target,
                 char *err, size_t errn);

/* As hr_emit_conf, with an explicit input selection:
 *   NULL / "" / "system" — virtual-sink mode: apps play into rack.sink
 *     (Audio/Sink capture), the chain presents rack.sink as the rack input.
 *   anything else — a PipeWire source node.name (mic, sink monitor, ...):
 *     the capture stream taps that source (target.object) and no virtual
 *     sink is presented; playback still goes to `target`. A name ending in
 *     ".monitor" is a Pulse sink monitor: it is emitted as the native shape
 *     WirePlumber links without the Pulse layer — stream.capture.sink = true
 *     with the sink itself as target.object (the ".monitor" node name only
 *     exists inside pipewire-pulse). */
int hr_emit_conf_ex(FILE *out, const HrRack *r, const char *target,
                    const char *input, char *err, size_t errn);

/* Requested graph latency in frames for the chain ends (node.latency on
 * capture/playback): $HURURACK_LATENCY if it parses as 0 or 32..8192,
 * else 256. 0 means "emit no node.latency" (PipeWire's default quantum).
 * The graph tries to run this quantum or smaller while the rack is active;
 * at 48 kHz, 256 frames is ~5.3 ms instead of PipeWire's 1024-frame default. */
int hr_latency_frames(void);

/* The owned session clock config (90-hururack-clock.conf): forces the
 * graph rate (default.clock.rate + a single-entry allowed-rates) and pins
 * the graph quantum (quantum = min = max) when the rack's clock profile
 * asks for it. Returns 0 when a config was written, 1 when the profile is
 * fully auto and nothing was written — the caller then removes the owned
 * file if one is lying around. */
int hr_emit_clock_conf(FILE *out, const HrRack *r);

#ifdef __cplusplus
}
#endif
#endif
