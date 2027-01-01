// Switch 2 Joy-Cons as more SDL controllers for controls.cpp (2026-12-30): include after SDL.h. The SDL calls controls.cpp makes go
// through these; the Joy-Cons that joy2_shelf.c holds answer as the controllers after SDL's last one, as SDL answers for Switch 1 Joy-Cons
// (a pair, one alone held sideways, or with Joy-Cons separated each its own), so seats, navigation, bindings and tuning need no second way.
// j2x_is(c): it is one of them; j2x_which(c): which (joy2_shelf.h).
#pragma once
#include <SDL2/SDL.h>
#include "joy2_shelf.h"

static const SDL_JoystickID J2X_INST = 0x4A320001;   // + which
static inline SDL_GameController *j2x_gc(int which) { static char mark[3]; return reinterpret_cast<SDL_GameController *>(&mark[which]); }
static inline int j2x_which(SDL_GameController *c) { for (int w = 0; w < 3; w++) if (c == j2x_gc(w)) return w; return -1; }
static inline bool j2x_is(SDL_GameController *c) { return j2x_which(c) >= 0; }
static inline int j2x_at(int i) { const int n = SDL_NumJoysticks(); return i < n ? -1 : j2s_at(i - n); }

static inline int j2x_NumJoysticks() { int k = 0; while (j2s_at(k) >= 0) k++; return SDL_NumJoysticks() + k; }
static inline SDL_bool j2x_IsGameController(int i) { return j2x_at(i) >= 0 ? SDL_TRUE : SDL_IsGameController(i); }
static inline SDL_JoystickID j2x_DeviceInstanceID(int i) { const int w = j2x_at(i); return w >= 0 ? J2X_INST + w : SDL_JoystickGetDeviceInstanceID(i); }
static inline SDL_GameController *j2x_FromInstanceID(SDL_JoystickID id) {
    const int w = int(id - J2X_INST);
    return w >= 0 && w < 3 ? (j2s_kind(w) ? j2x_gc(w) : nullptr) : SDL_GameControllerFromInstanceID(id);
}
static inline SDL_GameController *j2x_Open(int i) { const int w = j2x_at(i); return w >= 0 ? j2x_gc(w) : SDL_GameControllerOpen(i); }
static inline const char *j2x_Path(SDL_GameController *c) { return j2x_is(c) ? "" : SDL_GameControllerPath(c); }
static inline const char *j2x_Name(SDL_GameController *c) {
    if (!j2x_is(c)) return SDL_GameControllerName(c);
    const int k = j2s_kind(j2x_which(c));
    return k == 'L' ? "Joy-Con 2 (L)" : k == 'R' ? "Joy-Con 2 (R)" : "Joy-Con 2 (L/R)";
}
// GUID and serial byte for byte as the games' runtime makes them (joy2_seat.h j2w_DeviceGUID, j2_make): the seats (players=) and the
// tuning (pad_tuning=) are kept by them, so a player number given here holds in the game
static inline SDL_JoystickGUID j2x_DeviceGUID(int i) {
    const int w = j2x_at(i);
    if (w < 0) return SDL_JoystickGetDeviceGUID(i);
    const int k = j2s_kind(w);
    const SDL_JoystickGUID g = {{0x05, 0, 0, 0, 0x7e, 0x05, 0, 0, Uint8(k == 'L' ? 0x67 : k == 'J' ? 0x68 : 0x66), 0x20, 0, 0, 'j', '2', Uint8(k), 0}};
    return g;
}
static inline const char *j2x_Serial(SDL_GameController *c) {
    if (!j2x_is(c)) return SDL_GameControllerGetSerial(c);
    static char ser[3][40];   // (controls.cpp asks on the GUI thread only)
    const int w = j2x_which(c);
    j2s_serial(w, ser[w], sizeof ser[w]);
    return ser[w];
}
static inline SDL_bool j2x_HasSensor(SDL_GameController *c, SDL_SensorType t) { return j2x_is(c) ? SDL_TRUE : SDL_GameControllerHasSensor(c, t); }
static inline SDL_GameControllerType j2x_Type(SDL_GameController *c) {
    if (!j2x_is(c)) return SDL_GameControllerGetType(c);
    const int k = j2s_kind(j2x_which(c));
    return k == 'L' ? SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT : k == 'R' ? SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT : SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
}
static inline SDL_Joystick *j2x_Joystick(SDL_GameController *c) { return j2x_is(c) ? nullptr : SDL_GameControllerGetJoystick(c); }
static inline SDL_JoystickPowerLevel j2x_Power(SDL_Joystick *j) { return j ? SDL_JoystickCurrentPowerLevel(j) : SDL_JOYSTICK_POWER_UNKNOWN; }
static inline Sint16 j2x_Axis(SDL_GameController *c, SDL_GameControllerAxis a) { return j2x_is(c) ? Sint16(j2s_axis(j2x_which(c), int(a))) : SDL_GameControllerGetAxis(c, a); }
static inline Uint8 j2x_Button(SDL_GameController *c, SDL_GameControllerButton b) { return j2x_is(c) ? Uint8(j2s_button(j2x_which(c), int(b))) : SDL_GameControllerGetButton(c, b); }
static inline int j2x_Rumble(SDL_GameController *c, Uint16 lo, Uint16 hi, Uint32 ms) {
    if (!j2x_is(c)) return SDL_GameControllerRumble(c, lo, hi, ms);
    j2s_rumble(j2x_which(c), lo, hi, ms); return 0;
}

#define SDL_NumJoysticks j2x_NumJoysticks
#define SDL_IsGameController j2x_IsGameController
#define SDL_JoystickGetDeviceInstanceID j2x_DeviceInstanceID
#define SDL_GameControllerFromInstanceID j2x_FromInstanceID
#define SDL_GameControllerOpen j2x_Open
#define SDL_GameControllerPath j2x_Path
#define SDL_GameControllerName j2x_Name
#define SDL_JoystickGetDeviceGUID j2x_DeviceGUID
#define SDL_GameControllerGetSerial j2x_Serial
#define SDL_GameControllerHasSensor j2x_HasSensor
#define SDL_GameControllerGetType j2x_Type
#define SDL_GameControllerGetJoystick j2x_Joystick
#define SDL_JoystickCurrentPowerLevel j2x_Power
#define SDL_GameControllerGetAxis j2x_Axis
#define SDL_GameControllerGetButton j2x_Button
#define SDL_GameControllerRumble j2x_Rumble
