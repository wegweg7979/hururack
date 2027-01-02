#include "rackmodel.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hururack_scan.h"
#include "ladspa_min.h"

namespace {
// Safety net for external helper processes: a hung hururack-ctl/wpctl must
// not leave the window permanently busy. HURURACK_GUI_TIMEOUT_MS overrides
// the per-call timeout so tests can exercise the kill path quickly.
void armProcessTimeout(QProcess *p, int ms)
{
    const int overrideMs = qEnvironmentVariableIntValue("HURURACK_GUI_TIMEOUT_MS");
    if (overrideMs > 0) ms = overrideMs;
    QTimer *t = new QTimer(p);
    t->setSingleShot(true);
    QObject::connect(t, &QTimer::timeout, p, [p] {
        if (p->state() != QProcess::NotRunning) {
            // Remember that the non-zero exit below came from our own kill,
            // not from a crash of hururack-ctl itself.
            p->setProperty("hrTimedOut", true);
            p->kill();
        }
    });
    t->start(ms);
}

// Dedicated editor windows for our own plugins; empty for generic LADSPA.
// Single source of truth for both the slot cards and openEditor(). The
// plugin's .so basename must match too: a state file (or a foreign LADSPA)
// can reuse one of our labels with a different plugin, and opening our
// window for it would edit the wrong plugin's shared file.
QString editorForLabel(const char *label, const char *pluginPath)
{
    const QString so = QFileInfo(QString::fromLocal8Bit(pluginPath)).fileName();
    if (!strcmp(label, "hurusat_sat") && so == QStringLiteral("hurusat.so"))
        return QStringLiteral("hurusat-gui");
    if (!strcmp(label, "flexeq_eq") && so == QStringLiteral("flexeq.so"))
        return QStringLiteral("flexeq-gui");
    if (!strcmp(label, "speechfit_stereo") && so == QStringLiteral("speechfit.so"))
        return QStringLiteral("speechfit-gui");
    if (!strcmp(label, "huruverb_reverb") && so == QStringLiteral("huruverb.so"))
        return QStringLiteral("huruverb-gui");
    if (!strcmp(label, "hurukey_synth") && so == QStringLiteral("hurukey.so"))
        return QStringLiteral("hurukey-gui");
    if (!strcmp(label, "hurusynth_synth") && so == QStringLiteral("hurusynth.so"))
        return QStringLiteral("hurusynth-gui");
    if (!strcmp(label, "huruexciter_ax") && so == QStringLiteral("huruexciter.so"))
        return QStringLiteral("huruexciter-gui");
    if (!strcmp(label, "hurumeter_meter") && so == QStringLiteral("hurumeter.so"))
        return QStringLiteral("hurumeter-gui");
    if (!strcmp(label, "hurusampler") && so == QStringLiteral("hurusampler.so"))
        return QStringLiteral("hurusampler-gui");
    if (!strcmp(label, "autodrums") && so == QStringLiteral("autodrums.so"))
        return QStringLiteral("autodrums-gui");
    if (!strcmp(label, "huruecho_tape_echo") && so == QStringLiteral("huruecho.so"))
        return QStringLiteral("huruecho-gui");
    return {};
}

// A hint-bounded 0..1 control named "Bypass" is a switch the header renders
// as a button, never a slider. The bounds must be the descriptor's own
// (BOUNDED_BELOW/ABOVE with lo==0, hi==1): hr_ctrl_range() synthesizes
// value-dependent ranges for unbounded hints, which would flip a control
// between slider and button as its value moved.
bool isBypassControl(const HrCtrl &hc, float lo, float hi)
{
    return QLatin1String(hc.name) == QLatin1String("Bypass")
        && (hc.hint & LADSPA_HINT_BOUNDED_BELOW) != 0
        && (hc.hint & LADSPA_HINT_BOUNDED_ABOVE) != 0
        && lo == 0.0f && hi == 1.0f;
}

// Live bypass flags. The seven plugins built on the shared glue publish
// `running`/`bypassed` ints under `pseq` in their shared file; speechfit
// has no such int there, but its meter file publishes `bypassed` at the
// tail. The reads below are read-only maps of the files the plugins
// themselves write — hururack never writes them. Returns -1 when no live
// value is readable (file absent, plugin idle/stopped), so callers fall
// back to the value stored in rack.conf.
//
// Offsets are offsetof()s measured against each plugin's own shared
// header (pseq/running/bypassed are consecutive ints, so one offset
// suffices) and gated on the file magic, so a schema bump in a plugin
// fails closed to the rack.conf value instead of reading garbage. A
// plugin schema change must update the matching row here.
struct LiveBypassSpec {
    const char *label;
    const char *so;        // plugin .so basename the state slot must point at
    const char *envVar;    // explicit-path override the plugin honours
    const char *fileBase;  // $XDG_RUNTIME_DIR/<fileBase>-<uid>.shared
    int pseqOffset;        // offsetof(shared, pseq); speechfit: meter tail
    unsigned int magic;    // shared-file magic
    bool fromMeter;        // speechfit: read the SfMeter tail instead
};
const LiveBypassSpec kLiveBypassSpecs[] = {
    { "hurusat_sat",      "hurusat.so",     "HURUSAT_SHARED",     "hurusat",     512,  0x48535539u, false },
    { "flexeq_eq",        "flexeq.so",      "FLEXEQ_SHARED",      "flexeq",      732,  0x46455132u, false },
    { "huruverb_reverb",  "huruverb.so",    "HURUVERB_SHARED",    "huruverb",    320,  0x48565632u, false },
    { "huruexciter_ax",   "huruexciter.so", "HURUEXCITER_SHARED", "huruexciter", 128,  0x48584537u, false },
    { "hurumeter_meter",  "hurumeter.so",   "HURUMETER_SHARED",   "hurumeter",   52,   0x48554d31u, false },
    { "hurukey_synth",    "hurukey.so",     "HURUKEY_SHARED",     "hurukey",     136,  0x484b5931u, false },
    { "hurusynth_synth",  "hurusynth.so",   "HURUSYNTH_SHARED",   "hurusynth",   596,  0x48535931u, false },
    { "hurusampler",      "hurusampler.so", "HURUSAMPLER_SHARED", "hurusampler", 4660, 0x48534d31u, false },
    { "autodrums",        "autodrums.so",   "AUTODRUMS_SHARED",   "autodrums",   3840, 0x41444d31u, false },
    { "huruecho_tape_echo","huruecho.so",   "HURUECHO_SHARED",    "huruecho",    60,   0x48454331u, false },
    { "speechfit_stereo", "speechfit.so",   "SPEECHFIT_SHARED",   "speechfit",   156,  0x53464d31u, true  },
};

int readLiveBypass(const LiveBypassSpec &sp)
{
    QString path;
    if (sp.envVar) {
        const QByteArray env = qgetenv(sp.envVar);
        if (!env.isEmpty()) path = QString::fromLocal8Bit(env);
    }
    if (path.isEmpty()) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (dir.isEmpty()) return -1;
        if (sp.fromMeter) {
            const QByteArray meter = qgetenv("SPEECHFIT_METER");
            path = !meter.isEmpty() ? QString::fromLocal8Bit(meter)
                                    : dir + QStringLiteral("/speechfit-meter-sink");
        } else {
            path = dir + QStringLiteral("/") + QString::fromLatin1(sp.fileBase)
                 + QStringLiteral("-%1.shared").arg(QString::number(::getuid()));
        }
    }
    // O_NONBLOCK so a FIFO/socket at the path cannot block the GUI thread;
    // only a regular, reasonably sized file is mapped.
    const int fd = ::open(qPrintable(path), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st {};
    int result = -1;
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 4
        && st.st_size <= 64 * 1024 * 1024) {
        const size_t len = static_cast<size_t>(st.st_size);
        void *mem = ::mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, 0);
        if (mem != MAP_FAILED) {
            const auto *bytes = static_cast<const char *>(mem);
            const auto *u32 = reinterpret_cast<const uint32_t *>(bytes);
            const uint32_t magic = len >= 4 ? __atomic_load_n(&u32[0], __ATOMIC_RELAXED) : 0;
            if (sp.fromMeter) {
                // SfMeter (speechfit_dsp.h): magic, seq, active, ...,
                // applied[18], bypassed (offset measured against the
                // header). sf_meter_bypass() publishes with a single seq
                // bump, but the processing publish bumps before and after,
                // so an even, stable seq means no writer is mid-publish.
                const int off = sp.pseqOffset;
                if (magic == sp.magic && len >= 12 && off >= 0
                    && off + 4 <= static_cast<int>(len)) { // SF_METER_MAGIC
                    for (int attempt = 0; attempt < 3; ++attempt) {
                        const unsigned s1 = __atomic_load_n(&u32[1], __ATOMIC_ACQUIRE);
                        if (s1 & 1u) continue;
                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                        const uint32_t active = __atomic_load_n(&u32[2], __ATOMIC_RELAXED);
                        int byp = 0;
                        memcpy(&byp, bytes + off, 4);
                        const unsigned s2 = __atomic_load_n(&u32[1], __ATOMIC_ACQUIRE);
                        if (s1 != s2) continue;
                        if (active != 0) result = byp != 0 ? 1 : 0;
                        break;
                    }
                }
            } else if (magic == sp.magic) {
                // pseq, running, bypassed: consecutive ints under the
                // publish seqlock. A stopped plugin publishes running=0,
                // which fails closed to the rack.conf value.
                const int off = sp.pseqOffset;
                if (off >= 0 && off + 12 <= static_cast<int>(len)) {
                    const auto *pseq = reinterpret_cast<const uint32_t *>(bytes + off);
                    for (int attempt = 0; attempt < 3; ++attempt) {
                        const unsigned s1 = __atomic_load_n(pseq, __ATOMIC_ACQUIRE);
                        if (s1 & 1u) continue;
                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                        int run = 0;
                        int byp = 0;
                        memcpy(&run, bytes + off + 4, 4);
                        memcpy(&byp, bytes + off + 8, 4);
                        const unsigned s2 = __atomic_load_n(pseq, __ATOMIC_ACQUIRE);
                        if (s1 != s2) continue;
                        if (run != 0) result = byp != 0 ? 1 : 0;
                        break;
                    }
                }
            }
            ::munmap(mem, len);
        }
    }
    ::close(fd);
    return result;
}
}  // namespace

