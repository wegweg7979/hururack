/* hururack_emit.c - PipeWire filter-chain emission for the rack. */
#include "hururack_emit.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "hururack_scan.h"

/* Plugin paths, labels and port names come from state and from arbitrary
 * .so descriptors; none of them may break out of the SPA string they are
 * interpolated into. Writes s with JSON-style escapes (no surrounding quotes). */
static void fprint_escaped_n(FILE *out, const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (i < n && p[i]) {
        const unsigned char c = p[i];
        switch (c) {
        case '"':  fputs("\\\"", out); ++i; continue;
        case '\\': fputs("\\\\", out); ++i; continue;
        case '\n': fputs("\\n", out); ++i; continue;
        case '\r': fputs("\\r", out); ++i; continue;
        case '\t': fputs("\\t", out); ++i; continue;
        default: break;
        }
        if (c < 0x20) { fprintf(out, "\\u%04x", c); ++i; continue; }
        if (c < 0x80) { fputc(c, out); ++i; continue; }
        /* SPA's JSON parser wants valid UTF-8: pass well-formed sequences
         * through and replace malformed bytes with U+FFFD. */
        size_t len = 0;
        if (c >= 0xC2 && c <= 0xDF) len = 2;
        else if (c >= 0xE0 && c <= 0xEF) len = 3;
        else if (c >= 0xF0 && c <= 0xF4) len = 4;
        int ok = len > 0 && i + len <= n;
        if (ok) {
            for (size_t k = 1; k < len; ++k) {
                const unsigned char cc = p[i + k];
                if ((cc & 0xC0) != 0x80) { ok = 0; break; }
                if (k == 1) {
                    if (c == 0xE0 && cc < 0xA0) ok = 0;
                    else if (c == 0xED && cc >= 0xA0) ok = 0;
                    else if (c == 0xF0 && cc < 0x90) ok = 0;
                    else if (c == 0xF4 && cc >= 0x90) ok = 0;
                    if (!ok) break;
                }
            }
        }
        if (!ok) { fputs("\\ufffd", out); ++i; continue; }
        fwrite(p + i, 1, len, out);
        i += len;
    }
}

static void fprint_escaped(FILE *out, const char *s)
{
    fprint_escaped_n(out, s, strlen(s));
}

/* A Pulse sink-monitor source name ("<sink>.monitor"). */
static int ends_with_monitor(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    return n > 8 && strcmp(s + n - 8, ".monitor") == 0;
}

static int label_is_simple(const char *s)
{
    if (!*s) return 0;
    for (; *s; ++s)
        if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-') return 0;
    return 1;
}

int hr_latency_frames(void)
{
    const char *e = getenv("HURURACK_LATENCY");
    if (e && *e) {
        char *end = NULL;
        long v = strtol(e, &end, 10);
        if (end && !*end) {
            if (v == 0) return 0; /* explicit: PipeWire default quantum */
            if (v >= 32 && v <= 8192) return (int)v;
        }
    }
    return 256;
}

/* The owned clock config carries the mission-critical session settings:
 * a forced graph rate (every connected device resamples to it) and a
 * pinned quantum (quantum = min = max). Both go in ONE file the rack owns
 * and removes on `off`, so no user pipewire.conf is ever edited and an
 * auto/auto profile leaves no trace at all. */
int hr_emit_clock_conf(FILE *out, const HrRack *r)
{
    if (!r || (r->rate <= 0 && r->quantum <= 0)) return 1;
    fputs("# hururack - session audio clock profile (mission-critical)\n", out);
    fputs("# owned by hururack: removed when the rack is disabled/auto. Do not\n", out);
    fputs("# edit by hand - use `hururack-ctl rate|buffer` (values live in\n", out);
    fputs("# ~/.config/hururack/rack.conf).\n", out);
    fputs("context.properties = {\n", out);
    if (r->rate > 0) {
        fprintf(out, "    default.clock.rate          = %d\n", r->rate);
        fprintf(out, "    default.clock.allowed-rates = [ %d ]\n", r->rate);
    }
    if (r->quantum > 0) {
        fprintf(out, "    default.clock.quantum       = %d\n", r->quantum);
        fprintf(out, "    default.clock.min-quantum   = %d\n", r->quantum);
        fprintf(out, "    default.clock.max-quantum   = %d\n", r->quantum);
    }
    fputs("}\n", out);
    return 0;
}

/* Ordinary LADSPA labels stay bare (as existing configs/tests expect);
 * anything else is emitted as a quoted, escaped string. */
static void fprint_label(FILE *out, const char *s)
{
    if (label_is_simple(s)) { fputs(s, out); return; }
    fputc('"', out);
    fprint_escaped(out, s);
    fputc('"', out);
}

