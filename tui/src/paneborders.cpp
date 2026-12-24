#include "paneborders.h"
#include "screenviews.h"
#include "terminalpalette.h"

#include "assert/advanced_assert.h"
#include "ctuidialogs.h"

#define Uses_TEvent
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <utility>

namespace {

constexpr int minNameDetailWidth = 16; // What a title keeps for the text after the name, when that text is at least as wide
constexpr int titleX = 3; // From the frame's left edge: the corner, one cell of the line, a blank

// The directions in which lines leave a cell, as bits
constexpr unsigned ArmUp = 1, ArmDown = 2, ArmLeft = 4, ArmRight = 8;

// Indexed by a combination of these bits
constexpr const char* singleLines[16]{ " ", "│", "│", "│", "─", "┘", "┐", "┤", "─", "└", "┌", "├", "─", "┴", "┬", "┼" };
// Straight double lines, some with a single line that leaves them, and the corners of two double lines
constexpr const char* doubleLines[16]{ " ", "║", "║", "║", "═", "╝", "╗", "╢", "═", "╚", "╔", "╟", "═", "╧", "╤", "╬" };

// The lines that the frame's border has in this cell
[[nodiscard]] unsigned borderArms(const TRect& frame, const int x, const int y)
{
	if (x < frame.a.x || x >= frame.b.x || y < frame.a.y || y >= frame.b.y)
		return 0;

	unsigned arms = 0;
	if (x == frame.a.x || x == frame.b.x - 1)
		arms |= (y > frame.a.y ? ArmUp : 0u) | (y < frame.b.y - 1 ? ArmDown : 0u);
	if (y == frame.a.y || y == frame.b.y - 1)
		arms |= (x > frame.a.x ? ArmLeft : 0u) | (x < frame.b.x - 1 ? ArmRight : 0u);
	return arms;
}

[[nodiscard]] bool isVisible(const TView* view)
{
	return (view->state & sfVisible) != 0;
}

} // namespace

PaneBorders::PaneBorders(const TRect& bounds) :
	TView(bounds)
{
	eventMask |= evBroadcast;
}

void PaneBorders::addPane(const TView* view, QString paneName, const int maxTitleRows)
{
	Pane& pane = _panes.emplace_back();
	pane.view = view;
	pane.name = std::move(paneName);
	pane.maxTitleRows = maxTitleRows;
}

void PaneBorders::setTitleDetails(const TView* view, const QString& nameDetail, const QStringList& rightDetails)
{
	Pane& pane = paneOf(view);
	if (nameDetail == pane.nameDetail && rightDetails == pane.rightDetails)
		return;

	pane.nameDetail = nameDetail;
	pane.rightDetails = rightDetails;
	drawView();
}

void PaneBorders::setFrame(const TView* view, const TRect& frame)
{
	paneOf(view).frame = frame;
}

int PaneBorders::titleRowsFor(const TView* view, const int frameWidth) const
{
	return (int)nameDetailRows(paneOf(view), frameWidth).size();
}

int PaneBorders::titleRows(const TView* view) const
{
	const TRect& frame = paneOf(view).frame;
	return titleRowsFor(view, frame.b.x - frame.a.x);
}

const PaneBorders::Pane& PaneBorders::paneOf(const TView* view) const
{
	const auto pane = std::ranges::find(_panes, view, &Pane::view);
	assert_r(pane != _panes.end());
	return *pane;
}

PaneBorders::Pane& PaneBorders::paneOf(const TView* view)
{
	return const_cast<Pane&>(std::as_const(*this).paneOf(view));
}

PaneBorders::FirstTitleRow PaneBorders::firstTitleRowFor(const Pane& pane, const int frameWidth)
{
	static constexpr int gap = 3; // Between two texts: a blank, one cell of the line, a blank
	const int nameDetailX = titleX + cellWidth(pane.name) + gap;
	const int room = std::max(frameWidth - titleX - nameDetailX, 0);
	const int minRoom = std::min(cellWidth(pane.nameDetail), minNameDetailWidth);
	for (QStringList details = pane.rightDetails; !details.isEmpty(); details.removeLast())
	{
		const QString rightText = details.join(QStringLiteral("  "));
		const int roomBeside = room - cellWidth(rightText) - gap;
		if (roomBeside >= minRoom)
			return { .nameDetailX = nameDetailX, .nameDetailRoom = roomBeside, .rightText = rightText };
	}
	return { .nameDetailX = nameDetailX, .nameDetailRoom = room, .rightText = {} };
}

