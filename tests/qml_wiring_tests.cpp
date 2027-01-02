// QML wiring: load the real Main.qml offscreen with a demo rack and check the
// controls exist and drive the model (remove button drops a slot).
#include <QtTest>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QColor>
#include <QQuickItem>
#include <QQuickWindow>
#include <cmath>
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
    void pickerOptionsReadable();
    void slotBypassButtonToggles();
    void transportControlsWired();
    void responsiveTiersAndHelp();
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
    qputenv("HURURACK_CLOCK", (tmp.path() + "/hururack-clock.shared").toUtf8());

    RackModel rack;
    rack.demoSeed();
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadWindow(rack, theme, engine);
    QVERIFY2(window, "Main.qml failed to load");

    QQuickItem *root = window->contentItem();
    for (const char *name : {"addPicker", "addButton", "slotList", "chainButton", "bypassButton", "inputPicker", "outputPicker", "devicesRefresh", "applyButton", "playButton", "tempoDown", "tempoUp", "tempoText", "swingDown", "swingUp", "swingText", "helpOverlay"})
        QVERIFY2(findByName(root, QString::fromLatin1(name)), name);
    // Bypass is a highlighted button on each slot card (bypass_0/1/2),
    // never a 0..1 slider: the demo's own slots (hurusat, flexeq) have no
    // generic controls left, so no ctrl_* slider exists for them. The
    // generic amp_stereo in slot 2 keeps its real Gain slider.
    for (int i = 0; i < rack.slotCount(); ++i)
        QVERIFY2(findByName(root, QStringLiteral("bypass_%1").arg(i)),
                 qPrintable(QStringLiteral("bypass button for slot %1 not found").arg(i)));
    // amp_stereo has no Bypass port: its bypass_2 rectangle exists but is hidden.
    QQuickItem *ampBypass = findByName(root, QStringLiteral("bypass_2"));
    QVERIFY2(ampBypass, "bypass button for slot 2 not found");
    QVERIFY2(!ampBypass->property("visible").toBool(), "amp_stereo has no Bypass port");
    // Demo's live-bypass cache stays unknown: -1 / bypassLive false.
    QCOMPARE(rack.slotList()[0].toMap().value("liveBypassed").toInt(), -1);
    QCOMPARE(rack.slotList()[0].toMap().value("bypassLive").toBool(), false);
    QVERIFY2(findByName(root, QStringLiteral("ctrl_2_0")), "amp_stereo Gain slider not found");
    QVERIFY2(!findByName(root, QStringLiteral("ctrl_0_0")), "hurusat Bypass must not be a slider");
    QVERIFY2(!findByName(root, QStringLiteral("ctrl_1_0")), "flexeq Bypass must not be a slider");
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

