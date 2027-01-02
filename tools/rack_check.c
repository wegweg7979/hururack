/* rack_check.c - scanner, state round-trip and emitter checks for hururack. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "glue_clock.h"
#include "hururack_emit.h"
#include "hururack_scan.h"
#include "hururack_state.h"
#include "ladspa_min.h"

static int fails, checks;
static void check(int cond, const char *what)
{
    ++checks;
    printf("%s  %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) fails++;
}

/* Falsifiable clock-profile expectations. Both halves default to auto/0;
 * the preset lists are the whole contract. */
static void check_clock_profile(void)
{
    HrRack r;
    memset(&r, 0, sizeof(r));
    check(hr_clock_rate_valid(0) && hr_clock_rate_valid(44100) &&
          hr_clock_rate_valid(48000) && hr_clock_rate_valid(88200) &&
          hr_clock_rate_valid(96000) && hr_clock_rate_valid(192000) &&
          !hr_clock_rate_valid(22050) && !hr_clock_rate_valid(12345) &&
          !hr_clock_rate_valid(-48000),
          "clock rates: 0(auto)/44100/48000/88200/96000/192000 only");
    check(hr_clock_quantum_valid(0) && hr_clock_quantum_valid(128) &&
          hr_clock_quantum_valid(256) && hr_clock_quantum_valid(512) &&
          hr_clock_quantum_valid(1024) && hr_clock_quantum_valid(2048) &&
          !hr_clock_quantum_valid(100) && !hr_clock_quantum_valid(8192) &&
          !hr_clock_quantum_valid(-256),
          "clock quanta: 0(auto)/128/256/512/1024/2048 only");
    check(hr_rack_set_clock(&r, 48000, 256) == 0 && r.rate == 48000 && r.quantum == 256,
          "hr_rack_set_clock stores a valid profile");
    check(hr_rack_set_clock(&r, 48000, 999) != 0 && r.rate == 48000 && r.quantum == 256,
          "hr_rack_set_clock refuses an invalid quantum and keeps the old profile");
    check(hr_rack_set_clock(&r, 12345, 256) != 0 &&
          hr_rack_set_clock(&r, 48000, -1) != 0,
          "hr_rack_set_clock refuses an invalid rate / negative quantum");
    check(hr_rack_set_clock(&r, 0, 0) == 0 && r.rate == 0 && r.quantum == 0,
          "hr_rack_set_clock stores auto/auto");
}

/* Shared musical transport clock: deterministic anchor math, continuity on
 * tempo/swing/transport changes, epoch changes only on real edits, and the
 * reader picking up create/replace/disable. */
