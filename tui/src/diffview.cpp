#include "diffview.h"
#include "screenviews.h"
#include "settings.h"
#include "terminalpalette.h"

#include "ctuidialogs.h"

#define Uses_TDrawBuffer
#define Uses_TEvent
#define Uses_TKeys
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QSettings>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <utility>

namespace {

constexpr int horizontalStep = 8, wheelStep = 3;
constexpr int maxLeftColumn = 4000;

// The text as cells show it: tabs expanded from `column`, which is advanced; carriage returns dropped; other control characters replaced
[[nodiscard]] QString shownText(QStringView text, int& column, int tabWidth)
{
	QString shown;
	shown.reserve(text.size());
	for (const QChar c : text)
	{
		if (c == u'\t')
		{
			const int spaces = tabWidth - column % tabWidth;
			shown += QString{ spaces, u' ' };
			column += spaces;
		}
		else if (c != u'\r')
		{
			shown += c.unicode() < 0x20 ? QChar{ u'?' } : c;
			++column;
		}
	}
	return shown;
}

[[nodiscard]] ScreenPaletteEntry diffLineColor(const DiffLine& line)
{
	switch (line.kind)
	{
	case DiffLineKind::Context:
	case DiffLineKind::Edited:     return spDiffContext;
	case DiffLineKind::Added:      return line.moved ? spDiffMovedHere : spDiffAdded;
	case DiffLineKind::Removed:    return line.moved ? spDiffMovedAway : spDiffRemoved;
	case DiffLineKind::HunkHeader: return spDiffHunkHeader;
	case DiffLineKind::FileHeader:
	case DiffLineKind::NoNewline:  return spDiffFileHeader;
	}
	return spText;
}

[[nodiscard]] QStringList linesOf(const QString& text)
{
	QStringList lines = text.split(u'\n');
	if (lines.size() > 1 && lines.back().isEmpty())
		lines.pop_back(); // The text ended with its last line's terminator
	return lines;
}

} // namespace

DiffView::DiffView(const TRect& bounds, TScrollBar* verticalScrollBar) :
	TView(bounds),
	_verticalScrollBar{ verticalScrollBar }
{
	options |= ofSelectable | ofFirstClick;
	eventMask |= evBroadcast | evMouseWheel;
}

void DiffView::showDiff(const ItemInfo& item, QStringView diff)
{
	showParsedDiff(item, parseUnifiedDiff(diff));
}

void DiffView::showSection(const ItemInfo& item, const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText)
{
	if (const std::optional<QString> message = messageInPlaceOfSection(set, file, maxBytes, noContentText))
		showMessage(item, *message);
	else
		showParsedDiff(item, parseUnifiedDiff(set, file));
}

void DiffView::showFileText(const ItemInfo& item, const QString& text)
{
	setContent(item, Content::FileText, linesOf(text));
}

void DiffView::showMessage(const ItemInfo& item, const QString& text)
{
	_message = text;
	setContent(item, Content::Message, wrappedText(text, size.x - 2));
}

std::optional<int> DiffView::topLine() const
{
	if (_content == Content::Message)
		return std::nullopt;
	return _topLine;
}

void DiffView::scrollLineToTop(int line)
{
	if (line < _lines.size())
		scrollTo(line, _leftColumn);
}

void DiffView::showParsedDiff(const ItemInfo& item, ParsedDiff parsed)
{
	_diffLines = std::move(parsed.lines);
	_spans = std::move(parsed.spans);
	// Not linesOf(): the parser gives one DiffLine per line of its text, an empty last one included
	QStringList lines = parsed.text.split(u'\n');

	_firstSpanOfLine.assign((size_t)lines.size() + 1, _spans.size());
	size_t span = 0;
	for (size_t line = 0; line < (size_t)lines.size(); ++line)
	{
		while (span < _spans.size() && (size_t)_spans[span].line < line)
			++span;
		_firstSpanOfLine[line] = span;
	}

	setContent(item, Content::Diff, std::move(lines));
}

void DiffView::setContent(const ItemInfo& item, Content content, QStringList lines)
{
	_item = item;
	_content = content;
	_lines = std::move(lines);
	if (content != Content::Diff)
	{
		_diffLines.clear();
		_spans.clear();
		_firstSpanOfLine.clear();
	}
	if (content != Content::Message)
		_message.clear();
	// The GUI's setting, read for each text: its settings dialog can change it while this runs
	_tabWidth = std::clamp(QSettings{}.value(Settings::DiffTabWidthKey, Settings::DiffTabWidthDefault).toInt(), 1, 16);

	scrollTo(0, 0);
	if (onItemChanged)
		onItemChanged();
}

void DiffView::draw()
{
	const TColorAttr background = mapColor(spText);
	for (int y = 0; y < size.y; ++y)
	{
		TDrawBuffer buffer;
		buffer.moveChar(0, ' ', background, (ushort)size.x);
		if (const int line = _topLine + y; line < _lines.size())
			drawLine(buffer, line);
		writeLine(0, (short)y, (short)size.x, 1, buffer);
	}
}

