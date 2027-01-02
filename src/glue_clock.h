/* glue_clock.h - the shared transport clock file for the huru* suite.
 *
 * One mmap'd file in $HURURACK_CLOCK (or $XDG_RUNTIME_DIR/hururack-clock-
 * <uid>.shared) carries the musical transport shared by hururack and every
 * generator instrument that follows it (autodrums, hurukey's arpeggiator,
 * ...):
 *
 *   - bpm (quarter-note BPM), swing (0..0.75) and playing (0/1);
 *   - a CLOCK_MONOTONIC anchor: anchor_beat is the quarter-note position at
 *     anchor_mono_ns, so consumers derive the same absolute musical position
 *     from `beat_at()` instead of counting locally -> zero cumulative drift
 *     and mid-bar joins land in phase;
 *   - epoch, incremented by the writer on every change (tempo, swing,
 *     transport, re-anchor), so audio threads resync their local
 *     sample-accurate counters only when something actually changed.
 *
 * All fields are written under a seqlock (`seq`, same protocol as
 * glue_shared); writers serialize through a sibling .lock file.  The file
 * only exists while the master clock is active: `glue_clock_disable()` sets
 * active=0 and removes it, and readers fall back to their standalone
 * behavior when the path is absent/inactive.
 *
 * Keep this file in sync with the vendored copies in autodrums/glue/ and
 * hururack/src/glue_clock.*.
 */
#ifndef GLUE_CLOCK_H
#define GLUE_CLOCK_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define GLUE_CLOCK_MAGIC       0x484B434Cu /* "HKCL" */
#define GLUE_CLOCK_SCHEMA      1u
#define GLUE_CLOCK_SIZE        4096u
#define GLUE_CLOCK_DEFAULT_BPM 124.0
#define GLUE_CLOCK_BPM_MIN     20.0
#define GLUE_CLOCK_BPM_MAX     300.0
#define GLUE_CLOCK_SWING_MAX   0.75

/* Snapshot of the shared clock (plain values, no atomics). */
typedef struct {
    double bpm;                    /* quarter-note BPM, 20..300 */
    double swing;                  /* 0..0.75 */
    int playing;                   /* 0/1 */
    int active;                    /* 0 = disabled, 1 = live master clock */
    unsigned long long epoch;      /* bumps on every writer change */
    double anchor_beat;            /* quarter-note position at anchor_mono_ns */
    long long anchor_mono_ns;      /* CLOCK_MONOTONIC ns of the anchor */
    long long updated_mono_ns;     /* CLOCK_MONOTONIC ns of the last write */
} GlueClock;

/* The mmap'd file layout.  Audio threads never write this. */
typedef struct {
    uint32_t magic;
    int fs;                        /* advisory graph sample rate (0 unknown) */
    uint32_t schema;
    volatile unsigned int seq;     /* seqlock: odd = writer updating */
    double bpm;
    double swing;
    int playing;
    int active;
    unsigned long long epoch;
    double anchor_beat;
    long long anchor_mono_ns;
    long long updated_mono_ns;
} GlueClockShared;

/* Path-change aware reader for audio threads (no allocation after init). */
typedef struct {
    GlueClockShared *sh;
    char path[512];
    int have_path;
    int have_stat;
    dev_t dev;
    ino_t ino;
    long long next_check_ns;
} GlueClockReader;

#ifdef __cplusplus
extern "C" {
#endif

/* Default path: $HURURACK_CLOCK if set, else
 * $XDG_RUNTIME_DIR/hururack-clock-<uid>.shared.  Returns -1 when neither
 * variable is usable. */
int glue_clock_default_path(char *buf, size_t n);

/* CLOCK_MONOTONIC in nanoseconds. */
long long glue_clock_mono_ns(void);

/* Map the clock file.  create=0 leaves a missing file alone (NULL).
 * create=1 creates/initialises it with safe defaults (bpm 124, stopped,
 * inactive) and bumps it to active on the first apply(). */
GlueClockShared *glue_clock_open(const char *path, int create);
void glue_clock_close(GlueClockShared *sh);

/* Read a seqlock-consistent snapshot.  Returns 1 when the mapping has the
 * right magic/schema and a stable sequence number; *out then carries
 * `active` too (readers check it). */
int glue_clock_read(const GlueClockShared *sh, GlueClock *out);

/* Low-level write of a complete snapshot (clamps values, writes seqlock). */
int glue_clock_write(GlueClockShared *sh, const GlueClock *c);

/* Continuous quarter-note position at mono_ns: anchor_beat + elapsed * bpm
 * / 60 while playing, anchor_beat while stopped. */
double glue_clock_beat_at(const GlueClock *c, long long mono_ns);

/* Apply changes preserving musical continuity (re-anchors anchor_beat at
 * now_ns under the old tempo before applying the new bpm/swing/playing).
 * Flags select which fields change:
 *   GLUE_CLOCK_SET_BPM / _SWING / _PLAYING.
 * Creates/activates the file when missing or inactive (starting from the
 * given values for unset fields: default bpm, swing 0, stopped).
 * Bumps epoch only when something actually changed.  Fills *out with the
 * resulting snapshot.  Returns 0 on success, -1 on I/O failure. */
enum {
    GLUE_CLOCK_SET_BPM     = 1u << 0,
    GLUE_CLOCK_SET_SWING   = 1u << 1,
    GLUE_CLOCK_SET_PLAYING = 1u << 2
};
int glue_clock_apply(const char *path, unsigned flags, double bpm, double swing,
                     int playing, long long now_ns, GlueClock *out);

/* Disable the clock (active=0) and remove the file so new readers fall back
 * to standalone.  A no-op when the file does not exist. */
void glue_clock_disable(const char *path);

/* ---- audio-thread reader ---- */

/* Resolve the default path and prepare a reader.  Returns 0 when a path is
 * available, -1 when stand-alone (no XDG_RUNTIME_DIR / HURURACK_CLOCK). */
int glue_clock_reader_open(GlueClockReader *r);
void glue_clock_reader_close(GlueClockReader *r);

/* Read the live clock snapshot; returns 1 only when the file exists, is
 * valid and `active`.  Re-stats the path at most every ~200 ms so a clock
 * created/removed/replaced after the plugin started is picked up, without
 * touching the filesystem on every audio block.  On 0 the caller should
 * fall back to its standalone behavior. */
int glue_clock_reader_read(GlueClockReader *r, long long now_ns, GlueClock *out);

#ifdef __cplusplus
}
#endif

#endif
