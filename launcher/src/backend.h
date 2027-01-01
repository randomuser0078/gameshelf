#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <functional>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QImage>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "library.h"

// The shelf's games and the one thing it does with them: start one.
// Playing changes no system setting and needs no password: the game's memory sits at a base address (a1, 0.1.6).
class Backend : public QObject {
    Q_OBJECT
    // b29: one Game Shelf per data folder; a second start (gameshelf --play <id>, from a game's app launcher entry) asks this one over
    // D-Bus (main.cpp) to play that game or come forward
    Q_CLASSINFO("D-Bus Interface", "org.gameshelf.Shelf")
    Q_PROPERTY(QVariantList games READ games NOTIFY gamesChanged)
    Q_PROPERTY(QVariantList stats READ stats NOTIFY statsChanged)
    // b30: the shelf's order, left to right, as game indices (library.h shelfOrder; Options "order")
    Q_PROPERTY(QVariantList shelfOrder READ shelfOrderList NOTIFY statsChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged)
    // Add Game: what the chosen package is (addgame.py --identify), and the add in progress (its status file)
    Q_PROPERTY(QVariantMap addInfo READ addInfo NOTIFY addChanged)
    Q_PROPERTY(QVariantMap addStatus READ addStatus NOTIFY addChanged)
    Q_PROPERTY(bool identifying READ identifying NOTIFY addChanged)
    Q_PROPERTY(bool adding READ adding NOTIFY addChanged)
    // what this PC has and lacks (tools/setup_check.py --json, 2026-12-02): {ok, can_add, glibc, checks: [{id, title, state,
    // detail, fix, for}]}, or {ok: false, error} when the check itself can't run; empty until checkSetup() has run once
    Q_PROPERTY(QVariantMap setup READ setup NOTIFY setupChanged)
    Q_PROPERTY(bool checkingSetup READ checkingSetup NOTIFY setupChanged)
    // installing what setup lists as missing, only after the person said yes (2026-12-02): {ok, message, output, packages}
    Q_PROPERTY(bool installing READ installing NOTIFY installChanged)
    Q_PROPERTY(QVariantMap installResult READ installResult NOTIFY installChanged)
    Q_PROPERTY(QString gamesFolder READ gamesFolder NOTIFY foldersChanged)   // where Add Game's file picker opens (a URL)
    // where Add Game builds games (SWR_GAMES; the person picks it, 2026-12-02), and whether it is set outside Game Shelf
    Q_PROPERTY(QString buildsFolder READ buildsFolder NOTIFY foldersChanged)
    Q_PROPERTY(bool buildsFolderFixed READ buildsFolderFixed NOTIFY foldersChanged)
    // b45: the one folder that holds everything (ShelfRoot); "" on an install from before, whose folders are still apart
    Q_PROPERTY(QString shelfFolder READ shelfFolder NOTIFY foldersChanged)
    // b47: the Game Shelf folder is the person's choice at the first run, and can be moved later
    Q_PROPERTY(bool shelfFolderPending READ shelfFolderPending NOTIFY foldersChanged)     // not made yet: the first run asks where
    Q_PROPERTY(QString shelfFolderChoice READ shelfFolderChoice NOTIFY foldersChanged)    // where it will be made (or is)
    Q_PROPERTY(QString shelfFolderMissing READ shelfFolderMissing NOTIFY foldersChanged)  // the folder the config names is not there
    Q_PROPERTY(QString shelfFolderNote READ shelfFolderNote NOTIFY foldersChanged)        // about the choice ("" = nothing to say)
    Q_PROPERTY(QString shelfFolderFree READ shelfFolderFree NOTIFY foldersChanged)        // free room where it will be, in words
    Q_PROPERTY(bool shelfFolderFixed READ shelfFolderFixed NOTIFY foldersChanged)         // a separate install's, or set by SWR_ROOT
    Q_PROPERTY(QVariantMap shelfMove READ shelfMove NOTIFY shelfMoveChanged)              // running, copied, of, error, done
    // The person's game files (2026-12-02): the folder they keep their .nup / .nsp / .xci in, and what is in it. Each entry:
    // {path, file, sizeGB, checking, name, titleId, cover, error, detail, onShelf}; identified in the background, one at a time
    Q_PROPERTY(QString packageFolder READ packageFolder NOTIFY scanChanged)
    Q_PROPERTY(QVariantList foundPackages READ foundPackages NOTIFY scanChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanChanged)
    // The last game that closed on its own with an error: {index, title, message, log}; empty when none
    Q_PROPERTY(QVariantMap crash READ crash NOTIFY stateChanged)
    // The Options panel: {gpu, mode, buttons, pluggedIn, chipsKnown, chips: [{id, short, kind, label}] (the ones that can run games),
    // autoId, autoName, chosen (the chip the gpu setting gives now)}; the chips come from tools/gpus.py (refreshGpus); setOption writes games.json
    Q_PROPERTY(QVariantMap options READ options NOTIFY optionsChanged)
    // b18 Options > Storage: tools/storage.py json ({games: [{title, exe, parts: {game, graphics, saves, older, pictures, logs, other},
    // total, cleanable}], total, cleanable}) + {known, measuring, cleaning (the title being cleaned, ""), message, failed}
    Q_PROPERTY(QVariantMap storage READ storage NOTIFY storageChanged)
    // Help > About's update (tools/selfupdate.py): {state: "" | unsupported | latest | available | downloading | checking | ready | swapped | error,
    // busy, current, latest, message, done, total, old, page}. Nothing is asked of the network until checkUpdate()
    Q_PROPERTY(QVariantMap update READ update NOTIFY updateChanged)
    // Each game's own display mode, by shelf index: "" (the shelf's), "docked" or "handheld"
    Q_PROPERTY(QVariantList gameModes READ gameModes NOTIFY optionsChanged)
    // a26: the mode a game must run in, by shelf index: "" (any), "docked" or "handheld". From SWR_DOCKED in <Name>.env beside the
    // game (written by Add Game from the profile's run.env), which run-game applies over any choice; the case locks its switch to it
    Q_PROPERTY(QVariantList gameForcedModes READ gameForcedModes NOTIFY optionsChanged)
    Q_PROPERTY(QVariantList gameNeedsGB READ gameNeedsGB NOTIFY optionsChanged)   // per game {gb, chip}: the memory its .env says it needs on the chip it would play on (0 = nothing said)
    Q_PROPERTY(QVariantList gameOwnControls READ gameOwnControls NOTIFY optionsChanged)   // per game: true = its own controls
    // Each game's pictures as file URLs, by shelf index: {cover, screenshot, label} ("" when it has none). Kept apart from
    // games so a picture change does not rebuild the cases (an open case would close)
    Q_PROPERTY(QVariantList arts READ arts NOTIFY artsChanged)
    // The Controls panel: {layout, pad: [{action, physical}], keys: [{action, keys: [{name, label}]}], padCustom, keysCustom}
    Q_PROPERTY(QVariantMap controlMap READ controlMap NOTIFY optionsChanged)
    // the Switch 2 Joy-Cons that have connected here, for Add controller: {address, name, kind, connected, busy} (joy2/joy2_shelf.h j2s_row)
    Q_PROPERTY(QVariantList joy2Pads READ joy2Pads NOTIFY joy2PadsChanged)

public:
    explicit Backend(const QString &dataDirectory, QObject *parent = nullptr);
    ~Backend() override;

