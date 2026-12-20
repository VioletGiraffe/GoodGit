#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "changedfilesmodel.h"
#include "fileicons.h"
#include "filelistview.h"
#include "settings.h"
#include "theme.h"

DISABLE_COMPILER_WARNINGS
#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QIcon>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QSettings>
RESTORE_COMPILER_WARNINGS

#include <initializer_list>

namespace {

[[nodiscard]] FileEntry fileRow(const QString& path, ChangeType type)
{
	return { .path = path, .type = type };
}

[[nodiscard]] FileEntry countedRow(const QString& path, int added, int removed)
{
	return { .path = path, .lineCounts = LineCounts{ .added = added, .removed = removed } };
}

[[nodiscard]] FileEntry blockedSubmoduleRow(const QString& path)
{
	return { .path = path, .isSubmodule = true, .content = SubmoduleContent::DirtyTracked };
}

[[nodiscard]] FileEntry movedSubmoduleRow(const QString& path)
{
	return { .path = path, .isSubmodule = true, .pointerMoved = true };
}

[[nodiscard]] FileEntry untrackedRepositoryRow(const QString& path)
{
	return { .path = path, .type = ChangeType::Untracked, .isUntrackedRepository = true };
}

// The paths in the order the view shows them
[[nodiscard]] QStringList shownPaths(const FileListView& view)
{
	const QAbstractItemModel* shown = view.model();
	QStringList paths;
	for (int row = 0; row < shown->rowCount(); ++row)
		paths.push_back(shown->index(row, PathColumn).data(SortPathRole).toString());
	return paths;
}

[[nodiscard]] qint64 decorationKey(const QAbstractItemModel& model, int row, int column)
{
	return qvariant_cast<QIcon>(model.index(row, column).data(Qt::DecorationRole)).cacheKey();
}

void sendMouseEvent(FileListView& view, QEvent::Type type, const QPoint& viewportPos)
{
	const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
	QMouseEvent event{ type, viewportPos, view.viewport()->mapToGlobal(viewportPos), Qt::LeftButton, held, Qt::NoModifier };
	QApplication::sendEvent(view.viewport(), &event);
}

void sendFirstClick(FileListView& view, const QPoint& viewportPos)
{
	sendMouseEvent(view, QEvent::MouseButtonPress, viewportPos);
	sendMouseEvent(view, QEvent::MouseButtonRelease, viewportPos);
}

void sendSecondClick(FileListView& view, const QPoint& viewportPos)
{
	sendMouseEvent(view, QEvent::MouseButtonDblClick, viewportPos);
	sendMouseEvent(view, QEvent::MouseButtonRelease, viewportPos);
}

// Laid out and receiving mouse events, with no window on screen
void showOffScreen(FileListView& view)
{
	view.setAttribute(Qt::WA_DontShowOnScreen);
	view.resize(600, 300);
	view.show();
}

[[nodiscard]] QPoint centerOfShownRow(const FileListView& view, int shownRow)
{
	return view.visualRect(view.model()->index(shownRow, PathColumn)).center();
}

} // namespace

TEST_CASE("Status order: blocked submodules / tracked submodules / tracked files / everything untracked", "[filelist]")
{
	ChangedFilesModel model;
	// The paths sort against the expected order, so only the status rank can produce it
	model.setEntries({
		untrackedRepositoryRow(QStringLiteral("a-repo")),
		fileRow(QStringLiteral("b.txt"), ChangeType::Untracked),
		movedSubmoduleRow(QStringLiteral("y-sub")),
		fileRow(QStringLiteral("d.txt"), ChangeType::Deleted),
		fileRow(QStringLiteral("e.txt"), ChangeType::Modified),
		fileRow(QStringLiteral("f.txt"), ChangeType::Conflicted),
		blockedSubmoduleRow(QStringLiteral("z-blocked")),
	}, /*mergeMode=*/false);

	FileListView view;
	view.setModel(&model);

	const QStringList expected{ QStringLiteral("z-blocked"), QStringLiteral("y-sub"), QStringLiteral("f.txt"), QStringLiteral("e.txt"),
		QStringLiteral("d.txt"), QStringLiteral("a-repo"), QStringLiteral("b.txt") };
	CHECK(shownPaths(view) == expected);
}

