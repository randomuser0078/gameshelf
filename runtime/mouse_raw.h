/* Raw mouse movement on X11 (2026-12-28): XInput 2 RawMotion, taken from libXi when the system has it (dlopen: no build or run
   dependency; without it the backend keeps reading the pointer). The pointer way (MotionNotify minus the window's centre, then a warp
   back) gives the desktop's pointer movement: with its acceleration, and counted from a centre that is out of date for every event
   that was already queued when the warp was sent. Raw movement is the mouse's own counts, each once.
   The few XInput 2 declarations used are written here (stable protocol, X11/extensions/XInput2.h), so libXi's headers are not needed. */
#ifndef MOUSE_RAW_H
#define MOUSE_RAW_H
#include <X11/Xlib.h>
#include <dlfcn.h>

typedef struct {
  int deviceid, mask_len;
  unsigned char* mask;
} MRawEventMask; /* XIEventMask */
typedef struct {
  int mask_len;
  unsigned char* mask;
  double* values;
} MRawValuators; /* XIValuatorState */
typedef struct {
  int type;
  unsigned long serial;
  Bool send_event;
  Display* display;
  int extension, evtype;
  Time time;
  int deviceid, sourceid, detail, flags;
  MRawValuators valuators;
  double* raw_values;
} MRawEvent; /* XIRawEvent */
enum { MRAW_ALL_MASTERS = 1 /* XIAllMasterDevices */, MRAW_MOTION = 17 /* XI_RawMotion */ };

/* asks the root window for raw motion; returns the extension's opcode for the event loop, 0 = not available (why says it) */
static int mouse_raw_init(Display* d, const char** why) {
  int op, ev, er, major = 2, minor = 0;
  *why = "the X server has no XInput extension";
  if(!XQueryExtension(d, "XInputExtension", &op, &ev, &er)) return 0;
  *why = "libXi is not installed";
  void* h = dlopen("libXi.so.6", RTLD_NOW | RTLD_LOCAL);
  if(!h) return 0;
  int (*query)(Display*, int*, int*) = (int (*)(Display*, int*, int*))dlsym(h, "XIQueryVersion");
  int (*select)(Display*, Window, MRawEventMask*, int) = (int (*)(Display*, Window, MRawEventMask*, int))dlsym(h, "XISelectEvents");
  *why = "libXi has no XInput 2";
  if(!query || !select || query(d, &major, &minor) != Success) return 0;
  unsigned char bits[4] = {0};
  bits[MRAW_MOTION >> 3] |= (unsigned char)(1 << (MRAW_MOTION & 7));
  MRawEventMask m = {MRAW_ALL_MASTERS, (int)sizeof bits, bits};
  *why = "raw motion was refused";
  if(select(d, DefaultRootWindow(d), &m, 1) != Success) return 0;
  XFlush(d);
  *why = "";
  return op;
}

/* one event of the loop: 1 = it was a raw motion (dx right, dy down, in the mouse's counts, unaccelerated), 0 = something else */
static int mouse_raw_event(Display* d, XEvent* e, int op, double* dx, double* dy) {
  if(!op || e->type != GenericEvent || e->xcookie.extension != op) return 0;
  if(!XGetEventData(d, &e->xcookie)) return 0;
  int got = 0;
  if(e->xcookie.evtype == MRAW_MOTION) {
    MRawEvent* r = (MRawEvent*)e->xcookie.data;
    const double* v = r->raw_values;
    *dx = *dy = 0;
    for(int i = 0; i < r->valuators.mask_len * 8; i++)
      if(r->valuators.mask[i >> 3] & (1 << (i & 7))) {
        if(i == 0) *dx = *v;
        if(i == 1) *dy = *v;
        v++;
      }
    got = *dx != 0 || *dy != 0; /* (the wheel's axes come as raw motion too) */
  }
  XFreeEventData(d, &e->xcookie);
  return got;
}
#endif