QStringList PaneBorders::nameDetailRows(const Pane& pane, const int frameWidth)
{
	QStringList lines;
	QString rest = pane.maxTitleRows > 1 ? pane.nameDetail.simplified() : pane.nameDetail; // wrappedText() joins words by one space, and its lines are cut off `rest` by length
	int room = firstTitleRowFor(pane, frameWidth).nameDetailRoom;
	while (lines.size() + 1 < pane.maxTitleRows && cellWidth(rest) > room)
	{
		lines.push_back(wrappedText(rest, room).front());
		rest = rest.sliced(lines.back().size()).trimmed();
		room = std::max(frameWidth - 2 * titleX, 0);
	}
	lines.push_back(elidedInTheMiddle(rest, room));
	return lines;
}

void PaneBorders::draw()
{
	const auto focusedPane = std::ranges::find_if(_panes, [](const Pane& pane) { return isVisible(pane.view) && (pane.view->state & sfFocused) != 0; });
	const Pane* const focused = focusedPane != _panes.end() ? &*focusedPane : nullptr;

	for (int y = 0; y < size.y; ++y)
	{
		TDrawBuffer line;
		line.moveChar(0, ' ', mapColor(spText), (ushort)size.x);
		drawLines(line, y, focused);
		for (const Pane& pane : _panes)
		{
			if (isVisible(pane.view))
				drawTitle(line, y, pane, &pane == focused);
		}
		writeLine(0, (short)y, (short)size.x, 1, line);
	}
}

void PaneBorders::drawLines(TDrawBuffer& line, const int y, const Pane* const focusedPane)
{
	const TColorAttr color = mapColor(spPaneBorder), focusedColor = mapColor(spFocusedPaneBorder);
	for (int x = 0; x < size.x; ++x)
	{
		unsigned arms = 0;
		for (const Pane& pane : _panes)
		{
			if (isVisible(pane.view))
				arms |= borderArms(pane.frame, x, y);
		}
		if (arms == 0)
			continue;

		const unsigned focusedArms = focusedPane ? borderArms(focusedPane->frame, x, y) : 0;
		if (focusedArms == 0)
		{
			line.moveStr((ushort)x, singleLines[arms], color);
			continue;
		}
		// No character joins a double corner to a single line: the neighbour's line ends beside the corner
		const bool straight = focusedArms == (ArmUp | ArmDown) || focusedArms == (ArmLeft | ArmRight);
		line.moveStr((ushort)x, doubleLines[straight ? arms : focusedArms], focusedColor);
	}
}

void PaneBorders::drawTitle(TDrawBuffer& line, const int y, const Pane& pane, const bool focused)
{
	const int row = y - pane.frame.a.y;
	const int frameWidth = pane.frame.b.x - pane.frame.a.x;
	if (row < 0 || row >= pane.maxTitleRows || y >= pane.frame.b.y)
		return;

	// The blanks around a text interrupt the border's line
	const auto drawOverLine = [&](int xInFrame, const QString& text, TColorAttr color) {
		if (!text.isEmpty())
			drawText(line, pane.frame.a.x + xInFrame - 1, u' ' + text + u' ', color, frameWidth - 1 - xInFrame);
	};
	const TColorAttr detailColor = mapColor(focused ? spFocusedPaneTitleDetail : spPaneTitle);
	const QStringList nameDetail = nameDetailRows(pane, frameWidth);
	if (row == 0)
	{
		const FirstTitleRow firstRow = firstTitleRowFor(pane, frameWidth);
		drawOverLine(titleX, pane.name, mapColor(focused ? spFocusedPaneTitle : spPaneTitle));
		drawOverLine(firstRow.nameDetailX, nameDetail.front(), detailColor);
		drawOverLine(frameWidth - titleX - cellWidth(firstRow.rightText), firstRow.rightText, detailColor);
	}
	else if (row < nameDetail.size() && y < pane.frame.b.y - 1)
		drawText(line, pane.frame.a.x + titleX, nameDetail[row], detailColor, frameWidth - 2 * titleX);
}

void PaneBorders::handleEvent(TEvent& event)
{
	TView::handleEvent(event);
	if (event.what == evBroadcast && (event.message.command == cmReceivedFocus || event.message.command == cmReleasedFocus)
		&& std::ranges::any_of(_panes, [&event](const Pane& pane) { return pane.view == event.message.infoPtr; }))
	{
		drawView();
	}
}
