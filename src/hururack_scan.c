/* hururack_scan.c - LADSPA catalog + descriptor inspection (dlopen). */
#include "hururack_scan.h"
#include "ladspa_min.h"

#include <dirent.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

typedef const LADSPA_Descriptor *(*HrDescFn)(unsigned long index);

static void fill_entry(const LADSPA_Descriptor *d, const char *path, HrPlugin *p)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->plugin, sizeof(p->plugin), "%s", path);
    snprintf(p->label, sizeof(p->label), "%s", d->Label ? d->Label : "");
    snprintf(p->name, sizeof(p->name), "%s", d->Name ? d->Name : "");
    p->uid = d->UniqueID;
    /* A malformed .so must not crash the host: without the port arrays
     * there is nothing trustworthy to read, so the entry stays non-stereo. */
    if (!d->PortDescriptors || !d->PortNames || !d->PortRangeHints) return;
    for (int i = 0; i < d->PortCount; ++i) {
        const LADSPA_PortDescriptor pd = d->PortDescriptors[i];
        if (!LADSPA_IS_PORT_AUDIO(pd)) continue;
        if (LADSPA_IS_PORT_INPUT(pd)) {
            if (p->n_in < HR_MAX_AUDIO)
                snprintf(p->in_names[p->n_in++], HR_NAME_LEN, "%s",
                         d->PortNames[i] ? d->PortNames[i] : "");
        } else if (LADSPA_IS_PORT_OUTPUT(pd)) {
            if (p->n_out < HR_MAX_AUDIO)
                snprintf(p->out_names[p->n_out++], HR_NAME_LEN, "%s",
                         d->PortNames[i] ? d->PortNames[i] : "");
        }
    }
    for (int i = 0; i < d->PortCount; ++i) {
        const LADSPA_PortDescriptor pd = d->PortDescriptors[i];
        if (!(LADSPA_IS_PORT_CONTROL(pd) && LADSPA_IS_PORT_INPUT(pd))) continue;
        if (p->n_ctrl >= HR_MAX_CTRL) break;
        HrCtrl *c = &p->ctrl[p->n_ctrl];
        c->index = p->n_ctrl;
        snprintf(c->name, sizeof(c->name), "%s", d->PortNames[i] ? d->PortNames[i] : "");
        const LADSPA_PortRangeHint *h = &d->PortRangeHints[i];
        c->hint = h->HintDescriptor;
        c->lo = h->LowerBound;
        c->hi = h->UpperBound;
        c->def = 0.0f;
        p->n_ctrl++;
    }
    p->stereo = (p->n_in == 2 && p->n_out == 2);
}

static int cmp_entry(const void *a, const void *b)
{
    const HrPlugin *pa = (const HrPlugin *)a, *pb = (const HrPlugin *)b;
    int c = strcasecmp(pa->label, pb->label);
    if (c) return c;
    return strcmp(pa->plugin, pb->plugin);
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

/* Scan one .so, appending every stereo-capable label to the catalog. */
static void scan_so(const char *path, HrCatalog *cat)
{
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
    HrDescFn fn = (HrDescFn)dlsym(lib, "ladspa_descriptor");
    if (!fn) { dlclose(lib); return; }
    /* Bounded: a malformed .so whose descriptor function never returns NULL
     * must not hang the scanner. */
    for (unsigned long i = 0; cat->count < HR_MAX_LABELS && i < 4096; ++i) {
        const LADSPA_Descriptor *d = fn(i);
        if (!d) break;
        HrPlugin tmp;
        fill_entry(d, path, &tmp);
        if (!tmp.stereo) continue; /* v1 chains stereo plugins only */
        cat->item[cat->count++] = tmp;
    }
    dlclose(lib);
}

int hr_scan_catalog(HrCatalog *cat, char *err, size_t errn)
{
    (void)err; (void)errn;
    cat->count = 0;
    char dirs[16][HR_PATH_LEN];
    int nd = 0;
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(dirs[nd++], HR_PATH_LEN, "%s/.local/lib/ladspa", home);
        snprintf(dirs[nd++], HR_PATH_LEN, "%s/.ladspa", home);
    }
    const char *lp = getenv("LADSPA_PATH");
    if (lp && *lp) {
        char buf[1024];
        snprintf(buf, sizeof(buf), "%s", lp);
        for (char *tok = strtok(buf, ":"); tok && nd < 12; tok = strtok(NULL, ":"))
            snprintf(dirs[nd++], HR_PATH_LEN, "%s", tok);
    }
    snprintf(dirs[nd++], HR_PATH_LEN, "/usr/local/lib/ladspa");
    snprintf(dirs[nd++], HR_PATH_LEN, "/usr/lib64/ladspa");
    snprintf(dirs[nd++], HR_PATH_LEN, "/usr/lib/ladspa");

    for (int di = 0; di < nd; ++di) {
        /* skip duplicate directory names in LADSPA_PATH */
        int dup = 0;
        for (int dj = 0; dj < di; ++dj)
            if (!strcmp(dirs[di], dirs[dj])) { dup = 1; break; }
        if (dup) continue;
        DIR *dp = opendir(dirs[di]);
        if (!dp) continue;
        /* collect and sort names so emission order is deterministic */
        char names[128][1300];
        int nn = 0;
        struct dirent *de;
        while ((de = readdir(dp)) && nn < 128) {
            const char *n = de->d_name;
            size_t l = strlen(n);
            if (l < 4 || strcmp(n + l - 3, ".so")) continue;
            snprintf(names[nn], sizeof(names[0]), "%.500s/%.255s", dirs[di], n);
            nn++;
        }
        closedir(dp);
        qsort(names, (size_t)nn, sizeof(names[0]), cmp_name);
        for (int k = 0; k < nn; ++k) scan_so(names[k], cat);
    }
    qsort(cat->item, (size_t)cat->count, sizeof(cat->item[0]), cmp_entry);
    return 0;
}

