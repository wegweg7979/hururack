// QML wiring: load the real Main.qml offscreen with a demo rack and check the
// controls exist and drive the model (remove button drops a slot).
#include <QtTest>
#include <QQmlApplicationEngine>
#include <QQmlContext>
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
    for (const char *name : {"addPicker", "addButton", "slotList", "chainButton", "applyButton"})
        QVERIFY2(findByName(root, QString::fromLatin1(name)), name);
    // demo has 3 slots; slot 1 (flexeq) has a Bypass control slider
    QVERIFY2(findByName(root, QStringLiteral("ctrl_1_0")), "flexeq control slider not found");
    QVERIFY2(findByName(root, QStringLiteral("remove_1")), "remove button for slot 1 not found");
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

QTEST_MAIN(QmlWiringTests)
#include "qml_wiring_tests.moc"
