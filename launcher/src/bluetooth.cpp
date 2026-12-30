#include "bluetooth.h"
#include "controls.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDir>
#include <QFile>
#include <QDateTime>
#include <QRegularExpression>
#include <algorithm>

using InterfaceList = QMap<QString, QVariantMap>;
using ManagedObjects = QMap<QDBusObjectPath, InterfaceList>;
Q_DECLARE_METATYPE(InterfaceList)
Q_DECLARE_METATYPE(ManagedObjects)

namespace {
const QString kBluez = QStringLiteral("org.bluez");
const QString kAgentPath = QStringLiteral("/io/gameshelf/pairing_agent");
QDBusConnection bus() { return QDBusConnection::systemBus(); }

// Calls to BlueZ as plain messages (review 2026-12-10): no QDBusInterface, whose constructor introspects synchronously, and a short
// wait, so a stuck bluetoothd (adapter resets) holds the shelf for 2 s at most, never D-Bus's default 25 s
constexpr int kWaitMs = 2000;
QDBusMessage method(const QString &path, const QString &iface, const QString &name, const QVariantList &args) {
    QDBusMessage m = QDBusMessage::createMethodCall(kBluez, path, iface, name);
    m.setArguments(args);
    return m;
}
QDBusMessage callNow(const QString &path, const QString &iface, const QString &name, const QVariantList &args = {}) {
    return bus().call(method(path, iface, name, args), QDBus::Block, kWaitMs);
}
QDBusPendingCall callLater(const QString &path, const QString &iface, const QString &name, const QVariantList &args = {},
                           int ms = kWaitMs) {
    return bus().asyncCall(method(path, iface, name, args), ms);
}

QVariant prop(const QString &path, const QString &iface, const QString &name) {
    QDBusReply<QDBusVariant> r = callNow(path, "org.freedesktop.DBus.Properties", "Get", {iface, name});
    return r.isValid() ? r.value().variant() : QVariant();
}
void setProp(const QString &path, const QString &iface, const QString &name, const QVariant &v) {
    callLater(path, "org.freedesktop.DBus.Properties", "Set", {iface, name, QVariant::fromValue(QDBusVariant(v))});
}
// BlueZ's error names, said the way a person would understand them
QString friendly(const QString &error) {
    if (error.endsWith("AuthenticationFailed") || error.endsWith("AuthenticationRejected"))
        return QObject::tr("The controller said no. Hold its sync button again and try once more.");
    if (error.endsWith("AuthenticationTimeout") || error.endsWith("ConnectionAttemptFailed") || error.contains("Timeout") ||
        error.contains("NoReply"))
        return QObject::tr("The controller did not answer. Hold its sync button until the lights run, then try again.");
    if (error.endsWith("AlreadyExists"))
        return QObject::tr("Already paired.");
    if (error.endsWith("InProgress"))
        return QObject::tr("Already pairing. One moment…");
    if (error.endsWith("NotReady"))
        return QObject::tr("Bluetooth is not ready yet.");
    return QObject::tr("Pairing did not work. Hold the sync button again, then press Pair. (%1)").arg(error.section('.', -1));
}
}  // namespace

Bluetooth::Bluetooth(QObject *parent) : QObject(parent) {
    qDBusRegisterMetaType<InterfaceList>();
    qDBusRegisterMetaType<ManagedObjects>();
    m_refresh.setInterval(1000);
    connect(&m_refresh, &QTimer::timeout, this, &Bluetooth::refresh);
    QTimer::singleShot(0, this, &Bluetooth::refresh);
}

Bluetooth::~Bluetooth() {
    searchEnd();
    agentUp(false);
}

bool Bluetooth::looksLikeController(const QString &name, const QString &icon) {
    static const QRegularExpression names(
        "joy-?con|pro controller|8bitdo|gamepad|game ?controller|wireless controller|xbox|dualsense|dualshock|"
        "nes controller|snes controller|n64 controller|genesis|gamecube",
        QRegularExpression::CaseInsensitiveOption);
    return icon == "input-gaming" || names.match(name).hasMatch();
}

