#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QMainWindow>
RESTORE_COMPILER_WARNINGS

class QCloseEvent;
class TextFileEditor;

// A file of the working tree, editable: code-editor's TextFileEditor in a window of its own.
// No parent window: closing the window that opened it must not take unsaved changes with it.
class EditorWindow final : public QMainWindow
{
public:
	// Raises the window already editing `path`, else opens one.
	// Reports a file that cannot be opened in a dialog parented to `opener`.
	static void openFile(const QString& path, QWidget* opener);

protected:
	void closeEvent(QCloseEvent* event) override;

private:
	EditorWindow();

	TextFileEditor* _editor = nullptr;
};
