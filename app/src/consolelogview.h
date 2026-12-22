#pragma once

#include "consolelog.h"

DISABLE_COMPILER_WARNINGS
#include <QPlainTextEdit>
#include <QTextFormat>
RESTORE_COMPILER_WARNINGS

// A ConsoleLog as a read-only text view.
// Cleared only through clearLog(): QPlainTextEdit::clear() would leave ConsoleLogLines replacing a line that is gone.
class ConsoleLogView final : public QPlainTextEdit, public ConsoleLogLines
{
public:
	explicit ConsoleLogView(QWidget* parent = nullptr);

private:
	void allLinesRemoved() override;
	void lineAppended(const QString& text, LineKind kind) override;
	void lastLineReplaced(const QString& text) override;

	// Every insertion states its own format: QPlainTextEdit's own appends inherit the format at the cursor
	void appendBlock(const QString& text, const QTextCharFormat& format);
	// Sampled before an edit, since an edit at the end moves the maximum
	[[nodiscard]] bool atBottom() const;
	void scrollToBottom();
};
