#pragma once

#include <QDateTime>
#include <QString>
#include <QVariantMap>
#include <QVector>

// The games on the shelf, read from games.json in the data directory, and the
// play history the recompiled games leave behind.
struct Game {
    QString id, titleId, title, spineTop, spineTitle, accent, description;
    QString deep;      // the looks' dark companion of accent (games.json "deep", else deepColour(accent))
    QString console;   // "switch1" for an original Switch title: its game card is grey; empty = Switch 2 (red)
    QString exe;        // absolute path of the recompiled executable
    QString cover;      // absolute paths of the art
    QString screenshot;
    QString label;      // the cartridge label; empty: the cover's top
    QString mode;        // this game's display mode, docked or handheld; empty: the shelf's (Library::mode)
    QString language;    // b31: this game's system language (a code of gameLanguageCodes()); empty: the shelf's (Library::language)
    // this game's own controls (games.json "controls": {buttonMap, keyMap}, b8 2026-12-06); ownControls false: the shelf's
    bool ownControls = false;
    QString buttonMap, keyMap;
    // this game's own controller tuning (games.json "padTuning", recomp b24 2026-12-10; the runtime's pad_tuning= text); ownTuning false:
    // the shelf's (Library::padTuning). Kept apart from "controls", so tuning one game doesn't give it its own buttons too
    bool ownTuning = false;
    QString padTuning;
    QVariantMap health;  // the last Add Game test run's verdict: {verdict, label, notes, date}; empty when none

    QVariantMap toMap() const;
};

struct Library {
    QVector<Game> games;
    QString runGame;    // the launch script (s2r-builds/run-game)
    QString addGame;    // the add-a-game command (gameshelf-recomp/tools/addgame.py)
    QString gpu = "auto";   // tools/gpus.py: auto / dedicated / integrated / a chip vendor:device (old: nvidia / amd)
    QString buttons;         // switch or xbox: every game's button_layout, set at launch; empty: each game's ini as it is
    QString sounds;          // interface sounds: on (empty = on), quiet or off
    QString appearance;      // 2026-12-16: dark (empty = dark: the black and red look) or light (white and blue); the pause menu too
    QString look;            // 2026-12-31: the home screen's and the pause menu's layout: classic (empty = classic: the shelf), layers, dial, clean, cinema or glass
    QString memory;          // a28: "lean" = games load graphics data as it is needed (NXRT_VK_PREWARM_LEAN=1); empty = everything up front
    QString joycons;         // b33: Joy-Cons play as a pair (empty = pair: SDL combines a left and a right) or separate (each its own player)
    QString order;           // the shelf's order (b30): recent (empty = recent: last played first) or added (games.json's order)
    QString language;        // b31: every game's system language (a gameLanguageCodes() code); empty or "auto": the desktop's
    // local multiplayer (recomp b25): which controller is which player, the runtime's ini players= format (SDL GUID + serial per
    // seat, "|" between); written into every game's ini at launch, so the players are the same in every game and on the shelf
    QString players;
    // controller tuning (recomp b24): every game's pad_tuning= unless the game has its own; hasPadTuning: written at launch even when ""
    // (the tuning was reset, so a game's old line must go)
    QString padTuning;
    bool hasPadTuning = false;
    // Controls panel: every game's button_map / key_map (runtime formats, see bindings.h), set at launch when has* is true;
    // "" with has* true = the layout as it is / the runtime's default keys
    QString buttonMap, keyMap;
    bool hasButtonMap = false, hasKeyMap = false;
    QString mode = "auto";   // docked, handheld, or auto (docked on the dedicated card, handheld on the integrated one)
    QString error;      // why games.json could not be used, empty when fine

    static Library load(const QString &dataDirectory);
};

// Every run of run-game records the pad input of that session into
// <game dir>/inputs/<Name>-YYYYMMDD-HHMMSS.txt. The name carries the start
// time and the file is written until the last input, so together they give
// each session's length. Sessions without a single input (test boots that
// were stopped at once) are not counted.
struct PlayHistory {
    qint64 seconds = 0;
    QDateTime lastPlayed;  // invalid when never played

    static PlayHistory scan(const QString &exe);
    static QString newestRecording(const QString &exe, const QDateTime &since);
};