TEST_CASE("Line count order: largest first on the first click and ties by path; rows without counts last in either order", "[filelist]")
{
	ChangedFilesModel model;
	// One count-less row sorts first by path and one last, so only the count-less rule can put both at the end
	model.setEntries({
		countedRow(QStringLiteral("a.txt"), 5, 1),
		countedRow(QStringLiteral("b.txt"), 20, 0),
		countedRow(QStringLiteral("c.txt"), 5, 9),
		fileRow(QStringLiteral("0-untracked.txt"), ChangeType::Untracked),
		fileRow(QStringLiteral("z-binary.bin"), ChangeType::Modified),
	}, /*mergeMode=*/false);

	FileListView view;
	view.setModel(&model);

	CHECK(model.headerData(AddedColumn, Qt::Horizontal, Qt::InitialSortOrderRole).toInt() == Qt::DescendingOrder);
	CHECK(model.headerData(RemovedColumn, Qt::Horizontal, Qt::InitialSortOrderRole).toInt() == Qt::DescendingOrder);

	view.sortByColumn(AddedColumn, Qt::DescendingOrder);
	CHECK(shownPaths(view) == QStringList{ QStringLiteral("b.txt"), QStringLiteral("c.txt"), QStringLiteral("a.txt"),
		QStringLiteral("z-binary.bin"), QStringLiteral("0-untracked.txt") });

	view.sortByColumn(AddedColumn, Qt::AscendingOrder);
	CHECK(shownPaths(view) == QStringList{ QStringLiteral("a.txt"), QStringLiteral("c.txt"), QStringLiteral("b.txt"),
		QStringLiteral("0-untracked.txt"), QStringLiteral("z-binary.bin") });

	view.sortByColumn(RemovedColumn, Qt::DescendingOrder);
	CHECK(shownPaths(view) == QStringList{ QStringLiteral("c.txt"), QStringLiteral("a.txt"), QStringLiteral("b.txt"),
		QStringLiteral("z-binary.bin"), QStringLiteral("0-untracked.txt") });
}

TEST_CASE("A non-code file's line counts are faded; a code file's keep the count colors", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ countedRow(QStringLiteral("src/a.cpp"), 1, 1), countedRow(QStringLiteral("tests/a_tests.cpp"), 1, 1) }, /*mergeMode=*/false);

	const auto foreground = [&model](int row, int column) { return qvariant_cast<QBrush>(model.index(row, column).data(Qt::ForegroundRole)).color(); };
	for (const int column : { AddedColumn, RemovedColumn })
	{
		const QColor countColor = lineCountColor(column == AddedColumn);
		CHECK(foreground(0, column) == countColor);
		CHECK(foreground(1, column) != countColor);
	}
	// The path keeps the default color either way
	CHECK_FALSE(model.index(1, PathColumn).data(Qt::ForegroundRole).isValid());
}

TEST_CASE("An untracked repository row cannot be checked and shows the folder glyph beside its path", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ untrackedRepositoryRow(QStringLiteral("nested")), fileRow(QStringLiteral("new.txt"), ChangeType::Untracked) },
		/*mergeMode=*/false);
	constexpr int repositoryRow = 0, fileRowIndex = 1;

	CHECK(model.index(repositoryRow, StateColumn).data(Qt::DisplayRole).toString() == QStringLiteral("Untracked repository"));
	CHECK_FALSE(model.index(repositoryRow, StateColumn).data(Qt::CheckStateRole).isValid());
	CHECK_FALSE(model.isUserCheckable(repositoryRow));
	CHECK(model.checkableCount() == 1);

	model.setAllChecked(true);
	CHECK_FALSE(model.isChecked(repositoryRow));
	CHECK(model.checkedUntrackedPaths() == QStringList{ QStringLiteral("new.txt") });

	CHECK(decorationKey(model, repositoryRow, PathColumn) == submoduleIcon().cacheKey());
	CHECK(decorationKey(model, fileRowIndex, PathColumn) == fileTypeIcon(QStringLiteral("new.txt")).cacheKey());
	CHECK(model.index(fileRowIndex, StateColumn).data(Qt::DecorationRole).isNull());
}

TEST_CASE("Merge mode forces the tracked rows on and leaves an untracked repository unchecked", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("merged.txt"), ChangeType::Modified), untrackedRepositoryRow(QStringLiteral("nested")) },
		/*mergeMode=*/true);

	CHECK(model.isChecked(0));
	CHECK_FALSE(model.isUserCheckable(0));
	CHECK_FALSE(model.isChecked(1));
	CHECK_FALSE(model.index(1, StateColumn).data(Qt::CheckStateRole).isValid());
}

TEST_CASE("Becoming Added checks the row; unchecking it afterwards survives the next refresh", "[filelist]")
{
	const std::vector<FileEntry> added{ fileRow(QStringLiteral("new.txt"), ChangeType::Added) };

	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("new.txt"), ChangeType::Untracked) }, /*mergeMode=*/false);
	model.setRowChecked(0, false); // whatever the new-row setting made it

	model.setEntries(added, /*mergeMode=*/false);
	CHECK(model.isChecked(0));

	model.setRowChecked(0, false);
	model.setEntries(added, /*mergeMode=*/false);
	CHECK_FALSE(model.isChecked(0)); // Added at the previous refresh too, so the unchecking was a choice
}

TEST_CASE("A refresh carries persistent indexes to their rows by path and invalidates those of removed rows", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("a.txt"), ChangeType::Modified), fileRow(QStringLiteral("b.txt"), ChangeType::Modified),
		fileRow(QStringLiteral("c.txt"), ChangeType::Modified) }, /*mergeMode=*/false);

	const QPersistentModelIndex kept{ model.index(1, PathColumn) };
	const QPersistentModelIndex removed{ model.index(2, StateColumn) };

	model.setEntries({ fileRow(QStringLiteral("new.txt"), ChangeType::Modified), fileRow(QStringLiteral("a.txt"), ChangeType::Modified),
		fileRow(QStringLiteral("b.txt"), ChangeType::Deleted) }, /*mergeMode=*/false);

	REQUIRE(kept.isValid());
	CHECK(kept.row() == 2);
	CHECK(kept.column() == PathColumn);
	CHECK(model.entryAt(kept.row()).type == ChangeType::Deleted);
	CHECK_FALSE(removed.isValid());
}