QString Bluetooth::kindOf(const QString &name, const QString &modalias) {
    const QString m = modalias.toLower();
    const qsizetype v = m.indexOf(":v"), p = m.indexOf('p', v + 6);
    const QString maker = v >= 0 ? m.mid(v + 2, 4) : QString(), model = p >= 0 ? m.mid(p + 1, 4) : QString();
    const QString n = name.toLower();
    if (n.contains("joy-con (l)") || n.contains("joycon (l)") || n.contains("joy-con l"))
        return "joycon-left";
    if (n.contains("joy-con (r)") || n.contains("joycon (r)") || n.contains("joy-con r"))
        return "joycon-right";
    if (n.contains("joy-con") || n.contains("joycon"))
        return "joycon-pair";
    if (n.contains("pro controller"))
        return "pro";
    if (n.contains("xbox"))
        return "xbox";
    if (n.contains("dualsense") || n.contains("dualshock") || n.contains("wireless controller"))
        return "playstation";
    if (maker == "057e")
        return model == "2006" ? "joycon-left" : model == "2007" ? "joycon-right" : model == "2009" ? "pro" : "gamepad";
    if (maker == "045e")
        return "xbox";
    if (maker == "054c")
        return "playstation";
    return "gamepad";
}

void Bluetooth::say(const QString &text, bool bad) {
    m_message = text;
    m_messageBad = bad;
    emit changed();
}

bool Bluetooth::withoutDriver(const QString &sysRoot, const QString &address) {
    const QByteArray uniq = "HID_UNIQ=" + address.toLower().toUtf8();
    const QString dir = sysRoot + "/bus/hid/devices";
    bool seen = false;
    for (const QString &dev : QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile f(dir + "/" + dev + "/uevent");
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QList<QByteArray> lines = f.readAll().split('\n');
        if (!lines.contains(uniq))
            continue;
        bool driver = false;
        for (const QByteArray &l : lines)
            driver = driver || l.startsWith("DRIVER=");
        if (driver)
            return false;   // one with a driver: it works (an old one left without a driver doesn't matter)
        seen = true;
    }
    return seen;   // false when there is no HID device for it (yet: it appears a moment after connecting)
}

bool Bluetooth::unidentified(const QString &sysRoot, const QString &address) {
    const QByteArray uniq = "HID_UNIQ=" + address.toLower().toUtf8();
    const QString dir = sysRoot + "/bus/hid/devices";
    bool blank = false;
    for (const QString &dev : QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile f(dir + "/" + dev + "/uevent");
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QList<QByteArray> lines = f.readAll().split('\n');
        if (!lines.contains(uniq))
            continue;
        for (const QByteArray &l : lines) {
            if (!l.startsWith("HID_ID="))
                continue;
            const QList<QByteArray> id = l.mid(7).split(':');   // bus:vendor:product
            if (id.size() == 3 && id[1].toUInt(nullptr, 16) == 0 && id[2].toUInt(nullptr, 16) == 0)
                blank = true;
            else
                return false;   // one with an identity: it works
        }
    }
    return blank;
}

bool Bluetooth::twinAddress(const QString &a, const QString &b) {
    const QStringList x = a.split(':'), y = b.split(':');
    if (x.size() != 6 || y.size() != 6)
        return false;
    int differ = -1;
    for (int i = 0; i < 6; i++) {
        bool okX = false, okY = false;
        const int p = x[i].toInt(&okX, 16), q = y[i].toInt(&okY, 16);
        if (!okX || !okY)
            return false;
        if (p == q)
            continue;
        if (differ >= 0 || qAbs(p - q) != 1)
            return false;
        differ = i;
    }
    return differ >= 0 && differ < 5;
}