QString expandHome(const QString &path);
// The dark companion of a game's colour, for the looks' grounds: the same hue, deep; a yellow turns to burnt orange (dark yellow is mud)
QString deepColour(const QString &accent);
// The recompiler's paths, as its tools see them (tools/swrpaths.py): the variable from the environment, then
// ~/.config/switchrecomp/paths.env, else the default. recompRepo: SWR_REPO (~/Projects/gameshelf-recomp);
// recompGames: SWR_GAMES, the built games and checks/ (~/Games/Game Shelf; the person can pick it)
QString recompPath(const QString &key, const QString &fallback);
QString separateInstall();    // a separate install's root folder, or empty (SWR_INSTALL, or <release>/separate-install)
QString recompConfigPath();   // ~/.config/switchrecomp/paths.env (XDG_CONFIG_HOME)
// key="value" in paths.env, replacing every line for key, the rest kept as it is; the old file is kept as paths.env.bak.
// "" = written, else why not
QString setRecompPath(const QString &key, const QString &value);
QString recompRepo();
QString recompGames();
// b45, one Game Shelf folder. The rules are the recompiler's (tools/swrpaths.py and tools/gamepaths.py), kept in step by hand.
//
// The root (SWR_ROOT, default ~/Games/Game Shelf) is a one-folder install when it holds a file "layout" whose first line is 2:
// Games/ (unless SWR_GAMES names another folder), Shelf/ (games.json, Covers/, Backups/), System/ (Translators/, Add Game/,
// Cache/). Anything else is an install from before: the shelf's list in ~/.local/share/gameshelf, its state in
// ~/.local/state/gameshelf, and so on, exactly as they were.
struct ShelfRoot {
    int layout = 1;
    QString root;      // SWR_ROOT
    QString games;     // the built games
    QString shelf;     // games.json and the pictures folder
    QString backups;   // older copies of games.json
    QString state;     // Add Game's status, history and last folder, the package list
    bool claimed = false;   // the root belongs to a separate install (its System/separate): not this install's
    static ShelfRoot find();
    // b47. fresh: a PC with nothing from before, where the one-folder root is not made yet (the first run asks where it goes).
    // missing: the config names a Game Shelf folder that is not there (moved, or its drive is not connected), else "".
    // make: the folders, the marker and the folder's own notes; mark: the notes alone (where it is; a separate install's claim)
    static bool fresh();
    static QString missing();
    static bool make(const QString &root);
    static void mark(const QString &root);
    static bool isGameShelfFolder(const QString &folder);
    static bool isClaimed(const QString &folder);
    // 0 = the drive under folder (its nearest existing parent) can hold a Game Shelf folder; 1 = it has no links (FAT, exFAT: USB
    // sticks, SD cards), which a game's folder needs; 2 = programs can't run from it (noexec). tools/swrpaths.py drive_problem
    static int driveProblem(const QString &folder);
    static QString recordedLocation(const QString &root);   // System/location: other than the root = moved by hand
    // On a PC with no install from before (no old list, no games folder named in paths.env, nothing in the root folder) the
    // one-folder root is made, with its marker. -> find() afterwards
    static ShelfRoot findOrMake();
};
// "Covers" when dataDirectory is the Shelf folder of a one-folder install, else "art": where the chosen pictures are kept
QString artFolderName(const QString &dataDirectory);
// One game's files. Layout 2 = its program is in a folder named Game that holds a file "layout" saying 2: Saves/, Screenshots/,
// Settings/, Prepared graphics/ and Logs/ beside Game/. Else layout 1: everything beside the program, told apart by name.
struct GamePaths {
    int layout = 1;
    QString exe, name, exeDir, root;
    QString ini, env, log, logs;         // logs: also the memory logs, input recordings (inputs/) and reports/
    QString snapshots, screenshots, prepareProgress;
    static GamePaths of(const QString &exe);
};
QString formatPlayTime(qint64 seconds);
QString formatLastPlayed(const QDateTime &when, const QDateTime &now);
// The shelf's order (b30), left to right, as game indices: recent puts the games played most recently first and the never-played
// ones after them in games.json's order (so a game just added still appears by the +); otherwise games.json's order
QList<int> shelfOrder(const QVector<QDateTime> &lastPlayed, bool recent);
// b31 system language: the runtime's codes, in its order (svc_core.c set_disp: the ini's language= is the place in this list);
// the desktop's locale as one of them (English (US) when none fits); a code's place, -1 when it is none of them
const QStringList &gameLanguageCodes();
QString gameLanguageFor(const QLocale &locale);
int gameLanguageIndex(const QString &code);
