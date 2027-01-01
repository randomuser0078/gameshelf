#include "controls.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QWindow>
#include <QDateTime>
#include <QDir>
#include <QTimer>

#include <SDL2/SDL.h>
#include "joy2/joy2_sdl.h"   // Switch 2 Joy-Cons as one more controller: the SDL calls below go through it
#include <xkbcommon/xkbcommon.h>

namespace {
// SDL game-controller buttons (named by Xbox position: A bottom, B right, X left, Y top) -> runtime physical names.
// The same table as the runtime's PAD_SDL (pad_layout.h); the triggers are axes and come after, as bits 16 and 17.
struct { int sdl; const char *name; } const kSdl[] = {
    {SDL_CONTROLLER_BUTTON_A, "south"},          {SDL_CONTROLLER_BUTTON_B, "east"},
    {SDL_CONTROLLER_BUTTON_X, "west"},           {SDL_CONTROLLER_BUTTON_Y, "north"},
    {SDL_CONTROLLER_BUTTON_BACK, "minus"},       {SDL_CONTROLLER_BUTTON_START, "plus"},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK, "lstick"}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, "rstick"},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, "l"},   {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, "r"},
    {SDL_CONTROLLER_BUTTON_DPAD_UP, "up"},       {SDL_CONTROLLER_BUTTON_DPAD_DOWN, "down"},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, "left"},   {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, "right"}};
constexpr int kCount = sizeof kSdl / sizeof kSdl[0];
// extra buttons after the triggers (bits kCount + 2 ...): back paddles and the touchpad click, runtime names (pad_layout.h)
struct { int sdl; const char *name; } const kExtra[] = {
    {SDL_CONTROLLER_BUTTON_PADDLE1, "paddle1"}, {SDL_CONTROLLER_BUTTON_PADDLE2, "paddle2"},
    {SDL_CONTROLLER_BUTTON_PADDLE3, "paddle3"}, {SDL_CONTROLLER_BUTTON_PADDLE4, "paddle4"},
    {SDL_CONTROLLER_BUTTON_TOUCHPAD, "touchpad"}};
constexpr int kExtraCount = sizeof kExtra / sizeof kExtra[0];
const char *bitName(int b) { return b < kCount ? kSdl[b].name : b == kCount ? "zl" : b == kCount + 1 ? "zr" : kExtra[b - kCount - 2].name; }
constexpr int kTriggerOn = 16000;
constexpr qreal kDead = 0.18;              // the sticks' dead zone, as a share of full tilt
constexpr qint64 kRepeatFirst = 380, kRepeatNext = 110;   // ms, as the in-game overlay
constexpr qint64 kHoldBack = 1000;          // ms: hold South this long to leave the tuning panel (as the in-game page)
}  // namespace

Controls::Controls(QObject *parent) : QObject(parent) {
    m_poll.setInterval(16);
    connect(&m_poll, &QTimer::timeout, this, &Controls::poll);
    m_padWatch.setInterval(1000);
    connect(&m_padWatch, &QTimer::timeout, this, &Controls::openPads);
    m_nav.setInterval(16);
    connect(&m_nav, &QTimer::timeout, this, &Controls::navPoll);
    navScript();
}

Controls::~Controls() {
    if (m_keymap)
        xkb_keymap_unref(m_keymap);
    if (m_xkb)
        xkb_context_unref(m_xkb);
    if (m_sdl == 1)
        SDL_Quit();
}

bool Controls::sdlUp() {
    if (m_sdl == 0) {
        // by position, like the runtime (Nintendo pads would otherwise swap A/B and X/Y by their labels)
        SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");   // SDL would swallow SIGTERM / SIGINT: the shelf must still close when asked
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, m_joyconsCombined ? "1" : "0");   // b33: as the games get it
        m_sdl = SDL_Init(SDL_INIT_GAMECONTROLLER) == 0 ? 1 : -1;
    }
    return m_sdl == 1;
}

void Controls::openPads() {
    if (!sdlUp())
        return;
    SDL_PumpEvents();
    QStringList names;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i))
            continue;
        SDL_GameController *c = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (!c)
            c = SDL_GameControllerOpen(i);   // stays open: SDL closes it on unplug, SDL_Quit at exit
        if (c)
            names << ownName("/sys", QString::fromUtf8(SDL_GameControllerPath(c) ? SDL_GameControllerPath(c) : ""), QString::fromUtf8(SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "Controller"));
    }
    if (names != m_pads) {
        m_pads = names;
        emit padsChanged();
    }
    updateSeats();
}

QString Controls::ownName(const QString &sysRoot, const QString &path, const QString &fallback) {
    const QString base = QFileInfo(path).fileName();
    QString name;
    if (path.startsWith("/dev/input/event")) {   // evdev: the input device's name
        QFile f(sysRoot + "/class/input/" + base + "/device/name");
        if (f.open(QIODevice::ReadOnly))
            name = QString::fromUtf8(f.readAll()).trimmed();
    } else if (path.startsWith("/dev/hidraw")) {   // SDL's own drivers (hidapi): the HID device's HID_NAME
        QFile f(sysRoot + "/class/hidraw/" + base + "/device/uevent");
        if (f.open(QIODevice::ReadOnly))
            for (const QByteArray &line : f.readAll().split('\n'))
                if (line.startsWith("HID_NAME="))
                    name = QString::fromUtf8(line.mid(9)).trimmed();
    }
    for (const char *maker : {"Sony Interactive Entertainment ", "Sony Computer Entertainment "})   // the kernel's long form
        if (name.startsWith(maker) && name.size() > int(strlen(maker)))
            name = name.mid(int(strlen(maker)));
    return name.isEmpty() ? fallback : name.left(60);
}

