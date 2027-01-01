// gameshelf — a bookshelf of recompiled Switch 2 games; take one off the shelf and play it.

#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDir>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QtQml/qqml.h>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QUrl>

#include "backend.h"
#include "bluetooth.h"
#include "controls.h"
#include "sounds.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    QGuiApplication app(argc, argv);
    app.setApplicationName("gameshelf");
#ifndef GS_VERSION
#define GS_VERSION "0.1.0"   // (a build without gameshelf.pro)
#endif
    app.setApplicationVersion(GS_VERSION);

    // Matches the window to gameshelf.desktop, so the compositor (Wayland
    // app_id) and the launcher pick up the installed icon.
    app.setDesktopFileName("gameshelf");
    app.setWindowIcon(QIcon::fromTheme("gameshelf"));

    QQuickStyle::setStyle("Material");

    // Noto Sans travels with Game Shelf (2026-12-03, a14): Ubuntu and Debian don't have it and fell back to DejaVu. Four
    // weights, the ones this design uses (fonts/SOURCE.txt, OFL 1.1); other alphabets still come from the system's fonts
    for (const char *w : {"Regular", "Medium", "Bold", "Black"})
        if (QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/NotoSans-%1.ttf").arg(QLatin1String(w))) < 0)
            qWarning("Game Shelf: the bundled font NotoSans-%s could not be loaded", w);
    // the looks' own (2026-12-31): Layers, Dial, Clean
    for (const char *f : {"BarlowCondensed-Medium", "BarlowCondensed-SemiBold", "BarlowCondensed-Bold", "BarlowCondensed-ExtraBold",
                          "Lexend-Light", "Lexend-Medium", "Lexend-SemiBold", "Geist-Regular", "Geist-Medium"})
        if (QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(QLatin1String(f))) < 0)
            qWarning("Game Shelf: the bundled font %s could not be loaded", f);

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption dataOption("data", "Directory with games.json and the art (default ~/.local/share/gameshelf).",
                                  "dir");
    QCommandLineOption windowedOption("windowed", "Start in a window instead of full screen.");
    QCommandLineOption playOption("play", "Play this game (its games.json id) at once: a game's app launcher entry.", "id");
    parser.addOption(dataOption);
    parser.addOption(windowedOption);
    parser.addOption(playOption);
    parser.process(app);

    // ~/.local/share/gameshelf (an install from before), or <root>/Shelf in a one-folder install (b45). b47: on a PC with nothing
    // from before the folder is NOT made here any more: the first run asks where it goes (Backend::beginFolderChoice), and the
    // same when the folder the config names is gone. Only when the place is not the person's to choose (a separate install,
    // SWR_ROOT in the environment) is it made at once, as before
    const bool chosenElsewhere = !separateInstall().isEmpty() || !qEnvironmentVariableIsEmpty("SWR_ROOT");
    const QString missingRoot = parser.isSet(dataOption) ? QString() : ShelfRoot::missing();
    const bool askFolder = !parser.isSet(dataOption) && !chosenElsewhere && (ShelfRoot::fresh() || !missingRoot.isEmpty());
    QString askRoot;
    if (askFolder)
        askRoot = missingRoot.isEmpty() ? ShelfRoot::find().root : missingRoot;
    const QString data = parser.isSet(dataOption) ? QDir(parser.value(dataOption)).absolutePath()
                       : askFolder ? askRoot + "/Shelf"
                       : ShelfRoot::findOrMake().shelf;
    if (!parser.isSet(dataOption) && !askFolder) {
        const ShelfRoot r = ShelfRoot::find();
        if (r.layout == 2 && QFileInfo(r.root + "/System").isDir())
            ShelfRoot::mark(r.root);   // a root from before b47 gets its notes; a separate install its claim
    }

    // b29: one Game Shelf per data folder. A second start hands its request (play a game, or just come forward) to the one running
    // and ends, so a game's launcher entry never opens a second shelf (two games at once). Keyed by the data folder, so a shelf with
    // other data (tests) stays apart. No session bus: no check, as before
    QDBusConnection bus = QDBusConnection::sessionBus();
    const QString service = "org.gameshelf.Shelf.d" + QString::fromLatin1(QCryptographicHash::hash(data.toUtf8(), QCryptographicHash::Md5).toHex().left(16));
    bool owner = false;
    if (bus.isConnected()) {
        owner = bus.registerService(service);
        if (!owner) {
            QDBusInterface running(service, "/", "org.gameshelf.Shelf", bus);
            running.setTimeout(3000);
            const QDBusMessage r = parser.isSet(playOption) ? running.call("Play", parser.value(playOption)) : running.call("Show");
            if (r.type() == QDBusMessage::ReplyMessage)
                return 0;
            qWarning("Game Shelf: another Game Shelf holds %s but did not answer; starting anyway", qPrintable(service));
        }
    }

    Backend backend(data);
    if (askFolder)
        backend.beginFolderChoice(askRoot, missingRoot);
    else if (!parser.isSet(dataOption))
        backend.adoptIfMoved();
    Controls controls;   // before the engine: outlives it
    Sounds sounds;       // after controls: its SDL audio closes before Controls quits SDL
    Bluetooth bluetooth; // Add controller: pairing over BlueZ
    if (owner)
        bus.registerObject("/", &backend, QDBusConnection::ExportScriptableSlots);

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("controls", &controls);
    engine.rootContext()->setContextProperty("sounds", &sounds);
    engine.rootContext()->setContextProperty("bluetooth", &bluetooth);
    engine.rootContext()->setContextProperty("startFullScreen", !parser.isSet(windowedOption));
    engine.rootContext()->setContextProperty("startPlay", parser.value(playOption));   // b29: Main.qml plays it once it is up
    // 2026-12-16: Dark or Light Mode, one rule for every interface colour (Theme.qml; files: import GameShelfTheme)
    qmlRegisterSingletonType(QUrl("qrc:/Theme.qml"), "GameShelfTheme", 1, 0, "Theme");
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    return app.exec();
}