TEST_CASE("The shown order and the selection follow a refresh that adds and removes rows", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("c.txt"), ChangeType::Modified), fileRow(QStringLiteral("a.txt"), ChangeType::Modified) },
		/*mergeMode=*/false);
	FileListView view;
	view.setModel(&model);
	view.setCurrentIndex(view.model()->index(1, PathColumn)); // c.txt

	model.setEntries({ fileRow(QStringLiteral("d.txt"), ChangeType::Modified), fileRow(QStringLiteral("c.txt"), ChangeType::Modified),
		fileRow(QStringLiteral("b.txt"), ChangeType::Modified) }, /*mergeMode=*/false);

	CHECK(shownPaths(view) == QStringList{ QStringLiteral("b.txt"), QStringLiteral("c.txt"), QStringLiteral("d.txt") });
	REQUIRE(view.currentSourceIndex().isValid());
	CHECK(model.entryAt(view.currentSourceIndex().row()).path == QStringLiteral("c.txt"));
	const QModelIndexList selectedRows = view.selectedSourceRows();
	REQUIRE(selectedRows.size() == 1);
	CHECK(model.entryAt(selectedRows.front().row()).path == QStringLiteral("c.txt"));
}

TEST_CASE("Reapplying the selection leaves a row that is already current at its column", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("a.txt"), ChangeType::Modified), fileRow(QStringLiteral("b.txt"), ChangeType::Modified) },
		/*mergeMode=*/false);
	FileListView view;
	view.setModel(&model);
	view.setCurrentIndex(view.model()->index(1, PathColumn));

	const int currentRow = view.currentSourceIndex().row();
	view.setSelectedSourceRows({ currentRow }, currentRow);

	CHECK(view.currentIndex().column() == PathColumn);
	CHECK(view.selectedSourceRows().size() == 1);
}

TEST_CASE("A double-click with a refresh between its clicks activates the row", "[filelist]")
{
	const std::vector<FileEntry> entries{ fileRow(QStringLiteral("a.txt"), ChangeType::Modified), movedSubmoduleRow(QStringLiteral("sub")) };
	ChangedFilesModel model;
	model.setEntries(entries, /*mergeMode=*/false);
	FileListView view;
	view.setModel(&model);
	showOffScreen(view);

	QStringList activatedPaths;
	QObject::connect(&view, &FileListView::rowActivated, &view,
		[&](const QModelIndex& sourceIndex) { activatedPaths.push_back(model.entryAt(sourceIndex.row()).path); });

	const QPoint submoduleRow = centerOfShownRow(view, 0); // submodules sort before files
	sendFirstClick(view, submoduleRow);
	model.setEntries(entries, /*mergeMode=*/false);
	sendSecondClick(view, submoduleRow);

	CHECK(activatedPaths == QStringList{ QStringLiteral("sub") });
}

TEST_CASE("A double-click activates nothing when a refresh moved another row under the cursor", "[filelist]")
{
	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("a.txt"), ChangeType::Modified), fileRow(QStringLiteral("m.txt"), ChangeType::Modified) },
		/*mergeMode=*/false);
	FileListView view;
	view.setModel(&model);
	showOffScreen(view);

	QStringList activatedPaths;
	QObject::connect(&view, &FileListView::rowActivated, &view,
		[&](const QModelIndex& sourceIndex) { activatedPaths.push_back(model.entryAt(sourceIndex.row()).path); });

	const QPoint secondRow = centerOfShownRow(view, 1);
	sendFirstClick(view, secondRow);
	model.setEntries({ fileRow(QStringLiteral("a.txt"), ChangeType::Modified), fileRow(QStringLiteral("b.txt"), ChangeType::Modified),
		fileRow(QStringLiteral("m.txt"), ChangeType::Modified) }, /*mergeMode=*/false);
	sendSecondClick(view, secondRow);

	CHECK(activatedPaths.isEmpty());
}

TEST_CASE("A row first seen as Added is checked even where new rows start unchecked", "[filelist]")
{
	QSettings settings;
	const QVariant previousPolicy = settings.value(Settings::NewRowCheckPolicyKey);
	settings.setValue(Settings::NewRowCheckPolicyKey, QLatin1String(Settings::NewRowCheckPolicyNone));

	ChangedFilesModel model;
	model.setEntries({ fileRow(QStringLiteral("added.txt"), ChangeType::Added), fileRow(QStringLiteral("edited.txt"), ChangeType::Modified) },
		/*mergeMode=*/false);

	CHECK(model.isChecked(0));
	CHECK_FALSE(model.isChecked(1));

	if (previousPolicy.isValid())
		settings.setValue(Settings::NewRowCheckPolicyKey, previousPolicy);
	else
		settings.remove(Settings::NewRowCheckPolicyKey);
}