QString Controls::btAddress(const QString &sysRoot, const QString &path) {
    // SDL's serial is empty for many Bluetooth pads (the Backbone Pro on hid-microsoft, 2026-12-11): the kernel has the address
    const QString base = QFileInfo(path).fileName();
    const auto read = [](const QString &file) {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : QString();
    };
    QString uniq, bus;
    if (path.startsWith("/dev/input/event")) {
        uniq = read(sysRoot + "/class/input/" + base + "/device/uniq");
        bus = read(sysRoot + "/class/input/" + base + "/device/id/bustype");
    } else if (path.startsWith("/dev/hidraw")) {
        for (const QString &line : read(sysRoot + "/class/hidraw/" + base + "/device/uevent").split('\n')) {
            if (line.startsWith("HID_UNIQ="))
                uniq = line.mid(9).trimmed();
            else if (line.startsWith("HID_ID="))
                bus = line.mid(7).section(':', 0, 0);
        }
    }
    static const QRegularExpression mac("^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$");
    if (bus.toInt(nullptr, 16) != 5 || !mac.match(uniq).hasMatch())   // 5 = BUS_BLUETOOTH; a USB pad's uniq is its serial
        return QString();
    return uniq.toUpper().replace('-', ':');
}

QString Controls::joyconPairAddresses(const QString &sysRoot) {
    QStringList left, right;
    const QDir dir(sysRoot + "/class/hidraw");
    for (const QString &node : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        QFile f(dir.filePath(node) + "/device/uevent");
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QString name, uniq, id;
        for (const QString &line : QString::fromUtf8(f.readAll()).split('\n')) {
            if (line.startsWith("HID_NAME="))
                name = line.mid(9).trimmed();
            else if (line.startsWith("HID_UNIQ="))
                uniq = line.mid(9).trimmed().toUpper().replace('-', ':');
            else if (line.startsWith("HID_ID="))
                id = line.mid(7).trimmed();
        }
        if (!id.startsWith("0005:") || uniq.isEmpty())   // Bluetooth only (a Joy-Con in the charging grip is on USB)
            continue;
        if (name == "Joy-Con (L)" && !left.contains(uniq))
            left << uniq;
        else if (name == "Joy-Con (R)" && !right.contains(uniq))
            right << uniq;
    }
    return left.size() == 1 && right.size() == 1 ? left.first() + "," + right.first() : QString();
}

QVariantMap Controls::batteryOf(const QString &sysRoot, const QString &addresses) {
    static const QRegularExpression mac("^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$");
    const auto values = [](const QString &file) {
        QHash<QString, QString> v;
        QFile f(file);
        if (f.open(QIODevice::ReadOnly))
            for (const QString &line : QString::fromUtf8(f.readAll()).split('\n')) {
                const int eq = line.indexOf('=');
                if (eq > 0)
                    v.insert(line.left(eq), line.mid(eq + 1).trimmed());
            }
        return v;
    };
    QVariantMap best;
    const QDir dir(sysRoot + "/class/power_supply");
    const QStringList supplies = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System);
    for (const QString &one : addresses.split(',', Qt::SkipEmptyParts)) {
        const QString want = one.trimmed().toUpper().replace('-', ':');
        if (!mac.match(want).hasMatch())
            continue;
        for (const QString &name : supplies) {
            const QString uniq = values(dir.filePath(name) + "/device/uevent").value("HID_UNIQ").toUpper().replace('-', ':');
            if (uniq != want && !name.toUpper().replace('-', ':').replace('_', ':').contains(want))
                continue;
            const QHash<QString, QString> v = values(dir.filePath(name) + "/uevent");
            if (v.value("POWER_SUPPLY_PRESENT") == "0")
                continue;
            bool exact = false, stepLow = false;
            int pct = v.value("POWER_SUPPLY_CAPACITY").toInt(&exact);
            if (!exact) {
                const QString level = v.value("POWER_SUPPLY_CAPACITY_LEVEL");
                pct = level == "Full" ? 100 : level == "High" ? 75 : level == "Normal" ? 50 : level == "Low" ? 25 : level == "Critical" ? 5 : -1;
                stepLow = level == "Low" || level == "Critical";
            }
            if (pct < 0)
                continue;   // (Unknown: the driver has not heard from the controller yet)
            pct = qMin(pct, 100);
            const QString status = v.value("POWER_SUPPLY_STATUS");
            const bool charging = status == "Charging" || status == "Full";
            const bool low = !charging && (exact ? pct <= 15 : stepLow);
            if (best.isEmpty() || pct < best.value("percent").toInt())
                best = {{"percent", pct}, {"charging", charging}, {"low", low}, {"coarse", !exact}};
            else if (pct == best.value("percent").toInt() && low)
                best["low"] = true;
            break;
        }
    }
    return best;
}

void Controls::setJoyconsCombined(bool on) {
    if (on == m_joyconsCombined)
        return;
    m_joyconsCombined = on;
    j2s_split(!on);   // the Switch 2's (joy2/joy2_shelf.c)
    if (m_sdl != 1)
        return;   // set when SDL starts
    // the halves sit together where the Joy-Cons were (a remembered order could put them at Player 1 and Player 4: 12-11)
    m_regroupSeat = -1;
    for (int s = 0; s < 4 && m_regroupSeat < 0; s++)
        if (m_seats.value(s).toMap().value("kind").toString().startsWith("joycon"))
            m_regroupSeat = s;
    m_regroupUntil = QDateTime::currentMSecsSinceEpoch() + 6000;
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS, on ? "1" : "0");   // SDL re-forms the controllers at its next look (tried: both ways)
    for (int ms : {300, 1000, 2500})
        QTimer::singleShot(ms, this, [this] { openPads(); });
}

QString Controls::deviceId(const QByteArray &guid16, const QString &serial) {
    // byte for byte as the runtime's dev_id (backend_x11.c): the serial's first 24 UTF-8 bytes, and every byte that is not a letter,
    // digit, '.', ':' or '-' made '_' (review 2026-12-10: a '/' or '+' in a serial failed the players= check and was never kept)
    QByteArray id = guid16.toHex();
    if (!serial.isEmpty())
        id += "-" + serial.toUtf8().left(24);
    for (char &c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == ':' || c == '-'))
            c = '_';
    return QString::fromLatin1(id.left(71));
}

