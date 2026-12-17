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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "hururack_emit.h"
#include "hururack_scan.h"
#include "hururack_state.h"
#include "ladspa_min.h"

static void usage(FILE *out)
{
    fprintf(out,
        "Usage: hururack COMMAND\n"
        "  --emit-conf [--target NAME]   print the PipeWire filter-chain config\n"
        "  --available                   list stereo LADSPA plugins (label, name, path)\n"
        "  --list                        list rack slots in chain order\n"
        "  --slot-of LABEL               print the slot index of LABEL (exit 1 if absent)\n"
        "  --describe N                  slot N with its controls, ranges and values\n"
        "  init                          create the default rack (hurusat + flexeq)\n"
        "  add LABEL [--plugin PATH]     append a slot with default controls\n"
        "  remove N                      remove slot N\n"
        "  move N up|down                reorder slot N\n"
        "  set N CTRL VALUE [CTRL VALUE ...]  set control(s) (index or name) on slot N\n"
        "State file: $HURURACK_RACK or $XDG_CONFIG_HOME/hururack/rack.conf\n");
}

static int is_number(const char *s)
{
    if (!*s) return 0;
    for (; *s; ++s) if (!isdigit((unsigned char)*s)) return 0;
    return 1;
}

static int find_ctrl(const HrPlugin *p, const char *arg)
{
    if (is_number(arg)) {
        long i = atol(arg);
        if (i >= 0 && i < p->n_ctrl) return (int)i;
        return -1;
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
    printf("slot %d  %s  %s  (%s)\n", n, p.label, p.name, p.plugin);
    for (int c = 0; c < p.n_ctrl; ++c) {
        float lo, hi, def;
        hr_ctrl_bounds(&p.ctrl[c], 48000, &lo, &hi, &def);
        float v = ctrl_value(s, &p.ctrl[c], c, 48000);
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
    hr_rack_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        fclose(f);
        printf("rack already exists: %s\n", path);
        return 0;
    }
    HrCatalog cat;
    char err[256] = "";
    hr_scan_catalog(&cat, err, sizeof(err));
    static const char *want[] = { "hurusat_sat", "flexeq_eq" };
    for (int i = 0; i < 2; ++i) {
        int k = hr_catalog_find(&cat, want[i]);
        if (k >= 0) hr_rack_add(r, &cat.item[k], 48000);
    }
    if (hr_rack_save(r) != 0) {
        fprintf(stderr, "hururack: could not write %s\n", path);
        return 1;
    }
    printf("created %s with %d slot(s)\n", path, r->count);
    cmd_list(r);
    return 0;
}

static int cmd_add(HrRack *r, const char *label, const char *plugin, int fs)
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
        float v = (float)atof(val_arg);
        float lo, hi, def;
        hr_ctrl_bounds(&p.ctrl[ci], fs, &lo, &hi, &def);
        if ((p.ctrl[ci].hint & LADSPA_HINT_BOUNDED_BELOW) && v < lo) v = lo;
        if ((p.ctrl[ci].hint & LADSPA_HINT_BOUNDED_ABOVE) && v > hi) v = hi;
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

int main(int argc, char **argv)
{
    if (argc < 2) { usage(stderr); return 2; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h")) { usage(stdout); return 0; }
    if (!strcmp(cmd, "--available")) return cmd_available();

    HrRack r;
    hr_rack_load(&r);

    if (!strcmp(cmd, "--list")) return cmd_list(&r);
    if (!strcmp(cmd, "--slot-of")) {
        if (argc < 3) { usage(stderr); return 2; }
        for (int i = 0; i < r.count; ++i) {
            if (!strcasecmp(r.slot[i].label, argv[2])) { printf("%d\n", i); return 0; }
        }
        return 1;
    }
    if (!strcmp(cmd, "init")) return cmd_init(&r);
    if (!strcmp(cmd, "--describe")) {
        if (argc < 3) { usage(stderr); return 2; }
        return cmd_describe(&r, atoi(argv[2]));
    }
    if (!strcmp(cmd, "--emit-conf")) {
        const char *target = NULL;
        for (int i = 2; i + 1 < argc; ++i)
            if (!strcmp(argv[i], "--target")) target = argv[i + 1];
        char err[256] = "";
        if (hr_emit_conf(stdout, &r, target, err, sizeof(err)) != 0) {
            fprintf(stderr, "hururack: %s\n", err);
            return 1;
        }
        return 0;
    }
    if (!strcmp(cmd, "add")) {
        if (argc < 3) { usage(stderr); return 2; }
        const char *label = argv[2], *plugin = NULL;
        for (int i = 3; i + 1 < argc; ++i)
            if (!strcmp(argv[i], "--plugin")) plugin = argv[i + 1];
        return cmd_add(&r, label, plugin, 48000);
    }
    if (!strcmp(cmd, "remove")) {
        if (argc < 3) { usage(stderr); return 2; }
        int n = atoi(argv[2]);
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
        int n = atoi(argv[2]);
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
        return cmd_set(&r, atoi(argv[2]), argv + 3, argc - 3, 48000);
    }
    fprintf(stderr, "hururack: unknown command '%s'\n", cmd);
    usage(stderr);
    return 2;
}
