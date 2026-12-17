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

#ifdef __cplusplus
}
#endif
#endif
