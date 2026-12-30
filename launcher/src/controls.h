#pragma once

#include <QObject>
#include <QPointF>
#include <QTimer>
#include <QVariant>

class QWindow;

struct xkb_context;
struct xkb_keymap;

// Press-to-bind for the Controls panel: waits for the next controller button (SDL, by position, the same way the runtime
// reads pads) or keyboard key (its X11 name at the unshifted level, as the runtime's XLookupKeysym(e, 0) gives it).
// Only one wait at a time; Esc on the keyboard cancels either. SDL is opened the first time a pad is waited for.
class Controls : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString waiting READ waiting NOTIFY waitingChanged)   // "", "pad" or "key"
    Q_PROPERTY(QStringList pads READ pads NOTIFY padsChanged)        // names of the connected controllers
    // Players 1..4 (recomp b25): which controller sits where, by the runtime's own rules (backend_x11.c seat_pick): a controller
    // takes the seat remembered for it (seatIds, the runtime's players= format) if free, else the first free seat nobody had,
    // else the first free one; it keeps it while connected. Each: {empty, name, kind (pro, joycon-left, joycon-right,
    // joycon-pair, xbox, playstation, gamepad), battery (empty, low, medium, full, wired, "")}
    Q_PROPERTY(QVariantList seats READ seats NOTIFY seatsChanged)
    Q_PROPERTY(QString seatIds READ seatIds WRITE setSeatIds NOTIFY seatIdsChanged)
    // b24: while true the sticks don't move the shelf's pointer or scroll (the Controller tuning panel's live test), the d-pad
    // still moves the focus ring
    Q_PROPERTY(bool sticksFree READ sticksFree WRITE setSticksFree NOTIFY sticksFreeChanged)
    // the tuning panel's live test: how far South has been held towards ending it (0..1; navHoldBack at 1)
    Q_PROPERTY(qreal backHold READ backHold NOTIFY backHoldChanged)

public:
    explicit Controls(QObject *parent = nullptr);
    ~Controls() override;

    QString waiting() const { return m_waiting; }
    QStringList pads() const { return m_pads; }
    QVariantList seats() const { return m_seats; }
    QString seatIds() const { return m_seatIds.join('|'); }
    void setSeatIds(const QString &ids);
    bool sticksFree() const { return m_sticksFree; }
    qreal backHold() const { return m_backHold; }
    void setSticksFree(bool on);

    // Controller tuning (recomp b24, runtime/pad_tune.h, the same rules): the ini pad_tuning= text, per controller id
    // "ID,dzl,dzr,sensl,sensr,invl,invr,rumble,gyro,ginv|...". tuningFor: one controller's values (its defaults when not listed) as
    // {dzl, dzr, sensl, sensr, invl, invr, rumble, gyro, ginv}; tuningPut: the text with that controller's values replaced (all at their
    // defaults: taken out). Values are clamped as the runtime clamps them
    Q_INVOKABLE QVariantMap tuningFor(const QString &table, const QString &id) const { return tuningValues(table, id); }
    Q_INVOKABLE QString tuningPut(const QString &table, const QString &id, const QVariantMap &values) const { return tuningReplace(table, id, values); }
    static QVariantMap tuningValues(const QString &table, const QString &id);
    static QString tuningReplace(const QString &table, const QString &id, const QVariantMap &values);
    // the live test: one seat's controller as SDL reads it, before any tuning: {on, lx, ly, rx, ry (-32768..32767, SDL's y down),
    // lt, rt (0..32767), buttons: the names lit (A B X Y by the Switch's positions, L R ZL ZR + - LS RS D-pad Paddles)}
    Q_INVOKABLE QVariantMap live(int seat);
    Q_INVOKABLE void rumbleTest(int seat, int percent);   // a short rumble at that strength
    Q_INVOKABLE void watchSeats(bool on);   // keeps `seats` current (the shelf's controller bar)
    // Players (2026-12-28): the controllers of two seats change places (one may be empty), remembered like any seat (seatIds).
    // false, and nothing changes, when it would leave Player 1 empty while a controller is connected (the runtime moves one up)
    Q_INVOKABLE bool swapSeats(int a, int b);
    // the runtime's id of a controller: SDL GUID (hex) + "-" + serial, | ; and spaces made _ (the same as backend_x11.c dev_id)
    static QString deviceId(const QByteArray &guid16, const QString &serial);
    // the name the controller gives itself (the kernel's, at SDL's device path under sysRoot), else SDL's: a Backbone Pro that says it
    // is an Xbox controller is named Backbone Pro, not SDL's "Xbox Series X Controller" for the Xbox id (2026-12-10)
    static QString ownName(const QString &sysRoot, const QString &path, const QString &fallback);
    // a controller on Bluetooth: its address from the kernel (input uniq / HID_UNIQ, bus 0005), for Disconnect; "" otherwise
    static QString btAddress(const QString &sysRoot, const QString &path);
    // b33: SDL's combined Joy-Con pair has no device of its own: the Bluetooth addresses of the Joy-Cons connected (left first, then
    // right, comma-separated) when there is exactly one left and one right, so Disconnect drops both; "" otherwise
    static QString joyconPairAddresses(const QString &sysRoot);
    // A Bluetooth controller's battery from the kernel (2026-12-29; the runtime's pad_battery.h): the power supply of the HID device
    // whose HID_UNIQ is the address, else one whose name carries the address. {percent 0..100, charging, low, coarse}; empty when
    // the kernel has none. The percentage is the driver's, or a step (Joy-Cons, Pro Controller: Critical 5, Low 25, Normal 50,
    // High 75, Full 100: coarse). low: 15 % or less, or the Low / Critical step, and not on a charger. "a,b" (a Joy-Con pair):
    // the emptier half
    static QVariantMap batteryOf(const QString &sysRoot, const QString &addresses);
    // b33: Joy-Cons as a pair (SDL combines a left and a right) or each its own player; changes the controllers live
    Q_INVOKABLE void setJoyconsCombined(bool on);

    Q_INVOKABLE void waitPad();
    Q_INVOKABLE void waitKey();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void watchPads(bool on);   // keeps `pads` current while the panel is open
    // Controller navigation of the shelf (b14, 2026-12-06): while on, the pads are read 60 times a second. The d-pad and the
    // left stick give navMove (held: repeats); any other button gives navButton with its runtime physical name, for QML to
    // turn into a Switch action through the person's bindings. Paused while a press-to-bind waits. Buttons already down when
    // navigation starts (the one that closed a game, say) count only once let go.
    Q_INVOKABLE void navigate(bool on);
    // The left stick as a pointer (2026-12-06): Wayland lets no app move the real mouse pointer, so the shelf draws its own and
    // sends its window the mouse events a real mouse would (move = hover, click, wheel). x, y: the window's own coordinates.
    Q_INVOKABLE void pointerMove(QWindow *w, qreal x, qreal y);
    Q_INVOKABLE void pointerClick(QWindow *w, qreal x, qreal y);
    // press and hold (2026-12-14): the button goes down here, stays down through pointerMove (a drag: a scroll bar's handle,
    // a list pulled by hand) and comes up in pointerRelease. A press let go where it began is a click, as with a mouse
    Q_INVOKABLE void pointerPress(QWindow *w, qreal x, qreal y);
    Q_INVOKABLE void pointerRelease(QWindow *w, qreal x, qreal y);
    Q_INVOKABLE void pointerScroll(QWindow *w, qreal x, qreal y, int angle);
    // tells QML when the real mouse moves in w (not the stick's own moves): a watcher in the scene would keep hover from the
    // items under it, so this one sits on the window instead
    Q_INVOKABLE void watchMouse(QWindow *w);

    // the X11 key name of an evdev-based keycode (QKeyEvent::nativeScanCode), "" when it has none; for tests too
    QString keyName(quint32 keycode);

