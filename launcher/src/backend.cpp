#include "backend.h"
#include "bindings.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <algorithm>
#include <QImageReader>
#include <QPainter>
#include <QLinearGradient>
#include <cmath>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <unistd.h>
#include <QMap>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QClipboard>
#include <QCoreApplication>
#include <QTimer>
#include <QGuiApplication>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStorageInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include "joy2/joy2_shelf.h"

static bool lookNamed(const QString &l) { return QStringList{"layers", "dial", "clean", "cinema", "glass"}.contains(l); }   // a look other than Classic

Backend::Backend(const QString &dataDirectory, QObject *parent)
    : QObject(parent), m_dataDirectory(dataDirectory), m_library(Library::load(dataDirectory)) {
    joy2Start();
    for (const Game &game : m_library.games)
        m_gameMaps.append(game.toMap());
    m_error = m_library.error;
    refreshStats();
    syncLaunchers();   // b29: entries follow this program's path, titles and covers
    connect(this, &Backend::gamesChanged, this, &Backend::scanChanged);   // "on the shelf" follows the shelf

    // A minute after the shelf opens, the games' shaders are brought up to date in the background.
    m_prebuildTimer.setSingleShot(true);
    m_prebuildTimer.setInterval(60 * 1000);
    connect(&m_prebuildTimer, &QTimer::timeout, this, &Backend::startPrebuild);
    m_prebuildTimer.start();

    // An add that a shelf started earlier may still be running: follow it again.
    m_addPoll.setInterval(1000);
    connect(&m_addPoll, &QTimer::timeout, this, &Backend::pollAdd);
    QFile status(addStatusPath());
    if (status.open(QIODevice::ReadOnly)) {
        const QVariantMap s = QJsonDocument::fromJson(status.readAll()).object().toVariantMap();
        const QString state = s.value("state").toString();
        if (state == "running" || state == "starting" || state == "preparing") {
            m_adding = true;
            m_addStatus = s;
            m_addPoll.start();
        }
    }
}

Backend::~Backend() {
    j2s_stop();   // the Switch 2 Joy-Cons are let go
    stopPrebuild();
    if (m_install) {   // a package manager mid-install is never stopped: it runs as root and finishes on its own
        m_install->disconnect(this);
        m_install->setParent(nullptr);   // (and not deleted: deleting a QProcess kills it, and waits for that)
    }
    if (m_scanProc) {   // read-only: safe to stop
        m_scanProc->disconnect(this);
        m_scanProc->kill();
        m_scanProc->waitForFinished(2000);
    }
    if (m_setupCheck) {   // read-only: safe to stop
        m_setupCheck->disconnect(this);
        m_setupCheck->kill();
        m_setupCheck->waitForFinished(2000);
    }
    if (m_game)
        m_game->disconnect(this);
}

void Backend::refreshStats() {
    const QDateTime now = QDateTime::currentDateTime();
    m_stats.clear();
    m_lastPlayed.clear();
    for (const Game &game : m_library.games) {
        const PlayHistory history = PlayHistory::scan(game.exe);
        m_lastPlayed.append(history.lastPlayed);
        m_stats.append(QVariantMap{
            {"playTime", formatPlayTime(history.seconds)},
            {"lastPlayed", formatLastPlayed(history.lastPlayed, now)},
        });
    }
    reorder();
    emit statsChanged();
}

void Backend::reorder() {
    m_shelfOrder.clear();
    for (int i : shelfOrder(m_lastPlayed, m_library.order != "added"))
        m_shelfOrder.append(i);
}

void Backend::clearError() {
    if (m_error.isEmpty())
        return;
    m_error.clear();
    emit stateChanged();
}

void Backend::setState(bool busy, bool playing, const QString &status) {
    m_busy = busy;
    m_playing = playing;
    m_status = status;
    emit stateChanged();
}

void Backend::play(int index) {
    if (m_busy || index < 0 || index >= m_library.games.size())
        return;
    const Game &game = m_library.games.at(index);
    if (!QFileInfo(game.exe).isExecutable()) {
        m_error = tr("%1 isn't built: %2 is missing").arg(game.title, game.exe);
        emit stateChanged();
        return;
    }
    if (!QFileInfo(m_library.runGame).isExecutable()) {
        m_error = tr("The launch script %1 is missing").arg(m_library.runGame);
        emit stateChanged();
        return;
    }
    m_error.clear();
    m_crash.clear();
    m_current = index;
    stopPrebuild();
    // an add in its last step (shaders, textures for a game already on the shelf) gives way to play: the catch-up finishes it
    if (m_adding && m_addStatus.value("state").toString() == "preparing")
        cancelAdd();
    startGame();   // no system setting is touched: since 0.1.6 (a1) the game's memory sits at a base address, not at page 0
}

// tools/prepare_game.py writes <exe>_nvn/prepare-progress.json while it works on a game, from Add Game's last step or the
// catch-up alike, and removes it when it ends. Shown only while its process lives, it updated lately, and there is real work
// ("working": a game that is ready already is only checked, and the shelf says nothing for that). 2026-12-03, a5 re-test.
QVariantMap Backend::preparing(int index) const {
    if (index < 0 || index >= m_library.games.size())
        return {};
    QFile f(GamePaths::of(m_library.games.at(index).exe).prepareProgress);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QVariantMap p = QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
    const qint64 pid = p.value("pid").toLongLong();
    const qint64 age = QDateTime::currentSecsSinceEpoch() - p.value("updated").toLongLong();
    if (!p.value("working").toBool() || pid <= 0 || !QFileInfo::exists(QString("/proc/%1").arg(pid)) || age > 600)
        return {};
    return QVariantMap{{"percent", p.value("percent").toDouble()}, {"detail", p.value("detail").toString()}};
}

// The controls into the game's ini ([Controls]) before it starts: the runtime reads them from there.
// button_layout only when the shelf has a layout. button_map / key_map: the game's own set when it has one (b8), else
// the shelf's once the Controls panel set them; `clearing` (the game just went back to the shelf's) writes them even
// when the shelf has none, as "" (the runtime's defaults), so the game's old set doesn't stay behind. A key already
// saying the same is left alone, so an untouched ini is not rewritten.
void Backend::applyControls(const Game &game, bool clearing) {
    QList<QPair<QString, QString>> want;
    // b31: the system language the game reads (the ini's language=, the place in the runtime's list), at every start
    want.append({"language", QString::number(gameLanguageIndex(languageCodeFor(game)))});
    if (!m_library.buttons.isEmpty())
        want.append({"button_layout", m_library.buttons});
    if (!m_library.players.isEmpty())
        want.append({"players", m_library.players});
    if (game.ownTuning)
        want.append({"pad_tuning", game.padTuning});
    else if (m_library.hasPadTuning || clearing)
        want.append({"pad_tuning", m_library.padTuning});
    if (game.ownControls) {
        want.append({"button_map", game.buttonMap});
        want.append({"key_map", game.keyMap});
    } else {
        if (m_library.hasButtonMap || clearing)
            want.append({"button_map", m_library.buttonMap});
        if (m_library.hasKeyMap || clearing)
            want.append({"key_map", m_library.keyMap});
    }
    if (want.isEmpty())
        return;
    const QString path = GamePaths::of(game.exe).ini;
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly))
        return;
    QStringList lines = QString::fromUtf8(in.readAll()).split('\n');
    in.close();
    bool changed = false;
    for (const auto &[key, value] : want) {
        const QString line = key + "=" + value;
        const QString section = key == "language" ? "[Display]" : "[Controls]";   // where the runtime's own ini keeps it
        int at = -1, controls = -1;
        for (int i = 0; i < lines.size(); i++) {
            if (lines[i].startsWith(key + "="))
                at = i;
            else if (lines[i].trimmed() == section)
                controls = i;
        }
        if (at >= 0 && lines[at].trimmed() == line.trimmed())
            continue;
        changed = true;
        if (at >= 0)
            lines[at] = line;
        else if (controls >= 0)
            lines.insert(controls + 1, line);
        else
            lines << section << line << "";
    }
    if (!changed)
        return;
    QSaveFile out(path);
    if (out.open(QIODevice::WriteOnly)) {
        out.write(lines.join('\n').toUtf8());
        out.commit();
    }
}

// ---------- Game Shelf's own update (Help > About) ----------
// tools/selfupdate.py does the work and says how far it is, one JSON object a line; the last line is the result.
void Backend::runUpdate(const QString &step) {
    if (m_updateJob)
        return;
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/selfupdate.py";
    const QString py = python();
    const QString current = QCoreApplication::applicationVersion();
    if (!QFileInfo(tool).isFile() || py.isEmpty()) {
        m_update = {{"state", "unsupported"}, {"current", current}, {"message", tr("this Game Shelf has no update tool")}};
        emit updateChanged();
        return;
    }
    m_update.insert("busy", true);
    m_update.insert("step", step);
    m_updateStep = step;
    m_updateAnswered = false;
    m_update.remove("message");
    emit updateChanged();
    m_updateJob = new QProcess(this);
    m_updateJob->setProcessChannelMode(QProcess::SeparateChannels);
    m_updateJob->setStandardErrorFile(QProcess::nullDevice());
    auto take = [this](bool last) {
        while (m_updateJob->canReadLine() || (last && m_updateJob->bytesAvailable() > 0)) {
            const QJsonObject o = QJsonDocument::fromJson(m_updateJob->readLine().trimmed()).object();
            if (!o.contains("state"))
                continue;
            const QString step = m_update.value("step").toString();
            m_update = o.toVariantMap();
            m_update.insert("busy", !last);
            m_update.insert("step", step);
            m_updateAnswered = true;
        }
    };
    connect(m_updateJob, &QProcess::readyReadStandardOutput, this, [this, take] { take(false); emit updateChanged(); });
    connect(m_updateJob, &QProcess::finished, this, [this, take, current](int, QProcess::ExitStatus status) {
        take(true);
        m_updateJob->deleteLater();
        m_updateJob = nullptr;
        const QString state = m_update.value("state").toString();
        // the tool's last line is a result; anything else (no line at all, still a progress line) means it died on the way
        if (status != QProcess::NormalExit || state.isEmpty() || state == "downloading" || state == "checking" || !m_updateAnswered)
            m_update = {{"state", "error"}, {"current", current}, {"message", tr("The update stopped before it was done. Nothing was changed.")}};
        m_update.insert("busy", false);
        emit updateChanged();
        if (m_update.value("state").toString() == "swapped") {   // the new version in the old one's place: start it, and leave
            QStringList args;
            if (m_dataDirectory != ShelfRoot::find().shelf)
                args << "--data" << m_dataDirectory;
            // only once this one is gone: a second Game Shelf on the same shelf hands over to the first and ends (main.cpp, b29).
            // The little shell waits for this process to end (at most 20 s), then becomes the new Game Shelf
            // (ended = gone, or left as a zombie by a parent that has not collected it yet)
            QStringList sh{"-c", "n=0; while [ -d /proc/$1 ] && ! grep -qs '^State:.Z' /proc/$1/status && [ $n -lt 100 ]; do sleep 0.2; n=$((n+1)); done; shift; exec \"$@\"",
                           "gameshelf-restart", QString::number(QCoreApplication::applicationPid()), m_update.value("start").toString()};
            if (QProcess::startDetached("/bin/sh", sh + args))
                QTimer::singleShot(300, qApp, &QCoreApplication::quit);
        }
    });
    m_updateJob->start(py, {"-I", tool, step, "--current", current});
}

void Backend::checkUpdate() { runUpdate("check"); }

void Backend::getUpdate() {
    if (m_update.value("state").toString() == "available")
        runUpdate("get");
}

void Backend::finishUpdate() {
    if (m_update.value("state").toString() != "ready")
        return;
    if (m_busy || m_playing || m_adding || m_prebuild) {   // their files are in the release that is about to be replaced
        m_update.insert("message", tr("A game is running or being got ready. Finish the update when it is done."));
        emit updateChanged();
        return;
    }
    runUpdate("swap");
}

QString Backend::runtimeId() const {
    // read again only when the file changed (an install while Game Shelf is open puts a new runtime there)
    static QString id;
    static QDateTime seen;
    const QFileInfo fi(QFileInfo(m_library.addGame).absolutePath() + "/../bin/runtime_linux_x11");
    if (!fi.isFile()) return QStringLiteral("not found");
    if (id.isEmpty() || fi.lastModified() != seen) {
        QFile f(fi.filePath());
        QCryptographicHash h(QCryptographicHash::Md5);
        if (!f.open(QIODevice::ReadOnly) || !h.addData(&f)) return QStringLiteral("not found");
        id = QString::fromLatin1(h.result().toHex().left(8));
        seen = fi.lastModified();
    }
    return id;
}
QString Backend::prelaunchTool() const {
    return QFileInfo(m_library.addGame).absolutePath() + "/prelaunch.py";
}

// The Python the recompiler's tools run on, chosen by the repository's tools/swr-python (SWR_PYTHON, the bundled
// <repo>/python, python3 3.14+), the same one run-game and the runtime use (2026-12-02). A repository from before that
// script: python3 on the PATH, as before. None usable: empty, and *error says what to do. Asked again until one is found,
// so a Python installed while Game Shelf is open is picked up.
QString Backend::python(QString *error) const {
    if (!m_python.isEmpty())
        return m_python;
    const QString resolver = QFileInfo(m_library.addGame).absolutePath() + "/swr-python";
    if (!QFileInfo(resolver).isExecutable())
        return m_python = "python3";
    QProcess p;
    p.start(resolver, {});
    if (!p.waitForFinished(15000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (error) {
            *error = QString::fromUtf8(p.readAllStandardError()).trimmed();
            if (error->isEmpty())
                *error = tr("No Python 3.14 or newer was found (%1)").arg(resolver);
        }
        return {};
    }
    const QString found = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    if (found.isEmpty()) {
        if (error)
            *error = tr("No Python 3.14 or newer was found (%1)").arg(resolver);
        return {};
    }
    return m_python = found;
}

QVariantList Backend::listSaves(int index) {
    if (index < 0 || index >= m_library.games.size() || !QFileInfo(prelaunchTool()).isFile())
        return {};
    const QString py = python();
    if (py.isEmpty())
        return {};
    QProcess p;
    p.start(py, {prelaunchTool(), m_library.games[index].exe, "--list-saves"});
    if (!p.waitForFinished(15000) || p.exitCode() != 0)
        return {};
    return QJsonDocument::fromJson(p.readAllStandardOutput()).array().toVariantList();
}

// b28 export / import: prelaunch.py does the work (and refuses a running game, another game's save, anything but plain files)
static QString saveFilePath(const QString &file) {
    const QUrl url(file);
    return url.isLocalFile() ? url.toLocalFile() : file;
}

QString Backend::exportSave(int index, const QString &file) {
    if (index < 0 || index >= m_library.games.size())
        return tr("No such game");
    if (m_busy)
        return tr("Close the game first");
    QString path = saveFilePath(file);
    if (path.isEmpty())
        return tr("No file chosen");
    if (!path.endsWith(".tar.gz"))
        path += ".tar.gz";
    if (!QFileInfo(prelaunchTool()).isFile())
        return tr("The save tool is missing: %1").arg(prelaunchTool());
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty())
        return pyError;
    const Game &game = m_library.games[index];
    QProcess p;
    p.start(py, {prelaunchTool(), game.exe, "--export-save", path, "--title-id", game.titleId, "--title", game.title});
    if (!p.waitForFinished(120000))
        return tr("The export did not finish");
    if (p.exitCode() != 0)
        return QString::fromUtf8(p.readAllStandardError()).trimmed();
    return {};
}