void QmlWiringTests::pickerOptionsReadable()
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

    // WCAG relative luminance and contrast ratio (what "readable" means).
    auto relLum = [](const QColor &c) {
        auto channel = [](double v) {
            v = qBound(0.0, v, 1.0);
            return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(c.redF()) + 0.7152 * channel(c.greenF())
               + 0.0722 * channel(c.blueF());
    };
    auto contrast = [&relLum](const QColor &a, const QColor &b) {
        double la = relLum(a), lb = relLum(b);
        if (la < lb) std::swap(la, lb);
        return (la + 0.05) / (lb + 0.05);
    };
    const QColor bg(theme.darkBackground());
    QVERIFY(bg.isValid());

    auto findOption = [&](QObject *popup, const QString &optName) -> QQuickItem * {
        QQuickItem *opt = findByName(root, optName);
        if (!opt) {
            auto *popupItem = popup->property("contentItem").value<QQuickItem *>();
            if (popupItem) opt = findByName(popupItem, optName);
        }
        return opt;
    };
    for (const char *name : {"addPicker", "inputPicker", "outputPicker", "ratePicker", "bufferPicker"}) {
        QQuickItem *picker = findByName(root, QString::fromLatin1(name));
        QVERIFY2(picker, name);
        const int count = picker->property("count").toInt();
        QVERIFY2(count > 0, name);
        QObject *popup = picker->property("popup").value<QObject *>();
        QVERIFY2(popup, name);
        QVERIFY(QMetaObject::invokeMethod(popup, "open"));
        QTest::qWait(180);
        // Check the highlighted first row and a normal (unhighlighted) row
        // where the model has one: both must read against their own row
        // background (accent for the highlighted row, the popup otherwise).
        for (int i = 0; i < (count > 1 ? 2 : 1); ++i) {
            const QString optName = QStringLiteral("%1Option%2")
                                        .arg(QString::fromLatin1(name)).arg(i);
            QQuickItem *opt = findOption(popup, optName);
            QVERIFY2(opt, qPrintable(QStringLiteral("%1 not found").arg(optName)));
            QQuickItem *textItem = opt->property("contentItem").value<QQuickItem *>();
            QVERIFY2(textItem, qPrintable(optName + QStringLiteral(" has no text item")));
            const QColor textColor(textItem->property("color").toString());
            QVERIFY2(textColor.isValid(), qPrintable(optName + QStringLiteral(" text color invalid")));
            QColor rowBg;
            auto *bgItem = opt->property("background").value<QQuickItem *>();
            if (bgItem) rowBg = QColor(bgItem->property("color").toString());
            if (!rowBg.isValid() || rowBg.alpha() == 0) rowBg = bg; // transparent row = popup bg
            const double ratio = contrast(textColor, rowBg);
            QVERIFY2(ratio >= 4.5,
                     qPrintable(QStringLiteral("%1 text %2 on %3 has contrast %4 < 4.5")
                                    .arg(optName, textColor.name(), rowBg.name())
                                    .arg(ratio)));
        }
        QVERIFY(QMetaObject::invokeMethod(popup, "close"));
        QTest::qWait(120);
    }

    // The custom delegate must still activate the selection on click.
    QQuickItem *add = findByName(root, "addPicker");
    QVERIFY(add && add->property("count").toInt() >= 2);
    QObject *addPopup = add->property("popup").value<QObject *>();
    QVERIFY(QMetaObject::invokeMethod(addPopup, "open"));
    QTest::qWait(180);
    QQuickItem *second = findOption(addPopup, "addPickerOption1");
    QVERIFY2(second, "add picker option 1 not found");
    const QPointF center = second->mapToScene(QPointF(second->width() / 2, second->height() / 2));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
    QTest::qWait(200);
    QCOMPARE(add->property("currentIndex").toInt(), 1);
}

void QmlWiringTests::transportControlsWired()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qputenv("HURURACK_RACK", (tmp.path() + "/config/hururack/rack.conf").toUtf8());
    qputenv("HURURACK_CLOCK", (tmp.path() + "/hururack-clock.shared").toUtf8());

    RackModel rack;
    rack.demoSeed(); // 124 BPM, playing
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadWindow(rack, theme, engine);
    QVERIFY2(window, "Main.qml failed to load");
    QQuickItem *root = window->contentItem();

    auto click = [&](const QString &name) {
        QQuickItem *it = findByName(root, name);
        QVERIFY2(it, qPrintable(name));
        const QPointF c = it->mapToScene(QPointF(it->width() / 2, it->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, c.toPoint());
        QTest::qWait(80);
    };

    QCOMPARE(rack.tempo(), 124.0);
    QCOMPARE(rack.swing(), 0.0);
    QVERIFY(rack.playing());
    click(QStringLiteral("tempoUp"));
    QCOMPARE(rack.tempo(), 125.0);
    QCOMPARE(findByName(root, QStringLiteral("tempoText"))->property("text").toString(),
             QStringLiteral("125 BPM"));
    click(QStringLiteral("tempoDown"));
    QCOMPARE(rack.tempo(), 124.0);
    click(QStringLiteral("swingUp"));
    QCOMPARE(rack.swing(), 0.05);
    QCOMPARE(findByName(root, QStringLiteral("swingText"))->property("text").toString(),
             QStringLiteral("swing 5%"));
    click(QStringLiteral("swingDown"));
    QCOMPARE(rack.swing(), 0.0);
    click(QStringLiteral("playButton"));
    QVERIFY(!rack.playing());
    click(QStringLiteral("playButton"));
    QVERIFY(rack.playing());
}

