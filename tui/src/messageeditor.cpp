#include "messageeditor.h"
#include "completionlist.h"

#include "ctuidialogs.h"
#include "ctuiterminal.h"

#define Uses_TEvent
#define Uses_TKeys
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <cstring>
#include <utility>

namespace {

constexpr uint bufferGranularity = 0x1000;

} // namespace

MessageEditor::MessageEditor(const TRect& bounds, CompletionList& completionList) :
	TEditor(bounds, nullptr, nullptr, nullptr, bufferGranularity),
	_completionList{ completionList }
{
	growMode = 0; // The screen lays its views out itself
	_completionList.onClicked = [this] { insertCurrentCompletion(); };
}

void MessageEditor::setCompletionSources(const QStringList& changedPaths, const QByteArray& diff)
{
	_completion.readSettings();
	if (_completion.setSources(changedPaths, diff))
		_completionList.close(); // It shows words of the previous pool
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
	_completionList.close();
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
	// Before the editor clears the event
	const bool isKey = event.what == evKeyDown;
	// Not `modified`: it is reset before every event is read, and the editor reads more events while it handles a paste
	const bool typing = isKey && (event.keyDown.textLength > 0 || event.keyDown.keyCode == kbBack);

	if (event.what == evMouseDown)
		_completionList.close();

	if (isKey)
	{
		if (isCtrlSpace(event))
		{
			offerCompletions(completionPrefix());
			clearEvent(event);
			return;
		}
		if (_completionList.isOpen() && handleCompletionListKey(event))
			return;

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

	if (typing || (isKey && _completionList.isOpen()))
	{
		const QString prefix = completionPrefix();
		if (_completion.offeredAfterKey(prefix, _completionList.isOpen()))
			offerCompletions(prefix);
		else
			_completionList.close();
	}
}

void MessageEditor::setState(ushort aState, Boolean enable)
{
	TEditor::setState(aState, enable);
	if ((aState & sfFocused) && !enable)
		_completionList.close();
}

bool MessageEditor::handleCompletionListKey(TEvent& event)
{
	switch (event.keyDown.keyCode)
	{
	case kbUp:
	case kbDown:
	case kbPgUp:
	case kbPgDn:
		_completionList.handleEvent(event);
		return true;
	case kbTab:
		insertCurrentCompletion();
		break;
	case kbEsc:
		_completionList.close();
		break;
	default:
		return false;
	}
	clearEvent(event);
	return true;
}

QString MessageEditor::completionPrefix()
{
	// The text before the cursor is in one piece: the buffer's gap is at the cursor
	const uint start = lineStart(curPtr);
	return MessageCompletion::prefixAtEndOf(QString::fromUtf8(buffer + start, (qsizetype)(curPtr - start)));
}

void MessageEditor::offerCompletions(const QString& prefix)
{
	QStringList completions = _completion.completionsOf(prefix);
	if (completions.isEmpty())
	{
		_completionList.close();
		return;
	}

	TPoint prefixStart = origin + cursor;
	prefixStart.x -= cellWidth(prefix);
	_completionList.open(std::move(completions), prefixStart);
}

void MessageEditor::insertCurrentCompletion()
{
	const QByteArray completion = _completionList.current().toUtf8();
	const uint prefixLength = (uint)completionPrefix().toUtf8().size();
	lock();
	setSelect(curPtr - prefixLength, curPtr, False);
	insertText(completion.constData(), (uint)completion.size(), False);
	trackCursor(False);
	unlock();
	_completionList.close();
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
