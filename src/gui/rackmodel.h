#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "hururack_state.h"

// The rack window's model: the ordered slot list from the rack state file,
// the scanned LADSPA catalog, per-slot generic controls, and the chain
// on/off/reload path through hururack-ctl.
class RackModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList slotList READ slotList NOTIFY slotsChanged)
    Q_PROPERTY(QVariantList available READ available NOTIFY availableChanged)
    Q_PROPERTY(int slotCount READ slotCount NOTIFY slotsChanged)
    Q_PROPERTY(bool chainOn READ chainOn NOTIFY chainChanged)
    Q_PROPERTY(bool bypassed READ bypassed NOTIFY chainChanged)
    Q_PROPERTY(bool chainBusy READ chainBusy NOTIFY chainChanged)
    Q_PROPERTY(QStringList inputLabels READ inputLabels NOTIFY devicesChanged)
    Q_PROPERTY(QStringList outputLabels READ outputLabels NOTIFY devicesChanged)
    Q_PROPERTY(QString input READ input NOTIFY devicesChanged)
    Q_PROPERTY(QString output READ output NOTIFY devicesChanged)
    Q_PROPERTY(QString inputRaw READ inputRaw NOTIFY devicesChanged)
    Q_PROPERTY(int inputIndex READ inputIndex NOTIFY devicesChanged)
    Q_PROPERTY(int outputIndex READ outputIndex NOTIFY devicesChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    Q_PROPERTY(int clockRate READ clockRate NOTIFY clockChanged)
    Q_PROPERTY(int clockQuantum READ clockQuantum NOTIFY clockChanged)
    Q_PROPERTY(bool clockLive READ clockLive NOTIFY clockChanged)
    Q_PROPERTY(QString status READ status WRITE setStatus NOTIFY statusChanged)

public:
    explicit RackModel(QObject *parent = nullptr);
    ~RackModel() override;

    QVariantList slotList() const { return m_slots; }
    QVariantList available() const { return m_available; }
    int slotCount() const { return m_rack.count; }
    bool chainOn() const { return m_chainOn; }
    bool bypassed() const { return m_bypassed; }
    bool chainBusy() const { return m_chainBusy; }
    QStringList inputLabels() const { return m_inputLabels; }
    QStringList outputLabels() const { return m_outputLabels; }
    // Current selections as picker labels (raw name when stale/unlisted).
    QString input() const
    {
        const int i = m_inputRaws.indexOf(m_inputRaw);
        return i >= 0 ? m_inputLabels.value(i) : m_inputRaw;
    }
    QString output() const
    {
        const int i = m_outputRaws.indexOf(m_outputRaw);
        if (i >= 0) return m_outputLabels.value(i);
        return m_outputRaw.isEmpty() ? QStringLiteral("(unset)") : m_outputRaw;
    }
    QString inputRaw() const { return m_inputRaw; }
    // Indices for the ComboBoxes. Binding currentIndex on a label is both
    // ambiguous (two devices can share a description) and stale after the
    // widget moves itself; the index is derived from the raw name instead.
    int inputIndex() const { return qMax(0, m_inputRaws.indexOf(m_inputRaw)); }
    int outputIndex() const { return qMax(0, m_outputRaws.indexOf(m_outputRaw)); }
    bool dirty() const { return m_dirty; }
    int clockRate() const { return m_clockRate; }
    int clockQuantum() const { return m_clockQuantum; }
    bool clockLive() const { return m_clockLive; }
    QString status() const { return m_status; }
    void setStatus(const QString &s);

    Q_INVOKABLE void addPlugin(const QString &label, const QString &plugin);
    Q_INVOKABLE void removeSlot(int index);
    Q_INVOKABLE void moveSlot(int index, int dir);
    Q_INVOKABLE void setControl(int slot, int ctrlIndex, double value);
    Q_INVOKABLE void apply();
    Q_INVOKABLE void toggleChain();
    Q_INVOKABLE void toggleBypass();
    Q_INVOKABLE void setInputIndex(int index);
    Q_INVOKABLE void setOutputIndex(int index);
    // Persistent clock profile (hururack-ctl rate|buffer). Values are the
    // preset lists in hururack_state.h; 0 = auto. Selection runs the ctl,
    // which stores the profile and restarts only when the chain is live.
    Q_INVOKABLE void setClockRate(int rate);
    Q_INVOKABLE void setClockQuantum(int quantum);
    Q_INVOKABLE void refreshDevices();
    Q_INVOKABLE void openEditor(int slot);
    Q_INVOKABLE void reloadState();

    // tests / CLI helpers
    void demoSeed();
    void refreshChain();

signals:
    void slotsChanged();
    void availableChanged();
    void chainChanged();
    void devicesChanged();
    void clockChanged();
    void dirtyChanged();
    void statusChanged();

private:
    void buildMaps();
    QVariantMap slotMap(int i) const;
    void runCtl(const QString &action, const QString &busyText, bool structural,
                const QStringList &args = {});
    void finishCtl(QProcess *p, int rc, const QString &action);
    void scheduleSave();
    void flushSave();
    void markDirtyForApply(const QString &statusText);
    void startDeviceFetch(bool sources);
    void seedDemoDevices();
    void parseDevices(bool sources, const QString &out);

    HrRack m_rack;
    QVariantList m_slots;
    QVariantList m_available;
    bool m_demo = false;
    bool m_dirty = false;
    QString m_status;

    QProcess *m_ctlProc = nullptr;
    QTimer m_chainPoll;
    bool m_chainOn = false;
    bool m_bypassed = false;
    bool m_chainBusy = false;
    bool m_pendingApply = false;

    // Descriptor cache, keyed "plugin|label": slotMap() runs on every
    // slider tick, and dlopen-ing every slot per tick is indefensible.
    mutable QHash<QString, HrPlugin> m_descCache;

    // Device pickers (like huruamp's in/out selectors): raw Pulse names in
    // parallel with human labels, fetched via `hururack-ctl sources|sinks`.
    // inputs[0] is always the "system" pseudo-entry (rack.sink mode).
    QStringList m_inputRaws{QStringLiteral("system")};
    QStringList m_inputLabels{QStringLiteral("System audio (rack.sink)")};
    QStringList m_outputRaws;
    QStringList m_outputLabels;
    QString m_inputRaw = QStringLiteral("system");
    QString m_outputRaw;
    QProcess *m_devProc = nullptr;

    // Persistent clock profile (rate Hz / quantum frames; 0 = auto). The
    // window reads it from rack.conf itself (hr_rack_load) and from the
    // ctl's status --porcelain (rate=/quantum=/clock_live=) on each poll.
    int m_clockRate = 0;
    int m_clockQuantum = 0;
    bool m_clockLive = false;

    // Control edits save throttled (first edit immediate, then at most
    // every 200 ms with a trailing flush), not once per slider pixel.
    QTimer m_saveTimer;
    QElapsedTimer m_saveClock;
    qint64 m_lastSaveMs = -1;
    bool m_savePending = false;
};