bool Bluetooth::forgetTwin(const QString &path, const QString &name) {
    const QString address = prop(path, "org.bluez.Device1", "Address").toString();
    QDBusReply<ManagedObjects> reply = callNow("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    if (!reply.isValid() || address.isEmpty() || m_adapter.isEmpty())
        return false;
    bool any = false;
    const ManagedObjects objects = reply.value();
    for (auto it = objects.begin(); it != objects.end(); ++it) {
        const QVariantMap d = it.value().value("org.bluez.Device1");
        if (d.isEmpty() || it.key().path() == path || !d.value("Paired").toBool() || d.value("Connected").toBool())
            continue;
        if (d.value("Alias").toString() != name && d.value("Name").toString() != name)
            continue;
        if (!twinAddress(address, d.value("Address").toString()))
            continue;
        const QDBusMessage r = callNow(m_adapter, "org.bluez.Adapter1", "RemoveDevice", {QVariant::fromValue(it.key())});
        qInfo("bluetooth: %s paired as %s: its older entry %s %s", qPrintable(name), qPrintable(address), qPrintable(d.value("Address").toString()),
              r.type() == QDBusMessage::ErrorMessage ? qPrintable("stays: " + r.errorMessage()) : "removed");
        any = any || r.type() != QDBusMessage::ErrorMessage;
    }
    return any;
}

void Bluetooth::reidentify(const QString &path, const QString &name) {
    m_identPath = path;
    m_busy = path;
    say(tr("Finishing the set-up of %1…").arg(name));
    auto *w = new QDBusPendingCallWatcher(callLater(path, "org.bluez.Device1", "Disconnect", {}, 15000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, path, name](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        // (whatever the disconnect answered: the connect below says what is wrong, if anything)
        QTimer::singleShot(3000, this, [this, path, name] {
            m_busy.clear();
            connectAfterPair(path, name, true);
        });
    });
    refresh();
}

void Bluetooth::refresh() {
    QDBusReply<ManagedObjects> reply = callNow("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    QString adapter;
    bool powered = false, discovering = false;
    QVariantList list;
    if (reply.isValid()) {
        const ManagedObjects objects = reply.value();
        for (auto it = objects.begin(); it != objects.end(); ++it) {
            if (it.value().contains("org.bluez.Adapter1") && adapter.isEmpty()) {
                adapter = it.key().path();
                const QVariantMap a = it.value().value("org.bluez.Adapter1");
                powered = a.value("Powered").toBool();
                discovering = a.value("Discovering").toBool();
            }
        }
        for (auto it = objects.begin(); it != objects.end(); ++it) {
            if (!it.value().contains("org.bluez.Device1"))
                continue;
            const QVariantMap d = it.value().value("org.bluez.Device1");
            const QString name = d.value("Alias").toString().isEmpty() ? d.value("Name").toString() : d.value("Alias").toString();
            if (!looksLikeController(d.value("Name").toString() + " " + name, d.value("Icon").toString()))
                continue;
            const bool paired = d.value("Paired").toBool(), connected = d.value("Connected").toBool();
            // a controller nearby that is not paired only counts while it answers (RSSI): an old sighting is no use
            if (!paired && !d.contains("RSSI") && it.key().path() != m_busy)
                continue;
            const QVariantMap battery = connected ? Controls::batteryOf("/sys", d.value("Address").toString()) : QVariantMap();
            list << QVariantMap{{"path", it.key().path()}, {"name", name.isEmpty() ? d.value("Address").toString() : name},
                                {"address", d.value("Address")}, {"paired", paired}, {"connected", connected},
                                {"noDriver", connected && withoutDriver("/sys", d.value("Address").toString())},
                                // a connected controller's battery, percent (the kernel's; -1: it has none)
                                {"battery", battery.value("percent", -1).toInt()}, {"batteryLow", battery.value("low").toBool()},
                                {"charging", battery.value("charging").toBool()},
                                {"busy", it.key().path() == m_busy}, {"kind", kindOf(name, d.value("Modalias").toString())},
                                {"rssi", d.contains("RSSI") ? d.value("RSSI").toInt() : -999},
                                {"wantsPair", paired && !connected && d.contains("RSSI")}};
        }
    }
    // connected first, then paired, then the strongest signal; the order stays put while nothing changes
    std::stable_sort(list.begin(), list.end(), [](const QVariant &a, const QVariant &b) {
        const QVariantMap x = a.toMap(), y = b.toMap();
        if (x["connected"] != y["connected"])
            return x["connected"].toBool();
        if (x["paired"] != y["paired"])
            return x["paired"].toBool();
        return x["name"].toString() < y["name"].toString();
    });
    const bool was = available();
    if (adapter != m_adapter || powered != m_powered || discovering != m_searching || list != m_devices) {
        m_adapter = adapter;
        m_powered = powered;
        m_searching = discovering;
        m_devices = list;
        emit changed();
    }
    // Bluetooth turned off (or the adapter gone) under our search: drop it, so it starts fresh when the adapter is back
    if (!m_searchBus.isEmpty() && (!m_powered || m_adapter.isEmpty()))
        searchEnd();
    // keep searching while the panel is open (once per search: see searchBegin); also while a forgotten controller is awaited
    if ((m_wantSearch || !m_repairAddr.isEmpty()) && m_powered && !m_searching && m_busy.isEmpty())
        searchBegin();
    // repair: the forgotten controller is back in the search, as a new one: pair it
    if (!m_repairAddr.isEmpty() && m_busy.isEmpty()) {
        QString found;
        for (const QVariant &v : m_devices) {
            const QVariantMap d = v.toMap();
            if (!d["paired"].toBool() && d["rssi"].toInt() != -999 && !d["address"].toString().compare(m_repairAddr, Qt::CaseInsensitive))
                found = d["path"].toString();
        }
        if (!found.isEmpty()) {
            m_repairAddr.clear();
            pair(found);
        } else if (QDateTime::currentMSecsSinceEpoch() > m_repairUntil) {
            const QString name = m_repairName;
            m_repairAddr.clear();
            if (!m_wantSearch)
                searchEnd();
            say(tr("%1 did not show up. Hold its sync button until the lights run, then press Pair.").arg(name), true);
        }
    }
    if (!was && available() && m_wantSearch)
        start();
}

void Bluetooth::start() {
    m_wantSearch = true;
    m_refresh.start();
    refresh();
    if (m_adapter.isEmpty()) {
        say(tr("No Bluetooth on this PC. A controller with a cable works without it."), true);
        return;
    }
    if (!m_powered) {
        setProp(m_adapter, "org.bluez.Adapter1", "Powered", true);   // the panel exists to pair: turning it on is what's asked
        say(tr("Turning Bluetooth on…"));
    } else if (m_message.isEmpty() || !m_messageBad) {
        say(tr("Looking for controllers…"));
    }
    searchBegin();
}

// The search lives on a D-Bus connection of its own, started once and closed when it ends (2026-12-10, your pairing test +
// btmon): after the panel closed the adapter kept searching until Game Shelf quit. The old code sent filter + start twice
// (start() and the first refresh, before Discovering turned true); BlueZ 5.88 ended up holding a search nobody owned, most likely
// from that, even past our StopDiscovery, and only a bluetoothd restart cleared it. Started once, stop ends it within a second (3 of 3 hidden runs,
// open + close twice each); closing the connection makes BlueZ drop anything of ours that is left regardless
namespace {
QDBusMessage adapterCall(const QString &adapter, const QString &name, const QVariantList &args = {}) {
    QDBusMessage m = QDBusMessage::createMethodCall(kBluez, adapter, "org.bluez.Adapter1", name);
    m.setArguments(args);
    return m;
}
const QVariantList kFilter{QVariantMap{{"Transport", "auto"}, {"DuplicateData", false}}};
}  // namespace

void Bluetooth::searchBegin() {
    // once per search: a second filter + start while BlueZ is already searching (refresh runs before Discovering turns true)
    // left a search that outlived even the closed connection (2026-12-10 trace)
    if (m_adapter.isEmpty() || !m_searchBus.isEmpty())
        return;
    const QString name = QStringLiteral("gameshelf-bt-search-%1").arg(++m_searchSerial);
    if (!QDBusConnection::connectToBus(QDBusConnection::SystemBus, name).isConnected()) {
        QDBusConnection::disconnectFromBus(name);
        return;
    }
    m_searchBus = name;
    QDBusConnection c(m_searchBus);
    c.asyncCall(adapterCall(m_adapter, "SetDiscoveryFilter", kFilter), kWaitMs);
    c.asyncCall(adapterCall(m_adapter, "StartDiscovery"), kWaitMs);   // (after the filter: one connection keeps the order)
}

void Bluetooth::searchEnd() {
    if (m_searchBus.isEmpty())
        return;
    if (!m_adapter.isEmpty()) {
        const QDBusMessage r = QDBusConnection(m_searchBus).call(adapterCall(m_adapter, "StopDiscovery"), QDBus::Block, kWaitMs);
        if (r.type() == QDBusMessage::ErrorMessage)
            qInfo("bluetooth: stop search: %s", qPrintable(r.errorMessage()));
    }
    QDBusConnection::disconnectFromBus(m_searchBus);   // (BlueZ drops whatever of ours is left with the connection)
    m_searchBus.clear();
}

void Bluetooth::stop() {
    m_wantSearch = false;
    m_repairAddr.clear();   // (a controller awaited to pair again: the panel closed, nothing waits any more)
    m_refresh.stop();
    searchEnd();
    m_message.clear();
    m_messageBad = false;
    emit changed();
}

void Bluetooth::agentUp(bool on) {
    if (on == m_agent)
        return;
    if (on) {
        static QObject *holder = nullptr;
        if (!holder) {
            holder = new QObject(this);
            new BluetoothAgent(holder);
            bus().registerObject(kAgentPath, holder);
        }
        m_agent = callNow("/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                          {QVariant::fromValue(QDBusObjectPath(kAgentPath)), "NoInputNoOutput"})
                      .type() != QDBusMessage::ErrorMessage;
    } else {
        callNow("/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent", {QVariant::fromValue(QDBusObjectPath(kAgentPath))});
        m_agent = false;
    }
}

void Bluetooth::pair(const QString &path) {
    if (!m_busy.isEmpty())
        return;
    const QString name = prop(path, "org.bluez.Device1", "Alias").toString();
    m_busy = path;
    // pairing goes better with the search stopped (the radio is not shared with it)
    searchEnd();   // (the search starts again by itself once the pairing is over: refresh)
    agentUp(true);
    say(tr("Pairing %1…").arg(name));
    auto *w = new QDBusPendingCallWatcher(callLater(path, "org.bluez.Device1", "Pair", {}, 60000), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, path, name](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        QDBusPendingReply<> r = *w;
        agentUp(false);
        if (r.isError() && !r.error().name().endsWith("AlreadyExists")) {
            m_busy.clear();
            say(friendly(r.error().name()), true);
            refresh();
            return;
        }
        setProp(path, "org.bluez.Device1", "Trusted", true);   // it reconnects by itself from now on
        m_identPath.clear();
        m_twinGone = forgetTwin(path, name);
        connectAfterPair(path, name, true);
    });
    refresh();
}

void Bluetooth::connectAfterPair(const QString &path, const QString &name, bool fresh) {
    m_busy = path;
    say(tr("Connecting %1…").arg(name));
    auto *w = new QDBusPendingCallWatcher(callLater(path, "org.bluez.Device1", "Connect", {}, 30000), this);
    const bool seen = !fresh && seenNow(path);   // an OLD pairing, and in pairing mode right now: a refused connect means it is gone
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, path, name, seen, fresh](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        QDBusPendingReply<> r = *w;
        m_busy.clear();
        if (r.isError() && !r.error().name().endsWith("AlreadyConnected")) {
            if (seen) {
                repairLost(path, name);
                return;
            }
            say(friendly(r.error().name()), true);
        } else {
            say(m_twinGone ? tr("%1 is connected. Its older entry was removed.").arg(name) : tr("%1 is connected.").arg(name));
            // "connected for a split second" (2026-12-13, Joy-Cons back from the Switch): BlueZ's connect can succeed and the link
            // drop at once when the controller refuses the old key. Still connected 4 s later = fine
            QTimer::singleShot(4000, this, [this, path, name, seen, fresh] {
                if (!m_busy.isEmpty())
                    return;
                if (prop(path, "org.bluez.Device1", "Connected").toBool()) {
                    // a first connection can come up without the controller's identity (the generic driver): once more
                    if (fresh && m_identPath != path && unidentified("/sys", prop(path, "org.bluez.Device1", "Address").toString()))
                        reidentify(path, name);
                    return;
                }
                if (!fresh && (seen || seenNow(path)))
                    repairLost(path, name);
                else
                    say(tr("%1 connected and dropped again. If it was used on a Switch since, hold its sync button and press Pair.").arg(name), true);
                refresh();
            });
        }
        refresh();
    });
    refresh();
}

