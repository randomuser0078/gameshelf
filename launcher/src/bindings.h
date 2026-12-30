#pragma once

#include <QMap>
#include <QString>
#include <QStringList>

// Controller and keyboard bindings, in the runtime's own ini formats (the recompiler's runtime/pad_layout.h and
// runtime/key_map.h), so what the shelf shows is exactly what the game will do.
//
// Controller: button_layout (switch | xbox) gives every physical button an action; button_map overrides single buttons
// as physical:action pairs. Binding an action to a button SWAPS it with that button's old action, so every action
// stays on exactly one button.
// Keyboard: key_map is the whole table as key:action pairs (X11 key names); empty = the runtime's defaults. An action can
// have several keys (up to keyMaxPerAction); a key does one action. Binding an action to a key ADDS the key to it and takes
// the key away from any other action; binding a key the action already has takes it off.
namespace Bindings {

// Physical controller buttons, runtime names: east south north west = face buttons by position
QStringList padPhysical();
// Switch actions a controller button can do, in the order the panel lists them
QStringList padActions();
// Switch actions the keyboard can do: padActions plus the stick directions (ls_left ... rs_down)
QStringList keyActions();

// action -> physical button ("" when no button does it)
QMap<QString, QString> padTable(const QString &layout, const QString &buttonMap);
// the button_map that makes `physical` do `action` (swapping), relative to the layout; only differences are written
// `physical` may also be an extra button (padExtras): it then does `action` as well (no swap), or stops if it already did
QString padBind(const QString &layout, const QString &buttonMap, const QString &action, const QString &physical);
// extra buttons (back paddles, touchpad click): nothing by default, an action only through button_map
QStringList padExtras();
// action -> the extra buttons that also do it
QMap<QString, QStringList> padExtraTable(const QString &buttonMap);

QString keyDefault();   // runtime/key_map.h KEY_MAP_DEFAULT
// action -> its keys, in key_map order
QMap<QString, QStringList> keyTable(const QString &keyMap);
// the most keys one action can have (what a row of the panel shows); the runtime's bind_edit.h BE_KEYS_MAX
int keyMaxPerAction();
// the key_map after `key` is added to `action` (the key leaves every other action); a key the action already had is taken
// off instead. Unchanged when the action is full (keyMaxPerAction) or the key can't be bound
QString keyBind(const QString &keyMap, const QString &action, const QString &key);
// the key_map with `action` bound to no key (other actions keep theirs)
QString keyClear(const QString &keyMap, const QString &action);
// keys the runtime keeps for itself (quit, fullscreen, F-keys) or the desktop takes (Super): never bound
bool keyReserved(const QString &key);
// a person's name for an X11 key name: "Return" -> "Enter", "x" -> "X", "Shift_L" -> "Left Shift"
QString keyLabel(const QString &key);

}  // namespace Bindings
