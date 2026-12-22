#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QString>
#include <QStringConverter>
#include <QStringDecoder>
RESTORE_COMPILER_WARNINGS

#include <cstdint>

// A log of raw process output in labelled entries, shown by each front end the way a terminal would show it:
// a carriage return rewrites the current line, which is how progress meters redraw themselves.
// Chunks may split anywhere, mid-line or between a CR and its LF.
class ConsoleLog
{
public:
	virtual ~ConsoleLog() = default;

	enum class NoteKind : uint8_t { Success, Failure };

	virtual void clearLog() = 0;
	// Opens a labelled entry, separated from the previous one by a blank line
	virtual void beginEntry(const QString& label) = 0;
	virtual void appendOutput(const QByteArray& chunk) = 0;
	// The chunks' encoding, which the tool producing them decides. Call before the first chunk of an entry.
	virtual void setEncoding(QStringConverter::Encoding encoding) = 0;
	// A closing line the process did not produce: its verdict, or a launch failure
	virtual void appendNote(const QString& text, NoteKind kind) = 0;
};

// A ConsoleLog as the lines a terminal would show: decodes the chunks and applies their carriage returns and line feeds.
// A view derives from it and shows the lines it is handed.
class ConsoleLogLines : public ConsoleLog
{
public:
	void clearLog() final;
	void beginEntry(const QString& label) final;
	void appendOutput(const QByteArray& chunk) final;
	void setEncoding(QStringConverter::Encoding encoding) final;
	void appendNote(const QString& text, NoteKind kind) final;

protected:
	enum class LineKind : uint8_t { Output, SuccessNote, FailureNote };

	virtual void allLinesRemoved() = 0;
	// `text` holds line feeds where a note has several lines
	virtual void lineAppended(const QString& text, LineKind kind) = 0;
	// The line appended last, an Output line, now reads `text`: the process rewrote it, or added to it
	virtual void lastLineReplaced(const QString& text) = 0;

private:
	void resetStreamState();
	void showPendingLine();

private:
	// Carries an incomplete multi-byte character over to the next chunk
	QStringDecoder _decoder{ QStringDecoder::Utf8 };
	QString _pendingLine;
	bool _lineOpen = false;  // the line appended last is _pendingLine, replaced as it changes
	bool _pendingCr = false; // a CR only rewrites the line if not followed by LF
	bool _anyLine = false;   // since the log was cleared
};
