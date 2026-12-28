#include "rackmodel.h"

#include <QFileInfo>

#include <cmath>
#include <cstring>

#include "hururack_scan.h"
#include "ladspa_min.h"

namespace {
const int kFs = hr_default_fs(); // $HURURACK_FS or 48000, as in the CLI

// Dedicated editor windows for our own plugins; empty for generic LADSPA.
// Single source of truth for both the slot cards and openEditor().
QString editorForLabel(const char *label)
{
    if (!strcmp(label, "hurusat_sat")) return QStringLiteral("hurusat-gui");
    if (!strcmp(label, "flexeq_eq")) return QStringLiteral("flexeq-gui");
    if (!strcmp(label, "speechfit_stereo")) return QStringLiteral("speechfit-gui");
    if (!strcmp(label, "huruverb_reverb")) return QStringLiteral("huruverb-gui");
    if (!strcmp(label, "hurukey_synth")) return QStringLiteral("hurukey-gui");
    if (!strcmp(label, "huruexciter_ax")) return QStringLiteral("huruexciter-gui");
    if (!strcmp(label, "hurumeter_meter")) return QStringLiteral("hurumeter-gui");
    if (!strcmp(label, "hurusampler")) return QStringLiteral("hurusampler-gui");
    return {};
}
}  // namespace

RackModel::RackModel(QObject *parent) : QObject(parent)
{
    m_chainPoll.setInterval(3000);
    connect(&m_chainPoll, &QTimer::timeout, this, &RackModel::refreshChain);
    m_chainPoll.start();

    m_saveTimer.setSingleShot(true);
    connect(&m_saveTimer, &QTimer::timeout, this, &RackModel::flushSave);
    m_saveClock.start();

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
    QTimer::singleShot(0, this, &RackModel::refreshChain);
    refreshDevices();
}

