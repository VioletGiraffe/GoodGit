#pragma once

#include "ctuirowlist.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QSet>
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <functional>
#include <optional>
#include <vector>

class ChangedFiles;

// Posted to the owner, which carries them out.
// cmToggleCheck and cmDeleteToTrash take the rows the list acts on; cmToggleCheckUnderCursor takes the cursor's row whatever is marked.
inline constexpr ushort cmToggleCheck = 200, cmToggleCheckUnderCursor = 201, cmDeleteToTrash = 202;

// The changed files, ordered by status and then by path, each with its check box.
// A row can be marked for an action; an action takes the marked rows, or else the row under the cursor.
class ChangesList final : public CTuiRowList
{
public:
	// `files` must outlive this view
	ChangesList(const TRect& bounds, TScrollBar* verticalScrollBar, const ChangedFiles& files);

	// Must be called before `files` replaces its rows: keeps the cursor's path
	void rowsAboutToBeReplaced();
	// Must be called after `files` replaced its rows. The cursor returns to its path, or else goes to the first row; marks stay on the paths still listed.
	// Returns false where an action would now take other rows than before: the cursor's path is gone, or every mark is.
	bool rowsReplaced();

	// The row of `files` under the cursor; none in an empty list
	[[nodiscard]] std::optional<int> currentRow() const;
	[[nodiscard]] std::optional<FileEntry> currentEntry() const;
	// The rows of `files` an action takes
	[[nodiscard]] std::vector<int> rowsToActOn() const;
	[[nodiscard]] std::vector<FileEntry> entriesToActOn() const;
	void toggleMarkUnderCursor();

	// Called when the user moved the cursor to another row
	std::function<void()> onCursorRowChanged;
	std::function<void()> onMarksChanged;
	// Called after a right click on a row, once an action takes that row: alone, or with the other marked rows if it is marked.
	// `where` is in the screen's coordinates.
	std::function<void(TPoint where)> onContextMenuRequested;

	void draw() override;
	void handleEvent(TEvent& event) override;

protected:
	[[nodiscard]] int rowCount() const noexcept override { return (int)_shownRows.size(); }
	void cursorMovedByUser() override;
	void rowClicked() override;

private:
	// Marks the cursor's row, or removes its mark, then moves the cursor by `step` rows
	void markUnderCursorAndMove(int step);
	void clearMarks();
	void handleRightPress(TEvent& event);
	// A press of another button. Left: removes every mark, and a drag from there marks the rows it passes. With Ctrl: marks the row or
	// removes its mark.
	void handlePress(TEvent& event);
	// From a press on the cursor's row until the release: marks the rows between that row and the pointer
	void markRowsWhileDragging();
	// Reads the next event while a button is held; evNothing when none arrives for a moment. False once that is over: event.what is evMouseUp
	// if the button's release ended it. Other input that ends it is queued again.
	bool readWhileButtonIsDown(TEvent& event, uchar button);

private:
	const ChangedFiles& _files;
	std::vector<int> _shownRows; // The rows of _files, in the order shown
	QSet<QString> _markedPaths;
	QString _cursorPathBeforeReplacement;
	// In cells, over all the rows: the widest state text and line counts
	int _stateWidth = 0, _addedWidth = 0, _removedWidth = 0;
	int _clickColumn = -1; // Of the press being handled; -1 for one that leaves the check box as it is
};
