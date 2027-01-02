/* hururack_state.c - rack chain state load/save/edit. */
#include "hururack_state.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

int hr_label_is_generator(const char *label)
{
    if (!label || !*label) return 0;
    const size_t n = strlen(label);
    if (n > 6 && strcmp(label + n - 6, "_synth") == 0) return 1;
    if (strcmp(label, "hurusampler") == 0) return 1;
    if (strcmp(label, "autodrums") == 0) return 1;
    return 0;
}

int hr_clock_rate_valid(int rate)
{
    switch (rate) {
    case 0: case 44100: case 48000: case 88200: case 96000: case 192000:
        return 1;
    default:
        return 0;
    }
}

int hr_clock_quantum_valid(int q)
{
    switch (q) {
    case 0: case 128: case 256: case 512: case 1024: case 2048:
        return 1;
    default:
        return 0;
    }
}

int hr_rack_set_clock(HrRack *r, int rate, int quantum)
{
    if (!hr_clock_rate_valid(rate) || !hr_clock_quantum_valid(quantum)) return -1;
    r->rate = rate;
    r->quantum = quantum;
    return 0;
}

int hr_transport_valid(double tempo, double swing)
{
    if (!isfinite(tempo) || !isfinite(swing)) return 0;
    return tempo >= HR_TEMPO_MIN && tempo <= HR_TEMPO_MAX &&
           swing >= 0.0 && swing <= HR_SWING_MAX;
}

int hr_rack_set_transport(HrRack *r, double tempo, double swing)
{
    if (!r || !hr_transport_valid(tempo, swing)) return -1;
    r->tempo = tempo;
    r->swing = swing;
    return 0;
}

int hr_rack_path(char *buf, size_t n)
{
    const char *env = getenv("HURURACK_RACK");
    if (env && *env) return snprintf(buf, n, "%s", env) < (int)n ? 0 : -1;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg)
        return snprintf(buf, n, "%s/hururack/rack.conf", xdg) < (int)n ? 0 : -1;
    const char *home = getenv("HOME");
    if (!home || !*home) return -1;
    return snprintf(buf, n, "%s/.config/hururack/rack.conf", home) < (int)n ? 0 : -1;
}

