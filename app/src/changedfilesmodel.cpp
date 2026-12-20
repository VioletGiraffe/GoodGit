#include "changedfilesmodel.h"
#include "fileicons.h"
#include "settings.h"
#include "theme.h"

#include "appdialogs/csettingsnotifier.h"
#include "theme/colorutils.h"

DISABLE_COMPILER_WARNINGS
#include <QApplication>
#include <QBrush>
#include <QFont>
#include <QSettings>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <unordered_map>

namespace {

QColor stateColor(const FileEntry& entry)
{
	if (!entry.isSubmodule)
		return changeTypeColor(entry.type);

	const Theme& t = activeTheme();
	return entry.contentBlocksPointer() ? t.stDeleted : t.stSubmodule;
}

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

QColor changeTypeColor(ChangeType type)
{
	const Theme& t = activeTheme();
	switch (type)
	{
	case ChangeType::Modified:    return t.stModified;
	case ChangeType::Added:       return t.stAdded;
	case ChangeType::Untracked:   return t.palette.textDim; // dim on purpose: not a tracked state
	case ChangeType::Deleted:     return t.stDeleted;
	case ChangeType::Renamed:     return t.stRenamed;
	case ChangeType::TypeChanged: return t.stSubmodule; // same amber family
	case ChangeType::Conflicted:  return t.stDeleted;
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

QColor lineCountColor(bool added)
{
	const Theme& t = activeTheme();
	return added ? t.stAdded : t.stDeleted;
}

QString lineTotalsRichText(const CategorizedLineTotals& totals)
{
	if (totals.empty())
		return {};

	const auto countsRichText = [](const LineCounts& counts) {
		return QStringLiteral("<span style=\"color:%1\">%2</span>&nbsp;&nbsp;<span style=\"color:%3\">%4</span>")
			.arg(lineCountColor(true).name(), lineCountText(counts, true), lineCountColor(false).name(), lineCountText(counts, false));
	};

	const LineCounts total = totals.total();
	const LineCounts& code = totals.of(PathCategory::Code);
	QString text = countsRichText(total);
	if (code.added != total.added || code.removed != total.removed)
		text += QStringLiteral("&nbsp;&nbsp;(code&nbsp;&nbsp;%1)").arg(countsRichText(code));
	return text;
}

QString lineTotalsToolTip(const QString& description, const CategorizedLineTotals& totals)
{
	const auto categoryName = [](PathCategory category) {
		switch (category)
		{
		case PathCategory::Code:      return QStringLiteral("Code");
		case PathCategory::Tests:     return QStringLiteral("Tests");
		case PathCategory::Docs:      return QStringLiteral("Docs");
		case PathCategory::Vendored:  return QStringLiteral("Vendored");
		case PathCategory::Generated: return QStringLiteral("Generated");
		case PathCategory::Count:     break;
		}
		return QString{};
	};

	QStringList breakdown;
	for (int i = 0; i < int(PathCategory::Count); ++i)
	{
		const PathCategory category = PathCategory(i);
		const LineCounts& counts = totals.of(category);
		if (counts.added != 0 || counts.removed != 0)
			breakdown.push_back(QStringLiteral("%1: %2 %3").arg(categoryName(category), lineCountText(counts, true), lineCountText(counts, false)));
	}

	QString toolTip = description + QStringLiteral(" Categories are guessed from the paths.");
	if (!breakdown.isEmpty())
		toolTip += QStringLiteral("\n\n") + breakdown.join(QLatin1Char('\n'));
	return toolTip;
}

QVariant fileListHeaderData(int section, Qt::Orientation orientation, int role)
{
	if (orientation != Qt::Horizontal)
		return {};

	switch (role)
	{
	case Qt::DisplayRole:
		switch (section)
		{
		case StateColumn:   return QObject::tr("Status");
		case AddedColumn:   return QStringLiteral("+");
		case RemovedColumn: return QStringLiteral("-");
		case PathColumn:    return QObject::tr("Path");
		}
		return {};
	case Qt::ToolTipRole:
		switch (section)
		{
		case AddedColumn:   return QObject::tr("Lines added");
		case RemovedColumn: return QObject::tr("Lines removed");
		}
		return {};
	case Qt::InitialSortOrderRole:
		if (section == AddedColumn || section == RemovedColumn)
			return Qt::DescendingOrder; // the largest changes first
		return {};
	}
	return {};
}

QVariant fileListSharedRoleData(int column, int role, const QString& path, bool isRepository, ChangeType type, PathCategory category)
{
	switch (role)
	{
	case Qt::TextAlignmentRole:
		if (column == AddedColumn || column == RemovedColumn)
			return int(Qt::AlignRight | Qt::AlignVCenter);
		return {};
	case Qt::DecorationRole:
		if (column == PathColumn)
			return isRepository ? submoduleIcon() : fileTypeIcon(path);
		return {};
	case Qt::ForegroundRole:
		if (column == AddedColumn || column == RemovedColumn)
		{
			const QColor color = lineCountColor(column == AddedColumn);
			// A non-code file's counts are faded: the line totals set those lines apart from code
			return QBrush{ category == PathCategory::Code ? color : ColorUtils::mix(color, activeTheme().palette.surface, 0.5f) };
		}
		return {};
	case Qt::FontRole:
		if (column == StateColumn)
		{
			QFont font = QApplication::font();
			font.setWeight(QFont::DemiBold);
			return font;
		}
		if (column == PathColumn) // FileListDelegate recolors the strikethrough
		{
			QFont font = monospaceFont();
			font.setStrikeOut(type == ChangeType::Deleted);
			return font;
		}
		return monospaceFont(); // the counts line up down the column
	}
	return {};
}

ChangedFilesModel::ChangedFilesModel(QObject* parent) :
	QAbstractTableModel(parent)
{
	// The monospace font comes from the settings. layoutChanged, unlike dataChanged, makes the view recompute
	// its cached uniform row height, and unlike a reset keeps the selection.
	connect(&CSettingsNotifier::instance(), &CSettingsNotifier::settingsChanged, this, [this] {
		emit layoutAboutToBeChanged();
		emit layoutChanged();
	});
}

void ChangedFilesModel::setEntries(const std::vector<FileEntry>& entries, bool mergeMode)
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
	std::unordered_map<QString, int> newRowOfPath;
	newRowOfPath.reserve(entries.size());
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

		newRowOfPath.emplace(entry.path, int(rows.size()));
		rows.push_back(std::move(row));
	}

	// Must keep persistent indexes valid: QTreeView ignores a double-click whose pressed index was invalidated between the clicks
	emit layoutAboutToBeChanged();
	const QModelIndexList previousIndexes = persistentIndexList();
	QModelIndexList newIndexes;
	newIndexes.reserve(previousIndexes.size());
	for (const QModelIndex& previous : previousIndexes)
	{
		const auto newRow = newRowOfPath.find(_rows[size_t(previous.row())].entry.path);
		newIndexes.push_back(newRow != newRowOfPath.end() ? createIndex(newRow->second, previous.column()) : QModelIndex{});
	}
	_rows = std::move(rows);
	changePersistentIndexList(previousIndexes, newIndexes);
	emit layoutChanged();
	emit checksChanged();
}

bool ChangedFilesModel::isUserCheckable(int row) const
{
	const Row& r = _rows[size_t(row)];
	return !r.forced && r.entry.committable();
}

QStringList ChangedFilesModel::unresolvedConflictPaths() const
{
	QStringList paths;
	for (const Row& row : _rows)
	{
		if (row.entry.type == ChangeType::Conflicted)
			paths.push_back(row.entry.path);
	}
	return paths;
}

int ChangedFilesModel::checkedCount() const
{
	int count = 0;
	for (const Row& row : _rows)
		count += row.checked ? 1 : 0;
	return count;
}

int ChangedFilesModel::checkableCount() const
{
	int count = 0;
	for (const Row& row : _rows)
		count += (row.forced || row.entry.committable()) ? 1 : 0;
	return count;
}

CategorizedLineTotals ChangedFilesModel::checkedLineTotals() const
{
	CategorizedLineTotals totals;
	for (const Row& row : _rows)
	{
		if (row.checked && row.entry.lineCounts)
			totals.add(row.category, *row.entry.lineCounts);
	}
	return totals;
}

QStringList ChangedFilesModel::checkedPathspec() const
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

QStringList ChangedFilesModel::checkedUntrackedPaths() const
{
	QStringList paths;
	for (const Row& row : _rows)
	{
		if (row.checked && row.entry.type == ChangeType::Untracked)
			paths.push_back(row.entry.path);
	}
	return paths;
}

void ChangedFilesModel::setRowChecked(int row, bool checked)
{
	if (!isUserCheckable(row) || _rows[size_t(row)].checked == checked)
		return;
	_rows[size_t(row)].checked = checked;
	emit dataChanged(index(row, StateColumn), index(row, StateColumn), { Qt::CheckStateRole });
	emit checksChanged();
}

void ChangedFilesModel::setRowsChecked(const QModelIndexList& rows, bool checked)
{
	bool anyChanged = false;
	for (const QModelIndex& modelIndex : rows)
	{
		const int row = modelIndex.row();
		if (!isUserCheckable(row) || _rows[size_t(row)].checked == checked)
			continue;
		_rows[size_t(row)].checked = checked;
		emit dataChanged(index(row, StateColumn), index(row, StateColumn), { Qt::CheckStateRole });
		anyChanged = true;
	}
	if (anyChanged)
		emit checksChanged();
}

void ChangedFilesModel::setAllChecked(bool checked)
{
	applyChecked([checked](const FileEntry&) { return checked; });
}

void ChangedFilesModel::checkAllExceptUntracked()
{
	applyChecked([](const FileEntry& entry) { return entry.type != ChangeType::Untracked; });
}

void ChangedFilesModel::applyChecked(const std::function<bool(const FileEntry&)>& shouldCheck)
{
	for (int row = 0; row < int(_rows.size()); ++row)
	{
		const bool checked = shouldCheck(_rows[size_t(row)].entry);
		if (isUserCheckable(row) && _rows[size_t(row)].checked != checked)
		{
			_rows[size_t(row)].checked = checked;
			emit dataChanged(index(row, StateColumn), index(row, StateColumn), { Qt::CheckStateRole });
		}
	}
	emit checksChanged();
}

int ChangedFilesModel::rowCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : int(_rows.size());
}