int hr_load_label(const char *plugin, const char *label, HrPlugin *out,
                  char *err, size_t errn)
{
    if (!plugin || !*plugin || !label || !*label) {
        if (err) snprintf(err, errn, "missing plugin path or label");
        return -1;
    }
    void *lib = dlopen(plugin, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        if (err) snprintf(err, errn, "cannot load %s: %s", plugin, dlerror());
        return -1;
    }
    HrDescFn fn = (HrDescFn)dlsym(lib, "ladspa_descriptor");
    if (!fn) {
        if (err) snprintf(err, errn, "%s is not a LADSPA plugin (no ladspa_descriptor)", plugin);
        dlclose(lib);
        return -1;
    }
    int found = 0;
    for (unsigned long i = 0; i < 4096; ++i) {
        const LADSPA_Descriptor *d = fn(i);
        if (!d) break;
        if (d->Label && !strcmp(d->Label, label)) {
            fill_entry(d, plugin, out);
            found = 1;
            break;
        }
    }
    dlclose(lib);
    if (!found) {
        if (err) snprintf(err, errn, "no LADSPA label '%s' in %s", label, plugin);
        return -1;
    }
    return 0;
}

int hr_catalog_find(const HrCatalog *cat, const char *label)
{
    for (int i = 0; i < cat->count; ++i)
        if (!strcasecmp(cat->item[i].label, label)) return i;
    return -1;
}

void hr_ctrl_bounds(const HrCtrl *c, int fs, float *lo, float *hi, float *def)
{
    const float sr = (float)(fs > 0 ? fs : 48000);
    const int scale = (c->hint & LADSPA_HINT_SAMPLE_RATE) != 0;
    *lo = scale ? c->lo * sr : c->lo;
    *hi = scale ? c->hi * sr : c->hi;
    *def = scale ? c->def * sr : c->def;
}

void hr_ctrl_range(const HrCtrl *c, int fs, float value, float *lo, float *hi)
{
    float def;
    hr_ctrl_bounds(c, fs, lo, hi, &def);
    if (!(c->hint & LADSPA_HINT_BOUNDED_BELOW)) *lo = 0.0f;
    if (!(c->hint & LADSPA_HINT_BOUNDED_ABOVE)) *hi = value > 0.0f ? value * 4.0f : 2.0f;
    if (*hi <= *lo) *hi = *lo + 2.0f;
}

float hr_ctrl_default(const HrCtrl *c, int fs)
{
    float lo, hi, def;
    hr_ctrl_bounds(c, fs, &lo, &hi, &def);
    const int h = c->hint;
    const int dm = h & LADSPA_HINT_DEFAULT_MASK;
    switch (dm) {
    case LADSPA_HINT_DEFAULT_0:      return 0.0f;
    case LADSPA_HINT_DEFAULT_1:      return 1.0f;
    case LADSPA_HINT_DEFAULT_100:    return 100.0f;
    case LADSPA_HINT_DEFAULT_440:    return 440.0f;
    case LADSPA_HINT_DEFAULT_44100:  return 44100.0f;
    case LADSPA_HINT_DEFAULT_48000:  return 48000.0f;
    case LADSPA_HINT_DEFAULT_MINIMUM: return lo;
    case LADSPA_HINT_DEFAULT_MAXIMUM: return hi;
    case LADSPA_HINT_DEFAULT_LOW:
        if ((h & LADSPA_HINT_BOUNDED_BELOW) && (h & LADSPA_HINT_BOUNDED_ABOVE)) {
            if ((h & LADSPA_HINT_LOGARITHMIC) && lo > 0.0f && hi > lo)
                return (float)(lo * pow(hi / lo, 0.25));
            return lo + 0.25f * (hi - lo);
        }
        return def != 0.0f ? def : 1.0f;
    case LADSPA_HINT_DEFAULT_MIDDLE:
        if ((h & LADSPA_HINT_BOUNDED_BELOW) && (h & LADSPA_HINT_BOUNDED_ABOVE)) {
            if (h & LADSPA_HINT_LOGARITHMIC) return (float)sqrt((double)lo * hi);
            return 0.5f * (lo + hi);
        }
        return def != 0.0f ? def : 1.0f;
    case LADSPA_HINT_DEFAULT_HIGH:
        if ((h & LADSPA_HINT_BOUNDED_BELOW) && (h & LADSPA_HINT_BOUNDED_ABOVE)) {
            if ((h & LADSPA_HINT_LOGARITHMIC) && lo > 0.0f && hi > lo)
                return (float)(lo * pow(hi / lo, 0.75));
            return lo + 0.75f * (hi - lo);
        }
        return def != 0.0f ? def : 1.0f;
    default:
        return def;
    }
}

int hr_default_fs(void)
{
    const char *e = getenv("HURURACK_FS");
    if (e && *e) {
        char *end = NULL;
        long v = strtol(e, &end, 10);
        if (end && !*end && v >= 8000 && v <= 384000) return (int)v;
    }
    return 48000;
}

int hr_ctrl_is_log(const HrCtrl *c) { return (c->hint & LADSPA_HINT_LOGARITHMIC) != 0; }
int hr_ctrl_is_integer(const HrCtrl *c) { return (c->hint & LADSPA_HINT_INTEGER) != 0; }