QString Backend::importSave(int index, const QString &file) {
    if (index < 0 || index >= m_library.games.size())
        return tr("No such game");
    if (m_busy)
        return tr("Close the game first");
    const QString path = saveFilePath(file);
    if (!QFileInfo(path).isFile())
        return tr("No file chosen");
    if (!QFileInfo(prelaunchTool()).isFile())
        return tr("The save tool is missing: %1").arg(prelaunchTool());
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty())
        return pyError;
    const Game &game = m_library.games[index];
    QProcess p;
    p.start(py, {prelaunchTool(), game.exe, "--import-save", path, "--title-id", game.titleId});
    if (!p.waitForFinished(120000))
        return tr("The import did not finish");
    if (p.exitCode() != 0)
        return QString::fromUtf8(p.readAllStandardError()).trimmed();
    return {};
}

QString Backend::restoreSave(int index, const QString &name) {
    if (index < 0 || index >= m_library.games.size())
        return tr("No such game");
    if (m_busy)
        return tr("Close the game first");
    if (!QFileInfo(prelaunchTool()).isFile())
        return tr("The save tool is missing: %1").arg(prelaunchTool());
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty())
        return pyError;
    QProcess p;
    p.start(py, {prelaunchTool(), m_library.games[index].exe, "--restore", name});
    if (!p.waitForFinished(60000))
        return tr("The restore did not finish");
    if (p.exitCode() != 0)
        return QString::fromUtf8(p.readAllStandardError()).trimmed();
    return {};
}

void Backend::startGame() {
    const Game &game = m_library.games.at(m_current);
    applyControls(game);
    m_launchControls = iniControls(game.exe);
    m_launchTuning = iniValue(game.exe, "pad_tuning");
    setState(true, true, tr("Playing %1").arg(game.title));
    m_started = QDateTime::currentDateTime();
    // pictures from the game's own first play, for a game that has none (applyAutoArt when it ends)
    m_autoShots.clear();
    m_autoShotStep = 0;
    m_autoShot.stop();
    if (!QFileInfo(game.cover).isFile() && !QFileInfo(game.screenshot).isFile() && qEnvironmentVariable("GAMESHELF_AUTO_ART") != "0") {   // (an unset picture is the shelf's folder, not "")
        m_autoShot.setSingleShot(true);
        m_autoShot.disconnect(this);
        connect(&m_autoShot, &QTimer::timeout, this, &Backend::requestAutoShot);
        m_autoShot.start(40000);
    }

    m_game = new QProcess(this);
    m_game->setWorkingDirectory(QFileInfo(game.exe).absolutePath());
    // The runtime's own error dialog stays away: the shelf says what happened, with Start again.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("SWR_NO_DIALOGS", "1");
    // Docked or handheld for this run (the runtime's SWR_DOCKED, over the game's ini); auto leaves it to run-game:
    // docked on the dedicated card, handheld on the integrated one.
    const QString forced = forcedMode(game.exe);   // a26: a game that must run in one mode (run-game applies its .env anyway)
    const QString mode = !forced.isEmpty() ? forced : game.mode.isEmpty() ? m_library.mode : game.mode;   // the game's own, else the shelf's
    if (mode == "docked")
        env.insert("SWR_DOCKED", "1");
    else if (mode == "handheld")
        env.insert("SWR_DOCKED", "0");
    else
        env.remove("SWR_DOCKED");
    // b33: Joy-Cons as a pair or each its own player, as on the shelf (SDL combines a left and a right Joy-Con into one controller)
    env.insert("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS", m_library.joycons == "separate" ? "0" : "1");
    // 2026-12-16: the pause menu and the game's notes in Game Shelf's look (the runtime's overlay.c reads it)
    env.insert("SWR_APPEARANCE", m_library.appearance == "light" ? "light" : "dark");
    // 2026-12-31: the look, with the game's two colours; Classic sets nothing
    const bool look = lookNamed(m_library.look);
    for (const auto &[name, value] : {std::pair{"SWR_LOOK", m_library.look}, {"SWR_LOOK_ACCENT", game.accent}, {"SWR_LOOK_DEEP", game.deep}})
        if (look)
            env.insert(name, value);
        else
            env.remove(name);
    // a28: Save memory = the runtime leaves its pipeline prewarm out when this chip's pipeline cache is complete (2 to 3 GB less; it
    // builds everything up front by itself for one start when the cache is not: a new driver). Read at the game's start only.
    if (m_library.memory == "lean")
        env.insert("NXRT_VK_PREWARM_LEAN", "1");
    else
        env.remove("NXRT_VK_PREWARM_LEAN");
    env.insert("SWR_JOY2_STREAM", "1");   // the game connects each Switch 2 Joy-Con the moment its search hears it (tools/joy2/joy2_find.py)
    char known[128];   // the Switch 2 Joy-Cons the home screen holds: the game connects them straight at a press of a button
    if (j2s_known(known, sizeof known))
        env.insert("SWR_JOY2_KNOWN", known);
    else
        env.remove("SWR_JOY2_KNOWN");
    m_game->setProcessEnvironment(env);
    // run-game writes the game's log and memory log beside the executable.
    m_game->setStandardOutputFile(QProcess::nullDevice());
    m_game->setStandardErrorFile(QProcess::nullDevice());
    connect(m_game, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const Game &game = m_library.games.at(m_current);
        const qint64 seconds = m_started.secsTo(QDateTime::currentDateTime());
        m_game->deleteLater();
        j2s_hold(0);   // the home screen looks for the Switch 2 Joy-Cons again
        m_autoShot.stop();
        if (!m_autoShots.isEmpty()) {
            const QStringList shots = m_autoShots;
            m_autoShots.clear();
            applyAutoArt(m_current, shots);
            for (const QString &s : shots)
                QFile::remove(s);
        }
        adoptGameControls(m_current);
        adoptPlayers(m_current);
        adoptTuning(m_current);

        // The recording's last write is the last input, not the moment the game
        // closed; mark the end so the session counts in full.
        const QString recording = PlayHistory::newestRecording(game.exe, m_started);
        if (!recording.isEmpty()) {
            QFile file(recording);
            if (file.open(QIODevice::Append))
                file.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
        }

        // 130 and 143 are the game being told to stop, which is a normal end; run-game passes the game's own code on. Except when
        // run-game's memory watchdog was the one telling it (b17): it leaves mem-*.txt.stopped beside the game
        const QFileInfo exe(game.exe);
        QString watchdog;
        for (const QFileInfo &n : QDir(GamePaths::of(game.exe).logs).entryInfoList({"mem-*.txt.stopped"}, QDir::Files))
            if (n.lastModified() >= m_started) {
                QFile w(n.filePath());
                if (w.open(QIODevice::ReadOnly))
                    watchdog = QString::fromUtf8(w.read(400)).trimmed();
            }
        if (status != QProcess::NormalExit || (code != 0 && code != 130 && code != 143) || !watchdog.isEmpty()) {
            const QString log = GamePaths::of(game.exe).log;
            QString why;
            bool gpuLost = false;
            QFile f(log);
            if (f.open(QIODevice::ReadOnly)) {   // the runtime's own reason, when it gave one
                const QList<QByteArray> lines = f.readAll().split('\n');
                for (auto it = lines.crbegin(); it != lines.crend() && why.isEmpty(); ++it)
                    if (it->contains("FATAL:"))
                        why = QString::fromUtf8(it->mid(it->indexOf("FATAL:") + 6)).trimmed();
                for (const QByteArray &l : lines)
                    if (l.contains("the GPU stopped responding"))
                        gpuLost = true;
            }
            const QString when = seconds < 60 ? tr("after %1 s").arg(seconds) : tr("after %1 min").arg(seconds / 60);
            const QString kind = crashKind(why, gpuLost, code, !watchdog.isEmpty());
            m_crash = QVariantMap{{"index", m_current}, {"title", game.title}, {"log", log}, {"exe", game.exe},
                                  {"since", m_started.toSecsSinceEpoch()}, {"kind", kind}, {"advice", crashAdvice(kind)},
                                  {"message", !watchdog.isEmpty() ? tr("%1 was stopped %2: it was running out of memory.").arg(game.title, when)
                                                                  : tr("%1 closed unexpectedly %2.").arg(game.title, when)},
                                  {"detail", !why.isEmpty() ? why : !watchdog.isEmpty() ? watchdog : tr("The game closed without saying why (exit code %1).").arg(code)},
                                  {"saves", QFileInfo(GamePaths::of(game.exe).snapshots).isDir()}};
        }
        finish();
    });
    connect(m_game, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            j2s_hold(0);
            finish(tr("Could not start %1").arg(m_library.runGame));
        }
    });
    j2s_hold(1);   // the game takes the Switch 2 Joy-Cons over (it looks for them itself; a press of a button connects them)
    m_game->start(m_library.runGame, {game.exe, m_library.gpu});
}

// b17: what kind of end it was, from the runtime's FATAL line, the log and the exit code; crashAdvice says what to try for each
QString Backend::crashKind(const QString &fatal, bool gpuLost, int code, bool watchdog) {
    const QString f = fatal.toLower();
    if (watchdog || code == 137 || (f.contains("out of memory") && !f.contains("kmem")))   // kmem_alloc: the game's own kernel heap
        return "memory";
    if (f.contains("another switchrecomp version") || f.contains("recompiled code"))
        return "rebuild";
    if (f.contains("no x11 display"))
        return "display";
    if (f.contains("opengl") || f.contains("glx"))
        return "driver";
    if ((f.contains("reserve") && f.contains("address")) || f.contains("virtual memory"))
        return "addresses";
    if (gpuLost)
        return "gpu";
    if (f.contains("invalid memory access") || f.contains("svcbreak") || f.contains("brk") || f.contains("fatal:u") ||
        f.contains("unsupported instruction") || f.contains("guest call") || f.contains("kmem"))
        return "game";
    return {};
}

QString Backend::crashAdvice(const QString &kind) {
    if (kind == "memory")
        return tr("Close other programs and start it again. If it keeps happening, Handheld (inside the case) needs less memory.");
    if (kind == "rebuild")
        return tr("The game's code doesn't match this version of the runtime. Add the game again to rebuild it; your saves stay.");
    if (kind == "display")
        return tr("Start Game Shelf from your desktop session, not from a terminal over SSH.");
    if (kind == "driver")
        return tr("Update your graphics driver, then start the game again.");
    if (kind == "addresses")
        return tr("The game couldn't get the memory addresses it needs. Close other programs, or restart the PC, and try again.");
    if (kind == "gpu")
        return tr("The graphics chip stopped responding. Start it again; if it happens at the same spot, try Handheld (inside the case) and update the graphics driver. If it still happens, copy the diagnostics and report it on the project's GitHub page, under Issues.");
    if (kind == "game")
        return tr("This is a fault in the recompiled game, not your PC. Start it again from your last save; if it repeats, copy the diagnostics and report it on the project's GitHub page, under Issues.");
    return tr("Start it again. If it happens again, copy the diagnostics and report it on the project's GitHub page, under Issues, with what you were doing.");
}

QString Backend::copyDiagnostics() {
    const QString exe = m_crash.value("exe").toString();
    if (exe.isEmpty())
        return tr("Nothing to copy");
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/report.py";
    if (!QFileInfo(tool).isFile())
        return tr("The report tool is missing: %1").arg(tool);
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty())
        return pyError;
    QProcess p;
    p.start(py, {tool, "--diagnostics", exe, "--since", QString::number(m_crash.value("since").toLongLong())});
    if (!p.waitForFinished(60000) || p.exitCode() != 0)
        return tr("The diagnostics could not be gathered");
    const QString text = QString::fromUtf8(p.readAllStandardOutput()) + "\n" + tr("Game Shelf said: %1 %2").arg(m_crash.value("message").toString(), m_crash.value("detail").toString()) + "\n";
    QGuiApplication::clipboard()->setText(text);
    return {};
}

void Backend::finish(const QString &error) {
    if (!m_prebuildDone && !m_adding)
        m_prebuildTimer.start();   // a catch-up a game interrupted goes on a minute later
    m_error = error;
    refreshStats();
    setState(false, false, {});
}

// this PC's memory as it is sold (a "16 GB" PC reports about 15.3 usable: rounded up to the next even number), 0 = not known
static int pcMemoryGB() {
    static int gb = -1;
    if (gb >= 0) return gb;
    gb = 0;
    QFile f("/proc/meminfo");
    if (f.open(QIODevice::ReadOnly)) {
        static const QRegularExpression re("MemTotal:\\s+(\\d+) kB");
        const auto m = re.match(QString::fromLatin1(f.read(4096)));
        if (m.hasMatch()) {
            const double g = m.captured(1).toDouble() / (1024.0 * 1024.0);
            gb = int((g + 1.999) / 2) * 2;
        }
    }
    return gb;
}

