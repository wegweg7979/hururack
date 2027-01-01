// Model tests: state edits through the rack model, catalog availability, demo
// mode not touching state, and the chain on/off path with a fake hururack-ctl.
#include <QtTest>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <cstring>

#include "rackmodel.h"

class GuiTests : public QObject
{
    Q_OBJECT
private slots:
    void init();
    void cleanup();

    void catalogAndAdd();
    void editorsCoverOwnPlugins();
    void slotBypassIsAButtonNotASlider();
    void externalStateEditSurvivesSave();
    void externalClockEditSurvivesSave();
    void pendingTickSurvivesOwnSave();
    void liveBypassFlagWins();
    void editMoveRemove();
    void demoDoesNotWriteState();
    void chainToggleDryRun();
    void slotBypassLive();
    void clockProfile();
    void statusTimeoutKeepsChainState();
    void ctlTimeoutReportsAndClearsBusy();

private:
    QTemporaryDir *m_tmp = nullptr;
};

void GuiTests::init()
{
    m_tmp = new QTemporaryDir;
    qputenv("XDG_CONFIG_HOME", (m_tmp->path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", m_tmp->path().toUtf8());
    qputenv("HURURACK_RACK", (m_tmp->path() + "/config/hururack/rack.conf").toUtf8());
    qunsetenv("HURUSAT_SHARED");
    qunsetenv("FLEXEQ_SHARED");
    qunsetenv("AUTODRUMS_SHARED");
    qunsetenv("HURUECHO_SHARED");
    qunsetenv("HURURACK_GUI_TIMEOUT_MS");
}

void GuiTests::cleanup()
{
    delete m_tmp;
    m_tmp = nullptr;
}

static QVariantMap findAvail(const QVariantList &list, const QString &label)
{
    for (const QVariant &v : list) {
        const QVariantMap m = v.toMap();
        if (m.value("label").toString() == label) return m;
    }
    return {};
}

static QString statePath()
{
    return QString::fromLocal8Bit(qgetenv("HURURACK_RACK"));
}

static bool writeStateFile(const QByteArray &data)
{
    const QString path = statePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = f.write(data) == data.size();
    f.close();
    return ok;
}

static QByteArray readStateFile()
{
    QFile f(statePath());
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray data = f.readAll();
    f.close();
    return data;
}

static bool slotControlIs(const RackModel &rack, int slot, int ctrlIndex, double expected)
{
    const QVariantList ctrls =
        rack.slotList().value(slot).toMap().value("controls").toList();
    for (const QVariant &v : ctrls) {
        const QVariantMap cm = v.toMap();
        if (cm.value("index").toInt() == ctrlIndex)
            return qAbs(cm.value("value").toDouble() - expected) < 1e-4;
    }
    return false;
}

// Temporarily swap PATH for one test (restored on return, including QVERIFY
// early returns); never export into the enclosing shell.
struct PathGuard {
    QByteArray old;
    explicit PathGuard(const QByteArray &value) : old(qgetenv("PATH"))
    {
        qputenv("PATH", value);
    }
    ~PathGuard() { qputenv("PATH", old); }
};

// Temporarily set an env var, restoring its previous state on scope exit.
struct EnvGuard {
    QByteArray name;
    QByteArray old;
    bool had = false;
    EnvGuard(const char *key, const QByteArray &value)
        : name(key), had(qEnvironmentVariableIsSet(key))
    {
        old = qgetenv(key);
        qputenv(key, value);
    }
    ~EnvGuard()
    {
        if (had) qputenv(name.constData(), old);
        else qunsetenv(name.constData());
    }
};

// Fake hururack-ctl for the chain/bypass paths: state is markers under
// XDG_CONFIG_HOME; every invocation's argv is appended to logPath. With
// failBypass the bypass-slot subcommand exits 1 with stderr text.
static QString writeFakeCtl(const QString &binDir, const QString &logPath, bool failBypass)
{
    QDir().mkpath(binDir);
    const QString ctl = binDir + "/hururack-ctl";
    QFile s(ctl);
    if (!s.open(QIODevice::WriteOnly)) return {};
    const QByteArray log = logPath.toUtf8();
    s.write("#!/bin/sh\n"
            "echo \"$*\" >> \"" + log + "\"\n"
            "conf=\"$XDG_CONFIG_HOME/pipewire/pipewire.conf.d/90-hururack-sink.conf\"\n"
            "case \"$1\" in\n"
            "  status) byp=0; [ -f \"$(dirname \"$conf\")/bypassed.marker\" ] && byp=1; inp=system; [ -f \"$(dirname \"$conf\")/input.marker\" ] && inp=$(cat \"$(dirname \"$conf\")/input.marker\"); if [ \"$2\" = \"--porcelain\" ]; then if [ -f \"$conf\" ]; then echo \"chain_on=1\"; else echo \"chain_on=0\"; fi; echo \"bypassed=$byp\"; echo \"input=$inp\"; echo \"target=dryrun.sink\"; elif [ -f \"$conf\" ]; then echo \"conf:     $conf\"; else echo \"conf:     (none)\"; fi ;;\n"
            "  sources) printf 'alsa_input.pci.hw-mic\\tBuilt-in Microphone\\n' ;;\n"
            "  sinks) printf 'dryrun.sink\\tDry-run Sink\\n' ;;\n"
            "  input) mkdir -p \"$(dirname \"$conf\")\"; printf '%s' \"$2\" > \"$(dirname \"$conf\")/input.marker\"; echo \"input -> $2 (chain restarting)\" ;;\n"
            "  output) echo \"output -> $2 (chain restarting)\" ;;\n"
            "  on) mkdir -p \"$(dirname \"$conf\")\"; rm -f \"$(dirname \"$conf\")/bypassed.marker\"; echo x > \"$conf\"; echo \"hururack chain enabled\" ;;\n"
            "  off) rm -f \"$conf\" \"$(dirname \"$conf\")/bypassed.marker\"; echo \"removed hururack config\" ;;\n"
            "  bypass) mkdir -p \"$(dirname \"$conf\")\"; touch \"$(dirname \"$conf\")/bypassed.marker\"; echo \"bypassed: all streams go straight to hardware\" ;;\n"
            "  use) rm -f \"$(dirname \"$conf\")/bypassed.marker\"; echo \"default sink -> rack\" ;;\n"
            "  reload) echo \"rewrote chain\" ;;\n"
            "  rate|buffer) echo \"$1=$2\" ;;\n"
            "  bypass-slot) "
            + (failBypass
                   ? "echo \"pwset: simulated live failure\" >&2; exit 1 ;;\n"
                   : "echo \"slot $2 bypass $3 applied live (no restart)\" ;;\n")
            + "esac\n");
    s.close();
    s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return ctl;
}

void GuiTests::catalogAndAdd()
{
    RackModel rack;
    const QVariantMap hs = findAvail(rack.available(), QStringLiteral("hurusat_sat"));
    const QVariantMap eq = findAvail(rack.available(), QStringLiteral("flexeq_eq"));
    QVERIFY2(!hs.isEmpty(), "hurusat_sat missing from the scanned catalog");
    QVERIFY2(!eq.isEmpty(), "flexeq_eq missing from the scanned catalog");
    QCOMPARE(rack.slotCount(), 0);

    rack.addPlugin(hs.value("label").toString(), hs.value("plugin").toString());
    QCOMPARE(rack.slotCount(), 1);
    QCOMPARE(rack.slotList()[0].toMap().value("label").toString(), QStringLiteral("hurusat_sat"));
    QCOMPARE(rack.slotList()[0].toMap().value("editor").toString(), QStringLiteral("hurusat-gui"));
    // hurusat's only control is Bypass: it is a highlighted button on the
    // slot card, not a 0..1 slider, so the generic control list is empty.
    const QVariantList ctrls = rack.slotList()[0].toMap().value("controls").toList();
    QCOMPARE(ctrls.size(), 0);
    QCOMPARE(rack.slotList()[0].toMap().value("hasBypass").toBool(), true);
    QCOMPARE(rack.slotList()[0].toMap().value("bypassIndex").toInt(), 0);
    QCOMPARE(rack.slotList()[0].toMap().value("bypassed").toBool(), false);

    rack.addPlugin(eq.value("label").toString(), eq.value("plugin").toString());
    QCOMPARE(rack.slotCount(), 2);
    QCOMPARE(rack.slotList()[1].toMap().value("editor").toString(), QStringLiteral("flexeq-gui"));
}

void GuiTests::editorsCoverOwnPlugins()
{
    RackModel rack;
    const QList<QPair<QString, QString>> expected = {
        {QStringLiteral("huruexciter_ax"), QStringLiteral("huruexciter-gui")},
        {QStringLiteral("hurumeter_meter"), QStringLiteral("hurumeter-gui")},
        {QStringLiteral("hurusampler"), QStringLiteral("hurusampler-gui")},
        {QStringLiteral("hurukey_synth"), QStringLiteral("hurukey-gui")},
        {QStringLiteral("huruverb_reverb"), QStringLiteral("huruverb-gui")},
        {QStringLiteral("autodrums"), QStringLiteral("autodrums-gui")},
        {QStringLiteral("huruecho_tape_echo"), QStringLiteral("huruecho-gui")},
    };
    int checked = 0;
    for (const auto &pair : expected) {
        const QVariantMap avail = findAvail(rack.available(), pair.first);
        if (avail.isEmpty()) continue;
        rack.addPlugin(avail.value("label").toString(), avail.value("plugin").toString());
        const QVariantMap slot = rack.slotList().last().toMap();
        QCOMPARE(slot.value("label").toString(), pair.first);
        QCOMPARE(slot.value("editor").toString(), pair.second);
        // The suite generators make sound on their own: adding them from the
        // window must mark the slot generator so the rack stays non-passive.
        if (pair.first == QStringLiteral("autodrums") ||
            pair.first == QStringLiteral("hurusampler") ||
            pair.first == QStringLiteral("hurukey_synth"))
            QVERIFY2(slot.value("generator").toBool(),
                     qPrintable(pair.first + QStringLiteral(" slot is not marked generator")));
        ++checked;
    }
    QVERIFY2(checked > 0, "none of the own plugins with editors were found");
}

void GuiTests::slotBypassIsAButtonNotASlider()
{
    // Every slot with a Bypass port exposes it as the card's highlighted
    // button (hasBypass/bypassIndex/bypassed), never as a generic slider.
    // speechfit is the extreme case: 19 controls in the descriptor, but it
    // has its own editor window (speechfit-gui, live through the shared
    // file), so the rack card carries no sliders for it at all — only the
    // bypass button on control 18 (port 22) plus edit/↑/↓/remove.
    RackModel rack;
    const QVariantMap sf = findAvail(rack.available(), QStringLiteral("speechfit_stereo"));
    if (sf.isEmpty()) QSKIP("speechfit_stereo not in the scanned catalog");
    rack.addPlugin(sf.value("label").toString(), sf.value("plugin").toString());
    const QVariantMap slot = rack.slotList()[0].toMap();
    QCOMPARE(slot.value("label").toString(), QStringLiteral("speechfit_stereo"));
    QCOMPARE(slot.value("editor").toString(), QStringLiteral("speechfit-gui"));
    QCOMPARE(slot.value("hasBypass").toBool(), true);
    QCOMPARE(slot.value("bypassIndex").toInt(), 18); // port 22, after the 18 effects
    QCOMPARE(slot.value("bypassed").toBool(), false);
    QCOMPARE(slot.value("controls").toList().size(), 0);

    // The button writes the plugin's own Bypass control through setControl,
    // so the toggle lands in rack.conf like any other control edit.
    rack.setControl(0, slot.value("bypassIndex").toInt(), 1.0);
    QCOMPARE(rack.slotList()[0].toMap().value("bypassed").toBool(), true);
    QFile f(qgetenv("HURURACK_RACK"));
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray text = f.readAll();
    f.close();
    QVERIFY2(text.contains("control = 18 1"),
             qPrintable(QStringLiteral("bypass toggle not stored (got: %1)").arg(QString::fromLocal8Bit(text))));
    rack.setControl(0, 18, 0.0);
    QCOMPARE(rack.slotList()[0].toMap().value("bypassed").toBool(), false);
}

void GuiTests::externalStateEditSurvivesSave()
{
    // rack.conf is also written by `hururack set` (speechfit-gui's preset
    // path). The GUI holds an in-memory copy and rewrites the whole file on
    // every save, so an external edit made behind its back must survive the
    // next save — the watcher reloads on the external write, and each
    // mutator re-reads before editing (refreshState).
    //
    // Pre-create the config dir + minimal rack.conf BEFORE constructing the
    // model so even the old watcher (file-only, armed only when the file
    // existed) arms, making the watcher-isolation check an honest one.
    QVERIFY(writeStateFile("# hururack - ordered audio chain\n"));
    // Keep editor binaries off PATH here so speechfit's generic controls stay
    // in slotList (the watcher assertion reads control 0 from slotList).
    PathGuard pathGuard("/usr/bin:/bin");
    RackModel rack;
    const QVariantMap sf = findAvail(rack.available(), QStringLiteral("speechfit_stereo"));
    if (sf.isEmpty()) QSKIP("speechfit_stereo not in the scanned catalog");
    rack.addPlugin(sf.value("label").toString(), sf.value("plugin").toString());

    // External edit: change control 0 (speechfit's Highpass) behind the
    // window's back, as `hururack set 0 0 200` would.
    {
        QFile f(statePath());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QString text = QString::fromLocal8Bit(f.readAll());
        f.close();
        QVERIFY2(text.contains(QStringLiteral("control = 0 ")),
                 qPrintable(QStringLiteral("no control 0 line to edit (got: %1)").arg(text)));
        text.replace(QRegularExpression(QStringLiteral("control = 0 [^\\n]*")),
                       QStringLiteral("control = 0 200"));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(text.toUtf8());
        f.close();
    }
    // Watcher isolation: with NO mutator called in between, the model alone
    // must pick up the external edit.
    QTRY_VERIFY_WITH_TIMEOUT(slotControlIs(rack, 0, 0, 200.0), 3000);

    // The bypass-button write must land on the fresh state, not restore
    // the stale preset: control 0 stays 200, bypass becomes 1.
    rack.setControl(0, 18, 1.0);
    const QByteArray text = readStateFile();
    QVERIFY2(text.contains("control = 0 200"),
             qPrintable(QStringLiteral("external edit lost (got: %1)").arg(QString::fromLocal8Bit(text))));
    QVERIFY2(text.contains("control = 18 1"),
             qPrintable(QStringLiteral("bypass toggle not stored (got: %1)").arg(QString::fromLocal8Bit(text))));
}

void GuiTests::externalClockEditSurvivesSave()
{
    // An external edit to the clock profile made immediately before a slot
    // edit must survive it: no staged snapshot may restamp the old rate over
    // the externally written value.
    QVERIFY(writeStateFile("rate = 48000\n"));
    RackModel rack;
    const QVariantMap amp = findAvail(rack.available(), QStringLiteral("amp_stereo"));
    QVERIFY(!amp.isEmpty());
    rack.addPlugin(amp.value("label").toString(), amp.value("plugin").toString());

    // Rewrite the file externally (no qWait / event-loop turn).
    {
        const QByteArray cur = readStateFile();
        QString text = QString::fromLocal8Bit(cur);
        QVERIFY2(text.contains(QStringLiteral("rate = 48000")),
                 qPrintable(QStringLiteral("no rate line to edit (got: %1)").arg(text)));
        text.replace(QRegularExpression(QStringLiteral("rate = 48000")),
                     QStringLiteral("rate = 44100"));
        QVERIFY(writeStateFile(text.toUtf8()));
    }
    rack.setControl(0, 0, 0.5);
    const QByteArray text = readStateFile();
    QVERIFY2(text.contains("rate = 44100"),
             qPrintable(QStringLiteral("external clock edit lost (got: %1)").arg(QString::fromLocal8Bit(text))));
    QCOMPARE(rack.clockRate(), 44100);
}

void GuiTests::pendingTickSurvivesOwnSave()
{
    // Pre-create rack.conf so the watcher is armed for the model's own saves.
    // The watcher event from the immediate save must not drop the throttled
    // second tick: the last drag value has to reach disk and slotList.
    QVERIFY(writeStateFile("# hururack - ordered audio chain\n"));
    RackModel rack;
    const QVariantMap amp = findAvail(rack.available(), QStringLiteral("amp_stereo"));
    QVERIFY(!amp.isEmpty());
    rack.addPlugin(amp.value("label").toString(), amp.value("plugin").toString());

    rack.setControl(0, 0, 0.25); // immediate save
    rack.setControl(0, 0, 0.75); // throttled, pending
    QTest::qWait(600);           // watcher event for save 1 + timer flush of tick 2

    const QByteArray text = readStateFile();
    QVERIFY2(text.contains("control = 0 0.75"),
             qPrintable(QStringLiteral("pending tick lost (got: %1)").arg(QString::fromLocal8Bit(text))));
    QVERIFY2(slotControlIs(rack, 0, 0, 0.75),
             "slotList does not show the pending tick's value");
}

void GuiTests::liveBypassFlagWins()
{
    // A running own-plugin publishes its bypass flag in its shared file;
    // slotList keeps the STORED bypassed value and carries the live one
    // separately (liveBypassed/bypassLive) so the QML label can prefer live
    // state and fall back to stored when the plugin is stopped.
    // flexeq's FeqShared publishes pseq/running/bypassed at 732/736/740.
    const QString shared = m_tmp->path() + "/flexeq-test.shared";
    qputenv("FLEXEQ_SHARED", shared.toUtf8());
    auto writeShared = [&shared](uint32_t magic, int pseq, int running, int bypassed) {
        QFile f(shared);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray blob(1024, '\0');
        memcpy(blob.data(), &magic, 4);
        auto *ints = reinterpret_cast<int *>(blob.data());
        ints[732 / 4] = pseq;
        ints[736 / 4] = running;
        ints[740 / 4] = bypassed;
        f.write(blob);
        f.close();
    };
    writeShared(0x46455132u, 2, 1, 1);

    RackModel rack;
    const QVariantMap eq = findAvail(rack.available(), QStringLiteral("flexeq_eq"));
    if (eq.isEmpty()) QSKIP("flexeq_eq not in the scanned catalog");
    rack.addPlugin(eq.value("label").toString(), eq.value("plugin").toString());
    // Stored value is 0 (fresh slot); slotList's "bypassed" stays stored.
    QCOMPARE(rack.slotList()[0].toMap().value("bypassed").toBool(), false);
    QCOMPARE(rack.liveBypassed(QStringLiteral("flexeq_eq")), 1);
    QCOMPARE(rack.liveBypassed(QStringLiteral("amp_stereo")), -1); // no reader
    // The 500 ms poll publishes the live flag into slotList.
    QTRY_VERIFY_WITH_TIMEOUT(
        rack.slotList()[0].toMap().value("liveBypassed").toInt() == 1
            && rack.slotList()[0].toMap().value("bypassLive").toBool() == true,
        3000);

    // Negative direct reads: odd pseq, stopped plugin, wrong magic.
    writeShared(0x46455132u, 3, 1, 1);
    QCOMPARE(rack.liveBypassed(QStringLiteral("flexeq_eq")), -1);
    writeShared(0x46455132u, 2, 0, 1);
    QCOMPARE(rack.liveBypassed(QStringLiteral("flexeq_eq")), -1);
    writeShared(0xdeadbeefu, 2, 1, 1);
    QCOMPARE(rack.liveBypassed(QStringLiteral("flexeq_eq")), -1);

    qunsetenv("FLEXEQ_SHARED");

    // autodrums publishes pseq/running/bypassed at 3840/3844/3848, magic ADM1.
    const QString adShared = m_tmp->path() + "/autodrums-test.shared";
    qputenv("AUTODRUMS_SHARED", adShared.toUtf8());
    auto writeAdShared = [&adShared](uint32_t magic, int pseq, int running, int bypassed) {
        QFile f(adShared);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray blob(4096, '\0');
        memcpy(blob.data(), &magic, 4);
        auto *ints = reinterpret_cast<int *>(blob.data());
        ints[3840 / 4] = pseq;
        ints[3844 / 4] = running;
        ints[3848 / 4] = bypassed;
        f.write(blob);
        f.close();
    };
    writeAdShared(0x41444D31u, 2, 1, 1);
    const QVariantMap ad = findAvail(rack.available(), QStringLiteral("autodrums"));
    if (!ad.isEmpty()) {
        rack.addPlugin(ad.value("label").toString(), ad.value("plugin").toString());
        QCOMPARE(rack.liveBypassed(QStringLiteral("autodrums")), 1);
        writeAdShared(0x41444D31u, 3, 1, 1);
        QCOMPARE(rack.liveBypassed(QStringLiteral("autodrums")), -1); // odd pseq
        writeAdShared(0x41444D31u, 2, 0, 1);
        QCOMPARE(rack.liveBypassed(QStringLiteral("autodrums")), -1); // stopped
        writeAdShared(0xdeadbeefu, 2, 1, 1);
        QCOMPARE(rack.liveBypassed(QStringLiteral("autodrums")), -1); // bad magic
    }
    qunsetenv("AUTODRUMS_SHARED");
}

void GuiTests::editMoveRemove()
{
    RackModel rack;
    const QVariantMap hs = findAvail(rack.available(), QStringLiteral("hurusat_sat"));
    const QVariantMap eq = findAvail(rack.available(), QStringLiteral("flexeq_eq"));
    const QVariantMap amp = findAvail(rack.available(), QStringLiteral("amp_stereo"));
    QVERIFY(!hs.isEmpty());
    QVERIFY(!amp.isEmpty());
    rack.addPlugin(hs.value("label").toString(), hs.value("plugin").toString());
    rack.addPlugin(amp.value("label").toString(), amp.value("plugin").toString());

    // generic plugin controls are exposed with a usable range
    const QVariantMap ampSlot = rack.slotList()[1].toMap();
    const QVariantList ampCtrls = ampSlot.value("controls").toList();
    QCOMPARE(ampCtrls.size(), 1);
    QCOMPARE(ampCtrls[0].toMap().value("name").toString(), QStringLiteral("Gain"));
    QVERIFY(ampCtrls[0].toMap().value("hi").toDouble() >
            ampCtrls[0].toMap().value("lo").toDouble());

    rack.setControl(1, 0, 0.5);
    QCOMPARE(rack.slotList()[1].toMap().value("controls").toList()[0].toMap()
                 .value("value").toDouble(), 0.5);
    QVERIFY(!rack.dirty()); // chain off: nothing pending

    // state file must hold the value so the CLI/GUI agree
    QFile f(qgetenv("HURURACK_RACK"));
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray text = f.readAll();
    QVERIFY(text.contains("control = 0 0.5"));
    f.close();

    rack.moveSlot(0, 1);
    QCOMPARE(rack.slotList()[0].toMap().value("label").toString(), QStringLiteral("amp_stereo"));
    QCOMPARE(rack.slotList()[1].toMap().value("label").toString(), QStringLiteral("hurusat_sat"));
    rack.moveSlot(0, -1); // refused at the top, stays put
    QCOMPARE(rack.slotList()[0].toMap().value("label").toString(), QStringLiteral("amp_stereo"));

    rack.removeSlot(0);
    QCOMPARE(rack.slotCount(), 1);
    QCOMPARE(rack.slotList()[0].toMap().value("label").toString(), QStringLiteral("hurusat_sat"));
}

void GuiTests::demoDoesNotWriteState()
{
    QFile::remove(qgetenv("HURURACK_RACK"));
    {
        RackModel rack;
        rack.demoSeed();
        QCOMPARE(rack.slotCount(), 3);
        QCOMPARE(rack.slotList()[0].toMap().value("label").toString(), QStringLiteral("hurusat_sat"));
        QCOMPARE(rack.slotList()[1].toMap().value("label").toString(), QStringLiteral("flexeq_eq"));
        QVERIFY(rack.chainOn());
    }
    QVERIFY2(!QFile::exists(qgetenv("HURURACK_RACK")),
             "demo mode must not write the rack state file");
}

void GuiTests::chainToggleDryRun()
{
    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = m_tmp->path() + "/bin";
    const QString ctlLog = m_tmp->path() + "/ctl.log";
    QVERIFY(!writeFakeCtl(bin, ctlLog, false).isEmpty());
    qputenv("PATH", (bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    RackModel rack;
    const QVariantMap hs = findAvail(rack.available(), QStringLiteral("hurusat_sat"));
    rack.addPlugin(hs.value("label").toString(), hs.value("plugin").toString());
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainOn(), 2000);
    QVERIFY(!rack.chainBusy());

    rack.toggleChain();
    QTRY_VERIFY_WITH_TIMEOUT(rack.chainOn() && !rack.chainBusy(), 3000);
    QVERIFY(rack.status().contains(QStringLiteral("hururack chain enabled")));

    // control edit while live marks dirty; apply reloads and clears it
    rack.setControl(0, 0, 1.0);
    QVERIFY(rack.dirty());
    rack.apply();
    QTRY_VERIFY_WITH_TIMEOUT(!rack.dirty() && !rack.chainBusy(), 3000);
    QVERIFY(rack.status().contains(QStringLiteral("rewrote chain")));

    // true bypass: routing toggle, chain stays installed, no restart path
    rack.toggleBypass();
    QTRY_VERIFY_WITH_TIMEOUT(rack.bypassed() && rack.chainOn() && !rack.chainBusy(), 3000);
    QVERIFY(rack.status().contains(QStringLiteral("bypassed: all streams")));
    rack.toggleBypass();
    QTRY_VERIFY_WITH_TIMEOUT(!rack.bypassed() && rack.chainOn() && !rack.chainBusy(), 3000);

    // device pickers: lists arrive via `hururack-ctl sources|sinks`, and
    // selecting an input goes through `hururack-ctl input <raw name>`
    QTRY_VERIFY_WITH_TIMEOUT(rack.inputLabels().size() >= 2 && rack.outputLabels().size() >= 1, 3000);
    QCOMPARE(rack.inputLabels().value(0), QStringLiteral("System audio (rack.sink)"));
    QCOMPARE(rack.input(), QStringLiteral("System audio (rack.sink)"));
    QCOMPARE(rack.inputIndex(), 0);
    QCOMPARE(rack.inputRaw(), QStringLiteral("system"));
    rack.setInputIndex(1);
    QCOMPARE(rack.input(), QStringLiteral("Built-in Microphone"));
    QCOMPARE(rack.inputIndex(), 1); // the ComboBox binds on this, not on the label
    QCOMPARE(rack.inputRaw(), QStringLiteral("alsa_input.pci.hw-mic"));
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy(), 3000);
    QVERIFY(rack.status().contains(QStringLiteral("input -> alsa_input.pci.hw-mic")));
    rack.setInputIndex(0); // back to system mode
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy(), 3000);
    QCOMPARE(rack.input(), QStringLiteral("System audio (rack.sink)"));
    QCOMPARE(rack.inputIndex(), 0);

    rack.toggleChain();
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainOn() && !rack.chainBusy(), 3000);
    QVERIFY(rack.status().contains(QStringLiteral("removed hururack config")));

    qputenv("PATH", oldPath);
}

