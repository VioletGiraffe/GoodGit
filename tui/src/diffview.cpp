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
#include <vector>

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

// As many as `diff.lines`, which has an entry for an empty last line too
[[nodiscard]] QStringList linesOf(const ParsedDiff& diff)
{
	return diff.text.split(u'\n');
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
	showDiffRenderings(item, { .processed = parseUnifiedDiff(diff), .raw = parseRawUnifiedDiff(diff) });
}

void DiffView::showSection(const ItemInfo& item, const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText)
{
	if (const std::optional<QString> message = messageInPlaceOfSection(set, file, maxBytes, noContentText))
		showMessage(item, *message);
	else
		showDiffRenderings(item, { .processed = parseUnifiedDiff(set, file), .raw = parseRawUnifiedDiff(set.fileDiff(file)) });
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

void DiffView::toggleRawDiff()
{
	if (!_diff)
		return;

	const ParsedDiff& shownBefore = shownDiff();
	_rawDiffChosen = !_rawDiffChosen;
	const int newTopLine = correspondingLine(shownBefore, _topLine, shownDiff());
	const int leftColumn = _leftColumn;
	setContent(_item, Content::Diff, linesOf(shownDiff()));
	scrollTo(newTopLine, leftColumn);
}

void DiffView::showDiffRenderings(const ItemInfo& item, Renderings diff)
{
	_diff = std::move(diff);
	setContent(item, Content::Diff, linesOf(shownDiff()));
}

void DiffView::setContent(const ItemInfo& item, Content content, QStringList lines)
{
	_item = item;
	_content = content;
	_lines = std::move(lines);
	if (content != Content::Diff)
		_diff.reset();
	if (content != Content::Message)
		_message.clear();
	updateNumberWidths();
	// The GUI's setting, read for each text: its settings dialog can change it while this runs
	_tabWidth = std::clamp(QSettings{}.value(Settings::DiffTabWidthKey, Settings::DiffTabWidthDefault).toInt(), 1, 16);

	scrollTo(0, 0);
	if (onContentChanged)
		onContentChanged();
}

void DiffView::updateNumberWidths()
{
	int lastOldLine = 0, lastNewLine = 0;
	if (_diff)
	{
		for (const DiffLine& line : shownDiff().lines)
		{
			lastOldLine = std::max(lastOldLine, line.oldLine);
			lastNewLine = std::max(lastNewLine, line.newLine);
		}
	}
	else if (_content == Content::FileText)
		lastNewLine = (int)_lines.size();

	const auto widthOf = [](int lastLine) { return lastLine == 0 ? 0 : (int)QString::number(lastLine).size(); };
	_oldNumberWidth = widthOf(lastOldLine);
	_newNumberWidth = widthOf(lastNewLine);
}

int DiffView::gutterWidth() const
{
	return (_oldNumberWidth > 0 ? _oldNumberWidth + 1 : 0) + (_newNumberWidth > 0 ? _newNumberWidth + 1 : 0);
}

QString DiffView::gutterText(const int line) const
{
	int oldLine = 0, newLine = 0;
	if (_diff)
	{
		oldLine = shownDiff().lines[(size_t)line].oldLine;
		newLine = shownDiff().lines[(size_t)line].newLine;
	}
	else if (_content == Content::FileText)
		newLine = line + 1;

	QString text;
	const auto appendColumn = [&text](int number, int width) {
		if (width > 0)
			text += (number > 0 ? QString::number(number) : QString{}).rightJustified(width) + u' ';
	};
	appendColumn(oldLine, _oldNumberWidth);
	appendColumn(newLine, _newNumberWidth);
	return text;
}

void DiffView::draw()
{
	const int gutter = std::min(gutterWidth(), size.x);
	for (int y = 0; y < size.y; ++y)
	{
		TDrawBuffer buffer;
		buffer.moveChar(0, ' ', mapColor(spText), (ushort)size.x);
		buffer.moveChar(0, ' ', mapColor(spDiffLineNumber), (ushort)gutter);
		if (const int line = _topLine + y; line < _lines.size())
			drawLine(buffer, line);
		writeLine(0, (short)y, (short)size.x, 1, buffer);
	}
}

void DiffView::drawLine(TDrawBuffer& buffer, const int line)
{
	const int textX = std::min(gutterWidth(), size.x);
	const int textWidth = size.x - textX;
	drawText(buffer, 0, gutterText(line), mapColor(spDiffLineNumber), textX);

	const QStringView text = _lines[line];
	const ScreenPaletteEntry lineColor = _diff ? diffLineColor(shownDiff().lines[(size_t)line]) : spText;
	buffer.moveChar((ushort)textX, ' ', mapColor(lineColor), (ushort)textWidth); // A line's background reaches the pane's right edge
	// A message keeps one cell clear of the pane's edge
	int cell = _content == Content::Message ? 1 : 0;
	int column = 0;

	const auto drawSegment = [&](QStringView segment, ScreenPaletteEntry color) {
		const QByteArray utf8 = shownText(segment, column, _tabWidth).toUtf8();
		const TStringView shown = stringView(utf8);
		const int width = strwidth(shown);
		if (cell + width > _leftColumn && cell < _leftColumn + textWidth)
		{
			const int indent = std::max(cell - _leftColumn, 0);
			buffer.moveStr((ushort)(textX + indent), shown, mapColor(color), (ushort)(textWidth - indent), (ushort)std::max(_leftColumn - cell, 0));
		}
		cell += width;
	};

	qsizetype position = 0;
	if (_diff)
	{
		for (const DiffSpan& span : std::ranges::equal_range(shownDiff().spans, line, {}, &DiffSpan::line))
		{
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
			else if (event.keyDown.charScan.charCode == 'r')
				toggleRawDiff();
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
	if (!_diff)
		return;

	const std::vector<DiffLine>& lines = shownDiff().lines;
	const int step = forwards ? 1 : -1;
	for (int line = _topLine + step; line >= 0 && (size_t)line < lines.size(); line += step)
	{
		if (lines[(size_t)line].kind == DiffLineKind::HunkHeader)
		{
			scrollTo(line, _leftColumn);
			return;
		}
	}
}