QVariantMap Backend::options() const {
    bool plugged = false;
    const QDir ps("/sys/class/power_supply");
    for (const QString &n : ps.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile type(ps.filePath(n + "/type")), online(ps.filePath(n + "/online"));
        if (type.open(QIODevice::ReadOnly) && online.open(QIODevice::ReadOnly)) {
            const QByteArray t = type.readAll().trimmed();
            if ((t == "Mains" || t == "USB") && online.readAll().trimmed() == "1")
                plugged = true;
        }
    }
    // the chips Vulkan really has (tools/gpus.py), only the ones that can run games; Options offers Automatic only with a choice to make
    QVariantList chips;
    bool dedicated = false, integrated = false;
    for (const QVariant &v : m_gpus.value("chips").toList()) {
        const QVariantMap c = v.toMap();
        if (!c.value("usable").toBool())
            continue;
        // d8: a chip not supported yet (Intel) stays on the list for a deliberate choice, but Automatic never switches to it, so it
        // makes no on-battery choice ("supported" missing = an older gpus.py: supported)
        const bool supported = c.value("supported", true).toBool();
        dedicated |= supported && c.value("kind") == "dedicated";
        integrated |= supported && c.value("kind") == "integrated";
        chips.append(QVariantMap{{"id", c.value("id")}, {"short", c.value("short")}, {"kind", c.value("kind")}, {"label", c.value("label")},
                                 {"supported", supported}});
    }
    return {{"gpu", m_library.gpu}, {"mode", m_library.mode}, {"buttons", m_library.buttons}, {"players", m_library.players}, {"padTuning", m_library.padTuning},
            {"sounds", m_library.sounds.isEmpty() ? QStringLiteral("on") : m_library.sounds},
            {"appearance", m_library.appearance == "light" ? QStringLiteral("light") : QStringLiteral("dark")},
            {"look", lookNamed(m_library.look) ? m_library.look : QStringLiteral("classic")},
            {"order", m_library.order == "added" ? QStringLiteral("added") : QStringLiteral("recent")},
            {"joycons", m_library.joycons == "separate" ? QStringLiteral("separate") : QStringLiteral("pair")},
            {"memory", m_library.memory == "lean" ? QStringLiteral("lean") : QStringLiteral("full")},
            {"memoryChosen", !m_library.memory.isEmpty()},   // false until the person picks (the first-run Memory step picks what suits the PC)
            {"memoryGB", pcMemoryGB()},
            {"language", m_library.language.isEmpty() ? QStringLiteral("auto") : m_library.language},
            {"desktopLanguage", gameLanguageFor(QLocale())},
            {"pluggedIn", m_gpus.contains("plugged") ? m_gpus.value("plugged").toBool() : plugged},
            {"battery", m_gpus.value("battery").toBool()}, {"chipsKnown", !m_gpus.isEmpty()}, {"chips", chips},
            {"hybrid", dedicated && integrated}, {"autoId", m_gpus.value("auto")}, {"autoName", m_gpus.value("autoName")},
            {"chosen", m_gpus.value("chosen")}};
}

void Backend::refreshGpus() {
    if (m_gpuQuery) {
        m_gpusAgain = true;
        return;
    }
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/gpus.py";
    const QString py = python();
    if (!QFileInfo(tool).isFile() || py.isEmpty())
        return;
    m_gpuQuery = new QProcess(this);
    m_gpuQuery->setProcessChannelMode(QProcess::SeparateChannels);
    m_gpuQuery->setStandardErrorFile(QProcess::nullDevice());
    connect(m_gpuQuery, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const QByteArray out = m_gpuQuery->readAllStandardOutput();
        m_gpuQuery->deleteLater();
        m_gpuQuery = nullptr;
        QJsonParseError e;
        const QJsonObject o = QJsonDocument::fromJson(out, &e).object();
        if (status == QProcess::NormalExit && code == 0 && e.error == QJsonParseError::NoError && o.contains("chips")) {
            m_gpus = o.toVariantMap();
            emit optionsChanged();
        }
        if (m_gpusAgain) {
            m_gpusAgain = false;
            refreshGpus();
        }
    });
    m_gpuQuery->start(py, {"-I", tool, "json", "--setting", m_library.gpu});
}

// ---- b18 Options > Storage: tools/storage.py measures (json) and cleans up (clean <exe>), each in the background ----
QVariantMap Backend::storage() const {
    QVariantMap s = m_storage;
    s.insert("known", !m_storage.isEmpty());
    s.insert("measuring", !m_storageQuery.isNull());
    s.insert("uninstalling", m_uninstalling);
    s.insert("cleaning", m_cleaning);
    s.insert("message", m_storageMessage);
    s.insert("failed", m_storageFailed);
    return s;
}

void Backend::refreshStorage() {
    if (m_storageQuery || m_storageClean) {   // after the one running (a clean-up measures again when it ends)
        m_storageAgain = true;
        return;
    }
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/storage.py";
    const QString py = python();
    if (!QFileInfo(tool).isFile() || py.isEmpty()) {
        m_storageMessage = tr("Storage can't be measured: %1 is missing.").arg(QFileInfo(tool).isFile() ? tr("Python") : tool);
        m_storageFailed = true;
        emit storageChanged();
        return;
    }
    m_storageQuery = new QProcess(this);
    m_storageQuery->setProcessChannelMode(QProcess::SeparateChannels);
    m_storageQuery->setStandardErrorFile(QProcess::nullDevice());
    connect(m_storageQuery, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const QByteArray out = m_storageQuery->readAllStandardOutput();
        m_storageQuery->deleteLater();
        m_storageQuery = nullptr;
        QJsonParseError e;
        const QJsonObject o = QJsonDocument::fromJson(out, &e).object();
        if (status == QProcess::NormalExit && code == 0 && e.error == QJsonParseError::NoError && o.contains("games")) {
            m_storage = o.toVariantMap();
        } else if (m_storageMessage.isEmpty()) {
            m_storageMessage = tr("Storage couldn't be measured.");
            m_storageFailed = true;
        }
        emit storageChanged();
        if (m_storageAgain) {
            m_storageAgain = false;
            refreshStorage();
        }
    });
    m_storageQuery->start(py, {"-I", tool, "json", "--shelf", m_dataDirectory + "/games.json"});
    emit storageChanged();
}

void Backend::cleanStorage(const QString &exe) {
    if (m_storageClean || !m_cleanQueue.isEmpty() || !m_uninstalling.isEmpty())
        return;
    for (const QVariant &v : m_storage.value("games").toList()) {
        const QVariantMap g = v.toMap();
        if ((exe.isEmpty() || g.value("exe").toString() == exe) && g.value("cleanable").toLongLong() > 0)
            m_cleanQueue << g.value("exe").toString();
    }
    if (m_cleanQueue.isEmpty())
        return;
    m_cleanFreed = 0;
    m_cleanErrors.clear();
    m_storageMessage.clear();
    m_storageFailed = false;
    cleanNext();
}

QString Backend::shelfFolder() const {
    if (m_rootPending)
        return {};   // not made yet
    const ShelfRoot r = ShelfRoot::find();
    return r.layout == 2 ? r.root : QString();
}

// ---------------------------------------------------------------- b47: where the Game Shelf folder is
void Backend::beginFolderChoice(const QString &root, const QString &missing) {
    m_rootPending = true;
    m_rootChoice = root;
    m_rootMissing = missing;
    emit foldersChanged();
}

void Backend::adoptIfMoved() {
    const ShelfRoot r = ShelfRoot::find();
    if (m_rootPending || r.layout != 2 || m_dataDirectory != r.shelf)
        return;
    const QString recorded = ShelfRoot::recordedLocation(r.root);
    if (recorded.isEmpty() || QDir::cleanPath(recorded) == r.root)
        return;
    const QString py = python();
    QProcess adopt;
    adopt.start(py, {"-I", recompRepo() + "/tools/move_root.py", "adopt", r.root});
    if (py.isEmpty() || !adopt.waitForFinished(120000) || adopt.exitCode() != 0) {
        qWarning("Game Shelf: the folder was moved from %s, and its files could not be put right: %s", qPrintable(recorded),
                 adopt.readAllStandardError().constData());
        return;
    }
    reloadLibrary();
}

bool Backend::shelfFolderFixed() const {
    return !separateInstall().isEmpty() || !qEnvironmentVariableIsEmpty("SWR_ROOT");
}

QString Backend::shelfFolderFree() const {
    QString up = m_rootPending ? m_rootChoice : ShelfRoot::find().root;
    while (!QFileInfo(up).isDir() && up != QFileInfo(up).path())
        up = QFileInfo(up).path();
    const QStorageInfo disk(up);
    if (!disk.isValid() || disk.bytesAvailable() < 0)
        return {};
    return tr("%1 GB free on that drive").arg(QString::number(disk.bytesAvailable() / 1e9, 'f', disk.bytesAvailable() < 100e9 ? 1 : 0));
}

// the folder a person picked, as a path Game Shelf can use: why not, or "" with *path set
QString Backend::checkedFolder(const QString &pathOrUrl, QString *path) const {
    const QUrl url(pathOrUrl);
    QString p = QDir::cleanPath(url.isLocalFile() ? url.toLocalFile() : pathOrUrl);
    if (!QDir::isAbsolutePath(p))
        return tr("Choose a folder on this PC");
    if (p.contains('"') || p.contains('\n') || p.contains(" #") || p != p.trimmed())
        return tr("That folder's name can't be used: it has a quote or a space followed by # in it. Rename it, or choose another folder");
    const auto inside = [&p](const QString &dir) { const QString d = QDir::cleanPath(dir); return p == d || p.startsWith(d + '/'); };
    if (separateInstall().isEmpty() && inside(recompRepo()))
        return tr("Choose a folder outside Game Shelf's own files");
    if (ShelfRoot::isClaimed(p))
        return tr("That folder belongs to another Game Shelf on this PC (a separate install). Choose another folder.");
    if (!ShelfRoot::isGameShelfFolder(p)) {
        // a place with other things in it (Documents, a drive's top folder): Game Shelf gets a folder of its own inside
        const QDir d(p);
        const bool empty = !d.exists() || d.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        if (!empty || p == "/" || p == QDir::cleanPath(QDir::homePath()))
            p = QDir::cleanPath(p + "/Game Shelf");
        if (ShelfRoot::isClaimed(p))
            return tr("%1 belongs to another Game Shelf on this PC (a separate install). Choose another folder.").arg(p);
        const QDir in(p);
        if (!ShelfRoot::isGameShelfFolder(p) && in.exists() && !in.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
            return tr("%1 is there already and holds other things. Choose another folder.").arg(p);
    }
    QString up = p;
    while (!QFileInfo(up).exists() && up != QFileInfo(up).path())
        up = QFileInfo(up).path();
    const QFileInfo at(up);
    if (!at.isDir() || !at.isWritable() || !at.isExecutable())
        return tr("Game Shelf can't write to that folder: choose one you own");
    if (const int drive = ShelfRoot::driveProblem(up))
        return drive == 1 ? tr("That drive can't hold games: it has no links, which they need. USB sticks and SD cards are often formatted that way (FAT or exFAT). Choose a folder on another drive.")
                          : tr("Programs can't be run from that drive (it is mounted noexec), so games can't be kept there. Choose a folder on another drive.");
    *path = p;
    return {};
}

QString Backend::chooseShelfFolder(const QString &pathOrUrl) {
    if (!m_rootPending)
        return tr("The Game Shelf folder is made already: Options, Folders moves it");
    if (shelfFolderFixed())
        return tr("The Game Shelf folder is set by how this Game Shelf was started, so it can't be changed here");
    QString path;
    const QString why = checkedFolder(pathOrUrl, &path);
    if (!why.isEmpty())
        return why;
    m_rootChoice = path;
    m_rootNote = ShelfRoot::isGameShelfFolder(path) ? tr("That is a Game Shelf folder already: its games, saves and settings will be on the shelf.") : QString();
    emit foldersChanged();
    return {};
}

// the shelf reads root from here on
void Backend::useShelfFolder(const QString &root) {
    m_rootPending = false;
    m_rootMissing.clear();
    m_rootNote.clear();
    m_rootChoice = root;
    m_dataDirectory = root + "/Shelf";
    reloadLibrary();
    emit foldersChanged();
    emit optionsChanged();
    refreshStorage();
}

QString Backend::confirmShelfFolder() {
    if (!m_rootPending)
        return {};
    const QString root = m_rootChoice;
    if (!shelfFolderFixed()) {
        const QString home = QDir::cleanPath(QDir::homePath());
        const QString err = setRecompPath("SWR_ROOT", root == home || root.startsWith(home + '/') ? "~" + root.mid(home.size()) : root);
        if (!err.isEmpty())
            return err;
    }
    if (ShelfRoot::isGameShelfFolder(root)) {
        // one from before (found again, or from another PC): the paths its files hold are put right for where it is now
        ShelfRoot::mark(root);
        const QString recorded = ShelfRoot::recordedLocation(root);
        if (!recorded.isEmpty() && QDir::cleanPath(recorded) != root) {
            QString perr;
            const QString py = python(&perr);
            QProcess adopt;
            adopt.start(py, {"-I", recompRepo() + "/tools/move_root.py", "adopt", root});
            if (py.isEmpty() || !adopt.waitForFinished(120000) || adopt.exitCode() != 0)
                return tr("The folder was found, but its files could not be updated for the new place: %1")
                    .arg(py.isEmpty() ? perr : QString::fromUtf8(adopt.readAllStandardError()).trimmed());
        }
    } else if (!ShelfRoot::make(root)) {
        return tr("The folder could not be made at %1").arg(root);
    }
    useShelfFolder(root);
    return {};
}

QString Backend::moveShelfFolder(const QString &pathOrUrl) {
    const ShelfRoot r = ShelfRoot::find();
    if (m_rootPending || r.layout != 2)
        return tr("There is no Game Shelf folder to move yet");
    if (!separateInstall().isEmpty())
        return tr("This Game Shelf carries its folder with it: close Game Shelf and move the whole folder yourself. Game Shelf finds it when you start it again");
    if (!qEnvironmentVariableIsEmpty("SWR_ROOT"))
        return tr("The Game Shelf folder is set by how this Game Shelf was started (SWR_ROOT), so it can't be moved here");
    if (m_dataDirectory != r.shelf)
        return tr("This shelf was opened from another folder (--data), so its Game Shelf folder can't be moved here");
    if (m_adding || m_identify || m_busy || m_playing || m_moveProcess)
        return tr("Wait until the game that is running or being added is finished");
    QString dest;
    const QString why = checkedFolder(pathOrUrl, &dest);
    if (!why.isEmpty())
        return why;
    if (ShelfRoot::isGameShelfFolder(dest))
        return tr("%1 is a Game Shelf folder already. Choose a new place.").arg(dest);
    QString perr;
    const QString py = python(&perr);
    if (py.isEmpty())
        return perr;
    m_shelfMove = {{"running", true}, {"copied", 0.0}, {"of", 0.0}, {"error", QString()}, {"done", false}, {"dest", dest}};
    emit shelfMoveChanged();
    m_moveProcess = new QProcess(this);
    connect(m_moveProcess, &QProcess::readyReadStandardOutput, this, [this] {
        while (m_moveProcess && m_moveProcess->canReadLine()) {
            const QJsonObject o = QJsonDocument::fromJson(m_moveProcess->readLine()).object();
            if (o.contains("copied")) {
                m_shelfMove["copied"] = o.value("copied").toDouble();
                m_shelfMove["of"] = o.value("of").toDouble();
                emit shelfMoveChanged();
            }
        }
    });
    connect(m_moveProcess, &QProcess::finished, this, [this, dest](int code, QProcess::ExitStatus status) {
        const QString err = QString::fromUtf8(m_moveProcess->readAllStandardError()).trimmed();
        m_moveProcess->deleteLater();
        m_moveProcess = nullptr;
        m_shelfMove["running"] = false;
        if (code != 0 || status != QProcess::NormalExit) {
            m_shelfMove["error"] = err.isEmpty() ? tr("The move did not finish; the folder is where it was") : err;
        } else {
            const QString home = QDir::cleanPath(QDir::homePath());
            const QString cfg = setRecompPath("SWR_ROOT", dest == home || dest.startsWith(home + '/') ? "~" + dest.mid(home.size()) : dest);
            m_shelfMove["error"] = cfg;   // "" when written
            m_shelfMove["done"] = true;
            useShelfFolder(dest);
        }
        emit shelfMoveChanged();
    });
    m_moveProcess->start(py, {"-I", recompRepo() + "/tools/move_root.py", "move", r.root, dest, "--progress"});
    return {};
}

bool Backend::openFolder(const QString &path) {
    return QFileInfo(path).isDir() && QProcess::startDetached("xdg-open", {path});
}

void Backend::uninstallGame(const QString &exe, bool keepSaves) {
    if (m_storageClean || !m_cleanQueue.isEmpty() || !m_uninstalling.isEmpty())
        return;
    QString title = QFileInfo(exe).fileName();
    for (const Game &g : m_library.games)
        if (g.exe == exe)
            title = g.title;
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/storage.py";
    const QString py = python();
    m_storageFailed = true;
    if (playing() || adding())
        m_storageMessage = tr("%1 was not uninstalled: close the game that is running, or wait for Add Game to finish, first.").arg(title);
    else if (!QFileInfo(tool).isFile() || py.isEmpty())
        m_storageMessage = tr("%1 was not uninstalled: the tool for it is missing.").arg(title);
    else
        m_storageFailed = false;
    if (m_storageFailed) {
        emit storageChanged();
        return;
    }
    m_storageMessage.clear();
    m_uninstalling = title;
    emit storageChanged();
    m_storageClean = new QProcess(this);
    m_storageClean->setProcessChannelMode(QProcess::SeparateChannels);
    m_storageClean->setStandardErrorFile(QProcess::nullDevice());
    connect(m_storageClean, &QProcess::finished, this, [this, title](int, QProcess::ExitStatus status) {
        const QByteArray out = m_storageClean->readAllStandardOutput();
        m_storageClean->deleteLater();
        m_storageClean = nullptr;
        m_uninstalling.clear();
        QJsonParseError e;
        const QJsonObject o = QJsonDocument::fromJson(out, &e).object();
        const QString freed = QLocale().formattedDataSize(o.value("freed").toVariant().toLongLong(), 1, QLocale::DataSizeTraditionalFormat);
        const QString saves = o.value("keptSaves").toString();
        if (status == QProcess::NormalExit && e.error == QJsonParseError::NoError && o.value("ok").toBool()) {
            m_storageFailed = false;
            m_storageMessage = saves.isEmpty() ? tr("%1 was uninstalled: %2 freed.").arg(title, freed)
                                               : tr("%1 was uninstalled: %2 freed. Its saves are kept in %3; add the game again and it picks them up.").arg(title, freed, saves);
        } else {
            m_storageFailed = true;
            m_storageMessage = tr("%1: %2").arg(title, o.value("error").toString(tr("the uninstall did not finish")));
        }
        reloadLibrary();   // the list changed first, so the game is off the shelf either way
        emit storageChanged();
        refreshStorage();
    });
    QStringList args{"-I", tool, "remove", exe, "--shelf", m_dataDirectory + "/games.json"};
    if (keepSaves)
        args << "--keep-saves";
    m_storageClean->start(py, args);
}

void Backend::cleanNext() {
    if (m_cleanQueue.isEmpty()) {
        m_cleaning.clear();
        const QString freed = QLocale().formattedDataSize(m_cleanFreed, 1, QLocale::DataSizeTraditionalFormat);
        m_storageFailed = !m_cleanErrors.isEmpty();
        m_storageMessage = m_cleanErrors.isEmpty() ? tr("Cleaned up: %1 freed.").arg(freed)
                                                   : tr("%1 freed. Not cleaned: %2").arg(freed, m_cleanErrors.join("; "));
        emit storageChanged();
        refreshStorage();
        return;
    }
    const QString exe = m_cleanQueue.takeFirst();
    QString title = QFileInfo(exe).fileName();
    for (const QVariant &v : m_storage.value("games").toList())
        if (v.toMap().value("exe").toString() == exe)
            title = v.toMap().value("title").toString();
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/storage.py";
    const QString py = python();
    if (!QFileInfo(tool).isFile() || py.isEmpty()) {
        m_cleanErrors << tr("%1: the clean-up tool is missing").arg(title);
        cleanNext();
        return;
    }
    m_cleaning = title;
    emit storageChanged();
    m_storageClean = new QProcess(this);
    m_storageClean->setProcessChannelMode(QProcess::SeparateChannels);
    m_storageClean->setStandardErrorFile(QProcess::nullDevice());
    connect(m_storageClean, &QProcess::finished, this, [this, title](int, QProcess::ExitStatus status) {
        const QByteArray out = m_storageClean->readAllStandardOutput();
        m_storageClean->deleteLater();
        m_storageClean = nullptr;
        QJsonParseError e;
        const QJsonObject o = QJsonDocument::fromJson(out, &e).object();
        if (status == QProcess::NormalExit && e.error == QJsonParseError::NoError && o.value("ok").toBool())
            m_cleanFreed += o.value("freed").toVariant().toLongLong();
        else
            m_cleanErrors << tr("%1: %2").arg(title, o.value("error").toString(tr("the clean-up did not finish")));
        cleanNext();
    });
    m_storageClean->start(py, {"-I", tool, "clean", exe});
}

// games.json is the shelf's own list: the change is made to it as it is on disk, and the rest is written back unchanged
bool Backend::writeList(const std::function<void(QJsonObject &)> &change) {
    if (m_rootPending && !confirmShelfFolder().isEmpty())   // b47: a change before the folder step was passed takes the folder as shown
        return false;
    const QString path = m_dataDirectory + "/games.json";
    QFile in(path);
    QJsonObject root;
    if (in.exists()) {   // none yet (first run, before any game is added): a new list with just this setting
        if (!in.open(QIODevice::ReadOnly))
            return false;
        QJsonParseError e;
        root = QJsonDocument::fromJson(in.readAll(), &e).object();
        in.close();
        if (e.error != QJsonParseError::NoError)
            return false;
    } else if (!QDir().mkpath(m_dataDirectory)) {
        return false;
    } else {
        root.insert("games", QJsonArray());   // the shape Add Game expects (it appends to "games")
    }
    change(root);
    QSaveFile out(path);   // written beside it and renamed over it: never half a list
    return out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) >= 0 && out.commit();
}