void GuiTests::slotBypassLive()
{
    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = m_tmp->path() + "/bin-bypass";
    const QString logPath = m_tmp->path() + "/ctl.log";
    QVERIFY(!writeFakeCtl(bin, logPath, false).isEmpty());
    PathGuard pathGuard((bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    RackModel rack;
    const QVariantMap eq = findAvail(rack.available(), QStringLiteral("flexeq_eq"));
    if (eq.isEmpty()) QSKIP("flexeq_eq not in the scanned catalog");
    rack.addPlugin(eq.value("label").toString(), eq.value("plugin").toString());
    QCOMPARE(rack.slotList()[0].toMap().value("bypassIndex").toInt(), 0);
    rack.toggleChain();
    QTRY_VERIFY_WITH_TIMEOUT(rack.chainOn() && !rack.chainBusy(), 3000);

    // Live toggle: stored in rack.conf, sent through bypass-slot, no dirty.
    rack.setSlotBypass(0, true);
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy() && rack.status().contains(QStringLiteral("applied live")), 3000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QString calls = QString::fromLocal8Bit(log.readAll());
    log.close();
    QVERIFY2(calls.contains(QStringLiteral("bypass-slot 0 on")),
             qPrintable(QStringLiteral("ctl log missing bypass-slot 0 on (got: %1)").arg(calls)));
    QVERIFY(!rack.dirty());
    QVERIFY2(QRegularExpression(QStringLiteral("control = 0 1(?:\\r?\\n|$)")).match(QString::fromLocal8Bit(readStateFile())).hasMatch(),
             qPrintable(QStringLiteral("stored bypass not 1 (got: %1)").arg(QString::fromLocal8Bit(readStateFile()))));

    // Toggling back off goes through the same live path.
    rack.setSlotBypass(0, false);
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy(), 3000);
    QVERIFY(log.open(QIODevice::ReadOnly));
    calls = QString::fromLocal8Bit(log.readAll());
    log.close();
    QVERIFY2(calls.contains(QStringLiteral("bypass-slot 0 off")),
             qPrintable(QStringLiteral("ctl log missing bypass-slot 0 off (got: %1)").arg(calls)));
    QCOMPARE(rack.slotList()[0].toMap().value("bypassed").toBool(), false);

    // Failing live send: stored value still lands in rack.conf, dirty marks
    // the apply (restart) fallback and the status says so.
    const QString binFail = m_tmp->path() + "/bin-bypass-fail";
    QVERIFY(!writeFakeCtl(binFail, m_tmp->path() + "/ctl-fail.log", true).isEmpty());
    qputenv("PATH", (binFail + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());
    rack.setSlotBypass(0, true);
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy()
                                 && rack.dirty()
                                 && rack.status().contains(QStringLiteral("press apply (restart)")),
                             3000);
    QVERIFY2(QRegularExpression(QStringLiteral("control = 0 1(?:\\r?\\n|$)")).match(QString::fromLocal8Bit(readStateFile())).hasMatch(),
             qPrintable(QStringLiteral("stored bypass lost after failed live send (got: %1)")
                            .arg(QString::fromLocal8Bit(readStateFile()))));
}

void GuiTests::clockProfile()
{
    // The window reads the stored profile on load (rack.conf itself) and
    // the pickers drive hururack-ctl rate|buffer; the 3 s status poll
    // would correct a stale value, but the optimistic set must be exact.
    QFile f(qgetenv("HURURACK_RACK"));
    QVERIFY(QDir().mkpath(QFileInfo(f).absolutePath()));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("# hururack - ordered audio chain\n"
            "rate = 48000\n"
            "quantum = 256\n");
    f.close();

    RackModel rack;
    QCOMPARE(rack.clockRate(), 48000);
    QCOMPARE(rack.clockQuantum(), 256);

    // Rejected at the model: non-presets never reach the ctl.
    rack.setClockRate(12345);
    QCOMPARE(rack.clockRate(), 48000);
    rack.setClockQuantum(999);
    QCOMPARE(rack.clockQuantum(), 256);

    // Regression for the stale m_rack bug: a valid picker change must move
    // the HrRack the GUI saves from, or the next slider/add save rewrites
    // rack.conf with the old profile. The ctl subprocess also stores it;
    // here the state save is the observable. (chain off: no restart path,
    // and a fake ctl keeps the real session out of it.)
    const QByteArray oldPath = qgetenv("PATH");
    const QString bin = m_tmp->path() + "/bin2";
    QVERIFY(QDir().mkpath(bin));
    QFile s(bin + "/hururack-ctl");
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write("#!/bin/sh\n"
            "echo \"$*\" >> \"" + (m_tmp->path() + "/ctl.log").toUtf8() + "\"\n"
            "case \"$1\" in\n"
            "  rate|buffer)\n"
            "    echo \"$1=$2\"\n"
            // The real ctl persists the picked half to rack.conf itself.
            "    if [ \"$1\" = rate ]; then key=rate; else key=quantum; fi\n"
            "    if [ -n \"$HURURACK_RACK\" ] && [ -f \"$HURURACK_RACK\" ]; then\n"
            "      awk -v k=\"$key\" -v v=\"$2\" 'BEGIN{done=0} $0 ~ \"^\" k \" = \" {print k \" = \" v; done=1; next} {print} END{if(!done) print k \" = \" v}' \"$HURURACK_RACK\" > \"$HURURACK_RACK.tmp.$$\" && mv \"$HURURACK_RACK.tmp.$$\" \"$HURURACK_RACK\"\n"
            "    fi ;;\n"
            "  status) echo \"chain_on=0\"; echo \"bypassed=0\"; echo \"input=system\"; echo \"rate=48000\"; echo \"quantum=256\"; echo \"clock_live=0\" ;;\n"
            "  sources|sinks) : ;;\n"
            "esac\n");
    s.close();
    s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    qputenv("PATH", (bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());

    rack.setClockRate(96000);
    QCOMPARE(rack.clockRate(), 96000);
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy(), 3000);
    QVERIFY(rack.status().contains(QStringLiteral("rate=96000")));

    rack.setClockQuantum(512);
    QCOMPARE(rack.clockQuantum(), 512);
    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy(), 3000);

    // A save from a slot edit must carry the new profile, not the load-time one.
    const QVariantMap hs = findAvail(rack.available(), QStringLiteral("hurusat_sat"));
    QVERIFY(!hs.isEmpty());
    rack.addPlugin(hs.value("label").toString(), hs.value("plugin").toString());
    QFile state(qgetenv("HURURACK_RACK"));
    QVERIFY(state.open(QIODevice::ReadOnly));
    const QByteArray text = state.readAll();
    state.close();
    QVERIFY2(text.contains("rate = 96000"),
             qPrintable(QStringLiteral("rack.conf lost the picked rate (got: %1)").arg(QString::fromLocal8Bit(text))));
    QVERIFY2(text.contains("quantum = 512"),
             qPrintable(QStringLiteral("rack.conf lost the picked buffer")));

    QFile log(m_tmp->path() + "/ctl.log");
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QString calls = QString::fromLocal8Bit(log.readAll());
    log.close();
    QVERIFY(calls.contains(QStringLiteral("rate 96000")));
    QVERIFY(calls.contains(QStringLiteral("buffer 512")));

    qputenv("PATH", oldPath);
}

