#pragma once

#include "pathcategory.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QAbstractTableModel>
#include <QColor>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

class ChangedFiles;

// Shared with the history window's file list, so a row looks the same in both
[[nodiscard]] QColor changeTypeColor(ChangeType type);
// For the two line-count columns
[[nodiscard]] QColor lineCountColor(bool added);

// Rich text for a line total, colored as the count columns: "+A -R", then "(code +a -r)" when some lines are not code.
// Empty when the totals are.
[[nodiscard]] QString lineTotalsRichText(const CategorizedLineTotals& totals);
// `description` says which files the total covers; one "Category: +a -r" line per category with changed lines follows it
[[nodiscard]] QString lineTotalsToolTip(const QString& description, const CategorizedLineTotals& totals);

// The layout of both file lists: checkbox + icon + state text, lines added, lines removed, path.
// The counts take a column each so that a data role can color them.
enum FileListColumn { StateColumn = 0, AddedColumn, RemovedColumn, PathColumn, FileListColumnCount };

// The sort keys, each a property of the row rather than of one column: the sort proxy orders by these,
// not by the text the columns show. The count keys are empty for a row without counts.
enum FileListRole { SortRankRole = Qt::UserRole, SortPathRole, SortAddedRole, SortRemovedRole };

// The headings both lists show, so their columns read the same
[[nodiscard]] QVariant fileListHeaderData(int section, Qt::Orientation orientation, int role);

// The roles both lists answer identically: alignment, the path's icon, count-column colors (faded for a non-code file), fonts.
// Empty where the model answers for itself (the state-column foreground differs between them).
// `isRepository`: the row is a nested repository, shown with the folder glyph instead of a file type icon.
[[nodiscard]] QVariant fileListSharedRoleData(int column, int role, const QString& path, bool isRepository, ChangeType type, PathCategory category);

// A ChangedFiles as the checkable file list. A replacement of its rows carries persistent indexes over by path.
// Row styling comes from the theme via item data roles; FileListDelegate paints what roles cannot express.
class ChangedFilesModel final : public QAbstractTableModel
{
public:
	// `files` must outlive the model
	explicit ChangedFilesModel(ChangedFiles& files, QObject* parent = nullptr);

	int rowCount(const QModelIndex& parent = {}) const override;
	int columnCount(const QModelIndex& parent = {}) const override;
	QVariant data(const QModelIndex& index, int role) const override;
	QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
	bool setData(const QModelIndex& index, const QVariant& value, int role) override;
	Qt::ItemFlags flags(const QModelIndex& index) const override;

private:
	ChangedFiles& _files;
	// While the rows are being replaced: the persistent indexes, and the path each one was on
	QModelIndexList _indexesBeforeReplacement;
	QStringList _pathsBeforeReplacement;
};
