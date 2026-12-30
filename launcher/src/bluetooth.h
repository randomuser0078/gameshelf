#pragma once

#include <QDBusAbstractAdaptor>
#include <QDBusObjectPath>
#include <QObject>
#include <QTimer>
#include <QVariant>
#include <QVariantList>

// Add controller (2026-12-10): Bluetooth pairing of game controllers through BlueZ on the system bus (org.bluez), no
// bluetoothctl. While the panel is open the adapter searches (StartDiscovery) and the list is read again every second
// (GetManagedObjects). Pair = Device1.Pair, then Trusted = true (it reconnects by itself next time), then Connect. Only
// while pairing, the shelf registers its own pairing agent (NoInputNoOutput: controllers pair with "just works"), so it never
// replaces the desktop's agent. A controller plugged in with a cable needs none of this: SDL sees it at once.
class Bluetooth : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)     // an adapter is there
    Q_PROPERTY(bool powered READ powered NOTIFY changed)
    Q_PROPERTY(bool searching READ searching NOTIFY changed)
    // nearby and known controllers: {path, name, address, paired, connected, busy (pairing / connecting now), kind (as
    // Controls' kinds, by name), rssi, wantsPair (paired but not connected and seen by the search: it is in pairing mode,
    // so its own pairing with this computer is most likely gone)}. Controllers only: BlueZ's icon input-gaming, or a controller's name
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)       // the last thing that happened, for the panel
    Q_PROPERTY(bool messageBad READ messageBad NOTIFY changed)

public:
    explicit Bluetooth(QObject *parent = nullptr);
    ~Bluetooth() override;

    bool available() const { return !m_adapter.isEmpty(); }
    bool powered() const { return m_powered; }
    bool searching() const { return m_searching; }
    QVariantList devices() const { return m_devices; }
    QString message() const { return m_message; }
    bool messageBad() const { return m_messageBad; }

    Q_INVOKABLE void start();   // the panel opened: turn Bluetooth on if it is off, search
    Q_INVOKABLE void stop();    // the panel closed: stop searching
    Q_INVOKABLE void pair(const QString &path);
    Q_INVOKABLE void connectDevice(const QString &path);
    Q_INVOKABLE void forget(const QString &path);   // RemoveDevice: for a controller that will not reconnect, pair it again
    // Pair again (2026-12-13): a controller the computer knows but whose own pairing is gone (a Joy-Con used on a Switch keeps one
    // host: the Switch replaced this computer's key, so every connect is refused, "Invalid exchange"). Forgets it, then pairs it
    // fresh as soon as the search sees it in pairing mode (within a minute). Also started by itself when a connect to a controller
    // that is right there in pairing mode fails or drops within seconds
    Q_INVOKABLE void repair(const QString &path);
    // the home screen's Disconnect: the connected device with this Bluetooth address lets go (it stays paired and reconnects
    // when it is turned on again); false when no such device is connected
    Q_INVOKABLE bool disconnectAddress(const QString &address);

    static bool looksLikeController(const QString &name, const QString &icon);
    // the kind to draw (Controls' kinds): by the name, else by the maker and model BlueZ knows once paired (Modalias
    // "usb:v045Ep0B13d011B": Microsoft = an Xbox layout, Sony = PlayStation, Nintendo by model), else a plain gamepad
    static QString kindOf(const QString &name, const QString &modalias = QString());
    // a connected controller whose HID device (its address in HID_UNIQ, under sysRoot) has no driver: Linux has the link but nothing
    // reads the buttons, so no app sees it (12-10: xpadneo's rule took the Backbone off hid-generic while xpadneo was not loaded)
    static bool withoutDriver(const QString &sysRoot, const QString &address);
    // a connected controller whose HID device was made before its identity was read (HID_ID with vendor and product 0): right
    // after a first pairing Linux gives it the generic driver, so buttons map wrongly; a reconnect gives it its own driver
    // (2026-12-29: OhSnap MCON, every first connection after a pairing). False while a record with an identity exists
    static bool unidentified(const QString &sysRoot, const QString &address);
    // two addresses of one controller: some (OhSnap MCON) pair under an address one higher or lower in ONE byte than the address
    // they used before, so a second pairing leaves the old entry behind as a dead duplicate. Not the last byte: two controllers
    // made one after the other differ there
    static bool twinAddress(const QString &a, const QString &b);

signals:
    void changed();

private:
    void refresh();
    void say(const QString &text, bool bad = false);
    void agentUp(bool on);
    void connectAfterPair(const QString &path, const QString &name, bool fresh);   // fresh: just paired (never forgotten by itself)
    bool seenNow(const QString &path) const;   // the search sees it at this moment (RSSI): it is on and in pairing mode
    void repairLost(const QString &path, const QString &name);   // the connect failed or dropped: pair again when it is there
    void reidentify(const QString &path, const QString &name);   // just paired and unidentified: disconnect and connect once
    bool forgetTwin(const QString &path, const QString &name);   // just paired: the same controller's entry under its old address goes
    void searchBegin();
    void searchEnd();

    QString m_adapter;          // /org/bluez/hci0
    bool m_powered = false, m_searching = false, m_wantSearch = false, m_agent = false;
    QString m_searchBus;       // the search's own D-Bus connection, "" when not searching (searchBegin / searchEnd)
    int m_searchSerial = 0;
    QVariantList m_devices;
    QString m_message;
    bool m_messageBad = false;
    QString m_busy;             // the device being paired / connected
    // repair: the address forgotten to be paired again, its name, until when the search waits for it, and the last address
    // paired again by itself with when (once per two minutes each: a fresh pairing that fails again does not go round in circles)
    QString m_repairAddr, m_repairName, m_autoAddr;
    QString m_identPath;        // the controller reconnected once for its identity (reidentify): not a second time
    bool m_twinGone = false;    // the pairing in progress removed an older entry of the same controller: said with "connected"
    qint64 m_repairUntil = 0, m_autoAt = 0;
    QTimer m_refresh;
};

// The pairing agent (org.bluez.Agent1), registered only while the shelf pairs and never as the default agent: BlueZ asks it
// only about the pairing the shelf itself started, and it says yes (controllers have no screen or keys for a code)
class BluetoothAgent : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.bluez.Agent1")

public:
    explicit BluetoothAgent(QObject *parent) : QDBusAbstractAdaptor(parent) {}

public slots:
    void Release() {}
    QString RequestPinCode(const QDBusObjectPath &) { return QStringLiteral("0000"); }
    uint RequestPasskey(const QDBusObjectPath &) { return 0; }
    void DisplayPasskey(const QDBusObjectPath &, uint, ushort) {}
    void DisplayPinCode(const QDBusObjectPath &, const QString &) {}
    void RequestConfirmation(const QDBusObjectPath &, uint) {}
    void RequestAuthorization(const QDBusObjectPath &) {}
    void AuthorizeService(const QDBusObjectPath &, const QString &) {}
    void Cancel() {}
};
