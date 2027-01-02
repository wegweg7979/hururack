/* hururack_cli.c - rack state editor + PipeWire config emitter.
 *
 *   hururack --emit-conf [--target NAME]   PipeWire filter-chain block
 *   hururack --available                   stereo LADSPA plugins on this machine
 *   hururack --list                        slots in chain order
 *   hururack --describe N                  slot N + controls (name, range, value)
 *   hururack init                          seed default rack if no state file
 *   hururack add LABEL [--plugin PATH]     append a slot (stereo labels only)
 *   hururack remove N
 *   hururack move N up|down
 *   hururack set N CTRL VALUE              CTRL = control index or name
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define HURURACK_VERSION "0.2.0" /* keep in sync with CMakeLists.txt */

#include "glue_clock.h"
#include "hururack_emit.h"
#include "hururack_scan.h"
#include "hururack_state.h"
#include "ladspa_min.h"

static void usage(FILE *out)
{
    fprintf(out,
        "Usage: hururack COMMAND\n"
        "  --emit-conf [--target NAME] [--input NAME|system]\n"
        "                                print the PipeWire filter-chain config\n"
        "  --available                   list stereo LADSPA plugins (label, name, path)\n"
        "  --list                        list rack slots in chain order\n"
        "  --slot-of LABEL               print the slot index of LABEL (exit 1 if absent)\n"
        "  --describe N                  slot N with its controls, ranges and values\n"
        "  --resolve-control N CTRL VALUE  print clamped control name/value/kind (read-only)\n"
        "  init                          create the default rack (hurusat + flexeq)\n"
        "  add LABEL [--plugin PATH] [--generator]\n"
        "                                append a slot with default controls\n"
        "  remove N                      remove slot N\n"
        "  move N up|down                reorder slot N\n"
        "  set N CTRL VALUE [CTRL VALUE ...]  set control(s) (index or name) on slot N\n"
        "  --clock-profile                 print rate=<Hz|0> quantum=<frames|0> (0 = auto)\n"
        "  --set-clock RATE QUANTUM        store the clock profile (0 = auto; see hururack-ctl rate|buffer)\n"
        "  --emit-clock-conf              print the owned 90-hururack-clock.conf (exit 1 = auto/auto)\n"
        "  --transport                    print bpm= swing= playing= of the master transport\n"
        "  --set-transport [--bpm N] [--swing S] [--play|--stop]\n"
        "                                store/apply master transport (shared with generators)\n"
        "  --disable-transport           stop and remove the shared transport clock)\n"
        "  --version                     print the version\n"
        "State file: $HURURACK_RACK or $XDG_CONFIG_HOME/hururack/rack.conf\n"
        "Latency: $HURURACK_LATENCY=FRAMES (node.latency request, default 256, "
        "0 = PipeWire default)\n");
}

static int is_number(const char *s)
{
    if (!*s) return 0;
    for (; *s; ++s) if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

/* Slot indices are user input: "remove garbage" must fail, never act on
 * slot 0 the way atoi() would. Whole-string decimal only, no sign. */
static int parse_slot_arg(const char *s, int *out)
{
    if (!is_number(s)) return -1;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno == ERANGE || !end || *end || v < 0 || v > INT_MAX) return -1;
    *out = (int)v;
    return 0;
}

/* Control values likewise: reject junk ("bananas" -> 0) and non-finite
 * results (nan/inf would otherwise be emitted into the PipeWire config). */
static int parse_value_arg(const char *s, float *out)
{
    if (!s || !*s) return -1;
    errno = 0;
    char *end = NULL;
    float v = strtof(s, &end);
    if (!end || end == s || *end) return -1;
    if (!isfinite(v)) return -1;
    *out = v;
    return 0;
}

static int parse_double_arg(const char *s, double *out)
{
    if (!s || !*s) return -1;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (!end || end == s || *end) return -1;
    if (!isfinite(v)) return -1;
    *out = v;
    return 0;
}

/* Live transport state: active clock file wins for `playing`; stored tempo
 * and swing always come from rack.conf. */
static int transport_state(int *playing)
{
    GlueClock clk;
    int live = 0;
    char path[512];
    *playing = 0;
    if (glue_clock_default_path(path, sizeof(path)) != 0) return 0;
    GlueClockShared *sh = glue_clock_open(path, 0);
    if (sh) {
        if (glue_clock_read(sh, &clk) && clk.active) {
            *playing = clk.playing ? 1 : 0;
            live = 1;
        }
        glue_clock_close(sh);
    }
    return live;
}

