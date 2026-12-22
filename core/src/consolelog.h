#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QString>
#include <QStringConverter>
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
