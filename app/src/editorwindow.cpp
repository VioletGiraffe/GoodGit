#include "editorwindow.h"
#include "settings.h"
#include "theme.h"

#include "appdialogs/csettingsnotifier.h"
#include "textfileeditor.h"
#include "widgets/cpersistenceenabler.h"
#include "widgets/widgetutils.h"

DISABLE_COMPILER_WARNINGS
#include <QCloseEvent>
#include <QDir>
#include <QFileInfo>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
RESTORE_COMPILER_WARNINGS

// QFileInfo compares existing files as the file system does; its result for a path that does not exist is undefined
static bool sameFile(const QFileInfo& a, const QFileInfo& b)
{
	if (a.exists() && b.exists())
		return a == b;
	return QDir::cleanPath(a.absoluteFilePath()) == QDir::cleanPath(b.absoluteFilePath());
}

void EditorWindow::openFile(const QString& path, QWidget* opener)
{
	// The open windows are the registry
	const QFileInfo file{ path };
	for (EditorWindow* window : WidgetUtils::findTopLevelWindows<EditorWindow>())
	{
		if (sameFile(QFileInfo{ window->_editor->filePath() }, file))
		{
			WidgetUtils::bringWindowToFront(window);
			return;
		}
	}

	auto* window = new EditorWindow;
	if (!window->_editor->open(path, opener))
	{
		delete window;
		return;
	}

	// [*]: where Qt shows the unsaved changes mark
	window->setWindowTitle(file.fileName() + QStringLiteral("[*] - ") + QDir::toNativeSeparators(file.absolutePath()));
	window->show();
}

EditorWindow::EditorWindow()
{
	setAttribute(Qt::WA_DeleteOnClose);

	_editor = new TextFileEditor{ QString::fromLatin1(Settings::EditorWindowFindGroupKey) };
	setCentralWidget(_editor);
	connect(_editor, &TextFileEditor::modificationChanged, this, &QWidget::setWindowModified);

	QMenu* const fileMenu = menuBar()->addMenu(tr("&File"));
	fileMenu->addActions(_editor->fileActions());
	fileMenu->addSeparator();
	fileMenu->addAction(tr("&Close"), QKeySequence::Close, this, &QWidget::close);
	menuBar()->addMenu(tr("&Edit"))->addActions(_editor->editActions());
	menuBar()->addMenu(tr("&View"))->addAction(_editor->lineWrapAction());

	const auto applyFontSettings = [this] {
		_editor->setEditorFont(monospaceFont());
		_editor->setTabWidth(QSettings{}.value(Settings::DiffTabWidthKey, Settings::DiffTabWidthDefault).toInt());
	};
	applyFontSettings();
	connect(&CSettingsNotifier::instance(), &CSettingsNotifier::settingsChanged, this, applyFontSettings);

	// One geometry for every editor window
	enablePersistence(this, QStringLiteral("EditorWindow"), CPersistenceEnabler::Delayed{ true }, CPersistenceEnabler::SetDefaultSize{ true },
		CPersistenceEnabler::PersistViewHeaders{ true }, CPersistenceEnabler::Cascade{ true });
}

void EditorWindow::closeEvent(QCloseEvent* event)
{
	if (!_editor->resolveUnsavedChanges())
	{
		event->ignore();
		return;
	}

	QMainWindow::closeEvent(event);
}
