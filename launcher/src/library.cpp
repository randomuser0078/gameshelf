#include <cerrno>
#include <sys/statvfs.h>
#include <unistd.h>
#include <QColor>
#include <QCoreApplication>
#include <algorithm>
#include "library.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

QString expandHome(const QString &path) {
    if (path == "~")
        return QDir::homePath();
    if (path.startsWith("~/"))
        return QDir::homePath() + path.mid(1);
    return path;
}

QString recompRepo() {
    // a release folder (tools/release/make_release.py, 2026-12-02) holds the recompiler beside Game Shelf: <release>/recomp,
    // Game Shelf in <release>/gameshelf. Used when neither SWR_REPO nor paths.env says otherwise; else the developer's checkout
    QString fallback = "~/Projects/gameshelf-recomp";
    if (QCoreApplication::instance()) {
        const QString beside = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../recomp");
        if (QFileInfo(beside + "/tools/addgame.py").isFile())
            fallback = beside;
    }
    return recompPath("SWR_REPO", fallback);
}
QString recompGames() { return ShelfRoot::find().games; }   // tools/swrpaths.py GAMES

static QString firstLineOf(const QString &path, int most) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readLine(most)).trimmed() : QString();
}
static QString firstLine(const QString &path) { return firstLineOf(path, 16); }

// A separate install (the recompiler's tools/swrpaths.py, 2026-12-15): SWR_INSTALL, else the first line of the file
// 'separate-install' in the release folder (the one that holds gameshelf/ and recomp/); '.' or a relative path counts from there
QString separateInstall() {
    QString v = qEnvironmentVariable("SWR_INSTALL");
    if (!v.isEmpty())
        return QDir::cleanPath(QDir(expandHome(v)).absolutePath());
    if (!QCoreApplication::instance())
        return {};
    const QString base = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/..");
    v = firstLineOf(base + "/separate-install", 4096);
    return v.isEmpty() ? QString() : QDir::cleanPath(QDir(base).absoluteFilePath(expandHome(v)));
}

static QString xdgDir(const char *var, const QString &fallback) {
    const QString v = qEnvironmentVariable(var);
    return v.isEmpty() ? QDir::homePath() + fallback : v;
}

ShelfRoot ShelfRoot::find() {
    ShelfRoot r;
    const QString separate = separateInstall();
    r.root = separate.isEmpty() ? recompPath("SWR_ROOT", "~/Games/Game Shelf") : separate;
    const QString games = recompPath("SWR_GAMES", QString());   // "." when nothing names it
    const bool gamesNamed = !qEnvironmentVariable("SWR_GAMES").isEmpty() || games != QDir::cleanPath(QString());
    // a separate install: one folder even before it is made. A separate install's folder is nobody else's (b47): an ordinary
    // install does not take it for its own, even at the default place
    r.claimed = separate.isEmpty() && QFileInfo(r.root + "/System/separate").isFile();
    if (!separate.isEmpty() || (!r.claimed && firstLine(r.root + "/layout") == "2")) {
        r.layout = 2;
        r.games = gamesNamed ? games : r.root + "/Games";
        r.shelf = r.root + "/Shelf";
        r.backups = r.shelf + "/Backups";
        r.state = r.root + "/System/Add Game";
    } else {
        r.games = recompPath("SWR_GAMES", "~/Games/Game Shelf");
        r.shelf = xdgDir("XDG_DATA_HOME", "/.local/share") + "/gameshelf";
        r.backups = r.shelf;
        r.state = xdgDir("XDG_STATE_HOME", "/.local/state") + "/gameshelf";
    }
    return r;
}

bool ShelfRoot::isGameShelfFolder(const QString &folder) { return firstLine(folder + "/layout") == "2"; }
bool ShelfRoot::isClaimed(const QString &folder) { return QFileInfo(folder + "/System/separate").isFile(); }

bool ShelfRoot::fresh() {
    const ShelfRoot r = find();
    if (!separateInstall().isEmpty())
        return firstLine(r.root + "/layout") != "2";
    if (r.layout == 2 || r.claimed)
        return false;
    const bool gamesNamed = !qEnvironmentVariable("SWR_GAMES").isEmpty() || recompPath("SWR_GAMES", QString()) != QDir::cleanPath(QString());
    const QDir root(r.root);
    const bool empty = !root.exists() || root.isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    // an install from before b45 keeps its folders (the recompiler's tools/move_install.py moves it)
    return !(QFileInfo::exists(r.shelf + "/games.json") || gamesNamed || !empty);
}

