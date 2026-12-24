#include "changeslist.h"
#include "changedfiles.h"
#include "screenviews.h"
#include "terminalpalette.h"

#include "ctuidialogs.h"

#define Uses_TDrawBuffer
#define Uses_TEvent
#define Uses_TGroup
#define Uses_TKeys
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <numeric>
#include <utility>

namespace {

constexpr int checkBoxWidth = 4; // "[x] "
constexpr int minWidthWithLineCounts = 48;

[[nodiscard]] ScreenPaletteEntry stateColor(const FileEntry& entry)
{
	if (entry.isSubmodule)
		return entry.contentBlocksPointer() ? spStateDeleted : spStateSubmodule;

	switch (entry.type)
	{
	case ChangeType::Modified:    return spStateModified;
	case ChangeType::TypeChanged: return spStateSubmodule;
	case ChangeType::Added:       return spStateAdded;
	case ChangeType::Untracked:   return spStateUntracked;
	case ChangeType::Deleted:     return spStateDeleted;
	case ChangeType::Renamed:     return spStateRenamed;
	case ChangeType::Conflicted:  return spStateConflicted;
	}
	return spText;
}

} // namespace

ChangesList::ChangesList(const TRect& bounds, TScrollBar* verticalScrollBar, const ChangedFiles& files) :
	CTuiRowList(bounds, verticalScrollBar),
	_files{ files }
{
	growMode = 0; // The screen lays its views out itself
}

void ChangesList::rowsAboutToBeReplaced()
{
	const std::optional<FileEntry> current = currentEntry();
	_cursorPathBeforeReplacement = current ? current->path : QString{};
	// A draw before rowsReplaced() must read no row. The cursor and the scroll position stay for rowsReplaced() to clamp.
	_shownRows.clear();
}

bool ChangesList::rowsReplaced()
{
	_shownRows.resize((size_t)_files.rowCount());
	std::iota(_shownRows.begin(), _shownRows.end(), 0);
	const auto rank = [this](int row) {
		const FileEntry& entry = _files.entryAt(row);
		return fileListSortRank(entry.type, entry.isSubmodule, entry.isSubmodule && entry.contentBlocksPointer());
	};
	std::ranges::sort(_shownRows, [&](int left, int right) {
		if (const int leftRank = rank(left), rightRank = rank(right); leftRank != rightRank)
			return leftRank < rightRank;
		const QString& leftPath = _files.entryAt(left).path;
		const QString& rightPath = _files.entryAt(right).path;
		if (const int order = QString::compare(leftPath, rightPath, Qt::CaseInsensitive); order != 0)
			return order < 0;
		return leftPath < rightPath;
	});

	QSet<QString> marksStillListed;
	std::optional<int> cursorRow;
	_stateWidth = _addedWidth = _removedWidth = 0;
	for (int shownRow = 0; shownRow < rowCount(); ++shownRow)
	{
		const FileEntry& entry = _files.entryAt(_shownRows[(size_t)shownRow]);
		if (_markedPaths.contains(entry.path))
			marksStillListed.insert(entry.path);
		if (entry.path == _cursorPathBeforeReplacement)
			cursorRow = shownRow;

		_stateWidth = std::max(_stateWidth, cellWidth(rowStateText(entry)));
		_addedWidth = std::max(_addedWidth, (int)lineCountText(entry.lineCounts, true).size());
		_removedWidth = std::max(_removedWidth, (int)lineCountText(entry.lineCounts, false).size());
	}
	const bool everyMarkGone = !_markedPaths.isEmpty() && marksStillListed.isEmpty();
	_markedPaths = std::move(marksStillListed);

	if (cursorRow)
		rowsChangedKeepingCursorItem(*cursorRow);
	else
		rowsChanged(0);
	return cursorRow && !everyMarkGone;
}

std::optional<int> ChangesList::currentRow() const
{
	if (cursorRow() >= rowCount())
		return std::nullopt;
	return _shownRows[(size_t)cursorRow()];
}

std::optional<FileEntry> ChangesList::currentEntry() const
{
	const std::optional<int> row = currentRow();
	if (!row)
		return std::nullopt;
	return _files.entryAt(*row);
}

std::vector<int> ChangesList::rowsToActOn() const
{
	std::vector<int> rows;
	if (_markedPaths.isEmpty())
	{
		if (const std::optional<int> row = currentRow())
			rows.push_back(*row);
		return rows;
	}

	for (const int row : _shownRows)
	{
		if (_markedPaths.contains(_files.entryAt(row).path))
			rows.push_back(row);
	}
	return rows;
}

std::vector<FileEntry> ChangesList::entriesToActOn() const
{
	std::vector<FileEntry> entries;
	for (const int row : rowsToActOn())
		entries.push_back(_files.entryAt(row));
	return entries;
}

void ChangesList::toggleMarkUnderCursor()
{
	markUnderCursorAndMove(0);
}