static void print_transport(const HrRack *r)
{
    int playing = 0;
    transport_state(&playing);
    printf("bpm=%.9g swing=%.9g playing=%d\n", r->tempo, r->swing, playing);
}

static int cmd_set_transport(HrRack *r, int argc, char **argv)
{
    int bpm_set = 0, swing_set = 0, play_set = 0, playing = 0;
    double bpm = r->tempo, swing = r->swing;
    for (int i = 0; i < argc; ++i) {
        if (!strcmp(argv[i], "--bpm")) {
            if (i + 1 >= argc || parse_double_arg(argv[++i], &bpm) != 0 ||
                !hr_transport_valid(bpm, 0.0)) {
                fprintf(stderr, "hururack: --bpm needs a number in %.0f..%.0f\n",
                        HR_TEMPO_MIN, HR_TEMPO_MAX);
                return 2;
            }
            bpm_set = 1;
        } else if (!strcmp(argv[i], "--swing")) {
            if (i + 1 >= argc || parse_double_arg(argv[++i], &swing) != 0 ||
                !hr_transport_valid(HR_TEMPO_DEFAULT, swing)) {
                fprintf(stderr, "hururack: --swing needs a number in 0..%.2f\n",
                        HR_SWING_MAX);
                return 2;
            }
            swing_set = 1;
        } else if (!strcmp(argv[i], "--play")) {
            play_set = 1;
            playing = 1;
        } else if (!strcmp(argv[i], "--stop")) {
            play_set = 1;
            playing = 0;
        } else {
            fprintf(stderr, "hururack: --set-transport: unexpected argument '%s'\n",
                    argv[i]);
            return 2;
        }
    }
    if (!bpm_set && !swing_set && !play_set) {
        fprintf(stderr, "hururack: --set-transport needs --bpm, --swing, --play or --stop\n");
        return 2;
    }
    if (hr_rack_set_transport(r, bpm, swing) != 0) {
        fprintf(stderr, "hururack: invalid transport settings\n");
        return 2;
    }
    if (hr_rack_save(r) != 0) {
        fprintf(stderr, "hururack: could not save rack state\n");
        return 1;
    }

    char path[512];
    if (glue_clock_default_path(path, sizeof(path)) != 0) {
        if (play_set && playing) {
            fprintf(stderr, "hururack: no runtime directory for the shared transport clock\n");
            return 1;
        }
        print_transport(r);
        return 0;
    }

    int clock_active = 0;
    {
        GlueClockShared *sh = glue_clock_open(path, 0);
        if (sh) {
            GlueClock clk;
            if (glue_clock_read(sh, &clk) && clk.active) clock_active = 1;
            glue_clock_close(sh);
        }
    }
    if (play_set || clock_active) {
        /* Starting creates/activates the clock; tempo/swing edits apply live
         * only when a clock already exists (a stopped-standalone plugin must
         * not be silenced just because the rack stored a tempo).  --stop on
         * an absent clock is a no-op. */
        unsigned flags = 0;
        int want_playing = playing;
        if (clock_active || playing) {
            flags |= GLUE_CLOCK_SET_BPM | GLUE_CLOCK_SET_SWING;
            if (play_set) flags |= GLUE_CLOCK_SET_PLAYING;
            else want_playing = 0; /* unused: PLAYING flag not set */
        }
        if (flags) {
            GlueClock out;
            if (glue_clock_apply(path, flags, r->tempo, r->swing, want_playing,
                                 glue_clock_mono_ns(), &out) != 0) {
                fprintf(stderr, "hururack: could not update the shared transport clock\n");
                return 1;
            }
        }
    }
    print_transport(r);
    return 0;
}

static int find_ctrl(const HrPlugin *p, const char *arg)
{
    if (is_number(arg)) {
        errno = 0;
        char *end = NULL;
        long i = strtol(arg, &end, 10);
        if (errno == ERANGE || !end || *end || i < 0 || i >= p->n_ctrl) return -1;
        return (int)i;
    }
    for (int i = 0; i < p->n_ctrl; ++i)
        if (!strcasecmp(p->ctrl[i].name, arg)) return i;
    for (int i = 0; i < p->n_ctrl; ++i)
        if (strcasestr(p->ctrl[i].name, arg)) return i;
    return -1;
}