int hr_rack_fs(const HrRack *r)
{
    return (r && r->rate > 0) ? r->rate : hr_default_fs();
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* path may be quoted with "..." (so spaces in a path survive). */
static void unquote(const char *in, char *out, size_t n)
{
    size_t i = 0;
    if (*in == '"') {
        in++;
        while (*in && *in != '"' && i + 1 < n) out[i++] = *in++;
    } else {
        while (*in && !isspace((unsigned char)*in) && i + 1 < n) out[i++] = *in++;
    }
    out[i] = 0;
}

int hr_rack_load(HrRack *r)
{
    memset(r, 0, sizeof(*r));
    r->tempo = HR_TEMPO_DEFAULT;
    r->swing = 0.0;
    char path[HR_PATH_LEN];
    if (hr_rack_path(path, sizeof(path)) != 0) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return errno == ENOENT ? 0 : -1; /* missing = empty; unreadable = error */
    char line[1024];
    int cur = -1;
    int too_many = 0;
    while (fgets(line, sizeof(line), f)) {
        /* '#' starts a comment only outside a quoted plugin path. */
        int in_quote = 0;
        for (char *p = line; *p; ++p) {
            if (*p == '"') in_quote = !in_quote;
            else if (*p == '#' && !in_quote) { *p = 0; break; }
        }
        char *s = trim(line);
        if (!*s) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);
        if (!strcmp(key, "rate") || !strcmp(key, "quantum")) {
            /* Session clock profile (top-level, before/among slots). A
             * hand-edited non-preset value is ignored, never clamped into
             * a rate the graph did not ask for. */
            char *end = NULL;
            long v = strtol(val, &end, 10);
            if (end != val && end && !*end) {
                if (!strcmp(key, "rate") && hr_clock_rate_valid((int)v) && v == (long)(int)v)
                    r->rate = (int)v;
                else if (!strcmp(key, "quantum") && hr_clock_quantum_valid((int)v) && v == (long)(int)v)
                    r->quantum = (int)v;
            }
        } else if (!strcmp(key, "tempo") || !strcmp(key, "swing")) {
            /* Master transport settings; a hand-edited out-of-range or
             * non-finite value is ignored like the graph clock profile. */
            char *end = NULL;
            double v = strtod(val, &end);
            if (end != val && end && !*end) {
                if (!strcmp(key, "tempo")) {
                    if (hr_transport_valid(v, 0.0)) r->tempo = v;
                } else {
                    if (hr_transport_valid(HR_TEMPO_DEFAULT, v)) r->swing = v;
                }
            }
        } else if (!strcmp(key, "slot")) {
            if (r->count >= HR_MAX_SLOTS) { too_many = 1; cur = -1; continue; } /* keep reading: clock lines may follow */
            char label[HR_LABEL_LEN], plug[HR_PATH_LEN];
            char *sp = val;
            while (*sp && !isspace((unsigned char)*sp)) sp++;
            size_t ll = (size_t)(sp - val);
            if (ll == 0 || ll >= HR_LABEL_LEN) { cur = -1; continue; }
            memcpy(label, val, ll);
            label[ll] = 0;
            while (*sp && isspace((unsigned char)*sp)) sp++;
            unquote(sp, plug, sizeof(plug));
            if (!*plug) { cur = -1; continue; }
            HrSlot *sl = &r->slot[r->count];
            memset(sl, 0, sizeof(*sl));
            snprintf(sl->label, sizeof(sl->label), "%s", label);
            snprintf(sl->plugin, sizeof(sl->plugin), "%s", plug);
            cur = r->count++;
        } else if (!strcmp(key, "generator") && cur >= 0) {
            char *end = NULL;
            long g = strtol(val, &end, 10);
            if (end != val) r->slot[cur].generator = g != 0;
        } else if (!strcmp(key, "control") && cur >= 0) {
            HrSlot *sl = &r->slot[cur];
            char *sp = val;
            char *end = NULL;
            long idx = strtol(sp, &end, 10);
            if (end == sp || idx < 0 || idx >= HR_MAX_CTRL) continue;
            sp = end;
            double v = strtod(sp, &end);
            if (end == sp || !isfinite(v)) continue;
            /* a repeated index replaces, matching hr_rack_set semantics */
            int dup = -1;
            for (int k = 0; k < sl->n_ctrl; ++k)
                if (sl->ctrl_idx[k] == (int)idx) { dup = k; break; }
            if (dup >= 0) { sl->ctrl_val[dup] = (float)v; continue; }
            if (sl->n_ctrl >= HR_MAX_CTRL) continue;
            sl->ctrl_idx[sl->n_ctrl] = (int)idx;
            sl->ctrl_val[sl->n_ctrl] = (float)v;
            sl->n_ctrl++;
        }
    }
    fclose(f);
    /* Never silently truncate a rack with more slots than we can hold:
     * the next save would delete the extra slots for good. */
    if (too_many) return -1;
    /* Older state files (and hand edits) predate the generator flag: infer it
     * from the label for plugins that make sound on their own, so adding
     * autodrums/hurusampler without --generator does not leave a silent
     * passive chain. An explicit generator = 1 line still wins (and is kept). */
    for (int i = 0; i < r->count; ++i)
        if (!r->slot[i].generator && hr_label_is_generator(r->slot[i].label))
            r->slot[i].generator = 1;
    return 0;
}

static void fsync_parent_dir(const char *path)
{
    char dir[HR_PATH_LEN];
    const int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n <= 0 || n >= (int)sizeof(dir)) return;
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    if (slash == dir) slash[1] = 0;
    else *slash = 0;
    const int dfd = open(dir, O_RDONLY);
    if (dfd < 0) return;
    (void)fsync(dfd);
    close(dfd);
}

static int mkdir_parents(const char *path)
{
    char buf[HR_PATH_LEN];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (!slash) return 0;
    *slash = 0;
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = 0;
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
    return 0;
}