RackModel::RackModel(QObject *parent, bool deferDevices)
    : QObject(parent), m_liveCache(HR_MAX_SLOTS, -1)
{
    m_chainPoll.setInterval(3000);
    connect(&m_chainPoll, &QTimer::timeout, this, &RackModel::refreshChain);
    m_chainPoll.start();

    m_saveTimer.setSingleShot(true);
    connect(&m_saveTimer, &QTimer::timeout, this, &RackModel::flushSave);
    m_saveClock.start();

    // Live bypass flags (README "Live edits"): read-only poll so
    // the header button tracks what the running plugin reports, not just
    // what rack.conf says. Cheap: one stat+mmap per owned slot per tick.
    // The cache is written unconditionally (including -1) so a stopped
    // plugin falls back to the stored value.
    m_livePoll.setInterval(500);
    connect(&m_livePoll, &QTimer::timeout, this, [this] {
        if (m_demo) return;
        bool changed = false;
        for (int i = 0; i < m_rack.count; ++i) {
            const int live = liveBypassed(QString::fromLatin1(m_rack.slot[i].label),
                                          QString::fromLocal8Bit(m_rack.slot[i].plugin));
            if (i < m_liveCache.size()) m_liveCache[i] = live;
            QVariantMap m = m_slots.value(i).toMap();
            if (m.isEmpty()) continue;
            const int oldLive = m.value(QStringLiteral("liveBypassed"), -1).toInt();
            const bool oldLiveFlag = m.value(QStringLiteral("bypassLive")).toBool();
            if (oldLive != live || oldLiveFlag != (live >= 0)) {
                m.insert(QStringLiteral("liveBypassed"), live);
                m.insert(QStringLiteral("bypassLive"), live >= 0);
                m_slots[i] = m;
                changed = true;
            }
        }
        if (changed) emit slotsChanged();
    });
    m_livePoll.start();

    // Master transport playing state lives in the shared runtime clock
    // file; poll it cheaply so the transport button tracks `hururack-ctl
    // play|stop` and external writers. Tempo/swing come from rack.conf.
    if (glue_clock_reader_open(&m_clockReader) == 0)
        m_clockReaderReady = true;
    m_transportPoll.setInterval(100);
    connect(&m_transportPoll, &QTimer::timeout,
            this, &RackModel::refreshTransportClock);
    m_transportPoll.start();

    // rack.conf is written by `hururack set` too (speechfit-gui's preset
    // path). Watch it and reload on external edits, so our own saves never
    // write a stale in-memory copy over them. hr_rack_save renames over the
    // path, so the directory watch survives and saveStateNow()/reloadState()
    // re-arm both watches; our own save is ignored by content hash.
    connect(&m_stateWatcher, &QFileSystemWatcher::fileChanged,
            this, &RackModel::onStateFileEvent);
    connect(&m_stateWatcher, &QFileSystemWatcher::directoryChanged,
            this, &RackModel::onStateFileEvent);

    HrCatalog cat;
    char err[256] = "";
    hr_scan_catalog(&cat, err, sizeof(err));
    for (int i = 0; i < cat.count; ++i) {
        QVariantMap m;
        m.insert(QStringLiteral("label"), QString::fromLatin1(cat.item[i].label));
        m.insert(QStringLiteral("name"), QString::fromLatin1(cat.item[i].name));
        m.insert(QStringLiteral("plugin"), QString::fromLatin1(cat.item[i].plugin));
        m_available.append(m);
    }
    emit availableChanged();

    reloadState();
    if (!deferDevices) {
        QTimer::singleShot(0, this, &RackModel::refreshChain);
        refreshDevices();
    }
}

RackModel::~RackModel()
{
    flushSave();
    m_chainPoll.stop();
    m_transportPoll.stop();
    if (m_clockReaderReady) {
        glue_clock_reader_close(&m_clockReader);
        m_clockReaderReady = false;
    }
    if (m_transportProc) {
        m_transportProc->disconnect(this);
        if (m_transportProc->state() != QProcess::NotRunning) {
            m_transportProc->kill();
            m_transportProc->waitForFinished(500);
        }
    }
    if (m_liveProc) {
        m_liveProc->disconnect(this);
        if (m_liveProc->state() != QProcess::NotRunning) {
            m_liveProc->kill();
            m_liveProc->waitForFinished(500);
        }
    }
    if (m_ctlProc) {
        m_ctlProc->disconnect(this);
        if (m_ctlProc->state() != QProcess::NotRunning) {
            m_ctlProc->kill();
            m_ctlProc->waitForFinished(500);
        }
    }
    if (m_devProc) {
        m_devProc->disconnect(this);
        if (m_devProc->state() != QProcess::NotRunning) {
            m_devProc->kill();
            m_devProc->waitForFinished(500);
        }
    }
}

void RackModel::setStatus(const QString &s)
{
    if (m_status == s) return;
    m_status = s;
    emit statusChanged();
}

