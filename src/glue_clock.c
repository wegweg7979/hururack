/* glue_clock.c - shared transport clock file (see glue_clock.h).
 * Same mmap/seqlock conventions as glue_shared.c, kept self-contained so
 * hururack, autodrums and hurukey can each vendor one small C file. */
#include "glue_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double clamp_double_nan(double v, double lo, double hi, double dflt)
{
    if (!isfinite(v)) return dflt;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int glue_clock_default_path(char *buf, size_t n)
{
    if (!buf || !n) return -1;
    const char *env = getenv("HURURACK_CLOCK");
    if (env && *env) return snprintf(buf, n, "%s", env) < (int)n ? 0 : -1;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime) return -1;
    return snprintf(buf, n, "%s/hururack-clock-%ld.shared", runtime, (long)getuid()) < (int)n
               ? 0 : -1;
}

long long glue_clock_mono_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000000000LL + (long long)ts.tv_nsec;
}

static int clock_valid(const GlueClockShared *sh)
{
    return sh && sh->magic == GLUE_CLOCK_MAGIC && sh->schema == GLUE_CLOCK_SCHEMA;
}

/* Acquire the writer lock file (opened per call so it is safe across fork). */
static int writer_lock(const char *path)
{
    char lockpath[600];
    int n = snprintf(lockpath, sizeof(lockpath), "%s.lock", path);
    if (n < 0 || n >= (int)sizeof(lockpath)) return -1;
    int fd = open(lockpath, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX) != 0) { close(fd); return -1; }
    return fd;
}

static void writer_unlock(int fd)
{
    if (fd < 0) return;
    flock(fd, LOCK_UN);
    close(fd);
}

/* Open (create=1 may initialise) without taking the writer lock; used by
 * glue_clock_open() and internally by apply (which already holds it). */
