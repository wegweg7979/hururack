#include "rackmodel.h"

#include <QFileInfo>

#include <cmath>
#include <cstring>

#include "hururack_scan.h"
#include "ladspa_min.h"

namespace {
constexpr int kFs = 48000;
}

RackModel::RackModel(QObject *parent) : QObject(parent)
{
    m_chainPoll.setInterval(3000);
    connect(&m_chainPoll, &QTimer::timeout, this, &RackModel::refreshChain);
    m_chainPoll.start();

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
}

RackModel::~RackModel()
{
    m_chainPoll.stop();
    if (m_ctlProc) {
        m_ctlProc->disconnect(this);
        if (m_ctlProc->state() != QProcess::NotRunning) {
            m_ctlProc->kill();
            m_ctlProc->waitForFinished(500);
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
    if (!m_demo) hr_rack_load(&m_rack);
    buildMaps();
    emit slotsChanged();
}

QVariantMap RackModel::slotMap(int i) const
{
    const HrSlot &s = m_rack.slot[i];
    QVariantMap m;
    m.insert(QStringLiteral("index"), i);
    m.insert(QStringLiteral("label"), QString::fromLatin1(s.label));
    m.insert(QStringLiteral("plugin"), QString::fromLatin1(s.plugin));
    QString name = QString::fromLatin1(s.label);
    QString editor;
    if (!strcmp(s.label, "hurusat_sat")) editor = QStringLiteral("hurusat-gui");
    else if (!strcmp(s.label, "flexeq_eq")) editor = QStringLiteral("flexeq-gui");
    else if (!strcmp(s.label, "speechfit_stereo")) editor = QStringLiteral("speechfit-gui");
    else if (!strcmp(s.label, "huruverb_reverb")) editor = QStringLiteral("huruverb-gui");
    else if (!strcmp(s.label, "hurukey_synth")) editor = QStringLiteral("hurukey-gui");

    HrPlugin p;
    char err[256] = "";
    QVariantList ctrls;
    if (hr_load_label(s.plugin, s.label, &p, err, sizeof(err)) == 0) {
        name = QString::fromLatin1(p.name);
        for (int c = 0; c < p.n_ctrl && c < HR_MAX_CTRL; ++c) {
            const HrCtrl &hc = p.ctrl[c];
            float lo, hi, def;
            hr_ctrl_bounds(&hc, kFs, &lo, &hi, &def);
            float v = hr_ctrl_default(&hc, kFs);
            for (int k = 0; k < s.n_ctrl; ++k)
                if (s.ctrl_idx[k] == c) { v = s.ctrl_val[k]; break; }
            const bool bbelow = (hc.hint & LADSPA_HINT_BOUNDED_BELOW) != 0;
            const bool babove = (hc.hint & LADSPA_HINT_BOUNDED_ABOVE) != 0;
            // Unbounded controls (some system plugins leave bounds 0..0) still
            // need a usable slider range.
            if (!bbelow) lo = 0.0f;
            if (!babove) hi = v > 0.0f ? v * 4.0f : 2.0f;
            if (hi <= lo) hi = lo + 2.0f;
            QVariantMap cm;
            cm.insert(QStringLiteral("index"), c);
            cm.insert(QStringLiteral("name"), QString::fromLatin1(hc.name));
            cm.insert(QStringLiteral("lo"), (double)lo);
            cm.insert(QStringLiteral("hi"), (double)hi);
            cm.insert(QStringLiteral("value"), (double)v);
            cm.insert(QStringLiteral("isInt"), hr_ctrl_is_integer(&hc) != 0);
            cm.insert(QStringLiteral("isLog"), hr_ctrl_is_log(&hc) != 0 && lo > 0.0f && hi > lo);
            ctrls.append(cm);
        }
    } else {
        name = QStringLiteral("%1 (missing)").arg(QString::fromLatin1(s.label));
    }
    m.insert(QStringLiteral("name"), name);
    m.insert(QStringLiteral("controls"), ctrls);
    m.insert(QStringLiteral("editor"), editor);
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
    if (m_chainOn) runCtl(QStringLiteral("reload"), QStringLiteral("updating the chain (PipeWire restart, ~2 s)…"), true);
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
    if (m_chainOn) runCtl(QStringLiteral("reload"), QStringLiteral("updating the chain (PipeWire restart, ~2 s)…"), true);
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
    if (m_chainOn) runCtl(QStringLiteral("reload"), QStringLiteral("updating the chain (PipeWire restart, ~2 s)…"), true);
}

void RackModel::setControl(int slot, int ctrlIndex, double value)
{
    if (slot < 0 || slot >= m_rack.count) return;
    if (hr_rack_set(&m_rack, slot, ctrlIndex, (float)value) != 0) return;
    if (saveIfLive(&m_rack, m_demo) != 0) {
        setStatus(QStringLiteral("could not write the rack state file"));
        return;
    }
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

void RackModel::openEditor(int slot)
{
    if (slot < 0 || slot >= m_rack.count) return;
    const QString lbl = QString::fromLatin1(m_rack.slot[slot].label);
    QString prog;
    if (lbl == QLatin1String("hurusat_sat")) prog = QStringLiteral("hurusat-gui");
    else if (lbl == QLatin1String("flexeq_eq")) prog = QStringLiteral("flexeq-gui");
    else if (lbl == QLatin1String("speechfit_stereo")) prog = QStringLiteral("speechfit-gui");
    else if (lbl == QLatin1String("huruverb_reverb")) prog = QStringLiteral("huruverb-gui");
    else if (lbl == QLatin1String("hurukey_synth")) prog = QStringLiteral("hurukey-gui");
    if (prog.isEmpty()) {
        setStatus(QStringLiteral("%1 has no dedicated window — use its controls here").arg(lbl));
        return;
    }
    if (!QProcess::startDetached(prog, {})) {
        setStatus(QStringLiteral("could not start %1").arg(prog));
        return;
    }
    setStatus(QStringLiteral("opened %1 (edits there go live through its shared file)").arg(prog));
}

void RackModel::runCtl(const QString &action, const QString &busyText, bool structural)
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
    p->start(QStringLiteral("hururack-ctl"), QStringList{action});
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
        if (rc == 0) m_chainOn = true;
    } else if (action == QLatin1String("off")) {
        if (rc == 0) m_chainOn = false;
    } else if (action == QLatin1String("reload") && rc != 0) {
        /* chain stays whatever it was; the status line tells the story */
    }
    if (action == QLatin1String("reload") && rc == 0 && m_dirty) {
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
        const QString out = QString::fromLocal8Bit(p->readAllStandardOutput());
        for (const QString &line : out.split(QLatin1Char('\n'))) {
            if (line.startsWith(QLatin1String("conf:")) &&
                !line.contains(QLatin1String("(none)")))
                on = true;
        }
        if (m_ctlProc != p) { p->deleteLater(); return; }
        m_ctlProc = nullptr;
        if (m_chainOn != on) { m_chainOn = on; emit chainChanged(); }
        p->deleteLater();
    });
    p->start(QStringLiteral("hururack-ctl"), QStringList{QStringLiteral("status")});
}

void RackModel::demoSeed()
{
    // Offscreen render / screenshots: a 3-slot rack in memory, state file untouched.
    m_demo = true;
    memset(&m_rack, 0, sizeof(m_rack));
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
    m_chainOn = true;
    emit chainChanged();
    m_status = QStringLiteral("demo rack — state file untouched");
    emit statusChanged();
}
