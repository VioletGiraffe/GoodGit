#pragma once

#include "messagecompletion.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QPlainTextEdit>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

class QCompleter;
class QStringListModel;

// Commit message editor: monospace, a subject-length guide line, and word completion over a pool the window
// supplies. Auto-popup while typing, Ctrl+Space forces the popup, Tab accepts; Enter always stays a newline.
class MessageEdit final : public QPlainTextEdit
{
public:
	explicit MessageEdit(QWidget* parent = nullptr);

	// See MessageCompletion::setSources()
	void setCompletionSources(const QStringList& changedPaths, QByteArray diff);

	// Wide enough for the subject guide column, which the base's font-independent placeholder hint ignores
	[[nodiscard]] QSize sizeHint() const override;

protected:
	void paintEvent(QPaintEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	void readSettings();

	// The completion token before the cursor
	[[nodiscard]] QString completionPrefix() const;
	void showCompletions(const QString& prefix);
	void acceptCurrentCompletion();
	void insertCompletion(const QString& completion);

	QCompleter* _completer = nullptr;
	QStringListModel* _completerModel = nullptr; // Holds the completions of the prefix last completed, in the order to show
	MessageCompletion _completion;
	int _guideColumn = 0; // Cached: a registry read, and paintEvent runs per keystroke
};
