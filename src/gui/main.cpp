// hururack-gui — the rack window: ordered LADSPA slots behind one virtual sink.
//
//   hururack-gui                 the window (raises the running one)
//   hururack-gui --shot FILE     render the window offscreen to FILE and exit
//   hururack-gui --demo          (with --shot) seed 3 slots + a fake live chain
//   hururack-gui --status        one line of state
#include <QCoreApplication>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>

#include <unistd.h>

#include "rackmodel.h"
#include "theme.h"

namespace {

bool syncChainOn()
{
    QProcess p;
    p.start(QStringLiteral("hururack-ctl"),
            QStringList{QStringLiteral("status"), QStringLiteral("--porcelain")});
    if (!p.waitForFinished(3000))
        return false;
    const QString out = QString::fromLocal8Bit(p.readAllStandardOutput());
    for (const QString &line : out.split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("chain_on=1")))
            return true;
    }
    return false;
}

struct Options {
    QString shotPath;
    bool demo = false;
    bool status = false;
    bool help = false;
    bool version = false;
    bool unknown = false;
    bool shotMissingValue = false;
};

Options parseOptions(int argc, char *argv[])
{
    Options o;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QLatin1String("--shot")) {
            if (i + 1 < argc) o.shotPath = QString::fromLocal8Bit(argv[++i]);
            else o.shotMissingValue = true;
        }
        else if (a == QLatin1String("--demo")) o.demo = true;
        else if (a == QLatin1String("--status")) o.status = true;
        else if (a == QLatin1String("--help") || a == QLatin1String("-h")) o.help = true;
        else if (a == QLatin1String("--version")) o.version = true;
        else o.unknown = true;
    }
    return o;
}

void printUsage()
{
    QTextStream out(stdout);
    out << "Usage: hururack-gui [options]\n\n"
           "  (no options)               the window\n"
           "  --status                   one line: slots, chain state\n"
           "  --shot FILE                render the window offscreen to FILE and exit\n"
           "  --demo                     (with --shot) seed slots + a fake live chain\n"
           "  --help, --version\n";
    out.flush();
}

QString instanceSocketPath()
{
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty()) return {};
    return runtime + QStringLiteral("/hururack-gui-%1.sock").arg(QString::number(::getuid()));
}

bool raiseRunningInstance(const QString &path)
{
    QLocalSocket socket;
    socket.connectToServer(path);
    if (!socket.waitForConnected(300)) return false;
    socket.write("raise\n");
    socket.flush();
    socket.waitForBytesWritten(300);
    socket.disconnectFromServer();
    return true;
}

}  // namespace

int main(int argc, char *argv[])
{
    const Options options = parseOptions(argc, argv);
    if (options.help || options.unknown || options.shotMissingValue) {
        QCoreApplication app(argc, argv);
        if (options.shotMissingValue) QTextStream(stderr) << "hururack-gui: --shot needs a FILE\n";
        else if (options.unknown) QTextStream(stderr) << "hururack-gui: unknown argument\n";
        QTextStream(stderr).flush();
        printUsage();
        return (options.unknown || options.shotMissingValue) ? 2 : 0;
    }
    if (options.version) {
        QCoreApplication app(argc, argv);
        QTextStream(stdout) << "hururack-gui " << HURURACK_GUI_VERSION << '\n';
        return 0;
    }
    if (options.status) {
        QCoreApplication app(argc, argv);
        RackModel rack(nullptr, true); // slots only: no device fetch / ctl process
        QTextStream out(stdout);
        out << rack.slotCount() << " slots";
        for (const QVariant &v : rack.slotList()) {
            const QVariantMap m = v.toMap();
            out << " · " << m.value("label").toString();
        }
        out << " · chain " << (syncChainOn() ? "on" : "off") << '\n';
        out.flush();
        return 0;
    }

    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("hururack-gui"));
    QGuiApplication::setApplicationVersion(QStringLiteral(HURURACK_GUI_VERSION));
    app.setDesktopFileName(QStringLiteral("hururack-gui"));

    const QString socketPath = instanceSocketPath();
    QLocalServer server;
    if (options.shotPath.isEmpty() && !socketPath.isEmpty()) {
        if (server.listen(socketPath)) {
            QObject::connect(&server, &QLocalServer::newConnection, &app, [&server, &app]() {
                while (QLocalSocket *socket = server.nextPendingConnection()) {
                    QObject::connect(socket, &QLocalSocket::disconnected, socket, &QLocalSocket::deleteLater);
                    QObject::connect(socket, &QLocalSocket::readyRead, socket, [&app, socket]() {
                        socket->readAll();
                        socket->disconnectFromServer();
                        for (QObject *root : app.topLevelWindows()) {
                            if (auto *w = qobject_cast<QQuickWindow *>(root)) {
                                w->show(); w->raise(); w->requestActivate();
                            }
                        }
                    });
                }
            });
        } else if (raiseRunningInstance(socketPath)) {
            return 0;
        } else {
            QLocalServer::removeServer(socketPath);
            server.listen(socketPath);
        }
    }

    Theme theme;
    // Demo passes deferDevices so the constructor never asks the host session
    // for devices or starts a ctl status process; demoSeed() fills placeholders.
    RackModel rack(nullptr, options.demo);
    if (options.demo) rack.demoSeed();

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app,
                     [](const QList<QQmlError> &warnings) {
                         for (const QQmlError &w : warnings)
                             QTextStream(stderr) << "qml: " << w.toString() << '\n';
                     });
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("rack"), &rack);
    engine.loadFromModule("HuruRack", "Main");
    if (engine.rootObjects().isEmpty()) {
        QTextStream(stderr) << "error: the window failed to load (see the QML errors above)\n";
        return 1;
    }

    if (!options.shotPath.isEmpty()) {
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        window->setVisible(true);
        QTimer::singleShot(1400, &app, [window, shot = options.shotPath]() {
            const bool saved = window->grabWindow().save(shot);
            QTextStream(stderr) << (saved ? "saved " : "could not save ") << shot << '\n';
            QGuiApplication::quit();
        });
    }
    return app.exec();
}
