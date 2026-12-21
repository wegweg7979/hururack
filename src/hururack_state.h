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

typedef struct {
    int    count;
    HrSlot slot[HR_MAX_SLOTS];
} HrRack;

int  hr_rack_path(char *buf, size_t n);
/* Load the state file; a missing file loads as an empty rack (returns 0). */
int  hr_rack_load(HrRack *r);
int  hr_rack_save(const HrRack *r);
/* Append a slot with the plugin's default control values. Returns new index. */
int  hr_rack_add(HrRack *r, const HrPlugin *p, int fs);
void hr_rack_remove(HrRack *r, int index);
int  hr_rack_move(HrRack *r, int index, int dir);       /* dir -1 up, +1 down */
/* Set a control by control ordinal; returns 0 on success, -1 unknown index. */
int  hr_rack_set(HrRack *r, int slot, int ctrl_index, float value);
int  hr_rack_has_ctrl(const HrSlot *s, int ctrl_index); /* 1 if stored */

#ifdef __cplusplus
}
#endif
#endif
