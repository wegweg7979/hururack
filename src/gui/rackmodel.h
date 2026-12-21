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
    Q_PROPERTY(bool chainBusy READ chainBusy NOTIFY chainChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    Q_PROPERTY(QString status READ status WRITE setStatus NOTIFY statusChanged)

public:
    explicit RackModel(QObject *parent = nullptr);
    ~RackModel() override;

    QVariantList slotList() const { return m_slots; }
    QVariantList available() const { return m_available; }
    int slotCount() const { return m_rack.count; }
    bool chainOn() const { return m_chainOn; }
    bool chainBusy() const { return m_chainBusy; }
    bool dirty() const { return m_dirty; }
    QString status() const { return m_status; }
    void setStatus(const QString &s);

    Q_INVOKABLE void addPlugin(const QString &label, const QString &plugin);
    Q_INVOKABLE void removeSlot(int index);
    Q_INVOKABLE void moveSlot(int index, int dir);
    Q_INVOKABLE void setControl(int slot, int ctrlIndex, double value);
    Q_INVOKABLE void apply();
    Q_INVOKABLE void toggleChain();
    Q_INVOKABLE void openEditor(int slot);
    Q_INVOKABLE void reloadState();

    // tests / CLI helpers
    void demoSeed();
    void refreshChain();

signals:
    void slotsChanged();
    void availableChanged();
    void chainChanged();
    void dirtyChanged();
    void statusChanged();

private:
    void buildMaps();
    QVariantMap slotMap(int i) const;
    void runCtl(const QString &action, const QString &busyText, bool structural);
    void finishCtl(QProcess *p, int rc, const QString &action);
    void scheduleSave();
    void flushSave();
    void markDirtyForApply(const QString &statusText);

    HrRack m_rack;
    QVariantList m_slots;
    QVariantList m_available;
    bool m_demo = false;
    bool m_dirty = false;
    QString m_status;

    QProcess *m_ctlProc = nullptr;
    QTimer m_chainPoll;
    bool m_chainOn = false;
    bool m_chainBusy = false;
    bool m_pendingApply = false;

    // Descriptor cache, keyed "plugin|label": slotMap() runs on every
    // slider tick, and dlopen-ing every slot per tick is indefensible.
    mutable QHash<QString, HrPlugin> m_descCache;

    // Control edits save throttled (first edit immediate, then at most
    // every 200 ms with a trailing flush), not once per slider pixel.
    QTimer m_saveTimer;
    QElapsedTimer m_saveClock;
    qint64 m_lastSaveMs = -1;
    bool m_savePending = false;
};