QString ShelfRoot::missing() {
    if (!separateInstall().isEmpty() || !qEnvironmentVariableIsEmpty("SWR_ROOT"))
        return {};
    const QString named = recompPath("SWR_ROOT", QString());
    if (named == QDir::cleanPath(QString()) || isGameShelfFolder(named))
        return {};
    // an install from before keeps its list here, and may name a root that was never a one-folder install
    if (QFileInfo::exists(xdgDir("XDG_DATA_HOME", "/.local/share") + "/gameshelf/games.json"))
        return {};
    return named;
}

bool ShelfRoot::make(const QString &root) {
    for (const char *d : {"Games", "Shelf/Covers", "Shelf/Backups", "System/Translators", "System/Add Game", "System/Cache"})
        if (!QDir().mkpath(root + "/" + d))
            return false;
    QFile marker(root + "/layout");
    if (!marker.open(QIODevice::WriteOnly) || marker.write("2\n") < 0)
        return false;
    marker.close();
    mark(root);
    return true;
}

void ShelfRoot::mark(const QString &root) {
    QFile loc(root + "/System/location");
    if (!loc.exists() && loc.open(QIODevice::WriteOnly))
        loc.write((QDir::cleanPath(root) + "\n").toUtf8());
    const QString separate = separateInstall();
    QFile own(root + "/System/separate");
    if (!separate.isEmpty() && QDir::cleanPath(root) == separate && !own.exists() && own.open(QIODevice::WriteOnly))
        own.write(("This Game Shelf folder belongs to the separate install whose program is in "
                   + QDir::cleanPath(QCoreApplication::applicationDirPath() + "/..") + "\n").toUtf8());
}

int ShelfRoot::driveProblem(const QString &folder) {
    QString up = QDir::cleanPath(folder);
    while (!QFileInfo(up).isDir() && up != QFileInfo(up).path())
        up = QFileInfo(up).path();
    struct statvfs v;
    if (statvfs(QFile::encodeName(up).constData(), &v) == 0 && (v.f_flag & ST_NOEXEC))
        return 2;
    const QByteArray probe = QFile::encodeName(up + "/.gameshelf-probe-" + QString::number(QCoreApplication::applicationPid()));
    if (symlink("probe", probe.constData()) == 0) {
        unlink(probe.constData());
        return 0;
    }
    const int e = errno;
    return (e == EPERM || e == ENOSYS || e == EOPNOTSUPP) && QFileInfo(up).isWritable() ? 1 : 0;
}

QString ShelfRoot::recordedLocation(const QString &root) {
    QFile f(root + "/System/location");
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readLine(8192)).trimmed() : QString();
}

ShelfRoot ShelfRoot::findOrMake() {
    if (fresh())
        make(find().root);
    return find();
}

QString artFolderName(const QString &dataDirectory) {
    const QFileInfo d(dataDirectory);
    return d.fileName() == "Shelf" && firstLine(d.absolutePath() + "/layout") == "2" ? "Covers" : "art";
}

GamePaths GamePaths::of(const QString &exePath) {
    GamePaths p;
    const QFileInfo exe(exePath);
    p.exe = exe.absoluteFilePath();
    p.name = exe.fileName();
    p.exeDir = exe.absolutePath();
    if (QFileInfo(p.exeDir).fileName() == "Game" && firstLine(p.exeDir + "/layout") == "2") {
        p.layout = 2;
        p.root = QFileInfo(p.exeDir).absolutePath();
        p.logs = p.root + "/Logs";
        p.ini = p.root + "/Settings/" + p.name + ".ini";
        p.env = p.root + "/Settings/" + p.name + ".env";
        p.snapshots = p.root + "/Saves/Earlier saves";
        p.screenshots = p.root + "/Screenshots";
        p.prepareProgress = p.root + "/Prepared graphics/prepare-progress.json";
    } else {
        p.root = p.exeDir;
        p.logs = p.exeDir;
        p.ini = p.exe + ".ini";
        p.env = p.exe + ".env";
        p.snapshots = p.exe + "_data/save-snapshots";
        p.screenshots = p.exeDir + "/captures";
        p.prepareProgress = p.exe + "_nvn/prepare-progress.json";
    }
    p.log = p.logs + "/" + p.name + ".log";
    return p;
}

