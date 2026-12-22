#include "screenviews.h"

#include "ctuidialogs.h"

#define Uses_TEvent
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <utility>

namespace {

constexpr int minNameDetailWidth = 16; // What a pane title keeps for the text after the name, when that text is at least as wide

} // namespace

int drawText(TDrawBuffer& line, const int x, const QString& text, const TColorAttr color, const int width)
{
	if (width <= 0 || text.isEmpty())
		return 0;
	return line.moveStr((ushort)x, stringView(text.toUtf8()), color, (ushort)width);
}

QStringList wrappedText(const QString& text, const int width)
{
	QStringList lines;
	const int lineWidth = std::max(width, 1);
	for (const QString& paragraph : text.split(u'\n'))
	{
		QString line;
		for (const QString& word : paragraph.split(u' ', Qt::SkipEmptyParts))
		{
			if (!line.isEmpty() && cellWidth(line) + 1 + cellWidth(word) > lineWidth)
			{
				lines.push_back(line);
				line.clear();
			}
			if (!line.isEmpty())
				line += u' ';
			line += word;
			// A word wider than the line is cut into several lines
			while (cellWidth(line) > lineWidth)
			{
				qsizetype fitting = std::min<qsizetype>(line.size(), lineWidth);
				while (fitting > 1 && cellWidth(line.left(fitting)) > lineWidth)
					--fitting;
				lines.push_back(line.left(fitting));
				line.remove(0, fitting);
			}
		}
		lines.push_back(line);
	}
	return lines;
}

void HeaderRow::setHeader(const CommitHeader& header)
{
	_header = header;
	drawView();
}

void HeaderRow::draw()
{
	TDrawBuffer line;
	line.moveChar(0, ' ', mapColor(spHeaderDetail), (ushort)size.x);
	int x = 1;
	const auto put = [&](const QString& text, ScreenPaletteEntry color) {
		if (text.isEmpty())
			return;
		x += drawText(line, x, text, mapColor(color), size.x - 1 - x) + 2;
	};
	put(_header.repositoryName, spHeaderRepository);
	put(_header.branch, spHeaderBranch);
	put(_header.upstream, spHeaderDetail);
	writeLine(0, 0, (short)size.x, 1, line);
}

int TextStrip::rowsFor(const int width) const
{
	return _text.isEmpty() ? 0 : (int)wrappedText(_text, width - 2).size();
}

void TextStrip::draw()
{
	const TColorAttr color = mapColor(_color);
	const QStringList lines = wrappedText(_text, size.x - 2);
	for (int row = 0; row < size.y; ++row)
	{
		TDrawBuffer line;
		line.moveChar(0, ' ', color, (ushort)size.x);
		if (row < lines.size())
			drawText(line, 1, lines[row], color, size.x - 2);
		writeLine(0, (short)row, (short)size.x, 1, line);
	}
}

PaneTitle::PaneTitle(const TRect& bounds, QString name, const TView* pane) :
	TView(bounds),
	_name{ std::move(name) },
	_pane{ pane }
{
	eventMask |= evBroadcast;
}

void PaneTitle::setDetails(const QString& nameDetail, const QString& detail)
{
	if (nameDetail == _nameDetail && detail == _detail)
		return;

	_nameDetail = nameDetail;
	_detail = detail;
	drawView();
}

void PaneTitle::draw()
{
	const bool focused = (_pane->state & sfFocused) != 0;
	const TColorAttr nameColor = mapColor(focused ? spFocusedPaneTitle : spPaneTitle);
	const TColorAttr detailColor = mapColor(focused ? spFocusedPaneTitleDetail : spPaneTitleDetail);

	TDrawBuffer line;
	line.moveChar(0, ' ', detailColor, (ushort)size.x);
	int x = 1;
	x += drawText(line, x, _name, nameColor, size.x - 1 - x) + 2;

	// The detail at the right is dropped where it would leave the name's detail too little room
	const int room = size.x - 1 - x;
	const int detailWidth = cellWidth(_detail);
	const bool detailShown = detailWidth > 0 && room - detailWidth - 2 >= std::min(cellWidth(_nameDetail), minNameDetailWidth);
	const int nameDetailRoom = detailShown ? room - detailWidth - 2 : room;
	drawText(line, x, elidedInTheMiddle(_nameDetail, nameDetailRoom), detailColor, nameDetailRoom);
	if (detailShown)
		drawText(line, size.x - 1 - detailWidth, _detail, detailColor, detailWidth);
	writeLine(0, 0, (short)size.x, 1, line);
}

void PaneTitle::handleEvent(TEvent& event)
{
	TView::handleEvent(event);
	if (event.what == evBroadcast && (event.message.command == cmReceivedFocus || event.message.command == cmReleasedFocus) && event.message.infoPtr == _pane)
		drawView();
}

void ScreenBackground::draw()
{
	TDrawBuffer line;
	line.moveChar(0, ' ', mapColor(spText), (ushort)size.x);
	writeLine(0, 0, (short)size.x, (short)size.y, line);
}