int hr_rack_save(const HrRack *r)
{
    char path[HR_PATH_LEN];
    if (hr_rack_path(path, sizeof(path)) != 0) return -1;
    mkdir_parents(path);
    /* Write to a sibling temp file and rename: a crash or a racing CLI/GUI
     * save must never leave a truncated rack.conf behind. */
    char tmp[HR_PATH_LEN + 32];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp%ld", path, (long)getpid()) >= (int)sizeof(tmp))
        return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "# hururack - ordered audio chain (edited by hururack / hururack-ctl)\n");
    fprintf(f, "# slot = LABEL \"PLUGIN_SO\"  then one control = INDEX VALUE per port\n");
    if (r->rate > 0) fprintf(f, "rate = %d\n", r->rate);
    if (r->quantum > 0) fprintf(f, "quantum = %d\n", r->quantum);
    const double tempo = hr_transport_valid(r->tempo, 0.0) ? r->tempo : HR_TEMPO_DEFAULT;
    const double swing = (isfinite(r->swing) && r->swing >= 0.0 && r->swing <= HR_SWING_MAX)
                             ? r->swing : 0.0;
    fprintf(f, "tempo = %.9g\n", tempo);
    fprintf(f, "swing = %.9g\n", swing);
    for (int i = 0; i < r->count; ++i) {
        const HrSlot *s = &r->slot[i];
        fprintf(f, "slot = %s \"%s\"\n", s->label, s->plugin);
        if (s->generator) fprintf(f, "generator = 1\n");
        for (int c = 0; c < s->n_ctrl; ++c)
            fprintf(f, "control = %d %.9g\n", s->ctrl_idx[c], (double)s->ctrl_val[c]);
    }
    int werr = 0;
    if (fflush(f) != 0) werr = 1;
    else if (fsync(fileno(f)) != 0) werr = 1;
    if (fclose(f) != 0) werr = 1;
    if (werr || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    fsync_parent_dir(path);
    return 0;
}

int hr_rack_add(HrRack *r, const HrPlugin *p, int fs)
{
    if (r->count >= HR_MAX_SLOTS) return -1;
    HrSlot *s = &r->slot[r->count];
    memset(s, 0, sizeof(*s));
    snprintf(s->label, sizeof(s->label), "%s", p->label);
    snprintf(s->plugin, sizeof(s->plugin), "%s", p->plugin);
    s->generator = hr_label_is_generator(s->label);
    for (int c = 0; c < p->n_ctrl && c < HR_MAX_CTRL; ++c) {
        s->ctrl_idx[s->n_ctrl] = c;
        s->ctrl_val[s->n_ctrl] = hr_ctrl_default(&p->ctrl[c], fs);
        s->n_ctrl++;
    }
    return r->count++;
}

void hr_rack_remove(HrRack *r, int index)
{
    if (index < 0 || index >= r->count) return;
    for (int i = index; i + 1 < r->count; ++i) r->slot[i] = r->slot[i + 1];
    r->count--;
}

int hr_rack_move(HrRack *r, int index, int dir)
{
    if (index < 0 || index >= r->count) return -1;
    int to = index + dir;
    if (to < 0 || to >= r->count) return -1;
    HrSlot t = r->slot[index];
    r->slot[index] = r->slot[to];
    r->slot[to] = t;
    return 0;
}

int hr_rack_has_ctrl(const HrSlot *s, int ctrl_index)
{
    for (int i = 0; i < s->n_ctrl; ++i)
        if (s->ctrl_idx[i] == ctrl_index) return 1;
    return 0;
}

int hr_rack_set(HrRack *r, int slot, int ctrl_index, float value)
{
    if (slot < 0 || slot >= r->count || ctrl_index < 0 || !isfinite(value)) return -1;
    HrSlot *s = &r->slot[slot];
    for (int i = 0; i < s->n_ctrl; ++i) {
        if (s->ctrl_idx[i] == ctrl_index) {
            s->ctrl_val[i] = value;
            return 0;
        }
    }
    if (s->n_ctrl >= HR_MAX_CTRL) return -1;
    s->ctrl_idx[s->n_ctrl] = ctrl_index;
    s->ctrl_val[s->n_ctrl] = value;
    s->n_ctrl++;
    return 0;
}
