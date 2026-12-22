#pragma once

#include "unifieddiff.h"
#include "vcsprocess.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <memory>
#include <optional>

class DiffDisplay;
class Repository;

// What a commit view's diff display shows for the row its file list is on: the row's section of the working tree's
// whole diff, the row's own diff where that set does not hold it, a new file's contents, or a sentence about a row
// that has neither.
class RowDiffs final : public QObject
{
	Q_OBJECT

public:
	// `display` must outlive this object.
	// `openNestedRepositoryHint`: CommitHints::openNestedRepository
	RowDiffs(std::shared_ptr<Repository> repo, DiffDisplay& display, QString openNestedRepositoryHint);

	// The row the view's file list is on, or none.
	// Called on every change of it, and after every refresh even where it did not move: the list may have emptied,
	// or the content changed underneath.
	// A row shown again keeps its text up until the new one replaces it, at the line the reader left it on.
	void showRow(const std::optional<FileEntry>& row);

	// Starts reading the working tree's whole diff, in place of any read still running.
	// Only called by CommitSession, from each refresh: after the repository's rows are replaced, and before the
	// front end shows its row again, so that row waits for this set.
	void readChangeSet();

signals:
	// The working tree's whole diff was read: what a message editor completes from.
	// `diff` is empty where the query failed or the diff passed its cap.
	void changeSetRead(const QStringList& changedPaths, const QByteArray& diff);

private:
	void showCurrentRow();
	// For an untracked file, which has no diff: the display shows the file itself
	void showFileContents(const FileEntry& entry);
	[[nodiscard]] QString absolutePath(const FileEntry& entry) const;

private:
	const std::shared_ptr<Repository> _repo;
	DiffDisplay& _display;
	const QString _openNestedRepositoryHint;

	std::optional<FileEntry> _row; // as showRow() gave it
	Vcs::Query _diffQuery; // whatever fills the display: a file's diff, or a submodule's incoming commits
	// The row whose text the display showed last: a refresh showing it again returns to the same place
	struct ShownRow
	{
		QString path;
		int topLine = 0; // of its text, as the display left it
	};
	ShownRow _lastShownRow;
	// The working tree's whole diff, once per refresh: a row's diff is cut out of it, and a block moved between
	// files is found across it. Absent where the query failed or the diff passed its cap; a row is then diffed on
	// its own.
	std::optional<ChangeSetDiff> _changeSet;
	uint64_t _changeSetHash = 0; // of the bytes _changeSet was built from
	Vcs::Query _changeSetQuery;
	// The query is out: a row waits for it instead of being diffed on its own. The set is the previous
	// refresh's meanwhile, so nothing reads it.
	bool _changeSetPending = false;
	bool _rowAwaitsChangeSet = false; // the row shown is waiting, so the set's arrival shows it
};
