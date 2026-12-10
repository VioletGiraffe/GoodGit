# The Explorer context menu: a COM server Explorer loads in-process, see shellmenu.cpp. No Qt.

TEMPLATE = lib
TARGET   = GoodGitShellMenu

# Its own version, not GoodGit's. Bump it on every change to the DLL: the installer names the installed file after it,
# and does not replace an installed file of the same version.
VERSION = 1.1.0
QMAKE_TARGET_DESCRIPTION = GoodGit Explorer context menu

include(../global.pri)

CONFIG -= qt
# static_runtime: the DLL imports only system DLLs, whichever process loads it
# skip_target_version_ext: qmake would otherwise append the major version to the file name
CONFIG += dll static_runtime skip_target_version_ext

Release:OUTPUT_DIR=release/
Debug:OUTPUT_DIR=debug/

# Beside gg.exe, which it starts
DESTDIR     = ../bin/$${OUTPUT_DIR}
OBJECTS_DIR = ../build/$${OUTPUT_DIR}/shellmenu

DEF_FILE = shellmenu.def

HEADERS += menucommands.h
SOURCES += menucommands.cpp shellmenu.cpp

LIBS += -lole32 -lshell32 -luser32 -lgdi32 -lwindowscodecs
