# Tests for the app's code, built through tests.pro. They run in a QApplication, so they need a display: xvfb-run
# where there is none.
# Run from anywhere: the fixtures are found through the source tree.

TEMPLATE = app
TARGET = tests
CONFIG += console
CONFIG -= app_bundle
QT = core gui widgets svg   # svg: the theme's tinted glyphs
QT += core-private   # ../app/src/theme.cpp includes qtutils theme/cthemeiconhandler.h (private QAbstractFileEngineHandler)

include(../global.pri)

Release:OUTPUT_DIR=release/
Debug:OUTPUT_DIR=debug/

DESTDIR = bin/$${OUTPUT_DIR}
# Keyed by Qt version: make rebuilds by timestamp only, and a new kit's headers can predate the old objects
BUILD_DIR = build/$$[QT_VERSION]/$${OUTPUT_DIR}
OBJECTS_DIR = $${BUILD_DIR}
MOC_DIR = $${BUILD_DIR}
RCC_DIR = $${BUILD_DIR}

INCLUDEPATH += ../core/src ../app/src ../code-editor/src ../cpputils ../cpp-template-utils ../qtutils ../thin_io/src

DEFINES += FIXTURES_DIR=\\\"$$PWD/fixtures/\\\"

HEADERS += \
	../app/src/changedfilesmodel.h \
	../app/src/fileicons.h \
	../app/src/filelistdelegate.h \
	../app/src/filelistview.h \
	../app/src/theme.h \
	../code-editor/src/textfileformat.h \
	repositorytestutils.h

SOURCES += \
	../app/src/changedfilesmodel.cpp \
	../app/src/fileicons.cpp \
	../app/src/filelistdelegate.cpp \
	../app/src/filelistview.cpp \
	../app/src/theme.cpp \
	../code-editor/src/textfileformat.cpp \
	changefilter_tests.cpp \
	commitgraph_tests.cpp \
	commitpresentation_tests.cpp \
	consolelog_tests.cpp \
	fileicons_tests.cpp \
	filelist_tests.cpp \
	gitparsers_tests.cpp \
	gitrepository_tests.cpp \
	hgparsers_tests.cpp \
	hgrepository_tests.cpp \
	launchrequest_tests.cpp \
	main.cpp \
	messagecompletion_tests.cpp \
	movedblocks_tests.cpp \
	pathcategory_tests.cpp \
	repositorypaths_tests.cpp \
	terminalui_tests.cpp \
	textdiff_tests.cpp \
	textfileformat_tests.cpp \
	unifieddiff_tests.cpp \
	vcstypes_tests.cpp

RESOURCES += ../app/res/theme.qrc

# terminalui_tests.cpp runs the ggterm that tests.pro builds, in the harness's pseudo-terminal
include(../terminal-ui-support/test-harness/test-harness.pri)

win32 {
	INCLUDEPATH += ../shellmenu
	HEADERS += ../shellmenu/menucommands.h
	SOURCES += ../shellmenu/menucommands.cpp shellmenu_tests.cpp
}

mac*{
	LIBS += -framework AppKit -framework UniformTypeIdentifiers -framework CoreServices # thin_io directory_watcher: FSEvents
	HEADERS += ../app/src/fileicons_mac.h
	OBJECTIVE_SOURCES += ../app/src/fileicons_mac.mm
}

# The static libraries are linked as the app links them, in its order: tests.pro builds them first
LIBS += -L../bin/$${OUTPUT_DIR} -lcore -lqtutils -lcpputils -lthin_io
mac*|linux*|freebsd*: PRE_TARGETDEPS += ../bin/$${OUTPUT_DIR}libcore.a ../bin/$${OUTPUT_DIR}libqtutils.a \
	../bin/$${OUTPUT_DIR}libcpputils.a ../bin/$${OUTPUT_DIR}libthin_io.a