RackModel::~RackModel()
{
    flushSave();
    m_chainPoll.stop();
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

void RackModel::reloadState()
{
    m_descCache.clear();
    if (!m_demo && hr_rack_load(&m_rack) != 0)
        setStatus(QStringLiteral("cannot read the rack state file — check its permissions"));
    m_clockRate = m_rack.rate;
    m_clockQuantum = m_rack.quantum;
    buildMaps();
    emit slotsChanged();
    emit clockChanged();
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
    const QString editor = editorForLabel(s.label);

    // Descriptors are cached: this runs on every slider tick during a
    // drag, and dlopen-ing every slot each time would stutter badly.
    const QString cacheKey = QString::fromLatin1(s.plugin) + QLatin1Char('|') +
                             QString::fromLatin1(s.label);
    HrPlugin p;
    bool havePlugin = false;
    const auto cached = m_descCache.constFind(cacheKey);
    if (cached != m_descCache.constEnd()) {
        p = cached.value();
        havePlugin = true;
    } else {
        char err[256] = "";
        if (hr_load_label(s.plugin, s.label, &p, err, sizeof(err)) == 0) {
            m_descCache.insert(cacheKey, p);
            havePlugin = true;
        }
    }

    QVariantList ctrls;
    // A slot whose plugin has its own window (flexeq, speechfit, ...)
    // edits every parameter there; the rack card only carries the bypass
    // toggle and the reorder buttons.
    const bool hasEditor = !editor.isEmpty();
    bool hasBypass = false;
    int bypassIndex = -1;
    bool bypassed = false;
    if (havePlugin) {
        name = QString::fromLatin1(p.name);
        for (int c = 0; c < p.n_ctrl && c < HR_MAX_CTRL; ++c) {
            const HrCtrl &hc = p.ctrl[c];
            float v = hr_ctrl_default(&hc, kFs);
            for (int k = 0; k < s.n_ctrl; ++k)
                if (s.ctrl_idx[k] == c) { v = s.ctrl_val[k]; break; }
            float lo, hi;
            hr_ctrl_range(&hc, kFs, v, &lo, &hi);
            // Bypass is rendered as a highlighted button in the slot header
            // (the same yellow `bypass: on/off` the plugin windows use),
            // never as a 0..1 slider among the generic controls. Matched by
            // name + a 0..1 range, so any LADSPA "Bypass" port qualifies,
            // including speechfit's control 18 (port 22).
            if (QLatin1String(hc.name) == QLatin1String("Bypass") && lo <= 0.0f && hi >= 1.0f) {
                hasBypass = true;
                bypassIndex = c;
                bypassed = v > 0.5f;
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
    m.insert(QStringLiteral("hasBypass"), hasBypass);
    m.insert(QStringLiteral("bypassIndex"), bypassIndex);
    m.insert(QStringLiteral("bypassed"), bypassed);
    return m;
}

void RackModel::buildMaps()
{
    m_slots.clear();
    for (int i = 0; i < m_rack.count; ++i) m_slots.append(slotMap(i));
}

static int saveIfLive(HrRack *r, bool demo)
{
    if (demo) return 0;
    return hr_rack_save(r);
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
        if (saveIfLive(&m_rack, false) != 0)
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
    if (!m_savePending) return;
    m_savePending = false;
    m_saveTimer.stop();
    if (saveIfLive(&m_rack, m_demo) != 0)
        setStatus(QStringLiteral("could not write the rack state file"));
    else
        m_lastSaveMs = m_saveClock.elapsed();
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
    const int idx = hr_rack_add(&m_rack, &p, kFs);
    if (idx < 0) {
        setStatus(QStringLiteral("rack is full (max %1 slots)").arg(HR_MAX_SLOTS));
        return;
    }
    if (saveIfLive(&m_rack, m_demo) != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    buildMaps();
    emit slotsChanged();
    setStatus(QStringLiteral("added slot %1: %2").arg(idx).arg(QString::fromLatin1(p.label)));
    markDirtyForApply(QStringLiteral("slot added — press 'apply (restart)' to update the chain"));
}

void RackModel::removeSlot(int index)
{
    if (index < 0 || index >= m_rack.count) return;
    const QString lbl = QString::fromLatin1(m_rack.slot[index].label);
    hr_rack_remove(&m_rack, index);
    if (saveIfLive(&m_rack, m_demo) != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    buildMaps();
    emit slotsChanged();
    setStatus(QStringLiteral("removed %1").arg(lbl));
    markDirtyForApply(QStringLiteral("slot removed — press 'apply (restart)' to update the chain"));
}

void RackModel::moveSlot(int index, int dir)
{
    if (hr_rack_move(&m_rack, index, dir) != 0) return;
    if (saveIfLive(&m_rack, m_demo) != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
    buildMaps();
    emit slotsChanged();
    setStatus(QStringLiteral("slot %1 moved %2").arg(index).arg(dir < 0 ? QStringLiteral("up") : QStringLiteral("down")));
    markDirtyForApply(QStringLiteral("slot reordered — press 'apply (restart)' to update the chain"));
}

void RackModel::setControl(int slot, int ctrlIndex, double value)
{
    if (slot < 0 || slot >= m_rack.count) return;
    if (hr_rack_set(&m_rack, slot, ctrlIndex, (float)value) != 0) return;
    scheduleSave();
    buildMaps();
    emit slotsChanged();
    if (m_chainOn) {
        if (!m_dirty) { m_dirty = true; emit dirtyChanged(); }
        setStatus(QStringLiteral("edit stored — apply to restart the chain with new values"));
    } else {
        setStatus(QStringLiteral("edit stored (chain is off)"));
    }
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
    runCtl(QStringLiteral("reload"), QStringLiteral("applying — PipeWire restart, audio drops ~2 s…"), false);
}

void RackModel::toggleChain()
{
    if (m_chainBusy) return;
    if (m_chainOn)
        runCtl(QStringLiteral("off"), QStringLiteral("disabling the rack chain — PipeWire restarts, audio drops ~2 s…"), false);
    else
        runCtl(QStringLiteral("on"), QStringLiteral("enabling the rack chain — PipeWire restarts, audio drops ~2 s…"), false);
}

// True bypass: routing only, never a restart. The chain config stays
// installed; streams go straight to the hardware sink until 'use'.
void RackModel::toggleBypass()
{
    if (m_chainBusy || !m_chainOn) return;
    if (m_bypassed)
        runCtl(QStringLiteral("use"), QStringLiteral("routing audio back through the rack…"), false);
    else
        runCtl(QStringLiteral("bypass"), QStringLiteral("bypassing the rack — audio goes straight to hardware, no restart…"), false);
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
           false, QStringList{raw});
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
           false, QStringList{raw});
}

void RackModel::setClockRate(int rate)
{
    if (m_chainBusy) return;
    if (!hr_clock_rate_valid(rate) || rate == m_clockRate) return;
    m_clockRate = rate;
    m_rack.rate = rate; // every GUI save writes m_rack: keep it in step with the ctl's store
    emit clockChanged();
    if (m_demo) return; // offscreen render: update memory only, never the session
    runCtl(QStringLiteral("rate"),
           m_chainOn
               ? QStringLiteral("setting graph rate — PipeWire restarts, audio drops ~2 s…")
               : QStringLiteral("storing graph rate (chain off)…"),
           false, QStringList{rate == 0 ? QStringLiteral("auto") : QString::number(rate)});
}

void RackModel::setClockQuantum(int quantum)
{
    if (m_chainBusy) return;
    if (!hr_clock_quantum_valid(quantum) || quantum == m_clockQuantum) return;
    m_clockQuantum = quantum;
    m_rack.quantum = quantum; // see setClockRate
    emit clockChanged();
    if (m_demo) return;
    runCtl(QStringLiteral("buffer"),
           m_chainOn
               ? QStringLiteral("pinning buffer — PipeWire restarts, audio drops ~2 s…")
               : QStringLiteral("storing buffer (chain off)…"),
           false, QStringList{quantum == 0 ? QStringLiteral("auto") : QString::number(quantum)});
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
    p->start(QStringLiteral("hururack-ctl"),
             QStringList{sources ? QStringLiteral("sources") : QStringLiteral("sinks")});
}

// `hururack-ctl sources|sinks` prints "name<TAB>description" per line.
void RackModel::parseDevices(bool sources, const QString &out)
{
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
    const QString prog = editorForLabel(m_rack.slot[slot].label);
    if (prog.isEmpty()) {
        setStatus(QStringLiteral("%1 has no dedicated window — use its controls here").arg(lbl));
        return;
    }
    if (!QProcess::startDetached(prog, {})) {
        setStatus(QStringLiteral("could not start %1").arg(prog));
        return;
    }
    if (lbl == QLatin1String("speechfit_stereo"))
        setStatus(QStringLiteral("opened %1 (its edits rewrite the slot controls; apply restarts the chain)").arg(prog));
    else
        setStatus(QStringLiteral("opened %1 (edits there go live through its shared file)").arg(prog));
}

void RackModel::runCtl(const QString &action, const QString &busyText, bool structural,
                       const QStringList &args)
{
    if (m_chainBusy) return;
    m_chainBusy = true;
    emit chainChanged();
    setStatus(busyText);
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError) {
        if (m_ctlProc == p) m_ctlProc = nullptr;
        m_chainBusy = false;
        emit chainChanged();
        setStatus(QStringLiteral("hururack-ctl is not available (install it with 'make install')"));
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p, action, structural](int rc, QProcess::ExitStatus) {
        finishCtl(p, rc, action);
        QTimer::singleShot(1200, this, &RackModel::refreshChain);
        Q_UNUSED(structural);
    });
    p->start(QStringLiteral("hururack-ctl"), QStringList{action} + args);
}

void RackModel::finishCtl(QProcess *p, int rc, const QString &action)
{
    const QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
    const QString err = QString::fromLocal8Bit(p->readAllStandardError()).trimmed();
    const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const QString last = lines.isEmpty() ? QString() : lines.last().trimmed();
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
    } else if (action == QLatin1String("reload") && rc != 0) {
        /* chain stays whatever it was; the status line tells the story */
    }
    if ((action == QLatin1String("reload") || action == QLatin1String("on")) && rc == 0 && m_dirty) {
        m_dirty = false;
        emit dirtyChanged();
    }
    emit chainChanged();
    if (rc != 0)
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
            runCtl(QStringLiteral("reload"), QStringLiteral("applying — PipeWire restart, audio drops ~2 s…"), false);
        }
    }
}

