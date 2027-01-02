/* hururack_state.h - the rack chain state file (~/.config/hururack/rack.conf). */
#ifndef HURURACK_STATE_H
#define HURURACK_STATE_H

#include <stddef.h>

#include "hururack_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char   plugin[HR_PATH_LEN];
    char   label[HR_LABEL_LEN];
    int    generator;         /* makes sound alone: chain must stay non-passive */
    int    n_ctrl;
    int    ctrl_idx[HR_MAX_CTRL];
    float  ctrl_val[HR_MAX_CTRL];
} HrSlot;

#define HR_TEMPO_DEFAULT 124.0
#define HR_TEMPO_MIN     20.0
#define HR_TEMPO_MAX     300.0
#define HR_SWING_MAX     0.75

typedef struct {
    int    count;
    int    rate;      /* forced graph rate (Hz); 0 = PipeWire decides */
    int    quantum;   /* pinned graph quantum (frames); 0 = PipeWire decides */
    double tempo;     /* master transport BPM (quarter notes/min) */
    double swing;     /* master transport swing, 0..HR_SWING_MAX */
    HrSlot slot[HR_MAX_SLOTS];
} HrRack;

int  hr_rack_path(char *buf, size_t n);
/* Sample rate for SAMPLE_RATE-hinted controls: the rack's forced graph rate
 * when one is stored, else hr_default_fs() ($HURURACK_FS or 48000). */
int  hr_rack_fs(const HrRack *r);
/* Load the state file; a missing file loads as an empty rack (returns 0). */
int  hr_rack_load(HrRack *r);
int  hr_rack_save(const HrRack *r);
/* Append a slot with the plugin's default control values. Returns new index. */
int  hr_rack_add(HrRack *r, const HrPlugin *p, int fs);
void hr_rack_remove(HrRack *r, int index);
int  hr_rack_move(HrRack *r, int index, int dir);       /* dir -1 up, +1 down */
/* Set a control by control ordinal; returns 0 on success, -1 unknown index. */
int  hr_rack_set(HrRack *r, int slot, int ctrl_index, float value);
int hr_rack_has_ctrl(const HrSlot *s, int ctrl_index); /* 1 if stored */

/* Mission-critical clock profile: a graph-wide forced rate and a pinned
 * graph quantum, persisted as top-level `rate =` / `quantum =` lines in
 * rack.conf. 0 means "PipeWire decides" (auto) for each half. The preset
 * lists are the whole contract — anything else is refused at the CLI and
 * ignored in a hand-edited state file. */
int  hr_clock_rate_valid(int rate);     /* 0 or 44100/48000/88200/96000/192000 */
int  hr_clock_quantum_valid(int q);     /* 0 or 128/256/512/1024/2048 */
int  hr_rack_set_clock(HrRack *r, int rate, int quantum); /* -1 = invalid */

/* Master transport settings persisted in rack.conf (top-level `tempo =` /
 * `swing =` lines).  BPM is 20..300; swing is 0..0.75.  Invalid values are
 * refused at the CLI and ignored in a hand-edited state file (defaults stay
 * 124 BPM / no swing). */
int  hr_transport_valid(double tempo, double swing);
int  hr_rack_set_transport(HrRack *r, double tempo, double swing); /* -1 = invalid */

/* True for plugins that make sound on their own and keep the chain running
 * with no input: labels ending in "_synth", plus the suite generators whose
 * labels carry no suffix (hurusampler, autodrums). hr_rack_load() and
 * hr_rack_add() set the slot's generator flag from this, and the emitter
 * keeps the chain non-passive. */
int  hr_label_is_generator(const char *label);

#ifdef __cplusplus
}
#endif
#endif