bool Backend::setOption(const QString &key, const QString &value) {
    if (key == "language") {   // b31: "auto" (the desktop's) or a code of the runtime's list
        if (value != "auto" && gameLanguageIndex(value) < 0)
            return false;
        if (!writeList([&](QJsonObject &root) { if (value == "auto") root.remove("language"); else root.insert("language", value); }))
            return false;
        m_library.language = value == "auto" ? QString() : value;
        emit optionsChanged();
        return true;
    }
    static const QMap<QString, QStringList> allowed{{"gpu", {"auto", "dedicated", "integrated", "nvidia", "amd"}},
                                                    {"mode", {"auto", "docked", "handheld"}}, {"buttons", {"switch", "xbox"}},
                                                    {"sounds", {"on", "quiet", "off"}}, {"order", {"recent", "added"}},
                                                    {"joycons", {"pair", "separate"}}, {"memory", {"full", "lean"}},
                                                    {"appearance", {"dark", "light"}}, {"look", {"classic", "layers", "dial", "clean", "cinema", "glass"}}};
    static const QRegularExpression chipId("^[0-9a-f]{4}:[0-9a-f]{4}$");   // one chip, as tools/gpus.py lists it
    if (!allowed.contains(key) || !(allowed[key].contains(value) || (key == "gpu" && chipId.match(value).hasMatch())))
        return false;
    if (key == "look" && (m_busy || m_playing))   // not while a game starts or runs: its pause menu keeps the look it started with
        return false;
    if (!writeList([&](QJsonObject &root) { root.insert(key, value); }))
        return false;
    if (key == "gpu") {
        m_library.gpu = value;
        refreshGpus();   // which chip that is now (Options marks it)
    }
    else if (key == "mode")
        m_library.mode = value;
    else if (key == "sounds")
        m_library.sounds = value;
    else if (key == "appearance")
        m_library.appearance = value;
    else if (key == "look")
        m_library.look = value;
    else if (key == "joycons")
        m_library.joycons = value;
    else if (key == "memory")
        m_library.memory = value;
    else if (key == "order") {
        m_library.order = value;
        reorder();
        emit statsChanged();
    } else
        m_library.buttons = value;
    emit optionsChanged();
    return true;
}

QVariantList Backend::arts() const {
    const auto url = [](const QString &p) { return QFileInfo(p).isFile() ? QUrl::fromLocalFile(p).toString() : QString(); };
    QVariantList out;
    for (const Game &g : m_library.games)
        out.append(QVariantMap{{"cover", url(g.cover)}, {"screenshot", url(g.screenshot)}, {"label", url(g.label)}});
    return out;
}

