#pragma once

#include "consolelog.h"

DISABLE_COMPILER_WARNINGS
#include <QPlainTextEdit>
#include <QStringDecoder>
#include <QTextFormat>
RESTORE_COMPILER_WARNINGS

// A ConsoleLog as a read-only text view
class ConsoleLogView final : public QPlainTextEdit, public ConsoleLog
{
public:
	explicit ConsoleLogView(QWidget* parent = nullptr);

	// Rather than QPlainTextEdit::clear(), which leaves the stream state pointing at a line that is gone
	void clearLog() override;
	void beginEntry(const QString& label) override;
	void appendOutput(const QByteArray& chunk) override;
	void setEncoding(QStringConverter::Encoding encoding) override;
	void appendNote(const QString& text, NoteKind kind) override;

private:
	void resetStreamState();
	void showPendingLine();
	// Every insertion states its own format: QPlainTextEdit's own appends inherit the format at the cursor
	void appendBlock(const QString& text, const QTextCharFormat& format);
	// Sampled before an edit, since an edit at the end moves the maximum
	[[nodiscard]] bool atBottom() const;
	void scrollToBottom();

private:
	// Carries an incomplete multi-byte character over to the next chunk
	QStringDecoder _decoder{ QStringDecoder::Utf8 };
	QString _pendingLine;
	bool _lineOpen = false;      // the last block in the view is _pendingLine, rewritten in place
	bool _pendingCr = false;     // a CR only rewrites the line if not followed by LF
};
