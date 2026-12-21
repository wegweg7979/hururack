/* fixture_ladspa.c - tiny hermetic LADSPA plugin for rack_check.
 *
 * Deliberately awkward like real system plugins: a control port first,
 * interleaved L/R audio ports, quotes and a backslash in port names,
 * and an unbounded control (no range hints). rack_check exercises
 * scan ordering, the unbounded-range helper and emitter escaping
 * against it via $HURURACK_FIXTURE_SO, so those checks no longer
 * depend on plugins installed on the machine running the tests.
 */
#include "ladspa_min.h"

#include <stdlib.h>

static const char *names[] = {
    "Gain \"x\"",  /* control 0 (unbounded, no default hint) */
    "In \"L\"",    /* audio in 0 */
    "Out \"L\"",   /* audio out 0 */
    "In \\ R",     /* audio in 1 */
    "Out R",       /* audio out 1 */
};

static const LADSPA_PortDescriptor descs[] = {
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
};

static const LADSPA_PortRangeHint hints[] = {
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
};

static LADSPA_Handle inst(const LADSPA_Descriptor *d, unsigned long sr)
{
    (void)d; (void)sr;
    return calloc(1, 1);
}

static void conn(LADSPA_Handle h, unsigned long p, LADSPA_Data *loc)
{
    (void)h; (void)p; (void)loc;
}

static void runx(LADSPA_Handle h, unsigned long n)
{
    (void)h; (void)n;
}

static void clean(LADSPA_Handle h) { free(h); }

static const LADSPA_Descriptor desc = {
    9999, "fixture_weird", 0, "Fixture Weird", "hururack tests", "none",
    5, descs, (const char **)names, hints, NULL,
    inst, conn, NULL, runx, NULL, NULL, NULL, clean,
};

const LADSPA_Descriptor *ladspa_descriptor(unsigned long i)
{
    return i == 0 ? &desc : NULL;
}
