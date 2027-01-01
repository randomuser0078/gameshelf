QT += core gui quick testlib dbus
CONFIG += c++17 testcase
TARGET = gameshelf_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += ../src/backend.h ../src/library.h ../src/translator.h ../src/bindings.h ../src/controls.h ../src/bluetooth.h ../src/joy2/joy2_shelf.h ../src/joy2/joy2_sdl.h
SOURCES += gameshelf_tests.cpp ../src/backend.cpp ../src/library.cpp ../src/translator.cpp ../src/bindings.cpp ../src/controls.cpp ../src/bluetooth.cpp
CONFIG += link_pkgconfig
PKGCONFIG += sdl2 xkbcommon