signals:
    void waitingChanged();
    void padsChanged();
    void seatsChanged();
    void batteryLow(int player, const QString &name, int percent);   // a seated controller's battery got low (once, until charged)
    void seatIdsChanged();   // a controller took a seat it did not have: the shelf keeps the new list (Backend::setPlayers)
    void sticksFreeChanged();
    void backHoldChanged();
    void navHoldBack();   // South held 1 s in the live controller test: end it (every press is the test's there)
    void padPressed(const QString &physical);   // runtime names: east south north west l r zl zr ...
    void keyPressed(const QString &key);        // X11 name, e.g. x, space, Shift_L
    void cancelled();
    void navMove(const QString &dir);          // up down left right
    void navButton(const QString &physical);
    void navButtonUp(const QString &physical);   // the button of the last navButton was let go (or navigation stopped)
    void navStick(qreal x, qreal y);   // the left stick past its dead zone, each poll: -1..1 (0, 0 once let go)
    void navScroll(qreal y);           // the right stick's up / down past its dead zone, each poll
    void mouseMoved();                 // the real mouse moved over 3 px

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    bool sdlUp();
    void openPads();
    void poll();
    quint32 padState();
    void setWaiting(const QString &w);
    void navPoll();
    void navScript();
    void updateWatch();

    QString m_waiting;
    QStringList m_pads;
    QVariantList m_seats;
    QStringList m_seatIds{"", "", "", ""};
    int m_seatInst[4] = {-1, -1, -1, -1};   // the SDL instance in each seat
    QStringList m_lowSaid;                  // the controllers (ids) whose low battery has been said
    bool m_watchSeats = false;
    bool m_sticksFree = false;
    qreal m_backHold = 0;
    qint64 m_southSince = 0;      // when South went down in the tuning panel (ms, monotonic; 0 = up)
    void updateSeats();
    QTimer m_poll, m_padWatch, m_nav;
    bool m_watchPanel = false, m_navOn = false;
    quint32 m_navHeld = 0;        // buttons that must be let go before they count
    QString m_navDir;             // the direction held, for the repeat
    qint64 m_navNext = 0;         // when it repeats (ms, monotonic)
    bool m_stickOn = false;       // the left stick was out of its dead zone last poll
    QPointF m_scriptStick;        // GAMESHELF_PAD_SCRIPT's held stick
    bool m_scriptStickWas = false;
    bool m_synthetic = false;     // the stick's own mouse events are on their way in
    bool m_pointerIn = false;     // the window was told the stick's pointer came in
    bool m_pointerDown = false;   // pointerPress without its pointerRelease yet
    quint32 m_navDownBit = 0;     // the button navButton was last sent for, until it is let go (navButtonUp)
    QString m_navDownName;
    QPointF m_mouseLast{-1, -1};
    QObject *m_mouseWindow = nullptr;
    void noteMouse(QEvent *e);
    quint32 m_held = 0;   // buttons already down when the wait began: only a fresh press counts
    int m_sdl = 0;        // 0 not tried, 1 up, -1 failed
    bool m_joyconsCombined = true;   // b33: SDL_HINT_JOYSTICK_HIDAPI_COMBINE_JOY_CONS
    // b33: after Separate / Combine, the Joy-Cons that arrive sit together from this seat (the pair's, or the lower half's):
    // separated, the left one here and the right one in the next seat; combined, the pair here. -1 none; until m_regroupUntil (ms)
    int m_regroupSeat = -1;
    qint64 m_regroupUntil = 0;
    xkb_context *m_xkb = nullptr;
    xkb_keymap *m_keymap = nullptr;
};
