#include "rowdiffs.h"
#include "diffdisplay.h"
#include "repository.h"
#include "settings.h"

#include "hash/wheathash.hpp"
#include "string/stringutils.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QFile>
#include <QFileInfo>
RESTORE_COMPILER_WARNINGS

#include <expected>
#include <utility>

namespace {

// Empty where the path is not a file on disk: a deleted entry, or a submodule's own directory
QString workingTreeSizeLabel(const QString& absolutePath)
{
	const QFileInfo info{ absolutePath };
	return info.isFile() ? formattedFileSize(info.size()) : QString{};
}

// The tag of every diff shown
QString workingTreeTag()
{
	return RowDiffs::tr("HEAD %1 working tree").arg(QChar(0x2192));
}

} // namespace

RowDiffs::RowDiffs(std::shared_ptr<Repository> repo, DiffDisplay& display, QString openNestedRepositoryHint) :
	_repo{ std::move(repo) },
	_display{ display },
	_openNestedRepositoryHint{ std::move(openNestedRepositoryHint) }
{
}

void RowDiffs::showRow(const std::optional<FileEntry>& row)
{
	_row = row;
	showCurrentRow();
}

void RowDiffs::readChangeSet()
{
	QStringList changedPaths;
	for (const FileEntry& file : _repo->files())
		changedPaths.push_back(file.path);

	// Cancelled, or refreshes in quick succession would leave the set built by whichever finished last.
	// Not reset: an unchanged diff keeps the set.
	_changeSetQuery.cancel();
	_changeSetPending = true;
	_changeSetQuery = _repo->workingTreeDiff(Settings::MaxChangeSetDiffBytes, this, [this, changedPaths](std::expected<QByteArray, QString> diff) {
		_changeSetPending = false;
		emit changeSetRead(changedPaths, diff ? *diff : QByteArray{});

		const uint64_t diffHash = diff ? wheathash64(diff->constData(), uint64_t(diff->size())) : 0;
		const bool diffUnchanged = diff && _changeSet && diffHash == _changeSetHash;
		if (!diffUnchanged)
		{
			_changeSet.reset();
			if (diff)
			{
				_changeSet.emplace(QString::fromUtf8(*diff));
				_changeSetHash = diffHash;
			}
		}

		if (!_rowAwaitsChangeSet)
			return;
		// Text still shown is the waiting row's own, from the same bytes
		if (diffUnchanged && _display.topLine())
			_rowAwaitsChangeSet = false;
		else
			showCurrentRow();
	});
}

void RowDiffs::showCurrentRow()
{
	_diffQuery.cancel();
	_rowAwaitsChangeSet = false;

	// Every change of row passes through here, so text still shown is the last shown row's
	if (const std::optional<int> topLine = _display.topLine())
		_lastShownRow.topLine = *topLine;

	if (!_row)
	{
		_display.showMessage({}, {});
		return;
	}

	const FileEntry& entry = *_row;
	// A refresh shows the same row again: its text stays up until replaced, at the reader's place
	const bool sameRowShown = entry.path == _lastShownRow.path && _display.topLine();
	if (entry.path != _lastShownRow.path)
		_lastShownRow = { entry.path };

	if (entry.isSubmodule)
	{
		if (!entry.pointerMoved)
		{
			_display.showMessage({ entry.path, tr("submodule") }, tr("The submodule pointer has not moved, but there are uncommitted changes inside the submodule.\n%1").arg(_openNestedRepositoryHint));
			return;
		}
		const DiffDisplay::ItemInfo info{ entry.path, tr("new commits") };
		_display.showMessage(info, tr("Loading..."));
		_diffQuery = _repo->submodulePointerLog(entry.path, this, [this, info](std::expected<QString, QString> log) {
			_display.showMessage(info, log ? tr("New commits in the submodule:\n\n") + *log : log.error());
		});
		return;
	}

	if (entry.isUntrackedRepository)
	{
		_display.showMessage({ entry.path, tr("repository") }, tr("An untracked repository inside this one.\n%1").arg(_openNestedRepositoryHint));
		return;
	}
	if (entry.type == ChangeType::Untracked)
	{
		showFileContents(entry);
		return;
	}

	const DiffDisplay::ItemInfo info{ entry.path, workingTreeTag(), workingTreeSizeLabel(absolutePath(entry)) };
	const QString noContentText = tr("No content changes (only the mode or the line endings differ, or the file matches HEAD).");
	if (!sameRowShown)
		_display.showMessage(info, tr("Loading..."));

	if (_changeSetPending) // the set from before the refresh is still held, possibly stale
	{
		_rowAwaitsChangeSet = true;
		return;
	}
	if (const std::optional<int> section = _changeSet ? _changeSet->fileIndex(entry.path) : std::nullopt)
	{
		_display.showSection(info, *_changeSet, *section, Settings::maxShownDiffBytes(), noContentText);
		_display.scrollLineToTop(_lastShownRow.topLine);
		return;
	}

	_diffQuery = _repo->diffFile(entry, Settings::maxShownDiffBytes(), this, [this, info, noContentText](std::expected<QByteArray, QString> diff) {
		if (!diff)
			_display.showMessage(info, diff.error()); // an oversize diff fails here, never held whole
		else if (diff->isEmpty())
			_display.showMessage(info, noContentText);
		else
		{
			if (const std::optional<int> topLine = _display.topLine())
				_lastShownRow.topLine = *topLine; // scrolled while the query ran
			_display.showDiff(info, QString::fromUtf8(*diff));
			_display.scrollLineToTop(_lastShownRow.topLine);
		}
	});
}

void RowDiffs::showFileContents(const FileEntry& entry)
{
	const QString path = absolutePath(entry);
	QFile file{ path };
	const qint64 sizeBytes = file.size();
	const DiffDisplay::ItemInfo info{ entry.path, tr("new file"), formattedFileSize(sizeBytes) };
	if (sizeBytes > Settings::maxShownDiffBytes())
	{
		_display.showMessage(info, tr("The file is too large to display (%1).").arg(formattedFileSize(sizeBytes)));
		return;
	}
	if (!file.open(QIODevice::ReadOnly))
	{
		_display.showMessage(info, tr("Could not read '%1'.").arg(QDir::toNativeSeparators(path)));
		return;
	}
	const QByteArray contents = file.readAll();
	if (contents.isEmpty())
	{
		_display.showMessage(info, tr("The file is empty."));
		return;
	}
	const std::optional<QString> text = decodedAsText(contents);
	if (!text)
	{
		_display.showMessage(info, tr("Binary file (%1).").arg(formattedFileSize(sizeBytes)));
		return;
	}

	_display.showFileText(info, *text);
	_display.scrollLineToTop(_lastShownRow.topLine);
}

QString RowDiffs::absolutePath(const FileEntry& entry) const
{
	return QDir{ _repo->path() }.filePath(entry.path);
}
