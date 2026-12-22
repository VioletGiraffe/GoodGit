#include "consolelogpane.h"
#include "terminalpalette.h"

#include "assert/advanced_assert.h"
#include "ctuidialogs.h"

#define Uses_TDrawBuffer
#define Uses_TEvent
#define Uses_TKeys
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <algorithm>

namespace {

constexpr size_t maxLines = 500;
constexpr int horizontalStep = 8, wheelStep = 3;
constexpr int maxLeftColumn = 1000;

} // namespace

ConsoleLogPane::ConsoleLogPane(const TRect& bounds) :
	TView(bounds)
{
	options |= ofSelectable | ofFirstClick;
	eventMask |= evMouseWheel;
}

void ConsoleLogPane::draw()
{
	for (int y = 0; y < size.y; ++y)
	{
		TDrawBuffer buffer;
		buffer.moveChar(0, ' ', mapColor(spText), (ushort)size.x);
		if (const size_t index = (size_t)(_topLine + y); index < _lines.size())
		{
			const Line& line = _lines[index];
			const ScreenPaletteEntry color = line.kind == LineKind::Output ? spText : line.kind == LineKind::SuccessNote ? spLogSuccess : spLogFailure;
			// Turbo Vision draws a tab as a symbol in one cell
			const QByteArray text = QString{ line.text }.replace(u'\t', QStringLiteral("    ")).toUtf8();
			buffer.moveStr(1, stringView(text), mapColor(color), (ushort)std::max(size.x - 2, 0), (ushort)_leftColumn);
		}
		writeLine(0, (short)y, (short)size.x, 1, buffer);
	}
}

void ConsoleLogPane::handleEvent(TEvent& event)
{
	TView::handleEvent(event);

	if (event.what == evKeyDown)
	{
		const int pageStep = std::max(size.y - 1, 1);
		switch (event.keyDown.keyCode)
		{
		case kbUp:    scrollTo(_topLine - 1, _leftColumn); break;
		case kbDown:  scrollTo(_topLine + 1, _leftColumn); break;
		case kbPgUp:  scrollTo(_topLine - pageStep, _leftColumn); break;
		case kbPgDn:  scrollTo(_topLine + pageStep, _leftColumn); break;
		case kbHome:  scrollTo(0, 0); break;
		case kbEnd:   scrollTo(maxTopLine(), _leftColumn); break;
		case kbLeft:  scrollTo(_topLine, _leftColumn - horizontalStep); break;
		case kbRight: scrollTo(_topLine, _leftColumn + horizontalStep); break;
		default: return;
		}
		clearEvent(event);
	}
	else if (event.what == evMouseWheel && (event.mouse.wheel == mwUp || event.mouse.wheel == mwDown))
	{
		scrollTo(_topLine + (event.mouse.wheel == mwUp ? -wheelStep : wheelStep), _leftColumn);
		clearEvent(event);
	}
}

void ConsoleLogPane::changeBounds(const TRect& bounds)
{
	const bool wasAtEnd = _topLine >= maxTopLine();
	setBounds(bounds);
	scrollTo(wasAtEnd ? maxTopLine() : _topLine, _leftColumn);
}

void ConsoleLogPane::allLinesRemoved()
{
	_lines.clear();
	scrollTo(0, 0);
}

void ConsoleLogPane::lineAppended(const QString& text, LineKind kind)
{
	const bool wasAtEnd = _topLine >= maxTopLine();
	for (const QString& line : text.split(u'\n'))
		_lines.push_back({ line, kind });
	while (_lines.size() > maxLines)
	{
		_lines.pop_front();
		--_topLine;
	}
	scrollTo(wasAtEnd ? maxTopLine() : _topLine, _leftColumn);
}

void ConsoleLogPane::lastLineReplaced(const QString& text)
{
	assert_and_return_r(!_lines.empty(), );
	_lines.back().text = text;
	drawView();
}

int ConsoleLogPane::maxTopLine() const
{
	return std::max((int)_lines.size() - std::max(size.y, 1), 0);
}

void ConsoleLogPane::scrollTo(const int topLine, const int leftColumn)
{
	_topLine = std::clamp(topLine, 0, maxTopLine());
	_leftColumn = std::clamp(leftColumn, 0, maxLeftColumn);
	drawView();
}