QString Backend::setArt(int index, const QString &kind, const QString &fileOrUrl) {
    if (index < 0 || index >= m_library.games.size() || !(kind == "cover" || kind == "screenshot" || kind == "label"))
        return tr("Nothing to change");
    const QUrl url(fileOrUrl);
    const QString src = url.isLocalFile() ? url.toLocalFile() : fileOrUrl;
    QImageReader reader(src);
    if (!reader.canRead())
        return tr("That file is not a picture this can show (%1)").arg(QFileInfo(src).fileName());
    const QSize size = reader.size();
    if (size.isValid() && (size.width() < 64 || size.height() < 64))
        return tr("That picture is too small (%1x%2)").arg(size.width()).arg(size.height());
    // a new name each time: the picture shown changes at once (an image is cached by its address)
    const Game &game = m_library.games[index];
    QString ext = QFileInfo(src).suffix().toLower();
    if (ext.isEmpty())
        ext = QString::fromLatin1(reader.format());
    const QString art = artFolderName(m_dataDirectory);   // art, or Covers in a one-folder install (b45)
    const QString rel = QString(art + "/%1-%2-%3.%4").arg(game.id, kind, QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"), ext);
    const QString dst = m_dataDirectory + "/" + rel;
    QDir().mkpath(m_dataDirectory + "/" + art);
    QFile::remove(dst);
    if (!QFile::copy(src, dst))
        return tr("The picture could not be copied into %1").arg(m_dataDirectory + "/" + art);
    const QString id = game.id;
    bool found = false;
    if (!writeList([&](QJsonObject &root) {
            QJsonArray games = root.value("games").toArray();
            for (int i = 0; i < games.size(); i++) {
                QJsonObject g = games[i].toObject();
                if (g.value("id").toString() != id)
                    continue;
                g.insert(kind, rel);
                games[i] = g;
                found = true;
            }
            root.insert("games", games);
        }) || !found)
        return tr("The shelf's list could not be changed");
    Game &g = m_library.games[index];
    (kind == "cover" ? g.cover : kind == "screenshot" ? g.screenshot : g.label) = dst;
    emit artsChanged();
    return {};
}

// The running game is asked (its control socket, as tools/runtime_check.py does) to save its next picture. At 40 s, 90 s, 150 s
// and 240 s of play: openings differ, and one of them is usually a title screen or the game itself. The file goes to the
// session's runtime folder: the command splits at spaces, and a one-folder install's paths have them.
void Backend::requestAutoShot() {
    static const int next[] = {50000, 60000, 90000, 0};
    if (!m_playing || m_current < 0 || m_current >= m_library.games.size() || m_autoShotStep > 3)
        return;
    const QString exe = QFileInfo(m_library.games.at(m_current).exe).canonicalFilePath();
    const QString dir = qEnvironmentVariable("XDG_RUNTIME_DIR", "/tmp");
    qint64 pid = 0;
    for (const QFileInfo &p : QDir("/proc").entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (p.fileName().at(0).isDigit() && QFileInfo(p.filePath() + "/exe").symLinkTarget() == exe) {
            pid = p.fileName().toLongLong();
            break;
        }
    const QString shot = QString("%1/gameshelf-autoshot-%2-%3.png").arg(dir).arg(QCoreApplication::applicationPid()).arg(m_autoShotStep);
    if (pid > 0 && !dir.contains(' ')) {
        const QByteArray path = QString("%1/swr_ctl_%2").arg(dir).arg(pid).toLocal8Bit();
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        const int fd = path.size() < int(sizeof a.sun_path) ? ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
        if (fd >= 0) {
            memcpy(a.sun_path, path.constData(), path.size());
            const timeval t{0, 300000};
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
            const QByteArray cmd = "shot " + shot.toLocal8Bit() + "\n";
            if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 && ::send(fd, cmd.constData(), cmd.size(), MSG_NOSIGNAL) == cmd.size()) {
                char reply[64];
                (void)::recv(fd, reply, sizeof reply, 0);
                QFile::remove(shot);
                m_autoShots << shot;
            }
            ::close(fd);
        }
    }
    if (next[m_autoShotStep])
        m_autoShot.start(next[m_autoShotStep]);
    m_autoShotStep++;
}

// how much there is to see: the spread of brightness over a small copy (a black or one-colour screen: near 0; a logo on
// black: low; a scene: high), nothing for a picture that is almost all dark or all white
double Backend::autoArtScore(const QString &file) {
    const QImage im = QImage(file).scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
    if (im.isNull())
        return 0;
    double sum = 0, sq = 0;
    int dark = 0;
    const int n = im.width() * im.height();
    for (int y = 0; y < im.height(); y++) {
        const uchar *row = im.constScanLine(y);
        for (int x = 0; x < im.width(); x++) {
            sum += row[x];
            sq += double(row[x]) * row[x];
            dark += row[x] < 24;
        }
    }
    const double mean = sum / n, spread = std::sqrt(qMax(0.0, sq / n - mean * mean));
    if (mean < 20 || mean > 240 || dark > n * 0.7)
        return 0;
    return spread;
}

// the box front: the picture filling 1000x1620 (its middle), darkened towards the bottom, the title there
QImage Backend::autoCover(const QImage &shot, const QString &title) {
    QImage cover(1000, 1620, QImage::Format_RGB32);
    cover.fill(Qt::black);
    if (shot.isNull())
        return cover;
    QPainter p(&cover);
    p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform | QPainter::TextAntialiasing);
    // behind: the picture's middle filling the front, blurred (through a small copy) and darkened, so the front has the game's
    // colours; on it the WHOLE picture across the width (a title screen's logo is not cut off at the sides)
    const QImage fill = shot.scaled(250, 405, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const QImage soft = fill.copy((fill.width() - 250) / 2, (fill.height() - 405) / 2, 250, 405)
                            .scaled(16, 26, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                            .scaled(1000, 1620, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    p.drawImage(QPoint(0, 0), soft);
    p.fillRect(0, 0, 1000, 1620, QColor(0, 0, 0, 120));
    const QImage wide = shot.scaledToWidth(1000, Qt::SmoothTransformation);
    const int top = qMax(0, 520 - wide.height() / 2);
    p.drawImage(QPoint(0, top), wide);
    QLinearGradient shade(0, 900, 0, 1620);
    shade.setColorAt(0, QColor(0, 0, 0, 0));
    shade.setColorAt(0.55, QColor(0, 0, 0, 150));
    shade.setColorAt(1, QColor(0, 0, 0, 225));
    p.fillRect(0, 900, 1000, 720, shade);
    QFont f = QGuiApplication::font();
    f.setBold(true);
    const QRect box(70, 1130, 860, 420);
    for (int px = 96; px >= 40; px -= 8) {   // the largest size the whole title fits at
        f.setPixelSize(px);
        p.setFont(f);
        if (p.boundingRect(box, Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap, title).height() <= box.height())
            break;
    }
    p.setPen(Qt::white);
    p.drawText(box, Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap, title);
    return cover;
}

bool Backend::applyAutoArt(int index, const QStringList &shots) {
    if (index < 0 || index >= m_library.games.size())
        return false;
    if (QFileInfo(m_library.games[index].cover).isFile() || QFileInfo(m_library.games[index].screenshot).isFile())
        return false;   // set meanwhile (the Pictures panel): the person's choice stays
    QString best;
    double bestScore = 28;   // below this there is little to see (a logo on black, a loading screen)
    for (const QString &s : shots) {
        const double score = autoArtScore(s);
        if (score > bestScore) {
            bestScore = score;
            best = s;
        }
    }
    if (best.isEmpty())
        return false;
    QImage shot(best);
    if (shot.width() > 1920)
        shot = shot.scaledToWidth(1920, Qt::SmoothTransformation);
    const QString title = m_library.games[index].title;
    const QString tmp = QDir::tempPath() + QString("/gameshelf-autoart-%1").arg(QCoreApplication::applicationPid());
    const QString background = tmp + "-shot.jpg", cover = tmp + "-cover.jpg", label = tmp + "-label.jpg";
    // the cartridge's label is nearly square (CaseTray.qml: 246 x 256): the picture's middle at that shape, so it is not the
    // tall cover cut off there (2026-12-15)
    const QImage mid = shot.scaledToHeight(1040, Qt::SmoothTransformation);
    const QImage square = mid.copy(qMax(0, (mid.width() - 1000) / 2), 0, qMin(1000, mid.width()), 1040);
    QString why;
    if (!shot.convertToFormat(QImage::Format_RGB32).save(background, "JPG", 90) || !autoCover(shot, title).save(cover, "JPG", 90)
        || !square.convertToFormat(QImage::Format_RGB32).save(label, "JPG", 90))
        why = "the pictures could not be written to " + QDir::tempPath();
    if (why.isEmpty())
        why = setArt(index, "screenshot", background);
    if (why.isEmpty())
        why = setArt(index, "cover", cover);
    if (why.isEmpty() && !QFileInfo(m_library.games[index].label).isFile())
        why = setArt(index, "label", label);
    if (!why.isEmpty())
        qWarning("Game Shelf: no pictures from the first play: %s", qPrintable(why));
    const bool done = why.isEmpty();
    QFile::remove(background);
    QFile::remove(cover);
    QFile::remove(label);
    return done;
}

QString Backend::clearArt(int index, const QString &kind) {
    if (index < 0 || index >= m_library.games.size() || !(kind == "cover" || kind == "screenshot" || kind == "label"))
        return tr("Nothing to change");
    const QString id = m_library.games[index].id;
    if (!writeList([&](QJsonObject &root) {
            QJsonArray games = root.value("games").toArray();
            for (int i = 0; i < games.size(); i++) {
                QJsonObject g = games[i].toObject();
                if (g.value("id").toString() == id) {
                    g.insert(kind, "");   // the picture file stays in the art folder
                    games[i] = g;
                }
            }
            root.insert("games", games);
        }))
        return tr("The shelf's list could not be changed");
    Game &g = m_library.games[index];
    (kind == "cover" ? g.cover : kind == "screenshot" ? g.screenshot : g.label).clear();
    emit artsChanged();
    return {};
}

QVariantList Backend::gameShots(int index) const {
    if (index < 0 || index >= m_library.games.size())
        return {};
    const QFileInfo exe(m_library.games[index].exe);
    const GamePaths gp = GamePaths::of(m_library.games[index].exe);
    const QString dir = gp.logs, name = exe.fileName();
    const QString checks = recompGames() + "/checks/run/" + name;   // runtime_check.py's copies (SWR_GAMES)
    QFileInfoList found;
    for (const QString &reports : {dir + "/reports", checks + "/reports"})
        for (const QFileInfo &r : QDir(reports).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (QFileInfo(r.filePath() + "/screen.png").isFile())
                found << QFileInfo(r.filePath() + "/screen.png");
    for (const QFileInfo &f : QDir(gp.screenshots).entryInfoList({"*.png", "*.jpg"}, QDir::Files))
        found << f;
    std::sort(found.begin(), found.end(), [](const QFileInfo &a, const QFileInfo &b) { return a.lastModified() > b.lastModified(); });
    QVariantList out;
    for (const QFileInfo &f : found.mid(0, 24))
        out.append(QUrl::fromLocalFile(f.absoluteFilePath()).toString());
    return out;
}

QString Backend::gameLanguage(int index) const {
    return index >= 0 && index < m_library.games.size() ? m_library.games[index].language : QString();
}

QString Backend::languageCodeFor(const Game &game) const {
    if (!game.language.isEmpty())
        return game.language;
    if (!m_library.language.isEmpty() && m_library.language != "auto")
        return m_library.language;
    return gameLanguageFor(QLocale());   // the desktop's (Translator follows the Omarchy language and sets the default locale)
}

bool Backend::setGameLanguage(int index, const QString &code) {
    if (index < 0 || index >= m_library.games.size() || !(code.isEmpty() || gameLanguageIndex(code) >= 0))
        return false;
    const QString id = m_library.games[index].id;
    bool found = false;
    const bool ok = writeList([&](QJsonObject &root) {   // by id, as setGameMode
        QJsonArray games = root.value("games").toArray();
        for (int i = 0; i < games.size(); i++) {
            QJsonObject g = games[i].toObject();
            if (g.value("id").toString() != id)
                continue;
            if (code.isEmpty())
                g.remove("language");
            else
                g.insert("language", code);
            games[i] = g;
            found = true;
        }
        root.insert("games", games);
    });
    if (!ok || !found)
        return false;
    m_library.games[index].language = code;
    emit optionsChanged();
    return true;
}

QVariantList Backend::gameModes() const {
    QVariantList out;
    for (const Game &game : m_library.games)
        out.append(game.mode);
    return out;
}

// a26: SWR_DOCKED in <exe>.env, read as run-game reads it (it sources the file as shell after the shelf's choice, so the file wins):
// VAR=value lines, # comments, an optional "export ", quotes around the value; the last SWR_DOCKED line counts
static QString envFileValue(const QString &exe, const QString &name, bool *found = nullptr) {
    if (found) *found = false;
    QFile in(GamePaths::of(exe).env);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    QString value;
    const QString key = name + "=";
    for (QString line : QString::fromUtf8(in.readAll()).split('\n')) {
        line = line.trimmed();
        if (line.startsWith("export "))
            line = line.mid(7).trimmed();
        if (!line.startsWith(key))
            continue;
        QString v = line.mid(key.size()).trimmed();
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
            v = v.mid(1, v.size() - 2);
        value = v;
        if (found) *found = true;
    }
    return value;
}

QString Backend::forcedMode(const QString &exe) {
    const QString v = envFileValue(exe, "SWR_DOCKED");
    return v == "1" ? "docked" : v == "0" ? "handheld" : QString();
}

// 2026-12-14: a game known to need more memory than a 16 GB PC has says so in its profile (SWR_NEEDS_RAM_GB=<GB> in run.env,
// copied to <exe>.env by Add Game); the case shows it, in red on a PC with less. Only whole numbers from 4 to 256 count
// 2026-12-15: SWR_NEEDS_RAM_GB_INTEGRATED=<GB> is the same for an integrated graphics chip only (its video memory is the PC's
// memory: Ocarina and Mario Kart World take 15-16 GB there, under 11 on a dedicated card); the larger of the two counts on such a chip
int Backend::needsGB(const QString &exe, bool integrated) {
    auto read = [&](const char *name) {
        bool ok = false;
        const int gb = envFileValue(exe, name).toInt(&ok);
        return ok && gb >= 4 && gb <= 256 ? gb : 0;
    };
    const int any = read("SWR_NEEDS_RAM_GB");
    return integrated ? qMax(any, read("SWR_NEEDS_RAM_GB_INTEGRATED")) : any;
}

// the chip a game would play on now (gpus.py's answer for the Options choice) is an integrated one
bool Backend::playsOnIntegrated() const {
    const QString chosen = m_gpus.value("chosen").toString();
    for (const QVariant &v : m_gpus.value("chips").toList()) {
        const QVariantMap c = v.toMap();
        if (!chosen.isEmpty() && c.value("id").toString() == chosen)
            return c.value("kind") == "integrated";
    }
    return false;
}

// per game {gb, chip}: gb = what it needs on the chip it would play on now (0 = nothing said), chip = true when that is more than it
// needs on any chip (the note then names the integrated chip)
QVariantList Backend::gameNeedsGB() const {
    QVariantList out;
    const bool integrated = playsOnIntegrated();
    for (const Game &game : m_library.games) {
        const int gb = needsGB(game.exe, integrated);
        out.append(QVariantMap{{"gb", gb}, {"chip", integrated && gb > needsGB(game.exe)}});
    }
    return out;
}

QVariantList Backend::gameForcedModes() const {
    QVariantList out;
    for (const Game &game : m_library.games)
        out.append(forcedMode(game.exe));
    return out;
}

QVariantList Backend::gameOwnControls() const {
    QVariantList out;
    for (const Game &game : m_library.games)
        out.append(game.ownControls);
    return out;
}

QVariantMap Backend::gameControlMap(int index) const {
    if (index < 0 || index >= m_library.games.size())
        return controlMap();
    const Game &g = m_library.games[index];
    QVariantMap m = g.ownControls ? controlTable(g.buttonMap, g.keyMap) : controlMap();
    m.insert("own", g.ownControls);
    return m;
}

// the game's entry in games.json, found by its id (the list may have changed on disk), changed in place
bool Backend::writeGameControls(int index, const std::function<void(QJsonObject &)> &change) {
    const QString id = m_library.games[index].id;
    bool found = false;
    const bool ok = writeList([&](QJsonObject &root) {
        QJsonArray games = root.value("games").toArray();
        for (int i = 0; i < games.size(); i++) {
            QJsonObject g = games[i].toObject();
            if (g.value("id").toString() != id)
                continue;
            change(g);
            games[i] = g;
            found = true;
        }
        root.insert("games", games);
    });
    return ok && found;
}

bool Backend::saveGameControls(int index, const QString &buttonMap, const QString &keyMap) {
    if (index < 0 || index >= m_library.games.size())
        return false;
    // the defaults are kept as "" (the runtime's own), as the shelf's are
    const QString layout = m_library.buttons.isEmpty() ? QStringLiteral("switch") : m_library.buttons;
    const QString pad = Bindings::padTable(layout, buttonMap) == Bindings::padTable(layout, {}) && Bindings::padExtraTable(buttonMap).isEmpty()
                            ? QString() : buttonMap;
    const QString keys = Bindings::keyTable(keyMap) == Bindings::keyTable({}) ? QString() : keyMap;
    if (!writeGameControls(index, [&](QJsonObject &g) { g.insert("controls", QJsonObject{{"buttonMap", pad}, {"keyMap", keys}}); }))
        return false;
    Game &game = m_library.games[index];
    game.ownControls = true;
    game.buttonMap = pad;
    game.keyMap = keys;
    emit optionsChanged();
    return true;
}

QPair<QString, QString> Backend::iniControls(const QString &exe) {
    QPair<QString, QString> out;
    QFile in(GamePaths::of(exe).ini);
    if (!in.open(QIODevice::ReadOnly))
        return out;
    for (const QString &line : QString::fromUtf8(in.readAll()).split('\n')) {
        if (line.startsWith("button_map="))
            out.first = line.mid(11).trimmed();
        else if (line.startsWith("key_map="))
            out.second = line.mid(8).trimmed();
    }
    return out;
}

// The pause menu's Controls page (runtime overlay.c, 2026-12-09) writes key_map / button_map into the game's ini while it runs. Changed
// since the launch: they become this game's own controls (as the Controls panel's "this game only"), so the next launch writes them back
// instead of the shelf's. Unchanged: nothing is touched.
void Backend::adoptGameControls(int index) {
    if (index < 0 || index >= m_library.games.size())
        return;
    const QPair<QString, QString> now = iniControls(m_library.games[index].exe);
    if (now == m_launchControls)
        return;
    saveGameControls(index, now.first, now.second);
}

bool Backend::setPlayers(const QString &value) {
    static const QRegularExpression ok("^[0-9A-Za-z_.:\\-|]*$");
    if (value.size() > 400 || !ok.match(value).hasMatch())
        return false;
    if (value == m_library.players)
        return true;
    if (!writeList([&](QJsonObject &root) {
            if (value.isEmpty())
                root.remove("players");
            else
                root.insert("players", value);
        }))
        return false;
    m_library.players = value;
    emit optionsChanged();
    return true;
}

void Backend::adoptPlayers(int index) {
    if (index < 0 || index >= m_library.games.size())
        return;
    QFile in(GamePaths::of(m_library.games[index].exe).ini);
    if (!in.open(QIODevice::ReadOnly))
        return;
    for (const QString &line : QString::fromUtf8(in.readAll()).split('\n'))
        if (line.startsWith("players=")) {
            const QString v = line.mid(8).trimmed();
            if (!v.isEmpty() && v != m_library.players)
                setPlayers(v);
            return;
        }
}

static bool tuningTextOk(const QString &value) {
    static const QRegularExpression ok("^[0-9A-Za-z_.:\\-|,]*$");
    return value.size() <= 1000 && ok.match(value).hasMatch();
}

bool Backend::setPadTuning(const QString &value) {
    if (!tuningTextOk(value))
        return false;
    if (m_library.hasPadTuning && value == m_library.padTuning)
        return true;
    if (!writeList([&](QJsonObject &root) { root.insert("padTuning", value); }))
        return false;
    m_library.padTuning = value;
    m_library.hasPadTuning = true;
    emit optionsChanged();
    return true;
}

QVariantMap Backend::gameTuning(int index) const {
    if (index < 0 || index >= m_library.games.size())
        return {{"own", false}, {"value", m_library.padTuning}};
    const Game &g = m_library.games[index];
    return {{"own", g.ownTuning}, {"value", g.ownTuning ? g.padTuning : m_library.padTuning}};
}

bool Backend::setGamePadTuning(int index, const QString &value) {
    if (index < 0 || index >= m_library.games.size() || !tuningTextOk(value))
        return false;
    if (!writeGameControls(index, [&](QJsonObject &g) { g.insert("padTuning", value); }))
        return false;
    Game &game = m_library.games[index];
    game.ownTuning = true;
    game.padTuning = value;
    emit optionsChanged();
    return true;
}

bool Backend::clearGamePadTuning(int index) {
    if (index < 0 || index >= m_library.games.size())
        return false;
    if (!writeGameControls(index, [](QJsonObject &g) { g.remove("padTuning"); }))
        return false;
    Game &game = m_library.games[index];
    game.ownTuning = false;
    game.padTuning.clear();
    applyControls(game, true);   // the game's ini gets the shelf's tuning back now
    emit optionsChanged();
    return true;
}

QString Backend::iniValue(const QString &exe, const QString &key, bool *found) {
    if (found)
        *found = false;
    QFile in(GamePaths::of(exe).ini);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    for (const QString &line : QString::fromUtf8(in.readAll()).split('\n'))
        if (line.startsWith(key + "=")) {
            if (found)
                *found = true;
            return line.mid(key.size() + 1).trimmed();
        }
    return {};
}

// The pause menu's Controller tuning page (runtime b24) writes pad_tuning= into the game's ini while it runs. Changed since the launch:
// the game's own tuning when it has one, else the shelf's (a controller's feel is the controller's, so it follows it into every game)
void Backend::adoptTuning(int index) {
    if (index < 0 || index >= m_library.games.size())
        return;
    bool found = false;
    const QString now = iniValue(m_library.games[index].exe, "pad_tuning", &found);
    if (!found || now == m_launchTuning)
        return;
    if (m_library.games[index].ownTuning)
        setGamePadTuning(index, now);
    else
        setPadTuning(now);
}

bool Backend::clearGameControls(int index) {
    if (index < 0 || index >= m_library.games.size())
        return false;
    if (!writeGameControls(index, [](QJsonObject &g) { g.remove("controls"); }))
        return false;
    Game &game = m_library.games[index];
    game.ownControls = false;
    game.buttonMap.clear();
    game.keyMap.clear();
    applyControls(game, true);
    emit optionsChanged();
    return true;
}

bool Backend::setGameMode(int index, const QString &value) {
    if (index < 0 || index >= m_library.games.size() || !(value.isEmpty() || value == "docked" || value == "handheld"))
        return false;
    if (!forcedMode(m_library.games[index].exe).isEmpty())   // a26: locked; the case shows why
        return false;
    const QString id = m_library.games[index].id;
    bool found = false;
    const bool ok = writeList([&](QJsonObject &root) {   // the entry is found by its id, not its place: the list may have changed on disk
        QJsonArray games = root.value("games").toArray();
        for (int i = 0; i < games.size(); i++) {
            QJsonObject g = games[i].toObject();
            if (g.value("id").toString() != id)
                continue;
            if (value.isEmpty())
                g.remove("mode");
            else
                g.insert("mode", value);
            games[i] = g;
            found = true;
        }
        root.insert("games", games);
    });
    if (!ok || !found)
        return false;
    m_library.games[index].mode = value;
    emit optionsChanged();
    return true;
}

void Backend::startAgain() {
    const int index = m_crash.value("index", -1).toInt();
    m_crash.clear();
    emit stateChanged();
    play(index);
}

void Backend::clearCrash() {
    if (m_crash.isEmpty())
        return;
    m_crash.clear();
    emit stateChanged();
}

// ---------- jobs run by the user's systemd ----------

// The add and the shader catch-up run as systemd --user jobs (they survive the shelf closing), and those start in the user
// manager's environment, not the shelf's: a shelf started with its own HOME, XDG folders or SWR_* paths (paths.env says the
// environment wins) had its add build into the folders of the user's usual setup instead. And some desktops never hand the
// display to the user manager, which Add Game's test run needs. So the shelf's own values go along (2026-12-03, a5).
// And the graphics chip setting (Options), so the add and the catch-up prepare pipelines for the chip the game will play on
// (SWR_GPU_SETTING: prepare_game -> tools/gpus.py; 2026-12-03, not every chip in the PC).
static QStringList jobEnvironment(const QString &gpu) {
    QStringList args;
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const QString &key : env.keys()) {
        static const QSet<QString> kKeep{"PATH", "HOME", "LANG", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME",
                                         "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_SESSION_TYPE", "XDG_CURRENT_DESKTOP"};
        if (kKeep.contains(key) || key.startsWith("SWR_") || key.startsWith("NXSHADER_"))
            args << "--setenv=" + key + "=" + env.value(key);
    }
    args << "--setenv=SWR_GPU_SETTING=" + (gpu.isEmpty() ? QStringLiteral("auto") : gpu);
    return args;
}

// a13 (2026-12-16): in the one-file download the tools are inside the AppImage's mount, and that mount goes when Game Shelf closes:
// an add left running had its headers and tools taken away under it ("cpu.h: No such file", 5 minutes in). A job that has to
// outlive the shelf is started through the AppImage itself (gameshelf.sh --tool NAME ...), so it holds a mount of its own until
// it ends. Anywhere else (a folder, the developer's build): Python and the tool, as before
static QStringList outlivingTool(const QString &py, const QString &tool) {
    const QString image = qEnvironmentVariable("APPIMAGE"), mount = qEnvironmentVariable("APPDIR");
    if (!image.isEmpty() && !mount.isEmpty() && QFileInfo(image).isExecutable()
        && QFileInfo(tool).canonicalFilePath().startsWith(QFileInfo(mount).canonicalFilePath() + "/"))
        return {image, "--tool", QFileInfo(tool).fileName()};
    return {py, "-u", tool};
}

// ---------- shader catch-up ----------

void Backend::startPrebuild() {
    if (m_busy || m_adding || m_prebuild || m_prebuildDone)
        return;
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/prebuild_all.py";
    const QString py = python();
    if (!QFileInfo(tool).isFile() || py.isEmpty())
        return;
    QStringList args{"--user", "--collect", "--quiet", "--wait", "--unit=gameshelf-prebuild", "-p", "Nice=19", "-p", "CPUWeight=20",
                     "-p", "IOSchedulingClass=idle"};
    args << jobEnvironment(m_library.gpu) << py << "-u" << tool;
    for (const Game &game : m_library.games)
        args << game.exe;
    m_prebuild = new QProcess(this);
    m_prebuild->setStandardOutputFile(QProcess::nullDevice());
    m_prebuild->setStandardErrorFile(QProcess::nullDevice());
    connect(m_prebuild, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (status == QProcess::NormalExit && code == 0)
            m_prebuildDone = true;   // once a session; a stopped one runs again after the next game
        m_prebuild->deleteLater();
        m_prebuild = nullptr;
    });
    m_prebuild->start("systemd-run", args);
}

void Backend::stopPrebuild() {
    m_prebuildTimer.stop();
    if (m_prebuild)
        QProcess::execute("systemctl", {"--user", "stop", "gameshelf-prebuild"});
    stopPipelines();
}

// prepare_game builds a game's pipelines in a scope of its own (a memory cap for the graphics driver), gameshelf-pipelines-<pid>: stopping
// the catch-up or the add reaches it through prepare_game, and this stops it as well, so it never runs beside a game (2026-12-03)
void Backend::stopPipelines() {
    QProcess::execute("systemctl", {"--user", "stop", "gameshelf-pipelines-*.scope"});
}

// ---------- Add Game ----------

QString Backend::addStatusPath() const {
    return ShelfRoot::find().state + "/addgame.json";
}

QString Backend::gamesFolder() const {
    // the folder the last package was picked from (it was one PC's own folder, hard-coded, until 2026-12-02)
    const QString last = QSettings(ShelfRoot::find().state + "/state.ini", QSettings::IniFormat).value("addGame/lastPackageFolder").toString();
    return QUrl::fromLocalFile(!last.isEmpty() && QFileInfo(last).isDir() ? last : QDir::homePath()).toString();
}

QString Backend::buildsFolder() const {
    return recompGames();
}

QString Backend::setBuildsFolder(const QString &pathOrUrl) {
    if (m_adding || m_identify)
        return tr("Wait until the game being added is finished");
    if (buildsFolderFixed())
        return tr("The games folder is set by how this Game Shelf was started (SWR_GAMES), so it can't be changed here");
    const QUrl url(pathOrUrl);
    const QString path = QDir::cleanPath(url.isLocalFile() ? url.toLocalFile() : pathOrUrl);
    if (!QDir::isAbsolutePath(path))
        return tr("Choose a folder on this PC");
    // what paths.env can hold: one line, quoted, no " #" (a comment there)
    if (path.contains('"') || path.contains('\n') || path.contains(" #") || path != path.trimmed())
        return tr("That folder's name can't be used: it has a quote or a space followed by # in it. Rename it, or choose another folder");
    const QString home = QDir::cleanPath(QDir::homePath());
    if (path == "/" || path == home)
        return tr("Choose a folder of its own for the games, not your whole home folder");
    const auto inside = [&path](const QString &dir) { const QString d = QDir::cleanPath(dir); return path == d || path.startsWith(d + '/'); };
    if (inside(recompRepo()))
        return tr("Choose a folder outside Game Shelf's own files");
    QString up = path;
    while (!QFileInfo(up).exists() && up != QFileInfo(up).path())
        up = QFileInfo(up).path();
    const QFileInfo at(up);
    if (up != path && !at.isDir())
        return tr("That folder can't be made there");
    if (!at.isDir() || !at.isWritable() || !at.isExecutable())
        return tr("Game Shelf can't write to that folder: choose one you own");
    if (const int drive = ShelfRoot::driveProblem(up))
        return drive == 1 ? tr("That drive can't hold games: it has no links, which they need. USB sticks and SD cards are often formatted that way (FAT or exFAT). Choose a folder on another drive.")
                          : tr("Programs can't be run from that drive (it is mounted noexec), so games can't be kept there. Choose a folder on another drive.");
    const QString stored = inside(home) ? "~" + path.mid(home.size()) : path;
    const QString err = setRecompPath("SWR_GAMES", stored);
    if (!err.isEmpty())
        return err;
    emit foldersChanged();
    checkSetup();
    return {};
}

static QString stateIni() {
    return ShelfRoot::find().state + "/state.ini";
}

QString Backend::packageFolder() const {
    QSettings s(stateIni(), QSettings::IniFormat);
    const QString chosen = s.value("addGame/packageFolder").toString();
    return !chosen.isEmpty() ? chosen : s.value("addGame/lastPackageFolder").toString();
}

QString Backend::setPackageFolder(const QString &pathOrUrl) {
    const QUrl url(pathOrUrl);
    const QString path = QDir::cleanPath(url.isLocalFile() ? url.toLocalFile() : pathOrUrl);
    if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir())
        return tr("Choose a folder on this PC");
    if (!QFileInfo(path).isReadable())
        return tr("Game Shelf can't read that folder");
    QSettings(stateIni(), QSettings::IniFormat).setValue("addGame/packageFolder", path);
    m_foundPaths.clear();
    m_scanQueue.clear();
    emit scanChanged();
    scanPackages();
    return {};
}

QString Backend::scanKey(const QString &path) const {
    const QFileInfo f(path);
    return path + "|" + QString::number(f.size()) + "|" + QString::number(f.lastModified().toSecsSinceEpoch());
}

QString Backend::scanCachePath() const {
    return ShelfRoot::find().state + "/package-cache.json";
}

void Backend::scanPackages() {
    const QString folder = packageFolder();
    if (!m_scanCacheLoaded) {
        m_scanCacheLoaded = true;
        QFile f(scanCachePath());
        if (f.open(QIODevice::ReadOnly))
            m_scanCache = QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
    }
    QStringList found;
    if (!folder.isEmpty() && QFileInfo(folder).isDir()) {
        static const QStringList kinds{"*.nup", "*.nsp", "*.NUP", "*.NSP"};   // no card images: the loader does not read them as a game
        // the folder and its folders two levels down: "<folder>/NUP files/<Game>/<Game>.nup" is a common way to keep
        // dumps (2026-12-03; one level missed five of six games). Symlinks are not followed
        QStringList dirs{folder};
        for (int level = 0, from = 0; level < 2; ++level) {
            const int to = dirs.size();
            for (int i = from; i < to && dirs.size() < 2000; ++i)
                for (const QFileInfo &d : QDir(dirs[i]).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable, QDir::Name))
                    if (!d.isSymLink())
                        dirs << d.absoluteFilePath();
            from = to;
        }
        for (const QString &d : dirs)
            for (const QFileInfo &f : QDir(d).entryInfoList(kinds, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase))
                if (!found.contains(f.absoluteFilePath()))
                    found << f.absoluteFilePath();
        if (found.size() > 200)   // a whole drive chosen: enough for a list
            found = found.mid(0, 200);
    }
    m_foundPaths = found;
    m_scanErrors.clear();
    m_scanQueue.clear();
    for (const QString &p : found)
        if (!m_scanCache.contains(scanKey(p)))
            m_scanQueue << p;
    emit scanChanged();
    if (!m_scanProc)
        scanNext();
}