void ChangesList::draw()
{
	const int width = size.x;
	const bool countsShown = (_addedWidth > 0 || _removedWidth > 0) && width >= minWidthWithLineCounts;
	const int countsWidth = countsShown ? 1 + _addedWidth + 1 + _removedWidth : 0;
	const int stateWidth = std::min(_stateWidth, std::max(width / 3, 8));
	const int pathX = checkBoxWidth + stateWidth + 1;
	const int pathWidth = std::max(width - pathX - countsWidth, 0);

	for (int y = 0; y < size.y; ++y)
	{
		TDrawBuffer line;
		const int shownRow = topRow() + y;
		if (shownRow >= rowCount())
		{
			line.moveChar(0, ' ', mapColor(spText), (ushort)width);
			writeLine(0, (short)y, (short)width, 1, line);
			continue;
		}

		const int row = _shownRows[(size_t)shownRow];
		const FileEntry& entry = _files.entryAt(row);
		const bool marked = _markedPaths.contains(entry.path);
		// The row under the cursor and a marked row are drawn in one colour
		std::optional<ScreenPaletteEntry> rowColor;
		if (cursorIsShownOn(shownRow))
			rowColor = marked ? spMarkedCursorRow : spCursorRow;
		else if (shownRow == cursorRow())
			rowColor = spPassiveCursorRow;
		else if (marked)
			rowColor = spMarkedRow;
		const auto color = [&](ScreenPaletteEntry part) { return mapColor(rowColor.value_or(part)); };

		line.moveChar(0, ' ', color(spText), (ushort)width);
		if (_files.isCheckable(row))
			drawText(line, 0, _files.isChecked(row) ? QStringLiteral("[x]") : QStringLiteral("[ ]"), color(_files.isUserCheckable(row) ? spText : spDimText), 3);
		drawText(line, checkBoxWidth, rowStateText(entry), color(stateColor(entry)), stateWidth);
		drawText(line, pathX, elidedInTheMiddle(rowPathText(entry), pathWidth), color(entry.type == ChangeType::Untracked ? spDimText : spText), pathWidth);
		if (countsShown)
		{
			const QString added = lineCountText(entry.lineCounts, true), removed = lineCountText(entry.lineCounts, false);
			const int addedEnd = width - _removedWidth - 1;
			drawText(line, addedEnd - (int)added.size(), added, color(spLinesAdded), _addedWidth);
			drawText(line, width - (int)removed.size(), removed, color(spLinesRemoved), _removedWidth);
		}
		writeLine(0, (short)y, (short)width, 1, line);
	}
}

void ChangesList::clearMarks()
{
	_markedPaths.clear();
	drawView();
	if (onMarksChanged)
		onMarksChanged();
}

void ChangesList::handleRightPress(TEvent& event)
{
	const TPoint where = event.mouse.where;
	const int pressedRow = topRow() + makeLocal(where).y;
	CTuiRowList::handleEvent(event); // Takes the focus and moves the cursor to the row
	if (cursorRow() != pressedRow || pressedRow >= rowCount())
		return; // Below the last row

	const QString pressedPath = currentEntry()->path;
	if (!_markedPaths.isEmpty() && !_markedPaths.contains(pressedPath))
		clearMarks();

	// The menu must not get the release: on a small screen it can open under the pointer, and would choose the item there
	mouseEvent(event, evMouseUp);
	clearEvent(event);

	// A refresh while the button was down can have removed the row
	const std::optional<FileEntry> current = currentEntry();
	if (current && current->path == pressedPath && onContextMenuRequested)
		onContextMenuRequested(where);
}

void ChangesList::handleEvent(TEvent& event)
{
	if (event.what == evMouseDown && (event.mouse.buttons & mbRightButton))
	{
		handleRightPress(event);
		return;
	}

	if (event.what == evMouseDown)
		_clickColumn = makeLocal(event.mouse.where).x;
	else if (event.what == evKeyDown)
	{
		const ushort modifiers = event.keyDown.controlKeyState;
		const bool shift = (modifiers & kbShift) != 0;
		bool handled = true;
		switch (event.keyDown.keyCode)
		{
		case kbIns:
			markUnderCursorAndMove(1);
			break;
		case kbEnter:
			message(owner, evCommand, cmActivateRowUnderCursor, this);
			break;
		case kbDel:
			if (commandEnabled(cmDeleteToTrash))
				message(owner, evCommand, cmDeleteToTrash, this);
			break;
		case kbEsc:
			handled = !_markedPaths.isEmpty();
			if (handled)
				clearMarks();
			break;
		default:
			if ((event.keyDown.keyCode == kbDown || event.keyDown.keyCode == kbUp) && shift)
				markUnderCursorAndMove(event.keyDown.keyCode == kbDown ? 1 : -1);
			else if (event.keyDown.charScan.charCode == ' ' && !(modifiers & (kbAltShift | kbCtrlShift)))
				message(owner, evCommand, cmToggleCheck, this);
			else
				handled = false;
			break;
		}

		if (handled)
		{
			clearEvent(event);
			return;
		}
	}

	CTuiRowList::handleEvent(event);
	_clickColumn = -1;
}

void ChangesList::cursorMovedByUser()
{
	if (onCursorRowChanged)
		onCursorRowChanged();
}

void ChangesList::rowClicked()
{
	if (_clickColumn >= 0 && _clickColumn < checkBoxWidth - 1)
		message(owner, evCommand, cmToggleCheckUnderCursor, this);
}

void ChangesList::markUnderCursorAndMove(const int step)
{
	const std::optional<FileEntry> current = currentEntry();
	if (!current)
		return;

	if (!_markedPaths.remove(current->path))
		_markedPaths.insert(current->path);
	drawView();
	if (onMarksChanged)
		onMarksChanged();
	if (step != 0)
		moveCursorTo(cursorRow() + step);
}
