#include "changedfilesmodel.h"
#include "changedfiles.h"
#include "fileicons.h"
#include "theme.h"

#include "appdialogs/csettingsnotifier.h"
#include "theme/colorutils.h"

DISABLE_COMPILER_WARNINGS
#include <QApplication>
#include <QBrush>
#include <QFont>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <unordered_map>
#include <utility>

namespace {

QColor stateColor(const FileEntry& entry)
{
	if (!entry.isSubmodule)
		return changeTypeColor(entry.type);

	const Theme& t = activeTheme();
	return entry.contentBlocksPointer() ? t.stDeleted : t.stSubmodule;
}

} // namespace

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

ChangedFilesModel::ChangedFilesModel(ChangedFiles& files, QObject* parent) :
	QAbstractTableModel(parent),
	_files{ files }
{
	// The monospace font comes from the settings. layoutChanged, unlike dataChanged, makes the view recompute
	// its cached uniform row height, and unlike a reset keeps the selection.
	connect(&CSettingsNotifier::instance(), &CSettingsNotifier::settingsChanged, this, [this] {
		emit layoutAboutToBeChanged();
		emit layoutChanged();
	});

	// Must keep persistent indexes valid: QTreeView ignores a double-click whose pressed index was invalidated between the clicks
	connect(&_files, &ChangedFiles::rowsAboutToBeReplaced, this, [this] {
		emit layoutAboutToBeChanged();
		// After the signal: a proxy model creates its persistent indexes in response to it
		_indexesBeforeReplacement = persistentIndexList();
		_pathsBeforeReplacement.clear();
		_pathsBeforeReplacement.reserve(_indexesBeforeReplacement.size());
		for (const QModelIndex& index : std::as_const(_indexesBeforeReplacement))
			_pathsBeforeReplacement.push_back(_files.entryAt(index.row()).path);
	});
	connect(&_files, &ChangedFiles::rowsReplaced, this, [this] {
		std::unordered_map<QString, int> newRowOfPath;
		newRowOfPath.reserve(size_t(_files.rowCount()));
		for (int row = 0; row < _files.rowCount(); ++row)
			newRowOfPath.emplace(_files.entryAt(row).path, row);

		QModelIndexList newIndexes;
		newIndexes.reserve(_indexesBeforeReplacement.size());
		for (qsizetype i = 0; i < _indexesBeforeReplacement.size(); ++i)
		{
			const auto newRow = newRowOfPath.find(_pathsBeforeReplacement[i]);
			newIndexes.push_back(newRow != newRowOfPath.end() ? createIndex(newRow->second, _indexesBeforeReplacement[i].column()) : QModelIndex{});
		}
		changePersistentIndexList(_indexesBeforeReplacement, newIndexes);
		_indexesBeforeReplacement.clear();
		_pathsBeforeReplacement.clear();
		emit layoutChanged();
	});
	connect(&_files, &ChangedFiles::rowCheckChanged, this, [this](int row) {
		emit dataChanged(index(row, StateColumn), index(row, StateColumn), { Qt::CheckStateRole });
	});
}

int ChangedFilesModel::rowCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : _files.rowCount();
}

int ChangedFilesModel::columnCount(const QModelIndex& parent) const
{
	return parent.isValid() ? 0 : FileListColumnCount;
}

QVariant ChangedFilesModel::data(const QModelIndex& index, int role) const
{
	if (!index.isValid() || index.row() >= _files.rowCount())
		return {};

	const int row = index.row();
	const FileEntry& entry = _files.entryAt(row);
	const bool isRepository = entry.isSubmodule || entry.isUntrackedRepository;

	switch (role)
	{
	case Qt::DisplayRole:
		switch (index.column())
		{
		case StateColumn:   return rowStateText(entry);
		case AddedColumn:   return lineCountText(entry.lineCounts, /*added=*/true);
		case RemovedColumn: return lineCountText(entry.lineCounts, /*added=*/false);
		case PathColumn:    return rowPathText(entry);
		}
		return {};
	case Qt::CheckStateRole:
		if (index.column() == StateColumn && _files.isCheckable(row))
			return _files.isChecked(row) ? Qt::Checked : Qt::Unchecked;
		return {};
	case Qt::ForegroundRole:
		if (index.column() == StateColumn)
			return QBrush{ stateColor(entry) };
		return fileListSharedRoleData(index.column(), role, entry.path, isRepository, entry.type, _files.categoryAt(row));
	case Qt::TextAlignmentRole:
	case Qt::DecorationRole:
	case Qt::FontRole:
		return fileListSharedRoleData(index.column(), role, entry.path, isRepository, entry.type, _files.categoryAt(row));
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
			return rowPathText(entry);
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
	_files.setRowChecked(index.row(), value.toInt() == Qt::Checked);
	return true;
}

Qt::ItemFlags ChangedFilesModel::flags(const QModelIndex& index) const
{
	Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
	if (index.column() == StateColumn && index.isValid() && index.row() < _files.rowCount() && _files.isUserCheckable(index.row()))
		flags |= Qt::ItemIsUserCheckable;
	return flags;
}