QByteArray RackModel::stateHash() const
{
    char path[HR_PATH_LEN] = "";
    if (hr_rack_path(path, sizeof(path)) != 0) return {};
    QFile f(QString::fromLocal8Bit(path));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray data = f.readAll();
    f.close();
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

int RackModel::saveStateNow()
{
    if (m_demo) return 0;
    if (hr_rack_save(&m_rack) != 0) return -1;
    m_diskHash = stateHash();
    m_pendingValid = false;
    m_savePending = false;   // the write already includes every tick so far
    m_saveTimer.stop();
    armStateWatch();
    return 0;
}

// Reload rack.conf into m_rack and merge any not-yet-saved slider tick into
// the in-memory state. Deliberately does NOT write: the throttled tick stays
// pending until flushSave()/scheduleSave() persists it, so dragging a slider
// does not rewrite the file on every mouse-move event.
bool RackModel::syncPendingToDisk()
{
    if (m_demo) return false;
    HrRack fresh;
    memset(&fresh, 0, sizeof(fresh));
    if (hr_rack_load(&fresh) != 0) return false; // keep m_rack; never overwrite a corrupt file
    m_rack = fresh;
    // A staged clock half wins over disk; an unstaged half adopts disk.
    if (m_clockRateStaged)
        m_rack.rate = m_clockRate;
    else
        m_clockRate = m_rack.rate;
    if (m_clockQuantumStaged)
        m_rack.quantum = m_clockQuantum;
    else
        m_clockQuantum = m_rack.quantum;
    {
        const bool changed = !qFuzzyCompare(m_tempo + 1.0, m_rack.tempo + 1.0) ||
                             !qFuzzyCompare(m_swing + 1.0, m_rack.swing + 1.0);
        m_tempo = m_rack.tempo;
        m_swing = m_rack.swing;
        if (changed) emit transportChanged();
    }
    m_diskHash = stateHash();
    if (m_pendingValid) {
        if (m_pendingSlot >= 0 && m_pendingSlot < m_rack.count
            && hr_rack_set(&m_rack, m_pendingSlot, m_pendingCtrl, m_pendingValue) == 0) {
            // merged in memory; m_pendingValid stays set until the save
        } else {
            m_pendingValid = false; // external edit removed the slot — drop our tick
        }
    }
    armStateWatch();
    return true;
}

void RackModel::onStateFileEvent()
{
    if (m_demo) return;
    armStateWatch();
    const QByteArray cur = stateHash();
    if (!cur.isEmpty() && cur == m_diskHash) return;    // our own save
    if (cur.isEmpty() && m_diskHash.isEmpty()) return;  // still absent
    reloadState();
}

// True when two snapshots describe the same rack: slots (label, plugin,
// generator flag, controls) and the graph clock / transport settings. Used to
// tell an *external* state edit from the app's own ctl action (tempo, swing,
// rate, buffer) rewriting rack.conf with exactly what the model already holds
// — only the former may clear undo/redo history.
static bool sameRackState(const HrRack &a, const HrRack &b)
{
    if (a.count != b.count || a.rate != b.rate || a.quantum != b.quantum) return false;
    if (!qFuzzyCompare(a.tempo + 1.0, b.tempo + 1.0)) return false;
    if (!qFuzzyCompare(a.swing + 1.0, b.swing + 1.0)) return false;
    for (int i = 0; i < a.count; ++i) {
        const HrSlot &sa = a.slot[i];
        const HrSlot &sb = b.slot[i];
        if (strcmp(sa.label, sb.label) || strcmp(sa.plugin, sb.plugin)
            || sa.generator != sb.generator || sa.n_ctrl != sb.n_ctrl)
            return false;
        for (int c = 0; c < sa.n_ctrl && c < HR_MAX_CTRL; ++c) {
            if (sa.ctrl_idx[c] != sb.ctrl_idx[c]) return false;
            if (!qFuzzyCompare(sa.ctrl_val[c] + 1.0f, sb.ctrl_val[c] + 1.0f)) return false;
        }
    }
    return true;
}

void RackModel::reloadState()
{
    const HrRack before = m_rack;
    // syncPendingToDisk() already loaded the file into m_rack, applied the
    // staged clock halves and merged any pending tick; a second hr_rack_load
    // here would clobber the staged clock value with the stale disk copy.
    if (!m_demo && !syncPendingToDisk())
        setStatus(QStringLiteral("cannot read the rack state file — check its permissions"));
    m_descCache.clear();
    m_liveCache = QVector<int>(HR_MAX_SLOTS, -1);
    // A genuine external edit (hand edit, `hururack set` from speechfit-gui)
    // starts a new history; undo/redo snapshots could otherwise restore state
    // that predates it. The window's own transport/clock actions also rewrite
    // rack.conf through the ctl, but with values this model already applied —
    // that reload must keep the history or Ctrl+Z dies after a tempo nudge.
    const bool external = !sameRackState(before, m_rack);
    const bool hadHistory = !m_undo.isEmpty() || !m_redo.isEmpty();
    if (external) {
        m_undo.clear();
        m_redo.clear();
    }
    if (external && hadHistory) emit undoChanged();
    buildMaps();
    emit slotsChanged();
    emit clockChanged();
    emit transportChanged();
    armStateWatch();
    refreshTransportClock();
}

void RackModel::pushUndo()
{
    if (m_inGesture && m_gesturePushed) return;
    if (m_inGesture) m_gesturePushed = true;
    m_undo.append(m_rack);
    if (m_undo.size() > 64) m_undo.removeFirst();
    m_redo.clear();
    emit undoChanged();
}

void RackModel::beginGesture()
{
    m_inGesture = true;
    m_gesturePushed = false;
}

void RackModel::endGesture()
{
    m_inGesture = false;
    m_gesturePushed = false;
}

void RackModel::restoreSnapshot(const HrRack &snap, const QString &label)
{
    m_pendingValid = false;
    m_savePending = false;
    m_saveTimer.stop();
    m_rack = snap;
    m_tempo = m_rack.tempo;
    m_swing = m_rack.swing;
    m_descCache.clear();
    m_liveCache = QVector<int>(HR_MAX_SLOTS, -1);
    if (!m_demo && saveStateNow() != 0)
        setStatus(QStringLiteral("could not write the rack state file"));
    buildMaps();
    emit slotsChanged();
    emit clockChanged();
    emit transportChanged();
    if (m_demo) {
        setStatus(label);
        return;
    }
    if (m_chainOn) {
        if (!m_dirty) { m_dirty = true; emit dirtyChanged(); }
        setStatus(QStringLiteral("%1 — press 'apply (restart)' to update the chain").arg(label));
    } else {
        setStatus(label);
    }
}

void RackModel::undo()
{
    if (m_inGesture) endGesture();
    if (m_undo.isEmpty()) return;
    m_redo.append(m_rack);
    if (m_redo.size() > 64) m_redo.removeFirst();
    const HrRack snap = m_undo.takeLast();
    emit undoChanged();
    restoreSnapshot(snap, QStringLiteral("undo"));
}

void RackModel::redo()
{
    if (m_inGesture) endGesture();
    if (m_redo.isEmpty()) return;
    m_undo.append(m_rack);
    if (m_undo.size() > 64) m_undo.removeFirst();
    const HrRack snap = m_redo.takeLast();
    emit undoChanged();
    restoreSnapshot(snap, QStringLiteral("redo"));
}

void RackModel::armStateWatch()
{
    if (m_demo) return;
    char path[HR_PATH_LEN] = "";
    if (hr_rack_path(path, sizeof(path)) != 0) return;
    const QString p = QString::fromLocal8Bit(path);
    const QString dir = QFileInfo(p).absolutePath();
    if (QDir(dir).exists() && !m_stateWatcher.directories().contains(dir))
        m_stateWatcher.addPath(dir); // exists checks failure ignored; retried each save/reload
    if (QFileInfo::exists(p) && !m_stateWatcher.files().contains(p))
        m_stateWatcher.addPath(p);
}

int RackModel::liveBypassed(const QString &label, const QString &pluginPath) const
{
    const QString so = pluginPath.isEmpty() ? QString() : QFileInfo(pluginPath).fileName();
    for (const LiveBypassSpec &sp : kLiveBypassSpecs) {
        if (label != QLatin1String(sp.label)) continue;
        if (!so.isEmpty() && so != QLatin1String(sp.so)) return -1;
        return readLiveBypass(sp);
    }
    return -1;
}

bool RackModel::editorInstalled(const QString &editor) const
{
    if (editor.isEmpty()) return false;
    const auto it = m_editorCache.constFind(editor);
    if (it != m_editorCache.constEnd()) return it.value();
    // Demo/offscreen is deterministic without any editor binary installed.
    const bool installed = m_demo || !QStandardPaths::findExecutable(editor).isEmpty();
    m_editorCache.insert(editor, installed);
    return installed;
}

QVariantMap RackModel::slotMap(int i) const
{
    const HrSlot &s = m_rack.slot[i];
    QVariantMap m;
    m.insert(QStringLiteral("index"), i);
    m.insert(QStringLiteral("label"), QString::fromLatin1(s.label));
    m.insert(QStringLiteral("plugin"), QString::fromLatin1(s.plugin));
    m.insert(QStringLiteral("generator"), s.generator != 0);
    QString name = QString::fromLatin1(s.label);
    const QString editor = editorForLabel(s.label, s.plugin);

    // Descriptors are cached: this runs on every slider tick during a
    // drag, and dlopen-ing every slot each time would stutter badly. Work
    // through a pointer into the cache instead of copying HrPlugin (~8 KB).
    const int fs = hr_rack_fs(&m_rack);
    const QString cacheKey = QString::fromLatin1(s.plugin) + QLatin1Char('|') +
                             QString::fromLatin1(s.label);
    HrPlugin loaded;
    const HrPlugin *pp = nullptr;
    const auto cached = m_descCache.constFind(cacheKey);
    if (cached != m_descCache.constEnd()) {
        pp = &cached.value();
    } else {
        char err[256] = "";
        if (hr_load_label(s.plugin, s.label, &loaded, err, sizeof(err)) == 0) {
            auto it = m_descCache.insert(cacheKey, loaded);
            pp = &it.value();
        }
    }
    const bool havePlugin = pp != nullptr;

    QVariantList ctrls;
    // A slot whose plugin has its own window (flexeq, speechfit, ...)
    // edits every parameter there; the rack card only carries bypass /
    // edit / ↑ / ↓ / remove. Only suppress the sliders when that editor
    // binary is actually installed — otherwise the generic sliders are
    // the only way to edit the slot at all.
    const bool hasEditor = editorInstalled(editor);
    bool hasBypass = false;
    int bypassIndex = -1;
    bool bypassed = false;
    if (havePlugin) {
        name = QString::fromLatin1(pp->name);
        for (int c = 0; c < pp->n_ctrl && c < HR_MAX_CTRL; ++c) {
            const HrCtrl &hc = pp->ctrl[c];
            float v = hr_ctrl_default(&hc, fs);
            for (int k = 0; k < s.n_ctrl; ++k)
                if (s.ctrl_idx[k] == c) { v = s.ctrl_val[k]; break; }
            float lo, hi;
            hr_ctrl_range(&hc, fs, v, &lo, &hi);
            // Bypass is rendered as a highlighted button in the slot header
            // (the same yellow `bypass: on/off` the plugin windows use),
            // never as a 0..1 slider among the generic controls. Matched by
            // name + the descriptor's own bounded 0..1 range, so any
            // LADSPA "Bypass" port qualifies (speechfit's control 18,
            // port 22, included) — a wider or unbounded "Bypass" stays a
            // slider, where its range remains editable.
            if (isBypassControl(hc, lo, hi)) {
                hasBypass = true;
                bypassIndex = c;
                bypassed = v > 0.5f; // stored value; live state comes from m_liveCache
                continue;
            }
            if (hasEditor) continue; // owned by the plugin's own window
            QVariantMap cm;
            cm.insert(QStringLiteral("index"), c);
            cm.insert(QStringLiteral("name"), QString::fromLatin1(hc.name));
            cm.insert(QStringLiteral("lo"), (double)lo);
            cm.insert(QStringLiteral("hi"), (double)hi);
            cm.insert(QStringLiteral("value"), (double)v);
            cm.insert(QStringLiteral("isInt"), hr_ctrl_is_integer(&hc) != 0);
            cm.insert(QStringLiteral("isToggle"), (hc.hint & LADSPA_HINT_TOGGLED) != 0);
            cm.insert(QStringLiteral("isLog"), hr_ctrl_is_log(&hc) != 0 && lo > 0.0f && hi > lo);
            ctrls.append(cm);
        }
    } else {
        name = QStringLiteral("%1 (missing)").arg(QString::fromLatin1(s.label));
    }
    m.insert(QStringLiteral("name"), name);
    m.insert(QStringLiteral("controls"), ctrls);
    m.insert(QStringLiteral("editor"), editor);
    const int live = (i >= 0 && i < m_liveCache.size()) ? m_liveCache.at(i) : -1;
    m.insert(QStringLiteral("hasBypass"), hasBypass);
    m.insert(QStringLiteral("bypassIndex"), bypassIndex);
    m.insert(QStringLiteral("bypassed"), bypassed);
    m.insert(QStringLiteral("liveBypassed"), live);
    m.insert(QStringLiteral("bypassLive"), live >= 0);
    return m;
}

void RackModel::buildMaps()
{
    m_slots.clear();
    for (int i = 0; i < m_rack.count; ++i) m_slots.append(slotMap(i));
}

// Re-read rack.conf into m_rack without rebuilding the maps, merging any
// pending throttled tick. Called at the top of the mutators so an edit always
// applies to the freshest on-disk state — `hururack set` (speechfit-gui's
// preset path) edits the same file, and a stale in-memory copy written back
// whole would silently undo those edits — while a slider drag's last tick is
// preserved instead of dropped.
void RackModel::refreshState()
{
    if (!m_demo) syncPendingToDisk();
}

// Slider drags fire setControl per pixel: save the first edit immediately,
// then at most every 200 ms with a trailing flush on timer expiry/destruction.
void RackModel::scheduleSave()
{
    if (m_demo) return;
    const qint64 now = m_saveClock.elapsed();
    if (m_lastSaveMs < 0 || now - m_lastSaveMs >= 200) {
        m_savePending = false;
        m_saveTimer.stop();
        if (saveStateNow() != 0)
            setStatus(QStringLiteral("could not write the rack state file"));
        else
            m_lastSaveMs = m_saveClock.elapsed();
        return;
    }
    m_savePending = true;
    m_saveTimer.start(int(200 - (now - m_lastSaveMs)));
}

void RackModel::flushSave()
{
    if (m_demo || (!m_savePending && !m_pendingValid)) return;
    const bool synced = syncPendingToDisk();
    m_savePending = false;
    m_saveTimer.stop();
    if (synced && m_pendingValid) {
        if (saveStateNow() != 0)
            setStatus(QStringLiteral("could not write the rack state file"));
    }
    buildMaps();
    emit slotsChanged();
}

// Structural edits used to restart PipeWire per click (and were silently
// dropped while a restart was already running). They now join control
// edits in the dirty/apply flow: one restart applies everything.
void RackModel::markDirtyForApply(const QString &statusText)
{
    if (m_demo || !m_chainOn) return;
    if (!m_dirty) { m_dirty = true; emit dirtyChanged(); }
    setStatus(statusText);
}

void RackModel::addPlugin(const QString &label, const QString &plugin)
{
    HrPlugin p;
    char err[256] = "";
    if (hr_load_label(plugin.toLocal8Bit().constData(), label.toLocal8Bit().constData(),
                      &p, err, sizeof(err)) != 0) {
        setStatus(QStringLiteral("cannot add %1: %2").arg(label, QString::fromLatin1(err)));
        return;
    }
    if (!p.stereo) {
        setStatus(QStringLiteral("%1 is not a stereo plugin (%2 in / %3 out)")
                      .arg(label).arg(p.n_in).arg(p.n_out));
        return;
    }
    refreshState();
    if (m_rack.count >= HR_MAX_SLOTS) {
        setStatus(QStringLiteral("rack is full (max %1 slots)").arg(HR_MAX_SLOTS));
        return;
    }
    pushUndo();
    const int idx = hr_rack_add(&m_rack, &p, hr_rack_fs(&m_rack));
    if (idx < 0) {
        if (!m_undo.isEmpty()) m_undo.removeLast();
        emit undoChanged();
        setStatus(QStringLiteral("rack is full (max %1 slots)").arg(HR_MAX_SLOTS));
        return;
    }
    if (saveStateNow() != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    m_liveCache = QVector<int>(HR_MAX_SLOTS, -1); // indices shifted
    buildMaps();
    emit slotsChanged();
    setStatus(QStringLiteral("added slot %1: %2").arg(idx).arg(QString::fromLatin1(p.label)));
    markDirtyForApply(QStringLiteral("slot added — press 'apply (restart)' to update the chain"));
}

void RackModel::removeSlot(int index)
{
    if (index < 0 || index >= m_rack.count) return;
    refreshState();
    if (index < 0 || index >= m_rack.count) {
        buildMaps();
        emit slotsChanged();
        return;
    }
    const QString lbl = QString::fromLatin1(m_rack.slot[index].label);
    pushUndo();
    hr_rack_remove(&m_rack, index);
    if (saveStateNow() != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    m_liveCache = QVector<int>(HR_MAX_SLOTS, -1); // indices shifted
    buildMaps();
    emit slotsChanged();
    setStatus(QStringLiteral("removed %1").arg(lbl));
    markDirtyForApply(QStringLiteral("slot removed — press 'apply (restart)' to update the chain"));
}

void RackModel::moveSlot(int index, int dir)
{
    refreshState();
    if (index < 0 || index >= m_rack.count ||
        index + dir < 0 || index + dir >= m_rack.count) {
        buildMaps();
        emit slotsChanged();
        return;
    }
    pushUndo();
    if (hr_rack_move(&m_rack, index, dir) != 0) {
        if (!m_undo.isEmpty()) m_undo.removeLast();
        emit undoChanged();
        buildMaps();
        emit slotsChanged();
        return;
    }
    if (saveStateNow() != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    m_liveCache = QVector<int>(HR_MAX_SLOTS, -1); // indices shifted
    buildMaps();
    emit slotsChanged();
    setStatus(QStringLiteral("slot %1 moved %2").arg(index).arg(dir < 0 ? QStringLiteral("up") : QStringLiteral("down")));
    markDirtyForApply(QStringLiteral("slot reordered — press 'apply (restart)' to update the chain"));
}

void RackModel::setControl(int slot, int ctrlIndex, double value)
{
    // Edit the freshest on-disk state (see refreshState): a bypass-button
    // click after speechfit-gui rewrote the slot must not restore the old
    // preset from our stale copy.
    const QByteArray beforeDisk = m_diskHash;
    const bool hadPending = m_pendingValid;
    const int preSlot = m_pendingSlot;
    const int preCtrl = m_pendingCtrl;
    refreshState();
    if (slot < 0 || slot >= m_rack.count) {
        buildMaps();
        emit slotsChanged();
        return;
    }
    const bool externalChange = (m_diskHash != beforeDisk);
    // Only ONE throttled tick can stay pending (one descriptor below). If a
    // different control has an unsaved tick, persist it before replacing the
    // descriptor; the same control's previous tick is simply superseded.
    if (hadPending && m_pendingValid && (preSlot != slot || preCtrl != ctrlIndex)) {
        if (saveStateNow() != 0) {
            setStatus(QStringLiteral("could not write the rack state file"));
        } else {
            m_lastSaveMs = m_saveClock.elapsed();
        }
    }
    if (!std::isfinite(value) || ctrlIndex < 0) return;
    pushUndo();
    if (hr_rack_set(&m_rack, slot, ctrlIndex, (float)value) != 0) {
        if (!m_undo.isEmpty()) m_undo.removeLast();
        emit undoChanged();
        return;
    }
    m_pendingValid = true;
    m_pendingSlot = slot;
    m_pendingCtrl = ctrlIndex;
    m_pendingValue = (float)value;
    scheduleSave();
    if (externalChange)
        buildMaps();                  // external edit may have touched other slots
    else if (slot < m_slots.size())
        m_slots[slot] = slotMap(slot); // slider drag: only this card changed
    else
        buildMaps();
    emit slotsChanged();
    if (!m_chainOn) {
        setStatus(QStringLiteral("edit stored (chain is off)"));
        return;
    }
    // A restart in flight means the node is being torn down and rebuilt from
    // rack.conf: the live send would land on a node that is going away (or
    // fail on a missing one), so the per-slot Bypass path skips it too. The
    // stored value is picked up by that restart anyway.
    if (!m_demo && !m_chainBusy && !resolvePwset().isEmpty()) {
        queueLiveControl(slot, ctrlIndex, value);
        return;
    }
    if (!m_dirty) { m_dirty = true; emit dirtyChanged(); }
    setStatus(m_chainBusy
                  ? QStringLiteral("edit stored — a restart is in flight; apply (restart) will include it")
                  : QStringLiteral("edit stored — apply to restart the chain with new values"));
}

// pwset is installed next to hururack-ctl (both BINDIR). Resolve it from the
// ctl executable's directory rather than a bare PATH lookup so a real install
// beats a stray PATH binary. A miss is re-tried at most every 2 s instead of
// cached for the process lifetime: the window can start before `make install`,
// and a helper that appears later must switch the live path on without a
// restart.
QString RackModel::resolvePwset()
{
    if (!m_pwsetPath.isEmpty()) return m_pwsetPath;
    const qint64 now = m_saveClock.elapsed();
    if (m_pwsetChecked && now - m_pwsetCheckMs < 2000) return m_pwsetPath;
    m_pwsetChecked = true;
    m_pwsetCheckMs = now;
    const QString ctl = QStandardPaths::findExecutable(QStringLiteral("hururack-ctl"));
    if (ctl.isEmpty()) return m_pwsetPath;
    const QString cand = QFileInfo(ctl).absolutePath() + QStringLiteral("/pwset");
    if (QFileInfo(cand).isExecutable()) m_pwsetPath = cand;
    return m_pwsetPath;
}

void RackModel::queueLiveControl(int slot, int ctrlIndex, double value)
{
    const QVariantList ctrls = m_slots.value(slot).toMap().value(QStringLiteral("controls")).toList();
    QString name;
    bool isInt = false;
    bool found = false;
    for (const QVariant &cv : ctrls) {
        const QVariantMap cm = cv.toMap();
        if (cm.value(QStringLiteral("index")).toInt() == ctrlIndex) {
            name = cm.value(QStringLiteral("name")).toString();
            isInt = cm.value(QStringLiteral("isInt")).toBool();
            found = true;
            break;
        }
    }
    if (!found) {
        if (!m_dirty) { m_dirty = true; emit dirtyChanged(); }
        setStatus(QStringLiteral("edit stored — apply to restart the chain with new values"));
        return;
    }
    // One queued entry per control: a drag's later tick replaces the queued
    // value for the same control, while a different control keeps its own
    // entry — a second slider's final value is delayed, never dropped, and the
    // per-control last-writer-wins rule is what makes a drag cheap.
    bool replaced = false;
    for (LiveUpdate &queued : m_liveQueue) {
        if (queued.slot == slot && queued.name == name) {
            queued.isInt = isInt;
            queued.value = value;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_liveQueue.append(LiveUpdate{slot, name, isInt, value});
    setStatus(QStringLiteral("updating slot %1 %2 live…").arg(slot).arg(name));
    startNextLiveControl();
}

void RackModel::startNextLiveControl()
{
    if (m_liveProc || m_liveQueue.isEmpty()) return;
    const LiveUpdate want = m_liveQueue.takeFirst();
    const int slot = want.slot;
    const QString name = want.name;
    const bool isInt = want.isInt;
    const double value = want.value;
    const QString pwset = resolvePwset();
    if (pwset.isEmpty()) {
        // Nothing can be sent right now: the stored value plus the dirty flag
        // is the fallback, so drop the rest of the queue rather than replay it
        // against a helper that may stay absent.
        m_liveQueue.clear();
        if (m_chainOn && !m_dirty) { m_dirty = true; emit dirtyChanged(); }
        setStatus(QStringLiteral("live update helper missing — press 'apply (restart)' to apply the stored value"));
        return;
    }
    QString send = isInt ? QString::number(qRound(value))
                         : QString::number(value, 'g', 9);
    if (!isInt && !send.contains(QLatin1Char('.')) && !send.contains(QLatin1Char('e'))
        && !send.contains(QLatin1Char('E')))
        send += QStringLiteral(".0");
    const QString node = (m_inputRaw == QStringLiteral("system"))
                             ? QStringLiteral("rack.sink") : QStringLiteral("rack.capture");
    const QString key = QStringLiteral("s%1:%2").arg(slot).arg(name);
    QProcess *p = new QProcess(this);
    m_liveProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart) return;
        if (m_liveProc != p) { p->deleteLater(); return; }
        m_liveProc = nullptr;
        p->deleteLater();
        // The helper vanished since it was resolved: forget the cached path so
        // the next edit re-resolves instead of failing forever.
        m_pwsetPath.clear();
        m_pwsetChecked = false;
        m_liveQueue.clear();
        if (m_chainOn && !m_dirty) { m_dirty = true; emit dirtyChanged(); }
        setStatus(QStringLiteral("live update failed — press 'apply (restart)' to apply the stored value"));
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, slot, name](int rc, QProcess::ExitStatus status) {
        if (m_liveProc != p) { p->deleteLater(); return; }
        m_liveProc = nullptr;
        const QString err = QString::fromLocal8Bit(p->readAllStandardError()).trimmed();
        p->deleteLater();
        if (status != QProcess::NormalExit || rc != 0) {
            if (m_chainOn && !m_dirty) { m_dirty = true; emit dirtyChanged(); }
            setStatus(err.isEmpty()
                          ? QStringLiteral("live update failed — press 'apply (restart)' to apply the stored value")
                          : QStringLiteral("%1 — press 'apply (restart)' to apply the stored value").arg(err));
        } else {
            setStatus(QStringLiteral("slot %1 %2 applied live (no restart)").arg(slot).arg(name));
        }
        startNextLiveControl();
    });
    armProcessTimeout(p, 1500);
    p->start(pwset, QStringList{node, key, send});
}

void RackModel::setSlotBypass(int slot, bool on)
{
    if (slot < 0 || slot >= m_rack.count) return;
    refreshState();
    if (slot < 0 || slot >= m_rack.count) {
        buildMaps();
        emit slotsChanged();
        return;
    }
    // Derive the bypass control from the *refreshed* slot. slotList() still
    // holds the pre-refresh maps here, so an external edit (speechfit-gui,
    // hand edit) that reordered/replaced slots would give a stale index.
    const int idx = slotMap(slot).value(QStringLiteral("bypassIndex"), -1).toInt();
    if (idx < 0) return;
    pushUndo();
    if (hr_rack_set(&m_rack, slot, idx, on ? 1.0f : 0.0f) != 0) {
        if (!m_undo.isEmpty()) m_undo.removeLast();
        emit undoChanged();
        return;
    }
    // rack.conf is the source of truth for the next restart, so persist the
    // single value right away (no slider throttle) before attempting the
    // live send. A failed live send then still applies on the next apply.
    if (saveStateNow() != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    buildMaps();
    emit slotsChanged();
    if (m_demo) return; // offscreen render: memory only, never the session
    if (m_chainBusy) {
        // A restart/poll is in flight: the ctl cannot take the live send
        // now. The value is stored; mark dirty so apply (restart) offers it
        // instead of dropping the live flip silently.
        if (m_chainOn && !m_dirty) { m_dirty = true; emit dirtyChanged(); }
        setStatus(QStringLiteral("live bypass skipped (busy) — press apply (restart) to apply the stored value"));
        return;
    }
    runCtl(QStringLiteral("bypass-slot"), QStringLiteral("toggling slot bypass live…"),
           QStringList{QString::number(slot), on ? QStringLiteral("on") : QStringLiteral("off")});
}

void RackModel::apply()
{
    if (!m_chainOn) {
        setStatus(QStringLiteral("chain is off — enable it to apply"));
        return;
    }
    flushSave(); // the reload re-reads the state file; include the last slider tick
    if (m_chainBusy) {
        // Don't drop the request: replay it when the running ctl finishes.
        m_pendingApply = true;
        setStatus(QStringLiteral("queued — will apply when the current restart finishes"));
        return;
    }
    runCtl(QStringLiteral("reload"), QStringLiteral("applying — PipeWire restart, audio drops ~2 s…"));
}

void RackModel::toggleChain()
{
    if (m_chainBusy) return;
    if (m_chainOn)
        runCtl(QStringLiteral("off"), QStringLiteral("disabling the rack chain — PipeWire restarts, audio drops ~2 s…"));
    else
        runCtl(QStringLiteral("on"), QStringLiteral("enabling the rack chain — PipeWire restarts, audio drops ~2 s…"));
}

// True bypass: routing only, never a restart. The chain config stays
// installed; streams go straight to the hardware sink until 'use'.
void RackModel::toggleBypass()
{
    if (m_chainBusy || !m_chainOn) return;
    if (m_bypassed)
        runCtl(QStringLiteral("use"), QStringLiteral("routing audio back through the rack…"));
    else
        runCtl(QStringLiteral("bypass"), QStringLiteral("bypassing the rack — audio goes straight to hardware, no restart…"));
}

// Input/output selection, mirroring huruamp's footer pickers. Unlike
// huruamp (a client process reconnecting its own streams), the rack's
// capture/playback pins live in the emitted daemon config, so selecting a
// device goes through hururack-ctl input/output and restarts PipeWire —
// the busy text says so. The selection is applied optimistically; the
// 3 s status poll (input=/target=) corrects it if the ctl command failed.
void RackModel::setInputIndex(int index)
{
    // Only a running apply blocks a selection: the 3 s status poll also owns
    // m_ctlProc, and gating on it dropped every click that landed on a poll
    // (the ComboBox had already moved, so the choice silently reverted).
    // runCtl takes m_ctlProc over; the poll's own handler then bails out.
    if (m_chainBusy) return;
    if (index < 0 || index >= m_inputRaws.size()) return;
    const QString raw = m_inputRaws.value(index);
    if (raw == m_inputRaw) return;
    m_inputRaw = raw;
    emit devicesChanged();
    runCtl(QStringLiteral("input"),
           QStringLiteral("switching rack input — PipeWire restarts, audio drops ~2 s…"),
           QStringList{raw});
}

void RackModel::setOutputIndex(int index)
{
    if (m_chainBusy) return;
    if (index < 0 || index >= m_outputRaws.size()) return;
    const QString raw = m_outputRaws.value(index);
    if (raw == m_outputRaw) return;
    m_outputRaw = raw;
    emit devicesChanged();
    runCtl(QStringLiteral("output"),
           QStringLiteral("switching rack output — PipeWire restarts, audio drops ~2 s…"),
           QStringList{raw});
}

void RackModel::setClockRate(int rate)
{
    if (m_chainBusy) return;
    if (!hr_clock_rate_valid(rate) || rate == m_clockRate) return;
    m_clockRate = rate;
    m_clockRateStaged = true;
    m_rack.rate = rate; // every GUI save writes m_rack: keep it in step with the ctl's store
    emit clockChanged();
    if (m_demo) return; // offscreen render: update memory only, never the session
    runCtl(QStringLiteral("rate"),
           m_chainOn
               ? QStringLiteral("setting graph rate — PipeWire restarts, audio drops ~2 s…")
               : QStringLiteral("storing graph rate (chain off)…"),
           QStringList{rate == 0 ? QStringLiteral("auto") : QString::number(rate)});
}

void RackModel::setClockQuantum(int quantum)
{
    if (m_chainBusy) return;
    if (!hr_clock_quantum_valid(quantum) || quantum == m_clockQuantum) return;
    m_clockQuantum = quantum;
    m_clockQuantumStaged = true;
    m_rack.quantum = quantum; // see setClockRate
    emit clockChanged();
    if (m_demo) return;
    runCtl(QStringLiteral("buffer"),
           m_chainOn
               ? QStringLiteral("pinning buffer — PipeWire restarts, audio drops ~2 s…")
               : QStringLiteral("storing buffer (chain off)…"),
           QStringList{quantum == 0 ? QStringLiteral("auto") : QString::number(quantum)});
}

void RackModel::refreshTransportClock()
{
    if (m_demo) return;
    bool nowPlaying = false;
    if (m_clockReaderReady) {
        GlueClock clk;
        if (glue_clock_reader_read(&m_clockReader, glue_clock_mono_ns(), &clk))
            nowPlaying = clk.playing != 0;
    }
    if (nowPlaying != m_playing) {
        m_playing = nowPlaying;
        emit transportChanged();
    }
}

void RackModel::runTransportCtl(const QString &action, const QStringList &args,
                                const QString &busyText)
{
    if (m_demo) return; // demo window: memory only, never the session
    if (m_transportProc) {
        // Coalesce rapid clicks: the newest request wins after this one.
        m_transportPendingAction = action;
        m_transportPendingArgs = args;
        m_transportPendingBusy = busyText;
        return;
    }
    setStatus(busyText);
    QProcess *p = new QProcess(this);
    m_transportProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart) return;
        if (m_transportProc != p) { p->deleteLater(); return; }
        m_transportProc = nullptr;
        m_transportPendingAction.clear();
        m_transportPendingArgs.clear();
        reloadState();
        refreshTransportClock();
        setStatus(QStringLiteral("hururack-ctl is not available (install it with 'make install')"));
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p](int rc, QProcess::ExitStatus status) {
        if (m_transportProc != p) { p->deleteLater(); return; }
        m_transportProc = nullptr;
        const QString out = QString::fromLocal8Bit(p->readAllStandardOutput()).trimmed();
        const QString err = QString::fromLocal8Bit(p->readAllStandardError()).trimmed();
        p->deleteLater();
        if (status != QProcess::NormalExit || rc != 0) {
            m_transportPendingAction.clear();
            m_transportPendingArgs.clear();
            reloadState();
            refreshTransportClock();
            setStatus(err.isEmpty()
                          ? QStringLiteral("hururack-ctl transport failed (rc %1)").arg(rc)
                          : err);
            return;
        }
        const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        setStatus(lines.isEmpty() ? QStringLiteral("transport updated")
                                  : lines.last().trimmed());
        refreshTransportClock();
        if (!m_transportPendingAction.isEmpty()) {
            const QString action = m_transportPendingAction;
            const QStringList args = m_transportPendingArgs;
            const QString busy = m_transportPendingBusy;
            m_transportPendingAction.clear();
            m_transportPendingArgs.clear();
            m_transportPendingBusy.clear();
            runTransportCtl(action, args, busy);
        }
    });
    armProcessTimeout(p, 8000);
    p->start(QStringLiteral("hururack-ctl"), QStringList{action} + args);
}

void RackModel::setTempo(double bpm)
{
    if (!std::isfinite(bpm)) return;
    bpm = qBound(HR_TEMPO_MIN, bpm, HR_TEMPO_MAX);
    if (qFuzzyCompare(m_tempo + 1.0, bpm + 1.0)) return;
    if (m_demo) {
        m_tempo = bpm;
        emit transportChanged();
        return;
    }
    flushSave();
    refreshState();
    m_rack.tempo = bpm;
    m_tempo = bpm;
    emit transportChanged();
    const QString arg = QString::number(bpm, 'g', 9);
    runTransportCtl(QStringLiteral("tempo"), QStringList{arg},
                    QStringLiteral("setting tempo %1 BPM…").arg(arg));
}

void RackModel::nudgeTempo(double delta)
{
    setTempo(m_tempo + delta);
}

void RackModel::setSwing(double swing)
{
    if (!std::isfinite(swing)) return;
    swing = qBound(0.0, swing, HR_SWING_MAX);
    if (qFuzzyCompare(m_swing + 1.0, swing + 1.0)) return;
    if (m_demo) {
        m_swing = swing;
        emit transportChanged();
        return;
    }
    flushSave();
    refreshState();
    m_rack.swing = swing;
    m_swing = swing;
    emit transportChanged();
    const QString arg = QString::number(swing, 'g', 9);
    runTransportCtl(QStringLiteral("swing"), QStringList{arg},
                    QStringLiteral("setting swing %1…").arg(arg));
}

void RackModel::nudgeSwing(double delta)
{
    const double next = std::round((m_swing + delta) * 100.0) / 100.0;
    setSwing(next);
}

void RackModel::toggleTransport()
{
    const bool target = !m_playing;
    if (m_demo) {
        m_playing = target;
        emit transportChanged();
        return;
    }
    flushSave();
    refreshState();
    m_playing = target;
    emit transportChanged();
    runTransportCtl(target ? QStringLiteral("play") : QStringLiteral("stop"), {},
                    target ? QStringLiteral("starting transport…")
                           : QStringLiteral("stopping transport…"));
}

void RackModel::refreshDevices()
{
    if (m_devProc) return;
    if (m_demo) {  // a demo render must not depend on this machine's session
        seedDemoDevices();
        return;
    }
    startDeviceFetch(true);
}

void RackModel::startDeviceFetch(bool sources)
{
    QProcess *p = new QProcess(this);
    m_devProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p, sources](QProcess::ProcessError) {
        if (m_devProc == p) m_devProc = nullptr;
        p->deleteLater();
        if (sources) {
            startDeviceFetch(false);
        } else {
            setStatus(QStringLiteral("no device list — hururack-ctl sources/sinks failed"));
        }
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, sources](int rc, QProcess::ExitStatus) {
        if (m_devProc != p) { p->deleteLater(); return; }
        m_devProc = nullptr;
        if (rc == 0)
            parseDevices(sources, QString::fromLocal8Bit(p->readAllStandardOutput()));
        p->deleteLater();
        if (sources) startDeviceFetch(false);
    });
    armProcessTimeout(p, 8000);
    p->start(QStringLiteral("hururack-ctl"),
             QStringList{sources ? QStringLiteral("sources") : QStringLiteral("sinks")});
}