static float ctrl_value(const HrSlot *s, const HrCtrl *c, int ci, int fs)
{
    for (int i = 0; i < s->n_ctrl; ++i)
        if (s->ctrl_idx[i] == ci) return s->ctrl_val[i];
    return hr_ctrl_default(c, fs);
}

static int cmd_available(void)
{
    HrCatalog cat;
    char err[256] = "";
    hr_scan_catalog(&cat, err, sizeof(err));
    if (cat.count == 0) {
        printf("no stereo LADSPA plugins found in ~/.local/lib/ladspa, /usr/lib64/ladspa or LADSPA_PATH\n");
        return 0;
    }
    printf("%-26s %-4s %-7s %-42s %s\n", "LABEL", "CH", "CTRLS", "NAME", "PLUGIN");
    for (int i = 0; i < cat.count; ++i) {
        const HrPlugin *p = &cat.item[i];
        printf("%-26s %-4s %-7d %-42.42s %s\n", p->label, p->stereo ? "2/2" : "?",
               p->n_ctrl, p->name, p->plugin);
    }
    return 0;
}

static int cmd_list(const HrRack *r)
{
    if (r->count == 0) {
        printf("(rack is empty)\n");
        return 0;
    }
    for (int i = 0; i < r->count; ++i)
        printf("%d  %-26s %s\n", i, r->slot[i].label, r->slot[i].plugin);
    return 0;
}

static int cmd_describe(const HrRack *r, int n)
{
    if (n < 0 || n >= r->count) {
        fprintf(stderr, "hururack: no slot %d\n", n);
        return 1;
    }
    const HrSlot *s = &r->slot[n];
    HrPlugin p;
    char err[256] = "";
    if (hr_load_label(s->plugin, s->label, &p, err, sizeof(err)) != 0) {
        fprintf(stderr, "hururack: %s\n", err);
        return 1;
    }
    const int fs = hr_rack_fs(r);
    printf("slot %d  %s  %s  (%s)\n", n, p.label, p.name, p.plugin);
    for (int c = 0; c < p.n_ctrl; ++c) {
        float lo, hi;
        float v = ctrl_value(s, &p.ctrl[c], c, fs);
        hr_ctrl_range(&p.ctrl[c], fs, v, &lo, &hi);
        printf("  %2d  %-28s  %g..%g  %g%s%s\n", c, p.ctrl[c].name,
               (double)lo, (double)hi, (double)v,
               hr_ctrl_is_log(&p.ctrl[c]) ? "  log" : "",
               hr_ctrl_is_integer(&p.ctrl[c]) ? "  int" : "");
    }
    return 0;
}

static int cmd_init(HrRack *r)
{
    char path[HR_PATH_LEN];
    if (hr_rack_path(path, sizeof(path)) != 0) {
        fprintf(stderr, "hururack: cannot resolve the rack state path\n");
        return 1;
    }
    FILE *f = fopen(path, "r");
    if (f) {
        fclose(f);
        printf("rack already exists: %s\n", path);
        return 0;
    }
    if (errno != ENOENT) {
        fprintf(stderr, "hururack: cannot read %s: %s\n", path, strerror(errno));
        return 1;
    }
    const int fs = hr_rack_fs(r);
    HrCatalog cat;
    char err[256] = "";
    hr_scan_catalog(&cat, err, sizeof(err));
    static const char *want[] = { "hurusat_sat", "flexeq_eq" };
    for (int i = 0; i < 2; ++i) {
        int k = hr_catalog_find(&cat, want[i]);
        if (k >= 0) hr_rack_add(r, &cat.item[k], fs);
    }
    if (hr_rack_save(r) != 0) {
        fprintf(stderr, "hururack: could not write %s\n", path);
        return 1;
    }
    printf("created %s with %d slot(s)\n", path, r->count);
    cmd_list(r);
    return 0;
}