    QVariantList games() const { return m_gameMaps; }
    QVariantList stats() const { return m_stats; }
    QVariantList shelfOrderList() const { return m_shelfOrder; }
    bool busy() const { return m_busy; }
    bool playing() const { return m_playing; }
    QString status() const { return m_status; }
    QString error() const { return m_error; }
    QVariantMap addInfo() const { return m_addInfo; }
    QVariantMap addStatus() const { return m_addStatus; }
    bool identifying() const { return m_identify != nullptr; }
    QVariantMap setup() const { return m_setup; }
    bool checkingSetup() const { return m_setupCheck != nullptr; }
    bool installing() const { return m_install != nullptr; }
    QVariantMap installResult() const { return m_installResult; }
    bool adding() const { return m_adding; }
    QString gamesFolder() const;
    QString buildsFolder() const;
    bool buildsFolderFixed() const { return !qEnvironmentVariableIsEmpty("SWR_GAMES"); }
    QString shelfFolder() const;
    bool shelfFolderPending() const { return m_rootPending; }
    QString shelfFolderChoice() const { return m_rootChoice; }
    QString shelfFolderMissing() const { return m_rootMissing; }
    QString shelfFolderNote() const { return m_rootNote; }
    QString shelfFolderFree() const;
    bool shelfFolderFixed() const;
    QVariantMap shelfMove() const { return m_shelfMove; }
    // main.cpp, on a PC where the folder is not made yet (ShelfRoot::fresh) or is gone (ShelfRoot::missing)
    void beginFolderChoice(const QString &root, const QString &missing);
    // main.cpp: a folder that is somewhere else than its own note says (moved by hand, found through the config or by a
    // separate install's marker) has the paths its files hold put right before the shelf is shown
    void adoptIfMoved();
    QString packageFolder() const;
    QVariantList foundPackages() const;
    bool scanning() const { return m_scanProc != nullptr || !m_scanQueue.isEmpty(); }
    QVariantMap crash() const { return m_crash; }
    QVariantMap options() const;
    QVariantList gameModes() const;
    QVariantList gameForcedModes() const;
    QVariantList gameNeedsGB() const;
    // b31: each game's own system language ("" = the shelf's) and setting it; the language a game gets ("auto" = the desktop's)
    Q_INVOKABLE QString gameLanguage(int index) const;
    Q_INVOKABLE bool setGameLanguage(int index, const QString &code);
    QString languageCodeFor(const Game &game) const;
    QVariantList gameOwnControls() const;
    QVariantList arts() const;
    QVariantMap controlMap() const;