// two seat ids of Switch 2 Joy-Cons (GUID "...6a32<kind>00", then "-<left serial>.<right serial>" or one of them) with a Joy-Con in common
static bool sharesJoycon2(const QString &a, const QString &b) {
    if (a.mid(24, 4) != "6a32" || b.mid(24, 4) != "6a32")
        return false;
    const QStringList sa = a.mid(33).split('.', Qt::SkipEmptyParts), sb = b.mid(33).split('.', Qt::SkipEmptyParts);
    return std::any_of(sa.begin(), sa.end(), [&](const QString &s) { return sb.contains(s); });
}
// A Joy-Con 2 has one place in the order, on its own or in its pair, never both (2026-12-30: "right | pair | left" made the left one
// Player 3 with nobody as Player 2): with pairs on, a pair remembered takes its halves out; separated, two halves remembered take their
// pair out. The seats after one taken out move up
static QStringList oneSeatPerJoycon2(QStringList ids, bool combined) {
    const auto isPair = [](const QString &id) { return id.mid(33).contains('.'); };
    QStringList out;
    for (const QString &id : ids) {
        int others = 0;
        for (const QString &o : ids)
            others += o != id && isPair(o) != isPair(id) && sharesJoycon2(o, id);
        if (combined ? !isPair(id) && others : isPair(id) && others == 2)
            continue;
        out << id;
    }
    while (out.size() < ids.size())
        out << QString();
    return out;
}

void Controls::setSeatIds(const QString &ids) {
    QStringList l = ids.split('|');
    while (l.size() < 4)
        l << QString();
    l = oneSeatPerJoycon2(l.mid(0, 4), m_joyconsCombined);
    if (l == m_seatIds)
        return;
    m_seatIds = l;
    // the order changed elsewhere (the pause menu's Players page, adopted at the game's exit): the controllers here sit down again by it
    // (review 2026-12-10: the bar kept the old numbers until a controller reconnected)
    for (int &inst : m_seatInst)
        inst = -1;
    if (m_watchSeats)
        updateSeats();
    emit seatIdsChanged();
}

bool Controls::swapSeats(int a, int b) {
    if (a < 0 || a > 3 || b < 0 || b > 3 || a == b)
        return false;
    int inst[4];
    for (int s = 0; s < 4; s++)
        inst[s] = m_seatInst[s];
    std::swap(inst[a], inst[b]);
    if (inst[0] < 0 && (inst[1] >= 0 || inst[2] >= 0 || inst[3] >= 0))
        return false;
    m_regroupSeat = -1;   // the player's own order from here on, also just after Separate / Combine
    std::swap(m_seatInst[a], m_seatInst[b]);
    std::swap(m_seatIds[a], m_seatIds[b]);
    updateSeats();
    emit seatIdsChanged();
    return true;
}

void Controls::watchSeats(bool on) {
    m_watchSeats = on;
    if (on)
        openPads();
    updateWatch();
}