// A hung status probe is killed by the timeout; the kill must not flip the
// chain off (finished()/CrashExit keeps the last known state) and the stuck
// process must be released so later ctl calls still work.
void GuiTests::statusTimeoutKeepsChainState()
{
    const QString bin = m_tmp->path() + "/bin-status-timeout";
    QVERIFY(QDir().mkpath(bin));
    const QString ctl = bin + "/hururack-ctl";
    const QString countPath = m_tmp->path() + "/status.count";
    QFile s(ctl);
    QVERIFY(s.open(QIODevice::WriteOnly));
    const QByteArray cnt = countPath.toUtf8();
    s.write("#!/bin/sh\n"
            "case \"$1\" in\n"
            "  status)\n"
            "    n=0; [ -f \"" + cnt + "\" ] && n=$(cat \"" + cnt + "\")\n"
            "    n=$((n + 1)); echo \"$n\" > \"" + cnt + "\"\n"
            "    if [ \"$n\" = 1 ]; then\n"
            "      echo chain_on=1; echo bypassed=0; echo input=system; echo target=dryrun.sink\n"
            "    else\n"
            "      exec sleep 30\n"
            "    fi ;;\n"
            "  sources|sinks) : ;;\n"
            "  *) echo ok ;;\n"
            "esac\n");
    s.close();
    s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    const QByteArray oldPath = qgetenv("PATH");
    PathGuard pathGuard((bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());
    EnvGuard timeoutGuard("HURURACK_GUI_TIMEOUT_MS", "200");
    auto statusCount = [&countPath] {
        QFile f(countPath);
        if (!f.open(QIODevice::ReadOnly)) return 0;
        return f.readAll().trimmed().toInt();
    };

    RackModel rack;
    QTRY_VERIFY_WITH_TIMEOUT(rack.chainOn() && !rack.chainBusy(), 3000);

    // A quick ctl action schedules refreshChain() 1.2 s later; that status
    // probe hangs and is killed by the timeout.
    rack.toggleBypass();
    QTRY_VERIFY_WITH_TIMEOUT(rack.bypassed() && !rack.chainBusy(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(statusCount() >= 2, 5000);
    QTest::qWait(600); // > 200 ms timeout: the hung probe has been killed
    QVERIFY2(rack.chainOn(), "a killed/timed-out status probe must not mark the chain off");
    QVERIFY2(rack.bypassed(), "a killed/timed-out status probe must keep the last routing state");
    QVERIFY(!rack.chainBusy());

    // The stuck process was released: the next ctl action still works.
    rack.toggleBypass();
    QTRY_VERIFY_WITH_TIMEOUT(!rack.bypassed() && !rack.chainBusy(), 3000);
}

// A hung runCtl action (reload) is killed by the timeout: busy clears, the
// status says "timed out" (not "not available"), the chain state is kept and
// a queued apply is dropped instead of leaking into the next action.
void GuiTests::ctlTimeoutReportsAndClearsBusy()
{
    const QString bin = m_tmp->path() + "/bin-ctl-timeout";
    QVERIFY(QDir().mkpath(bin));
    const QString ctl = bin + "/hururack-ctl";
    const QString logPath = m_tmp->path() + "/ctl.log";
    QFile s(ctl);
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write("#!/bin/sh\n"
            "echo \"$*\" >> \"" + logPath.toUtf8() + "\"\n"
            "case \"$1\" in\n"
            "  status) echo chain_on=1; echo bypassed=0; echo input=system; echo target=dryrun.sink ;;\n"
            "  reload) exec sleep 30 ;;\n"
            "  sources|sinks) : ;;\n"
            "  *) echo ok ;;\n"
            "esac\n");
    s.close();
    s.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    const QByteArray oldPath = qgetenv("PATH");
    PathGuard pathGuard((bin + ":" + QString::fromLocal8Bit(oldPath)).toUtf8());
    EnvGuard timeoutGuard("HURURACK_GUI_TIMEOUT_MS", "200");
    auto reloadCount = [&logPath] {
        QFile f(logPath);
        if (!f.open(QIODevice::ReadOnly)) return 0;
        int n = 0;
        for (const QByteArray &line : f.readAll().split('\n'))
            if (line.trimmed() == "reload") ++n;
        return n;
    };

    RackModel rack;
    QTRY_VERIFY_WITH_TIMEOUT(rack.chainOn() && !rack.chainBusy(), 3000);

    rack.apply();
    QTRY_VERIFY_WITH_TIMEOUT(rack.chainBusy(), 3000);
    rack.apply(); // while busy: queued for when the running action finishes
    QVERIFY(rack.status().contains(QStringLiteral("queued")));

    QTRY_VERIFY_WITH_TIMEOUT(!rack.chainBusy(), 3000);
    QVERIFY2(rack.status().contains(QStringLiteral("timed out")),
             qPrintable(QStringLiteral("timeout should be reported (got: %1)").arg(rack.status())));
    QVERIFY2(!rack.status().contains(QStringLiteral("not available")),
             "a timeout must not claim hururack-ctl is missing");
    QVERIFY(rack.chainOn());
    QCOMPARE(reloadCount(), 1);

    // The queued apply must be dropped: a later successful action must not
    // trigger a surprise reload.
    rack.toggleBypass();
    QTRY_VERIFY_WITH_TIMEOUT(rack.bypassed() && !rack.chainBusy(), 3000);
    QTest::qWait(300);
    QCOMPARE(reloadCount(), 1);
}

QTEST_MAIN(GuiTests)
#include "gui_tests.moc"