int hr_emit_conf(FILE *out, const HrRack *r, const char *target,
                 char *err, size_t errn)
{
    return hr_emit_conf_ex(out, r, target, NULL, err, errn);
}

int hr_emit_conf_ex(FILE *out, const HrRack *r, const char *target,
                    const char *input, char *err, size_t errn)
{
    /* Source-input mode: capture taps a named source instead of presenting
     * the rack.sink virtual sink. "system" is the historical default. */
    const int source_mode = input && *input && strcmp(input, "system") != 0;
    /* A sink monitor is a Pulse-layer name: the native graph has no
     * "<sink>.monitor" node to point at (pipewire-pulse synthesizes the
     * source). WirePlumber links a capture node to a sink's monitor ports
     * only when the stream asks for the sink (stream.capture.sink) and the
     * target is the sink itself, so the suffix comes off and the flag goes
     * on — the same config then works with or without the Pulse layer. */
    const int monitor_tap = source_mode && ends_with_monitor(input);
    if (!r || r->count <= 0) {
        if (err) snprintf(err, errn, "the rack is empty: add a plugin first");
        return -1;
    }
    if (r->count > HR_MAX_SLOTS) {
        if (err) snprintf(err, errn, "too many slots (max %d)", HR_MAX_SLOTS);
        return -1;
    }
    HrPlugin *pl = (HrPlugin *)calloc((size_t)r->count, sizeof(HrPlugin));
    if (!pl) { if (err) snprintf(err, errn, "out of memory"); return -1; }

    for (int i = 0; i < r->count; ++i) {
        char e[256] = "";
        if (hr_load_label(r->slot[i].plugin, r->slot[i].label, &pl[i],
                          e, sizeof(e)) != 0) {
            if (err) snprintf(err, errn, "slot %d (%s): %s", i, r->slot[i].label,
                              e[0] ? e : "cannot load plugin");
            free(pl);
            return -1;
        }
        if (!pl[i].stereo) {
            if (err) snprintf(err, errn,
                              "slot %d (%s): needs 2 audio in / 2 out, has %d / %d",
                              i, r->slot[i].label, pl[i].n_in, pl[i].n_out);
            free(pl);
            return -1;
        }
    }

    fprintf(out, "# hururack - PipeWire filter chain (%d slot%s:", r->count,
            r->count == 1 ? "" : "s");
    for (int i = 0; i < r->count; ++i)
        fprintf(out, "%s%s", i ? " -> " : " ", r->slot[i].label);
    fprintf(out, ")\n");
    const int lat = hr_latency_frames();
    const int fs = hr_rack_fs(r); /* a forced graph rate sizes the latency fraction and SR-scaled defaults */
    if (lat > 0)
        fprintf(out, "# node latency request: %d/%d frames (~%.1f ms; $HURURACK_LATENCY)\n\n",
                lat, fs, lat * 1000.0 / fs);
    else
        fprintf(out, "# node latency: PipeWire default quantum ($HURURACK_LATENCY=0)\n\n");
    if (source_mode) {
        fputs("# input: source ", out);
        fprint_escaped(out, input);
        fputs(" (capture target; no virtual sink)\n\n", out);
    }
    fprintf(out, "# generated by hururack --emit-conf from the rack state\n\n");
    fprintf(out, "context.modules = [\n");
    fprintf(out, "    {   name = libpipewire-module-filter-chain\n");
    fprintf(out, "        flags = [ nofail ]\n");
    fprintf(out, "        args = {\n");
    fprintf(out, "            node.description = \"hururack\"\n");
    fprintf(out, "            media.name       = \"hururack audio chain\"\n");
    fprintf(out, "            filter.graph = {\n");
    fprintf(out, "                nodes = [\n");
    for (int i = 0; i < r->count; ++i) {
        const HrSlot *s = &r->slot[i];
        fprintf(out, "                    {\n");
        fprintf(out, "                        type   = ladspa\n");
        fprintf(out, "                        name   = s%d\n", i);
        fputs("                        plugin = \"", out);
        fprint_escaped(out, s->plugin);
        fputs("\"\n", out);
        fputs("                        label  = ", out);
        fprint_label(out, s->label);
        fputc('\n', out);
        if (pl[i].n_ctrl > 0) {
            fprintf(out, "                        control = {\n");
            for (int c = 0; c < pl[i].n_ctrl; ++c) {
                float v = hr_ctrl_default(&pl[i].ctrl[c], fs);
                for (int k = 0; k < s->n_ctrl; ++k)
                    if (s->ctrl_idx[k] == c) { v = s->ctrl_val[k]; break; }
                if (!isfinite(v)) v = hr_ctrl_default(&pl[i].ctrl[c], fs);
                if (!isfinite(v)) v = 0.0f;
                if (hr_ctrl_is_integer(&pl[i].ctrl[c]))
                    fprintf(out, "                            %d = %d\n", c, (int)(v + (v < 0 ? -0.5f : 0.5f)));
                else
                    fprintf(out, "                            %d = %.6g\n", c, (double)v);
            }
            fprintf(out, "                        }\n");
        }
        fprintf(out, "                    }\n");
    }
    fprintf(out, "                ]\n");
    if (r->count > 1) {
        fprintf(out, "                links = [\n");
        for (int i = 0; i + 1 < r->count; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                fputs("                    { output = \"s", out);
                fprintf(out, "%d:", i);
                fprint_escaped(out, pl[i].out_names[ch]);
                fputs("\" input = \"s", out);
                fprintf(out, "%d:", i + 1);
                fprint_escaped(out, pl[i + 1].in_names[ch]);
                fputs("\" }\n", out);
            }
        }
        fprintf(out, "                ]\n");
    }
    fputs("                inputs  = [ \"s0:", out);
    fprint_escaped(out, pl[0].in_names[0]);
    fputs("\" \"s0:", out);
    fprint_escaped(out, pl[0].in_names[1]);
    fputs("\" ]\n", out);
    fprintf(out, "                outputs = [ \"s%d:", r->count - 1);
    fprint_escaped(out, pl[r->count - 1].out_names[0]);
    fprintf(out, "\" \"s%d:", r->count - 1);
    fprint_escaped(out, pl[r->count - 1].out_names[1]);
    fputs("\" ]\n", out);
    fprintf(out, "            }\n");
    /* A generator slot makes sound on its own, so the chain must keep
     * processing while nothing feeds rack.sink: passive nodes only run
     * while a player feeds them. Explicit per-slot flag in state;
     * labels ending in _synth imply it for states predating the flag. */
    int has_generator = 0;
    for (int i = 0; i < r->count; ++i) {
        const size_t n = strlen(r->slot[i].label);
        if (r->slot[i].generator) has_generator = 1;
        else if (n > 6 && strcmp(r->slot[i].label + n - 6, "_synth") == 0) has_generator = 1;
    }
    fprintf(out, "            capture.props = {\n");
    if (source_mode) {
        /* Tap the selected source (mic or sink monitor): the capture stream
         * is an ordinary input stream, so no media.class — WirePlumber
         * links target.object -> capture and nothing is presented as a
         * playable sink. Playback below still feeds the output sink. */
        fprintf(out, "                node.name        = \"rack.capture\"\n");
        fprintf(out, "                node.description = \"hururack\"\n");
        fprintf(out, "                audio.channels   = 2\n");
        fprintf(out, "                audio.position   = [ FL FR ]\n");
        if (lat > 0) {
            fprintf(out, "                node.latency     = \"%d/%d\"\n", lat, fs);
            fprintf(out, "                node.lock-quantum = true\n");
            fprintf(out, "                priority.session = 2000\n");
        }
        if (!has_generator) fprintf(out, "                node.passive     = true\n");
        if (monitor_tap) fprintf(out, "                stream.capture.sink = true\n");
        fputs("                target.object    = \"", out);
        /* A monitor tap targets the sink itself: its monitor ports are what
         * WirePlumber connects when stream.capture.sink is set. */
        if (monitor_tap) fprint_escaped_n(out, input, strlen(input) - 8);
        else fprint_escaped(out, input);
        fputs("\"\n", out);
    } else {
        fprintf(out, "                node.name        = \"rack.sink\"\n");
        fprintf(out, "                node.description = \"hururack\"\n");
        fprintf(out, "                media.class      = \"Audio/Sink\"\n");
        fprintf(out, "                audio.channels   = 2\n");
        fprintf(out, "                audio.position   = [ FL FR ]\n");
        if (lat > 0) {
            fprintf(out, "                node.latency     = \"%d/%d\"\n", lat, fs);
            fprintf(out, "                node.lock-quantum = true\n");
            fprintf(out, "                priority.session = 2000\n");
        }
        if (!has_generator) fprintf(out, "                node.passive     = true\n");
    }
    fprintf(out, "            }\n");
    fprintf(out, "            playback.props = {\n");
    fprintf(out, "                node.name    = \"rack.playback\"\n");
    if (lat > 0) fprintf(out, "                node.latency = \"%d/%d\"\n", lat, fs);
    if (lat > 0) {
        fprintf(out, "                node.lock-quantum = true\n");
        fprintf(out, "                priority.session = 2000\n");
    }
    if (!has_generator) fprintf(out, "                node.passive = true\n");
    if (target && *target) {
        fputs("                node.target  = \"", out);
        fprint_escaped(out, target);
        fputs("\"\n", out);
    }
    fprintf(out, "            }\n");
    fprintf(out, "        }\n");
    fprintf(out, "    }\n");
    fprintf(out, "]\n");
    free(pl);
    return 0;
}
