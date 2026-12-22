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
			const int wordWidth = cellWidth(word), roomAfterSpace = lineWidth - cellWidth(line) - 1;
			// A word wider than a whole line starts on this one while there is room: a text without spaces is one such word
			if (!line.isEmpty() && wordWidth > roomAfterSpace && (wordWidth <= lineWidth || roomAfterSpace <= 0))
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

PaneTitle::PaneTitle(const TRect& bounds, QString paneName, const TView* pane, const int maxRows) :
	TView(bounds),
	_name{ std::move(paneName) },
	_pane{ pane },
	_maxRows{ maxRows }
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

int PaneTitle::rowsFor(const int width) const
{
	return (int)nameDetailRows(width, _maxRows).size();
}

PaneTitle::FirstRow PaneTitle::firstRowFor(const int width) const
{
	const int nameDetailX = 1 + cellWidth(_name) + 2;
	const int room = width - 1 - nameDetailX;
	// The detail at the right is dropped where it would leave the name's detail too little room
	const int detailWidth = cellWidth(_detail);
	const bool detailShown = detailWidth > 0 && room - detailWidth - 2 >= std::min(cellWidth(_nameDetail), minNameDetailWidth);
	return { .nameDetailX = nameDetailX, .nameDetailRoom = detailShown ? room - detailWidth - 2 : room, .detailShown = detailShown };
}

QStringList PaneTitle::nameDetailRows(const int width, const int rows) const
{
	QStringList lines;
	QString rest = rows > 1 ? _nameDetail.simplified() : _nameDetail; // wrappedText() joins words by one space, and its lines are cut off `rest` by length
	int room = firstRowFor(width).nameDetailRoom;
	while (lines.size() + 1 < rows && cellWidth(rest) > room)
	{
		lines.push_back(wrappedText(rest, room).front());
		rest = rest.sliced(lines.back().size()).trimmed();
		room = width - 2;
	}
	lines.push_back(elidedInTheMiddle(rest, room));
	return lines;
}

void PaneTitle::draw()
{
	const bool focused = (_pane->state & sfFocused) != 0;
	const TColorAttr nameColor = mapColor(focused ? spFocusedPaneTitle : spPaneTitle);
	const TColorAttr detailColor = mapColor(focused ? spFocusedPaneTitleDetail : spPaneTitleDetail);

	const FirstRow firstRow = firstRowFor(size.x);
	const QStringList nameDetail = nameDetailRows(size.x, std::min<int>(size.y, _maxRows));
	for (int y = 0; y < size.y; ++y)
	{
		TDrawBuffer line;
		line.moveChar(0, ' ', detailColor, (ushort)size.x);
		const int nameDetailX = y == 0 ? firstRow.nameDetailX : 1;
		if (y == 0)
		{
			drawText(line, 1, _name, nameColor, size.x - 2);
			if (firstRow.detailShown)
				drawText(line, size.x - 1 - cellWidth(_detail), _detail, detailColor, cellWidth(_detail));
		}
		if (y < nameDetail.size())
			drawText(line, nameDetailX, nameDetail[y], detailColor, size.x - 1 - nameDetailX);
		writeLine(0, (short)y, (short)size.x, 1, line);
	}
}

void PaneTitle::handleEvent(TEvent& event)
{
	TView::handleEvent(event);
	if (event.what == evBroadcast && (event.message.command == cmReceivedFocus || event.message.command == cmReleasedFocus) && event.message.infoPtr == _pane)
		drawView();
}

void FilledArea::draw()
{
	TDrawBuffer line;
	line.moveChar(0, ' ', mapColor(_color), (ushort)size.x);
	writeLine(0, 0, (short)size.x, (short)size.y, line);
}
