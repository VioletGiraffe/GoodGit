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
	src/changefilter.h \
	src/commitgraph.h \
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
	src/gitparsers.h \
	src/gitprocess.h \
	src/gitrepository.h \
	src/hgcommandserver.h \
	src/hgparsers.h \
	src/hgprocess.h \
	src/hgrepository.h \
	src/historymodels.h \
	src/historywindow.h \
	src/incomingchangesdialog.h \
	src/init_logging.h \
	src/launchrequest.h \
	src/messageedit.h \
	src/movedblocks.h \
	src/pathcategory.h \
	src/pushpane.h \
	src/queryround.h \
	src/recentrepositories.h \
	src/recentrepositoriespanel.h \
	src/refreshscheduler.h \
	src/repository.h \
	src/repositoryfactory.h \
	src/repositorywatcher.h \
	src/repositorywindows.h \
	src/settings.h \
	src/settingspages.h \
	src/smoketest.h \
	src/stylesheet.h \
	src/textdiff.h \
	src/theme.h \
	src/unifieddiff.h \
	src/updatecheck.h \
	src/vcsprocess.h \
	src/vcstypes.h \
	src/version.h \
	src/welcomewindow.h \
	src/writeflow.h

SOURCES += \
	src/appmenus.cpp \
	src/changedfilesmodel.cpp \
	src/changefilter.cpp \
	src/commitgraph.cpp \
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
	src/gitparsers.cpp \
	src/gitprocess.cpp \
	src/gitrepository.cpp \
	src/hgcommandserver.cpp \
	src/hgparsers.cpp \
	src/hgprocess.cpp \
	src/hgrepository.cpp \
	src/historymodels.cpp \
	src/historywindow.cpp \
	src/incomingchangesdialog.cpp \
	src/init_logging.cpp \
	src/launchrequest.cpp \
	src/main.cpp \
	src/messageedit.cpp \
	src/movedblocks.cpp \
	src/pathcategory.cpp \
	src/pushpane.cpp \
	src/recentrepositories.cpp \
	src/recentrepositoriespanel.cpp \
	src/refreshscheduler.cpp \
	src/repository.cpp \
	src/repositoryfactory.cpp \
	src/repositorywatcher.cpp \
	src/repositorywindows.cpp \
	src/settingspages.cpp \
	src/smoketest.cpp \
	src/textdiff.cpp \
	src/theme.cpp \
	src/unifieddiff.cpp \
	src/updatecheck.cpp \
	src/vcsprocess.cpp \
	src/welcomewindow.cpp \
	src/writeflow.cpp

RESOURCES += res/theme.qrc

macx:ICON = res/goodgit.icns   # generated from res/goodgit.svg, see doc/BUILD.md

###################################################
#                 LIBS
###################################################

# code_editor before the libraries it uses: GNU ld resolves a static library's symbols only from the libraries after it
LIBS += -L$${BIN_DIR} -lcode_editor -lksyntaxhighlighting -lautoupdater -lqtutils -lcpputils -lthin_io

mac*|linux*|freebsd*{
	PRE_TARGETDEPS += $${BIN_DIR}/libcode_editor.a $${BIN_DIR}/libksyntaxhighlighting.a $${BIN_DIR}/libautoupdater.a $${BIN_DIR}/libqtutils.a \
		$${BIN_DIR}/libcpputils.a $${BIN_DIR}/libthin_io.a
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
