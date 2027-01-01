QT += core gui qml quick quickcontrols2 dbus

CONFIG += c++17 release
TARGET = gameshelf
TEMPLATE = app
# b16: Game Shelf's version, the same as the recompiler's runtime/version.h (tools/release/make_release.py refuses a release
# where they differ); CHANGELOG.md in the recompiler says what each version changed
VERSION = 0.1.27
DEFINES += GS_VERSION=\\\"$$VERSION\\\"

HEADERS += \
    src/backend.h \
    src/library.h \
    src/translator.h \
    src/bindings.h \
    src/controls.h \
    src/sounds.h \
    src/bluetooth.h \
    src/joy2/joy2_shelf.h \
    src/joy2/joy2_sdl.h

SOURCES += \
    src/main.cpp \
    src/backend.cpp \
    src/library.cpp \
    src/translator.cpp \
    src/bindings.cpp \
    src/controls.cpp \
    src/sounds.cpp \
    src/bluetooth.cpp \
    src/joy2/joy2_link.c \
    src/joy2/joy2_shelf.c

CONFIG += link_pkgconfig
PKGCONFIG += sdl2 xkbcommon

RESOURCES += src/resources.qrc