    Q_INVOKABLE void play(int index);
    // a game being got ready (shaders, textures) by an add's last step or the background catch-up: {percent, detail}, empty when not
    Q_INVOKABLE QVariantMap preparing(int index) const;
    Q_INVOKABLE void refreshStats();
    // b16: the installed runtime's id (the first 8 of its md5, as the checks and reports name it), for Help's version line
    Q_INVOKABLE QString runtimeId() const;
    Q_INVOKABLE void checkUpdate();    // asks the release page whether a newer version is out
    Q_INVOKABLE void getUpdate();      // downloads it, checks it against its release and tries it; changes nothing yet
    Q_INVOKABLE void finishUpdate();   // puts it in this release's place (the old one is kept beside it) and starts Game Shelf again
    Q_INVOKABLE void clearError();
    Q_INVOKABLE void startAgain();   // the crashed game, once more
    Q_INVOKABLE void clearCrash();
    // gpu: auto / dedicated / integrated / a chip's vendor:device (old: nvidia / amd); mode: auto / docked / handheld. Takes effect at the next Play.
    Q_INVOKABLE bool setOption(const QString &key, const QString &value);
    // the controllers' players (Library::players), learned by Controls as controllers take seats; "" clears
    Q_INVOKABLE bool setPlayers(const QString &value);
    // controller tuning (recomp b24): the shelf's (every game without its own), and one game's own; written into the game's ini
    // (pad_tuning=) at launch; the pause menu's Controller tuning page changes are taken back when the game ends (the game's own when it
    // has one, else the shelf's). gameTuning: {own, value} (value: the game's own, else the shelf's)
    Q_INVOKABLE bool setPadTuning(const QString &value);
    Q_INVOKABLE QVariantMap gameTuning(int index) const;
    Q_INVOKABLE bool setGamePadTuning(int index, const QString &value);
    Q_INVOKABLE bool clearGamePadTuning(int index);
    // The save snapshots of a game (tools/prelaunch.py --list-saves), newest first: [{name, taken, saved, bytes, files, current}]
    Q_INVOKABLE QVariantList listSaves(int index);
    // That snapshot becomes the game's save; the one it replaces is kept as a snapshot. -> "" when done, else why not
    Q_INVOKABLE QString restoreSave(int index, const QString &name);
    // b28: the game's save into one file (a file:// URL or a path; .tar.gz), and back: an exported save of the same game becomes the
    // save, the one it replaces kept among the earlier saves (tools/prelaunch.py --export-save / --import-save). "" = done, else why not
    Q_INVOKABLE QString exportSave(int index, const QString &file);
    Q_INVOKABLE QString importSave(int index, const QString &file);
    // Pictures: kind is cover, screenshot (the background) or label (the cartridge). setArt copies the image into the shelf's
    // art folder and points the game at the copy; -> "" when done, else why not. gameShots: the game's own screenshots
    // (F12 reports, F3 captures, runtime-check reports), newest first, as file URLs
    Q_INVOKABLE QString setArt(int index, const QString &kind, const QString &fileOrUrl);
    Q_INVOKABLE QString clearArt(int index, const QString &kind);
    // A game with no cover and no background gets both from its own first play (2026-12-15: a release ships no pictures):
    // while it plays, the running game is asked for a few screenshots; when it ends the liveliest becomes the background and,
    // with the title on it, the cover. Never replaces a picture that is set; the Pictures panel changes or removes them as any.
    // autoArtScore: how much there is to see in a picture (0 = black, flat or unreadable); autoCover: the 1000x1620 box front
    static double autoArtScore(const QString &file);
    static QImage autoCover(const QImage &shot, const QString &title);
    bool applyAutoArt(int index, const QStringList &shots);
    Q_INVOKABLE QVariantList gameShots(int index) const;
    // One game's display mode over the shelf's: "" (follow the shelf), "docked" or "handheld"
    Q_INVOKABLE bool setGameMode(int index, const QString &value);
    // SWR_NEEDS_RAM_GB from <exe>.env (the game's profile): the PC memory the game needs, 0 = not said; integrated: on an integrated
    // graphics chip, where SWR_NEEDS_RAM_GB_INTEGRATED counts too
    static int needsGB(const QString &exe, bool integrated = false);
    bool playsOnIntegrated() const;
    static QString forcedMode(const QString &exe);   // a26: "" / "docked" / "handheld" from <exe>.env, as run-game reads it