int ChangedFilesModel::columnCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : FileListColumnCount;
}

QVariant ChangedFilesModel::data(const QModelIndex& index, int role) const
{
	if (!index.isValid() || index.row() >= int(_rows.size()))
		return {};

	const Row& row = _rows[size_t(index.row())];
	const FileEntry& entry = row.entry;
	const bool isRepository = entry.isSubmodule || entry.isUntrackedRepository;

	switch (role)
	{
	case Qt::DisplayRole:
		switch (index.column())
		{
		case StateColumn:   return stateText(entry);
		case AddedColumn:   return lineCountText(entry.lineCounts, /*added=*/true);
		case RemovedColumn: return lineCountText(entry.lineCounts, /*added=*/false);
		case PathColumn:    return pathText(entry);
		}
		return {};
	case Qt::CheckStateRole:
		if (index.column() == StateColumn && (row.forced || entry.committable()))
			return row.checked ? Qt::Checked : Qt::Unchecked;
		return {};
	case Qt::ForegroundRole:
		if (index.column() == StateColumn)
			return QBrush{ stateColor(entry) };
		return fileListSharedRoleData(index.column(), role, entry.path, isRepository, entry.type, row.category);
	case Qt::TextAlignmentRole:
	case Qt::DecorationRole:
	case Qt::FontRole:
		return fileListSharedRoleData(index.column(), role, entry.path, isRepository, entry.type, row.category);
	case Qt::BackgroundRole:
		if (entry.isSubmodule && entry.contentBlocksPointer())
			return QBrush{ activeTheme().blockedRowTint() };
		return {};
	case SortRankRole:
		return fileListSortRank(entry.type, entry.isSubmodule, entry.isSubmodule && entry.contentBlocksPointer());
	case SortPathRole:
		return entry.path;
	case SortAddedRole:
	case SortRemovedRole:
		if (entry.lineCounts)
			return role == SortAddedRole ? entry.lineCounts->added : entry.lineCounts->removed;
		return {};
	case Qt::ToolTipRole:
		if (entry.isUntrackedRepository)
			return QStringLiteral("A repository this one does not track. Double-click to open it.");
		if (!entry.isSubmodule)
			return pathText(entry);
		if (entry.content == SubmoduleContent::Unknown)
			return QStringLiteral("Could not read what is inside this submodule, so its pointer cannot be committed "
				"or discarded. Double-click to open it.");
		return entry.content == SubmoduleContent::DirtyTracked
			? QStringLiteral("Commit or discard the changes inside this submodule first. Double-click to open it.")
			: QStringLiteral("Double-click to open this submodule.");
	default:
		return {};
	}
}

QVariant ChangedFilesModel::headerData(int section, Qt::Orientation orientation, int role) const
{
	return fileListHeaderData(section, orientation, role);
}

bool ChangedFilesModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
	if (role != Qt::CheckStateRole || index.column() != StateColumn)
		return false;
	setRowChecked(index.row(), value.toInt() == Qt::Checked);
	return true;
}

Qt::ItemFlags ChangedFilesModel::flags(const QModelIndex& index) const
{
	Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
	if (index.column() == StateColumn && index.isValid() && index.row() < int(_rows.size()) && isUserCheckable(index.row()))
		flags |= Qt::ItemIsUserCheckable;
	return flags;
}

QString ChangedFilesModel::stateText(const FileEntry& entry)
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

QString ChangedFilesModel::pathText(const FileEntry& entry)
{
	QString text = entry.path;
	if (!entry.oldPath.isEmpty())
		text += QStringLiteral(" (was %1)").arg(entry.oldPath);
	if (entry.isSubmodule && entry.content == SubmoduleContent::Untracked)
		text += QStringLiteral(" (untracked files inside)");
	return text;
}