void Backend::scanNext() {
    if (m_scanQueue.isEmpty()) {
        emit scanChanged();
        return;
    }
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty() || !QFileInfo(m_library.addGame).isFile()) {
        for (const QString &p : std::as_const(m_scanQueue))
            m_scanErrors.insert(p, QVariantMap{{"error", py.isEmpty() ? pyError : tr("The Add Game command is missing")}});
        m_scanQueue.clear();
        emit scanChanged();
        return;
    }
    const QString path = m_scanQueue.takeFirst();
    const QString key = scanKey(path);
    m_scanProc = new QProcess(this);
    m_scanProc->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_scanProc, &QProcess::finished, this, [this, path, key](int, QProcess::ExitStatus) {
        const QByteArray out = m_scanProc->readAllStandardOutput();
        m_scanProc->deleteLater();
        m_scanProc = nullptr;
        QJsonParseError e;
        const QVariantMap o = QJsonDocument::fromJson(out.trimmed().split('\n').last(), &e).object().toVariantMap();
        if (e.error == QJsonParseError::NoError && o.contains("titleId") && !o.contains("error")) {
            QVariantMap keep;   // what the list shows; "built" / "onShelf" change, so they are worked out when shown
            for (const char *k : {"titleId", "name", "cover"})
                if (o.contains(k)) keep.insert(k, o.value(k));
            m_scanCache.insert(key, keep);
            // only the files still there are kept, so the cache doesn't grow forever
            QVariantMap pruned;
            for (auto it = m_scanCache.cbegin(); it != m_scanCache.cend(); ++it)
                if (QFileInfo::exists(it.key().section('|', 0, -3)))
                    pruned.insert(it.key(), it.value());
            m_scanCache = pruned;
            QDir().mkpath(QFileInfo(scanCachePath()).path());
            QSaveFile f(scanCachePath());
            if (f.open(QIODevice::WriteOnly)) {
                f.write(QJsonDocument(QJsonObject::fromVariantMap(m_scanCache)).toJson(QJsonDocument::Compact));
                f.commit();
            }
        } else {
            m_scanErrors.insert(path, o.contains("error") ? o : QVariantMap{{"error", tr("Add Game could not read the game file")}});
        }
        emit scanChanged();
        scanNext();
    });
    connect(m_scanProc, &QProcess::errorOccurred, this, [this, path](QProcess::ProcessError err) {
        if (err != QProcess::FailedToStart)
            return;
        m_scanProc->deleteLater();
        m_scanProc = nullptr;
        m_scanErrors.insert(path, QVariantMap{{"error", tr("Python could not be started")}});
        emit scanChanged();
        scanNext();
    });
    m_scanProc->start(py, {m_library.addGame, "--identify", path});
    emit scanChanged();
}

