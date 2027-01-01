#include <QPainter>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDateTime>
#include <QDir>
#include <QSet>
#include <QImage>
#include <QUrl>
#include <QLocale>
#include <QClipboard>
#include <QGuiApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

#include "backend.h"
#include "bluetooth.h"
#include "bindings.h"
#include "controls.h"
#include "library.h"
#include "translator.h"
#include "joy2/joy2_shelf.h"

// Switch 2 Joy-Cons without any (joy2/joy2_shelf.c is not linked here): the test says which halves are connected
static struct { bool l = false, r = false, split = false; } fakeJ2;
extern "C" {
void j2s_start(const char *, const char *) {}
void j2s_hold(int) {}
void j2s_away(int) {}
void j2s_stop(void) {}
static QList<QPair<QByteArray, int>> fakeJ2Rows;   // address, side * 10 + state
static QByteArray fakeJ2Keep;
void j2s_keep(const char *path) { fakeJ2Keep = path; }
int j2s_row(int i, char *addr, int *right) {
    if (i < 0 || i >= fakeJ2Rows.size()) return -1;
    memcpy(addr, fakeJ2Rows[i].first.constData(), 18);
    *right = fakeJ2Rows[i].second / 10 - 1;
    return fakeJ2Rows[i].second % 10;
}
void j2s_drop(const char *addr) { for (int i = 0; i < fakeJ2Rows.size(); i++) if (fakeJ2Rows[i].first == addr) { fakeJ2Rows.removeAt(i); break; } }
int j2s_known(char *, int) { return 0; }
void j2s_split(int on) { fakeJ2.split = on; }
int j2s_kind(int w) {
    if ((w == 0) == fakeJ2.split) return 0;
    const bool l = fakeJ2.l && w != 2, r = fakeJ2.r && w != 1;
    return l && r ? 'J' : l ? 'L' : r ? 'R' : 0;
}
int j2s_at(int i) { for (int w = 0; w < 3; w++) if (j2s_kind(w) && !i--) return w; return -1; }
void j2s_serial(int w, char *out, int n) { const int k = j2s_kind(w); snprintf(out, size_t(n), "%s", k == 'J' ? "HBL00000001.HCR00000002" : k == 'L' ? "HBL00000001" : k == 'R' ? "HCR00000002" : ""); }
int j2s_button(int, int) { return 0; }
int j2s_axis(int, int) { return 0; }
void j2s_rumble(int, unsigned, unsigned, unsigned) {}
}

