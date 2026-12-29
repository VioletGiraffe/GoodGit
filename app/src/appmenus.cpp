#include "appmenus.h"
#ifdef Q_OS_UNIX
#include "commandlinetool.h"
#endif
#include "settingspages.h"
#include "updatecheck.h"
#include "version.h"

#include "appdialogs/caboutdialog.h"
#include "appdialogs/csettingsdialog.h"
#include "appdialogs/reportbugdialog.h"
#include "appimage/appimagedesktopentry.h"
#include "logger/scopedapplicationlog.h"
#include "qtcore_helpers/displayformatting.hpp"
#ifdef _DEBUG
#include "ui/widget-gallery/cwidgetgallery.h"
#endif

DISABLE_COMPILER_WARNINGS
#include <QApplication>
#include <QMenu>
#include <QMenuBar>
#include <QString>
#include <QUrl>
RESTORE_COMPILER_WARNINGS

namespace {

void showPreferencesDialog(QWidget* dialogParent)
{
	CSettingsDialog dialog{ dialogParent };
	dialog.addSettingsPage(new MainSettingsPage{ &dialog }, QObject::tr("Main"))
		.addSettingsPage(new ThemeFontSettingsPage{ &dialog }, QObject::tr("Theme & Font")); // a QListWidgetItem shows text verbatim, no mnemonic escaping
	dialog.exec();
}

} // namespace

QAction* addFileMenu(QMenuBar& menuBar, QWidget* dialogParent)
{
	QMenu* menu = menuBar.addMenu(QObject::tr("&File"));
	QAction* openRepositoryAction = menu->addAction(QObject::tr("&Open Repository..."), dialogParent,
		[dialogParent] { browseForRepository(dialogParent); });
	openRepositoryAction->setShortcut(QKeySequence::Open);
	menu->addSeparator();
#ifdef Q_OS_UNIX
	menu->addAction(QObject::tr("Install 'gg' Command Line Tool..."), dialogParent,
		[dialogParent] { installCommandLineToolAndReport(dialogParent); });
	menu->addSeparator();
#endif
	menu->addAction(textForPlatform(QObject::tr("E&xit"), QObject::tr("&Quit"), QObject::tr("&Quit")),
		[] { QApplication::closeAllWindows(); }) // not quit(): a window with a write in flight refuses to close
		->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
	return openRepositoryAction;
}

void addEditMenu(QMenuBar& menuBar, QWidget* dialogParent)
{
	QMenu* menu = menuBar.addMenu(QObject::tr("&Edit"));
	menu->addAction(QObject::tr("&Preferences..."), dialogParent, [dialogParent] { showPreferencesDialog(dialogParent); })
		->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_P));
}

QMenu* addRepositoryMenu(QMenuBar& menuBar, QWidget* dialogParent, QAction* openAction, ScanReport scanReport)
{
	QMenu* menu = menuBar.addMenu(QObject::tr("&Repository"));
	menu->addAction(openAction); // the same action as in File, where Ctrl+O is looked for
	menu->addAction(QObject::tr("&Scan Folder for Repositories..."), dialogParent,
		[dialogParent, scanReport] { scanFolderForRepositories(dialogParent, scanReport); });
	menu->addAction(QObject::tr("C&lear Recent Repositories..."), dialogParent, [dialogParent] { clearRecentRepositories(dialogParent); });
	return menu;
}

void showAboutDialog(QWidget* dialogParent)
{
	const CAboutDialog::Acknowledgement acknowledgements[] = {
		{ QObject::tr("Terminal UI framework"),  "Turbo Vision by magiblot",   "https://github.com/magiblot/tvision",                   "MIT, Borland's release terms" },
		{ QObject::tr("Syntax highlighter"),     "syntax-highlighting by KDE", "https://invent.kde.org/frameworks/syntax-highlighting", "MIT, syntax definitions under their own licenses" },
		{ QObject::tr("Unit testing framework"), "Catch2 v2 by catchorg",      "https://github.com/catchorg/Catch2/tree/v2.x",          "BSL 1.0" },
	};

	CAboutDialog aboutDialog{ QStringLiteral(GG_VERSION), dialogParent };
	aboutDialog.addAcknowledgements(acknowledgements);
	aboutDialog.exec();
}

void addHelpMenu(QMenuBar& menuBar, QWidget* dialogParent)
{
	QMenu* menu = menuBar.addMenu(QObject::tr("&Help"));
	menu->addAction(QObject::tr("Check for &Updates..."), dialogParent, [dialogParent] { checkForUpdatesInteractively(dialogParent); });
	menu->addAction(QObject::tr("Report a &Bug..."), dialogParent, [dialogParent] {
		ReportBugDialog::show(dialogParent, applicationLog(), QUrl{ QStringLiteral("https://github.com/" GG_GITHUB_REPOSITORY "/issues") });
	});
	AppImageDesktopEntry::addToggleAction(*menu, dialogParent); // only when run from an AppImage
#ifdef _DEBUG
	menu->addSeparator();
	// Not tr(): debug-only functionality is never translated
	menu->addAction(QStringLiteral("Widget &Gallery"), &CWidgetGalleryWindow::showNew);
#endif
	menu->addSeparator();
	// Always the last item in Help
	menu->addAction(QObject::tr("&About"), dialogParent, [dialogParent] { showAboutDialog(dialogParent); });
}