// `hururack-ctl sources|sinks` prints "name<TAB>description" per line.
void RackModel::parseDevices(bool sources, const QString &out)
{
    if (m_demo) return; // never let host devices replace the demo placeholder list
    QStringList raws;
    QStringList labels;
    if (sources) {
        raws << QStringLiteral("system");
        labels << QStringLiteral("System audio (rack.sink)");
    }
    const QStringList lines = out.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QStringList parts = line.split(QLatin1Char('\t'));
        if (parts.isEmpty()) continue;
        const QString name = parts.value(0).trimmed();
        if (name.isEmpty()) continue;
        const QString desc = parts.value(1).trimmed();
        raws << name;
        labels << (desc.isEmpty() ? name : desc);
    }
    // Keep a selection that is no longer listed (unplugged mic, renamed
    // sink) in the list, marked, instead of silently falling back to entry 0
    // — otherwise the picker claims "System audio" while the chain is still
    // tapping the missing device.
    if (sources) {
        if (!raws.contains(m_inputRaw)) {
            raws << m_inputRaw;
            labels << m_inputRaw + QStringLiteral(" (not present)");
        }
        m_inputRaws = raws;
        m_inputLabels = labels;
    } else {
        if (!m_outputRaw.isEmpty() && !raws.contains(m_outputRaw)) {
            raws << m_outputRaw;
            labels << m_outputRaw + QStringLiteral(" (not present)");
        }
        m_outputRaws = raws;
        m_outputLabels = labels;
    }
    emit devicesChanged();
}