bool Bluetooth::seenNow(const QString &path) const {
    for (const QVariant &v : m_devices)
        if (v.toMap()["path"].toString() == path)
            return v.toMap()["rssi"].toInt() != -999;
    return false;
}

void Bluetooth::repairLost(const QString &path, const QString &name) {
    const QString address = prop(path, "org.bluez.Device1", "Address").toString();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (address.isEmpty() || (!m_autoAddr.compare(address, Qt::CaseInsensitive) && now - m_autoAt < 120000)) {
        say(tr("%1 does not accept this PC. Forget it, hold its sync button, then pair it again.").arg(name), true);
        refresh();
        return;
    }
    m_autoAddr = address;
    m_autoAt = now;
    repair(path);
}

void Bluetooth::repair(const QString &path) {
    if (!m_busy.isEmpty() || m_adapter.isEmpty())
        return;
    const QString name = prop(path, "org.bluez.Device1", "Alias").toString(), address = prop(path, "org.bluez.Device1", "Address").toString();
    if (address.isEmpty())
        return;
    QDBusMessage r = callNow(m_adapter, "org.bluez.Adapter1", "RemoveDevice", {QVariant::fromValue(QDBusObjectPath(path))});
    if (r.type() == QDBusMessage::ErrorMessage) {
        say(friendly(r.errorName()), true);
        refresh();
        return;
    }
    m_repairAddr = address;
    m_repairName = name;
    m_repairUntil = QDateTime::currentMSecsSinceEpoch() + 60000;
    say(tr("Pairing %1 again: keep it in pairing mode (hold its sync button until the lights run)…").arg(name));
    refresh();
}

