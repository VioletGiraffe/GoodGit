# The terminal UI: the commit view on Turbo Vision, over the same core as the app (doc/terminal-ui.md).

TEMPLATE = app
TARGET   = ggterm
win32 {
	TEMPLATE = lib   # ggterm.dll, loaded by the launcher's ggterm.exe, see doc/BUILD.md
	CONFIG += dll
	CONFIG += skip_target_version_ext   # qmake otherwise appends VERSION's major to a dll's name
}
CONFIG -= app_bundle

QT = core   # nothing else: it must start where no display and no GUI libraries exist

include(../version.pri)
include(../global.pri)

Release:OUTPUT_DIR=release
Debug:OUTPUT_DIR=debug

BIN_DIR     = ../bin/$${OUTPUT_DIR}   # the static libs, and on Windows the exe that loads this
DESTDIR     = $${BIN_DIR}
win32:DESTDIR = $${BIN_DIR}/lib   # the exe sits in BIN_DIR and loads this out of lib
OBJECTS_DIR = ../build/$${OUTPUT_DIR}/$${TARGET}
MOC_DIR     = ../build/$${OUTPUT_DIR}/$${TARGET}

INCLUDEPATH += \
	src \
	../core/src \
	../qtutils \
	../cpputils \
	../cpp-template-utils \
	../thin_io/src

HEADERS += \
	src/changeslist.h \
	src/commitscreen.h \
	src/completionlist.h \
	src/consolelogpane.h \
	src/diffview.h \
	src/messageeditor.h \
	src/paneborders.h \
	src/screenviews.h \
	src/terminalapplication.h \
	src/terminalpalette.h \
	src/terminalprompts.h

SOURCES += \
	src/changeslist.cpp \
	src/commitscreen.cpp \
	src/completionlist.cpp \
	src/consolelogpane.cpp \
	src/diffview.cpp \
	src/main.cpp \
	src/messageeditor.cpp \
	src/paneborders.cpp \
	src/screenviews.cpp \
	src/terminalapplication.cpp \
	src/terminalpalette.cpp \
	src/terminalprompts.cpp

# GNU ld resolves a static library's symbols only from the libraries after it: terminal_ui_support and core go before the libraries they use.
LIBS += -L$${BIN_DIR}
include(../terminal-ui-support/terminal-ui-support.pri)

# qtutils is built with QtWidgets, but only the two QtCore-only objects core needs are linked from it (core/core.pro).
LIBS += -lcore -lqtutils -lcpputils -lthin_io
mac*|linux*|freebsd*: PRE_TARGETDEPS += $${DESTDIR}/libcore.a $${DESTDIR}/libqtutils.a $${DESTDIR}/libcpputils.a $${DESTDIR}/libthin_io.a

mac*: LIBS += -framework CoreServices # thin_io directory_watcher: FSEvents
