#include "bindings.h"

#include <QRegularExpression>

namespace Bindings {

namespace {

// bit order of pad_layout.h: index = physical bit, PAD_GUEST[index] = the action at that bit under layout=switch
const QStringList kPhysical{"east", "south", "north", "west", "lstick", "rstick", "l", "r",
                            "zl", "zr", "plus", "minus", "left", "up", "right", "down"};
const QStringList kGuest{"a", "b", "x", "y", "lstick", "rstick", "l", "r",
                         "zl", "zr", "plus", "minus", "left", "up", "right", "down"};
const QStringList kAliases{"circle", "cross", "triangle", "square"};   // = east south north west
// extra buttons (pad_layout.h PAD_EXTRA_NAMES): press nothing unless button_map gives them an action, which they then do
// as well as the button that already does it (no swap)
const QStringList kExtras{"paddle1", "paddle2", "paddle3", "paddle4", "touchpad"};

const QString kKeyDefault =
    "x:a space:a z:b c:x v:y q:l e:r 1:zl 3:zr Return:plus KP_Enter:plus BackSpace:minus "
    "Left:left Up:up Right:right Down:down a:ls_left w:ls_up d:ls_right s:ls_down j:rs_left i:rs_up l:rs_right k:rs_down";

QVector<int> baseTable(const QString &layout) {
    QVector<int> to(16);
    for (int i = 0; i < 16; i++)
        to[i] = i;
    if (layout == "xbox" || layout == "label" || layout == "labels") {
        to[0] = 1; to[1] = 0; to[2] = 3; to[3] = 2;
    }
    return to;
}

QStringList tokens(const QString &s) {
    return s.split(QRegularExpression("[\\s,;]+"), Qt::SkipEmptyParts);
}

int physicalBit(const QString &name) {
    const int i = kPhysical.indexOf(name);
    if (i >= 0)
        return i;
    const int a = kAliases.indexOf(name);
    return a >= 0 ? a : -1;
}

// to[physical] = guest bit, -1 = none; bad entries are skipped like the runtime does
QVector<int> padFull(const QString &layout, const QString &buttonMap) {
    QVector<int> to = baseTable(layout);
    for (const QString &t : tokens(buttonMap.toLower())) {
        const int c = t.indexOf(':');
        if (c <= 0)
            continue;
        const int ph = physicalBit(t.left(c));
        const QString g = t.mid(c + 1);
        const int gu = g == "none" ? -1 : kGuest.indexOf(g);
        if (ph < 0 || (gu < 0 && g != "none"))
            continue;
        to[ph] = gu;
    }
    return to;
}

// extra -> action, from button_map (a later entry wins; none takes it away), in kExtras order
QMap<QString, QString> extrasOf(const QString &buttonMap) {
    QMap<QString, QString> out;
    for (const QString &t : tokens(buttonMap.toLower())) {
        const int c = t.indexOf(':');
        if (c <= 0 || !kExtras.contains(t.left(c)))
            continue;
        const QString g = t.mid(c + 1);
        if (g == "none")
            out.remove(t.left(c));
        else if (kGuest.contains(g))
            out[t.left(c)] = g;
    }
    return out;
}

QStringList extraTokens(const QMap<QString, QString> &extras) {
    QStringList s;
    for (const QString &x : kExtras)
        if (extras.contains(x))
            s << x + ":" + extras[x];
    return s;
}

QList<QPair<QString, QString>> keyPairs(const QString &keyMap) {
    QList<QPair<QString, QString>> out;
    const QStringList acts = keyActions();
    for (const QString &t : tokens(keyMap.trimmed().isEmpty() ? kKeyDefault : keyMap)) {
        const int c = t.lastIndexOf(':');
        if (c <= 0)
            continue;
        const QString a = t.mid(c + 1).toLower();
        if (acts.contains(a))
            out.append({t.left(c), a});
    }
    return out;
}

QString keyJoin(const QList<QPair<QString, QString>> &pairs) {
    QStringList s;
    for (const auto &p : pairs)
        s << p.first + ":" + p.second;
    return s.join(' ');
}

}  // namespace

QStringList padPhysical() { return kPhysical; }

QStringList padActions() {
    return {"a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus", "up", "down", "left", "right", "lstick", "rstick"};
}

QStringList keyActions() {
    return padActions() + QStringList{"ls_up", "ls_down", "ls_left", "ls_right", "rs_up", "rs_down", "rs_left", "rs_right"};
}

QMap<QString, QString> padTable(const QString &layout, const QString &buttonMap) {
    QMap<QString, QString> out;
    for (const QString &a : padActions())
        out[a] = QString();
    const QVector<int> to = padFull(layout, buttonMap);
    for (int ph = 0; ph < 16; ph++)
        if (to[ph] >= 0 && out.value(kGuest[to[ph]]).isEmpty())
            out[kGuest[to[ph]]] = kPhysical[ph];
    return out;
}

QStringList padExtras() { return kExtras; }

QMap<QString, QStringList> padExtraTable(const QString &buttonMap) {
    QMap<QString, QStringList> out;
    const auto ex = extrasOf(buttonMap);
    for (const QString &x : kExtras)
        if (ex.contains(x))
            out[ex[x]] << x;
    return out;
}

QString padBind(const QString &layout, const QString &buttonMap, const QString &action, const QString &physical) {
    QVector<int> to = padFull(layout, buttonMap);
    QMap<QString, QString> extras = extrasOf(buttonMap);
    const int ph = physicalBit(physical), gu = kGuest.indexOf(action);
    if (gu < 0 || (ph < 0 && !kExtras.contains(physical)))
        return buttonMap;
    if (ph < 0) {   // an extra button: it does `action` too; pressing it again for the same action takes it away
        if (extras.value(physical) == action)
            extras.remove(physical);
        else
            extras[physical] = action;
        const QVector<int> base = baseTable(layout);
        QStringList s;
        for (int i = 0; i < 16; i++)
            if (to[i] != base[i])
                s << kPhysical[i] + ":" + (to[i] < 0 ? QStringLiteral("none") : kGuest[to[i]]);
        return (s + extraTokens(extras)).join(' ');
    }
    const int old = to[ph];
    for (int q = 0; q < 16; q++)
        if (q != ph && to[q] == gu)
            to[q] = old;   // the button that did `action` takes over this button's old action
    to[ph] = gu;
    const QVector<int> base = baseTable(layout);
    QStringList s;
    for (int i = 0; i < 16; i++)
        if (to[i] != base[i])
            s << kPhysical[i] + ":" + (to[i] < 0 ? QStringLiteral("none") : kGuest[to[i]]);
    return (s + extraTokens(extras)).join(' ');
}

QString keyDefault() { return kKeyDefault; }

int keyMaxPerAction() { return 4; }

QMap<QString, QStringList> keyTable(const QString &keyMap) {
    QMap<QString, QStringList> out;
    for (const QString &a : keyActions())
        out[a] = QStringList();
    for (const auto &p : keyPairs(keyMap))
        if (!out[p.second].contains(p.first))
            out[p.second] << p.first;
    return out;
}

QString keyBind(const QString &keyMap, const QString &action, const QString &key) {
    if (!keyActions().contains(action) || key.isEmpty() || key.contains(':') || keyReserved(key))
        return keyMap;
    const QStringList has = keyTable(keyMap).value(action);
    const bool had = has.contains(key);
    if (!had && has.size() >= keyMaxPerAction())
        return keyMap;
    QList<QPair<QString, QString>> pairs;
    int last = -1;   // the action's last key so far: the new one goes after it, so the file keeps its order
    for (const auto &p : keyPairs(keyMap)) {
        if (p.first == key)
            continue;   // the key leaves every action (this one too: pressed again, it is taken off)
        pairs.append(p);
        if (p.second == action)
            last = pairs.size() - 1;
    }
    if (!had)
        pairs.insert(last < 0 ? pairs.size() : last + 1, {key, action});
    return keyJoin(pairs);
}

QString keyClear(const QString &keyMap, const QString &action) {
    QList<QPair<QString, QString>> pairs;
    for (const auto &p : keyPairs(keyMap))
        if (p.second != action)
            pairs.append(p);
    return keyJoin(pairs);
}

bool keyReserved(const QString &key) {
    static const QRegularExpression f("^F([1-9]|1[0-2])$");
    return key == "Escape" || key.startsWith("Super_") || key.startsWith("Meta_") || key.startsWith("Hyper_") || f.match(key).hasMatch();
}

QString keyLabel(const QString &key) {
    static const QMap<QString, QString> names{
        {"space", "Space"}, {"Return", "Enter"}, {"KP_Enter", "Keypad Enter"}, {"BackSpace", "Backspace"}, {"Tab", "Tab"},
        {"Shift_L", "Left Shift"}, {"Shift_R", "Right Shift"}, {"Control_L", "Left Ctrl"}, {"Control_R", "Right Ctrl"},
        {"Alt_L", "Left Alt"}, {"Alt_R", "Right Alt"}, {"ISO_Level3_Shift", "AltGr"}, {"Caps_Lock", "Caps Lock"},
        {"Left", "←"}, {"Up", "↑"}, {"Right", "→"}, {"Down", "↓"}, {"Prior", "Page Up"}, {"Next", "Page Down"},
        {"Home", "Home"}, {"End", "End"}, {"Insert", "Insert"}, {"Delete", "Delete"},
        {"comma", ","}, {"period", "."}, {"slash", "/"}, {"semicolon", ";"}, {"apostrophe", "'"}, {"bracketleft", "["},
        {"bracketright", "]"}, {"backslash", "\\"}, {"minus", "-"}, {"equal", "="}, {"grave", "`"},
        // mouse buttons (runtime key_map.h KEY_MOUSE): bound from the game's pause menu
        {"mouse_left", "Left click"}, {"mouse_middle", "Middle click"}, {"mouse_right", "Right click"},
        {"mouse_back", "Mouse back button"}, {"mouse_forward", "Mouse forward button"}};
    if (names.contains(key))
        return names[key];
    if (key.size() == 1)
        return key.toUpper();
    if (key.startsWith("KP_"))
        return "Keypad " + key.mid(3);
    return QString(key).replace('_', ' ');
}

}  // namespace Bindings