static GlueClockShared *clock_open_locked(const char *path, int create)
{
    if (!path || !*path) return NULL;
    int fd = open(path, O_RDWR | (create ? O_CREAT : 0) | O_CLOEXEC, 0600);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return NULL; }
    if ((size_t)st.st_size < GLUE_CLOCK_SIZE) {
        if (!create) { close(fd); return NULL; }
        if (ftruncate(fd, (off_t)GLUE_CLOCK_SIZE) != 0) { close(fd); return NULL; }
        st.st_size = (off_t)GLUE_CLOCK_SIZE;
    }
    void *mem = mmap(NULL, GLUE_CLOCK_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (mem == MAP_FAILED) return NULL;
    GlueClockShared *sh = (GlueClockShared *)mem;
    if (!clock_valid(sh)) {
        if (!create) { munmap(mem, GLUE_CLOCK_SIZE); return NULL; }
        /* Initialise a fresh/foreign file.  The lock in glue_clock_open()
         * (or apply) serializes this against other writers. */
        memset(mem, 0, GLUE_CLOCK_SIZE);
        sh->fs = 0;
        sh->bpm = GLUE_CLOCK_DEFAULT_BPM;
        sh->swing = 0.0;
        sh->playing = 0;
        sh->active = 0;
        sh->epoch = 0;
        sh->anchor_beat = 0.0;
        sh->anchor_mono_ns = glue_clock_mono_ns();
        sh->updated_mono_ns = sh->anchor_mono_ns;
        __atomic_store_n(&sh->seq, 2u, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        /* Publish the header last so a concurrent reader never accepts a
         * half-initialised mapping. */
        sh->schema = GLUE_CLOCK_SCHEMA;
        sh->magic = GLUE_CLOCK_MAGIC;
    }
    return sh;
}

GlueClockShared *glue_clock_open(const char *path, int create)
{
    if (!path || !*path) return NULL;
    if (!create) return clock_open_locked(path, 0);
    int lfd = writer_lock(path);
    if (lfd < 0) return NULL;
    GlueClockShared *sh = clock_open_locked(path, 1);
    writer_unlock(lfd);
    return sh;
}

void glue_clock_close(GlueClockShared *sh)
{
    if (sh) munmap(sh, GLUE_CLOCK_SIZE);
}

int glue_clock_read(const GlueClockShared *sh, GlueClock *out)
{
    if (!clock_valid(sh) || !out) return 0;
    for (int attempt = 0; attempt < 8; ++attempt) {
        unsigned s1 = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
        if (s1 & 1u) continue;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        GlueClock c;
        c.bpm = sh->bpm;
        c.swing = sh->swing;
        c.playing = sh->playing;
        c.active = sh->active;
        c.epoch = sh->epoch;
        c.anchor_beat = sh->anchor_beat;
        c.anchor_mono_ns = sh->anchor_mono_ns;
        c.updated_mono_ns = sh->updated_mono_ns;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        unsigned s2 = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
        if (s1 != s2) continue;
        *out = c;
        return 1;
    }
    return 0;
}

int glue_clock_write(GlueClockShared *sh, const GlueClock *c)
{
    if (!clock_valid(sh) || !c) return -1;
    /* Acquire the odd sequence with a CAS; a stuck odd seq is left alone. */
    unsigned s = 0;
    int acquired = 0;
    for (int i = 0; i < 10000; ++i) {
        s = __atomic_load_n(&sh->seq, __ATOMIC_RELAXED);
        if (s & 1u) continue;
        if (__atomic_compare_exchange_n(&sh->seq, &s, s + 1u, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            acquired = 1;
            break;
        }
    }
    if (!acquired) return -1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sh->bpm = clamp_double_nan(c->bpm, GLUE_CLOCK_BPM_MIN, GLUE_CLOCK_BPM_MAX,
                               GLUE_CLOCK_DEFAULT_BPM);
    sh->swing = clamp_double_nan(c->swing, 0.0, GLUE_CLOCK_SWING_MAX, 0.0);
    sh->playing = c->playing ? 1 : 0;
    sh->active = c->active ? 1 : 0;
    sh->epoch = c->epoch;
    sh->anchor_beat = isfinite(c->anchor_beat) ? c->anchor_beat : 0.0;
    sh->anchor_mono_ns = c->anchor_mono_ns;
    sh->updated_mono_ns = c->updated_mono_ns;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&sh->seq, s + 2u, __ATOMIC_RELEASE);
    return 0;
}

double glue_clock_beat_at(const GlueClock *c, long long mono_ns)
{
    if (!c) return 0.0;
    double beat = c->anchor_beat;
    if (c->playing && c->bpm > 0.0) {
        double elapsed = (double)(mono_ns - c->anchor_mono_ns) * 1e-9;
        if (elapsed > 0.0) beat += elapsed * (c->bpm / 60.0);
    }
    return beat;
}

int glue_clock_apply(const char *path, unsigned flags, double bpm, double swing,
                     int playing, long long now_ns, GlueClock *out)
{
    if (!path || !*path) return -1;
    int lfd = writer_lock(path);
    if (lfd < 0) return -1;
    GlueClockShared *sh = clock_open_locked(path, 1);
    if (!sh) { writer_unlock(lfd); return -1; }

    GlueClock old;
    const int old_ok = glue_clock_read(sh, &old);
    const int was_active = old_ok && old.active;
    GlueClock next;
    memset(&next, 0, sizeof(next));
    if (was_active) {
        next = old;
        next.playing = old.playing;
    } else {
        next.bpm = old_ok ? old.bpm : GLUE_CLOCK_DEFAULT_BPM;
        next.swing = old_ok ? old.swing : 0.0;
        next.playing = 0;
        next.active = 1;
        next.epoch = old_ok ? old.epoch : 1;
        next.anchor_beat = 0.0;
        next.anchor_mono_ns = now_ns;
        next.updated_mono_ns = now_ns;
        if (next.bpm < GLUE_CLOCK_BPM_MIN || next.bpm > GLUE_CLOCK_BPM_MAX)
            next.bpm = GLUE_CLOCK_DEFAULT_BPM;
        if (!(next.swing >= 0.0 && next.swing <= GLUE_CLOCK_SWING_MAX))
            next.swing = 0.0;
    }

    double nb = next.bpm, ns = next.swing;
    int np = next.playing;
    if (flags & GLUE_CLOCK_SET_BPM)
        nb = clamp_double_nan(bpm, GLUE_CLOCK_BPM_MIN, GLUE_CLOCK_BPM_MAX, next.bpm);
    if (flags & GLUE_CLOCK_SET_SWING)
        ns = clamp_double_nan(swing, 0.0, GLUE_CLOCK_SWING_MAX, next.swing);
    if (flags & GLUE_CLOCK_SET_PLAYING)
        np = playing ? 1 : 0;

    const int changed = !was_active || nb != next.bpm || ns != next.swing ||
                        np != next.playing;
    if (changed) {
        double beat = 0.0;
        if (was_active) {
            beat = glue_clock_beat_at(&old, now_ns);
            if (!(beat >= 0.0) || !isfinite(beat)) beat = 0.0;
        }
        next.active = 1;
        next.bpm = nb;
        next.swing = ns;
        next.playing = np;
        next.anchor_beat = beat;
        next.anchor_mono_ns = now_ns;
        next.updated_mono_ns = now_ns;
        next.epoch = was_active ? old.epoch + 1ULL : (old_ok ? old.epoch + 1ULL : 1ULL);
        if (glue_clock_write(sh, &next) != 0) {
            glue_clock_close(sh);
            writer_unlock(lfd);
            return -1;
        }
    } else {
        next = old;
    }
    if (out) *out = next;
    glue_clock_close(sh);
    writer_unlock(lfd);
    return 0;
}

void glue_clock_disable(const char *path)
{
    if (!path || !*path) return;
    int lfd = writer_lock(path);
    GlueClockShared *sh = clock_open_locked(path, 0);
    if (sh) {
        GlueClock c;
        if (glue_clock_read(sh, &c)) {
            c.active = 0;
            c.playing = 0;
            c.updated_mono_ns = glue_clock_mono_ns();
            (void)glue_clock_write(sh, &c);
        }
        glue_clock_close(sh);
        unlink(path);
    }
    writer_unlock(lfd);
}

int glue_clock_reader_open(GlueClockReader *r)
{
    if (!r) return -1;
    memset(r, 0, sizeof(*r));
    if (glue_clock_default_path(r->path, sizeof(r->path)) != 0) return -1;
    r->have_path = 1;
    return 0;
}

void glue_clock_reader_close(GlueClockReader *r)
{
    if (!r) return;
    if (r->sh) glue_clock_close(r->sh);
    memset(r, 0, sizeof(*r));
}

int glue_clock_reader_read(GlueClockReader *r, long long now_ns, GlueClock *out)
{
    if (!r || !out || !r->have_path) return 0;
    if (!r->sh || now_ns >= r->next_check_ns) {
        r->next_check_ns = now_ns + 200000000LL; /* re-stat ~5x/s */
        struct stat st;
        if (stat(r->path, &st) != 0) {
            if (r->sh) { glue_clock_close(r->sh); r->sh = NULL; }
            r->have_stat = 0;
            return 0;
        }
        if (r->sh && r->have_stat && (st.st_dev != r->dev || st.st_ino != r->ino)) {
            glue_clock_close(r->sh);
            r->sh = NULL;
        }
        if (!r->sh) {
            GlueClockShared *sh = glue_clock_open(r->path, 0);
            if (!sh) return 0;
            r->sh = sh;
            r->dev = st.st_dev;
            r->ino = st.st_ino;
            r->have_stat = 1;
        }
    }
    if (!r->sh) return 0;
    GlueClock c;
    if (!glue_clock_read(r->sh, &c)) return 0;
    if (!c.active) return 0;
    *out = c;
    return 1;
}