void QmlWiringTests::responsiveTiersAndHelp()
{
    QTemporaryDir tmp;
    qputenv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    qputenv("XDG_RUNTIME_DIR", tmp.path().toUtf8());
    qputenv("HURURACK_RACK", (tmp.path() + "/config/hururack/rack.conf").toUtf8());
    qputenv("HURURACK_CLOCK", (tmp.path() + "/hururack-clock.shared").toUtf8());

    RackModel rack;
    rack.demoSeed();
    Theme theme(QStringLiteral("/nonexistent"));
    QQmlApplicationEngine engine;
    QQuickWindow *window = loadWindow(rack, theme, engine);
    QVERIFY2(window, "Main.qml failed to load");
    QQuickItem *root = window->contentItem();

    QQuickItem *addBar = findByName(root, QStringLiteral("addBar"));
    QQuickItem *slotList = findByName(root, QStringLiteral("slotList"));
    QQuickItem *swing = findByName(root, QStringLiteral("swingText"));
    QQuickItem *help = findByName(root, QStringLiteral("helpOverlay"));
    QVERIFY(addBar && slotList && swing && help);
    QVERIFY(!help->property("visible").toBool());

    // Geometry, not just visibility: a Text's implicit width is part of its
    // RowLayout's minimum, so the footer used to hold 1006 px whatever the
    // window did and clipped controls (the buffer picker was cut off at the
    // 900x480 default minimum). Every tier must stay inside the window.
    auto footerFits = [&]() {
        QQuickItem *footer = findByName(root, QStringLiteral("footer"));
        if (!footer) return false;
        QQuickItem *col = footer->childItems().value(0);
        if (!col) return false;
        for (QQuickItem *row : col->childItems()) {
            if (!row->isVisible()) continue;
            if (row->width() > window->width() - 24.0 + 1.0) return false;
        }
        return true;
    };

    window->resize(1060, 700);
    QTest::qWait(120);
    QCOMPARE(window->property("tier").toString(), QStringLiteral("full"));
    QVERIFY(addBar->property("visible").toBool());
    QVERIFY(slotList->property("visible").toBool());
    QVERIFY(swing->property("visible").toBool());
    QVERIFY2(footerFits(), "footer overflows at 1060x700 (full)");

    // Slim top bar: short wide tile hides the add bar/slots and device row.
    window->resize(700, 200);
    QTest::qWait(120);
    QCOMPARE(window->property("tier").toString(), QStringLiteral("bar"));
    QVERIFY(!addBar->property("visible").toBool());
    QVERIFY(!slotList->property("visible").toBool());
    QVERIFY(!swing->property("visible").toBool());
    QVERIFY2(footerFits(), "footer overflows at 700x200 (bar)");

    // The default minimum size: the largest tile that still shows every footer
    // control (rate/buffer pickers included) has to fit.
    window->resize(900, 480);
    QTest::qWait(120);
    QCOMPARE(window->property("tier").toString(), QStringLiteral("full"));
    QVERIFY2(footerFits(), "footer overflows at 900x480 (full, the minimum size)");

    // Narrow tile: keeps slots/add bar, drops pitch-critical extras.
    window->resize(520, 600);
    QTest::qWait(120);
    QCOMPARE(window->property("tier").toString(), QStringLiteral("micro"));
    QVERIFY(addBar->property("visible").toBool());
    QVERIFY(slotList->property("visible").toBool());
    QVERIFY(!swing->property("visible").toBool());
    QVERIFY2(footerFits(), "footer overflows at 520x600 (micro)");

    // The window's own minimum width, with the footer at its tightest.
    window->resize(480, 600);
    QTest::qWait(120);
    QCOMPARE(window->property("tier").toString(), QStringLiteral("micro"));
    QVERIFY2(footerFits(), "footer overflows at 480x600 (micro, minimum width)");
    window->resize(520, 600);
    QTest::qWait(120);

    // Shortcut overlay toggles from the ? shortcut (and Escape closes it).
    QTest::keyClick(window, Qt::Key_Question);
    QTest::qWait(80);
    QVERIFY2(help->property("visible").toBool(), "? did not show the shortcuts overlay");
    QTest::keyClick(window, Qt::Key_Escape);
    QTest::qWait(80);
    QVERIFY(!help->property("visible").toBool());
}

void QmlWiringTests::slotBypassButtonToggles()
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

    // flexeq (slot 1) starts unbypassed; clicking its card button writes
    // control 0 = 1 ('bypass: on'), clicking again writes 0.
    QCOMPARE(rack.slotList()[1].toMap().value("label").toString(), QStringLiteral("flexeq_eq"));
    QCOMPARE(rack.slotList()[1].toMap().value("bypassed").toBool(), false);
    QQuickItem *btn = findByName(window->contentItem(), QStringLiteral("bypass_1"));
    QVERIFY(btn);
    QVERIFY(btn->property("visible").toBool());
    const QPointF center = btn->mapToScene(QPointF(btn->width() / 2, btn->height() / 2));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
    QTest::qWait(150);
    QCOMPARE(rack.slotList()[1].toMap().value("bypassed").toBool(), true);
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
    QTest::qWait(150);
    QCOMPARE(rack.slotList()[1].toMap().value("bypassed").toBool(), false);
}

QTEST_MAIN(QmlWiringTests)
#include "qml_wiring_tests.moc"
