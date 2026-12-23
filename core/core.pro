# The layers from the repository boundary down (doc/ARCHITECTURE.md), as a static library the app and the tests link.

TEMPLATE = lib
TARGET   = core
CONFIG  += staticlib

include(../global.pri)

QT = core   # nothing else: #include <QWidget> in here must fail to compile

Release:OUTPUT_DIR=release
Debug:OUTPUT_DIR=debug

DESTDIR     = ../bin/$${OUTPUT_DIR}
OBJECTS_DIR = ../build/$${OUTPUT_DIR}/$${TARGET}
MOC_DIR     = ../build/$${OUTPUT_DIR}/$${TARGET}

# qtutils: QtCore headers alone. Whatever links this library links qtutils after it, for what two of them declare:
# appdialogs/csettingsnotifier.h (its moc output) and string/stringutils.h.
INCLUDEPATH += \
	../qtutils \
	../cpputils \
	../cpp-template-utils \
	../thin_io/src

HEADERS += \
	src/changedfiles.h \
	src/changefilter.h \
	src/commitgraph.h \
	src/commitpresentation.h \
	src/commitsession.h \
	src/consolelog.h \
	src/diffdisplay.h \
	src/gitparsers.h \
	src/gitprocess.h \
	src/gitrepository.h \
	src/hgcommandserver.h \
	src/hgparsers.h \
	src/hgprocess.h \
	src/hgrepository.h \
	src/incomingchecks.h \
	src/launchrequest.h \
	src/messagecompletion.h \
	src/movedblocks.h \
	src/pathcategory.h \
	src/pushflow.h \
	src/queryround.h \
	src/recentrepositories.h \
	src/refreshscheduler.h \
	src/repository.h \
	src/repositoryfactory.h \
	src/repositorywatcher.h \
	src/rowdiffs.h \
	src/settings.h \
	src/textdiff.h \
	src/unifieddiff.h \
	src/userprompts.h \
	src/vcsprocess.h \
	src/vcstypes.h \
	src/writeflow.h

SOURCES += \
	src/changedfiles.cpp \
	src/changefilter.cpp \
	src/commitgraph.cpp \
	src/commitpresentation.cpp \
	src/commitsession.cpp \
	src/consolelog.cpp \
	src/diffdisplay.cpp \
	src/gitparsers.cpp \
	src/gitprocess.cpp \
	src/gitrepository.cpp \
	src/hgcommandserver.cpp \
	src/hgparsers.cpp \
	src/hgprocess.cpp \
	src/hgrepository.cpp \
	src/incomingchecks.cpp \
	src/launchrequest.cpp \
	src/messagecompletion.cpp \
	src/movedblocks.cpp \
	src/pathcategory.cpp \
	src/pushflow.cpp \
	src/recentrepositories.cpp \
	src/refreshscheduler.cpp \
	src/repository.cpp \
	src/repositoryfactory.cpp \
	src/repositorywatcher.cpp \
	src/rowdiffs.cpp \
	src/textdiff.cpp \
	src/unifieddiff.cpp \
	src/vcsprocess.cpp \
	src/writeflow.cpp