void RackModel::openEditor(int slot)
{
    if (slot < 0 || slot >= m_rack.count) return;
    const QString lbl = QString::fromLatin1(m_rack.slot[slot].label);
    const QString prog = editorForLabel(m_rack.slot[slot].label, m_rack.slot[slot].plugin);
    if (prog.isEmpty()) {
        setStatus(QStringLiteral("%1 has no dedicated window — use its controls here").arg(lbl));
        return;
    }
    if (!QProcess::startDetached(prog, {})) {
        setStatus(QStringLiteral("could not start %1").arg(prog));
        return;
    }
    if (lbl == QLatin1String("speechfit_stereo"))
        setStatus(QStringLiteral("opened %1 (its parameters publish live to the running plugin; its rack.conf slot copy takes effect on the next apply)").arg(prog));
    else
        setStatus(QStringLiteral("opened %1 (edits there go live through its shared file)").arg(prog));
}

void RackModel::runCtl(const QString &action, const QString &busyText,
                       const QStringList &args)
{
    if (m_demo) return; // demo window: memory only, never the session
    if (m_chainBusy) return;
    m_chainBusy = true;
    emit chainChanged();
    setStatus(busyText);
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p, action](QProcess::ProcessError err) {
        // A crash or our own timeout kill still emits finished() right after
        // this, and finishCtl() reports it; only FailedToStart has no
        // finished() signal to settle the busy flag and the status line.
        if (err != QProcess::FailedToStart) return;
        if (m_ctlProc != p) { p->deleteLater(); return; }
        m_ctlProc = nullptr;
        m_chainBusy = false;
        emit chainChanged();
        if (action == QLatin1String("rate") || action == QLatin1String("buffer")) {
            if (action == QLatin1String("rate"))
                m_clockRateStaged = false;
            else
                m_clockQuantumStaged = false;
            refreshState();
            buildMaps();
            emit slotsChanged();
            emit clockChanged();
        }
        if (action == QLatin1String("bypass-slot")) {
            if (m_chainOn && !m_dirty) { m_dirty = true; emit dirtyChanged(); }
            setStatus(QStringLiteral("live bypass failed — press apply (restart)"));
        } else {
            setStatus(QStringLiteral("hururack-ctl is not available (install it with 'make install')"));
        }
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, action](int rc, QProcess::ExitStatus) {
        finishCtl(p, rc, action);
        QTimer::singleShot(1200, this, &RackModel::refreshChain);
    });
    armProcessTimeout(p, 20000);
    p->start(QStringLiteral("hururack-ctl"), QStringList{action} + args);
}