void Bluetooth::connectDevice(const QString &path) {
    if (!m_busy.isEmpty())
        return;
    connectAfterPair(path, prop(path, "org.bluez.Device1", "Alias").toString(), false);
}

bool Bluetooth::disconnectAddress(const QString &address) {
    if (address.contains(',')) {   // b33: a Joy-Con pair (Controls::joyconPairAddresses): both
        bool any = false;
        for (const QString &one : address.split(',', Qt::SkipEmptyParts))
            any |= disconnectAddress(one.trimmed());
        return any;
    }
    QDBusReply<ManagedObjects> reply = callNow("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    if (!reply.isValid() || address.isEmpty())
        return false;
    const ManagedObjects objects = reply.value();
    for (auto it = objects.begin(); it != objects.end(); ++it) {
        const QVariantMap d = it.value().value("org.bluez.Device1");
        if (d.isEmpty() || d.value("Address").toString().compare(address, Qt::CaseInsensitive) || !d.value("Connected").toBool())
            continue;
        const QString path = it.key().path(), name = d.value("Alias").toString();
        auto *w = new QDBusPendingCallWatcher(callLater(path, "org.bluez.Device1", "Disconnect", {}, 15000), this);
        connect(w, &QDBusPendingCallWatcher::finished, this, [this, name](QDBusPendingCallWatcher *w) {
            w->deleteLater();
            QDBusPendingReply<> r = *w;
            if (r.isError())
                say(friendly(r.error().name()), true);
            else
                say(tr("%1 is disconnected. Turn it on again to reconnect.").arg(name));
            refresh();
        });
        return true;
    }
    return false;
}

void Bluetooth::forget(const QString &path) {
    if (!m_busy.isEmpty() || m_adapter.isEmpty())
        return;
    const QString name = prop(path, "org.bluez.Device1", "Alias").toString();
    QDBusMessage r = callNow(m_adapter, "org.bluez.Adapter1", "RemoveDevice", {QVariant::fromValue(QDBusObjectPath(path))});
    if (r.type() == QDBusMessage::ErrorMessage)
        say(friendly(r.errorName()), true);
    else
        say(tr("%1 forgotten. Hold its sync button to pair it again.").arg(name));
    refresh();
}