void RackModel::refreshChain()
{
    if (m_demo) return;
    if (m_ctlProc || m_chainBusy) return;
    QProcess *p = new QProcess(this);
    m_ctlProc = p;
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError) {
        if (m_ctlProc == p) m_ctlProc = nullptr;
        if (m_chainOn) { m_chainOn = false; emit chainChanged(); }
        p->deleteLater();
    });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, p](int, QProcess::ExitStatus) {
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
        if (m_ctlProc != p) { p->deleteLater(); return; }
        m_ctlProc = nullptr;
        if (m_chainOn != on) { m_chainOn = on; emit chainChanged(); }
        if (m_bypassed != byp) { m_bypassed = byp; emit chainChanged(); }
        bool clockDirty = false;
        if (rate >= 0 && m_clockRate != rate) { m_clockRate = rate; m_rack.rate = rate; clockDirty = true; }
        if (quantum >= 0 && m_clockQuantum != quantum) { m_clockQuantum = quantum; m_rack.quantum = quantum; clockDirty = true; }
        if (m_clockLive != clockLive) { m_clockLive = clockLive; clockDirty = true; }
        if (clockDirty) emit clockChanged();
        bool devChanged = false;
        if (!inp.isEmpty() && m_inputRaw != inp) { m_inputRaw = inp; devChanged = true; }
        if (m_outputRaw != tgt) { m_outputRaw = tgt; devChanged = true; }
        if (devChanged) emit devicesChanged();
        p->deleteLater();
    });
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
    m_rack.rate = 48000;
    m_rack.quantum = 256;
    m_clockLive = true;
    HrCatalog cat;
    char err[256] = "";
    hr_scan_catalog(&cat, err, sizeof(err));
    static const char *want[] = { "hurusat_sat", "flexeq_eq", "amp_stereo" };
    for (int i = 0; i < 3; ++i) {
        int k = hr_catalog_find(&cat, want[i]);
        if (k >= 0) hr_rack_add(&m_rack, &cat.item[k], kFs);
    }
    buildMaps();
    emit slotsChanged();
    emit clockChanged();
    m_chainOn = true;
    emit chainChanged();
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