    // Controls (bindings.h): a controller button for an action (swaps with what the button did), a keyboard key for an
    // action (its only key; the key leaves other actions), an action with no key, or back to the defaults
    // (kind "pad": the layout alone; "keys": the runtime's keys). Saved in games.json, written into each game's ini at Play.
    Q_INVOKABLE bool bindButton(const QString &action, const QString &physical);
    Q_INVOKABLE bool bindKey(const QString &action, const QString &key);
    Q_INVOKABLE bool clearKey(const QString &action);
    Q_INVOKABLE bool resetControls(const QString &kind);
    Q_INVOKABLE bool keyReserved(const QString &key) const;
    Q_INVOKABLE int keyMaxPerAction() const;
    Q_INVOKABLE QString keyLabel(const QString &key) const;
    // The Controls panel's Apply: it works on its own copy (button_map / key_map strings) and saves only on Apply.
    // controlTable: what those strings do, in controlMap's shape (plus buttonMap / keyMap as given); padRebind / keyRebind:
    // the strings after one change, nothing saved; saveControls: both at once into games.json
    Q_INVOKABLE QVariantMap controlTable(const QString &buttonMap, const QString &keyMap) const;
    Q_INVOKABLE QString padRebind(const QString &buttonMap, const QString &action, const QString &physical) const;
    Q_INVOKABLE QString keyRebind(const QString &keyMap, const QString &action, const QString &key) const;
    Q_INVOKABLE bool saveControls(const QString &buttonMap, const QString &keyMap);
    // One game's own controls (b8): gameControlMap is controlMap for that game (its own, else the shelf's) plus "own";
    // saveGameControls gives the game its own set (games.json "controls"); clearGameControls puts it back on the shelf's
    // and rewrites its ini at once, so nothing of its own set is left there
    Q_INVOKABLE QVariantMap gameControlMap(int index) const;
    Q_INVOKABLE bool saveGameControls(int index, const QString &buttonMap, const QString &keyMap);
    Q_INVOKABLE bool clearGameControls(int index);

