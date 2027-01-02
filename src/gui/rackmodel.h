#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include "glue_clock.h"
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
    // Master musical transport shared with generator slots (glue_clock.h).
    Q_PROPERTY(double tempo READ tempo NOTIFY transportChanged)
    Q_PROPERTY(double swing READ swing NOTIFY transportChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY transportChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoChanged)
    Q_PROPERTY(QString status READ status WRITE setStatus NOTIFY statusChanged)

public:
    // deferDevices: skip the startup `hururack-ctl sources|sinks` fetch (used
    // by --status, which only needs the slot list, and by --demo, which seeds
    // placeholder devices and must not touch the host session).
    explicit RackModel(QObject *parent = nullptr, bool deferDevices = false);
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
    double tempo() const { return m_tempo; }
    double swing() const { return m_swing; }
    bool playing() const { return m_playing; }
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    QString status() const { return m_status; }
    void setStatus(const QString &s);

    Q_INVOKABLE void addPlugin(const QString &label, const QString &plugin);
    Q_INVOKABLE void removeSlot(int index);
    Q_INVOKABLE void moveSlot(int index, int dir);
    Q_INVOKABLE void setControl(int slot, int ctrlIndex, double value);
    // Toggle a slot's own Bypass control: stored in rack.conf immediately,
    // then sent live through hururack-ctl bypass-slot (no PipeWire restart).
    // Falls back to the apply (restart) path, with the value already stored,
    // when the live send fails.
    Q_INVOKABLE void setSlotBypass(int slot, bool on);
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
    // Master transport: tempo/swing persist in rack.conf and update the
    // shared clock live; play/stop toggles the transport. No PipeWire restart.
    Q_INVOKABLE void toggleTransport();
    Q_INVOKABLE void setTempo(double bpm);
    Q_INVOKABLE void nudgeTempo(double delta);
    Q_INVOKABLE void setSwing(double swing);
    Q_INVOKABLE void nudgeSwing(double delta);
    // Undo/redo of slot/control edits; beginGesture/endGesture coalesce a
    // slider drag into one history entry.
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void beginGesture();
    Q_INVOKABLE void endGesture();
    Q_INVOKABLE void refreshDevices();
    Q_INVOKABLE void openEditor(int slot);
    Q_INVOKABLE void reloadState();

    // tests / CLI helpers
    void demoSeed();
    void refreshChain();
    // Live-read a slot plugin's published bypass flag from its shared file
    // (the seven plugins with a shared `bypassed` int; speechfit publishes
    // through its meter file instead). Returns -1 when no live value is
    // available, so the caller falls back to the rack.conf value. When
    // pluginPath is given, the .so basename must match the owned plugin too
    // (a foreign LADSPA reusing one of our labels must not read our file).
    int liveBypassed(const QString &label,
                     const QString &pluginPath = QString()) const;
    // True when the slot's dedicated editor binary is actually installed.
    bool editorInstalled(const QString &editor) const;
    // (Re-)arm the rack.conf watcher after (re)loading state.
    void armStateWatch();
    // Re-read rack.conf into m_rack (no map rebuild), merging a pending
    // throttled tick; no-op in demo mode.
    void refreshState();

signals:
    void slotsChanged();
    void availableChanged();
    void chainChanged();
    void devicesChanged();
    void clockChanged();
    void transportChanged();
    void undoChanged();
    void dirtyChanged();
    void statusChanged();

private:
    void buildMaps();
    QVariantMap slotMap(int i) const;
    void runCtl(const QString &action, const QString &busyText,
                const QStringList &args = {});
    void finishCtl(QProcess *p, int rc, const QString &action);
    void runTransportCtl(const QString &action, const QStringList &args,
                         const QString &busyText);
    void refreshTransportClock();
    QString resolvePwset();
    void queueLiveControl(int slot, int ctrlIndex, double value);
    void startNextLiveControl();
    void pushUndo();
    void restoreSnapshot(const HrRack &snap, const QString &label);
    QByteArray stateHash() const;
    int saveStateNow();
    bool syncPendingToDisk();
    void onStateFileEvent();
    void scheduleSave();
    void flushSave();
    void markDirtyForApply(const QString &statusText);
    void startDeviceFetch(bool sources);
    void seedDemoDevices();
    void parseDevices(bool sources, const QString &out);

    HrRack m_rack {};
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
    // Editor binary lookup cache: findExecutable() on every slotMap() tick is
    // avoided, and demo/offscreen is deterministic without the editor installed.
    mutable QHash<QString, bool> m_editorCache;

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

    // Master transport state: tempo/swing from rack.conf, playing polled
    // from the shared runtime clock file (glue_clock_reader_*).
    double m_tempo = HR_TEMPO_DEFAULT;
    double m_swing = 0.0;
    bool m_playing = false;
    GlueClockReader m_clockReader {};
    bool m_clockReaderReady = false;
    QTimer m_transportPoll;
    QProcess *m_transportProc = nullptr;
    QString m_transportPendingAction;
    QStringList m_transportPendingArgs;
    QString m_transportPendingBusy;

    // Generic live control updates (pwset next to hururack-ctl): one
    // in-flight process plus a queue of pending updates — one entry per
    // control (a newer value for the same control replaces the queued one,
    // a different control keeps its own slot), so a second slider's value is
    // never dropped, just delayed.
    struct LiveUpdate {
        int slot = -1;
        QString name;
        bool isInt = false;
        double value = 0.0;
    };
    QString m_pwsetPath;
    bool m_pwsetChecked = false;
    qint64 m_pwsetCheckMs = -100000; // re-resolve a missing helper after a while
    QProcess *m_liveProc = nullptr;
    QVector<LiveUpdate> m_liveQueue;

    // Undo/redo snapshots of the rack state (slots, controls, tempo/swing,
    // graph clock profile); capped like omarchy-rack's 64-entry stack.
    QVector<HrRack> m_undo;
    QVector<HrRack> m_redo;
    bool m_inGesture = false;
    bool m_gesturePushed = false;


    // Control edits save throttled (first edit immediate, then at most
    // every 200 ms with a trailing flush), not once per slider pixel.
    QTimer m_saveTimer;
    QElapsedTimer m_saveClock;
    qint64 m_lastSaveMs = -1;
    bool m_savePending = false;
    QByteArray m_diskHash; // hash of rack.conf bytes as last loaded or written by us
    bool m_pendingValid = false;
    int m_pendingSlot = -1;
    int m_pendingCtrl = -1;
    float m_pendingValue = 0.0f;

    // Staged clock profile: a ctl rate/buffer command is in flight until the
    // poll (or its rc) confirms it; an unstaged half always adopts disk/poll.
    bool m_clockRateStaged = false;
    bool m_clockQuantumStaged = false;

    // Per-slot live bypass: -1 unknown (poll writes it unconditionally, so a
    // stopped plugin falls back to the stored value), else 0/1.
    QVector<int> m_liveCache;

    // rack.conf is also written by `hururack set` (speechfit-gui's preset
    // path) and by hand. Watch it so a recompiled slot list never writes a
    // stale in-memory copy over those edits; we write it ourselves too, so
    // our own hashed save is ignored and the watcher is re-armed on both
    // save and reload.
    QFileSystemWatcher m_stateWatcher;
    QTimer m_livePoll; // live bypass flags from the plugins' shared files
};