static int cmd_add(HrRack *r, const char *label, const char *plugin, int fs, int generator)
{
    HrPlugin p;
    char err[256] = "";
    if (plugin && *plugin) {
        if (hr_load_label(plugin, label, &p, err, sizeof(err)) != 0) {
            fprintf(stderr, "hururack: %s\n", err);
            return 1;
        }
    } else {
        HrCatalog cat;
        hr_scan_catalog(&cat, err, sizeof(err));
        int k = hr_catalog_find(&cat, label);
        if (k < 0) {
            fprintf(stderr,
                    "hururack: no stereo LADSPA label '%s' found (see --available; "
                    "a label only in a specific .so needs --plugin PATH)\n", label);
            return 1;
        }
        p = cat.item[k];
    }
    if (!p.stereo) {
        fprintf(stderr, "hururack: '%s' has %d audio in / %d out; the rack chains "
                        "stereo plugins only\n", label, p.n_in, p.n_out);
        return 1;
    }
    int idx = hr_rack_add(r, &p, fs);
    if (idx < 0) {
        fprintf(stderr, "hururack: rack is full (max %d slots)\n", HR_MAX_SLOTS);
        return 1;
    }
    if (generator) r->slot[idx].generator = 1;
    if (hr_rack_save(r) != 0) {
        fprintf(stderr, "hururack: could not save rack state\n");
        return 1;
    }
    printf("added slot %d: %s (%s)\n", idx, p.label, p.name);
    return 0;
}

static int cmd_set(HrRack *r, int n, char **args, int nargs, int fs)
{
    if (n < 0 || n >= r->count) {
        fprintf(stderr, "hururack: no slot %d\n", n);
        return 1;
    }
    if (nargs < 2 || (nargs % 2) != 0) {
        fprintf(stderr, "hururack: set needs CTRL VALUE pairs\n");
        return 2;
    }
    HrSlot *s = &r->slot[n];
    HrPlugin p;
    char err[256] = "";
    if (hr_load_label(s->plugin, s->label, &p, err, sizeof(err)) != 0) {
        fprintf(stderr, "hururack: %s\n", err);
        return 1;
    }
    for (int a = 0; a + 1 < nargs; a += 2) {
        const char *ctrl_arg = args[a];
        const char *val_arg = args[a + 1];
        int ci = find_ctrl(&p, ctrl_arg);
        if (ci < 0) {
            fprintf(stderr, "hururack: slot %d (%s) has no control '%s'\n", n,
                    p.label, ctrl_arg);
            return 1;
        }
        float v;
        if (parse_value_arg(val_arg, &v) != 0) {
            fprintf(stderr, "hururack: invalid value '%s' for control '%s'\n",
                    val_arg, ctrl_arg);
            return 1;
        }
        float lo, hi, def;
        hr_ctrl_bounds(&p.ctrl[ci], fs, &lo, &hi, &def);
        float orig = v;
        if ((p.ctrl[ci].hint & LADSPA_HINT_BOUNDED_BELOW) && v < lo) v = lo;
        if ((p.ctrl[ci].hint & LADSPA_HINT_BOUNDED_ABOVE) && v > hi) v = hi;
        if (v != orig)
            fprintf(stderr, "hururack: warning: %g clamped to %g (%s bounds %g..%g)\n",
                    (double)orig, (double)v, p.ctrl[ci].name, (double)lo, (double)hi);
        hr_rack_set(r, n, ci, v);
    }
    if (hr_rack_save(r) != 0) {
        fprintf(stderr, "hururack: could not save rack state\n");
        return 1;
    }
    /* report the stored values */
    for (int a = 0; a + 1 < nargs; a += 2) {
        int ci = find_ctrl(&p, args[a]);
        float v = 0.0f;
        for (int k = 0; k < s->n_ctrl; ++k)
            if (s->ctrl_idx[k] == ci) { v = s->ctrl_val[k]; break; }
        printf("slot %d %s = %g\n", n, p.ctrl[ci].name, (double)v);
    }
    return 0;
}

/* Read-only control resolver for live updates: takes the same slot/control/
 * value arguments as `set`, clamps exactly like `set`, and prints the
 * canonical control name, clamped value and integer kind without touching
 * rack.conf.  hururack-ctl set-live uses this to drive pwset. */