    // Add Game. identifyPackage reads the package (a second or two); startAdd runs addgame.py as a
    // systemd user job of its own (gameshelf-addgame), so the build goes on if the shelf closes, and
    // the shelf follows its status file; a shelf started later finds a running add again.
    Q_INVOKABLE void identifyPackage(const QString &pathOrUrl);
    // New games are built here from now on (games already added stay where they are). "" = done, else why not
    Q_INVOKABLE QString setBuildsFolder(const QString &pathOrUrl);
    // Lists the game files in packageFolder (and its folders one level down) and identifies the new ones. Read-only
    Q_INVOKABLE void scanPackages();
    Q_INVOKABLE QString setPackageFolder(const QString &pathOrUrl);   // "" = done, else why not
    Q_INVOKABLE void refreshStorage();                     // measures in the background (a few seconds to a minute); storageChanged
    Q_INVOKABLE void cleanStorage(const QString &exe);     // storage.py clean for that game ("" = every game with something to free)
    // b45 uninstall: storage.py remove, in the background. The game leaves the shelf and its files are deleted for good; keepSaves
    // leaves its save and earlier saves where adding the same game again finds them. Refused while a game runs or one is added
    Q_INVOKABLE void uninstallGame(const QString &exe, bool keepSaves);
    // b47. choose: where the folder will be made (nothing is made); a folder with things in it gets a "Game Shelf" folder
    // inside, a Game Shelf folder already there is used as it is. confirm: made (or adopted), named in the config, and the
    // shelf reads it from then on. move: to another place (tools/move_root.py), refused while anything uses the folder.
    // Each returns why not, "" when done (move: when started; shelfMove says how it goes)
    Q_INVOKABLE QString chooseShelfFolder(const QString &pathOrUrl);
    Q_INVOKABLE QString confirmShelfFolder();
    Q_INVOKABLE QString moveShelfFolder(const QString &pathOrUrl);
    Q_INVOKABLE bool openFolder(const QString &path);     // in the desktop's file manager (xdg-open); false when it could not start
    Q_INVOKABLE void refreshGpus();   // asks tools/gpus.py in the background (cached there; a driver update asks Vulkan again); optionsChanged
    Q_INVOKABLE void checkSetup();   // runs in the background (a few seconds); setupChanged when done. Read-only
    // Installs these packages with the system's package manager (pkexec: the system asks for the password). Only names the
    // last setup report lists for something missing, only with the command it gives. "" = started, else why not
    Q_INVOKABLE QString installPackages(const QStringList &packages);
    Q_INVOKABLE void clearInstallResult();
    // resume: skip the steps an earlier add of this game finished (a failed or interrupted add picks up where it stopped)
    Q_INVOKABLE void startAdd(bool rebuild, bool resume = false);
    Q_INVOKABLE void cancelAdd();
    Q_INVOKABLE void clearAdd();

    // Paths that tests (and other machines) can point elsewhere.

signals:
    void gamesChanged();
    void joy2PadsChanged();
    void optionsChanged();
    void storageChanged();
    void updateChanged();
    void foldersChanged();
    void shelfMoveChanged();
    void scanChanged();
    void artsChanged();
    void addChanged();
    void installChanged();   // its own: the checklist must not replay for it
    void setupChanged();
    void statsChanged();
    void playRequested(int index);   // b29: gameshelf --play <id> (at start, or from a second start)
    void raiseRequested();
    void launchersChanged();
    void stateChanged();

public slots:
    // b29, over D-Bus (main.cpp): play the game with this games.json id (or only come forward when there is none), come forward
    Q_SCRIPTABLE void Play(const QString &id);
    Q_SCRIPTABLE void Show() { emit raiseRequested(); }

public:
    // b29 per-game app launcher entries: $XDG_DATA_HOME/applications/gameshelf-game-<id>.desktop, starting `gameshelf --play <id>`
    // (with --data when this shelf's isn't the default). Marked with X-GameShelf-Game / X-GameShelf-Data: only those are ever rewritten
    // or removed, and a game that leaves the shelf takes its entry with it
    Q_INVOKABLE bool hasLauncher(int index) const;
    Q_INVOKABLE QString setLauncher(int index, bool on);   // "" = done, else why not
    static QString desktopExec(const QStringList &args);   // the Exec= value: quoted and escaped as the Desktop Entry spec asks
    static QString desktopEntry(const QString &title, const QString &exec, const QString &icon, const QString &id, const QString &data);
    static QString launcherDir();
    // b17: a game's bad end, sorted (memory, rebuild, display, driver, addresses, gpu, game, or "" unknown), and what to try for each;
    // Copy diagnostics: tools/report.py --diagnostics for that run (scrubbed of home, user and host names), onto the clipboard
    static QString crashKind(const QString &fatal, bool gpuLost, int code, bool watchdog);
    static QString crashAdvice(const QString &kind);
    QVariantList joy2Pads() const { return m_joy2Pads; }
    Q_INVOKABLE void forgetJoy2(const QString &address);   // off the list (its pairing is in the Joy-Con: it is back when it connects again)
    Q_INVOKABLE void joy2Refresh();
    Q_INVOKABLE QString copyDiagnostics();   // "" = copied, else why not
    QString launcherPath(int index) const;   // "" when the id can't be a file name

private:
    void syncLaunchers();
    bool writeList(const std::function<void(QJsonObject &)> &change);
    void applyControls(const Game &game, bool clearing = false);
    // the game's ini [Controls] button_map and key_map as they are now ("" when absent)
    static QPair<QString, QString> iniControls(const QString &exe);
    // after the game: controls changed in game (the pause menu's Controls page) become this game's own
    void adoptGameControls(int index);
    void adoptPlayers(int index);   // the pause menu's Players page moved a controller: the shelf takes the game's players=
    QPair<QString, QString> m_launchControls;   // iniControls when the game started
    void adoptTuning(int index);
    static QString iniValue(const QString &exe, const QString &key, bool *found = nullptr);
    QString m_launchTuning;                     // the game's pad_tuning= when it started
    bool writeGameControls(int index, const std::function<void(QJsonObject &)> &change);
    bool setControl(const QString &jsonKey, const QString &value);
    QString prelaunchTool() const;
    QString python(QString *error = nullptr) const;
    void startGame();
    void startPrebuild();
    void stopPrebuild();
    void stopPipelines();
    void finish(const QString &error = {});
    void setState(bool busy, bool playing, const QString &status);
    void reloadLibrary();
    void joy2Start();
    void pollAdd();
    QString addStatusPath() const;