void RackModel::finishCtl(QProcess *p, int rc, const QString &action)
{
    const QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
    const QString err = QString::fromLocal8Bit(p->readAllStandardError()).trimmed();
    const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const QString last = lines.isEmpty() ? QString() : lines.last().trimmed();
    const bool timedOut = p->property("hrTimedOut").toBool();
    if (m_ctlProc != p) { p->deleteLater(); return; }
    m_ctlProc = nullptr;
    m_chainBusy = false;
    if (action == QLatin1String("on")) {
        if (rc == 0) { m_chainOn = true; m_bypassed = false; }
    } else if (action == QLatin1String("off")) {
        if (rc == 0) { m_chainOn = false; m_bypassed = false; }
    } else if (action == QLatin1String("bypass")) {
        if (rc == 0) m_bypassed = true;
    } else if (action == QLatin1String("use")) {
        if (rc == 0) m_bypassed = false;
    } else if (action == QLatin1String("rate")) {
        if (rc == 0) {
            m_clockRateStaged = false;
        } else {
            m_clockRateStaged = false;
            refreshState();
            buildMaps();
            emit slotsChanged();
            emit clockChanged();
        }
    } else if (action == QLatin1String("buffer")) {
        if (rc == 0) {
            m_clockQuantumStaged = false;
        } else {
            m_clockQuantumStaged = false;
            refreshState();
            buildMaps();
            emit slotsChanged();
            emit clockChanged();
        }
    } else if (action == QLatin1String("bypass-slot") && rc != 0) {
        // The value was already stored: keep it for the next restart and
        // point at the apply path, overriding the raw ctl stderr below.
        if (m_chainOn && !m_dirty) { m_dirty = true; emit dirtyChanged(); }
    } else if (action == QLatin1String("reload") && rc != 0) {
        /* chain stays whatever it was; the status line tells the story */
    }
    if ((action == QLatin1String("reload") || action == QLatin1String("on")) && rc == 0 && m_dirty) {
        m_dirty = false;
        emit dirtyChanged();
    }
    emit chainChanged();
    if (action == QLatin1String("bypass-slot") && rc != 0)
        setStatus(QStringLiteral("live bypass failed — press apply (restart)"));
    else if (timedOut)
        setStatus(QStringLiteral("hururack-ctl %1 timed out — the action did not finish")
                      .arg(action));
    else if (rc != 0)
        setStatus(err.isEmpty()
                      ? QStringLiteral("hururack-ctl %1 failed (rc %2)").arg(action).arg(rc)
                      : err);
    else
        setStatus(last.isEmpty() ? QStringLiteral("chain %1").arg(action) : last);
    p->deleteLater();
    if (m_pendingApply) {
        m_pendingApply = false;
        if (rc == 0 && m_chainOn) {
            flushSave(); // edits queued during the restart may still be throttled
            runCtl(QStringLiteral("reload"), QStringLiteral("applying — PipeWire restart, audio drops ~2 s…"));
        }
    }
}