void Controls::updateSeats() {
    // who is here now, in SDL's order (the order the runtime opens them in)
    struct Pad { int inst; QString id, name, kind, battery, address; bool motion = false, charging = false, low = false; int percent = -1, level = -1; };
    QVector<Pad> here;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i))
            continue;
        SDL_GameController *c = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (!c)
            continue;
        const SDL_JoystickGUID g = SDL_JoystickGetDeviceGUID(i);
        const char *ser = SDL_GameControllerGetSerial(c);
        Pad p;
        p.inst = SDL_JoystickGetDeviceInstanceID(i);
        p.id = deviceId(QByteArray(reinterpret_cast<const char *>(g.data), 16), ser ? QString::fromUtf8(ser) : QString());
        // a Bluetooth controller's serial is its Bluetooth address: what the home screen's Disconnect asks BlueZ to drop
        static const QRegularExpression mac("^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$");
        if (ser && mac.match(QString::fromUtf8(ser).trimmed()).hasMatch())
            p.address = QString::fromUtf8(ser).trimmed().toUpper().replace('-', ':');
        if (p.address.isEmpty())
            p.address = btAddress("/sys", QString::fromUtf8(SDL_GameControllerPath(c) ? SDL_GameControllerPath(c) : ""));
        if (p.address.isEmpty() && SDL_GameControllerGetType(c) == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR)
            p.address = joyconPairAddresses("/sys");   // b33: SDL's combined pair (path nintendo_joycons_combined, no serial)
        p.name = ownName("/sys", QString::fromUtf8(SDL_GameControllerPath(c) ? SDL_GameControllerPath(c) : ""), QString::fromUtf8(SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "Controller"));
        p.motion = SDL_GameControllerHasSensor(c, SDL_SENSOR_GYRO) && SDL_GameControllerHasSensor(c, SDL_SENSOR_ACCEL);
        switch (SDL_GameControllerGetType(c)) {
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: p.kind = "pro"; break;
        default: break;
        }
        if (j2x_is(c)) {   // the Switch 2's Joy-Cons (joy2/joy2_shelf.c): their own drawing; BlueZ holds no device of theirs to drop
            const int k = j2s_kind(j2x_which(c));
            p.kind = k == 'L' ? "joycon2-left" : k == 'R' ? "joycon2-right" : "joycon2-pair";
            p.address.clear();
        } else switch (SDL_GameControllerGetType(c)) {
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: p.kind = "joycon-left"; break;
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: p.kind = "joycon-right"; break;
        case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: p.kind = "joycon-pair"; break;
        case SDL_CONTROLLER_TYPE_XBOX360:
        case SDL_CONTROLLER_TYPE_XBOXONE: p.kind = "xbox"; break;
        case SDL_CONTROLLER_TYPE_PS3:
        case SDL_CONTROLLER_TYPE_PS4:
        case SDL_CONTROLLER_TYPE_PS5: p.kind = "playstation"; break;
        default: p.kind = "gamepad"; break;
        }
        switch (SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(c))) {
        case SDL_JOYSTICK_POWER_EMPTY: p.battery = "empty"; break;
        case SDL_JOYSTICK_POWER_LOW: p.battery = "low"; break;
        case SDL_JOYSTICK_POWER_MEDIUM: p.battery = "medium"; break;
        case SDL_JOYSTICK_POWER_FULL: p.battery = "full"; break;
        case SDL_JOYSTICK_POWER_WIRED: p.battery = "wired"; break;
        default: break;
        }
        // the battery: the kernel's percentage for a Bluetooth controller; without one, SDL's four steps fill the icon (no number)
        QVariantMap b = p.address.isEmpty() ? QVariantMap() : batteryOf("/sys", p.address);
        static const QByteArray testBattery = qgetenv("GAMESHELF_TEST_BATTERY");   // tests: "25,low" / "80" / "40,charging" for every controller
        if (!testBattery.isEmpty())
            b = {{"percent", testBattery.split(',').first().toInt()}, {"low", testBattery.contains("low")}, {"charging", testBattery.contains("charging")}};
        if (!b.isEmpty()) {
            p.percent = p.level = b.value("percent").toInt();
            p.charging = b.value("charging").toBool();
            p.low = b.value("low").toBool();
        } else if (p.battery != "wired" && !p.battery.isEmpty()) {
            p.level = p.battery == "full" ? 100 : p.battery == "medium" ? 60 : p.battery == "low" ? 20 : 5;
            p.low = p.battery == "low" || p.battery == "empty";
        }
        here << p;
    }
    // tests (pictures of the controller bar with nobody's controller): GAMESHELF_TEST_SEATS="kind:percent[:low][:charging],..."
    // stands in when no controller is here, e.g. "joycon-pair:75,pro:25:low,xbox:-1"
    static const QByteArray testSeats = qgetenv("GAMESHELF_TEST_SEATS");
    if (here.isEmpty() && !testSeats.isEmpty()) {
        int n = 0;
        for (const QByteArray &one : testSeats.split(',')) {
            const QList<QByteArray> f = one.split(':');
            Pad p;
            p.inst = 1000 + n;
            p.id = QString("test-%1").arg(n++);
            p.kind = QString::fromUtf8(f.value(0));
            p.name = p.kind == "joycon-pair" ? "Joy-Con (L/R)" : p.kind == "pro" ? "Pro Controller" : "Controller";
            p.percent = p.level = f.value(1, "-1").toInt();
            p.low = f.contains("low");
            p.charging = f.contains("charging");
            p.battery = p.percent < 0 ? "wired" : "full";
            here << p;
        }
    }
    // seats whose controller is gone are free again
    for (int s = 0; s < 4; s++) {
        bool found = false;
        for (const Pad &p : here)
            found |= p.inst == m_seatInst[s];
        if (!found)
            m_seatInst[s] = -1;
    }
    // the runtime's seats_scan (backend_x11.c, review 2026-12-10): the controllers that arrived are seated remembered-first (SDL's
    // order does not swap two remembered ones), then the others; then Player 1 is never left empty while a controller is here
    bool learned = false, arrived = false;
    auto seated = [&](const Pad &p) {
        for (int s = 0; s < 4; s++)
            if (m_seatInst[s] == p.inst)
                return true;
        return false;
    };
    auto take = [&](const Pad &p, int pick) {
        m_seatInst[pick] = p.inst;
        arrived = true;
        if (!p.id.isEmpty() && m_seatIds[pick] != p.id) {
            for (QString &id : m_seatIds)
                if (id == p.id)
                    id.clear();   // one seat per controller
            m_seatIds[pick] = p.id;
            learned = true;
        }
    };
    // b33: Joy-Cons arriving just after Separate / Combine take the seats next to each other from m_regroupSeat (the remembered
    // order learns them there); a seat a connected controller holds is skipped
    if (m_regroupSeat >= 0 && QDateTime::currentMSecsSinceEpoch() > m_regroupUntil)
        m_regroupSeat = -1;
    if (m_regroupSeat >= 0)
        for (const Pad &p : here) {
            if (seated(p) || !p.kind.startsWith("joycon"))
                continue;
            int want = m_regroupSeat + (p.kind.endsWith("-right") ? 1 : 0);
            if (want > 3 || m_seatInst[want] >= 0)
                for (want = 0; want < 4 && m_seatInst[want] >= 0; want++) {}
            if (want < 4) {
                if (!p.id.isEmpty() && m_seatIds[want] != p.id)
                    m_seatIds[want].clear();   // whoever was remembered here takes a free seat when they come back
                take(p, want);
                learned = true;
            }
        }
    // a Switch 2 pair that one Joy-Con came to first keeps its seat but has a new id once the other is here (joy2/joy2_sdl.h): the seat
    // remembers what the game will see
    for (const Pad &p : here)
        for (int s = 0; s < 4; s++)
            if (p.kind.startsWith("joycon2") && m_seatInst[s] == p.inst && m_seatIds[s] != p.id)
                take(p, s);
    for (const Pad &p : here) {   // remembered seats first
        if (seated(p) || p.id.isEmpty())
            continue;
        for (int s = 0; s < 4; s++)
            if (m_seatInst[s] < 0 && m_seatIds[s] == p.id) {
                take(p, s);
                break;
            }
    }
    // a Switch 2 Joy-Con whose own id is not remembered takes the seat remembered for a pair it is half of (or the pair, a half's seat)
    for (const Pad &p : here) {
        if (seated(p) || !p.kind.startsWith("joycon2"))
            continue;
        for (int s = 0; s < 4; s++)
            if (m_seatInst[s] < 0 && sharesJoycon2(m_seatIds[s], p.id)) {
                take(p, s);
                break;
            }
    }
    for (const Pad &p : here) {
        if (seated(p))
            continue;
        int pick = -1;
        for (int s = 0; s < 4 && pick < 0; s++)
            if (m_seatInst[s] < 0 && m_seatIds[s].isEmpty())
                pick = s;
        for (int s = 0; s < 4 && pick < 0; s++)
            if (m_seatInst[s] < 0)
                pick = s;
        if (pick < 0)
            break;   // four players already
        take(p, pick);
    }
    if (arrived && m_seatInst[0] < 0 && m_regroupSeat < 0)   // (not while Joy-Cons regroup: the other half is on its way)
        for (int s = 1; s < 4; s++)
            if (m_seatInst[s] >= 0) {   // the lowest one moves up to Player 1 (the two seats swap, ids too)
                std::swap(m_seatInst[0], m_seatInst[s]);
                std::swap(m_seatIds[0], m_seatIds[s]);
                learned = true;
                break;
            }
    QVariantList seats;
    for (int s = 0; s < 4; s++) {
        QVariantMap m{{"empty", true}};
        for (const Pad &p : here)
            if (p.inst == m_seatInst[s])
                m = {{"empty", false}, {"name", p.name}, {"kind", p.kind}, {"battery", p.battery}, {"id", p.id}, {"motion", p.motion},
                     {"address", p.address}, {"percent", p.percent}, {"level", p.level}, {"charging", p.charging}, {"batteryLow", p.low}};
        seats << m;
    }
    // a battery that got low is said once (Main.qml's note), and again only after it was charged
    for (int s = 0; s < 4; s++)
        for (const Pad &p : here) {
            if (p.inst != m_seatInst[s] || p.id.isEmpty())
                continue;
            if (p.low && !m_lowSaid.contains(p.id)) {
                m_lowSaid << p.id;
                emit batteryLow(s + 1, p.name, p.percent);
            } else if (!p.low && p.level >= 0) {
                m_lowSaid.removeAll(p.id);
            }
        }
    if (seats != m_seats) {
        m_seats = seats;
        emit seatsChanged();
    }
    if (learned)
        emit seatIdsChanged();
}

