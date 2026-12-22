###################################################
#            Basic configuration
###################################################

TEMPLATE = app
TARGET   = gg
win32 {
	TEMPLATE = lib   # gg.dll, loaded by the launcher's gg.exe, see doc/BUILD.md
	CONFIG += dll
	CONFIG += skip_target_version_ext   # qmake otherwise appends VERSION's major to a dll's name
}
macx:QMAKE_APPLICATION_BUNDLE_NAME = GoodGit   # the .app bundle is what the user sees on macOS; the binary inside it stays gg
macx:QMAKE_INFO_PLIST = res/Info.plist   # qmake generates a plist with no CFBundleName and no version keys

include(../version.pri)
include(../global.pri)

QT = core gui widgets svg   # the qsvg imageformats plugin renders the QSS glyphs; windeployqt only ships it when Qt Svg is linked
QT += core-private   # src/theme.cpp includes qtutils theme/cthemeiconhandler.h (private QAbstractFileEngineHandler)
QT += network   # the autoupdater library queries the GitHub releases API

Release:OUTPUT_DIR=release/
Debug:OUTPUT_DIR=debug/

BIN_DIR  = ../bin/$${OUTPUT_DIR}   # the static libs, and on Windows the exe that loads this
DESTDIR  = $${BIN_DIR}
win32:DESTDIR = $${BIN_DIR}lib   # the exe sits in BIN_DIR and loads this out of lib, see doc/BUILD.md
OBJECTS_DIR = ../build/$${OUTPUT_DIR}/$${TARGET}
MOC_DIR     = ../build/$${OUTPUT_DIR}/$${TARGET}
UI_DIR      = ../build/$${OUTPUT_DIR}/$${TARGET}
RCC_DIR     = ../build/$${OUTPUT_DIR}/$${TARGET}

###################################################
#               INCLUDEPATH
###################################################

INCLUDEPATH += \
	../core/src \
	../code-editor/src \
	../qtutils \
	../cpputils \
	../cpp-template-utils \
	../github-releases-autoupdater/src \
	../thin_io/src

###################################################
#                 SOURCES
###################################################

HEADERS += \
	src/appmenus.h \
	src/changedfilesmodel.h \
	src/commitgraphdelegate.h \
	src/commitwindow.h \
	src/consolelogview.h \
	src/diffpane.h \
	src/difftextview.h \
	src/editorwindow.h \
	src/externalapps.h \
	src/fileicons.h \
	src/filelistdelegate.h \
	src/filelistview.h \
	src/fileviewerwindow.h \
	src/historymodels.h \
	src/historywindow.h \
	src/incomingchangesdialog.h \
	src/init_logging.h \
	src/messageedit.h \
	src/pushpane.h \
	src/recentrepositoriespanel.h \
	src/refreshscheduler.h \
	src/repositorywindows.h \
	src/settingspages.h \
	src/smoketest.h \
	src/stylesheet.h \
	src/theme.h \
	src/updatecheck.h \
	src/version.h \
	src/welcomewindow.h \
	src/writeflow.h

SOURCES += \
	src/appmenus.cpp \
	src/changedfilesmodel.cpp \
	src/commitgraphdelegate.cpp \
	src/commitwindow.cpp \
	src/consolelogview.cpp \
	src/diffpane.cpp \
	src/difftextview.cpp \
	src/editorwindow.cpp \
	src/externalapps.cpp \
	src/fileicons.cpp \
	src/filelistdelegate.cpp \
	src/filelistview.cpp \
	src/fileviewerwindow.cpp \
	src/historymodels.cpp \
	src/historywindow.cpp \
	src/incomingchangesdialog.cpp \
	src/init_logging.cpp \
	src/main.cpp \
	src/messageedit.cpp \
	src/pushpane.cpp \
	src/recentrepositoriespanel.cpp \
	src/refreshscheduler.cpp \
	src/repositorywindows.cpp \
	src/settingspages.cpp \
	src/smoketest.cpp \
	src/theme.cpp \
	src/updatecheck.cpp \
	src/welcomewindow.cpp \
	src/writeflow.cpp

RESOURCES += res/theme.qrc

macx:ICON = res/goodgit.icns   # generated from res/goodgit.svg, see doc/BUILD.md

###################################################
#                 LIBS
###################################################

# core and code_editor before the libraries they use: GNU ld resolves a static library's symbols only from the libraries after it
LIBS += -L$${BIN_DIR} -lcore -lcode_editor -lksyntaxhighlighting -lautoupdater -lqtutils -lcpputils -lthin_io

mac*|linux*|freebsd*{
	PRE_TARGETDEPS += $${BIN_DIR}/libcore.a $${BIN_DIR}/libcode_editor.a $${BIN_DIR}/libksyntaxhighlighting.a $${BIN_DIR}/libautoupdater.a \
		$${BIN_DIR}/libqtutils.a $${BIN_DIR}/libcpputils.a $${BIN_DIR}/libthin_io.a
}

###################################################
#    Platform-specific sources, compiler options and libs
###################################################

unix {
	HEADERS += src/commandlinetool.h
	SOURCES += src/commandlinetool.cpp
}

mac*{
	LIBS += -framework AppKit -framework UniformTypeIdentifiers -framework CoreServices # thin_io directory_watcher: FSEvents

	HEADERS += src/commandlinetool_mac.h src/fileicons_mac.h src/finderservices_mac.h
	OBJECTIVE_SOURCES += src/commandlinetool_mac.mm src/fileicons_mac.mm src/finderservices_mac.mm
}
