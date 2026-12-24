/* rack_check.c - scanner, state round-trip and emitter checks for hururack. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hururack_emit.h"
#include "hururack_scan.h"
#include "hururack_state.h"

static int fails, checks;
static void check(int cond, const char *what)
{
    ++checks;
    printf("%s  %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) fails++;
}

static long slurp(FILE *f, char *buf, size_t n)
{
    fflush(f);
    rewind(f);
    size_t got = fread(buf, 1, n - 1, f);
    buf[got] = 0;
    return (long)got;
}

/* Start a fresh capture in the same tmpfile (rewind alone leaves the old tail). */
static void reset_file(FILE *f)
{
    fflush(f);
    if (ftruncate(fileno(f), 0) != 0) { /* best effort */ }
    rewind(f);
}

int main(void)
{
    HrCatalog cat;
    char err[256] = "";
    check(hr_scan_catalog(&cat, err, sizeof(err)) == 0 && cat.count > 0,
          "catalog scans the LADSPA directories");
    printf("     %d stereo labels found\n", cat.count);

    int has_hs = hr_catalog_find(&cat, "hurusat_sat");
    int has_eq = hr_catalog_find(&cat, "flexeq_eq");
    check(has_hs >= 0, "catalog lists hurusat_sat (from ~/.local/lib/ladspa)");
    check(has_eq >= 0, "catalog lists flexeq_eq");
    /* sorted by label */
    int sorted = 1;
    for (int i = 1; i < cat.count; ++i)
        if (strcasecmp(cat.item[i - 1].label, cat.item[i].label) > 0) sorted = 0;
    check(sorted, "catalog is sorted by label");
    /* every catalog entry is stereo and carries port names */
    int stereo_ok = 1;
    for (int i = 0; i < cat.count; ++i) {
        const HrPlugin *p = &cat.item[i];
        if (!p->stereo || p->n_in != 2 || p->n_out != 2 || !p->in_names[0][0] ||
            !p->out_names[0][0])
            stereo_ok = 0;
    }
    check(stereo_ok, "every catalog entry is 2-in/2-out with port names");
    /* Everything below dereferences cat.item[has_hs]/[has_eq]: stop here
     * with a clean failure instead of indexing item[-1] on a machine
     * where our plugins are not installed. */
    if (has_hs < 0 || has_eq < 0) {
        printf("\n%d checks, %d failures (our LADSPA plugins not found; "
               "install hurusat/flexeq or set LADSPA_PATH)\n", checks, fails + 1);
        return 1;
    }
    if (has_hs >= 0) {
        const HrPlugin *p = &cat.item[has_hs];
        check(!strcmp(p->in_names[0], "Input L") && !strcmp(p->in_names[1], "Input R") &&
              !strcmp(p->out_names[0], "Output L") &&
              !strcmp(p->out_names[1], "Output R"),
              "hurusat port names are Input/Output L/R");
        check(p->n_ctrl == 1 && !strcmp(p->ctrl[0].name, "Bypass") &&
              hr_ctrl_default(&p->ctrl[0], 48000) == 0.0f,
              "hurusat has one Bypass control, default 0");
    }

    /* ---- state round-trip in a scratch state file ---- */
    char dir[] = "/tmp/hrackXXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char path[512];
    snprintf(path, sizeof(path), "%s/rack.conf", dir);
    setenv("HURURACK_RACK", path, 1);

    HrRack r;
    hr_rack_load(&r);
    check(r.count == 0, "missing state file loads as an empty rack");
    check(hr_rack_add(&r, &cat.item[has_hs], 48000) == 0, "add hurusat slot");
    check(hr_rack_add(&r, &cat.item[has_eq], 48000) == 1, "add flexeq slot");
    check(hr_rack_save(&r) == 0, "save rack state");

    HrRack r2;
    hr_rack_load(&r2);
    check(r2.count == 2 && !strcmp(r2.slot[0].label, "hurusat_sat") &&
          !strcmp(r2.slot[1].label, "flexeq_eq"),
          "reload keeps the two slots in order");
    check(!strcmp(r2.slot[0].plugin, cat.item[has_hs].plugin) &&
          !strcmp(r2.slot[1].plugin, cat.item[has_eq].plugin),
          "reload keeps the plugin paths");
    check(r2.slot[0].n_ctrl == 1 && r2.slot[0].ctrl_val[0] == 0.0f,
          "slot stored its default control value");

    check(hr_rack_set(&r2, 1, 0, 1.0f) == 0, "set flexeq Bypass = 1");
    hr_rack_save(&r2);
    HrRack r3;
    hr_rack_load(&r3);
    check(r3.slot[1].n_ctrl == 1 && fabsf(r3.slot[1].ctrl_val[0] - 1.0f) < 1e-6f,
          "set value round-trips through the state file");

    /* hand-edited state: junk lines must not corrupt the rack */
    FILE *hf = fopen(path, "w");
    fprintf(hf, "slot = hurusat_sat \"%s\"\ngenerator = 1\ncontrol = 0 nan\ncontrol = 0 0.25\ncontrol = 0 0.75\ncontrol = -2 9\ncontrol = 99 9\n",
            cat.item[has_hs].plugin);
    fprintf(hf, "slot = broken_no_path\ncontrol = 0 1\n");
    fclose(hf);
    HrRack hx;
    check(hr_rack_load(&hx) == 0 && hx.count == 1,
          "a slot line without a plugin path is skipped, not fused to the previous slot");
    check(hx.slot[0].n_ctrl == 1 && fabsf(hx.slot[0].ctrl_val[0] - 0.75f) < 1e-6f,
          "non-finite/negative/huge control lines are dropped; a duplicate index replaces");
    check(hx.slot[0].generator == 1, "generator = 1 line loads onto its slot");

    /* unreadable state is an error, not an empty rack */
    chmod(path, 0000);
    check(hr_rack_load(&hx) != 0, "an unreadable state file fails to load");
    chmod(path, 0644);

    /* set rejects non-finite values; save leaves no temp file behind */
    check(hr_rack_load(&hx) == 0 && hx.count == 1, "state reloads after permissions restored");
    check(hr_rack_set(&hx, 0, 0, NAN) != 0, "hr_rack_set refuses NaN");
    check(hr_rack_save(&hx) == 0, "save after hand-edited load");
    char tmpname[600];
    snprintf(tmpname, sizeof(tmpname), "%s.tmp%ld", path, (long)getpid());
    check(access(tmpname, F_OK) != 0, "atomic save leaves no temp file");

    /* move down swaps 0 and 1, move up restores */
    check(hr_rack_move(&r3, 0, +1) == 0 && !strcmp(r3.slot[0].label, "flexeq_eq") &&
          !strcmp(r3.slot[1].label, "hurusat_sat"),
          "move down swaps slot 0 and 1");
    check(hr_rack_move(&r3, 0, -1) != 0, "move up from slot 0 is refused");
    check(hr_rack_move(&r3, 1, -1) == 0 && !strcmp(r3.slot[0].label, "hurusat_sat"),
          "move up swaps back");
    check(hr_rack_move(&r3, 1, +1) != 0, "move down from the last slot is refused");

    /* ---- emitter ---- */
    char *out = (char *)malloc(65536);
    FILE *f = tmpfile();
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0,
          "emit-conf renders a two-slot chain");
    slurp(f, out, 65536);
    check(strstr(out, "plugin = \"") && strstr(out, "/hurusat.so\"") &&
          strstr(out, "label  = hurusat_sat") && strstr(out, "label  = flexeq_eq"),
          "emit names both plugins and labels");
    check(strstr(out, "name   = s0") && strstr(out, "name   = s1"),
          "emit names the nodes s0/s1");
    check(strstr(out, "output = \"s0:Output L\" input = \"s1:Input L\"") &&
          strstr(out, "output = \"s0:Output R\" input = \"s1:Input R\""),
          "emit links s0 L/R outputs into s1 L/R inputs");
    check(strstr(out, "inputs  = [ \"s0:Input L\" \"s0:Input R\" ]") &&
          strstr(out, "outputs = [ \"s1:Output L\" \"s1:Output R\" ]"),
          "graph inputs are slot 0 in, outputs are the last slot out");
    check(strstr(out, "control = {") && strstr(out, "0 = 0"),
          "emit writes control blocks from state/defaults");
    check(strstr(out, "node.name        = \"rack.sink\"") &&
          strstr(out, "media.class      = \"Audio/Sink\"") &&
          strstr(out, "node.target  = \"hw.sink\"") &&
          strstr(out, "flags = [ nofail ]"),
          "emit produces the rack sink + playback target + nofail");
    check(strstr(out, "0 = 1") != NULL, "emit writes the slot's stored control value (Bypass 1)");

    /* single slot: no links section */
    HrRack one;
    one.count = 1;
    one.slot[0] = r.slot[0];
    reset_file(f);
    check(hr_emit_conf(f, &one, NULL, err, sizeof(err)) == 0, "emit renders a one-slot chain");
    slurp(f, out, 65536);
    check(!strstr(out, "links =") && strstr(out, "inputs  = [ \"s0:Input L\"") &&
          strstr(out, "outputs = [ \"s0:Output L\" \"s0:Output R\" ]"),
          "one-slot chain has no links and s0 in/out");
    check(!strstr(out, "node.target"), "no target means no node.target line");

    /* empty rack is rejected */
    HrRack empty;
    memset(&empty, 0, sizeof(empty));
    check(hr_emit_conf(f, &empty, "hw.sink", err, sizeof(err)) != 0 &&
          strstr(err, "empty") != NULL,
          "empty rack is refused with a clear message");

    /* missing plugin is rejected */
    HrRack broken;
    broken.count = 1;
    snprintf(broken.slot[0].plugin, sizeof(broken.slot[0].plugin), "%s/nope.so", dir);
    snprintf(broken.slot[0].label, sizeof(broken.slot[0].label), "nope");
    check(hr_emit_conf(f, &broken, "hw.sink", err, sizeof(err)) != 0 &&
          strstr(err, "slot 0") != NULL,
          "a missing plugin fails emission naming the slot");

    /* sample-rate selection: $HURURACK_FS or the 48000 fallback */
    setenv("HURURACK_FS", "44100", 1);
    check(hr_default_fs() == 44100, "hr_default_fs honours HURURACK_FS");
    setenv("HURURACK_FS", "garbage", 1);
    check(hr_default_fs() == 48000, "hr_default_fs falls back to 48000 on garbage");
    unsetenv("HURURACK_FS");

    /* ---- latency selection: $HURURACK_LATENCY frames (default 256, 0 = off) ---- */
    unsetenv("HURURACK_LATENCY");
    check(hr_latency_frames() == 256, "hr_latency_frames defaults to 256 frames");
    setenv("HURURACK_LATENCY", "512", 1);
    check(hr_latency_frames() == 512, "hr_latency_frames honours HURURACK_LATENCY");
    setenv("HURURACK_LATENCY", "0", 1);
    check(hr_latency_frames() == 0, "HURURACK_LATENCY=0 disables the latency request");
    setenv("HURURACK_LATENCY", "garbage", 1);
    check(hr_latency_frames() == 256, "hr_latency_frames falls back to 256 on garbage");
    setenv("HURURACK_LATENCY", "16", 1);
    check(hr_latency_frames() == 256, "hr_latency_frames rejects implausibly small values");

    unsetenv("HURURACK_LATENCY");
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0,
          "emit renders with the default latency request");
    slurp(f, out, 65536);
    int lat_lines = 0;
    for (const char *p = out; (p = strstr(p, "node.latency")) != NULL; ++p) ++lat_lines;
    check(lat_lines == 2 && strstr(out, "\"256/48000\"") != NULL,
          "both chain ends request node.latency 256/48000 by default");
    setenv("HURURACK_LATENCY", "0", 1);
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "node.latency") == NULL),
          "HURURACK_LATENCY=0 emits no node.latency (PipeWire default quantum)");
    setenv("HURURACK_LATENCY", "512", 1);
    setenv("HURURACK_FS", "44100", 1);
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "\"512/44100\"") != NULL),
          "latency request scales to HURURACK_FS (512/44100)");
    unsetenv("HURURACK_LATENCY");
    unsetenv("HURURACK_FS");

    /* ---- input selection: source mode taps a source, no virtual sink ---- */
    reset_file(f);
    check(hr_emit_conf_ex(f, &r3, "hw.sink", "alsa_input.testmic", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "target.object    = \"alsa_input.testmic\"") != NULL),
          "source-input mode emits a capture target.object for the selected source");
    slurp(f, out, 65536);
    check(strstr(out, "node.name        = \"rack.capture\"") != NULL &&
          strstr(out, "\"rack.sink\"") == NULL,
          "source-input mode names the capture rack.capture and presents no rack.sink");
    check(strstr(out, "node.target  = \"hw.sink\"") != NULL,
          "source-input mode still pins playback to the output sink");
    reset_file(f);
    check(hr_emit_conf_ex(f, &r3, "hw.sink", "system", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "\"rack.sink\"") != NULL &&
           strstr(out, "target.object") == NULL),
          "input=system is exactly the legacy virtual-sink mode");
    reset_file(f);
    check(hr_emit_conf_ex(f, &r3, "hw.sink", "we\"ird", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "target.object    = \"we\\\"ird\"") != NULL),
          "source names are escaped in the capture target");

    /* A Pulse sink monitor ("<sink>.monitor") is not a native node: the
     * capture must ask for the sink's monitor ports instead (WP links that
     * only with stream.capture.sink), so the suffix is stripped. */
    reset_file(f);
    check(hr_emit_conf_ex(f, &r3, "hw.sink", "alsa_output.test-speakers.monitor", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536),
           strstr(out, "stream.capture.sink = true") != NULL &&
           strstr(out, "target.object    = \"alsa_output.test-speakers\"") != NULL &&
           strstr(out, "target.object    = \"alsa_output.test-speakers.monitor\"") == NULL),
          "a .monitor input becomes a native sink tap (stream.capture.sink, no suffix)");
    reset_file(f);
    check(hr_emit_conf_ex(f, &r3, "hw.sink", "alsa_input.testmic", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536),
           strstr(out, "stream.capture.sink") == NULL &&
           strstr(out, "target.object    = \"alsa_input.testmic\"") != NULL),
          "a microphone input stays a plain capture target");

    /* ---- hermetic fixture plugin ($HURURACK_FIXTURE_SO, tests/) ---- */
    const char *fix = getenv("HURURACK_FIXTURE_SO");
    if (fix && *fix) {
        HrPlugin fp;
        check(hr_load_label(fix, "fixture_weird", &fp, err, sizeof(err)) == 0 && fp.stereo,
              "fixture plugin loads as stereo despite interleaved ports");
        check(!strcmp(fp.in_names[0], "In \"L\"") && !strcmp(fp.in_names[1], "In \\ R") &&
              !strcmp(fp.out_names[0], "Out \"L\"") && !strcmp(fp.out_names[1], "Out R"),
              "fixture port names arrive in port order, verbatim");
        float lo, hi;
        hr_ctrl_range(&fp.ctrl[0], 48000, 0.5f, &lo, &hi);
        check(lo == 0.0f && hi == 2.0f,
              "hr_ctrl_range synthesizes 0..value*4 for an unbounded control");
        HrRack fr;
        memset(&fr, 0, sizeof(fr));
        fr.count = 2;
        for (int i = 0; i < 2; ++i) {
            snprintf(fr.slot[i].plugin, sizeof(fr.slot[i].plugin), "%s", fix);
            snprintf(fr.slot[i].label, sizeof(fr.slot[i].label), "fixture_weird");
        }
        reset_file(f);
        check(hr_emit_conf(f, &fr, "hw.sink", err, sizeof(err)) == 0,
              "emit renders a fixture->fixture chain");
        slurp(f, out, 65536);
        check(strstr(out, "output = \"s0:Out \\\"L\\\"\" input = \"s1:In \\\"L\\\"\"") != NULL &&
              strstr(out, "\"s0:In \\\\ R\"") != NULL,
              "quotes/backslashes in port names are escaped in the emitted config");
        check(strstr(out, "node.passive") != NULL,
              "effect-only fixture chain stays passive");
        fr.slot[0].generator = 1;
        reset_file(f);
        check(hr_emit_conf(f, &fr, "hw.sink", err, sizeof(err)) == 0 &&
              (slurp(f, out, 65536), strstr(out, "node.passive") == NULL),
              "generator flag (no _synth label) makes the chain non-passive");
    }

    fclose(f);
    free(out);
    char rm[600];
    snprintf(rm, sizeof(rm), "rm -rf '%s'", dir);
    if (system(rm) != 0) { /* best effort */ }
    printf("\n%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