void Controls::setSticksFree(bool on) {
    if (on == m_sticksFree)
        return;
    m_sticksFree = on;
    emit sticksFreeChanged();
}

// ---- Controller tuning (b24): the runtime's pad_tune.h rules, kept the same (tests/gameshelf_tests.cpp) ----
namespace {
const char *const kTuneKey[9] = {"dzl", "dzr", "sensl", "sensr", "invl", "invr", "rumble", "gyro", "ginv"};
const int kTuneDef[9] = {21, 21, 100, 100, 0, 0, 100, 100, 0};
const int kTuneLo[9] = {0, 0, 50, 50, 0, 0, 0, 25, 0};
const int kTuneHi[9] = {50, 50, 200, 200, 3, 3, 100, 300, 3};
constexpr int kTuneMax = 16;      // PT_MAX
constexpr int kTuneChars = 999;   // the runtime keeps ini values up to 1023 bytes and writes whole entries up to 999
struct Tune { QString id; int v[9]; };
bool tuneIdOk(const QString &id) {
    if (id.isEmpty() || id.size() >= 72)
        return false;
    for (const QChar c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == ':' || c == '-' || c == '_'))
            return false;
    return true;
}
bool tuneDefault(const Tune &t) {
    for (int i = 0; i < 9; i++)
        if (t.v[i] != kTuneDef[i])
            return false;
    return true;
}
Tune tuneNew(const QString &id) {
    Tune t{id, {}};
    for (int i = 0; i < 9; i++)
        t.v[i] = kTuneDef[i];
    return t;
}
QVector<Tune> tuneParse(const QString &table) {
    QVector<Tune> out;
    for (const QString &entry : table.split('|')) {
        const QStringList f = entry.split(',');
        if (!tuneIdOk(f.value(0)))
            continue;
        Tune t = tuneNew(f.value(0));
        for (int i = 0; i < 9 && i + 1 < f.size(); i++) {
            bool ok = false;
            const int x = f[i + 1].toInt(&ok);
            if (ok)
                t.v[i] = std::clamp(x, kTuneLo[i], kTuneHi[i]);
        }
        int at = -1;
        for (int i = 0; i < out.size(); i++)
            if (out[i].id == t.id)
                at = i;
        if (at >= 0) {
            if (tuneDefault(t))
                out.remove(at);
            else
                out[at] = t;
        } else if (!tuneDefault(t) && out.size() < kTuneMax)
            out << t;
    }
    return out;
}
QString tuneFormat(const QVector<Tune> &tab) {
    QString out;
    for (const Tune &t : tab) {
        if (tuneDefault(t))
            continue;
        QString e = (out.isEmpty() ? QString() : QStringLiteral("|")) + t.id;
        for (int i = 0; i < 9; i++)
            e += ',' + QString::number(t.v[i]);
        if (out.size() + e.size() > kTuneChars)
            break;   // no room: whole entries only, as the runtime writes them
        out += e;
    }
    return out;
}
}  // namespace

QVariantMap Controls::tuningValues(const QString &table, const QString &id) {
    Tune t = tuneNew(id);
    for (const Tune &u : tuneParse(table))
        if (u.id == id)
            t = u;
    QVariantMap m;
    for (int i = 0; i < 9; i++)
        m.insert(kTuneKey[i], t.v[i]);
    return m;
}

QString Controls::tuningReplace(const QString &table, const QString &id, const QVariantMap &values) {
    QVector<Tune> tab = tuneParse(table);
    if (!tuneIdOk(id))
        return tuneFormat(tab);
    Tune t = tuneNew(id);
    for (const Tune &u : tab)
        if (u.id == id)
            t = u;
    for (int i = 0; i < 9; i++)
        if (values.contains(kTuneKey[i]))
            t.v[i] = std::clamp(values.value(kTuneKey[i]).toInt(), kTuneLo[i], kTuneHi[i]);
    int at = -1;
    for (int i = 0; i < tab.size(); i++)
        if (tab[i].id == id)
            at = i;
    if (tuneDefault(t)) {
        if (at >= 0)
            tab.remove(at);
    } else if (at >= 0) {
        tab[at] = t;
    } else {
        if (tab.size() >= kTuneMax)
            tab.removeFirst();   // full: the oldest makes room
        tab << t;
    }
    return tuneFormat(tab);
}

