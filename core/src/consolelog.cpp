#include "consolelog.h"

void ConsoleLogLines::clearLog()
{
	allLinesRemoved();
	resetStreamState();
	_anyLine = false;
}

void ConsoleLogLines::beginEntry(const QString& label)
{
	resetStreamState();

	if (_anyLine)
		lineAppended({}, LineKind::Output);
	lineAppended(QStringLiteral("> ") + label, LineKind::Output);
	_anyLine = true;
}

void ConsoleLogLines::setEncoding(QStringConverter::Encoding encoding)
{
	_decoder = QStringDecoder{ encoding };
}

void ConsoleLogLines::appendOutput(const QByteArray& chunk)
{
	if (chunk.isEmpty())
		return;

	const QString text = _decoder(chunk); // the decoder returns a lazy proxy, not something iterable
	for (const QChar c : text)
	{
		if (c == QLatin1Char('\r'))
		{
			_pendingCr = true;
			continue;
		}

		if (c == QLatin1Char('\n'))
		{
			showPendingLine(); // even when empty: a blank line in the output is a blank line in the log
			_pendingLine.clear();
			_lineOpen = false;
		}
		else
		{
			if (_pendingCr)
				_pendingLine.clear(); // the line is being redrawn from its start
			_pendingLine += c;
		}
		_pendingCr = false;
	}

	if (!_pendingLine.isEmpty())
		showPendingLine(); // a chunk ending mid-line still shows what it has
}

void ConsoleLogLines::appendNote(const QString& text, NoteKind kind)
{
	resetStreamState(); // a note never rewrites the line the process left open

	lineAppended(text, kind == NoteKind::Success ? LineKind::SuccessNote : LineKind::FailureNote);
	_anyLine = true;
}

void ConsoleLogLines::resetStreamState()
{
	_decoder.resetState();
	_pendingLine.clear();
	_lineOpen = false;
	_pendingCr = false;
}

void ConsoleLogLines::showPendingLine()
{
	if (_lineOpen)
	{
		lastLineReplaced(_pendingLine);
		return;
	}

	lineAppended(_pendingLine, LineKind::Output);
	_lineOpen = true;
	_anyLine = true;
}