static void check_transport_clock(void)
{
    char dir[] = "/tmp/hrtclockXXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return; }
    char path[512];
    snprintf(path, sizeof(path), "%s/clock.shared", dir);

    GlueClock c;
    const long long t0 = 1000000000000LL;
    check(glue_clock_apply(path, GLUE_CLOCK_SET_BPM | GLUE_CLOCK_SET_SWING |
                                  GLUE_CLOCK_SET_PLAYING,
                           120.0, 0.1, 1, t0, &c) == 0 &&
          c.active == 1 && c.bpm == 120.0 && c.swing == 0.1 && c.playing == 1 &&
          c.anchor_beat == 0.0 && c.anchor_mono_ns == t0 && c.epoch == 1,
          "clock create playing at 120 BPM anchors beat 0 at t0 (epoch 1)");
    check(fabs(glue_clock_beat_at(&c, t0) - 0.0) < 1e-9 &&
          fabs(glue_clock_beat_at(&c, t0 + 500000000LL) - 1.0) < 1e-9 &&
          fabs(glue_clock_beat_at(&c, t0 + 2000000000LL) - 4.0) < 1e-9,
          "beat_at: 120 BPM advances 2 beats/s from the anchor");

    GlueClockShared *sh = glue_clock_open(path, 0);
    GlueClock rd;
    check(sh != NULL && glue_clock_read(sh, &rd) && rd.active && rd.bpm == 120.0 &&
          rd.epoch == c.epoch && fabs(rd.anchor_beat - c.anchor_beat) < 1e-9,
          "shared clock reads back the written snapshot");
    if (sh) glue_clock_close(sh);

    /* tempo change re-anchors at the current beat: no jump, new rate after */
    const long long t1 = t0 + 1000000000LL; /* beat 2.0 at 120 BPM */
    check(glue_clock_apply(path, GLUE_CLOCK_SET_BPM, 60.0, 0.0, 0, t1, &c) == 0 &&
          c.bpm == 60.0 && c.playing == 1 && fabs(c.anchor_beat - 2.0) < 1e-9 &&
          c.anchor_mono_ns == t1 && c.epoch == 2,
          "tempo change to 60 preserves playing, re-anchors at beat 2 (epoch 2)");
    check(fabs(glue_clock_beat_at(&c, t1 + 1000000000LL) - 3.0) < 1e-9,
          "after the tempo change the beat advances 1/s instead of 2/s");

    /* swing-only change bumps epoch, keeps position */
    const long long t2 = t1 + 500000000LL; /* beat 2.5 */
    check(glue_clock_apply(path, GLUE_CLOCK_SET_SWING, 0.0, 0.25, 0, t2, &c) == 0 &&
          c.swing == 0.25 && fabs(c.anchor_beat - 2.5) < 1e-9 && c.epoch == 3,
          "swing change re-anchors at the current beat (epoch 3)");

    /* stop freezes the beat; play resumes from the frozen position */
    const long long t3 = t2 + 500000000LL; /* beat 3.0 */
    check(glue_clock_apply(path, GLUE_CLOCK_SET_PLAYING, 0, 0, 0, t3, &c) == 0 &&
          c.playing == 0 && fabs(c.anchor_beat - 3.0) < 1e-9 && c.epoch == 4,
          "stop freezes the transport at beat 3 (epoch 4)");
    check(fabs(glue_clock_beat_at(&c, t3 + 10000000000LL) - 3.0) < 1e-9,
          "while stopped beat_at stays at the frozen position");
    const long long t4 = t3 + 10000000000LL;
    check(glue_clock_apply(path, GLUE_CLOCK_SET_PLAYING, 0, 0, 1, t4, &c) == 0 &&
          c.playing == 1 && fabs(c.anchor_beat - 3.0) < 1e-9 &&
          c.anchor_mono_ns == t4 && c.epoch == 5,
          "play resumes from the frozen beat without jumping (epoch 5)");
    check(fabs(glue_clock_beat_at(&c, t4 + 1000000000LL) - 4.0) < 1e-9,
          "resumed 60 BPM clock advances one beat per second");

    /* no-op apply does not bump epoch or re-anchor */
    GlueClock same = c;
    check(glue_clock_apply(path, GLUE_CLOCK_SET_BPM | GLUE_CLOCK_SET_SWING |
                                  GLUE_CLOCK_SET_PLAYING,
                           60.0, 0.25, 1, t4 + 2000000000LL, &c) == 0 &&
          c.epoch == same.epoch && c.anchor_mono_ns == same.anchor_mono_ns &&
          fabs(c.anchor_beat - same.anchor_beat) < 1e-9,
          "re-applying identical settings is a no-op (epoch/anchor untouched)");

    /* clamping; mimic defaults when only playing is set */
    check(glue_clock_apply(path, GLUE_CLOCK_SET_BPM | GLUE_CLOCK_SET_SWING,
                           9999.0, -3.0, 0, t4, &c) == 0 &&
          c.bpm <= GLUE_CLOCK_BPM_MAX && c.bpm >= GLUE_CLOCK_BPM_MIN &&
          c.swing >= 0.0 && c.swing <= GLUE_CLOCK_SWING_MAX,
          "clock apply clamps out-of-range BPM/swing");

    /* reader tracks create/disable/replace via periodic path re-stat */
    char rpath[512];
    snprintf(rpath, sizeof(rpath), "%s/reader.shared", dir);
    setenv("HURURACK_CLOCK", rpath, 1);
    GlueClockReader rdr;
    GlueClock got;
    check(glue_clock_reader_open(&rdr) == 0 &&
          glue_clock_reader_read(&rdr, t0, &got) == 0,
          "clock reader is inactive when the file is missing");
    check(glue_clock_apply(rpath, GLUE_CLOCK_SET_BPM | GLUE_CLOCK_SET_PLAYING,
                           100.0, 0.0, 1, t0, &c) == 0 &&
          glue_clock_reader_read(&rdr, t0 + 300000000LL, &got) == 1 &&
          got.bpm == 100.0 && got.playing == 1,
          "clock reader attaches when the file appears");
    glue_clock_disable(rpath);
    check(glue_clock_reader_read(&rdr, t0 + 600000000LL, &got) == 0,
          "clock reader goes inactive after disable/unlink");
    check(glue_clock_apply(rpath, GLUE_CLOCK_SET_PLAYING, 0, 0, 1,
                           t0 + 900000000LL, &c) == 0 &&
          glue_clock_reader_read(&rdr, t0 + 1200000000LL, &got) == 1 &&
          got.playing == 1 && got.bpm == GLUE_CLOCK_DEFAULT_BPM,
          "clock reader re-attaches to a recreated clock file");
    glue_clock_reader_close(&rdr);
    glue_clock_disable(rpath);
    unsetenv("HURURACK_CLOCK");

    char rm[600];
    snprintf(rm, sizeof(rm), "rm -rf '%s'", dir);
    if (system(rm) != 0) { /* best effort */ }
}

