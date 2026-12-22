#include "consolelogview.h"
#include "theme.h"

#include "appdialogs/csettingsnotifier.h"

DISABLE_COMPILER_WARNINGS
#include <QScrollBar>
#include <QTextCursor>
RESTORE_COMPILER_WARNINGS

ConsoleLogView::ConsoleLogView(QWidget* parent) :
	QPlainTextEdit(parent)
{
	setReadOnly(true);
	// A read-only view has nothing to do with a drop, and one it registers for never reaches the containing window
	setAcceptDrops(false);
	setFont(monospaceFont());
	connect(&CSettingsNotifier::instance(), &CSettingsNotifier::settingsChanged, this, [this] { setFont(monospaceFont()); });
	setMaximumBlockCount(500); // bounds a chatty remote's hook output
}

void ConsoleLogView::allLinesRemoved()
{
	clear();
}

void ConsoleLogView::lineAppended(const QString& text, LineKind kind)
{
	QTextCharFormat format;
	if (kind != LineKind::Output)
	{
		format.setForeground(kind == LineKind::SuccessNote ? activeTheme().stAdded : activeTheme().stDeleted);
		format.setFontWeight(QFont::Bold);
	}
	appendBlock(text, format);
}

void ConsoleLogView::lastLineReplaced(const QString& text)
{
	const bool wasAtBottom = atBottom();

	QTextCursor cursor{ document() };
	cursor.movePosition(QTextCursor::End);
	cursor.movePosition(QTextCursor::StartOfBlock, QTextCursor::KeepAnchor);
	cursor.insertText(text, {}); // replaces the selected block text, keeps the block

	if (wasAtBottom)
		scrollToBottom();
}

void ConsoleLogView::appendBlock(const QString& text, const QTextCharFormat& format)
{
	const bool wasAtBottom = atBottom();

	QTextCursor cursor{ document() };
	cursor.movePosition(QTextCursor::End);
	if (!document()->isEmpty()) // a fresh document already has one block, which becomes the first line
		cursor.insertBlock();
	cursor.insertText(text, format); // newlines within open further blocks, as a multi-line note needs

	if (wasAtBottom)
		scrollToBottom();
}

bool ConsoleLogView::atBottom() const
{
	return verticalScrollBar()->value() >= verticalScrollBar()->maximum();
}

void ConsoleLogView::scrollToBottom()
{
	verticalScrollBar()->setValue(verticalScrollBar()->maximum());
}