QString recompConfigPath() {
    const QString separate = separateInstall();
    if (!separate.isEmpty())
        return separate + "/System/paths.env";   // its own config: the one in ~/.config belongs to the PC's other install
    return qEnvironmentVariable("XDG_CONFIG_HOME", QDir::homePath() + "/.config") + "/switchrecomp/paths.env";
}

QString setRecompPath(const QString &key, const QString &value) {
    const QString path = recompConfigPath();
    QStringList lines;
    QFile in(path);
    if (in.exists()) {
        if (!in.open(QIODevice::ReadOnly | QIODevice::Text))
            return QObject::tr("%1 can't be read").arg(path);
        lines = QString::fromUtf8(in.readAll()).split('\n');
        in.close();
        if (!lines.isEmpty() && lines.last().isEmpty())
            lines.removeLast();
        QFile::remove(path + ".bak");
        QFile::copy(path, path + ".bak");
    } else {
        lines << "# Switch 2 recomp + Game Shelf paths (tools/swrpaths.py). Game Shelf's Options write SWR_GAMES here.";
    }
    const QString entry = key + "=\"" + value + "\"";
    bool placed = false;
    for (int i = 0; i < lines.size(); ++i) {
        const QString t = lines[i].trimmed();
        const int eq = t.indexOf('=');
        if (t.startsWith('#') || eq < 0 || t.left(eq).trimmed() != key)
            continue;
        if (!placed) { lines[i] = entry; placed = true; }
        else lines.removeAt(i--);
    }
    if (!placed)
        lines << entry;
    QDir().mkpath(QFileInfo(path).path());
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Text) || out.write((lines.join('\n') + '\n').toUtf8()) < 0 || !out.commit())
        return QObject::tr("%1 can't be written").arg(path);
    return {};
}

QString recompPath(const QString &key, const QString &fallback) {
    QString repo = qEnvironmentVariable(key.toUtf8().constData());
    if (repo.isEmpty()) {
        const QString config = recompConfigPath();
        QFile f(config);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            while (!f.atEnd()) {
                const QString line = QString::fromUtf8(f.readLine()).trimmed();
                if (line.startsWith('#') || !line.startsWith(key))
                    continue;
                const int eq = line.indexOf('=');
                if (eq < 0 || line.left(eq).trimmed() != key)
                    continue;
                QString v = line.mid(eq + 1);
                const int hash = v.indexOf(" #");
                if (hash >= 0)
                    v = v.left(hash);
                v = v.trimmed();
                if (v.size() >= 2 && (v.startsWith('"') || v.startsWith('\'')))
                    v = v.mid(1, v.size() - 2);
                if (!v.isEmpty())
                    repo = v;   // the last one counts, as in the tools
            }
        }
    }
    if (repo.isEmpty())
        repo = fallback;
    return QDir::cleanPath(expandHome(repo));
}

QString deepColour(const QString &accent) {
    const QColor c = QColor::fromString(accent);
    if (!c.isValid() || c.hslHueF() < 0)
        return QStringLiteral("#26282e");
    float hue = c.hslHueF() * 360;
    if (hue > 32 && hue < 75)
        hue = 18;
    return QColor::fromHslF(hue / 360, qMin(c.hslSaturationF(), 0.72f), 0.22f).name();
}

QVariantMap Game::toMap() const {
    return {
        {"id", id},
        {"title", title},
        {"spineTop", spineTop},
        {"spineTitle", spineTitle},
        {"accent", accent},
        {"deep", deep},
        {"description", description},
        {"titleId", titleId},
        {"console", console},
        {"health", health},
        // (no picture yet, as for a game Add Game put on the shelf: the case draws its title instead)
        {"cover", QFileInfo(cover).isFile() ? QUrl::fromLocalFile(cover).toString() : QString()},
        {"screenshot", QFileInfo(screenshot).isFile() ? QUrl::fromLocalFile(screenshot).toString() : QString()},
    };
}

