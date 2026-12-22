# ggterm.exe, which loads the terminal UI's ggterm.dll: launcher.pro's twin, with a console

TEMPLATE = app
TARGET   = ggterm
QMAKE_PROJECT_NAME = terminallauncher   # a VS solution cannot hold two projects named after the same target

include(../version.pri)
include(../global.pri)

RC_ICONS = ../app/res/goodgit.ico

CONFIG -= qt
CONFIG += console
DEFINES += TERMINAL_LAUNCHER

Release:OUTPUT_DIR=release/
Debug:OUTPUT_DIR=debug/

DESTDIR     = ../bin/$${OUTPUT_DIR}
OBJECTS_DIR = ../build/$${OUTPUT_DIR}/terminallauncher

SOURCES += main.cpp

LIBS += -lkernel32