QVariantMap Controls::live(int seat) {
    if (seat < 0 || seat > 3 || m_seatInst[seat] < 0 || m_sdl != 1)
        return {{"on", false}};
    SDL_GameControllerUpdate();
    SDL_GameController *c = SDL_GameControllerFromInstanceID(m_seatInst[seat]);
    if (!c)
        return {{"on", false}};
    auto ax = [c](SDL_GameControllerAxis a) { return int(SDL_GameControllerGetAxis(c, a)); };
    auto bt = [c](SDL_GameControllerButton b) { return SDL_GameControllerGetButton(c, b) != 0; };
    const int lt = ax(SDL_CONTROLLER_AXIS_TRIGGERLEFT), rt = ax(SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    // by position as the runtime reads them (SDL names them by the Xbox's: its B is at the Switch's A)
    QStringList on;
    if (bt(SDL_CONTROLLER_BUTTON_B)) on << "A";
    if (bt(SDL_CONTROLLER_BUTTON_A)) on << "B";
    if (bt(SDL_CONTROLLER_BUTTON_Y)) on << "X";
    if (bt(SDL_CONTROLLER_BUTTON_X)) on << "Y";
    if (bt(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) on << "L";
    if (bt(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) on << "R";
    if (lt > 7700) on << "ZL";
    if (rt > 7700) on << "ZR";
    if (bt(SDL_CONTROLLER_BUTTON_START)) on << "+";
    if (bt(SDL_CONTROLLER_BUTTON_BACK)) on << "-";
    if (bt(SDL_CONTROLLER_BUTTON_LEFTSTICK)) on << "LS";
    if (bt(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) on << "RS";
    if (bt(SDL_CONTROLLER_BUTTON_DPAD_UP)) on << "Up";   // each direction on its own (the panel's d-pad cross)
    if (bt(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) on << "Down";
    if (bt(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) on << "Left";
    if (bt(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) on << "Right";
    if (bt(SDL_CONTROLLER_BUTTON_PADDLE1) || bt(SDL_CONTROLLER_BUTTON_PADDLE2) || bt(SDL_CONTROLLER_BUTTON_PADDLE3) || bt(SDL_CONTROLLER_BUTTON_PADDLE4))
        on << "Paddles";
    if (bt(SDL_CONTROLLER_BUTTON_GUIDE)) on << "Home";   // the live test's drawing (Home / Guide / PS, Capture / Share, touchpad click)
    if (bt(SDL_CONTROLLER_BUTTON_MISC1)) on << "Capture";
    if (bt(SDL_CONTROLLER_BUTTON_TOUCHPAD)) on << "Touchpad";
    return {{"on", true}, {"lx", ax(SDL_CONTROLLER_AXIS_LEFTX)}, {"ly", ax(SDL_CONTROLLER_AXIS_LEFTY)}, {"rx", ax(SDL_CONTROLLER_AXIS_RIGHTX)},
            {"ry", ax(SDL_CONTROLLER_AXIS_RIGHTY)}, {"lt", lt}, {"rt", rt}, {"buttons", on}};
}

void Controls::rumbleTest(int seat, int percent) {
    if (seat < 0 || seat > 3 || m_seatInst[seat] < 0 || m_sdl != 1)
        return;
    SDL_GameController *c = SDL_GameControllerFromInstanceID(m_seatInst[seat]);
    const int p = std::clamp(percent, 0, 100);
    // about what the runtime sends for a medium rumble (backend_x11.c rum_motor at 0.5), scaled as the runtime scales it
    if (c && p > 0)
        SDL_GameControllerRumble(c, Uint16(56000 * p / 100), Uint16(65535 * p / 100), 400);
}

void Controls::watchPads(bool on) {
    m_watchPanel = on;
    if (on)
        openPads();
    updateWatch();
}

void Controls::updateWatch() {
    if (m_watchPanel || m_navOn || m_watchSeats) {
        if (!m_padWatch.isActive())
            m_padWatch.start();
    } else {
        m_padWatch.stop();
    }
}

void Controls::navigate(bool on) {
    if (on == m_navOn)
        return;
    if (on && !sdlUp())
        return;
    m_navOn = on;
    if (on) {
        openPads();
        m_navHeld = padState() | 0xffffffffu;   // everything held now waits for a release; the first poll narrows it
        m_navDir.clear();
        m_nav.start();
    } else {
        m_nav.stop();
        if (m_navDownBit) {
            m_navDownBit = 0;
            emit navButtonUp(m_navDownName);
        }
    }
    updateWatch();
}

void Controls::navPoll() {
    if (m_navDownBit && !(padState() & m_navDownBit)) {   // the last pressed button came up: a held pointer press ends
        m_navDownBit = 0;
        emit navButtonUp(m_navDownName);
    }
    if (!m_waiting.isEmpty()) {   // a press-to-bind owns the pad; its press must not also act once it ends
        m_navHeld = ~0u;
        m_navDir.clear();
        return;
    }
    quint32 s = padState();
    // the sticks: the left one moves the shelf's own pointer, the right one scrolls (the strongest pad wins)
    qreal lx = 0, ly = 0, ry = 0;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        SDL_GameController *c = SDL_IsGameController(i) ? SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i)) : nullptr;
        if (!c)
            continue;
        const qreal x = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0, y = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0;
        if (x * x + y * y > lx * lx + ly * ly) { lx = x; ly = y; }
        const qreal r = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY) / 32767.0;
        if (qAbs(r) > qAbs(ry)) ry = r;
    }
    if (m_sticksFree)   // b24: the tuning panel's live test has the sticks
        lx = ly = ry = 0;
    const qreal mag = std::sqrt(lx * lx + ly * ly);
    if (mag > kDead) {
        const qreal k = (std::min<qreal>(mag, 1) - kDead) / (1 - kDead) / mag;   // the dead zone taken out, direction kept
        emit navStick(lx * k, ly * k);
        m_stickOn = true;
    } else if (m_stickOn) {
        emit navStick(0, 0);
        m_stickOn = false;
    }
    if (qAbs(ry) > kDead)
        emit navScroll((ry - (ry > 0 ? kDead : -kDead)) / (1 - kDead));
    m_navHeld &= s;
    quint32 live = s & ~m_navHeld;
    // directions: the d-pad buttons (by position in kSdl) or the stick
    auto bitOf = [](const char *name) { for (int b = 0; b < kCount; b++) if (!qstrcmp(kSdl[b].name, name)) return 1u << b; return 0u; };
    const quint32 dUp = bitOf("up"), dDown = bitOf("down"), dLeft = bitOf("left"), dRight = bitOf("right");
    const QString dir = live & dUp ? "up" : live & dDown ? "down" : live & dLeft ? "left" : live & dRight ? "right" : QString();
    const qint64 now = QDeadlineTimer::current().deadline();
    // the tuning panel's live controller test (sticksFree): every button and stick is the test's, nothing navigates; holding South
    // 1 s ends it (the panel draws the ring from backHold). Held when the test started, South waits for a release (m_navHeld)
    {
        const quint32 dSouth = bitOf("south");
        qreal h = 0;
        if (m_sticksFree && (live & dSouth)) {
            if (!m_southSince)
                m_southSince = now;
            h = qreal(now - m_southSince) / kHoldBack;
            if (h >= 1) {
                h = 0;
                m_southSince = 0;
                m_navHeld |= s;   // everything held now (South first) is let go before it counts again
                live = 0;         // and nothing acts this poll: the test may be off by the time the handler returns
                emit navHoldBack();
            }
        } else {
            m_southSince = 0;
        }
        if (h != m_backHold) {
            m_backHold = h;
            emit backHoldChanged();
        }
        if (m_sticksFree) {   // locked out: no moves, no presses (each button still held when the test ends waits for its release;
            m_navHeld |= s & ~dSouth;   // not South: its hold is being timed above)
            m_navDir.clear();
            return;
        }
    }
    if (dir.isEmpty()) {
        m_navDir.clear();
    } else if (dir != m_navDir) {
        m_navDir = dir;
        m_navNext = now + kRepeatFirst;
        emit navMove(dir);
    } else if (now >= m_navNext) {
        m_navNext = now + kRepeatNext;
        emit navMove(dir);
    }
    // other buttons: a fresh press each
    static quint32 prev = 0;
    const quint32 dirs = dUp | dDown | dLeft | dRight;
    const quint32 fresh = live & ~prev & ~dirs;
    prev = live;
    for (int b = 0; b < kCount + 2; b++)
        if (fresh & (1u << b)) {
            if (m_navDownBit)   // another button while the first is still down: the first one's hold ends here
                emit navButtonUp(m_navDownName);
            m_navDownBit = 1u << b;
            m_navDownName = b < kCount ? kSdl[b].name : b == kCount ? "zl" : "zr";
            emit navButton(m_navDownName);
            m_navHeld |= ~0u;   // the press may open or close things: everything held now must be let go first
            prev = 0;
            break;
        }
}

namespace {
// Qt Quick takes events with the same timestamp as repeats of one another (no new hover, odd clicks): stamp each one
ulong stamp() {
    static QElapsedTimer t;
    static ulong last = 0;
    if (!t.isValid())
        t.start();
    ulong now = ulong(t.elapsed()) + 1;
    if (now <= last)
        now = last + 1;
    return last = now;
}
}  // namespace

// Only Qt's public events (2026-12-06: no private headers, so a Qt update can't break the build or crash it). The window
// is told the pointer came in once (QEnterEvent), as a real mouse would, then gets hover moves and clicks; m_synthetic
// keeps them out of the real-mouse watcher (eventFilter).
void Controls::pointerMove(QWindow *w, qreal x, qreal y) {
    if (!w)
        return;
    const QPointF p(x, y), g = w->mapToGlobal(p);
    m_synthetic = true;
    if (!m_pointerIn) {
        QEnterEvent enter(p, p, g);
        QCoreApplication::sendEvent(w, &enter);
        m_pointerIn = true;
    }
    QMouseEvent e(QEvent::MouseMove, p, g, Qt::NoButton, m_pointerDown ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);   // no button: hover; held: a drag
    e.setTimestamp(stamp());
    QCoreApplication::sendEvent(w, &e);
    m_synthetic = false;
    m_mouseLast = p;
}

void Controls::pointerClick(QWindow *w, qreal x, qreal y) {
    if (!w)
        return;
    const QPointF p(x, y), g = w->mapToGlobal(p);
    m_synthetic = true;
    QMouseEvent press(QEvent::MouseButtonPress, p, g, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    press.setTimestamp(stamp());
    QCoreApplication::sendEvent(w, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, p, g, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    release.setTimestamp(stamp());
    QCoreApplication::sendEvent(w, &release);
    m_synthetic = false;
}

void Controls::pointerPress(QWindow *w, qreal x, qreal y) {
    if (!w || m_pointerDown)
        return;
    const QPointF p(x, y), g = w->mapToGlobal(p);
    m_synthetic = true;
    QMouseEvent press(QEvent::MouseButtonPress, p, g, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    press.setTimestamp(stamp());
    QCoreApplication::sendEvent(w, &press);
    m_synthetic = false;
    m_pointerDown = true;
}

void Controls::pointerRelease(QWindow *w, qreal x, qreal y) {
    if (!w || !m_pointerDown)
        return;
    m_pointerDown = false;
    const QPointF p(x, y), g = w->mapToGlobal(p);
    m_synthetic = true;
    QMouseEvent release(QEvent::MouseButtonRelease, p, g, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    release.setTimestamp(stamp());
    QCoreApplication::sendEvent(w, &release);
    m_synthetic = false;
}

void Controls::pointerScroll(QWindow *w, qreal x, qreal y, int angle) {
    if (!w || !angle)
        return;
    const QPointF p(x, y);
    QWheelEvent e(p, w->mapToGlobal(p), QPoint(), QPoint(0, angle), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    e.setTimestamp(stamp());
    QCoreApplication::sendEvent(w, &e);
}

void Controls::watchMouse(QWindow *w) {
    if (w) {
        m_mouseWindow = w;
        w->installEventFilter(this);
    }
}

void Controls::noteMouse(QEvent *e) {
    if (e->type() == QEvent::Leave || (e->type() == QEvent::Enter && !m_synthetic))
        m_pointerIn = false;   // the real mouse came or went: the stick's pointer says it came in again next time
    if (e->type() == QEvent::MouseMove && !m_synthetic) {
        const QPointF p = static_cast<QMouseEvent *>(e)->position();
        if (m_mouseLast.x() >= 0 && std::abs(p.x() - m_mouseLast.x()) + std::abs(p.y() - m_mouseLast.y()) > 3)
            emit mouseMoved();
        m_mouseLast = p;
    }
}

// GAMESHELF_PAD_SCRIPT="s:what,s:what,..." (tests, nobody at the pad): at s seconds after start, a navMove (up down left right)
// or a navButton (a runtime physical name, e.g. east), as if pressed on a controller
void Controls::navScript() {
    const QByteArray env = qgetenv("GAMESHELF_PAD_SCRIPT");
    if (env.isEmpty())
        return;
    // a held scripted stick is sent every 16 ms, like a real one
    auto *t = new QTimer(this);
    t->setInterval(16);
    connect(t, &QTimer::timeout, this, [this] {
        if (!m_scriptStick.isNull() || m_scriptStickWas)
            emit navStick(m_scriptStick.x(), m_scriptStick.y());
        m_scriptStickWas = !m_scriptStick.isNull();
    });
    t->start();
    for (const QByteArray &step : env.split(',')) {
        const int c = step.indexOf(':');
        if (c < 0)
            continue;
        const int ms = int(step.left(c).toDouble() * 1000);
        const QString what = QString::fromUtf8(step.mid(c + 1));
        QTimer::singleShot(ms, this, [this, what] {
            if (what == "up" || what == "down" || what == "left" || what == "right")
                emit navMove(what);
            else if (what.startsWith("stick")) {   // stick/X/Y: the left stick held there (stick/0/0 lets go)
                const QStringList v = what.split('/');
                const qreal x = v.value(1).toDouble(), y = v.value(2).toDouble();
                m_scriptStick = QPointF(x, y);
            } else if (what.startsWith("click/")) {   // click/X/Y: a mouse click at window point X, Y
                const QList<QWindow *> ws = QGuiApplication::topLevelWindows();
                const QStringList v = what.split('/');
                if (!ws.isEmpty())
                    pointerClick(ws.first(), v.value(1).toDouble(), v.value(2).toDouble());
            } else if (what.startsWith("key/")) {   // key/C: a keyboard key (a letter), sent to the shelf's window
                const QList<QWindow *> ws = QGuiApplication::topLevelWindows();
                const QString k = what.mid(4).toUpper();
                if (!ws.isEmpty() && k.size() == 1) {
                    const int code = Qt::Key_A + (k[0].unicode() - 'A');
                    QKeyEvent down(QEvent::KeyPress, code, Qt::NoModifier, k.toLower());
                    QKeyEvent over(QEvent::ShortcutOverride, code, Qt::NoModifier, k.toLower());
                    QKeyEvent up(QEvent::KeyRelease, code, Qt::NoModifier, k.toLower());
                    QCoreApplication::sendEvent(ws.first(), &over);
                    QCoreApplication::sendEvent(ws.first(), &down);
                    QCoreApplication::sendEvent(ws.first(), &up);
                }
            } else if (what == "release") {   // the button of the last press is let go (ends a held pointer press)
                emit navButtonUp(QString());
            } else if (what.startsWith("scroll")) {
                emit navScroll(what.section('/', 1).toDouble());
            }
            else
                emit navButton(what);
        });
    }
}

quint32 Controls::padState() {
    SDL_GameControllerUpdate();
    quint32 s = 0;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        SDL_GameController *c = SDL_IsGameController(i) ? SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i)) : nullptr;
        if (!c)
            continue;
        for (int b = 0; b < kCount; b++)
            if (SDL_GameControllerGetButton(c, SDL_GameControllerButton(kSdl[b].sdl)))
                s |= 1u << b;
        if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > kTriggerOn)
            s |= 1u << kCount;
        if (SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > kTriggerOn)
            s |= 1u << (kCount + 1);
        for (int x = 0; x < kExtraCount; x++)
            if (SDL_GameControllerGetButton(c, SDL_GameControllerButton(kExtra[x].sdl)))
                s |= 1u << (kCount + 2 + x);
    }
    return s;
}

void Controls::setWaiting(const QString &w) {
    if (w == m_waiting)
        return;
    const bool wasKey = m_waiting == "key" || m_waiting == "pad";
    m_waiting = w;
    if (w.isEmpty()) {
        m_poll.stop();
        if (wasKey)
            QCoreApplication::instance()->removeEventFilter(this);
    } else if (!wasKey) {
        QCoreApplication::instance()->installEventFilter(this);   // Esc cancels a pad wait too
    }
    emit waitingChanged();
}

void Controls::waitPad() {
    if (!sdlUp())
        return;
    openPads();
    m_held = padState();
    setWaiting("pad");
    m_poll.start();
}

void Controls::waitKey() {
    m_poll.stop();
    setWaiting("key");
}

void Controls::cancel() {
    if (m_waiting.isEmpty())
        return;
    setWaiting({});
    emit cancelled();
}

void Controls::poll() {
    const quint32 s = padState();
    const quint32 fresh = s & ~m_held;
    m_held &= s;   // a button let go since the wait began counts again
    if (!fresh)
        return;
    int b = 0;
    while (!(fresh & (1u << b)))
        b++;
    const QString name = bitName(b);
    setWaiting({});
    emit padPressed(name);
}

QString Controls::keyName(quint32 keycode) {
    if (!m_xkb)
        m_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (m_xkb && !m_keymap)
        m_keymap = xkb_keymap_new_from_names(m_xkb, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);   // the system's layout
    if (!m_keymap)
        return {};
    const xkb_keysym_t *syms = nullptr;
    if (xkb_keymap_key_get_syms_by_level(m_keymap, keycode, 0, 0, &syms) < 1)
        return {};
    char name[64];
    if (xkb_keysym_get_name(syms[0], name, sizeof name) <= 0)
        return {};
    return QString::fromLatin1(name);
}

bool Controls::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_mouseWindow)
        noteMouse(event);
    if (m_waiting.isEmpty())
        return QObject::eventFilter(watched, event);
    const QEvent::Type t = event->type();
    if (t == QEvent::ShortcutOverride) {   // the shelf's own shortcuts (O, H, Esc...) don't fire while waiting
        event->accept();
        return true;
    }
    if (t == QEvent::KeyRelease)
        return true;
    if (t != QEvent::KeyPress)
        return QObject::eventFilter(watched, event);
    auto *k = static_cast<QKeyEvent *>(event);
    if (k->isAutoRepeat())
        return true;
    if (k->key() == Qt::Key_Escape) {
        cancel();
        return true;
    }
    if (m_waiting != "key")
        return true;
    const QString name = keyName(k->nativeScanCode());
    if (name.isEmpty())
        return true;   // a key with no name: keep waiting
    setWaiting({});
    emit keyPressed(name);
    return true;
}