/* DEFAULT_LOW/DEFAULT_HIGH are fractions of a bounded range; without both
 * bounds the computed fraction would be meaningless, so they fall back to
 * the descriptor default (or 1.0), like DEFAULT_MIDDLE already did. */
static void check_ctrl_defaults(void)
{
    HrCtrl c;
    memset(&c, 0, sizeof(c));
    c.lo = 0.0f; c.hi = 1.0f; c.def = 0.3f;
    c.hint = LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE
             | LADSPA_HINT_DEFAULT_LOW;
    check(fabsf(hr_ctrl_default(&c, 48000) - 0.25f) < 1e-6f,
          "DEFAULT_LOW with both bounds is 25% of the range");
    c.hint = LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_DEFAULT_LOW;
    check(fabsf(hr_ctrl_default(&c, 48000) - 0.3f) < 1e-6f,
          "DEFAULT_LOW without an upper bound falls back to the descriptor default");
    c.hint = LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE
             | LADSPA_HINT_DEFAULT_HIGH;
    check(fabsf(hr_ctrl_default(&c, 48000) - 0.75f) < 1e-6f,
          "DEFAULT_HIGH with both bounds is 75% of the range");
    c.hint = LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_HIGH;
    c.def = 0.0f;
    check(fabsf(hr_ctrl_default(&c, 48000) - 1.0f) < 1e-6f,
          "DEFAULT_HIGH without a lower bound falls back to 1.0 when no default is set");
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
    check_clock_profile();
    check_transport_clock();
    check_ctrl_defaults();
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

    /* master transport settings persist as top-level tempo=/swing= lines */
    check(r3.tempo == HR_TEMPO_DEFAULT && r3.swing == 0.0,
          "default transport is 124 BPM with no swing");
    check(!hr_transport_valid(19.0, 0.0) && !hr_transport_valid(301.0, 0.0) &&
          !hr_transport_valid(120.0, -0.1) && !hr_transport_valid(120.0, 0.8) &&
          !hr_transport_valid(NAN, 0.0),
          "hr_transport_valid rejects out-of-range/non-finite BPM and swing");
    check(hr_rack_set_transport(&r3, 128.5, 0.25) == 0 &&
          hr_rack_set_transport(&r3, 0.0, 0.0) != 0 &&
          r3.tempo == 128.5 && r3.swing == 0.25,
          "hr_rack_set_transport accepts valid values, refuses invalid ones");
    {
        HrRack tr;
        check(hr_rack_save(&r3) == 0 && hr_rack_load(&tr) == 0 &&
              fabs(tr.tempo - 128.5) < 1e-9 && fabs(tr.swing - 0.25) < 1e-9,
              "tempo/swing round-trip through rack.conf");
    }
    {
        FILE *cf = fopen(path, "r");
        char cbuf[4096] = "";
        if (cf) { size_t n = fread(cbuf, 1, sizeof(cbuf) - 1, cf); cbuf[n] = 0; fclose(cf); }
        check(strstr(cbuf, "tempo = 128.5") != NULL && strstr(cbuf, "swing = 0.25") != NULL,
              "state file stores tempo = / swing = lines");
    }

    /* hand-edited state: junk lines must not corrupt the rack */
    FILE *hf = fopen(path, "w");
    fprintf(hf, "tempo = 99999\nswing = -1\ntempo = 120x\n"
                "slot = hurusat_sat \"%s\"\ngenerator = 1\ncontrol = 0 nan\ncontrol = 0 0.25\ncontrol = 0 0.75\ncontrol = -2 9\ncontrol = 99 9\n",
            cat.item[has_hs].plugin);
    fprintf(hf, "slot = broken_no_path\ncontrol = 0 1\n");
    fclose(hf);
    HrRack hx;
    check(hr_rack_load(&hx) == 0 && hx.count == 1,
          "a slot line without a plugin path is skipped, not fused to the previous slot");
    check(hx.slot[0].n_ctrl == 1 && fabsf(hx.slot[0].ctrl_val[0] - 0.75f) < 1e-6f,
          "non-finite/negative/huge control lines are dropped; a duplicate index replaces");
    check(hx.slot[0].generator == 1, "generator = 1 line loads onto its slot");
    check(hx.tempo == HR_TEMPO_DEFAULT && hx.swing == 0.0,
          "hand-edited invalid tempo/swing values are ignored (defaults stay)");

    /* Known suite generators are inferred from the label when an older or
     * hand-written state file has no generator = 1 line: autodrums and
     * hurusampler make sound on their own, so the chain must stay non-passive. */
    check(hr_label_is_generator("autodrums") && hr_label_is_generator("hurusampler") &&
          hr_label_is_generator("hurukey_synth") && hr_label_is_generator("hurusynth_synth") &&
          hr_label_is_generator("my_synth") &&
          !hr_label_is_generator("hurusat_sat") && !hr_label_is_generator("flexeq_eq") &&
          !hr_label_is_generator("huruecho_tape_echo") && !hr_label_is_generator(""),
          "hr_label_is_generator: *_synth, autodrums, hurusampler only");
    {
        char genpath[512];
        snprintf(genpath, sizeof(genpath), "%s/gen.conf", dir);
        FILE *gf = fopen(genpath, "w");
        fprintf(gf, "slot = autodrums \"%s\"\ncontrol = 0 0\n"
                    "slot = hurusampler \"/nonexistent/hurusampler.so\"\n"
                    "slot = flexeq_eq \"%s\"\n",
                cat.item[has_hs].plugin, cat.item[has_eq].plugin);
        fclose(gf);
        setenv("HURURACK_RACK", genpath, 1);
        HrRack gi;
        check(hr_rack_load(&gi) == 0 && gi.count == 3 &&
              gi.slot[0].generator == 1 && gi.slot[1].generator == 1 &&
              gi.slot[2].generator == 0,
              "state load infers generator for autodrums/hurusampler, not for effects");
        setenv("HURURACK_RACK", path, 1);
        unlink(genpath);
    }

    /* unreadable state is an error, not an empty rack */
    chmod(path, 0000);
    check(hr_rack_load(&hx) != 0, "an unreadable state file fails to load");
    chmod(path, 0644);

    /* set rejects non-finite values; save leaves no temp file behind */
    check(hr_rack_load(&hx) == 0 && hx.count == 1, "state reloads after permissions restored");
    check(hr_rack_set(&hx, 0, 0, NAN) != 0, "hr_rack_set refuses NaN");
    check(hr_rack_save(&hx) == 0, "save after hand-edited load");

    /* clock profile persists as top-level rate=/quantum= lines */
    check(hr_rack_set_clock(&hx, 48000, 256) == 0, "set the clock profile on the loaded rack");
    check(hr_rack_save(&hx) == 0, "save with a clock profile");
    {
        FILE *cf = fopen(path, "r");
        char cbuf[4096] = "";
        if (cf) { size_t n = fread(cbuf, 1, sizeof(cbuf) - 1, cf); cbuf[n] = 0; fclose(cf); }
        check(strstr(cbuf, "rate = 48000") != NULL && strstr(cbuf, "quantum = 256") != NULL,
              "state file stores rate = / quantum = lines");
    }
    HrRack hc;
    check(hr_rack_load(&hc) == 0 && hc.rate == 48000 && hc.quantum == 256,
          "clock profile round-trips through the state file");
    check(hr_rack_set_clock(&hc, 0, 0) == 0 && hr_rack_save(&hc) == 0,
          "clearing the clock profile saves");
    check(hr_rack_load(&hc) == 0 && hc.rate == 0 && hc.quantum == 0,
          "auto/auto round-trips as no lines");
    /* a hand-edited non-preset value is ignored, never clamped in */
    {
        FILE *hf2 = fopen(path, "r");
        char buf2[8192] = "";
        if (hf2) { size_t n = fread(buf2, 1, sizeof(buf2) - 1, hf2); buf2[n] = 0; fclose(hf2); }
        FILE *wf = fopen(path, "w");
        fprintf(wf, "rate = 12345\nquantum = 999\nrate = 48000x\n%s", buf2);
        fclose(wf);
    }
    check(hr_rack_load(&hc) == 0 && hc.rate == 0 && hc.quantum == 0,
          "hand-edited non-preset clock values are ignored (no clamped-in rate)");
    check(hr_rack_load(&hc) == 0 && hc.count == 1,
          "clock lines do not disturb the slots");

    /* '#' starts a comment only outside a quoted plugin path */
    {
        FILE *qf = fopen(path, "w");
        fprintf(qf, "slot = hashy \"/tmp/no#such/plugin.so\" # trailing comment\n"
                    "control = 0 0.5 # inline comment\n");
        fclose(qf);
        HrRack hq;
        check(hr_rack_load(&hq) == 0 && hq.count == 1 &&
              !strcmp(hq.slot[0].plugin, "/tmp/no#such/plugin.so") &&
              hq.slot[0].n_ctrl == 1 && fabsf(hq.slot[0].ctrl_val[0] - 0.5f) < 1e-6f,
              "a '#' inside a quoted plugin path is kept; real comments are still stripped");
    }

    /* more slots than the rack can hold is an error, never a silent truncation */
    {
        FILE *tf = fopen(path, "w");
        for (int i = 0; i <= HR_MAX_SLOTS; ++i)
            fprintf(tf, "slot = s%d \"/tmp/p.so\"\n", i);
        fclose(tf);
        HrRack ht;
        check(hr_rack_load(&ht) != 0,
              "a state file with more than HR_MAX_SLOTS slots fails to load instead of truncating");
    }

    hr_rack_save(&hc); /* restore a clean state for the emitter checks below */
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

    /* node.lock-quantum + session priority ride with the latency request */
    unsetenv("HURURACK_LATENCY");
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0,
          "emit renders with the default latency request");
    slurp(f, out, 65536);
    int lat_lines = 0, lock_lines = 0, prio_lines = 0;
    for (const char *p = out; (p = strstr(p, "node.latency")) != NULL; ++p) ++lat_lines;
    for (const char *p = out; (p = strstr(p, "node.lock-quantum")) != NULL; ++p) ++lock_lines;
    for (const char *p = out; (p = strstr(p, "priority.session")) != NULL; ++p) ++prio_lines;
    check(lat_lines == 2 && strstr(out, "\"256/48000\"") != NULL,
          "both chain ends request node.latency 256/48000 by default");
    check(lock_lines == 2 && prio_lines == 2 &&
          lock_lines == lat_lines && prio_lines == lat_lines,
          "lock-quantum and priority.session ride with every node.latency request");
    setenv("HURURACK_LATENCY", "0", 1);
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "node.latency") == NULL &&
           strstr(out, "node.lock-quantum") == NULL &&
           strstr(out, "priority.session = 2000") == NULL),
          "HURURACK_LATENCY=0 emits no node.latency, no lock, no priority (PipeWire default quantum)");
    setenv("HURURACK_LATENCY", "512", 1);
    setenv("HURURACK_FS", "44100", 1);
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "\"512/44100\"") != NULL),
          "latency request scales to HURURACK_FS (512/44100)");
    unsetenv("HURURACK_LATENCY");
    unsetenv("HURURACK_FS");

    /* a forced rate sizes the latency fraction (256/96000, not 256/48000) */
    check(hr_rack_set_clock(&r3, 96000, 256) == 0, "set a 96 kHz profile on the emitter rack");
    unsetenv("HURURACK_LATENCY");
    reset_file(f);
    check(hr_emit_conf(f, &r3, "hw.sink", err, sizeof(err)) == 0 &&
          (slurp(f, out, 65536), strstr(out, "\"256/96000\"") != NULL &&
           strstr(out, "\"256/48000\"") == NULL),
          "forced 96000 rate sizes node.latency as 256/96000");
    check(hr_rack_set_clock(&r3, 0, 0) == 0, "restore auto/auto on the emitter rack");

    /* owned clock config emitter: shapes + auto/auto */
    {
        HrRack cr;
        memset(&cr, 0, sizeof(cr));
        cr.rate = 48000; cr.quantum = 256;
        reset_file(f);
        check(hr_emit_clock_conf(f, &cr) == 0 &&
              (slurp(f, out, 65536),
               strstr(out, "default.clock.rate          = 48000") != NULL &&
               strstr(out, "default.clock.allowed-rates = [ 48000 ]") != NULL &&
               strstr(out, "default.clock.quantum       = 256") != NULL &&
               strstr(out, "default.clock.min-quantum   = 256") != NULL &&
               strstr(out, "default.clock.max-quantum   = 256") != NULL),
              "clock config carries rate + allowed-rates + pinned quantum");
        cr.rate = 0;
        reset_file(f);
        check(hr_emit_clock_conf(f, &cr) == 0 &&
              (slurp(f, out, 65536),
               strstr(out, "default.clock.rate") == NULL &&
               strstr(out, "default.clock.quantum       = 256") != NULL),
              "quantum-only profile emits no rate lines");
        cr.rate = 48000; cr.quantum = 0;
        reset_file(f);
        check(hr_emit_clock_conf(f, &cr) == 0 &&
              (slurp(f, out, 65536),
               strstr(out, "default.clock.rate          = 48000") != NULL &&
               strstr(out, "default.clock.quantum") == NULL),
              "rate-only profile emits no quantum lines");
        cr.rate = 0; cr.quantum = 0;
        reset_file(f);
        check(hr_emit_clock_conf(f, &cr) == 1 &&
              (slurp(f, out, 65536), out[0] == 0),
              "auto/auto emits nothing (return 1, empty output)");
    }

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

        /* A *_synth label implies a generator at emit time too (the
         * emitter's fallback for racks built without hr_rack_load/add). */
        fr.slot[0].generator = 0;
        snprintf(fr.slot[0].label, sizeof(fr.slot[0].label), "fixture_synth");
        reset_file(f);
        check(hr_emit_conf(f, &fr, "hw.sink", err, sizeof(err)) == 0 &&
              (slurp(f, out, 65536), strstr(out, "node.passive") == NULL),
              "a _synth label is emitted non-passive without the flag");
        snprintf(fr.slot[0].label, sizeof(fr.slot[0].label), "fixture_weird");
        reset_file(f);
        check(hr_emit_conf(f, &fr, "hw.sink", err, sizeof(err)) == 0 &&
              (slurp(f, out, 65536), strstr(out, "node.passive") != NULL),
              "a plain effect label stays passive without the flag");

        /* UTF-8 port names: valid sequences pass through, bad bytes become U+FFFD */
        HrPlugin fu;
        check(hr_load_label(fix, "fixture_utf8", &fu, err, sizeof(err)) == 0 &&
              !strcmp(fu.in_names[0], "In \xC3\xA9") &&
              (unsigned char)fu.in_names[1][3] == 0xFF,
              "fixture UTF-8 plugin loads its raw port names");
        HrRack fur;
        memset(&fur, 0, sizeof(fur));
        fur.count = 1;
        snprintf(fur.slot[0].plugin, sizeof(fur.slot[0].plugin), "%s", fix);
        snprintf(fur.slot[0].label, sizeof(fur.slot[0].label), "fixture_utf8");
        reset_file(f);
        check(hr_emit_conf(f, &fur, "hw.sink", err, sizeof(err)) == 0 &&
              (slurp(f, out, 65536),
               strstr(out, "In \xC3\xA9") != NULL &&
               strstr(out, "In \\ufffd") != NULL &&
               strstr(out, "In \\xff") == NULL),
              "emitter passes valid UTF-8 and replaces malformed bytes with U+FFFD");
    }

    fclose(f);
    free(out);
    char rm[600];
    snprintf(rm, sizeof(rm), "rm -rf '%s'", dir);
    if (system(rm) != 0) { /* best effort */ }
    printf("\n%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
