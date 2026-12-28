// QML wiring: load the real Main.qml offscreen with a demo rack and check the
// controls exist and drive the model (remove button drops a slot).
#include <QtTest>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>

#include "rackmodel.h"
#include "theme.h"

static QQuickItem *findByName(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem *c : root->childItems()) {
        if (QQuickItem *f = findByName(c, name)) return f;
    }
    return nullptr;
}

class QmlWiringTests : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void rackControlsPresent();
    void removeButtonDropsSlot();
    void clockPickersPresent();
};

void QmlWiringTests::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

static QQuickWindow *loadWindow(RackModel &rack, Theme &theme, QQmlApplicationEngine &engine)
{
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("rack"), &rack);
    engine.load(QUrl::fromLocalFile(QStringLiteral(HURURACK_SOURCE_DIR "/src/gui/Main.qml")));
    if (engine.rootObjects().isEmpty()) return nullptr;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    if (!window) return nullptr;
    window->resize(940, 700);
    window->show();
    QTest::qWait(400);
    return window;
}

void QmlWiringTests::rackControlsPresent()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qputenv("HURURACK_RACK", (tmp.path() + "/config/hururack/rack.conf").toUtf8());

    RackModel rack;
    rack.demoSeed();
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadWindow(rack, theme, engine);
    QVERIFY2(window, "Main.qml failed to load");

    QQuickItem *root = window->contentItem();
    for (const char *name : {"addPicker", "addButton", "slotList", "chainButton", "bypassButton", "inputPicker", "outputPicker", "devicesRefresh", "applyButton"})
        QVERIFY2(findByName(root, QString::fromLatin1(name)), name);
    // demo has 3 slots; slot 1 (flexeq) has a Bypass control slider
    QVERIFY2(findByName(root, QStringLiteral("ctrl_1_0")), "flexeq control slider not found");
    // The device pickers track the model through the Binding object (a plain
    // currentIndex binding would be dead after the first activation), and the
    // demo seed fills them without touching the host session.
    QQuickItem *inPicker = findByName(root, QStringLiteral("inputPicker"));
    QQuickItem *outPicker = findByName(root, QStringLiteral("outputPicker"));
    QVERIFY2(inPicker && outPicker, "device pickers not found");
    QCOMPARE(inPicker->property("count").toInt(), rack.inputLabels().size());
    QCOMPARE(outPicker->property("count").toInt(), rack.outputLabels().size());
    QCOMPARE(inPicker->property("currentIndex").toInt(), rack.inputIndex());
    QCOMPARE(outPicker->property("currentIndex").toInt(), rack.outputIndex());
    QVERIFY2(outPicker->property("count").toInt() > 0, "demo output picker is empty");
    // Falsify the binding claim above: ComboBox writes currentIndex itself on
    // activation, which kills a plain `currentIndex:` binding for good. A
    // Binding object survives it, so the next devicesChanged re-syncs the
    // picker to the model instead of leaving it stuck on the stale item.
    // The write goes through JS on purpose: that is what the ComboBox does on
    // activation, and a JS assignment is what kills a `currentIndex:` binding.
    // (A C++ setProperty does not reproduce it — the test would pass either
    // way, which is exactly the trap.)
    QQmlExpression assign(engine.rootContext(), inPicker, QStringLiteral("currentIndex = 2"));
    assign.evaluate();
    QCOMPARE(inPicker->property("currentIndex").toInt(), 2);
    rack.refreshDevices();  // demo mode: re-seeds the lists, emits devicesChanged
    QCOMPARE(inPicker->property("currentIndex").toInt(), rack.inputIndex());
    QVERIFY2(findByName(root, QStringLiteral("remove_1")), "remove button for slot 1 not found");
    // Every slot has an edit button, including generic LADSPA plugins with
    // no dedicated window (amp_stereo in slot 2).
    for (int i = 0; i < rack.slotCount(); ++i)
        QVERIFY2(findByName(root, QStringLiteral("edit_%1").arg(i)),
                 qPrintable(QStringLiteral("edit button for slot %1 not found").arg(i)));
}

void QmlWiringTests::removeButtonDropsSlot()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qputenv("HURURACK_RACK", (tmp.path() + "/config/hururack/rack.conf").toUtf8());

    RackModel rack;
    rack.demoSeed();
    QCOMPARE(rack.slotCount(), 3);
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadWindow(rack, theme, engine);
    QVERIFY2(window, "Main.qml failed to load");

    QQuickItem *rm = findByName(window->contentItem(), QStringLiteral("remove_1"));
    QVERIFY(rm);
    const QPointF center = rm->mapToScene(QPointF(rm->width() / 2, rm->height() / 2));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
    QTest::qWait(150);
    QCOMPARE(rack.slotCount(), 2);
    QCOMPARE(rack.slotList()[1].toMap().value("label").toString(), QStringLiteral("amp_stereo"));
}

void QmlWiringTests::clockPickersPresent()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qputenv("HURURACK_RACK", (tmp.path() + "/config/hururack/rack.conf").toUtf8());

    RackModel rack;
    rack.demoSeed(); // clock 48000/256, locked
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadWindow(rack, theme, engine);
    QVERIFY2(window, "Main.qml failed to load");
    QQuickItem *root = window->contentItem();

    QQuickItem *rate = findByName(root, QStringLiteral("ratePicker"));
    QQuickItem *buffer = findByName(root, QStringLiteral("bufferPicker"));
    QVERIFY2(rate && buffer, "rate/buffer pickers not found");
    QCOMPARE(rate->property("count").toInt(), 6);
    QCOMPARE(buffer->property("count").toInt(), 6);
    // The pickers bind through Binding objects (a plain binding dies on the
    // widget's own activation write): demo's 48000/256 must be the selection.
    QCOMPARE(rate->property("currentIndex").toInt(), 2);
    QCOMPARE(buffer->property("currentIndex").toInt(), 2);
    QCOMPARE(rate->property("currentText").toString(), QStringLiteral("48000 Hz"));
    QCOMPARE(buffer->property("currentText").toString(), QStringLiteral("256 frames"));
}

QTEST_MAIN(QmlWiringTests)
#include "qml_wiring_tests.moc"