Library Library::load(const QString &dataDirectory) {
    Library library;
    const QString path = dataDirectory + "/games.json";
    // No list yet (the first run: Add Game writes it) = an empty shelf with the defaults, not an error: the welcome
    // shows instead (2026-12-02). A list that is there but can't be read or parsed is still said.
    QFile file(path);
    QJsonObject root;
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly)) {
            library.error = QCoreApplication::translate("Library", "The game list %1 can't be read").arg(path);
            return library;
        }
        QJsonParseError parseError;
        root = QJsonDocument::fromJson(file.readAll(), &parseError).object();
        if (parseError.error != QJsonParseError::NoError) {
            library.error = QCoreApplication::translate("Library", "%1 is not valid JSON: %2")
                                .arg(path, parseError.errorString());
            return library;
        }
    }

    // Art paths are relative to the data directory, executables may start with ~.
    auto resolve = [&](const QString &value) {
        const QString expanded = expandHome(value);
        return QFileInfo(expanded).isAbsolute() ? expanded : dataDirectory + "/" + expanded;
    };
    // the launcher and Add Game's tool: games.json says where, else they are in the recompiler's checkout (recompRepo)
    library.runGame = resolve(root.value("runGame").toString(recompRepo() + "/tools/run-game"));
    library.gpu = root.value("gpu").toString("auto");
    library.mode = root.value("mode").toString("auto");
    library.buttons = root.value("buttons").toString();
    library.players = root.value("players").toString();
    library.hasPadTuning = root.contains("padTuning");
    library.padTuning = root.value("padTuning").toString();
    library.sounds = root.value("sounds").toString();
    library.appearance = root.value("appearance").toString();
    library.look = root.value("look").toString();
    library.order = root.value("order").toString();
    library.joycons = root.value("joycons").toString();
    library.memory = root.value("memory").toString();
    library.language = root.value("language").toString();
    if (gameLanguageIndex(library.language) < 0)
        library.language.clear();
    library.hasButtonMap = root.contains("buttonMap");
    library.buttonMap = root.value("buttonMap").toString();
    library.hasKeyMap = root.contains("keyMap");
    library.keyMap = root.value("keyMap").toString();
    library.addGame = resolve(root.value("addGame").toString(recompRepo() + "/tools/addgame.py"));
    for (const auto &entry : root.value("games").toArray()) {
        const QJsonObject o = entry.toObject();
        Game game;
        game.id = o.value("id").toString();
        game.titleId = o.value("titleId").toString();
        game.console = o.value("console").toString();
        game.title = o.value("title").toString();
        game.spineTop = o.value("spineTop").toString();
        game.spineTitle = o.value("spineTitle").toString(game.title);
        game.accent = o.value("accent").toString("#dc1f26");
        game.deep = o.value("deep").toString();
        if (!QColor::isValidColorName(game.deep))
            game.deep = deepColour(game.accent);
        game.description = o.value("description").toString();
        game.exe = resolve(o.value("exe").toString());
        game.cover = resolve(o.value("cover").toString());
        game.screenshot = resolve(o.value("screenshot").toString());
        game.label = resolve(o.value("label").toString());
        game.health = o.value("health").toObject().toVariantMap();
        game.mode = o.value("mode").toString();
        game.language = o.value("language").toString();
        if (gameLanguageIndex(game.language) < 0)
            game.language.clear();
        if (game.mode != "docked" && game.mode != "handheld")
            game.mode.clear();
        if (o.contains("padTuning")) {
            game.ownTuning = true;
            game.padTuning = o.value("padTuning").toString();
        }
        if (o.value("controls").isObject()) {
            const QJsonObject c = o.value("controls").toObject();
            game.ownControls = true;
            game.buttonMap = c.value("buttonMap").toString();
            game.keyMap = c.value("keyMap").toString();
        }
        library.games.append(game);
    }
    return library;   // no games: the first-run welcome (Main.qml), not an error
}

static const QRegularExpression &recordingName(const QString &name) {
    static QRegularExpression expression;
    expression.setPattern("^" + QRegularExpression::escape(name) + R"(-(\d{8}-\d{6})\.txt$)");
    return expression;
}

// A recording with at least one input line (anything but the "#" header).
static bool hasInput(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (!line.isEmpty() && !line.startsWith('#'))
            return true;
    }
    return false;
}

PlayHistory PlayHistory::scan(const QString &exe) {
    PlayHistory history;
    const QFileInfo program(exe);
    const QDir inputs(GamePaths::of(exe).logs + "/inputs");
    const auto &pattern = recordingName(program.fileName());
    for (const QFileInfo &info : inputs.entryInfoList({program.fileName() + "-*.txt"}, QDir::Files)) {
        const auto match = pattern.match(info.fileName());
        if (!match.hasMatch() || !hasInput(info.filePath()))
            continue;
        const QDateTime start = QDateTime::fromString(match.captured(1), "yyyyMMdd-HHmmss");
        const QDateTime end = info.lastModified();
        if (!start.isValid())
            continue;
        const qint64 length = start.secsTo(end);
        // A clock change or a file touched much later would count nonsense.
        if (length > 0 && length < 24 * 3600)
            history.seconds += length;
        if (!history.lastPlayed.isValid() || end > history.lastPlayed)
            history.lastPlayed = end;
    }
    return history;
}