class GameshelfTests : public QObject {
    Q_OBJECT

private slots:
    // the looks (2026-12-31): the option is kept, only the four names are taken, and every game has its deep colour
    void looks() {
        QTemporaryDir dir;
        QFile f(dir.filePath("games.json"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray("{'games': [{'id': 'a', 'title': 'A', 'accent': '#2e86de'}, {'id': 'b', 'title': 'B', 'accent': '#e8a317', 'deep': '#8a2c0a'},"
                           " {'id': 'c', 'title': 'C', 'accent': '#f2c12e', 'deep': 'junk'}]}").replace('\'', '"'));   // (moc trips over a # in a raw string)
        f.close();
        Library l = Library::load(dir.path());
        QCOMPARE(l.look, QString());
        QCOMPARE(l.games[1].deep, QString("#8a2c0a"));
        QCOMPARE(l.games[2].deep, deepColour("#f2c12e"));
        for (const char *c : {"#2e86de", "#f2c12e", "#dc1f26", "#ffffff", "#000000", "junk", ""}) {
            const QColor d(deepColour(c));
            QVERIFY(d.isValid());
            QVERIFY2(d.lightnessF() < 0.3, c);   // white is written on it
        }
        QVERIFY(qAbs(QColor(deepColour("#2e86de")).hslHue() - QColor("#2e86de").hslHue()) < 4);
        QCOMPARE(QColor(deepColour("#f2c12e")).hslHue(), 18);
        Backend b(dir.path());
        QCOMPARE(b.options().value("look").toString(), QString("classic"));
        QVERIFY(!b.setOption("look", "flip"));
        for (const char *v : {"layers", "dial", "clean", "cinema", "glass", "classic"}) {
            QVERIFY(b.setOption("look", v));
            QCOMPARE(b.options().value("look").toString(), QString(v));
            QCOMPARE(Library::load(dir.path()).look, QString(v));
        }
        QCOMPARE(b.games().value(0).toMap().value("deep").toString(), deepColour("#2e86de"));
    }

    void initTestCase()
    {
        // 2026-12-15: the PC's own Game Shelf folder must not decide a test. Three tests failed once a real one-folder install
        // sat at the default place (~/Games/Game Shelf): the root is named here, somewhere that never exists; tests about the
        // root name their own and put this one back
        qputenv("SWR_ROOT", "/nonexistent/gameshelf-tests-root");
        qunsetenv("SWR_INSTALL");
    }

    void loadsGamesWithResolvedPaths()
    {
        QTemporaryDir dir;
        write(dir.filePath("games.json"), R"({"runGame": "~/run-game", "games": [
            {"id": "a", "title": "Alpha", "exe": "/games/Alpha", "cover": "art/a.jpg", "screenshot": "/abs/a.jpg"}]})");
        const Library library = Library::load(dir.path());
        QVERIFY(library.error.isEmpty());
        QCOMPARE(library.games.size(), 1);
        QCOMPARE(library.runGame, QDir::homePath() + "/run-game");
        QCOMPARE(library.games[0].cover, dir.path() + "/art/a.jpg");
        QCOMPARE(library.games[0].screenshot, QString("/abs/a.jpg"));
        QCOMPARE(library.games[0].spineTitle, QString("Alpha"));
        QCOMPARE(library.gpu, QString("auto"));   // no setting: tools/gpus.py's auto (the only chip, or by power on a laptop with two)
    }

    void reportsABrokenListButNotAMissingOne()
    {
        // missing = the first run (an empty shelf with the defaults, 2026-12-02); broken = said
        QTemporaryDir dir;
        const Library none = Library::load(dir.path());
        QVERIFY(none.error.isEmpty());
        QVERIFY(none.games.isEmpty());
        QVERIFY(none.addGame.endsWith("/tools/addgame.py"));
        QVERIFY(none.runGame.endsWith("/tools/run-game"));
        write(dir.filePath("games.json"), "{ not json");
        QVERIFY(Library::load(dir.path()).error.contains("not valid JSON"));
    }

    void countsOnlySessionsWithInput()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("inputs");
        const QString exe = dir.filePath("Game");
        // 10 minutes with input, 5 minutes without (a test boot), another game's file.
        record(dir.filePath("inputs/Game-20261120-100000.txt"), "# clock frames\n12 1 0 0 0 0\n",
               QDateTime(QDate(2026, 11, 20), QTime(10, 10)));
        record(dir.filePath("inputs/Game-20261121-100000.txt"), "# clock frames\n",
               QDateTime(QDate(2026, 11, 21), QTime(10, 5)));
        record(dir.filePath("inputs/GameTwo-20261122-100000.txt"), "# clock frames\n1 1 0 0 0 0\n",
               QDateTime(QDate(2026, 11, 22), QTime(11, 0)));
        const PlayHistory history = PlayHistory::scan(exe);
        QCOMPARE(history.seconds, qint64(600));
        QCOMPARE(history.lastPlayed, QDateTime(QDate(2026, 11, 20), QTime(10, 10)));
        QCOMPARE(PlayHistory::newestRecording(exe, QDateTime(QDate(2026, 11, 21), QTime(10, 0, 0, 500))),
                 dir.filePath("inputs/Game-20261121-100000.txt"));
    }

    void formatsPlayTimeAndLastPlayed()
    {
        QCOMPARE(formatPlayTime(0), QString("Not played yet"));
        QCOMPARE(formatPlayTime(30), QString("Less than a minute"));
        QCOMPARE(formatPlayTime(8 * 60), QString("8 min"));
        QCOMPARE(formatPlayTime(3600), QString("1 h"));
        QCOMPARE(formatPlayTime(3 * 3600 + 12 * 60), QString("3 h 12 min"));
        const QDateTime now(QDate(2026, 11, 27), QTime(12, 0));
        QVERIFY(formatLastPlayed(QDateTime(QDate(2026, 11, 27), QTime(9, 0)), now).startsWith("Today"));
        QVERIFY(formatLastPlayed(QDateTime(QDate(2026, 11, 26), QTime(21, 0)), now).startsWith("Yesterday"));
        QCOMPARE(formatLastPlayed(QDateTime(), now), QString("Never"));
    }

    // Add controller's rows for the Switch 2 Joy-Cons: what joy2_shelf.c keeps, as the page's device rows; Forget takes one off
    void joy2PadsForAddController() {
        QTemporaryDir dir;
        fakeJ2Rows = {{"AA:BB:CC:00:00:01", 12}, {"AA:BB:CC:00:00:02", 20}, {"AA:BB:CC:00:00:03", 1}};
        Backend backend(dir.path());
        QCOMPARE(fakeJ2Keep, QFile::encodeName(dir.path() + "/joy2-pads.tsv"));
        QSignalSpy spy(&backend, &Backend::joy2PadsChanged);
        const QVariantList rows = backend.joy2Pads();
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[0].toMap().value("kind").toString(), QString("joycon2-left"));
        QVERIFY(rows[0].toMap().value("connected").toBool() && rows[0].toMap().value("paired").toBool() && rows[0].toMap().value("joy2").toBool());
        QCOMPARE(rows[1].toMap().value("kind").toString(), QString("joycon2-right"));
        QVERIFY(!rows[1].toMap().value("connected").toBool() && !rows[1].toMap().value("busy").toBool());
        QCOMPARE(rows[2].toMap().value("kind").toString(), QString("joycon2-pair"));   // side not known yet
        QVERIFY(rows[2].toMap().value("busy").toBool());
        backend.joy2Refresh();
        QCOMPARE(spy.count(), 0);   // nothing changed: no signal
        backend.forgetJoy2("AA:BB:CC:00:00:02");
        QCOMPARE(spy.count(), 1);
        QCOMPARE(backend.joy2Pads().size(), 2);
        QCOMPARE(backend.joy2Pads()[1].toMap().value("address").toString(), QString("AA:BB:CC:00:00:03"));
        fakeJ2Rows.clear();
    }
    void playReportsAnUnbuiltGame()
    {
        QTemporaryDir dir;
        write(dir.filePath("games.json"), R"({"runGame": "/bin/true", "games": [
            {"id": "a", "title": "Alpha", "exe": "/nowhere/Alpha"}]})");
        Backend backend(dir.path());
        backend.play(0);
        QVERIFY(!backend.busy());
        QVERIFY(backend.error().contains("isn't built"));
    }

    void loadsTheTestRunVerdict()
    {
        QTemporaryDir dir;
        write(dir.filePath("games.json"), R"({"games": [{"id": "a", "title": "Alpha", "exe": "/x/Alpha",
            "health": {"verdict": "problems", "label": "Starts, with problems", "notes": ["frozen"]}}]})");
        const QVariantMap h = Library::load(dir.path()).games[0].toMap().value("health").toMap();
        QCOMPARE(h.value("verdict").toString(), QString("problems"));
        QCOMPARE(h.value("notes").toList().size(), 1);
    }

    void gameCardIsSwitch2UnlessMarked()
    {
        // the card's colour comes from "console", never from the title ID: a Switch 2 Edition keeps its 01... ID
        QTemporaryDir dir;
        write(dir.filePath("games.json"), R"({"games": [
            {"id": "a", "title": "Alpha", "exe": "/x/Alpha", "titleId": "0100F43008C44000"},
            {"id": "b", "title": "Beta", "exe": "/x/Beta", "titleId": "0100000000010000", "console": "switch1"}]})");
        const auto games = Library::load(dir.path()).games;
        QCOMPARE(games[0].toMap().value("console").toString(), QString());
        QCOMPARE(games[1].toMap().value("console").toString(), QString("switch1"));
    }

    void aCrashOffersStartAgain()
    {
        // run-game passes the game's exit code on; the game's log names the reason (FATAL:)
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("Alpha.log"), "[  1.00] boot\n[  2.00] FATAL: The game stopped (svcBreak). See the .log for details.\n");
        const QString launcher = dir.filePath("run-game");
        write(launcher, "#!/bin/sh\ntest \"$SWR_NO_DIALOGS\" = 1 || exit 7\nexit 1\n");
        QFile(launcher).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"runGame": "%1", "games": [{"id": "a", "title": "Alpha", "exe": "%2"}]})")
                                              .arg(launcher, exe).toUtf8());
        Backend backend(dir.path());
        backend.play(0);
        QVERIFY(backend.busy());
        QVERIFY(!backend.setOption("look", "dial"));   // the look stays while a game starts or runs
        QTRY_VERIFY(!backend.busy());
        QVERIFY(backend.setOption("look", "dial") && backend.setOption("look", "classic"));
        QCOMPARE(backend.crash().value("title").toString(), QString("Alpha"));
        QVERIFY(backend.crash().value("detail").toString().contains("svcBreak"));
        backend.startAgain();   // the same game once more
        QVERIFY(backend.crash().isEmpty());
        QVERIFY(backend.busy());
        QTRY_VERIFY(!backend.busy());
        QVERIFY(!backend.crash().isEmpty());
        backend.clearCrash();
        QVERIFY(backend.crash().isEmpty());
    }

    // b28: a save out to one file and back, through the real tools/prelaunch.py (the recompiler's repo; skipped without it)
    void saveExportAndImport()
    {
        const QString tool = recompRepo() + "/tools/addgame.py";   // the configured recompiler (SWR_REPO, then paths.env), as the saves test below
        if (!QFileInfo(QFileInfo(tool).absolutePath() + "/prelaunch.py").isFile())
            QSKIP("no recompiler repo here");
        QTemporaryDir dir;
        const QString exe = dir.filePath("ShelfSaveTst");
        write(exe, "");
        QDir().mkpath(exe + "_data/save/slot");
        write(exe + "_data/save/slot/progress", "chapter 1");
        write(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": [{"id": "a", "title": "Alpha", "titleId": "0400AAAA00000000", "exe": "%2"},
                                                     {"id": "b", "title": "Beta", "titleId": "0400BBBB00000000", "exe": "%3"}]})")
                                              .arg(tool, exe, dir.filePath("Other")).toUtf8());
        Backend backend(dir.path());
        const QString file = QUrl::fromLocalFile(dir.filePath("Alpha save")).toString();   // ".tar.gz" is added
        QCOMPARE(backend.exportSave(0, file), QString());
        QVERIFY(QFileInfo(dir.filePath("Alpha save.tar.gz")).isFile());
        write(exe + "_data/save/slot/progress", "chapter 2");
        QVERIFY(backend.importSave(1, dir.filePath("Alpha save.tar.gz")).contains("another game (Alpha)"));
        QCOMPARE(backend.importSave(0, dir.filePath("Alpha save.tar.gz")), QString());
        QFile f(exe + "_data/save/slot/progress");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("chapter 1"));
        QCOMPARE(backend.listSaves(0).size(), 2);   // the import, and "chapter 2" kept
        QVERIFY(!backend.importSave(0, dir.filePath("missing.tar.gz")).isEmpty());
    }

    // b18: Options > Storage measures through tools/storage.py and cleans up only the old translator steps
    void storageMeasuresAndCleansUp()
    {
        const QString tool = recompRepo() + "/tools/addgame.py";   // the configured recompiler (SWR_REPO, then paths.env), as the saves test below
        if (!QFileInfo(QFileInfo(tool).absolutePath() + "/storage.py").isFile())
            QSKIP("no recompiler repo here");
        QTemporaryDir dir;
        const QString exe = dir.filePath("StoreTst"), cache = exe + "_nvn/cache";
        auto put = [](const QString &p, const QByteArray &c) { QDir().mkpath(QFileInfo(p).absolutePath()); write(p, c); };
        auto blob = [](int kb) { QByteArray b; for (int i = 0; i < kb * 1024; ++i) b.append(char((i * 7919 + kb) & 0xff)); return b; };
        put(exe, blob(64));
        put(exe + "_data/save/slot/progress", "chapter 1");
        put(cache + "/LAYOUT", "nxshader-cache 2\n");
        const QString d1 = "aa" + QString(62, '1'), d2 = "bb" + QString(62, '2'), old = "cc" + QString(62, '3');
        put(cache + "/vk/k1.spv", blob(8));
        put(cache + "/vk/k1.json", QString(R"({"cache": {"d1": "%1", "d2": "%2"}})").arg(d1, d2).toUtf8());
        put(cache + "/xlate/aa/" + d1 + ".spv.z", blob(8));
        put(cache + "/final/bb/" + d2 + ".spv.z", blob(8));
        for (int i = 0; i < 40; ++i)   // 40 old generations, 4 MB each: over the 100 MB the tab offers a button for
            put(cache + QString("/xlate/cc/%1%2.spv.z").arg(old.left(60)).arg(i, 4, 10, QChar('0')), blob(4096));
        put(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": [{"id": "s", "title": "Store", "exe": "%2"}]})").arg(tool, exe).toUtf8());
        Backend backend(dir.path());
        auto st = [&] { return backend.property("storage").toMap(); };
        QVERIFY(!st().value("known").toBool());
        backend.refreshStorage();
        QTRY_VERIFY_WITH_TIMEOUT(st().value("known").toBool() && !st().value("measuring").toBool(), 30000);
        const QVariantMap g = st().value("games").toList().value(0).toMap();
        QCOMPARE(g.value("title").toString(), QString("Store"));
        QVERIFY(g.value("cleanable").toLongLong() >= 160LL * 1024 * 1024);
        QVERIFY(g.value("total").toLongLong() > g.value("cleanable").toLongLong());
        QVERIFY(g.value("parts").toMap().value("saves").toLongLong() > 0);
        backend.cleanStorage("");
        QTRY_VERIFY_WITH_TIMEOUT(st().value("message").toString().startsWith("Cleaned up:") && !st().value("measuring").toBool()
                                 && st().value("cleaning").toString().isEmpty(), 30000);
        QCOMPARE(st().value("failed").toBool(), false);
        QCOMPARE(st().value("games").toList().value(0).toMap().value("cleanable").toLongLong(), 0LL);   // measured again
        QVERIFY(QDir(cache + "/xlate/cc").entryList(QDir::Files).isEmpty());
        for (const QString &kept : {cache + "/vk/k1.spv", cache + "/vk/k1.json", cache + "/xlate/aa/" + d1 + ".spv.z", cache + "/final/bb/" + d2 + ".spv.z",
                                    exe + "_data/save/slot/progress", exe})
            QVERIFY2(QFileInfo(kept).isFile(), qPrintable(kept));
    }

    // b29: per-game app launcher entries
    void launcherEntries()
    {
        QCOMPARE(Backend::desktopExec({"/opt/gs/gameshelf", "--play", "mkw"}), QString("/opt/gs/gameshelf --play mkw"));
        QCOMPARE(Backend::desktopExec({"/home/a b/gameshelf", "--data", "/x/100%"}), QString("\"/home/a b/gameshelf\" --data \"/x/100%%\""));
        QCOMPARE(Backend::desktopExec({"/q/\"$x`\\"}), QString("\"/q/\\\\\"\\\\$x\\\\`\\\\\\\\\""));
        QTemporaryDir dir, xdg;
        const QByteArray oldXdg = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());
        write(dir.filePath("games.json"), QString(R"({"games": [{"id": "alpha", "title": "Alpha: The\nGame", "exe": "%1"},
                                                     {"id": "bad id", "title": "Bad", "exe": "%1"}]})").arg(dir.filePath("A")).toUtf8());
        {
            Backend backend(dir.path());
            QVERIFY(!backend.hasLauncher(0));
            QCOMPARE(backend.setLauncher(0, true), QString());
            QVERIFY(backend.hasLauncher(0));
            QFile f(xdg.path() + "/applications/gameshelf-game-alpha.desktop");
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(f.readAll());
            QVERIFY(text.contains("Name=Alpha: The Game\n"));
            QVERIFY(text.contains(" --play alpha\n"));
            QVERIFY(text.contains("--data " + dir.path()));
            QVERIFY(text.contains("Icon=gameshelf\n"));   // no cover
            QVERIFY(!backend.setLauncher(1, true).isEmpty());   // an id that can't be a file name
            QCOMPARE(backend.setLauncher(0, false), QString());
            QVERIFY(!QFileInfo::exists(f.fileName()));
            QCOMPARE(backend.setLauncher(0, true), QString());
            // someone else's file of that name is left alone
            write(xdg.path() + "/applications/gameshelf-game-zzz.desktop", "[Desktop Entry]\nName=Mine\n");
        }
        // the game leaves the shelf: its entry goes at the next start; the stranger's stays
        write(dir.filePath("games.json"), R"({"games": []})");
        { Backend backend(dir.path()); }
        QVERIFY(!QFileInfo::exists(xdg.path() + "/applications/gameshelf-game-alpha.desktop"));
        QVERIFY(QFileInfo::exists(xdg.path() + "/applications/gameshelf-game-zzz.desktop"));
        if (oldXdg.isNull()) qunsetenv("XDG_DATA_HOME"); else qputenv("XDG_DATA_HOME", oldXdg);
    }

    // b17: a bad end sorted by what the runtime said, the log and the exit code; every kind has its advice
    void crashKinds()
    {
        QCOMPARE(Backend::crashKind("The game crashed (invalid memory access). See the .log.", false, 1, false), QString("game"));
        QCOMPARE(Backend::crashKind("The game stopped (svcBreak). See the .log for details.", false, 1, false), QString("game"));
        QCOMPARE(Backend::crashKind("kmem_alloc: out of memory (40)", false, 1, false), QString("game"));
        QCOMPARE(Backend::crashKind("", false, 137, false), QString("memory"));
        QCOMPARE(Backend::crashKind("", false, 130, true), QString("memory"));
        QCOMPARE(Backend::crashKind("The recompiled code is from another SwitchRecomp version (code ABI 3, x).", false, 1, false), QString("rebuild"));
        QCOMPARE(Backend::crashKind("Could not reserve the game's addresses (below 64 GB) after 5 tries.", false, 1, false), QString("addresses"));
        QCOMPARE(Backend::crashKind("No X11 display (DISPLAY is not set). Start the game from a desktop session.", false, 1, false), QString("display"));
        QCOMPARE(Backend::crashKind("", true, 139, false), QString("gpu"));
        QCOMPARE(Backend::crashKind("", false, 139, false), QString());
        for (const QString &k : {"memory", "rebuild", "display", "driver", "addresses", "gpu", "game", ""})
            QVERIFY(!Backend::crashAdvice(k).isEmpty());
    }

    // b17: Copy diagnostics after a crash: the report tool's text on the clipboard, without the home folder (real tools/report.py)
    void crashDiagnosticsCopied()
    {
        const QString tool = recompRepo() + "/tools/addgame.py";   // the configured recompiler (SWR_REPO, then paths.env), as the saves test below
        if (!QFileInfo(QFileInfo(tool).absolutePath() + "/report.py").isFile())
            QSKIP("no recompiler repo here");
        QTemporaryDir dir(QDir::homePath() + "/.cache/gameshelf-test-XXXXXX");   // under home, so the scrub has something to take out
        QVERIFY(dir.isValid());
        const QString exe = dir.filePath("DiagTst");
        write(exe, "");
        QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString launcher = dir.filePath("run-game");
        write(launcher, QString("#!/bin/sh\nprintf '[ 1.00] at %1\\n[ 2.00] FATAL: The game executed BRK at 1234\\n' > \"$1.log\"\nexit 1\n").arg(dir.path()).toUtf8());
        QFile(launcher).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"runGame": "%1", "addGame": "%2", "games": [{"id": "d", "title": "Diag", "exe": "%3"}]})")
                                              .arg(launcher, tool, exe).toUtf8());
        Backend backend(dir.path());
        QVERIFY(!backend.copyDiagnostics().isEmpty());   // no crash yet: nothing to copy
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(backend.crash().value("kind").toString(), QString("game"));
        QCOMPARE(backend.copyDiagnostics(), QString());
        const QString text = QGuiApplication::clipboard()->text();
        QVERIFY(text.contains("FATAL: The game executed BRK"));
        QVERIFY(text.contains("Game Shelf said: Diag closed unexpectedly"));
        QVERIFY(!text.contains(QDir::homePath()));
        QVERIFY(text.contains("~/.cache/gameshelf-test-"));
    }

    // b31: the desktop's locale as one of the runtime's languages, and the shelf's / a game's own choice reaching the ini
    void controllerOwnName()
    {
        // the kernel's name for SDL's device path (a fake /sys); SDL's when there is none
        QTemporaryDir sys;
        const auto put = [&](const QString &rel, const QByteArray &text) {
            QDir().mkpath(QFileInfo(sys.filePath(rel)).path());
            QFile f(sys.filePath(rel)); f.open(QIODevice::WriteOnly); f.write(text);
        };
        put("class/input/event20/device/name", "Backbone Pro\n");
        put("class/hidraw/hidraw3/device/uevent", "DRIVER=playstation\nHID_NAME=Sony Interactive Entertainment DualSense Wireless Controller\nHID_UNIQ=aa\n");
        put("class/input/event21/device/name", "\n");
        QCOMPARE(Controls::ownName(sys.path(), "/dev/input/event20", "Xbox Series X Controller"), QString("Backbone Pro"));
        QCOMPARE(Controls::ownName(sys.path(), "/dev/hidraw3", "PS5 Controller"), QString("DualSense Wireless Controller"));
        QCOMPARE(Controls::ownName(sys.path(), "/dev/input/event21", "Xbox Series X Controller"), QString("Xbox Series X Controller"));
        QCOMPARE(Controls::ownName(sys.path(), "/dev/input/event99", "8BitDo Pro 3"), QString("8BitDo Pro 3"));
        QCOMPARE(Controls::ownName(sys.path(), "", "Controller"), QString("Controller"));
        // its Bluetooth address, for the home screen's Disconnect: only on the Bluetooth bus, never a USB serial
        put("class/input/event20/device/uniq", "aa:bb:cc:dd:ee:1b\n");
        put("class/input/event20/device/id/bustype", "0005\n");
        put("class/input/event21/device/uniq", "aa:bb:cc:dd:ee:1c\n");
        put("class/input/event21/device/id/bustype", "0003\n");
        put("class/hidraw/hidraw4/device/uevent", "HID_ID=0005:0000057E:00002009\nHID_UNIQ=98:b6:e9:00:11:22\n");
        QCOMPARE(Controls::btAddress(sys.path(), "/dev/input/event20"), QString("AA:BB:CC:DD:EE:1B"));
        QCOMPARE(Controls::btAddress(sys.path(), "/dev/input/event21"), QString());
        QCOMPARE(Controls::btAddress(sys.path(), "/dev/hidraw3"), QString());
        QCOMPARE(Controls::btAddress(sys.path(), "/dev/hidraw4"), QString("98:B6:E9:00:11:22"));
        QCOMPARE(Controls::btAddress(sys.path(), ""), QString());
    }

    // b33: SDL's combined Joy-Con pair has no device: the connected Bluetooth Joy-Cons' addresses, left then right, only for one of each
    void joycon2SeparateAndCombine()
    {
        const QString pair = "050000007e0500006820000" "06a324a00-HBL00000001.HCR00000002";
        const QString left = "050000007e0500006720000" "06a324c00-HBL00000001", right = "050000007e0500006620000" "06a325200-HCR00000002";
        fakeJ2 = {};
        Controls c;
        c.setSeatIds("|||");
        c.watchSeats(true);
        for (const QVariant &s : c.seats())
            if (!s.toMap().value("empty").toBool())
                QSKIP("a real controller is connected");
        auto kinds = [&c] { QStringList k; for (const QVariant &s : c.seats()) k << s.toMap().value("kind").toString(); return k.join('|'); };
        // one half first, then the other: a pair, one seat, remembered as the game names it
        fakeJ2.r = true; c.watchSeats(true);
        QCOMPARE(kinds(), QString("joycon2-right|||"));
        fakeJ2.l = true; c.watchSeats(true);
        QCOMPARE(kinds(), QString("joycon2-pair|||"));
        QCOMPARE(c.seatIds().split('|').value(0), pair);
        // separated: the left one keeps the seat, the right one sits next to it
        c.setJoyconsCombined(false); c.watchSeats(true);
        QCOMPARE(kinds(), QString("joycon2-left|joycon2-right||"));
        QCOMPARE(c.seatIds(), left + "|" + right + "||");
        // the player numbers can be swapped, and hold when the Joy-Cons go to sleep and come back the other way round
        QVERIFY(c.swapSeats(0, 1));
        QCOMPARE(kinds(), QString("joycon2-right|joycon2-left||"));
        fakeJ2.l = fakeJ2.r = false; c.watchSeats(true);
        QCOMPARE(kinds(), QString("|||"));
        fakeJ2.l = fakeJ2.r = true; c.watchSeats(true);
        QCOMPARE(kinds(), QString("joycon2-right|joycon2-left||"));
        // together again: one controller, the lower seat
        c.setJoyconsCombined(true); c.watchSeats(true);
        QCOMPARE(kinds(), QString("joycon2-pair|||"));
        QCOMPARE(c.seatIds().split('|').value(0), pair);
        // a pair remembered as Player 2: its first half to come takes that seat (then, with nobody in it, Player 1)
        fakeJ2 = {};
        Controls d;
        d.setSeatIds("other|" + pair + "||");
        fakeJ2.l = true; d.watchSeats(true);
        QCOMPARE(d.seats().value(0).toMap().value("kind").toString(), QString("joycon2-left"));
        QCOMPARE(d.seatIds(), left + "|other||");   // moved up: the two seats swapped, ids too
        // left over from a game: the pair between its halves. Separated, they are Player 1 and 2; with pairs on, one seat
        fakeJ2 = {};
        fakeJ2.l = fakeJ2.r = true;
        Controls e;
        e.setJoyconsCombined(false);
        e.setSeatIds(right + "|" + pair + "|" + left + "|other");
        e.watchSeats(true);
        QCOMPARE(e.seatIds(), right + "|" + left + "|other|");
        QCOMPARE(e.seats().value(0).toMap().value("kind").toString(), QString("joycon2-right"));
        QCOMPARE(e.seats().value(1).toMap().value("kind").toString(), QString("joycon2-left"));
        Controls f;
        f.setJoyconsCombined(true);
        f.setSeatIds("other|" + right + "|" + pair + "|" + left);
        QCOMPARE(f.seatIds(), "other|" + pair + "||");
        fakeJ2 = {};
    }

    void joyconPairAddresses()
    {
        QTemporaryDir sys;
        const auto put = [&](const QString &rel, const QByteArray &text) {
            QDir().mkpath(QFileInfo(sys.filePath(rel)).path());
            QFile f(sys.filePath(rel)); f.open(QIODevice::WriteOnly); f.write(text);
        };
        QCOMPARE(Controls::joyconPairAddresses(sys.path()), QString());   // none
        put("class/hidraw/hidraw2/device/uevent", "DRIVER=nintendo\nHID_ID=0005:0000057E:00002006\nHID_NAME=Joy-Con (L)\nHID_UNIQ=aa:bb:cc:dd:01:0a\n");
        QCOMPARE(Controls::joyconPairAddresses(sys.path()), QString());   // a left alone
        put("class/hidraw/hidraw3/device/uevent", "DRIVER=nintendo\nHID_ID=0005:0000057E:00002007\nHID_NAME=Joy-Con (R)\nHID_UNIQ=aa:bb:cc:dd:01:0b\n");
        put("class/hidraw/hidraw5/device/uevent", "DRIVER=nintendo\nHID_ID=0003:0000057E:00002007\nHID_NAME=Joy-Con (R)\nHID_UNIQ=\n");   // in the grip, USB
        QCOMPARE(Controls::joyconPairAddresses(sys.path()), QString("AA:BB:CC:DD:01:0A,AA:BB:CC:DD:01:0B"));
        put("class/hidraw/hidraw6/device/uevent", "DRIVER=nintendo\nHID_ID=0005:0000057E:00002006\nHID_NAME=Joy-Con (L)\nHID_UNIQ=11:22:33:44:55:66\n");
        QCOMPARE(Controls::joyconPairAddresses(sys.path()), QString());   // two lefts: which pair is unknown
    }

    // a Bluetooth controller's battery from the kernel (the runtime's tests/pad_battery_test.c holds the same cases)
    void controllerBattery()
    {
        QTemporaryDir sys;
        const auto put = [&](const QString &rel, const QByteArray &text) {
            QDir().mkpath(QFileInfo(sys.filePath(rel)).path());
            QFile f(sys.filePath(rel)); f.open(QIODevice::WriteOnly); f.write(text);
        };
        const QString R = "60:6B:FF:7F:ED:9E", L = "60:6B:FF:7E:92:BB", PS = "A0:AB:51:11:22:33";
        QVERIFY(Controls::batteryOf(sys.path(), R).isEmpty());
        // a Joy-Con: steps, found by its HID device's HID_UNIQ
        put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2007.0004/uevent",
            "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_PRESENT=1\nPOWER_SUPPLY_CAPACITY_LEVEL=Normal\n");
        put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2007.0004/device/uevent", "DRIVER=nintendo\nHID_UNIQ=60:6b:ff:7f:ed:9e\n");
        QVariantMap b = Controls::batteryOf(sys.path(), R);
        QCOMPARE(b.value("percent").toInt(), 50);
        QVERIFY(b.value("coarse").toBool() && !b.value("low").toBool() && !b.value("charging").toBool());
        QCOMPARE(Controls::batteryOf(sys.path(), "60-6b-ff-7f-ed-9e").value("percent").toInt(), 50);
        QVERIFY(Controls::batteryOf(sys.path(), "60:6B:FF:7F:ED:9F").isEmpty());
        QVERIFY(Controls::batteryOf(sys.path(), "").isEmpty());
        // a pair is its emptier half
        put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2006.0003/uevent",
            "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_PRESENT=1\nPOWER_SUPPLY_CAPACITY_LEVEL=Low\n");
        put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2006.0003/device/uevent", "HID_UNIQ=60:6b:ff:7e:92:bb\n");
        b = Controls::batteryOf(sys.path(), R + "," + L);
        QCOMPARE(b.value("percent").toInt(), 25);
        QVERIFY(b.value("low").toBool());
        QCOMPARE(Controls::batteryOf(sys.path(), "AA:AA:AA:AA:AA:AA," + R).value("percent").toInt(), 50);
        // a measured percentage, found by the supply's name: low at 15 and under, never on a charger
        const QString ps = "class/power_supply/ps-controller-battery-a0:ab:51:11:22:33/uevent";
        put(ps, "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_CAPACITY=15\nPOWER_SUPPLY_CAPACITY_LEVEL=Low\n");
        b = Controls::batteryOf(sys.path(), PS);
        QCOMPARE(b.value("percent").toInt(), 15);
        QVERIFY(b.value("low").toBool() && !b.value("coarse").toBool());
        put(ps, "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_CAPACITY=16\n");
        QVERIFY(!Controls::batteryOf(sys.path(), PS).value("low").toBool());
        put(ps, "POWER_SUPPLY_STATUS=Charging\nPOWER_SUPPLY_CAPACITY=7\n");
        b = Controls::batteryOf(sys.path(), PS);
        QVERIFY(b.value("charging").toBool() && !b.value("low").toBool());
        put(ps, "POWER_SUPPLY_PRESENT=0\nPOWER_SUPPLY_CAPACITY=80\n");
        QVERIFY(Controls::batteryOf(sys.path(), PS).isEmpty());
        put(ps, "POWER_SUPPLY_CAPACITY_LEVEL=Unknown\n");
        QVERIFY(Controls::batteryOf(sys.path(), PS).isEmpty());
        // the laptop's own battery is nobody's
        put("class/power_supply/BAT1/uevent", "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_CAPACITY=3\n");
        QCOMPARE(Controls::batteryOf(sys.path(), R).value("percent").toInt(), 50);
    }

    void bluetoothControllerUnidentified()
    {
        // right after a pairing the HID device can be made before the controller's identity was read: vendor and product 0
        QTemporaryDir sys;
        const auto put = [&](const QString &dev, const QByteArray &text) {
            QDir().mkpath(sys.filePath("bus/hid/devices/" + dev));
            QFile f(sys.filePath("bus/hid/devices/" + dev + "/uevent")); f.open(QIODevice::WriteOnly); f.write(text);
        };
        put("0005:0000:0000.000F", "DRIVER=hid-generic\nHID_ID=0005:00000000:00000000\nHID_NAME=OhSnap MCON I\nHID_UNIQ=f7:6a:ea:6e:a5:77\n");
        put("0005:054C:0CE6.0002", "DRIVER=playstation\nHID_ID=0005:0000054C:00000CE6\nHID_NAME=DualSense\nHID_UNIQ=11:22:33:44:55:66\n");
        QVERIFY(Bluetooth::unidentified(sys.path(), "F7:6A:EA:6E:A5:77"));
        QVERIFY(!Bluetooth::unidentified(sys.path(), "11:22:33:44:55:66"));
        QVERIFY(!Bluetooth::unidentified(sys.path(), "99:99:99:99:99:99"));   // no HID device (yet)
        put("0005:045E:0B13.0010", "DRIVER=microsoft\nHID_ID=0005:0000045E:00000B13\nHID_NAME=OhSnap MCON I\nHID_UNIQ=f7:6a:ea:6e:a5:77\n");
        QVERIFY(!Bluetooth::unidentified(sys.path(), "F7:6A:EA:6E:A5:77"));   // reconnected with its identity
    }

    void bluetoothKindForThePicture()
    {
        QCOMPARE(Bluetooth::kindOf("Joy-Con (L)"), QString("joycon-left"));
        QCOMPARE(Bluetooth::kindOf("Pro Controller"), QString("pro"));
        QCOMPARE(Bluetooth::kindOf("OhSnap MCON I"), QString("gamepad"));                            // nearby, not paired yet: only a name
        QCOMPARE(Bluetooth::kindOf("OhSnap MCON I", "usb:v045Ep0B13d011B"), QString("xbox"));      // paired: it is an Xbox layout
        QCOMPARE(Bluetooth::kindOf("Backbone Pro", "usb:v045Ep0B13d0100"), QString("xbox"));
        QCOMPARE(Bluetooth::kindOf("Wireless Controller", "usb:v054Cp0CE6d0100"), QString("playstation"));
        QCOMPARE(Bluetooth::kindOf("8BitDo Pro 2", "usb:v057Ep2009d0001"), QString("pro"));        // in Switch mode
        QCOMPARE(Bluetooth::kindOf("Some Pad", "usb:v057Ep2007d0001"), QString("joycon-right"));
        QCOMPARE(Bluetooth::kindOf("StadiaPKC6-11f3", "usb:v18D1p9400d0100"), QString("gamepad"));
        QCOMPARE(Bluetooth::kindOf("Some Pad", "bluetooth:v004Cp2024d242F"), QString("gamepad"));  // not a usb id of a known maker
    }

    void bluetoothTwinAddress()
    {
        QVERIFY(Bluetooth::twinAddress("F7:6A:E9:6E:A5:77", "F7:6A:EA:6E:A5:77"));    // the MCON before and after a second pairing
        QVERIFY(Bluetooth::twinAddress("f7:6a:ea:6e:a5:77", "F7:6A:E9:6E:A5:77"));
        QVERIFY(!Bluetooth::twinAddress("F7:6A:E9:6E:A5:77", "F7:6A:E9:6E:A5:77"));   // the same entry
        QVERIFY(!Bluetooth::twinAddress("F7:6A:E9:6E:A5:77", "F7:6A:E9:6E:A5:78"));   // the last byte: two controllers made in a row
        QVERIFY(!Bluetooth::twinAddress("F7:6A:E9:6E:A5:77", "F7:6A:EB:6E:A5:77"));   // two apart
        QVERIFY(!Bluetooth::twinAddress("F7:6A:E9:6E:A5:77", "F7:6B:EA:6E:A5:77"));   // two bytes
        QVERIFY(!Bluetooth::twinAddress("60:6B:FF:7E:92:BB", "60:6B:FF:7F:ED:9E"));   // this PC's two Joy-Cons
        QVERIFY(!Bluetooth::twinAddress("", "F7:6A:E9:6E:A5:77"));
    }

    void bluetoothControllerWithoutDriver()
    {
        // a HID device with the controller's address and no DRIVER= line: connected, but nothing reads it
        QTemporaryDir sys;
        const auto put = [&](const QString &dev, const QByteArray &text) {
            QDir().mkpath(sys.filePath("bus/hid/devices/" + dev));
            QFile f(sys.filePath("bus/hid/devices/" + dev + "/uevent")); f.open(QIODevice::WriteOnly); f.write(text);
        };
        put("0005:045E:0B13.0009", "HID_ID=0005:0000045E:00000B13\nHID_NAME=Backbone Pro\nHID_UNIQ=aa:bb:cc:dd:ee:1b\n");
        put("0005:054C:0CE6.0002", "DRIVER=playstation\nHID_NAME=DualSense\nHID_UNIQ=11:22:33:44:55:66\n");
        QVERIFY(Bluetooth::withoutDriver(sys.path(), "AA:BB:CC:DD:EE:1B"));
        QVERIFY(!Bluetooth::withoutDriver(sys.path(), "11:22:33:44:55:66"));   // has its driver
        QVERIFY(!Bluetooth::withoutDriver(sys.path(), "99:99:99:99:99:99"));   // no HID device (yet)
        put("0005:045E:0B13.000A", "DRIVER=microsoft\nHID_NAME=Backbone Pro\nHID_UNIQ=aa:bb:cc:dd:ee:1b\n");
        QVERIFY(!Bluetooth::withoutDriver(sys.path(), "AA:BB:CC:DD:EE:1B"));   // reconnected with a driver: an old record doesn't count
    }

    void gameLanguage()
    {
        QCOMPARE(gameLanguageFor(QLocale("en_US")), QString("en-US"));
        QCOMPARE(gameLanguageFor(QLocale("en_AU")), QString("en-GB"));
        QCOMPARE(gameLanguageFor(QLocale("fr_CA")), QString("fr-CA"));
        QCOMPARE(gameLanguageFor(QLocale("fr_BE")), QString("fr"));
        QCOMPARE(gameLanguageFor(QLocale("es_MX")), QString("es-419"));
        QCOMPARE(gameLanguageFor(QLocale("es_ES")), QString("es"));
        QCOMPARE(gameLanguageFor(QLocale("pt_BR")), QString("pt-BR"));
        QCOMPARE(gameLanguageFor(QLocale("zh_TW")), QString("zh-Hant"));
        QCOMPARE(gameLanguageFor(QLocale("zh_CN")), QString("zh-Hans"));
        QCOMPARE(gameLanguageFor(QLocale("ja_JP")), QString("ja"));
        QCOMPARE(gameLanguageFor(QLocale("sv_SE")), QString("en-US"));   // none of them: English (US)
        QCOMPARE(gameLanguageFor(QLocale::c()), QString("en-US"));
        QCOMPARE(gameLanguageIndex("en-US"), 1);
        QCOMPARE(gameLanguageIndex("pt-BR"), 17);
        QCOMPARE(gameLanguageIndex("xx"), -1);
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(exe + ".ini", "[Display]\nlanguage=1\n");
        write(dir.filePath("games.json"), QString(R"({"runGame": "/bin/true", "games": [{"id": "a", "title": "Alpha", "exe": "%1"}]})").arg(exe).toUtf8());
        Backend backend(dir.path());
        const auto ini = [](const QString &p) { QFile f(p); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()); };
        QVERIFY(!backend.setOption("language", "xx"));
        QVERIFY(backend.setOption("language", "de"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(ini(exe + ".ini"), QString("[Display]\nlanguage=3\n"));
        QVERIFY(backend.setGameLanguage(0, "ja"));
        QVERIFY(!backend.setGameLanguage(0, "klingon"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(ini(exe + ".ini"), QString("[Display]\nlanguage=0\n"));
        QCOMPARE(Library::load(dir.path()).games[0].language, QString("ja"));
        QVERIFY(backend.setGameLanguage(0, ""));   // the shelf's again
        QVERIFY(backend.setOption("language", "auto"));
        QCOMPARE(Library::load(dir.path()).language, QString());
        QCOMPARE(backend.gameLanguage(0), QString());
    }

    void optionsAreSavedAndReachTheGame()
    {
        // the launcher records the SWR_DOCKED it was given ("unset" when none)
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString launcher = dir.filePath("run-game");
        write(launcher, QString("#!/bin/sh\necho \"${SWR_DOCKED-unset} $2\" > '%1'\necho \"${NXRT_VK_PREWARM_LEAN-unset}\" > '%1mem'\n").arg(dir.filePath("seen")).toUtf8());
        QFile(launcher).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"runGame": "%1", "gpu": "nvidia", "extra": 7, "games": [{"id": "a", "title": "Alpha", "exe": "%2"}]})")
                                              .arg(launcher, exe).toUtf8());
        Backend backend(dir.path());
        QCOMPARE(backend.options().value("mode").toString(), QString("auto"));
        QVERIFY(!backend.setOption("mode", "tabletop"));
        QVERIFY(!backend.setOption("volume", "11"));

        // interface sounds: on until chosen otherwise, kept in games.json, anything else refused
        QCOMPARE(backend.options().value("sounds").toString(), QString("on"));
        QVERIFY(backend.setOption("sounds", "quiet"));
        QVERIFY(!backend.setOption("sounds", "loud"));
        QCOMPARE(Library::load(dir.path()).sounds, QString("quiet"));
        QCOMPARE(backend.options().value("sounds").toString(), QString("quiet"));
        QVERIFY(backend.setOption("sounds", "off"));
        QCOMPARE(Library::load(dir.path()).sounds, QString("off"));
        const auto seen = [&] { QFile f(dir.filePath("seen")); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()).trimmed(); };
        const auto seenMem = [&] { QFile f(dir.filePath("seenmem")); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()).trimmed(); };

        // a28 memory use: everything up front until chosen otherwise; Save memory reaches the game as NXRT_VK_PREWARM_LEAN=1
        QCOMPARE(backend.options().value("memory").toString(), QString("full"));
        QVERIFY(!backend.options().value("memoryChosen").toBool());   // not chosen yet: the first-run Memory step picks what suits the PC
        QVERIFY(backend.options().value("memoryGB").toInt() >= 2 && backend.options().value("memoryGB").toInt() % 2 == 0);
        QVERIFY(!backend.setOption("memory", "tiny"));
        QVERIFY(!backend.options().value("memoryChosen").toBool());
        QVERIFY(backend.setOption("memory", "lean"));
        QCOMPARE(Library::load(dir.path()).memory, QString("lean"));
        QCOMPARE(backend.options().value("memory").toString(), QString("lean"));
        QVERIFY(backend.options().value("memoryChosen").toBool());

        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(seen(), QString("unset nvidia"));   // auto: run-game decides by the card
        QCOMPARE(seenMem(), QString("1"));
        QVERIFY(backend.setOption("memory", "full"));

        QVERIFY(backend.setOption("mode", "handheld"));
        QVERIFY(backend.setOption("gpu", "amd"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(seen(), QString("0 amd"));
        QCOMPARE(seenMem(), QString("unset"));

        QVERIFY(backend.setOption("mode", "docked"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(seen(), QString("1 amd"));

        // a game's own mode wins over the shelf's (docked here), and "" follows the shelf again
        QVERIFY(!backend.setGameMode(5, "handheld"));
        QVERIFY(!backend.setGameMode(0, "tabletop"));
        QVERIFY(backend.setGameMode(0, "handheld"));
        QCOMPARE(backend.gameModes().value(0).toString(), QString("handheld"));
        QCOMPARE(Library::load(dir.path()).games[0].mode, QString("handheld"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(seen(), QString("0 amd"));
        QVERIFY(backend.setGameMode(0, ""));
        QVERIFY(Library::load(dir.path()).games[0].mode.isEmpty());
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QCOMPARE(seen(), QString("1 amd"));

        // one chip by its vendor:device (as tools/gpus.py lists it) and the kinds; anything else is refused and changes nothing
        QVERIFY(backend.setOption("gpu", "10de:2c59"));
        QCOMPARE(Library::load(dir.path()).gpu, QString("10de:2c59"));
        QVERIFY(backend.setOption("gpu", "integrated"));
        QVERIFY(!backend.setOption("gpu", "10de:2c5"));
        QVERIFY(!backend.setOption("gpu", "10DE:2C59 "));
        QVERIFY(!backend.setOption("gpu", "intel"));
        QCOMPARE(Library::load(dir.path()).gpu, QString("integrated"));
        QVERIFY(backend.setOption("gpu", "amd"));

        // saved, and the rest of the list kept
        const Library again = Library::load(dir.path());
        QCOMPARE(again.mode, QString("docked"));
        QCOMPARE(again.gpu, QString("amd"));
        QCOMPARE(again.games.size(), 1);
        QFile f(dir.filePath("games.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("\"extra\": 7"));
    }

    void buttonLayoutGoesIntoTheIni()
    {
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha"), exe2 = dir.filePath("Beta");
        for (const QString &e : {exe, exe2}) {
            write(e, "");
            QFile(e).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        write(exe + ".ini", "[Display]\ndocked=1\n[Controls]\n; button_layout=xbox is the other one\nbutton_layout=switch\nbutton_map=\n");
        write(exe2 + ".ini", "[Display]\ndocked=1\n");   // a fresh build's ini: no [Controls] yet
        write(dir.filePath("games.json"), QString(R"({"runGame": "/bin/true", "games": [{"id": "a", "title": "Alpha", "exe": "%1"},
            {"id": "b", "title": "Beta", "exe": "%2"}]})").arg(exe, exe2).toUtf8());
        Backend backend(dir.path());
        const auto ini = [](const QString &p) { QFile f(p); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()); };
        backend.play(0);   // no layout chosen: the ini stays as it is
        QTRY_VERIFY(!backend.busy());
        QVERIFY(ini(exe + ".ini").contains("\nbutton_layout=switch\n"));
        QVERIFY(!backend.setOption("buttons", "gamecube"));
        QVERIFY(backend.setOption("buttons", "xbox"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        // (b31: the desktop's language goes into [Display] too, at every start)
        const QString lang = QString::number(gameLanguageIndex(gameLanguageFor(QLocale())));
        QCOMPARE(ini(exe + ".ini"), QString("[Display]\nlanguage=%1\ndocked=1\n[Controls]\n; button_layout=xbox is the other one\nbutton_layout=xbox\nbutton_map=\n").arg(lang));
        backend.play(1);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(ini(exe2 + ".ini").contains("[Controls]\nbutton_layout=xbox\n"));
        QCOMPARE(Library::load(dir.path()).buttons, QString("xbox"));
    }

    // local multiplayer (recomp b25): one list of which controller is which player, kept by the shelf, written into every game's
    // ini at launch, and taken back when the pause menu's Players page changed it in a game
    void playersAreSharedByEveryGame()
    {
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(exe + ".ini", "[Controls]\nbutton_layout=switch\n");
        const QString launcher = dir.filePath("run-game");   // the game's pause menu swaps players 1 and 2
        write(launcher, "#!/bin/sh\nsed -i 's/^players=.*/players=bbbb-2|aaaa-1||/' \"$1.ini\"\n");
        QFile(launcher).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"runGame": "%1", "games": [{"id": "a", "title": "Alpha", "exe": "%2"}]})")
                                              .arg(launcher, exe).toUtf8());
        Backend backend(dir.path());
        const auto ini = [](const QString &p) { QFile f(p); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()); };
        QVERIFY(!backend.setPlayers("a b"));
        QVERIFY(!backend.setPlayers("a;b"));
        QVERIFY(!backend.setPlayers("a\nkey_map=x"));
        QVERIFY(backend.setPlayers("aaaa-1|bbbb-2||"));
        QCOMPARE(Library::load(dir.path()).players, QString("aaaa-1|bbbb-2||"));
        QCOMPARE(backend.options().value("players").toString(), QString("aaaa-1|bbbb-2||"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(ini(exe + ".ini").contains("\nplayers=bbbb-2|aaaa-1||"));   // written at launch, then changed by the game
        QCOMPARE(Library::load(dir.path()).players, QString("bbbb-2|aaaa-1||"));   // and taken back at its exit
        QVERIFY(backend.setPlayers(""));
        QVERIFY(!Library::load(dir.path()).players.size());
    }

    // the shelf names a controller exactly as the runtime does (backend_x11.c dev_id), or the players would not match
    void controllerIdsMatchTheRuntime()
    {
        QByteArray guid(16, 0);
        guid[0] = char(0x03);
        guid[4] = char(0x7e);
        guid[15] = char(0xff);
        QCOMPARE(Controls::deviceId(guid, ""), QString("030000007e0000000000000000000" "0ff"));
        QCOMPARE(Controls::deviceId(guid, "AB 12|x;y"), QString("030000007e00000000000000000000ff-AB_12_x_y"));
        QCOMPARE(Controls::deviceId(guid, QString(40, 'z')), QString("030000007e00000000000000000000ff-") + QString(24, 'z'));
        // every byte that is not a letter, digit, '.', ':' or '-' is '_' (players= only takes those), counted in UTF-8 bytes
        QCOMPARE(Controls::deviceId(guid, "a/b+c(1)"), QString("030000007e00000000000000000000ff-a_b_c_1_"));
        QCOMPARE(Controls::deviceId(guid, QString::fromUtf8("\xc3\xa9:7")), QString("030000007e00000000000000000000ff-__:7"));
    }

    // controller tuning (b24): the same text and rules as the runtime's pad_tune.h (tests/pad_tune_test.c there uses the same lines)
    void controllerTuningMatchesTheRuntime()
    {
        const QString t = "aa,30,21,120,100,2,0,50,150,1|bb,21,21,100,100,0,0,100,100,0|cc,99,-5,9999,1,7,9,500,0,9";
        const QVariantMap a = Controls::tuningValues(t, "aa");
        QCOMPARE(a.value("dzl").toInt(), 30);
        QCOMPARE(a.value("sensl").toInt(), 120);
        QCOMPARE(a.value("invl").toInt(), 2);
        QCOMPARE(a.value("rumble").toInt(), 50);
        QCOMPARE(a.value("gyro").toInt(), 150);
        QCOMPARE(a.value("ginv").toInt(), 1);
        const QVariantMap c = Controls::tuningValues(t, "cc");   // clamped as the runtime clamps
        QCOMPARE(c.value("dzl").toInt(), 50);
        QCOMPARE(c.value("dzr").toInt(), 0);
        QCOMPARE(c.value("sensl").toInt(), 200);
        QCOMPARE(c.value("sensr").toInt(), 50);
        QCOMPARE(c.value("invl").toInt(), 3);
        QCOMPARE(c.value("rumble").toInt(), 100);
        QCOMPARE(c.value("gyro").toInt(), 25);
        const QVariantMap none = Controls::tuningValues(t, "zz");   // not listed: the defaults
        QCOMPARE(none.value("dzl").toInt(), 21);
        QCOMPARE(none.value("sensr").toInt(), 100);
        QCOMPARE(none.value("rumble").toInt(), 100);
        // written back: defaults dropped, the same line as the runtime's pt_format
        QCOMPARE(Controls::tuningReplace(t, "zz", {}), QString("aa,30,21,120,100,2,0,50,150,1|cc,50,0,200,50,3,3,100,25,3"));
        QCOMPARE(Controls::tuningReplace("", "dd", {{"rumble", 0}}), QString("dd,21,21,100,100,0,0,0,100,0"));
        QCOMPARE(Controls::tuningReplace("dd,21,21,100,100,0,0,0,100,0", "dd", {{"rumble", 100}}), QString());
        QCOMPARE(Controls::tuningReplace("dd,40", "ee", {{"dzr", 30}}), QString("dd,40,21,100,100,0,0,100,100,0|ee,21,30,100,100,0,0,100,100,0"));
        QCOMPARE(Controls::tuningReplace("", "bad id", {{"dzl", 30}}), QString());
        // short entries keep defaults, junk is skipped, a later entry for the same id wins
        QCOMPARE(Controls::tuningReplace("dd,40|bad id,30|ee,x,30|dd,21,21,100,100,0,0,0,100,0||", "zz", {}),
                 QString("dd,21,21,100,100,0,0,0,100,0|ee,21,30,100,100,0,0,100,100,0"));
        // full: the oldest makes room
        QString full;
        for (int i = 0; i < 19; i++)
            full = Controls::tuningReplace(full, QString("id%1").arg(i), {{"gyro", 200}});
        QVERIFY(full.size() <= 999);
        QVERIFY(!full.endsWith('|'));
        QVERIFY(!full.contains("id0,") && !full.contains("id2,"));
    }

    // b30: last played first, never played after in games.json's order; "added" keeps games.json's order
    void shelfOrderLastPlayedFirst()
    {
        const QDateTime d1(QDate(2026, 12, 1), QTime(10, 0)), d2(QDate(2026, 12, 9), QTime(20, 0)), d3(QDate(2026, 12, 9), QTime(21, 0));
        const QVector<QDateTime> last{QDateTime(), d1, d3, QDateTime(), d2};
        QCOMPARE(shelfOrder(last, true), (QList<int>{2, 4, 1, 0, 3}));
        QCOMPARE(shelfOrder(last, false), (QList<int>{0, 1, 2, 3, 4}));
        QCOMPARE(shelfOrder({}, true), QList<int>());
        QCOMPARE(shelfOrder({QDateTime(), QDateTime()}, true), (QList<int>{0, 1}));
    }

    void controllerBindingsSwap()
    {
        // switch layout: A on the right button; binding A to the bottom one swaps it with B
        auto t = Bindings::padTable("switch", "");
        QCOMPARE(t["a"], QString("east"));
        QCOMPARE(t["b"], QString("south"));
        QString m = Bindings::padBind("switch", "", "a", "south");
        QCOMPARE(m, QString("east:b south:a"));
        t = Bindings::padTable("switch", m);
        QCOMPARE(t["a"], QString("south"));
        QCOMPARE(t["b"], QString("east"));
        // back to where it was: nothing left over
        QCOMPARE(Bindings::padBind("switch", m, "a", "east"), QString());
        // xbox layout: bottom is already A, so the same binding is no override at all
        QCOMPARE(Bindings::padBind("xbox", "", "a", "south"), QString());
        // shoulders and sticks swap the same way; every action stays on exactly one button
        m = Bindings::padBind("switch", "", "zr", "r");
        t = Bindings::padTable("switch", m);
        QCOMPARE(t["zr"], QString("r"));
        QCOMPARE(t["r"], QString("zr"));
        QSet<QString> used;
        for (const QString &a : Bindings::padActions())
            used.insert(t[a]);
        QCOMPARE(used.size(), 16);
        // unknown names change nothing
        QCOMPARE(Bindings::padBind("switch", m, "home", "south"), m);
    }

    void controllerExtraButtons()
    {
        // a back paddle adds a way to press A: the right face button keeps it, no swap
        QString m = Bindings::padBind("switch", "", "a", "paddle1");
        QCOMPARE(m, QString("paddle1:a"));
        QCOMPARE(Bindings::padTable("switch", m)["a"], QString("east"));
        QCOMPARE(Bindings::padExtraTable(m)["a"], QStringList({"paddle1"}));
        // a swap elsewhere keeps the paddle
        m = Bindings::padBind("switch", m, "zr", "r");
        QCOMPARE(m, QString("r:zr zr:r paddle1:a"));
        // the paddle moved to another action, then pressed again for it: gone
        m = Bindings::padBind("switch", m, "b", "paddle1");
        QCOMPARE(Bindings::padExtraTable(m)["b"], QStringList({"paddle1"}));
        QVERIFY(Bindings::padExtraTable(m)["a"].isEmpty());
        QCOMPARE(Bindings::padBind("switch", m, "b", "paddle1"), QString("r:zr zr:r"));
        // none and unknown extras
        QVERIFY(Bindings::padExtraTable("paddle2:x paddle2:none").isEmpty());
        QCOMPARE(Bindings::padBind("switch", "", "a", "paddle9"), QString());
    }

    void keyboardBindingsMove()
    {
        auto t = Bindings::keyTable("");   // the runtime's defaults
        QCOMPARE(t["a"], QStringList({"x", "space"}));
        QCOMPARE(t["ls_up"], QStringList({"w"}));
        // K is added to A (after A's other keys); K (right stick down before) leaves rs_down
        QString m = Bindings::keyBind(Bindings::keyDefault(), "a", "k");
        t = Bindings::keyTable(m);
        QCOMPARE(t["a"], QStringList({"x", "space", "k"}));
        QVERIFY(t["rs_down"].isEmpty());
        QCOMPARE(t["b"], QStringList({"z"}));
        QVERIFY(m.startsWith("x:a space:a k:a z:b "));   // after A's last key
        // a key the action already has is taken off; the others stay
        QCOMPARE(Bindings::keyTable(Bindings::keyBind(m, "a", "space"))["a"], QStringList({"x", "k"}));
        // a key moved from another action leaves it
        t = Bindings::keyTable(Bindings::keyBind(m, "b", "x"));
        QCOMPARE(t["a"], QStringList({"space", "k"}));
        QCOMPARE(t["b"], QStringList({"z", "x"}));
        // an action holds keyMaxPerAction keys at most: one more changes nothing, taking one off still works
        QString full = Bindings::keyBind(m, "a", "g");
        QCOMPARE(Bindings::keyTable(full)["a"].size(), Bindings::keyMaxPerAction());
        QCOMPARE(Bindings::keyBind(full, "a", "h"), full);
        QCOMPARE(Bindings::keyTable(Bindings::keyBind(full, "a", "g"))["a"], QStringList({"x", "space", "k"}));
        QCOMPARE(Bindings::keyBind("x:a", "zr", "Shift_L"), QString("x:a Shift_L:zr"));
        // Esc, F-keys and Super are never bound
        QCOMPARE(Bindings::keyBind(m, "b", "Escape"), m);
        QCOMPARE(Bindings::keyBind(m, "b", "F12"), m);
        QCOMPARE(Bindings::keyBind(m, "b", "Super_L"), m);
        QVERIFY(!Bindings::keyReserved("F"));
        // clearing leaves the action without a key, the rest untouched
        t = Bindings::keyTable(Bindings::keyClear(m, "minus"));
        QVERIFY(t["minus"].isEmpty());
        QCOMPARE(t["plus"], QStringList({"Return", "KP_Enter"}));
        QCOMPARE(Bindings::keyLabel("Return"), QString("Enter"));
        QCOMPARE(Bindings::keyLabel("x"), QString("X"));
        QCOMPARE(Bindings::keyLabel("Shift_L"), QString("Left Shift"));
    }

    void controlsGoIntoTheIni()
    {
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(exe + ".ini", "[Controls]\nbutton_layout=switch\nbutton_map=\nkey_map=\n[Graphics]\nrenderer=vulkan\n");
        write(dir.filePath("games.json"), QString(R"({"runGame": "/bin/true", "games": [{"id": "a", "title": "Alpha", "exe": "%1"}]})").arg(exe).toUtf8());
        Backend backend(dir.path());
        const auto ini = [](const QString &p) { QFile f(p); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()); };
        QVERIFY(!backend.controlMap().value("padCustom").toBool());
        QVERIFY(!backend.bindButton("a", "nowhere"));
        QVERIFY(backend.bindButton("a", "south"));
        QVERIFY(backend.bindKey("a", "k"));
        QVERIFY(!backend.bindKey("b", "Escape"));
        QVERIFY(backend.controlMap().value("padCustom").toBool());
        QVERIFY(backend.controlMap().value("keysCustom").toBool());
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        const QString text = ini(exe + ".ini");
        QVERIFY(text.contains("\nbutton_map=east:b south:a\n"));
        QVERIFY(text.contains("\nkey_map=x:a space:a k:a z:b "));   // K added to A's keys
        QVERIFY(text.contains("button_layout=switch\n"));   // the shelf chose no layout: left alone
        QVERIFY(text.contains("[Graphics]\nrenderer=vulkan\n"));   // left as it was (b31's language= comes after it: no [Display] here)
        // reset: written as empty (the runtime's defaults), and saved
        QVERIFY(backend.resetControls("pad"));
        QVERIFY(backend.resetControls("keys"));
        QVERIFY(!backend.resetControls("mouse"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(ini(exe + ".ini").contains("\nbutton_map=\nkey_map=\n"));
        const Library l = Library::load(dir.path());
        QVERIFY(l.hasButtonMap && l.buttonMap.isEmpty() && l.hasKeyMap && l.keyMap.isEmpty());
    }

    void controlsApplyOnlyWhenAsked()
    {
        QTemporaryDir dir;
        write(dir.filePath("games.json"), R"({"runGame": "/bin/true", "games": []})");
        Backend backend(dir.path());
        // previews change nothing on disk
        const QString pad = backend.padRebind("", "a", "south");
        const QString keys = backend.keyRebind("", "b", "Shift_L");
        QVERIFY(backend.controlTable(pad, keys).value("padCustom").toBool());
        QVERIFY(!backend.controlMap().value("padCustom").toBool());
        QVERIFY(!Library::load(dir.path()).hasButtonMap);
        // Apply saves both
        QVERIFY(backend.saveControls(pad, keys));
        Library l = Library::load(dir.path());
        QCOMPARE(l.buttonMap, pad);
        QVERIFY(l.keyMap.contains("Shift_L:b"));
        QVERIFY(backend.controlMap().value("keysCustom").toBool());
        // a reset applied is stored as empty: the runtime's own defaults, nothing left in the ini
        QVERIFY(backend.saveControls("", Bindings::keyDefault()));
        l = Library::load(dir.path());
        QVERIFY(l.buttonMap.isEmpty() && l.keyMap.isEmpty());
        QVERIFY(!backend.controlMap().value("padCustom").toBool());
        QVERIFY(!backend.controlMap().value("keysCustom").toBool());
    }

    void aGameCanHaveItsOwnControls()
    {
        QTemporaryDir dir;
        QStringList exes;
        for (const char *n : {"Alpha", "Beta"}) {
            const QString exe = dir.filePath(n);
            write(exe, "");
            QFile(exe).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            write(exe + ".ini", "[Controls]\nbutton_layout=switch\n[Graphics]\nrenderer=vulkan\n");
            exes << exe;
        }
        write(dir.filePath("games.json"), QString(R"({"runGame": "/bin/true", "games": [{"id": "a", "title": "Alpha", "exe": "%1"},
                                                    {"id": "b", "title": "Beta", "exe": "%2"}]})").arg(exes[0], exes[1]).toUtf8());
        Backend backend(dir.path());
        const auto ini = [](const QString &p) { QFile f(p); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()); };
        // the shelf's set for every game; Alpha gets its own
        QVERIFY(backend.saveControls(backend.padRebind("", "a", "south"), ""));
        QVERIFY(!backend.gameControlMap(0).value("own").toBool());
        QCOMPARE(backend.gameControlMap(0).value("buttonMap").toString(), backend.controlMap().value("buttonMap").toString());
        QVERIFY(backend.saveGameControls(0, backend.padRebind("", "x", "west"), backend.keyRebind("", "a", "k")));
        QVERIFY(!backend.saveGameControls(7, "", ""));
        QVERIFY(backend.gameControlMap(0).value("own").toBool());
        QVERIFY(!backend.gameControlMap(1).value("own").toBool());
        QCOMPARE(backend.gameOwnControls(), QVariantList({true, false}));
        // kept in games.json, and each game gets its own set at Play
        const Library l = Library::load(dir.path());
        QVERIFY(l.games[0].ownControls && !l.games[1].ownControls);
        QVERIFY(l.games[0].keyMap.contains("k:a"));
        backend.play(0);
        QTRY_VERIFY(!backend.busy());
        backend.play(1);
        QTRY_VERIFY(!backend.busy());
        QVERIFY(ini(exes[0] + ".ini").contains("\nbutton_map=north:y west:x\n"));
        QVERIFY(ini(exes[0] + ".ini").contains("\nkey_map=x:a space:a z:b") == false);
        QVERIFY(ini(exes[0] + ".ini").contains("k:a"));
        QVERIFY(ini(exes[1] + ".ini").contains("\nbutton_map=east:b south:a\n"));
        QVERIFY(ini(exes[1] + ".ini").contains("\nkey_map=\n"));   // the shelf's keys: the defaults
        // back to the shelf's: saved, and Alpha's ini says the shelf's at once (no keys of its own left behind)
        QVERIFY(backend.clearGameControls(0));
        QVERIFY(!Library::load(dir.path()).games[0].ownControls);
        QVERIFY(ini(exes[0] + ".ini").contains("\nbutton_map=east:b south:a\n"));
        QVERIFY(ini(exes[0] + ".ini").contains("\nkey_map=\n"));
        QVERIFY(ini(exes[0] + ".ini").contains("[Graphics]\nrenderer=vulkan\n"));
    }

    void keyNamesComeFromTheKeymap()
    {
        Controls c;
        // evdev scan codes + 8 (what Qt gives as nativeScanCode): the unshifted level of the system layout
        QCOMPARE(c.keyName(9), QString("Escape"));
        QCOMPARE(c.keyName(65), QString("space"));
        QCOMPARE(c.keyName(36), QString("Return"));
        QCOMPARE(c.keyName(50), QString("Shift_L"));
    }

    void recompilerPathsComeFromPathsEnv()
    {
        // tools/swrpaths.py's rules: environment, then ~/.config/switchrecomp/paths.env, else the old defaults
        const QByteArray oldCfg = qgetenv("XDG_CONFIG_HOME"), oldRepo = qgetenv("SWR_REPO"), oldGames = qgetenv("SWR_GAMES");
        qunsetenv("SWR_REPO"); qunsetenv("SWR_GAMES");
        QTemporaryDir cfg;
        qputenv("XDG_CONFIG_HOME", cfg.path().toUtf8());
        QCOMPARE(recompRepo(), QDir::homePath() + "/Projects/gameshelf-recomp");
        QCOMPARE(recompGames(), QDir::homePath() + "/Games/Game Shelf");
        QDir().mkpath(cfg.filePath("switchrecomp"));
        write(cfg.filePath("switchrecomp/paths.env"), "# mine\nSWR_REPO=~/src/recomp   # a note\nSWR_GAMES=\"/data/games\"\n");
        QCOMPARE(recompRepo(), QDir::homePath() + "/src/recomp");
        QCOMPARE(recompGames(), QString("/data/games"));
        qputenv("SWR_REPO", "/opt/recomp");
        QCOMPARE(recompRepo(), QString("/opt/recomp"));
        if (oldCfg.isNull()) qunsetenv("XDG_CONFIG_HOME"); else qputenv("XDG_CONFIG_HOME", oldCfg);
        if (oldRepo.isNull()) qunsetenv("SWR_REPO"); else qputenv("SWR_REPO", oldRepo);
        if (oldGames.isNull()) qunsetenv("SWR_GAMES"); else qputenv("SWR_GAMES", oldGames);
    }

    void gameShelfFolderIsAskedAtTheFirstRun()
    {
        // b47 (2026-12-15): on a PC with nothing from before, nothing is made until the folder step is passed; the person
        // may pick another place; a folder of a separate install is never taken; a folder that went missing is told apart
        const char *names[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "SWR_ROOT", "SWR_GAMES", "SWR_INSTALL"};
        QByteArray old[7];
        for (int i = 0; i < 7; ++i) old[i] = qgetenv(names[i]);
        QTemporaryDir dir;
        qputenv("HOME", dir.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        qputenv("XDG_STATE_HOME", dir.filePath("state").toUtf8());
        qunsetenv("SWR_ROOT"); qunsetenv("SWR_GAMES"); qunsetenv("SWR_INSTALL");
        const QString def = dir.filePath("Games/Game Shelf");
        QVERIFY(ShelfRoot::fresh());
        QCOMPARE(ShelfRoot::missing(), QString());
        QCOMPARE(ShelfRoot::find().root, def);
        {
            Backend backend(def + "/Shelf");
            backend.beginFolderChoice(def, QString());
            QVERIFY(backend.shelfFolderPending());
            QCOMPARE(backend.shelfFolder(), QString());
            QVERIFY(!QFileInfo::exists(dir.filePath("Games")));   // nothing made by starting
            // a place with other things in it: a folder of its own inside
            QDir().mkpath(dir.filePath("Big Drive"));
            write(dir.filePath("Big Drive/holiday.jpg"), "x");
            QCOMPARE(backend.chooseShelfFolder(dir.filePath("Big Drive")), QString());
            QCOMPARE(backend.shelfFolderChoice(), dir.filePath("Big Drive/Game Shelf"));
            QVERIFY(!QFileInfo::exists(dir.filePath("Big Drive/Game Shelf")));   // nothing made by choosing
            // a drive that can't hold links (here: the SD card, when it is in and formatted exFAT) is refused in plain words
            QCOMPARE(ShelfRoot::driveProblem(dir.filePath("nowhere/yet")), 0);
            QVERIFY(QDir(dir.path()).entryList({".gameshelf-probe*"}, QDir::AllEntries | QDir::Hidden | QDir::System).isEmpty());
            if (!qEnvironmentVariable("NO_LINKS_DRIVE").isEmpty()) {
                const QString sd = qEnvironmentVariable("NO_LINKS_DRIVE");
                QCOMPARE(ShelfRoot::driveProblem(sd + "/x/Game Shelf"), 1);
                QVERIFY(backend.chooseShelfFolder(sd).contains("links"));
                QCOMPARE(backend.shelfFolderChoice(), dir.filePath("Big Drive/Game Shelf"));
                QVERIFY(QDir(sd).entryList({".gameshelf-probe*"}, QDir::AllEntries | QDir::Hidden | QDir::System).isEmpty());
            }
            // a separate install's folder is refused, and the choice stays
            QDir().mkpath(dir.filePath("Theirs/System"));
            write(dir.filePath("Theirs/layout"), "2\n");
            write(dir.filePath("Theirs/System/separate"), "theirs\n");
            QVERIFY(!backend.chooseShelfFolder(dir.filePath("Theirs")).isEmpty());
            QCOMPARE(backend.shelfFolderChoice(), dir.filePath("Big Drive/Game Shelf"));
            // Next on the folder step: made, named in the config, and the shelf's own from then on
            const QString root = dir.filePath("Big Drive/Game Shelf");
            QCOMPARE(backend.confirmShelfFolder(), QString());
            QVERIFY(!backend.shelfFolderPending());
            QCOMPARE(backend.shelfFolder(), root);
            QVERIFY(ShelfRoot::isGameShelfFolder(root));
            QCOMPARE(ShelfRoot::recordedLocation(root), root);
            QCOMPARE(ShelfRoot::find().root, root);
            QCOMPARE(ShelfRoot::find().layout, 2);
            QVERIFY(!QFileInfo::exists(def));
            QVERIFY(backend.setOption("memory", "lean"));
            QVERIFY(QFileInfo::exists(root + "/Shelf/games.json"));
            QVERIFY(!ShelfRoot::fresh());
            // the folder goes missing (moved, or its drive is away): told apart from a fresh PC
            QVERIFY(QDir(dir.filePath("Big Drive")).rename("Game Shelf", "Moved Shelf"));
            QCOMPARE(ShelfRoot::missing(), root);
        }
        {
            // found again: chosen where it is now, and used as it is (python puts the paths right; none are held here)
            const QString moved = dir.filePath("Big Drive/Moved Shelf");
            Backend backend(dir.filePath("Big Drive/Game Shelf/Shelf"));
            backend.beginFolderChoice(dir.filePath("Big Drive/Game Shelf"), dir.filePath("Big Drive/Game Shelf"));
            QCOMPARE(backend.shelfFolderMissing(), dir.filePath("Big Drive/Game Shelf"));
            QCOMPARE(backend.chooseShelfFolder(moved), QString());
            QCOMPARE(backend.shelfFolderChoice(), moved);   // a Game Shelf folder: used itself, no folder inside it
            QVERIFY(!backend.shelfFolderNote().isEmpty());
            write(moved + "/System/location", (moved + "\n").toUtf8());   // as tools/move_root.py adopt leaves it
            QCOMPARE(backend.confirmShelfFolder(), QString());
            QCOMPARE(ShelfRoot::find().root, moved);
            QCOMPARE(backend.options().value("memory").toString(), QString("lean"));   // its settings are back
            QCOMPARE(ShelfRoot::missing(), QString());
        }
        {
            // a change made before the folder step was passed takes the folder as shown (here: the default)
            QFile::remove(dir.filePath("config/switchrecomp/paths.env"));
            QVERIFY(ShelfRoot::fresh());
            Backend backend(def + "/Shelf");
            backend.beginFolderChoice(def, QString());
            QVERIFY(backend.setOption("memory", "full"));
            QVERIFY(!backend.shelfFolderPending());
            QVERIFY(ShelfRoot::isGameShelfFolder(def));
            // and that default folder, once a separate install claims it, is no longer this install's
            write(def + "/System/separate", "theirs\n");
            QCOMPARE(ShelfRoot::find().layout, 1);
            QVERIFY(ShelfRoot::find().claimed);
            QVERIFY(!ShelfRoot::fresh());
        }
        for (int i = 0; i < 7; ++i)
            old[i].isNull() ? qunsetenv(names[i]) : qputenv(names[i], old[i]);
    }

    void firstPlayPicturesForAGameWithNone()
    {
        // 2026-12-15: a release ships no pictures, so a game with none gets its background and cover from its own first play
        const auto readJson = [](const QString &p) { QFile f(p); f.open(QIODevice::ReadOnly); return QJsonDocument::fromJson(f.readAll()).object(); };
        QTemporaryDir dir;
        QImage black(640, 360, QImage::Format_RGB32); black.fill(Qt::black);
        QImage logo = black;   // a small logo on black: a publisher's opening screen
        { QPainter p(&logo); p.fillRect(280, 160, 80, 40, Qt::white); }
        QImage scene(640, 360, QImage::Format_RGB32);
        for (int y = 0; y < 360; y++)
            for (int x = 0; x < 640; x++)
                scene.setPixel(x, y, qRgb(40 + (x * 180) / 640, 60 + (y * 150) / 360, ((x / 40 + y / 40) % 2) ? 200 : 90));
        QVERIFY(black.save(dir.filePath("0.png")) && logo.save(dir.filePath("1.png")) && scene.save(dir.filePath("2.png")));
        QCOMPARE(Backend::autoArtScore(dir.filePath("0.png")), 0.0);
        QCOMPARE(Backend::autoArtScore(dir.filePath("1.png")), 0.0);
        QCOMPARE(Backend::autoArtScore(dir.filePath("missing.png")), 0.0);
        QVERIFY(Backend::autoArtScore(dir.filePath("2.png")) > 28);
        if (qEnvironmentVariableIsSet("ART_SAMPLE")) {   // a real screenshot, to look at the cover it makes
            const QStringList in = qEnvironmentVariable("ART_SAMPLE").split('|');
            qInfo("score %.1f", Backend::autoArtScore(in[0]));
            Backend::autoCover(QImage(in[0]), in[1]).save(in[2]);
        }
        const QImage cover = Backend::autoCover(scene, "A Game With A Fairly Long Name: The Second One");
        QCOMPARE(cover.size(), QSize(1000, 1620));
        QVERIFY(qGray(cover.pixel(500, 520)) > 60);     // the whole picture across the upper part
        QVERIFY(qGray(cover.pixel(990, 1610)) < 40);    // darkened at the bottom, where the title is

        const QString data = dir.filePath("shelf");
        QDir().mkpath(data);
        QDir().mkpath(data + "/art");
        QVERIFY(scene.save(data + "/art/mine.jpg"));
        write(data + "/games.json", R"({"games":[{"id":"plain","title":"Plain Game","exe":"/nonexistent/plain/Plain"},
                                               {"id":"mine","title":"Mine","exe":"/nonexistent/mine/Mine","cover":"art/mine.jpg"}]})");
        Backend backend(data);
        QCOMPARE(backend.games().size(), 2);
        // only dark screens: nothing is set
        QVERIFY(!backend.applyAutoArt(0, {dir.filePath("0.png"), dir.filePath("1.png")}));
        QVERIFY(!readJson(data + "/games.json").value("games").toArray()[0].toObject().contains("cover"));
        // the liveliest one becomes background and cover
        QVERIFY(backend.applyAutoArt(0, {dir.filePath("0.png"), dir.filePath("2.png"), dir.filePath("1.png")}));
        const QJsonObject g = readJson(data + "/games.json").value("games").toArray()[0].toObject();
        QVERIFY(QFileInfo(data + "/" + g.value("cover").toString()).isFile());
        QVERIFY(QFileInfo(data + "/" + g.value("screenshot").toString()).isFile());
        QCOMPARE(QImage(data + "/" + g.value("cover").toString()).size(), QSize(1000, 1620));
        QCOMPARE(QImage(data + "/" + g.value("label").toString()).size(), QSize(1000, 1040));   // the cartridge's own, nearly square
        // never over a picture that is set: not again for this game, not for one with the person's cover
        QVERIFY(!backend.applyAutoArt(0, {dir.filePath("2.png")}));
        QVERIFY(!backend.applyAutoArt(1, {dir.filePath("2.png")}));
    }

    void separateInstallSharesNothing()
    {
        // 2026-12-15 (tools/swrpaths.py holds the same rule): SWR_INSTALL names a second install on a PC that already has one.
        // Its root is made in the one-folder layout whatever the PC holds, and the usual config and shelf list are not read
        const char *names[] = {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "SWR_ROOT", "SWR_GAMES", "SWR_INSTALL"};
        QByteArray old[6];
        for (int i = 0; i < 6; ++i) old[i] = qgetenv(names[i]);
        QTemporaryDir dir;
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        qputenv("XDG_STATE_HOME", dir.filePath("state").toUtf8());
        qunsetenv("SWR_GAMES");
        qputenv("SWR_ROOT", dir.filePath("Other Root").toUtf8());
        QDir().mkpath(dir.filePath("data/gameshelf"));
        write(dir.filePath("data/gameshelf/games.json"), "{}");
        QDir().mkpath(dir.filePath("config/switchrecomp"));
        write(dir.filePath("config/switchrecomp/paths.env"), "SWR_GAMES=\"/data/games\"\n");
        const QString root = dir.filePath("Release");
        QDir().mkpath(root + "/Program");   // not empty: the release's own program may be inside
        qputenv("SWR_INSTALL", root.toUtf8());
        QCOMPARE(separateInstall(), root);
        QCOMPARE(ShelfRoot::find().shelf, root + "/Shelf");   // its own folders even before the root is made
        QVERIFY(!QFileInfo::exists(root + "/layout"));
        const ShelfRoot r = ShelfRoot::findOrMake();
        QCOMPARE(r.layout, 2);
        QCOMPARE(r.root, root);
        QCOMPARE(r.games, root + "/Games");
        QCOMPARE(r.shelf, root + "/Shelf");
        QCOMPARE(r.state, root + "/System/Add Game");
        QCOMPARE(recompConfigPath(), root + "/System/paths.env");
        QCOMPARE(setRecompPath("SWR_GAMES", "/big/disk"), QString());
        QCOMPARE(ShelfRoot::find().games, QString("/big/disk"));
        QFile usual(dir.filePath("config/switchrecomp/paths.env"));
        QVERIFY(usual.open(QIODevice::ReadOnly));
        QCOMPARE(usual.readAll(), QByteArray("SWR_GAMES=\"/data/games\"\n"));
        QVERIFY(!QFileInfo::exists(dir.filePath("Other Root")));
        qunsetenv("SWR_INSTALL");
        QCOMPARE(separateInstall(), QString());
        QCOMPARE(ShelfRoot::findOrMake().layout, 1);
        for (int i = 0; i < 6; ++i)
            old[i].isNull() ? qunsetenv(names[i]) : qputenv(names[i], old[i]);
    }

    void oneFolderInstall()
    {
        // b45 (tools/swrpaths.py and tools/gamepaths.py hold the same rules): a PC with nothing from before gets the one-folder
        // root; an install from before keeps its folders; a game is in the new layout only with its marker
        const char *names[] = {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "SWR_ROOT", "SWR_GAMES"};
        QByteArray old[5];
        for (int i = 0; i < 5; ++i) old[i] = qgetenv(names[i]);
        QTemporaryDir dir;
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        qputenv("XDG_STATE_HOME", dir.filePath("state").toUtf8());
        qunsetenv("SWR_GAMES");
        // an install from before: its list is there, so nothing is made and every path is the old one
        const QString oldRoot = dir.filePath("Old Root");
        qputenv("SWR_ROOT", oldRoot.toUtf8());
        QDir().mkpath(dir.filePath("data/gameshelf"));
        write(dir.filePath("data/gameshelf/games.json"), "{}");
        ShelfRoot r = ShelfRoot::findOrMake();
        QCOMPARE(r.layout, 1);
        QVERIFY(!QFileInfo::exists(oldRoot));
        QCOMPARE(r.shelf, dir.filePath("data/gameshelf"));
        QCOMPARE(r.state, dir.filePath("state/gameshelf"));
        QCOMPARE(r.games, QDir::homePath() + "/Games/Game Shelf");
        QCOMPARE(artFolderName(r.shelf), QString("art"));
        QFile::remove(dir.filePath("data/gameshelf/games.json"));
        // a root folder with something in it is not taken over
        QDir().mkpath(oldRoot + "/mkw");
        QCOMPARE(ShelfRoot::findOrMake().layout, 1);
        // a fresh PC: made, with its marker, and used from then on
        const QString root = dir.filePath("Game Shelf");
        qputenv("SWR_ROOT", root.toUtf8());
        QCOMPARE(ShelfRoot::find().layout, 1);
        r = ShelfRoot::findOrMake();
        QCOMPARE(r.layout, 2);
        QCOMPARE(r.games, root + "/Games");
        QCOMPARE(r.shelf, root + "/Shelf");
        QCOMPARE(r.backups, root + "/Shelf/Backups");
        QCOMPARE(r.state, root + "/System/Add Game");
        for (const char *d : {"/Games", "/Shelf/Covers", "/Shelf/Backups", "/System/Translators", "/System/Add Game", "/System/Cache"})
            QVERIFY2(QFileInfo(root + d).isDir(), d);
        QCOMPARE(artFolderName(r.shelf), QString("Covers"));
        QCOMPARE(recompGames(), root + "/Games");
        // the games folder named in paths.env still wins (another drive)
        QDir().mkpath(dir.filePath("config/switchrecomp"));
        write(dir.filePath("config/switchrecomp/paths.env"), "SWR_GAMES=\"/data/games\"\n");
        QCOMPARE(ShelfRoot::find().games, QString("/data/games"));
        QCOMPARE(ShelfRoot::find().shelf, root + "/Shelf");

        // one game's files, old layout
        const QString e1 = dir.filePath("games/mkw/MKW");
        GamePaths p = GamePaths::of(e1);
        QCOMPARE(p.layout, 1);
        QCOMPARE(p.ini, e1 + ".ini");
        QCOMPARE(p.env, e1 + ".env");
        QCOMPARE(p.log, e1 + ".log");
        QCOMPARE(p.logs, dir.filePath("games/mkw"));
        QCOMPARE(p.snapshots, e1 + "_data/save-snapshots");
        QCOMPARE(p.screenshots, dir.filePath("games/mkw/captures"));
        QCOMPARE(p.prepareProgress, e1 + "_nvn/prepare-progress.json");
        // a folder named Game without the marker is still the old layout; with it, the new one
        const QString g = root + "/Games/Mario Kart World", e2 = g + "/Game/MKW";
        QDir().mkpath(g + "/Game");
        QCOMPARE(GamePaths::of(e2).layout, 1);
        write(g + "/Game/layout", "2\n");
        p = GamePaths::of(e2);
        QCOMPARE(p.layout, 2);
        QCOMPARE(p.root, g);
        QCOMPARE(p.ini, g + "/Settings/MKW.ini");
        QCOMPARE(p.env, g + "/Settings/MKW.env");
        QCOMPARE(p.log, g + "/Logs/MKW.log");
        QCOMPARE(p.snapshots, g + "/Saves/Earlier saves");
        QCOMPARE(p.screenshots, g + "/Screenshots");
        QCOMPARE(p.prepareProgress, g + "/Prepared graphics/prepare-progress.json");
        for (int i = 0; i < 5; ++i) { if (old[i].isNull()) qunsetenv(names[i]); else qputenv(names[i], old[i]); }
    }

    void earlierSavesCanBePutBack()
    {
        // the real tool (gameshelf-recomp/tools/prelaunch.py), on a game in a temporary folder
        const QString tool = recompRepo() + "/tools/addgame.py";
        if (!QFileInfo::exists(tool))
            QSKIP("the recompiler (gameshelf-recomp) is not on this PC");
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        QDir().mkpath(exe + "_data/save/user");
        QDir().mkpath(exe + "_data/save-snapshots/20261101-100000/user");
        write(exe + "_data/save/user/slot.bin", "now");
        write(exe + "_data/save-snapshots/20261101-100000/user/slot.bin", "before");
        write(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": [{"id": "a", "title": "Alpha", "exe": "%2"}]})").arg(tool, exe).toUtf8());
        Backend backend(dir.path());
        QVariantList saves = backend.listSaves(0);
        QCOMPARE(saves.size(), 1);
        QCOMPARE(saves[0].toMap().value("name").toString(), QString("20261101-100000"));
        QVERIFY(!saves[0].toMap().value("current").toBool());
        QVERIFY(!backend.restoreSave(0, "20990101-000000").isEmpty());   // no such snapshot
        QCOMPARE(backend.restoreSave(0, "20261101-100000"), QString());
        QFile slot(exe + "_data/save/user/slot.bin");
        QVERIFY(slot.open(QIODevice::ReadOnly));
        QCOMPARE(slot.readAll(), QByteArray("before"));
        saves = backend.listSaves(0);   // the save it replaced is a snapshot now, and the restored one is current
        QCOMPARE(saves.size(), 2);
        bool keptNow = false;
        for (const QVariant &s : saves) {
            QFile f(exe + "_data/save-snapshots/" + s.toMap().value("name").toString() + "/user/slot.bin");
            if (f.open(QIODevice::ReadOnly) && f.readAll() == "now")
                keptNow = true;
        }
        QVERIFY(keptNow);
    }

    void installsOnlyWhatTheCheckListedWithItsCommand()
    {
        // 2026-12-02: installPackages runs <pkexec> <argv> <packages>, and only packages the last report lists for something
        // missing, only with one of the four fixed command forms. A fake pkexec records what it was asked to run.
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("tools"));
        write(dir.filePath("tools/addgame.py"), "");
        write(dir.filePath("tools/setup_check.py"), "");
        const QString pkexec = dir.filePath("bin/pkexec");
        QDir().mkpath(dir.filePath("bin"));
        write(pkexec, "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$(dirname \"$0\")/ran\"\nexit $(cat \"$(dirname \"$0\")/code\")\n");
        QFile::setPermissions(pkexec, QFile::permissions(pkexec) | QFileDevice::ExeOwner);
        const QString fake = dir.filePath("fakepy");
        write(fake, "#!/bin/sh\ncat \"$(dirname \"$0\")/out.json\"\nexit 1\n");
        QFile::setPermissions(fake, QFile::permissions(fake) | QFileDevice::ExeOwner);
        const QString resolver = dir.filePath("tools/swr-python");
        write(resolver, QString("#!/bin/sh\necho '%1'\n").arg(fake).toUtf8());
        QFile::setPermissions(resolver, QFile::permissions(resolver) | QFileDevice::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": []})").arg(dir.filePath("tools/addgame.py")).toUtf8());
        auto report = [&](const QString &argv) {
            write(dir.filePath("out.json"), QString(R"({"ok": false, "installer": {"manager": "pacman", "pkexec": "%1", "argv": %2},
                "checks": [{"id": "spirv", "state": "missing", "packages": ["spirv-tools"]},
                           {"id": "extras", "state": "warn", "packages": ["zenity", "libnotify"]},
                           {"id": "compiler", "state": "ok", "packages": ["gcc"]}]})").arg(pkexec, argv).toUtf8());
        };
        const QString good = R"(["/usr/bin/pacman", "-S", "--needed", "--noconfirm"])";
        report(good);
        write(dir.filePath("bin/code"), "0");
        Backend backend(dir.path());
        backend.checkSetup();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.checkingSetup(), 10000);
        // refused: a name the report doesn't list, one listed only for something that is fine, anything not a plain name
        QVERIFY(!backend.installPackages({"firefox"}).isEmpty());
        QVERIFY(!backend.installPackages({"gcc"}).isEmpty());
        QVERIFY(!backend.installPackages({"spirv-tools; rm"}).isEmpty());
        QVERIFY(!backend.installPackages({}).isEmpty());
        QVERIFY(!QFile::exists(dir.filePath("bin/ran")));
        // allowed: what it ran, exactly
        QCOMPARE(backend.installPackages({"spirv-tools", "zenity", "spirv-tools"}), QString());
        QVERIFY(backend.installing());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.installing(), 10000);
        QFile ran(dir.filePath("bin/ran"));
        QVERIFY(ran.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(ran.readAll()).trimmed().split('\n'),
                 QStringList({"/usr/bin/pacman", "-S", "--needed", "--noconfirm", "spirv-tools", "zenity"}));
        QVERIFY(backend.installResult().value("ok").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.checkingSetup(), 10000);   // it looks again afterwards
        // the password prompt closed: said so, nothing claimed
        write(dir.filePath("bin/code"), "126");
        QCOMPARE(backend.installPackages({"spirv-tools"}), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.installing(), 10000);
        QVERIFY(!backend.installResult().value("ok").toBool());
        QVERIFY(backend.installResult().value("message").toString().contains("password"));
        QTRY_VERIFY_WITH_TIMEOUT(!backend.checkingSetup(), 10000);
        // a command that isn't one of the fixed forms is refused, whatever it names
        QFile::remove(dir.filePath("bin/ran"));
        for (const QString &bad : {QString(R"(["/usr/bin/pacman", "-Syu"])"), QString(R"(["/bin/sh", "-c"])"),
                                   QString(R"(["pacman", "-S", "--needed", "--noconfirm"])")}) {
            report(bad);
            backend.checkSetup();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.checkingSetup(), 10000);
            QVERIFY2(!backend.installPackages({"spirv-tools"}).isEmpty(), qPrintable(bad));
        }
        QVERIFY(!QFile::exists(dir.filePath("bin/ran")));
    }

    void gamesFolderIsThePersonsChoice()
    {
        // 2026-12-02: setBuildsFolder writes SWR_GAMES to paths.env (the Python tools read the same file), keeps the other lines
        // and a .bak, and refuses folders that can't work
        QTemporaryDir dir;
        const QByteArray oldConfig = qgetenv("XDG_CONFIG_HOME"), oldGames = qgetenv("SWR_GAMES");
        qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        qunsetenv("SWR_GAMES");
        const QString env = dir.filePath("config/switchrecomp/paths.env");
        QDir().mkpath(QFileInfo(env).path());
        write(env, "# mine\nSWR_REPO=\"/somewhere\"\nSWR_GAMES=\"/old\"\nSWR_GAMES=\"/older\"\n");
        Backend backend(dir.path());
        const QString chosen = dir.filePath("My Games/Game Shelf");   // not there yet, with spaces: fine, Add Game makes it
        QCOMPARE(backend.setBuildsFolder(QUrl::fromLocalFile(chosen).toString()), QString());
        QCOMPARE(backend.buildsFolder(), chosen);
        QFile f(env);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(f.readAll()), QString("# mine\nSWR_REPO=\"/somewhere\"\nSWR_GAMES=\"%1\"\n").arg(chosen));
        QVERIFY(QFile::exists(env + ".bak"));
        // refused: quotes or " #" (paths.env can't hold them), home itself, the root, inside the repository, not writable
        QDir().mkpath(dir.filePath("quo\"te"));
        QVERIFY(!backend.setBuildsFolder(dir.filePath("quo\"te")).isEmpty());
        QVERIFY(!backend.setBuildsFolder(dir.filePath("a #b")).isEmpty());
        QVERIFY(!backend.setBuildsFolder(QDir::homePath()).isEmpty());
        QVERIFY(!backend.setBuildsFolder("/").isEmpty());
        QVERIFY(!backend.setBuildsFolder(recompRepo() + "/games").isEmpty());
        QVERIFY(!backend.setBuildsFolder("/proc/nope").isEmpty());
        QVERIFY(!backend.setBuildsFolder("relative/path").isEmpty());
        QCOMPARE(backend.buildsFolder(), chosen);   // nothing changed by those
        // set from outside: left alone
        qputenv("SWR_GAMES", "/from/env");
        QVERIFY(backend.buildsFolderFixed());
        QVERIFY(!backend.setBuildsFolder(dir.filePath("other")).isEmpty());
        qunsetenv("SWR_GAMES");
        // no paths.env at all: made, with just the line
        QFile::remove(env);
        QCOMPARE(backend.setBuildsFolder(dir.filePath("fresh")), QString());
        QCOMPARE(backend.buildsFolder(), dir.filePath("fresh"));
        if (oldGames.isEmpty()) qunsetenv("SWR_GAMES"); else qputenv("SWR_GAMES", oldGames);
        if (oldConfig.isEmpty()) qunsetenv("XDG_CONFIG_HOME"); else qputenv("XDG_CONFIG_HOME", oldConfig);
    }

    void anAddStoppedWhilePreparingIsDone()
    {
        // 2026-12-03: an add's last step (shaders, textures) runs with the game on the shelf already; stopped there (Play, Stop for
        // now, the session ending) the add is done, not failed: the background catch-up finishes the preparation later
        QTemporaryDir dir;
        write(dir.filePath("games.json"), R"({"runGame": "/bin/true", "games": []})");
        const QByteArray oldState = qgetenv("XDG_STATE_HOME");
        qputenv("XDG_STATE_HOME", dir.filePath("state").toUtf8());
        QProcess gone;   // the add's process, finished
        gone.start("/bin/sleep", {"0.1"});
        QVERIFY(gone.waitForStarted());
        const qint64 pid = gone.processId();
        QVERIFY(gone.waitForFinished());
        QDir().mkpath(dir.filePath("state/gameshelf"));
        write(dir.filePath("state/gameshelf/addgame.json"),
              QString(R"({"state": "preparing", "pid": %1, "title": "Alpha", "step": "prepare", "percent": 40})").arg(pid).toUtf8());
        {
            Backend backend(dir.path());
            QVERIFY(backend.adding());
            QTRY_VERIFY_WITH_TIMEOUT(!backend.adding(), 3000);
            QCOMPARE(backend.addStatus().value("state").toString(), QString("done"));
            QVERIFY(backend.addStatus().value("message").toString().contains("background"));
        }
        if (oldState.isNull()) qunsetenv("XDG_STATE_HOME"); else qputenv("XDG_STATE_HOME", oldState);
    }

    void aGameBeingGotReadyShowsItsProgress()
    {
        // 2026-12-03: prepare_game's <exe>_nvn/prepare-progress.json, shown under the game while its process lives and there is
        // real work; a game only being checked, or a stopped preparation, shows nothing
        QTemporaryDir dir;
        const QString exe = dir.filePath("Alpha");
        write(dir.filePath("games.json"), QString(R"({"runGame": "/bin/true", "games": [{"id": "a", "title": "Alpha", "exe": "%1"}]})").arg(exe).toUtf8());
        QDir().mkpath(exe + "_nvn");
        const auto progress = [&](qint64 pid, bool working) {
            write(exe + "_nvn/prepare-progress.json", QString(R"({"pid": %1, "updated": %2, "percent": 42.5, "detail": "Translating the shaders", "working": %3})")
                  .arg(pid).arg(QDateTime::currentSecsSinceEpoch()).arg(working ? "true" : "false").toUtf8());
        };
        Backend backend(dir.path());
        QVERIFY(backend.preparing(0).isEmpty());   // no file
        progress(QCoreApplication::applicationPid(), true);
        QCOMPARE(backend.preparing(0).value("percent").toDouble(), 42.5);
        QCOMPARE(backend.preparing(0).value("detail").toString(), QString("Translating the shaders"));
        progress(QCoreApplication::applicationPid(), false);
        QVERIFY(backend.preparing(0).isEmpty());   // only checking
        QProcess gone;
        gone.start("/bin/sleep", {"0.1"});
        QVERIFY(gone.waitForStarted());
        const qint64 pid = gone.processId();
        QVERIFY(gone.waitForFinished());
        progress(pid, true);
        QVERIFY(backend.preparing(0).isEmpty());   // stopped (Play)
        QVERIFY(backend.preparing(5).isEmpty());
    }

    void gameFilesFolderIsListedAndRead()
    {
        // 2026-12-02: the person's game-files folder: .nup/.nsp at the top and two folders down (2026-12-03; not deeper), each read
        // by addgame.py --identify in the background; what reads fine is kept (by path, size, time) so it isn't read twice;
        // "on the shelf" follows the shelf's titleIds
        QTemporaryDir dir;
        const QByteArray oldState = qgetenv("XDG_STATE_HOME");
        qputenv("XDG_STATE_HOME", dir.filePath("state").toUtf8());
        QDir().mkpath(dir.filePath("tools"));
        // the fake addgame: counts its runs, answers by file name
        write(dir.filePath("tools/addgame.py"),
              "import json, sys, os\n"
              "open(os.path.join(os.path.dirname(__file__), 'runs'), 'a').write(sys.argv[-1] + '\\n')\n"
              "n = os.path.basename(sys.argv[-1])\n"
              "if n.startswith('bad'): print(json.dumps({'error': 'The package could not be read: x', 'detail': 'd'})); sys.exit(1)\n"
              "if n.startswith('Cut') and os.path.getsize(sys.argv[-1]) < 6: print(json.dumps({'error': 'The package could not be read: x: data.zip extends past the package', 'detail': 'd'})); sys.exit(1)\n"
              "if n.startswith('Delta'): print(json.dumps({'error': 'The package could not be read: x: data at 0x10 is cut short', 'detail': 'd'})); sys.exit(1)\n"
              "tid = {'alpha.nup': '0400000000000001', 'beta.NSP': '0400000000000002', 'Cut [0400000000000004].nup': '0400000000000004'}.get(n, '0400000000000003')\n"
              "print(json.dumps({'titleId': tid, 'name': n.split('.')[0].title(), 'built': False, 'onShelf': False}))\n");
        const QString resolver = dir.filePath("tools/swr-python");
        write(resolver, "#!/bin/sh\necho /usr/bin/python3\n");
        QFile::setPermissions(resolver, QFile::permissions(resolver) | QFileDevice::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": [{"id": "alpha", "titleId": "0400000000000001", "title": "Alpha", "exe": "/x/Alpha"}]})")
                                              .arg(dir.filePath("tools/addgame.py")).toUtf8());
        const QString files = dir.filePath("My dumps");
        QDir().mkpath(files + "/sub/deeper/deepest");
        QDir().mkpath(files + "/NUP files/Cut");
        write(files + "/alpha.nup", "a");
        write(files + "/sub/beta.NSP", "b");
        write(files + "/sub/deeper/gamma.nsp", "c");          // two folders down: listed
        write(files + "/sub/deeper/deepest/omega.nsp", "z");  // three folders down: not looked at
        // a cut-short copy beside the full one, in another folder: the broken one is left out (by its [title ID])
        write(files + "/Cut [0400000000000004].nup", "short");
        write(files + "/NUP files/Cut/Cut [0400000000000004].nup", "the full copy");
        write(files + "/Delta.nsp", "cut");                   // cut short, no full copy: shown as incomplete
        write(files + "/NUP files/alpha.nup", "a");          // the same game, same size, somewhere else: listed once
        write(files + "/bad.nsp", "d");
        write(files + "/notes.txt", "e");
        Backend backend(dir.path());
        QCOMPARE(backend.packageFolder(), QString());
        QVERIFY(!backend.setPackageFolder(dir.filePath("nope")).isEmpty());
        QCOMPARE(backend.setPackageFolder(QUrl::fromLocalFile(files).toString()), QString());
        QCOMPARE(backend.packageFolder(), files);
        QTRY_VERIFY_WITH_TIMEOUT(!backend.scanning(), 15000);
        QMap<QString, QVariantMap> got;
        for (const QVariant &v : backend.foundPackages())
            got.insert(v.toMap().value("file").toString(), v.toMap());
        int cuts = 0;   // the full copy only, not the cut-short one
        for (const QVariant &v : backend.foundPackages())
            cuts += v.toMap().value("file").toString().startsWith("Cut");
        QCOMPARE(cuts, 1);
        int alphas = 0;
        for (const QVariant &v : backend.foundPackages())
            alphas += v.toMap().value("file").toString() == "alpha.nup";
        QCOMPARE(alphas, 1);
        QCOMPARE(QStringList(got.keys()), QStringList({"Cut [0400000000000004].nup", "Delta.nsp", "alpha.nup", "bad.nsp", "beta.NSP", "gamma.nsp"}));
        QCOMPARE(got["Cut [0400000000000004].nup"].value("path").toString(), files + "/NUP files/Cut/Cut [0400000000000004].nup");
        QVERIFY(got["Delta.nsp"].value("incomplete").toBool());
        QVERIFY(!got["bad.nsp"].value("incomplete").toBool());
        QVERIFY(got["alpha.nup"].value("onShelf").toBool());
        QCOMPARE(got["alpha.nup"].value("name").toString(), QString("Alpha"));
        QVERIFY(!got["beta.NSP"].value("onShelf").toBool());
        QVERIFY(!got["beta.NSP"].value("checking").toBool());
        QVERIFY(got["bad.nsp"].value("error").toString().contains("could not be read"));
        // again: only the one that failed is read again
        QFile::remove(dir.filePath("tools/runs"));
        backend.scanPackages();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.scanning(), 15000);
        QFile runs(dir.filePath("tools/runs"));
        QVERIFY(runs.open(QIODevice::ReadOnly));
        QStringList again = QString::fromUtf8(runs.readAll()).trimmed().split('\n');
        again.sort();
        QCOMPARE(again, QStringList({files + "/Cut [0400000000000004].nup", files + "/Delta.nsp", files + "/bad.nsp"}));
        // a file changed (another copy put in its place): read again
        runs.close();
        QFile::remove(dir.filePath("tools/runs"));
        write(files + "/alpha.nup", "a longer copy");
        backend.scanPackages();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.scanning(), 15000);
        QVERIFY(runs.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(runs.readAll()).contains("alpha.nup"));
        if (oldState.isEmpty()) qunsetenv("XDG_STATE_HOME"); else qputenv("XDG_STATE_HOME", oldState);
    }

    void firstRunWithNoListIsAnEmptyShelf()
    {
        // 2026-12-02: no games.json yet (a new user) = an empty shelf with the defaults, no error; the welcome shows instead.
        // Saving an option makes the list, in the shape Add Game appends to.
        QTemporaryDir dir;
        const QString data = dir.filePath("gameshelf");   // not even the folder yet
        {
            Backend backend(data);
            QCOMPARE(backend.error(), QString());
            QCOMPARE(backend.games().size(), 0);
            QVERIFY(backend.setOption("gpu", "amd"));
        }
        QFile f(data + "/games.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(root.value("gpu").toString(), QString("amd"));
        QVERIFY(root.value("games").isArray());
        // an empty list is no error either; a broken one still is
        write(data + "/games.json", R"({"games": []})");
        QCOMPARE(Backend(data).error(), QString());
        write(data + "/games.json", "{ not json");
        QVERIFY(!Backend(data).error().isEmpty());
    }

    void setupCheckIsReadInTheBackground()
    {
        // tools/setup_check.py --json (2026-12-02): exit 0 or 1 both carry the report; anything else is "did not finish".
        // The "Python" swr-python names is a fake that prints out.json and exits with the number in code
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("tools"));
        write(dir.filePath("tools/addgame.py"), "");
        write(dir.filePath("tools/setup_check.py"), "");
        const QString fake = dir.filePath("fakepy");
        write(fake, "#!/bin/sh\ncat \"$(dirname \"$0\")/out.json\"\nexit $(cat \"$(dirname \"$0\")/code\")\n");
        QFile::setPermissions(fake, QFile::permissions(fake) | QFileDevice::ExeOwner);
        const QString resolver = dir.filePath("tools/swr-python");
        write(resolver, QString("#!/bin/sh\necho '%1'\n").arg(fake).toUtf8());
        QFile::setPermissions(resolver, QFile::permissions(resolver) | QFileDevice::ExeOwner);
        write(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": []})").arg(dir.filePath("tools/addgame.py")).toUtf8());
        const QByteArray report = R"({"ok": false, "can_add": false, "glibc": "2.39", "checks": [{"id": "spirv", "state": "missing"}]})";
        QVariantMap r;
        {
            write(dir.filePath("out.json"), report);
            write(dir.filePath("code"), "1");
            Backend backend(dir.path());
            backend.checkSetup();
            QVERIFY2(backend.checkingSetup(), "runs in the background");
            QTRY_VERIFY_WITH_TIMEOUT(!backend.checkingSetup(), 10000);
            r = backend.setup();
            QCOMPARE(r.value("glibc").toString(), QString("2.39"));
            QCOMPARE(r.value("checks").toList().first().toMap().value("state").toString(), QString("missing"));
            QVERIFY(!r.contains("error"));
        }
        {
            write(dir.filePath("out.json"), "Traceback (most recent call last):\n");
            write(dir.filePath("code"), "2");
            Backend backend(dir.path());
            backend.checkSetup();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.checkingSetup(), 10000);
            QVERIFY(backend.setup().contains("error"));
            QVERIFY(!backend.setup().value("ok").toBool());
        }
        {
            QFile::remove(dir.filePath("tools/setup_check.py"));
            Backend backend(dir.path());
            backend.checkSetup();
            QVERIFY(!backend.checkingSetup());
            QVERIFY(backend.setup().value("error").toString().contains("missing"));
        }
    }

    void toolsRunOnThePythonSwrPythonNames()
    {
        // tools/swr-python (2026-12-02) chooses the Python; Game Shelf uses what it prints, and says what it says when none is found
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("tools"));
        write(dir.filePath("tools/addgame.py"), "");
        write(dir.filePath("tools/prelaunch.py"), "");
        const QString fakePython = dir.filePath("py/bin/python3");
        QDir().mkpath(dir.filePath("py/bin"));
        write(fakePython, "#!/bin/sh\necho '[{\"name\": \"from-the-chosen-python\"}]'\n");
        QFile::setPermissions(fakePython, QFile::permissions(fakePython) | QFileDevice::ExeOwner);
        const QString resolver = dir.filePath("tools/swr-python");
        write(resolver, QString("#!/bin/sh\necho '%1'\n").arg(fakePython).toUtf8());
        QFile::setPermissions(resolver, QFile::permissions(resolver) | QFileDevice::ExeOwner);
        const QString exe = dir.filePath("Alpha");
        write(exe, "");
        write(dir.filePath("games.json"), QString(R"({"addGame": "%1", "games": [{"id": "a", "title": "Alpha", "exe": "%2"}]})")
                                              .arg(dir.filePath("tools/addgame.py"), exe).toUtf8());
        {
            Backend backend(dir.path());
            const QVariantList saves = backend.listSaves(0);
            QCOMPARE(saves.size(), 1);
            QCOMPARE(saves[0].toMap().value("name").toString(), QString("from-the-chosen-python"));
        }
        write(resolver, "#!/bin/sh\necho 'swr-python: no Python 3.14 or newer was found.' >&2\nexit 1\n");
        Backend backend(dir.path());
        QVERIFY(backend.listSaves(0).isEmpty());
        QCOMPARE(backend.restoreSave(0, "x"), QString("swr-python: no Python 3.14 or newer was found."));
    }

    // a26: a game that must run in one mode: SWR_DOCKED in <exe>.env, read as run-game sources it (comments, export, quotes, the last line wins)
    void forcedModeComesFromTheEnvFile()
    {
        QTemporaryDir dir;
        const QString exe = dir.filePath("Game");
        auto put = [&](const QByteArray &text) { QFile f(exe + ".env"); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(text); };
        QCOMPARE(Backend::forcedMode(exe), QString());   // no file
        QCOMPARE(Backend::needsGB(exe), 0);
        put("# docked only: the strap screen\nSWR_DOCKED=1\n");
        QCOMPARE(Backend::forcedMode(exe), QString("docked"));
        put("export SWR_DOCKED='0'\n");
        QCOMPARE(Backend::forcedMode(exe), QString("handheld"));
        put("SWR_DOCKED=0\nNXRT_VK_X=1\nSWR_DOCKED=\"1\"\n");
        QCOMPARE(Backend::forcedMode(exe), QString("docked"));
        put("# SWR_DOCKED=1\nNXRT_VK_X=1\n");
        QCOMPARE(Backend::forcedMode(exe), QString());
        // the memory a game says it needs (2026-12-14): whole GB, 4 to 256; anything else is nothing said
        put("SWR_NEEDS_RAM_GB=24\nSWR_DOCKED=1\n");
        QCOMPARE(Backend::needsGB(exe), 24);
        QCOMPARE(Backend::forcedMode(exe), QString("docked"));
        put("export SWR_NEEDS_RAM_GB=\"32\"\n");
        QCOMPARE(Backend::needsGB(exe), 32);
        put("SWR_NEEDS_RAM_GB=lots\n");
        QCOMPARE(Backend::needsGB(exe), 0);
        put("SWR_NEEDS_RAM_GB=2\n");
        QCOMPARE(Backend::needsGB(exe), 0);
        put("# SWR_NEEDS_RAM_GB=24\n");
        QCOMPARE(Backend::needsGB(exe), 0);
        // only on an integrated graphics chip (2026-12-15): the larger of the two counts there, the plain one elsewhere
        put("SWR_NEEDS_RAM_GB_INTEGRATED=24\n");
        QCOMPARE(Backend::needsGB(exe), 0);
        QCOMPARE(Backend::needsGB(exe, true), 24);
        put("SWR_NEEDS_RAM_GB=32\nSWR_NEEDS_RAM_GB_INTEGRATED=24\n");
        QCOMPARE(Backend::needsGB(exe), 32);
        QCOMPARE(Backend::needsGB(exe, true), 32);
    }

    void picturesAreCopiedIn()
    {
        QTemporaryDir dir;
        const QString exe = dir.filePath("games/Alpha");
        QDir().mkpath(dir.filePath("games/reports/Alpha-20261130-100000"));
        QDir().mkpath(dir.filePath("games/captures"));
        write(exe, "");
        QImage img(320, 180, QImage::Format_RGB32);
        img.fill(Qt::red);
        QVERIFY(img.save(dir.filePath("games/reports/Alpha-20261130-100000/screen.png")));
        QVERIFY(img.save(dir.filePath("games/captures/screenshot_1.png")));
        QVERIFY(img.save(dir.filePath("pick.jpg")));
        write(dir.filePath("notapicture.png"), "hello");
        write(dir.filePath("games.json"), QString(R"({"runGame": "%1", "games": [{"id": "alpha", "title": "Alpha", "exe": "%2", "extra": 1}]})")
                                              .arg(dir.filePath("run-game"), exe).toUtf8());
        Backend backend(dir.path());
        QCOMPARE(backend.arts()[0].toMap().value("cover").toString(), QString());
        QCOMPARE(backend.gameShots(0).size(), 2);

        QVERIFY(!backend.setArt(0, "cover", dir.filePath("notapicture.png")).isEmpty());
        QVERIFY(!backend.setArt(0, "poster", dir.filePath("pick.jpg")).isEmpty());
        QCOMPARE(backend.setArt(0, "cover", QUrl::fromLocalFile(dir.filePath("pick.jpg")).toString()), QString());
        QCOMPARE(backend.setArt(0, "screenshot", backend.gameShots(0)[0].toString()), QString());

        const QString cover = QUrl(backend.arts()[0].toMap().value("cover").toString()).toLocalFile();
        QVERIFY(cover.startsWith(dir.filePath("art/alpha-cover-")));
        QVERIFY(QFileInfo(cover).isFile());
        const Library again = Library::load(dir.path());
        QCOMPARE(again.games[0].cover, cover);
        QVERIFY(QFileInfo(again.games[0].screenshot).isFile());

        QCOMPARE(backend.clearArt(0, "cover"), QString());
        QCOMPARE(backend.arts()[0].toMap().value("cover").toString(), QString());
        QVERIFY(Library::load(dir.path()).games[0].cover.isEmpty() || !QFileInfo(Library::load(dir.path()).games[0].cover).isFile());
        QFile f(dir.filePath("games.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("\"extra\": 1"));
    }

private:
    static void write(const QString &path, const QByteArray &contents)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
    }
    static void record(const QString &path, const QByteArray &contents, const QDateTime &modified)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
        file.flush();
        QVERIFY(file.setFileTime(modified, QFileDevice::FileModificationTime));
    }
};

QTEST_MAIN(GameshelfTests)
#include "gameshelf_tests.moc"
