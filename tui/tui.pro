# The terminal UI: the commit view on Turbo Vision, over the same core as the app (doc/terminal-ui.md).

TEMPLATE = app
TARGET   = ggterm

QT = core   # nothing else: it must start where no display and no GUI libraries exist

CONFIG += console
CONFIG -= app_bundle

include(../global.pri)

Release:OUTPUT_DIR=release
Debug:OUTPUT_DIR=debug

DESTDIR     = ../bin/$${OUTPUT_DIR}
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
	src/consolelogpane.h \
	src/diffview.h \
	src/messageeditor.h \
	src/screenviews.h \
	src/terminalapplication.h \
	src/terminalpalette.h \
	src/terminalprompts.h

SOURCES += \
	src/changeslist.cpp \
	src/commitscreen.cpp \
	src/consolelogpane.cpp \
	src/diffview.cpp \
	src/main.cpp \
	src/messageeditor.cpp \
	src/screenviews.cpp \
	src/terminalapplication.cpp \
	src/terminalpalette.cpp \
	src/terminalprompts.cpp

# GNU ld resolves a static library's symbols only from the libraries after it: terminal_ui_support and core go before the libraries they use.
include(../terminal-ui-support/terminal-ui-support.pri)

# qtutils is built with QtWidgets, but only the two QtCore-only objects core needs are linked from it (core/core.pro).
LIBS += -L$${DESTDIR} -lcore -lqtutils -lcpputils -lthin_io
mac*|linux*|freebsd*: PRE_TARGETDEPS += $${DESTDIR}/libcore.a $${DESTDIR}/libqtutils.a $${DESTDIR}/libcpputils.a $${DESTDIR}/libthin_io.a

mac*: LIBS += -framework CoreServices # thin_io directory_watcher: FSEvents