static int cmd_resolve_control(const HrRack *r, int n, const char *ctrl_arg,
                               const char *val_arg)
{
    if (n < 0 || n >= r->count) {
        fprintf(stderr, "hururack: no slot %d\n", n);
        return 1;
    }
    const HrSlot *s = &r->slot[n];
    HrPlugin p;
    char err[256] = "";
    if (hr_load_label(s->plugin, s->label, &p, err, sizeof(err)) != 0) {
        fprintf(stderr, "hururack: %s\n", err);
        return 1;
    }
    const int ci = find_ctrl(&p, ctrl_arg);
    if (ci < 0) {
        fprintf(stderr, "hururack: slot %d (%s) has no control '%s'\n", n,
                p.label, ctrl_arg);
        return 1;
    }
    float v;
    if (parse_value_arg(val_arg, &v) != 0) {
        fprintf(stderr, "hururack: invalid value '%s' for control '%s'\n",
                val_arg, ctrl_arg);
        return 1;
    }
    const int fs = hr_rack_fs(r);
    float lo, hi, def;
    hr_ctrl_bounds(&p.ctrl[ci], fs, &lo, &hi, &def);
    if ((p.ctrl[ci].hint & LADSPA_HINT_BOUNDED_BELOW) && v < lo) v = lo;
    if ((p.ctrl[ci].hint & LADSPA_HINT_BOUNDED_ABOVE) && v > hi) v = hi;
    printf("value=%.9g\n", (double)v);
    printf("int=%d\n", hr_ctrl_is_integer(&p.ctrl[ci]) ? 1 : 0);
    printf("name=%s\n", p.ctrl[ci].name);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) { usage(stderr); return 2; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h")) { usage(stdout); return 0; }
    if (!strcmp(cmd, "--version")) { printf("hururack %s\n", HURURACK_VERSION); return 0; }
    if (!strcmp(cmd, "--available")) return cmd_available();

    HrRack r;
    if (hr_rack_load(&r) != 0) {
        char path[HR_PATH_LEN] = "?";
        hr_rack_path(path, sizeof(path));
        fprintf(stderr, "hururack: cannot read rack state %s\n", path);
        return 1;
    }

    if (!strcmp(cmd, "--list")) return cmd_list(&r);
    if (!strcmp(cmd, "--slot-of")) {
        if (argc < 3) { usage(stderr); return 2; }
        for (int i = 0; i < r.count; ++i) {
            if (!strcasecmp(r.slot[i].label, argv[2])) { printf("%d\n", i); return 0; }
        }
        return 1;
    }
    if (!strcmp(cmd, "init")) return cmd_init(&r);
    if (!strcmp(cmd, "--clock-profile")) {
        printf("rate=%d quantum=%d\n", r.rate, r.quantum);
        return 0;
    }
    if (!strcmp(cmd, "--set-clock")) {
        if (argc < 4) { usage(stderr); return 2; }
        char *e1 = NULL, *e2 = NULL;
        long rate = strtol(argv[2], &e1, 10);
        long quantum = strtol(argv[3], &e2, 10);
        if (!e1 || e1 == argv[2] || *e1 || !e2 || e2 == argv[3] || *e2 ||
            !hr_clock_rate_valid((int)rate) ||
            rate != (long)(int)rate || !hr_clock_quantum_valid((int)quantum) ||
            quantum != (long)(int)quantum) {
            fprintf(stderr,
                    "hururack: --set-clock RATE QUANTUM needs presets "
                    "(rate 0|44100|48000|88200|96000|192000, quantum 0|128|256|512|1024|2048)\n");
            return 2;
        }
        if (hr_rack_set_clock(&r, (int)rate, (int)quantum) != 0) {
            fprintf(stderr, "hururack: invalid clock profile\n");
            return 2;
        }
        if (hr_rack_save(&r) != 0) {
            fprintf(stderr, "hururack: could not save rack state\n");
            return 1;
        }
        printf("rate=%d quantum=%d\n", r.rate, r.quantum);
        return 0;
    }
    if (!strcmp(cmd, "--emit-clock-conf")) {
        if (hr_emit_clock_conf(stdout, &r) != 0) return 1; /* auto/auto: nothing to write */
        return 0;
    }
    if (!strcmp(cmd, "--transport")) { print_transport(&r); return 0; }
    if (!strcmp(cmd, "--set-transport")) return cmd_set_transport(&r, argc - 2, argv + 2);
    if (!strcmp(cmd, "--disable-transport")) {
        char path[512];
        if (glue_clock_default_path(path, sizeof(path)) == 0) glue_clock_disable(path);
        return 0;
    }
    if (!strcmp(cmd, "--describe")) {
        int n;
        if (argc < 3 || parse_slot_arg(argv[2], &n) != 0) {
            fprintf(stderr, "hururack: --describe needs a slot number\n");
            return 2;
        }
        return cmd_describe(&r, n);
    }
    if (!strcmp(cmd, "--resolve-control")) {
        int n;
        if (argc != 5 || parse_slot_arg(argv[2], &n) != 0) {
            fprintf(stderr, "hururack: --resolve-control needs SLOT CONTROL VALUE\n");
            return 2;
        }
        return cmd_resolve_control(&r, n, argv[3], argv[4]);
    }
    if (!strcmp(cmd, "--emit-conf")) {
        const char *target = NULL, *input = NULL;
        for (int i = 2; i < argc; ++i) {
            if (!strcmp(argv[i], "--target")) {
                if (i + 1 >= argc) { fprintf(stderr, "hururack: --target needs a value\n"); return 2; }
                target = argv[++i];
            } else if (!strcmp(argv[i], "--input")) {
                if (i + 1 >= argc) { fprintf(stderr, "hururack: --input needs a value\n"); return 2; }
                input = argv[++i];
            } else {
                fprintf(stderr, "hururack: --emit-conf: unexpected argument '%s'\n", argv[i]);
                return 2;
            }
        }
        char err[256] = "";
        if (hr_emit_conf_ex(stdout, &r, target, input, err, sizeof(err)) != 0) {
            fprintf(stderr, "hururack: %s\n", err);
            return 1;
        }
        return 0;
    }
    if (!strcmp(cmd, "add")) {
        if (argc < 3) { usage(stderr); return 2; }
        const char *label = argv[2], *plugin = NULL;
        int generator = 0;
        for (int i = 3; i < argc; ++i) {
            if (!strcmp(argv[i], "--plugin")) {
                if (i + 1 >= argc) { fprintf(stderr, "hururack: --plugin needs a value\n"); return 2; }
                plugin = argv[++i];
            } else if (!strcmp(argv[i], "--generator")) {
                generator = 1;
            } else {
                fprintf(stderr, "hururack: add: unexpected argument '%s'\n", argv[i]);
                return 2;
            }
        }
        return cmd_add(&r, label, plugin, hr_rack_fs(&r), generator);
    }
    if (!strcmp(cmd, "remove")) {
        int n;
        if (argc < 3 || parse_slot_arg(argv[2], &n) != 0) {
            fprintf(stderr, "hururack: remove needs a slot number\n");
            return 2;
        }
        if (n < 0 || n >= r.count) {
            fprintf(stderr, "hururack: no slot %d\n", n);
            return 1;
        }
        hr_rack_remove(&r, n);
        if (hr_rack_save(&r) != 0) { fprintf(stderr, "hururack: could not save\n"); return 1; }
        printf("removed slot %d\n", n);
        return 0;
    }
    if (!strcmp(cmd, "move")) {
        if (argc < 4) { usage(stderr); return 2; }
        int n;
        if (parse_slot_arg(argv[2], &n) != 0) {
            fprintf(stderr, "hururack: move needs a slot number\n");
            return 2;
        }
        int dir = !strcmp(argv[3], "up") ? -1 : (!strcmp(argv[3], "down") ? 1 : 0);
        if (!dir) { fprintf(stderr, "hururack: move needs 'up' or 'down'\n"); return 2; }
        if (hr_rack_move(&r, n, dir) != 0) {
            fprintf(stderr, "hururack: cannot move slot %d %s\n", n, argv[3]);
            return 1;
        }
        if (hr_rack_save(&r) != 0) { fprintf(stderr, "hururack: could not save\n"); return 1; }
        printf("slot %d moved %s\n", n, argv[3]);
        return 0;
    }
    if (!strcmp(cmd, "set")) {
        if (argc < 5) { usage(stderr); return 2; }
        int n;
        if (parse_slot_arg(argv[2], &n) != 0) {
            fprintf(stderr, "hururack: set needs a slot number\n");
            return 2;
        }
        return cmd_set(&r, n, argv + 3, argc - 3, hr_rack_fs(&r));
    }
    fprintf(stderr, "hururack: unknown command '%s'\n", cmd);
    usage(stderr);
    return 2;
}