QVariantList Backend::foundPackages() const {
    QSet<QString> shelf;
    for (const Game &g : m_library.games)
        shelf.insert(g.titleId.toUpper());
    // the games read fine, by title ID and by file name: a broken copy of one of them is left out of the list (2026-12-03:
    // a cut-short copy of Star Fox sat beside the full one and showed as "Can't be read")
    QSet<QString> goodIds, goodNames;
    for (const QString &p : m_foundPaths)
        if (m_scanCache.contains(scanKey(p))) {
            goodIds.insert(m_scanCache.value(scanKey(p)).toMap().value("titleId").toString().toUpper());
            goodNames.insert(QFileInfo(p).fileName().toLower());
        }
    static const QRegularExpression bracketId("\\[([0-9A-Fa-f]{16})\\]");
    QSet<QString> shown;   // the same game at the same size in two places (a copy of a copy): listed once
    QVariantList out;
    for (const QString &p : m_foundPaths) {
        if (m_scanCache.contains(scanKey(p))) {
            const QString same = m_scanCache.value(scanKey(p)).toMap().value("titleId").toString().toUpper()
                                 + "|" + QString::number(QFileInfo(p).size());
            if (shown.contains(same))
                continue;
            shown.insert(same);
        }
        if (m_scanErrors.contains(p) && !m_scanCache.contains(scanKey(p))) {
            const QString name = QFileInfo(p).fileName();
            const QRegularExpressionMatch m = bracketId.match(name);
            if (goodNames.contains(name.toLower()) || (m.hasMatch() && goodIds.contains(m.captured(1).toUpper())))
                continue;
        }
        const QFileInfo f(p);
        QVariantMap e{{"path", p}, {"file", f.fileName()}, {"sizeGB", double(f.size()) / (1024.0 * 1024 * 1024)}};
        const QString key = scanKey(p);
        if (m_scanCache.contains(key)) {
            const QVariantMap c = m_scanCache.value(key).toMap();
            for (auto it = c.cbegin(); it != c.cend(); ++it)
                e.insert(it.key(), it.value());
            e.insert("onShelf", shelf.contains(c.value("titleId").toString().toUpper()));
        } else if (m_scanErrors.contains(p)) {
            const QVariantMap c = m_scanErrors.value(p);
            e.insert("error", c.value("error"));
            e.insert("detail", c.value("detail"));
            // cut short (a copy that stopped early): nup.py says a part "extends past the package", nsp.py "is cut short"
            const QString err = c.value("error").toString();
            if (err.contains("past the package") || err.contains("cut short"))
                e.insert("incomplete", true);
        } else {
            e.insert("checking", true);
        }
        out << e;
    }
    return out;
}

// started once the library is known (the constructor, and again harmlessly at each reload)
void Backend::joy2Start() {
    j2s_keep(QFile::encodeName(m_dataDirectory + "/joy2-pads.tsv").constData());
    if (!m_joy2Poll.isActive()) {
        connect(&m_joy2Poll, &QTimer::timeout, this, &Backend::joy2Refresh);
        m_joy2Poll.start(500);
    }
    joy2Refresh();
    // Switch 2 Joy-Cons on the home screen (joy2/joy2_shelf.c): the search tool is the recompiler's. Not on a shelf whose launch script
    // is missing or a stand-in (a test shelf's /usr/bin/true), and GAMESHELF_JOY2=0 keeps it off
    if (qgetenv("GAMESHELF_JOY2") != "0" && qgetenv("QT_QPA_PLATFORM") != "offscreen" && QFileInfo(m_library.runGame).fileName() == "run-game" && QFileInfo(m_library.runGame).isExecutable())
        j2s_start("python3", qEnvironmentVariableIsSet("GAMESHELF_JOY2_FIND") ? qgetenv("GAMESHELF_JOY2_FIND").constData()   // tests: another copy of the tool
                                                                              : QFile::encodeName(recompRepo() + "/tools/joy2/joy2_find.py").constData());
    static bool watched = false;
    if (!watched) {
        watched = true;
        j2s_away(QGuiApplication::applicationState() != Qt::ApplicationActive);
        connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [](Qt::ApplicationState s) { j2s_away(s != Qt::ApplicationActive); });
    }
}

void Backend::joy2Refresh() {
    QVariantList rows;
    char addr[18];
    int right = -1;
    for (int i = 0, st; (st = j2s_row(i, addr, &right)) >= 0; i++)
        rows << QVariantMap{{"address", QString::fromLatin1(addr)}, {"joy2", true}, {"paired", true}, {"connected", st == 2}, {"busy", st == 1},
                            {"name", right < 0 ? tr("Switch 2 Joy-Con") : right ? tr("Right Joy-Con 2") : tr("Left Joy-Con 2")},
                            {"kind", right < 0 ? "joycon2-pair" : right ? "joycon2-right" : "joycon2-left"}};
    if (rows != m_joy2Pads) {
        m_joy2Pads = rows;
        emit joy2PadsChanged();
    }
}

void Backend::forgetJoy2(const QString &address) {
    j2s_drop(address.toLatin1().constData());
    joy2Refresh();
}

void Backend::reloadLibrary() {
    m_library = Library::load(m_dataDirectory);
    joy2Start();
    m_gameMaps.clear();
    for (const Game &game : m_library.games)
        m_gameMaps.append(game.toMap());
    emit gamesChanged();
    refreshStats();
    syncLaunchers();
}

// ---------------------------------------------------------------- b29: a game straight from the app launcher
void Backend::Play(const QString &id) {
    for (int i = 0; i < m_library.games.size(); i++)
        if (m_library.games[i].id == id) {
            emit playRequested(i);
            return;
        }
    emit raiseRequested();
}

QString Backend::launcherDir() {
    const QString xdg = qEnvironmentVariable("XDG_DATA_HOME");
    return (xdg.startsWith('/') ? xdg : QDir::homePath() + "/.local/share") + "/applications";
}

QString Backend::launcherPath(int index) const {
    static const QRegularExpression ok("^[A-Za-z0-9_-]{1,64}$");
    if (index < 0 || index >= m_library.games.size() || !ok.match(m_library.games[index].id).hasMatch())
        return {};
    return launcherDir() + "/gameshelf-game-" + m_library.games[index].id + ".desktop";
}

QString Backend::desktopExec(const QStringList &args) {
    static const QRegularExpression plain("^[A-Za-z0-9_./:+=,@-]+$");
    QStringList out;
    for (QString a : args) {
        if (!plain.match(a).hasMatch()) {
            for (const char *c : {"\\", "\"", "`", "$"})
                a.replace(QLatin1String(c), QLatin1String("\\") + QLatin1String(c));
            a = '"' + a + '"';
        }
        out << a;
    }
    // then the value's own escapes: a backslash is written twice, and % (a field code) as %%
    return out.join(' ').replace("\\", "\\\\").replace("%", "%%");
}

QString Backend::desktopEntry(const QString &title, const QString &exec, const QString &icon, const QString &id, const QString &data) {
    const auto line = [](QString v) { return v.replace('\n', ' ').replace('\r', ' '); };
    return QString("[Desktop Entry]\n"
                   "Type=Application\n"
                   "Name=%1\n"
                   "Comment=%2\n"
                   "Exec=%3\n"
                   "Icon=%4\n"
                   "Terminal=false\n"
                   "Categories=Game;\n"
                   "StartupWMClass=gameshelf\n"
                   "X-GameShelf-Game=%5\n"
                   "X-GameShelf-Data=%6\n")
        .arg(line(title), line(tr("Play with Game Shelf")), exec, line(icon), line(id), line(data));
}

static QString entryValue(const QString &path, const QString &key) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 65536)
        return {};
    for (const QByteArray &l : f.readAll().split('\n'))
        if (l.startsWith(key.toUtf8() + '='))
            return QString::fromUtf8(l.mid(key.size() + 1)).trimmed();
    return {};
}

bool Backend::hasLauncher(int index) const {
    const QString p = launcherPath(index);
    return !p.isEmpty() && entryValue(p, "X-GameShelf-Data") == m_dataDirectory;
}

QString Backend::setLauncher(int index, bool on) {
    const QString p = launcherPath(index);
    if (p.isEmpty())
        return tr("This game can't have an app launcher entry: its id has characters a file name can't hold");
    if (QFileInfo::exists(p) && entryValue(p, "X-GameShelf-Data") != m_dataDirectory)
        return tr("%1 was not made by Game Shelf, so it was left as it is").arg(p);
    if (!on) {
        if (QFileInfo::exists(p) && !QFile::remove(p))
            return tr("Could not remove %1").arg(p);
        emit launchersChanged();
        return {};
    }
    const Game &game = m_library.games[index];
    QString app = qEnvironmentVariable("APPIMAGE");   // the one-file download (a13), else this program
    if (app.isEmpty())
        app = QCoreApplication::applicationFilePath();
    QStringList args;
    if (!qEnvironmentVariableIsEmpty("SWR_INSTALL"))   // a separate install named by the environment: the entry has to name it too
        args << "env" << "SWR_INSTALL=" + separateInstall();
    args << app;
    if (m_dataDirectory != ShelfRoot::find().shelf)   // the shelf a plain start opens
        args << "--data" << m_dataDirectory;
    args << "--play" << game.id;
    const QString icon = QFileInfo(game.cover).isFile() ? game.cover : QStringLiteral("gameshelf");
    QDir().mkpath(launcherDir());
    QSaveFile f(p);
    if (!f.open(QIODevice::WriteOnly) || f.write(desktopEntry(game.title, desktopExec(args), icon, game.id, m_dataDirectory).toUtf8()) < 0 ||
        !f.commit())
        return tr("Could not write %1").arg(p);
    emit launchersChanged();
    return {};
}

// a game gone from the shelf takes its entry with it; the others follow a new title or cover (only this shelf's entries)
void Backend::syncLaunchers() {
    const QDir dir(launcherDir());
    QStringList ids;
    for (const Game &g : m_library.games)
        ids << g.id;
    bool changed = false;
    for (const QString &n : dir.entryList({"gameshelf-game-*.desktop"}, QDir::Files)) {
        const QString p = dir.filePath(n);
        if (entryValue(p, "X-GameShelf-Data") != m_dataDirectory)
            continue;
        const int i = ids.indexOf(entryValue(p, "X-GameShelf-Game"));
        if (i < 0 || launcherPath(i) != p) {
            QFile::remove(p);
            changed = true;
        } else {
            setLauncher(i, true);
        }
    }
    if (changed)
        emit launchersChanged();
}



void Backend::checkSetup() {
    if (m_setupCheck)
        return;
    const QString tool = QFileInfo(m_library.addGame).absolutePath() + "/setup_check.py";
    auto fail = [this](const QString &message, const QString &detail = {}) {
        m_setup = QVariantMap{{"ok", false}, {"error", message}, {"detail", detail}};
        emit setupChanged();
    };
    if (!QFileInfo(tool).isFile())
        return fail(tr("The setup check is missing: %1").arg(tool));
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty())
        return fail(pyError);
    m_setupCheck = new QProcess(this);
    m_setupCheck->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_setupCheck, &QProcess::finished, this, [this, fail](int code, QProcess::ExitStatus status) {
        const QByteArray out = m_setupCheck->readAllStandardOutput();
        const QByteArray err = m_setupCheck->readAllStandardError();
        m_setupCheck->deleteLater();
        m_setupCheck = nullptr;
        QJsonParseError e;
        const QJsonObject o = QJsonDocument::fromJson(out, &e).object();
        // exit 0 = ready to play, 1 = something is missing: both carry the report; anything else is a broken check
        if (status != QProcess::NormalExit || (code != 0 && code != 1) || e.error != QJsonParseError::NoError || !o.contains("checks"))
            return fail(tr("The setup check did not finish"), QString::fromUtf8(err.right(1200)));
        m_setup = o.toVariantMap();
        emit setupChanged();
        refreshGpus();   // the setup check just asked Vulkan (gpus.py's cache is warm): the Options panel's chips
    });
    connect(m_setupCheck, &QProcess::errorOccurred, this, [this, fail](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        m_setupCheck->deleteLater();
        m_setupCheck = nullptr;
        fail(tr("Python could not be started"));
    });
    m_setupCheck->start(py, {"-I", tool, "--json"});
    emit setupChanged();
}

