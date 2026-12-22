#include "messageeditor.h"

#define Uses_TEvent
#define Uses_TKeys
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QByteArray>
RESTORE_COMPILER_WARNINGS

#include <cstring>

namespace {

constexpr uint bufferGranularity = 0x1000;

} // namespace

MessageEditor::MessageEditor(const TRect& bounds) :
	TEditor(bounds, nullptr, nullptr, nullptr, bufferGranularity)
{
	growMode = 0; // The screen lays its views out itself
}

QString MessageEditor::message() const
{
	// The text is in two parts, around the gap at the cursor
	QByteArray utf8{ buffer, (qsizetype)curPtr };
	utf8.append(buffer + curPtr + gapLen, (qsizetype)(bufLen - curPtr));
	// The editor ends a line typed into an empty buffer the platform's way: CRLF on Windows
	return QString::fromUtf8(utf8).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
}

void MessageEditor::setMessage(const QString& text)
{
	const QByteArray utf8 = text.toUtf8();
	const uint length = (uint)utf8.size();
	if (!setBufSize(length))
		return;

	// As TMemo::setData(): the text goes after the gap, and setBufLen() puts the cursor before it
	std::memcpy(&buffer[bufSize - length], utf8.constData(), length);
	setBufLen(length);
	setCurPtr(bufLen, 0);
	trackCursor(False);
	_messageSetSinceTaken = true;
}

bool MessageEditor::takeTextChanged()
{
	const bool changed = modified || _messageSetSinceTaken;
	modified = False;
	_messageSetSinceTaken = false;
	return changed;
}

void MessageEditor::getEvent(TEvent& event)
{
	TEditor::getEvent(event);
	if (event.what == evMouseWheel)
		event.what = evNothing;
}

void MessageEditor::handleEvent(TEvent& event)
{
	if (event.what == evKeyDown)
	{
		switch (event.keyDown.keyCode)
		{
		// Left to the screen and the application, which bind them: the editor would insert a tab, and carry out its own
		// WordStar commands for the Ctrl keys whenever the command they are bound to is disabled
		case kbTab:
		case kbShiftTab:
		case kbCtrlC:
		case kbCtrlP:
		case kbCtrlR:
		case kbCtrlS:
			return;
		default:
			break;
		}
	}

	TEditor::handleEvent(event);
}

Boolean MessageEditor::setBufSize(uint newSize)
{
	if (newSize <= bufSize)
		return True;

	// As TFileEditor::setBufSize(): the text before the gap stays at the start, the text after it and the bytes kept for undo move to the end
	newSize = (newSize + bufferGranularity - 1) & ~(bufferGranularity - 1);
	char* const oldBuffer = buffer;
	buffer = new char[newSize];
	const uint tailLength = bufLen - curPtr + delCount;
	std::memcpy(buffer, oldBuffer, bufSize);
	std::memcpy(&buffer[newSize - tailLength], &oldBuffer[bufSize - tailLength], tailLength);
	delete[] oldBuffer;
	bufSize = newSize;
	gapLen = bufSize - bufLen;
	return True;
}
