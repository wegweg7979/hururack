/* hururack_scan.h - enumerate and inspect LADSPA plugins on this machine.
 *
 * The rack never hardcodes a plugin list: it walks the LADSPA directories,
 * dlopens every .so and reads the descriptor. The same code is shared by the
 * CLI (--available, emit-conf) and the GUI (add picker, control metadata).
 */
#ifndef HURURACK_SCAN_H
#define HURURACK_SCAN_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HR_MAX_SLOTS   16
#define HR_MAX_CTRL    48
#define HR_MAX_AUDIO   8
#define HR_MAX_LABELS  256
#define HR_PATH_LEN    512
#define HR_LABEL_LEN   96
#define HR_NAME_LEN    96

typedef struct {
    int   index;            /* control index (0..n_ctrl-1, port order) */
    char  name[HR_NAME_LEN];
    int   hint;             /* LADSPA_PortRangeHintDescriptor */
    float lo, hi;           /* raw bounds (seconds when SAMPLE_RATE hint) */
    float def;              /* raw default value in the descriptor */
} HrCtrl;

typedef struct {
    char       plugin[HR_PATH_LEN];
    char       label[HR_LABEL_LEN];
    char       name[160];   /* human name from the descriptor */
    unsigned long uid;
    int        n_in, n_out; /* audio input / output port counts */
    char       in_names[HR_MAX_AUDIO][HR_NAME_LEN];
    char       out_names[HR_MAX_AUDIO][HR_NAME_LEN];
    int        stereo;      /* exactly 2 audio inputs and 2 outputs */
    int        n_ctrl;
    HrCtrl     ctrl[HR_MAX_CTRL];
} HrPlugin;

typedef struct {
    int      count;
    HrPlugin item[HR_MAX_LABELS];
} HrCatalog;

/* Scan the LADSPA directories; catalog sorted by label (then plugin path). */
int hr_scan_catalog(HrCatalog *cat, char *err, size_t errn);

/* Load one specific label from one .so (used by emit/add/set/describe). */
int hr_load_label(const char *plugin, const char *label, HrPlugin *out,
                  char *err, size_t errn);

/* Find the first catalog entry for a label (stereo or not). -1 if none. */
int hr_catalog_find(const HrCatalog *cat, const char *label);

/* Effective default of a control at sample rate fs (applies SAMPLE_RATE hints
 * and the LADSPA_HINT_DEFAULT_* rule). */
float hr_ctrl_default(const HrCtrl *c, int fs);

/* Scale a control's bounds/default by fs when the SAMPLE_RATE hint is set. */
void hr_ctrl_bounds(const HrCtrl *c, int fs, float *lo, float *hi, float *def);

/* Usable slider/display range at fs for a control currently at `value`:
 * scaled bounds, with a synthesized range for unbounded hints (several
 * plugins leave bounds 0..0). Shared by CLI --describe and the GUI. */
void hr_ctrl_range(const HrCtrl *c, int fs, float value, float *lo, float *hi);

int hr_ctrl_is_log(const HrCtrl *c);
int hr_ctrl_is_integer(const HrCtrl *c);

/* Sample rate assumed for SAMPLE_RATE-hinted controls: $HURURACK_FS if it
 * parses to a plausible audio rate, else 48000. The stored control values
 * are scaled at this rate, so it should match the PipeWire graph rate. */
int hr_default_fs(void);

#ifdef __cplusplus
}
#endif
#endif