QString Backend::installPackages(const QStringList &packages) {
    if (m_install)
        return tr("An install is already running");
    if (packages.isEmpty())
        return tr("Nothing was chosen");
    const QVariantMap inst = m_setup.value("installer").toMap();
    const QString pkexec = inst.value("pkexec").toString();
    const QStringList argv = inst.value("argv").toStringList();
    // the command must be one setup_check gives, exactly: the program at an absolute path, then its fixed install words
    static const QMap<QString, QStringList> forms{{"apt-get", {"install", "-y"}}, {"pacman", {"-S", "--needed", "--noconfirm"}},
                                                  {"dnf", {"install", "-y"}}, {"zypper", {"--non-interactive", "install"}}};
    const QFileInfo prog(argv.value(0));
    if (pkexec.isEmpty() || !QFileInfo(pkexec).isAbsolute() || QFileInfo(pkexec).fileName() != "pkexec" || argv.isEmpty()
        || !prog.isAbsolute() || !forms.contains(prog.fileName()) || argv.mid(1) != forms.value(prog.fileName()))
        return tr("Installing isn't available on this system: install what is missing the way your system does it");
    // and only names the report lists for a check that needs them
    QSet<QString> offered;
    for (const QVariant &v : m_setup.value("checks").toList()) {
        const QVariantMap c = v.toMap();
        if (c.value("state").toString() != "ok")
            for (const QString &p : c.value("packages").toStringList())
                offered.insert(p);
    }
    static const QRegularExpression plain(R"(^[A-Za-z0-9][A-Za-z0-9.+_-]*$)");
    QStringList chosen;
    for (const QString &p : packages) {
        if (!offered.contains(p) || !plain.match(p).hasMatch())
            return tr("%1 is not one of the things the check found missing, so it was not installed").arg(p);
        if (!chosen.contains(p))
            chosen << p;
    }
    m_installResult.clear();
    m_install = new QProcess(this);
    m_install->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_install, &QProcess::finished, this, [this, chosen](int code, QProcess::ExitStatus status) {
        const QString out = QString::fromUtf8(m_install->readAll()).right(6000);
        m_install->deleteLater();
        m_install = nullptr;
        const bool ok = status == QProcess::NormalExit && code == 0;
        // pkexec: 126 = the password prompt was closed or not allowed, 127 = not authorised
        // pkexec without a desktop password agent fails at once (127): say that, not "the prompt was closed"
        const bool noAgent = out.contains("No authentication agent", Qt::CaseInsensitive);
        // pacman "there is nothing to do", apt "0 newly installed", dnf / zypper "Nothing to do": it was all there already
        static const QRegularExpression nothing(R"(there is nothing to do|^0 upgraded, 0 newly installed|Nothing to do)",
                                                QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
        const QString message = ok && nothing.match(out).hasMatch() ? tr("Already installed: %1. Nothing was changed.").arg(chosen.join(", "))
            : ok ? tr("Installed: %1").arg(chosen.join(", "))
            : noAgent ? tr("Nothing was installed: this desktop has no password prompt for installing (a polkit agent). Install the packages in a terminal with the command shown.")
            : (code == 126 || code == 127) ? tr("Nothing was installed: the password prompt was closed or the password wasn't accepted")
            : tr("The install did not finish (exit code %1). What the package manager said is below.").arg(code);
        m_installResult = QVariantMap{{"ok", ok}, {"message", message}, {"output", out}, {"packages", chosen}};
        emit installChanged();
        checkSetup();   // see what is there now
    });
    connect(m_install, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        m_install->deleteLater();
        m_install = nullptr;
        m_installResult = QVariantMap{{"ok", false}, {"message", tr("The system's password prompt could not be started (pkexec). Install the packages in a terminal with the command shown.")}, {"output", QString()}};
        emit installChanged();
    });
    m_install->start(pkexec, argv + chosen);
    emit installChanged();
    return {};
}

void Backend::clearInstallResult() {
    m_installResult.clear();
    emit installChanged();
}

void Backend::identifyPackage(const QString &pathOrUrl) {
    if (m_adding || m_identify)
        return;
    const QUrl url(pathOrUrl);
    const QString path = url.isLocalFile() ? url.toLocalFile() : pathOrUrl;
    if (QFileInfo(path).isFile()) {
        QSettings(ShelfRoot::find().state + "/state.ini", QSettings::IniFormat).setValue("addGame/lastPackageFolder", QFileInfo(path).absolutePath());
        emit foldersChanged();
        emit scanChanged();   // with no folder chosen, the list follows the last file picked
    }
    m_addInfo = QVariantMap{{"package", path}};
    m_addStatus.clear();
    m_identify = new QProcess(this);
    m_identify->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_identify, &QProcess::finished, this, [this, path](int, QProcess::ExitStatus) {
        const QByteArray out = m_identify->readAllStandardOutput();
        const QByteArray err = m_identify->readAllStandardError();
        m_identify->deleteLater();
        m_identify = nullptr;
        QJsonParseError e;
        const QJsonObject o = QJsonDocument::fromJson(out.trimmed().split('\n').last(), &e).object();
        if (e.error != QJsonParseError::NoError)
            m_addInfo = QVariantMap{{"package", path}, {"error", tr("Add Game could not read the game file")},
                                    {"detail", QString::fromUtf8(err.right(1200))}};
        else
            m_addInfo = o.toVariantMap();
        if (!m_addInfo.contains("package"))   // an error answer doesn't name the file
            m_addInfo.insert("package", path);
        emit addChanged();
    });
    connect(m_identify, &QProcess::errorOccurred, this, [this, path](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        m_identify->deleteLater();
        m_identify = nullptr;
        m_addInfo = QVariantMap{{"package", path}, {"error", tr("Python could not be started")}};
        emit addChanged();
    });
    emit addChanged();
    if (!QFileInfo(m_library.addGame).isFile()) {
        m_identify->deleteLater();
        m_identify = nullptr;
        m_addInfo = QVariantMap{{"package", path}, {"error", tr("The Add Game command is missing: %1").arg(m_library.addGame)}};
        emit addChanged();
        return;
    }
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty()) {
        m_identify->deleteLater();
        m_identify = nullptr;
        m_addInfo = QVariantMap{{"package", path}, {"error", pyError}};
        emit addChanged();
        return;
    }
    m_identify->start(py, {m_library.addGame, "--identify", path});
}

void Backend::startAdd(bool rebuild, bool resume) {
    const QString package = m_addInfo.value("package").toString();
    if (m_adding || package.isEmpty() || m_addInfo.contains("error"))
        return;
    if (m_rootPending && !confirmShelfFolder().isEmpty())
        return;
    QString pyError;
    const QString py = python(&pyError);
    if (py.isEmpty()) {
        m_addStatus = QVariantMap{{"state", "failed"}, {"message", tr("The build could not be started")}, {"detail", pyError}};
        emit addChanged();
        return;
    }
    stopPrebuild();   // the add translates its own shaders
    QFile::remove(addStatusPath());   // (the old add's status, replaced by this one's)
    QStringList args{"--user", "--collect", "--quiet", "--unit=gameshelf-addgame", "-p", "Nice=10"};
    args << jobEnvironment(m_library.gpu) << outlivingTool(py, m_library.addGame) << package << "--status" << addStatusPath();
    if (rebuild)
        args << "--rebuild";
    if (resume)
        args << "--resume";
    QProcess launcher;
    launcher.start("systemd-run", args);
    launcher.waitForFinished(15000);
    if (launcher.exitStatus() != QProcess::NormalExit || launcher.exitCode() != 0) {
        m_addStatus = QVariantMap{{"state", "failed"}, {"message", tr("The build could not be started")},
                                  {"detail", QString::fromUtf8(launcher.readAllStandardError().right(1200))}};
        emit addChanged();
        return;
    }
    m_adding = true;
    m_startPolls = 0;
    m_addStatus = QVariantMap{{"state", "starting"}, {"message", tr("Starting…")}, {"title", m_addInfo.value("name")}};
    emit addChanged();
    m_addPoll.start();
}

void Backend::pollAdd() {
    QFile status(addStatusPath());
    if (status.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(status.readAll()).object();
        if (!o.isEmpty())
            m_addStatus = o.toVariantMap();
    }
    const QString state = m_addStatus.value("state").toString();
    // addgame.py writes its status within a second of starting; none after 20 s means it never ran
    if (state == "starting" && !status.exists() && ++m_startPolls > 20) {
        m_addStatus["state"] = "failed";
        m_addStatus["message"] = tr("The build did not start");
        m_addStatus["detail"] = tr("Press Try again. If it still does not start, restart the PC. (Details: journalctl --user -u gameshelf-addgame)");
    }
    // A running add whose process is gone was stopped (cancelled, or killed with the session).
    const qint64 pid = m_addStatus.value("pid").toLongLong();
    const bool gone = pid > 0 && !QFileInfo::exists(QString("/proc/%1").arg(pid));
    // Its last step (shaders, textures) runs with the game on the shelf already: show it now, with Play. Stopped there (Play, Stop
    // for now, the session ending), the add is done: the background catch-up (prebuild_all -> prepare_game) finishes the rest.
    if (state == "preparing" && !m_preparingShown) {
        m_preparingShown = true;
        reloadLibrary();
        emit artsChanged();
    }
    if (state == "preparing" && gone) {
        m_addStatus["state"] = "done";
        // (the panel's heading already says it is on the shelf: this is what it adds)
        m_addStatus["message"] = tr("Ready to play. Getting it ready was stopped part way: the rest is done in the background while the shelf is idle.");
        m_addStatus["detail"] = QString();
        m_prebuildDone = false;
    }
    if ((state == "running" || state == "starting") && gone) {
        m_addStatus["state"] = "failed";
        m_addStatus["message"] = tr("The build stopped before it finished");
        m_addStatus["detail"] = tr("It was cancelled, or the PC restarted while it ran. Try again picks up at the step it stopped in.");
    }
    const QString now = m_addStatus.value("state").toString();
    if (now == "done" || now == "failed") {
        m_addPoll.stop();
        m_adding = false;
        m_preparingShown = false;
        if (now == "done") {
            reloadLibrary();
            emit artsChanged();
        }
    }
    emit addChanged();
}

void Backend::cancelAdd() {
    if (!m_adding)
        return;
    QProcess::execute("systemctl", {"--user", "stop", "gameshelf-addgame"});
    stopPipelines();
    pollAdd();
}

void Backend::clearAdd() {
    if (m_adding || m_identify)
        return;
    m_addInfo.clear();
    m_addStatus.clear();
    QFile::remove(addStatusPath());
    emit addChanged();
}

QVariantMap Backend::controlMap() const { return controlTable(m_library.buttonMap, m_library.keyMap); }

QVariantMap Backend::controlTable(const QString &buttonMap, const QString &keyMap) const {
    const QString layout = m_library.buttons.isEmpty() ? QStringLiteral("switch") : m_library.buttons;
    const auto pad = Bindings::padTable(layout, buttonMap);
    QVariantList padRows;
    const auto extras = Bindings::padExtraTable(buttonMap);
    for (const QString &a : Bindings::padActions())
        padRows.append(QVariantMap{{"action", a}, {"physical", pad.value(a)}, {"extras", extras.value(a)}});
    const auto keys = Bindings::keyTable(keyMap);
    QVariantList keyRows;
    for (const QString &a : Bindings::keyActions()) {
        QVariantList ks;
        for (const QString &k : keys.value(a))
            ks.append(QVariantMap{{"name", k}, {"label", Bindings::keyLabel(k)}});
        keyRows.append(QVariantMap{{"action", a}, {"keys", ks}});
    }
    return {{"layout", layout}, {"pad", padRows}, {"keys", keyRows}, {"buttonMap", buttonMap}, {"keyMap", keyMap},
            {"padCustom", pad != Bindings::padTable(layout, {}) || !extras.isEmpty()},
            {"keysCustom", keys != Bindings::keyTable({})}};
}

QString Backend::padRebind(const QString &buttonMap, const QString &action, const QString &physical) const {
    const QString layout = m_library.buttons.isEmpty() ? QStringLiteral("switch") : m_library.buttons;
    return Bindings::padBind(layout, buttonMap, action, physical);
}

QString Backend::keyRebind(const QString &keyMap, const QString &action, const QString &key) const {
    return Bindings::keyBind(keyMap.trimmed().isEmpty() ? Bindings::keyDefault() : keyMap, action, key);
}

bool Backend::saveControls(const QString &buttonMap, const QString &keyMap) {
    // the defaults are saved as "" (the runtime's own), so a reset leaves nothing behind in the ini
    const QString layout = m_library.buttons.isEmpty() ? QStringLiteral("switch") : m_library.buttons;
    const QString pad = Bindings::padTable(layout, buttonMap) == Bindings::padTable(layout, {}) && Bindings::padExtraTable(buttonMap).isEmpty()
                            ? QString() : buttonMap;
    const QString keys = Bindings::keyTable(keyMap) == Bindings::keyTable({}) ? QString() : keyMap;
    if (!writeList([&](QJsonObject &root) { root.insert("buttonMap", pad); root.insert("keyMap", keys); }))
        return false;
    m_library.buttonMap = pad;
    m_library.keyMap = keys;
    m_library.hasButtonMap = m_library.hasKeyMap = true;
    emit optionsChanged();
    return true;
}

bool Backend::setControl(const QString &jsonKey, const QString &value) {
    if (!writeList([&](QJsonObject &root) { root.insert(jsonKey, value); }))
        return false;
    if (jsonKey == "buttonMap") {
        m_library.buttonMap = value;
        m_library.hasButtonMap = true;
    } else {
        m_library.keyMap = value;
        m_library.hasKeyMap = true;
    }
    emit optionsChanged();
    return true;
}

bool Backend::bindButton(const QString &action, const QString &physical) {
    if (!Bindings::padActions().contains(action) || !Bindings::padPhysical().contains(physical))
        return false;
    const QString layout = m_library.buttons.isEmpty() ? QStringLiteral("switch") : m_library.buttons;
    return setControl("buttonMap", Bindings::padBind(layout, m_library.buttonMap, action, physical));
}

bool Backend::bindKey(const QString &action, const QString &key) {
    if (!Bindings::keyActions().contains(action) || key.isEmpty() || Bindings::keyReserved(key))
        return false;
    // the defaults written out in full the first time: the ini then says exactly what each key does
    const QString from = m_library.keyMap.trimmed().isEmpty() ? Bindings::keyDefault() : m_library.keyMap;
    return setControl("keyMap", Bindings::keyBind(from, action, key));
}

bool Backend::clearKey(const QString &action) {
    if (!Bindings::keyActions().contains(action))
        return false;
    const QString from = m_library.keyMap.trimmed().isEmpty() ? Bindings::keyDefault() : m_library.keyMap;
    return setControl("keyMap", Bindings::keyClear(from, action));
}

bool Backend::resetControls(const QString &kind) {
    if (kind == "pad")
        return setControl("buttonMap", QString());
    if (kind == "keys")
        return setControl("keyMap", QString());
    return false;
}

bool Backend::keyReserved(const QString &key) const { return Bindings::keyReserved(key); }

int Backend::keyMaxPerAction() const { return Bindings::keyMaxPerAction(); }

QString Backend::keyLabel(const QString &key) const { return Bindings::keyLabel(key); }