void RackModel::refreshChain()
{
    if (m_demo) return;
    if (m_ctlProc || m_chainBusy) return;
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError err) {
        // Crashes and timeout kills are followed by finished(); let that
        // handler keep the last known chain state. Only FailedToStart has no
        // finished() signal, so it is the one case handled here.
        if (err != QProcess::FailedToStart) return;
        if (m_ctlProc != p) { p->deleteLater(); return; }
        m_ctlProc = nullptr;
        if (m_chainOn) { m_chainOn = false; emit chainChanged(); }
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p](int rc, QProcess::ExitStatus status) {
        if (m_ctlProc != p) { p->deleteLater(); return; }
        m_ctlProc = nullptr;
        // A killed/timed-out or failed status probe keeps the last known
        // state instead of reading a half-written reply as "chain off".
        if (status != QProcess::NormalExit || rc != 0) { p->deleteLater(); return; }
        bool on = false;
        bool byp = false;
        QString inp;
        QString tgt;
        int rate = -1;
        int quantum = -1;
        bool clockLive = false;
        const QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
        for (const QString &line : out.split(QLatin1Char('\n'))) {
            if (line.startsWith(QLatin1String("chain_on=1")))
                on = true;
            if (line.startsWith(QLatin1String("bypassed=1")))
                byp = true;
            if (line.startsWith(QLatin1String("input=")))
                inp = line.mid(6).trimmed();
            if (line.startsWith(QLatin1String("target=")))
                tgt = line.mid(7).trimmed();
            if (line.startsWith(QLatin1String("rate=")))
                rate = line.mid(5).trimmed().toInt();
            if (line.startsWith(QLatin1String("quantum=")))
                quantum = line.mid(8).trimmed().toInt();
            if (line.startsWith(QLatin1String("clock_live=1")))
                clockLive = true;
        }
        if (m_chainOn != on) { m_chainOn = on; emit chainChanged(); }
        if (m_bypassed != byp) { m_bypassed = byp; emit chainChanged(); }
        bool clockDirty = false;
        if (rate >= 0) {
            if (m_clockRateStaged) {
                if (rate == m_clockRate) m_clockRateStaged = false;
            } else if (m_clockRate != rate) {
                m_clockRate = rate;
                m_rack.rate = rate;
                clockDirty = true;
            }
        }
        if (quantum >= 0) {
            if (m_clockQuantumStaged) {
                if (quantum == m_clockQuantum) m_clockQuantumStaged = false;
            } else if (m_clockQuantum != quantum) {
                m_clockQuantum = quantum;
                m_rack.quantum = quantum;
                clockDirty = true;
            }
        }
        if (m_clockLive != clockLive) { m_clockLive = clockLive; clockDirty = true; }
        if (clockDirty) emit clockChanged();
        bool devChanged = false;
        if (!inp.isEmpty() && m_inputRaw != inp) { m_inputRaw = inp; devChanged = true; }
        if (m_outputRaw != tgt) { m_outputRaw = tgt; devChanged = true; }
        if (devChanged) emit devicesChanged();
        p->deleteLater();
    });
    armProcessTimeout(p, 8000);
    p->start(QStringLiteral("hururack-ctl"),
             QStringList{QStringLiteral("status"), QStringLiteral("--porcelain")});
}