QString PlayHistory::newestRecording(const QString &exe, const QDateTime &since) {
    const QFileInfo program(exe);
    const QDir inputs(GamePaths::of(exe).logs + "/inputs");
    QString newest;
    QDateTime newestStart;
    const auto &pattern = recordingName(program.fileName());
    for (const QString &name : inputs.entryList({program.fileName() + "-*.txt"}, QDir::Files)) {
        const auto match = pattern.match(name);
        if (!match.hasMatch())
            continue;
        const QDateTime start = QDateTime::fromString(match.captured(1), "yyyyMMdd-HHmmss");
        // The name has whole seconds, the launch time does not.
        if (start.isValid() && start.secsTo(since) <= 1 && (!newestStart.isValid() || start > newestStart)) {
            newestStart = start;
            newest = inputs.filePath(name);
        }
    }
    return newest;
}

QList<int> shelfOrder(const QVector<QDateTime> &lastPlayed, bool recent) {
    QList<int> order;
    for (int i = 0; i < lastPlayed.size(); i++)
        order.append(i);
    if (recent)
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            const QDateTime &x = lastPlayed[a], &y = lastPlayed[b];
            if (x.isValid() != y.isValid())
                return x.isValid();   // played before never played
            return x.isValid() && x > y;
        });
    return order;
}

const QStringList &gameLanguageCodes() {
    static const QStringList codes{"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl",
                                   "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
    return codes;
}

int gameLanguageIndex(const QString &code) {
    return code.isEmpty() ? -1 : int(gameLanguageCodes().indexOf(code));
}

QString gameLanguageFor(const QLocale &locale) {
    const QString lang = QLocale::languageToCode(locale.language());
    const QLocale::Territory t = locale.territory();
    if (lang == "en")
        return t == QLocale::UnitedStates || t == QLocale::AnyTerritory ? "en-US" : t == QLocale::Canada || t == QLocale::Philippines ? "en-US" : "en-GB";
    if (lang == "fr")
        return t == QLocale::Canada ? "fr-CA" : "fr";
    if (lang == "es")
        return t == QLocale::Spain || t == QLocale::AnyTerritory ? "es" : "es-419";
    if (lang == "pt")
        return t == QLocale::Brazil ? "pt-BR" : "pt";
    if (lang == "zh") {
        const bool traditional = locale.script() == QLocale::TraditionalHanScript || t == QLocale::Taiwan || t == QLocale::HongKong || t == QLocale::Macao;
        return traditional ? "zh-Hant" : "zh-Hans";
    }
    for (const char *c : {"ja", "de", "it", "ko", "nl", "ru"})
        if (lang == QLatin1String(c))
            return c;
    return "en-US";
}

QString formatPlayTime(qint64 seconds) {
    if (seconds <= 0)
        return QCoreApplication::translate("Library", "Not played yet");
    if (seconds < 60)
        return QCoreApplication::translate("Library", "Less than a minute");
    const qint64 minutes = seconds / 60;
    if (minutes < 60)
        return QCoreApplication::translate("Library", "%n min", "", int(minutes));
    const QString hours = QCoreApplication::translate("Library", "%n h", "", int(minutes / 60));
    if (minutes % 60 == 0)
        return hours;
    return QCoreApplication::translate("Library", "%1 %2")
        .arg(hours, QCoreApplication::translate("Library", "%n min", "", int(minutes % 60)));
}

QString formatLastPlayed(const QDateTime &when, const QDateTime &now) {
    if (!when.isValid())
        return QCoreApplication::translate("Library", "Never");
    const QLocale locale;
    const QString time = locale.toString(when.time(), QLocale::ShortFormat);
    const qint64 days = when.date().daysTo(now.date());
    if (days == 0)
        return QCoreApplication::translate("Library", "Today, %1").arg(time);
    if (days == 1)
        return QCoreApplication::translate("Library", "Yesterday, %1").arg(time);
    return locale.toString(when.date(), QLocale::LongFormat);
}