    QString m_dataDirectory;
    Library m_library;
    QVariantList m_gameMaps;
    QVariantList m_stats;
    QVariantList m_shelfOrder;
    QVector<QDateTime> m_lastPlayed;
    void reorder();

    int m_current = -1;
    bool m_busy = false, m_playing = false;
    QString m_status, m_error;
    QDateTime m_started;
    QTimer m_autoShot;
    QStringList m_autoShots;
    int m_autoShotStep = 0;
    void requestAutoShot();
    // The guard lives as long as the shelf (one password a session): "ok" once allowed, then "lower" -> "ready" before a
    // game and "restore" -> "restored" after it; its stdin closing (the shelf gone) restores as well.
    QPointer<QProcess> m_game;
    QVariantMap m_crash;

    // Shader catch-up while the shelf is idle (tools/prebuild_all.py as the user job gameshelf-prebuild)
    QTimer m_prebuildTimer;
    QPointer<QProcess> m_prebuild;
    bool m_prebuildDone = false;
    mutable QString m_python;   // the tools' Python (tools/swr-python), asked once a session once found

    QVariantMap m_addInfo, m_addStatus;
    QPointer<QProcess> m_identify;
    QVariantMap m_setup;
    QPointer<QProcess> m_setupCheck;
    QPointer<QProcess> m_gpuQuery;
    QVariantMap storage() const;
    QVariantMap update() const { return m_update; }
    void runUpdate(const QString &step);
    void cleanNext();
    QPointer<QProcess> m_storageQuery, m_storageClean;
    QPointer<QProcess> m_updateJob;
    QVariantMap m_update;
    QString m_updateStep;
    bool m_updateAnswered = false;   // this step's tool printed at least one line
    QVariantMap m_storage;               // storage.py json, empty until it answered once
    QStringList m_cleanQueue;            // exes still to clean
    QString m_cleaning, m_storageMessage, m_uninstalling;
    bool m_storageFailed = false, m_storageAgain = false;
    qint64 m_cleanFreed = 0;
    QStringList m_cleanErrors;
    QVariantMap m_gpus;        // gpus.py json for the current setting; empty until it answered once
    bool m_gpusAgain = false;  // the setting changed while a question was out: ask again after it
    QPointer<QProcess> m_install;
    // game files: the paths found, what identify said about each (by path|size|mtime; only what read fine is kept), the queue
    QStringList m_foundPaths;
    QVariantMap m_scanCache;
    QMap<QString, QVariantMap> m_scanErrors;   // this session only: keys or a fixed copy may change the answer
    QStringList m_scanQueue;
    QPointer<QProcess> m_scanProc;
    bool m_scanCacheLoaded = false;
    QString scanKey(const QString &path) const;
    QString scanCachePath() const;
    void scanNext();
    QVariantMap m_installResult;
    QTimer m_addPoll;
    QTimer m_joy2Poll;
    QVariantList m_joy2Pads;
    bool m_rootPending = false;
    QString m_rootChoice, m_rootMissing, m_rootNote;
    QVariantMap m_shelfMove;
    QProcess *m_moveProcess = nullptr;
    QString checkedFolder(const QString &pathOrUrl, QString *path) const;
    void useShelfFolder(const QString &root);
    bool m_adding = false;
    bool m_preparingShown = false;   // the add's last step was seen: the library was reloaded once for it
    int m_startPolls = 0;
};