void RackModel::demoSeed()
{
    // Offscreen render / screenshots: a 3-slot rack in memory, state file untouched.
    m_demo = true;
    m_descCache.clear();
    memset(&m_rack, 0, sizeof(m_rack));
    m_clockRate = 48000;
    m_clockQuantum = 256;
    m_clockRateStaged = false;
    m_clockQuantumStaged = false;
    m_undo.clear();
    m_redo.clear();
    m_inGesture = false;
    m_gesturePushed = false;
    emit undoChanged();
    m_rack.rate = 48000;
    m_rack.quantum = 256;
    // The demo's transport lives in the state snapshot too: undo/redo restores
    // HrRack and would otherwise show 0 BPM / 0 % swing after the first undo.
    m_rack.tempo = HR_TEMPO_DEFAULT;
    m_rack.swing = 0.0;
    m_clockLive = true;
    HrCatalog cat;
    char err[256] = "";
    hr_scan_catalog(&cat, err, sizeof(err));
    static const char *want[] = { "hurusat_sat", "flexeq_eq", "amp_stereo" };
    for (int i = 0; i < 3; ++i) {
        int k = hr_catalog_find(&cat, want[i]);
        if (k >= 0) hr_rack_add(&m_rack, &cat.item[k], hr_rack_fs(&m_rack));
    }
    buildMaps();
    emit slotsChanged();
    emit clockChanged();
    m_chainOn = true;
    emit chainChanged();
    m_tempo = HR_TEMPO_DEFAULT;
    m_swing = 0.0;
    m_playing = true;
    emit transportChanged();
    seedDemoDevices();
    m_status = QStringLiteral("demo rack — state file untouched");
    emit statusChanged();
}

// Placeholder in/out entries for --demo: the pickers are part of the window,
// so an offscreen render should show them filled without asking the host's
// PipeWire session for anything.
void RackModel::seedDemoDevices()
{
    m_inputRaws = { QStringLiteral("system"),
                    QStringLiteral("alsa_input.pci-0000_00_1f.3.analog-stereo"),
                    QStringLiteral("alsa_output.pci-0000_00_1f.3.analog-stereo.monitor") };
    m_inputLabels = { QStringLiteral("System audio (rack.sink)"),
                      QStringLiteral("Built-in Microphone"),
                      QStringLiteral("Monitor of Built-in Speakers") };
    m_outputRaws = { QStringLiteral("alsa_output.pci-0000_00_1f.3.analog-stereo") };
    m_outputLabels = { QStringLiteral("Built-in Speakers") };
    m_inputRaw = QStringLiteral("system");
    m_outputRaw = m_outputRaws.value(0);
    emit devicesChanged();
}
