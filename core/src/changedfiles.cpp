#include "changedfiles.h"
#include "settings.h"

DISABLE_COMPILER_WARNINGS
#include <QSettings>
RESTORE_COMPILER_WARNINGS

#include <unordered_map>
#include <utility>

namespace {

int changeTypeRank(ChangeType type)
{
	// Conflicts first, the ordinary edits next
	switch (type)
	{
	case ChangeType::Conflicted:  return 0;
	case ChangeType::Modified:    return 1;
	case ChangeType::Added:       return 2;
	case ChangeType::Renamed:     return 3;
	case ChangeType::TypeChanged: return 4;
	case ChangeType::Deleted:     return 5;
	case ChangeType::Untracked:   return 6;
	}
	return {};
}

// The check state a row not present at the previous refresh starts in
bool newRowChecked(ChangeType type, const QString& policy)
{
	if (type == ChangeType::Added)
		return true; // staged already, whatever the policy says

	if (policy == QLatin1String(Settings::NewRowCheckPolicyAll))
		return true;
	if (policy == QLatin1String(Settings::NewRowCheckPolicyNone))
		return false;

	return type != ChangeType::Untracked;
}

} // namespace

QString changeTypeText(ChangeType type)
{
	switch (type)
	{
	case ChangeType::Modified:    return QStringLiteral("Modified");
	case ChangeType::Added:       return QStringLiteral("Added");
	case ChangeType::Untracked:   return QStringLiteral("Untracked");
	case ChangeType::Deleted:     return QStringLiteral("Deleted");
	case ChangeType::Renamed:     return QStringLiteral("Renamed");
	case ChangeType::TypeChanged: return QStringLiteral("Type changed");
	case ChangeType::Conflicted:  return QStringLiteral("Conflicted");
	}
	return {};
}

int fileListSortRank(ChangeType type, bool isSubmodule, bool blocksCommit)
{
	enum Group { BlockedSubmodules, TrackedSubmodules, TrackedFiles, Untracked };
	constexpr int GroupStride = 10; // past every changeTypeRank

	// Untracked is tested before the submodule flag, so an untracked nested repository sorts with the untracked
	const Group group = blocksCommit ? BlockedSubmodules
		: type == ChangeType::Untracked ? Untracked
		: isSubmodule ? TrackedSubmodules : TrackedFiles;

	return group * GroupStride + changeTypeRank(type);
}

QString lineCountText(const std::optional<LineCounts>& counts, bool added)
{
	if (!counts)
		return {};
	return added ? QStringLiteral("+%1").arg(counts->added) : QStringLiteral("-%1").arg(counts->removed);
}

void ChangedFiles::setEntries(const std::vector<FileEntry>& entries, bool mergeMode)
{
	struct PreviousRow
	{
		bool checked;
		ChangeType type;
	};
	std::unordered_map<QString, PreviousRow> previousRows;
	for (const Row& row : _rows)
	{
		if (row.entry.committable()) // a non-committable row's unchecked state is the block, not a user choice
			previousRows[row.entry.path] = { row.checked, row.entry.type };
	}

	const QString newRowCheckPolicy = QSettings{}.value(Settings::NewRowCheckPolicyKey).toString();

	std::vector<Row> rows;
	rows.reserve(entries.size());
	for (const FileEntry& entry : entries)
	{
		Row row{ .entry = entry, .category = pathCategory(entry.path) };
		if (mergeMode)
		{
			// All tracked changes go into the merge commit; untracked files keep their checkboxes
			row.forced = entry.type != ChangeType::Untracked;
			if (row.forced)
				row.checked = true;
			else if (const auto it = previousRows.find(entry.path); it != previousRows.end())
				row.checked = it->second.checked;
		}
		else if (!entry.committable())
			row.checked = false;
		else if (const auto it = previousRows.find(entry.path); it != previousRows.end())
			// Becoming Added checks the row whatever it was before: adding a file is a decision to commit it
			row.checked = it->second.checked || (entry.type == ChangeType::Added && it->second.type != ChangeType::Added);
		else
			row.checked = newRowChecked(entry.type, newRowCheckPolicy);

		rows.push_back(std::move(row));
	}

	emit rowsAboutToBeReplaced();
	_rows = std::move(rows);
	emit rowsReplaced();
	emit checksChanged();
}