void DiffView::drawLine(TDrawBuffer& buffer, const int line)
{
	const QStringView text = _lines[line];
	const bool isDiffLine = _content == Content::Diff && (size_t)line < _diffLines.size();
	const ScreenPaletteEntry lineColor = isDiffLine ? diffLineColor(_diffLines[(size_t)line]) : spText;
	buffer.moveChar(0, ' ', mapColor(lineColor), (ushort)size.x); // A line's background spans the pane
	// A message keeps one cell clear of the pane's edge
	int cell = _content == Content::Message ? 1 : 0;
	int column = 0;

	const auto drawSegment = [&](QStringView segment, ScreenPaletteEntry color) {
		const QByteArray utf8 = shownText(segment, column, _tabWidth).toUtf8();
		const TStringView shown = stringView(utf8);
		const int width = strwidth(shown);
		if (cell + width > _leftColumn && cell < _leftColumn + size.x)
		{
			const int indent = std::max(cell - _leftColumn, 0);
			buffer.moveStr((ushort)indent, shown, mapColor(color), (ushort)(size.x - indent), (ushort)std::max(_leftColumn - cell, 0));
		}
		cell += width;
	};

	qsizetype position = 0;
	if (isDiffLine)
	{
		for (size_t i = _firstSpanOfLine[(size_t)line]; i < _firstSpanOfLine[(size_t)line + 1]; ++i)
		{
			const DiffSpan& span = _spans[i];
			const qsizetype start = std::clamp<qsizetype>(span.start, position, text.size());
			const qsizetype end = std::clamp<qsizetype>(span.start + span.length, start, text.size());
			drawSegment(text.sliced(position, start - position), lineColor);
			drawSegment(text.sliced(start, end - start), span.removed ? spDiffTextRemoved : spDiffTextAdded);
			position = end;
		}
	}
	drawSegment(text.sliced(position), lineColor);
}

void DiffView::handleEvent(TEvent& event)
{
	TView::handleEvent(event);

	switch (event.what)
	{
	case evKeyDown:
	{
		const int pageStep = std::max(size.y - 1, 1);
		switch (event.keyDown.keyCode)
		{
		case kbUp:    scrollTo(_topLine - 1, _leftColumn); break;
		case kbDown:  scrollTo(_topLine + 1, _leftColumn); break;
		case kbPgUp:  scrollTo(_topLine - pageStep, _leftColumn); break;
		case kbPgDn:  scrollTo(_topLine + pageStep, _leftColumn); break;
		case kbHome:  scrollTo(0, 0); break;
		case kbEnd:   scrollTo((int)_lines.size(), _leftColumn); break;
		case kbLeft:  scrollTo(_topLine, _leftColumn - horizontalStep); break;
		case kbRight: scrollTo(_topLine, _leftColumn + horizontalStep); break;
		default:
			if (event.keyDown.charScan.charCode == 'n')
				goToHunk(true);
			else if (event.keyDown.charScan.charCode == 'p')
				goToHunk(false);
			else
				return;
			break;
		}
		clearEvent(event);
		break;
	}
	case evMouseWheel:
		if (event.mouse.wheel == mwUp || event.mouse.wheel == mwDown)
		{
			scrollTo(_topLine + (event.mouse.wheel == mwUp ? -wheelStep : wheelStep), _leftColumn);
			clearEvent(event);
		}
		break;
	case evBroadcast:
		if (event.message.command == cmScrollBarChanged && event.message.infoPtr == _verticalScrollBar && _verticalScrollBar->value != _topLine)
		{
			_topLine = _verticalScrollBar->value;
			drawView();
		}
		break;
	default:
		break;
	}
}

void DiffView::changeBounds(const TRect& bounds)
{
	setBounds(bounds);
	if (_content == Content::Message)
		_lines = wrappedText(_message, size.x - 2);
	scrollTo(_topLine, _leftColumn);
}

void DiffView::scrollTo(const int topLine, const int leftColumn)
{
	const int visibleLines = std::max(size.y, 1);
	const int maxTopLine = std::max((int)_lines.size() - visibleLines, 0);
	_topLine = std::clamp(topLine, 0, maxTopLine);
	_leftColumn = _content == Content::Message ? 0 : std::clamp(leftColumn, 0, maxLeftColumn);
	if (_verticalScrollBar)
		_verticalScrollBar->setParams(_topLine, 0, maxTopLine, visibleLines - 1, 1);
	drawView();
}

void DiffView::goToHunk(const bool forwards)
{
	const int step = forwards ? 1 : -1;
	for (int line = _topLine + step; line >= 0 && (size_t)line < _diffLines.size(); line += step)
	{
		if (_diffLines[(size_t)line].kind == DiffLineKind::HunkHeader)
		{
			scrollTo(line, _leftColumn);
			return;
		}
	}
}
