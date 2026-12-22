#pragma once

#include "pathcategory.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QObject>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <functional>
#include <optional>
#include <span>
#include <vector>

// Shared by every list of changed files, so a row reads the same in each
[[nodiscard]] QString changeTypeText(ChangeType type);
// The state a row shows: its change type, or for a submodule what its content and its pointer report
[[nodiscard]] QString rowStateText(const FileEntry& entry);
// The path, followed by a rename's old path and by a note on untracked files inside a submodule
[[nodiscard]] QString rowPathText(const FileEntry& entry);

// A row's place when the list is ordered by status, lower first. Groups, each ordered by change type:
//   blocked submodules - their content blocks the pointer, which stops the commit
//   the other submodules
//   tracked files
//   untracked
[[nodiscard]] int fileListSortRank(ChangeType type, bool isSubmodule, bool blocksCommit = false);

// For the two line-count columns; a file without counts gets an empty cell rather than a zero
[[nodiscard]] QString lineCountText(const std::optional<LineCounts>& counts, bool added);

// The working tree's changed files, each with the check state that puts it in the next commit.
// UI-free: a view shows the rows and follows the signals.
class ChangedFiles final : public QObject
{
	Q_OBJECT

public:
	// Replaces the rows. Check state is carried over by path; new rows follow the NewRowCheckPolicy setting.
	// A row that was not committable counts as new: its unchecked state was the block, not a choice.
	// An Added row is checked whatever those say, unless it was already Added at the previous refresh.
	// In merge mode all tracked rows are forced on and not user-changeable.
	void setEntries(const std::vector<FileEntry>& entries, bool mergeMode);

	[[nodiscard]] int rowCount() const { return int(_rows.size()); }
	[[nodiscard]] const FileEntry& entryAt(int row) const { return _rows[size_t(row)].entry; }
	[[nodiscard]] PathCategory categoryAt(int row) const { return _rows[size_t(row)].category; }
	[[nodiscard]] bool isChecked(int row) const { return _rows[size_t(row)].checked; }
	// The row has a check state to show: it can go into a commit, or merge mode forces it in
	[[nodiscard]] bool isCheckable(int row) const;
	[[nodiscard]] bool isUserCheckable(int row) const;

	[[nodiscard]] int checkedCount() const;
	[[nodiscard]] int checkableCount() const;
	// Across the checked rows; empty when none of them has counts. Rows without counts are left out rather
	// than counted as zero, as their own cells are.
	[[nodiscard]] CategorizedLineTotals checkedLineTotals() const;

	// Includes both sides of every rename
	[[nodiscard]] QStringList checkedPathspec() const;
	[[nodiscard]] QStringList checkedUntrackedPaths() const;
	// Every row still reading Conflicted. A merge commit takes all of them, so one left here blocks committing.
	[[nodiscard]] QStringList unresolvedConflictPaths() const;

	void setRowChecked(int row, bool checked);
	// One checksChanged for the whole batch: every emit triggers scans of all rows in the listeners
	void setRowsChecked(std::span<const int> rows, bool checked);
	void setAllChecked(bool checked);
	void checkAllExceptUntracked();

signals:
	// Before setEntries() replaces the rows: the current ones are still readable
	void rowsAboutToBeReplaced();
	void rowsReplaced();
	void rowCheckChanged(int row);
	// After any change to the check states, a replacement of the rows included
	void checksChanged();

private:
	struct Row
	{
		FileEntry entry;
		bool checked = false;
		bool forced = false; // merge mode: shown checked, not user-changeable
		PathCategory category = PathCategory::Code; // of entry.path, kept: every paint reads it, and the line totals are summed on every keystroke in the message
	};

	void applyChecked(const std::function<bool(const FileEntry&)>& shouldCheck);

private:
	std::vector<Row> _rows;
};