bool ChangedFiles::isCheckable(int row) const
{
	const Row& r = _rows[size_t(row)];
	return r.forced || r.entry.committable();
}

bool ChangedFiles::isUserCheckable(int row) const
{
	const Row& r = _rows[size_t(row)];
	return !r.forced && r.entry.committable();
}

QStringList ChangedFiles::unresolvedConflictPaths() const
{
	QStringList paths;
	for (const Row& row : _rows)
	{
		if (row.entry.type == ChangeType::Conflicted)
			paths.push_back(row.entry.path);
	}
	return paths;
}

int ChangedFiles::checkedCount() const
{
	int count = 0;
	for (const Row& row : _rows)
		count += row.checked ? 1 : 0;
	return count;
}

int ChangedFiles::checkableCount() const
{
	int count = 0;
	for (int row = 0; row < rowCount(); ++row)
		count += isCheckable(row) ? 1 : 0;
	return count;
}

CategorizedLineTotals ChangedFiles::checkedLineTotals() const
{
	CategorizedLineTotals totals;
	for (const Row& row : _rows)
	{
		if (row.checked && row.entry.lineCounts)
			totals.add(row.category, *row.entry.lineCounts);
	}
	return totals;
}

QStringList ChangedFiles::checkedPathspec() const
{
	QStringList paths;
	for (const Row& row : _rows)
	{
		if (!row.checked)
			continue;
		paths.push_back(row.entry.path);
		if (!row.entry.oldPath.isEmpty())
			paths.push_back(row.entry.oldPath); // or the deletion of the old name is lost
	}
	return paths;
}

QStringList ChangedFiles::checkedUntrackedPaths() const
{
	QStringList paths;
	for (const Row& row : _rows)
	{
		if (row.checked && row.entry.type == ChangeType::Untracked)
			paths.push_back(row.entry.path);
	}
	return paths;
}

void ChangedFiles::setRowChecked(int row, bool checked)
{
	if (!isUserCheckable(row) || _rows[size_t(row)].checked == checked)
		return;
	_rows[size_t(row)].checked = checked;
	emit rowCheckChanged(row);
	emit checksChanged();
}

void ChangedFiles::setRowsChecked(std::span<const int> rows, bool checked)
{
	bool anyChanged = false;
	for (const int row : rows)
	{
		if (!isUserCheckable(row) || _rows[size_t(row)].checked == checked)
			continue;
		_rows[size_t(row)].checked = checked;
		emit rowCheckChanged(row);
		anyChanged = true;
	}
	if (anyChanged)
		emit checksChanged();
}

void ChangedFiles::setAllChecked(bool checked)
{
	applyChecked([checked](const FileEntry&) { return checked; });
}

void ChangedFiles::checkAllExceptUntracked()
{
	applyChecked([](const FileEntry& entry) { return entry.type != ChangeType::Untracked; });
}

void ChangedFiles::applyChecked(const std::function<bool(const FileEntry&)>& shouldCheck)
{
	for (int row = 0; row < int(_rows.size()); ++row)
	{
		const bool checked = shouldCheck(_rows[size_t(row)].entry);
		if (isUserCheckable(row) && _rows[size_t(row)].checked != checked)
		{
			_rows[size_t(row)].checked = checked;
			emit rowCheckChanged(row);
		}
	}
	emit checksChanged();
}

QString rowStateText(const FileEntry& entry)
{
	if (entry.isUntrackedRepository)
		return QStringLiteral("Untracked repository");
	if (!entry.isSubmodule)
		return changeTypeText(entry.type);

	// Content first, then the pointer; a submodule gets a row only when at least one of them applies
	QStringList parts;
	if (entry.content == SubmoduleContent::DirtyTracked)
		parts << QStringLiteral("Uncommitted inside");
	else if (entry.content == SubmoduleContent::Unknown)
		parts << QStringLiteral("Unreadable inside");
	if (entry.pointerMoved)
		parts << QStringLiteral("Revision moved");
	return parts.join(QStringLiteral(", "));
}

QString rowPathText(const FileEntry& entry)
{
	QString text = entry.path;
	if (!entry.oldPath.isEmpty())
		text += QStringLiteral(" (was %1)").arg(entry.oldPath);
	if (entry.isSubmodule && entry.content == SubmoduleContent::Untracked)
		text += QStringLiteral(" (untracked files inside)");
	return text;
}
