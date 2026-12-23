#include "completionlist.h"
#include "screenviews.h"
#include "terminalpalette.h"

#include "ctuidialogs.h"

#define Uses_TDrawBuffer
#define Uses_TGroup
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <utility>

namespace {

constexpr int maxRows = 8;
constexpr int horizontalPadding = 1;

} // namespace

CompletionList::CompletionList() :
	CTuiRowList({ 0, 0, 1, 1 }, nullptr)
{
	options &= ~ofSelectable;
	state &= ~sfVisible;
	growMode = 0;
}

void CompletionList::open(QStringList completions, const TPoint textStart)
{
	_completions = std::move(completions);

	int textWidth = 0;
	for (const QString& completion : _completions)
		textWidth = std::max(textWidth, cellWidth(completion));
	const int width = std::min(textWidth + 2 * horizontalPadding, owner->size.x);
	const int x = std::clamp(textStart.x - horizontalPadding, 0, owner->size.x - width);

	const int rowsWanted = std::min(rowCount(), maxRows);
	const int roomAbove = textStart.y, roomBelow = owner->size.y - textStart.y - 1;
	const bool below = roomBelow >= rowsWanted || roomBelow >= roomAbove;
	const int rows = std::min(rowsWanted, below ? roomBelow : roomAbove);
	const int y = below ? textStart.y + 1 : textStart.y - rows;

	TRect bounds{ x, y, x + width, y + rows };
	locate(bounds);
	rowsChanged(0);
	show();
}

void CompletionList::close()
{
	hide();
}

void CompletionList::draw()
{
	for (int y = 0; y < size.y; ++y)
	{
		const int row = topRow() + y;
		const TColorAttr color = mapColor(row == cursorRow() ? spCurrentCompletion : spCompletion);
		TDrawBuffer line;
		line.moveChar(0, ' ', color, (ushort)size.x);
		if (row < rowCount())
		{
			const int textWidth = size.x - 2 * horizontalPadding;
			drawText(line, horizontalPadding, elidedInTheMiddle(_completions[row], textWidth), color, textWidth);
		}
		writeLine(0, (short)y, (short)size.x, 1, line);
	}
}

void CompletionList::rowClicked()
{
	if (onClicked)
		onClicked();
}
