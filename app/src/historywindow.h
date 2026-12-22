#pragma once

#include "dialogprompts.h"
#include "diffpane.h"
#include "historymodels.h"
#include "pushflow.h"
#include "repository.h"
#include "unifieddiff.h"
#include "windowactivity.h"

DISABLE_COMPILER_WARNINGS
#include <QMainWindow>
RESTORE_COMPILER_WARNINGS

#include <memory>
#include <vector>

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QTimer;
class QTreeView;
class CLabelElided;
class FileListView;
class PushPane;

// What a reveal does where the listing does not hold the commit
enum class RevealMiss
{
	Report,    // name it in the count label
	ReloadOnce // re-run the log query first, for a caller that knows the commit exists
};

// The commit history of one repository. Its writes are a checkout and a push up to a commit.
// Holds the shared Repository: a submodule's history opens without a CommitWindow on that submodule.
// Reads what it shows from its own queries, never from the state: without a CommitWindow nothing refreshes it.
// Reloads after its own checkout and push, and when its repository's state directory changes (RefreshScheduler).
// Every query is scoped to this window, so closing it drops the pending ones.
// Parentless: it takes its own taskbar entry and outlives the window that opened it.
class HistoryWindow final : public QMainWindow
{
public:
	explicit HistoryWindow(const RepositoryLocation& location);
	// The commits touching any of these repo-relative files and directories. A single file is traced across renames.
	// Never deduplicated: two views of one file's history may be wanted side by side.
	HistoryWindow(const RepositoryLocation& location, const QStringList& paths);

	[[nodiscard]] const QString& repositoryPath() const { return _repo->path(); }
	// The repo-relative paths whose history this lists; empty in a whole-repository history
	[[nodiscard]] const QStringList& paths() const { return _query.paths; }

	// Selects the commit and scrolls it into view once the listing is in.
	// A commit the listing does not hold (reachable from no ref, or older than the limit) is named in the
	// count label instead, and a selection already made stands.
	// ReloadOnce applies only where the listing predates the call: one still loading is already current.
	void revealCommit(const QString& sha, RevealMiss onMiss = RevealMiss::Report);

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;
	void showEvent(QShowEvent* event) override;
	void closeEvent(QCloseEvent* event) override;

private:
	void buildUi();

	// Re-runs the log query from scratch, returning to the commit the view was on
	void reload();
	// Re-reads which commits are unpushed, leaving the list and the selection alone
	void refreshUnpushedMarks();
	// Re-reads the branches the checkout menu and the branch selector offer
	void refreshBranchTips();
	// Re-fills the branch selector from _branchTips, keeping the selection. One whose branch is gone falls back to
	// the checkout and reloads.
	void rebuildScopeBox();
	// The selector's row for a scope; -1 where none
	[[nodiscard]] int scopeRow(Repository::LogQuery::Scope scope, const QString& tip) const;
	// Sets the walk's scope, in the selector too, and reloads
	void setScope(Repository::LogQuery::Scope scope, const QString& tip);
	void onScopeChosen(int row);

	// Re-reads which commit the working tree is on, for the diagram's current-commit ring and the history
	// drawn above it
	void refreshCurrentCommitMark();
	// Re-reads the unpushed marks, and reloads if the history fingerprint moved since the listing shown was read
	void reloadIfHistoryChanged();
	void applySearch();
	void updateCountLabel();
	void showPickaxePopup();
	void runPickaxe(const QString& text, bool ignoreCase);
	void startPickaxeQuery();
	void showCommitContextMenu(const QPoint& pos);
	// Each way HEAD can be put on `commit`: a branch there, a new one tracking a remote-tracking branch there, the
	// commit itself. Absent where there is none; disabled while a write or an operation is in progress.
	void addCheckoutMenu(QMenu& menu, const CommitRecord& commit);
	// Unconfirmed: the tool refuses before anything moves where an uncommitted change would be overwritten, and the
	// refusal is reported. Runs under this window's hold of the write lock.
	void checkOut(const CheckoutTarget& target);
	// Publishes `sha` and the unpushed commits before it, through this window's push pane
	void pushUpTo(const QString& sha);
	void showFileContextMenu(const QPoint& pos);
	void openPathHistory(const QStringList& paths);
	// One file's content as of one commit, in a separate window
	void openFileViewer(const QString& sha, const QString& repoRelativePath);
	// The same content, written to a file the user picks; the whole file is held in memory until written
	void saveFileRevisionAs(const QString& sha, const QString& repoRelativePath);
	// A submodule row opens its own repository's history at the commit the pointer names; a file row opens
	// the viewer, on the parent commit where Shift is held
	void onFileRowActivated(const QModelIndex& sourceIndex, Qt::KeyboardModifiers modifiers);
	// Absent when the index is not a row of the listing shown
	[[nodiscard]] std::optional<CommitFileChange> fileEntryAt(const QModelIndex& sourceIndex) const;
	// The commit whose files are listed; absent while none is selected
	[[nodiscard]] std::optional<CommitRecord> currentCommit() const;
	// Its sha, empty while no row is current. Not the model's current sha, which is the checked-out commit.
	[[nodiscard]] QString selectedSha() const;
	void openSubmoduleHistory(const CommitFileChange& entry);
	// The same walk at the full _query.maxCommits, extending the shown batch in place: a cold open's second
	// phase, and every Load more
	void loadRemainingCommits();
	// Selects the commit revealCommit() asked for, the one a reload replaced, or the newest row
	void selectLoadedCommit();
	void selectAndCenterRow(int row);
	void showFilesForCurrentCommit();
	void showDiffForCurrentFile();
	// Hidden while the body is empty; sized to its lines up to a cap
	void showCommitBody(const QString& body);

private:
	const std::shared_ptr<Repository> _repo;
	WindowActivity _activity{ *this };
	DialogPrompts _prompts{ this };
	// After _repo: its subscription must end before the repository does. After _activity, which it reads.
	std::unique_ptr<RefreshScheduler> _refreshScheduler;
	CommitLogModel _logModel;
	CommitFilesModel _filesModel;

	// Load more doubles maxCommits and re-runs the whole query: the walk cannot be resumed from a cursor
	// (doc/ARCHITECTURE.md). The paths are fixed at construction; the content search is not.
	Repository::LogQuery _query;
	bool _cascaded = false; // the placement runs once, on the show that restores the stored geometry
	bool _logCapped = false; // the last query returned its full limit, so older commits exist unread
	bool _logLoaded = false; // the marks query can land first, and its counts mean nothing until this
	// The full-limit walk of a cold open is still running: a reveal miss waits for it instead of re-walking,
	// and the count label says more is coming
	bool _fullLoadPending = false;
	// The commit the next finished listing should land on; cleared once it has, so a later reload or Load
	// more does not land on it again
	QString _revealSha;
	// The commit the view returns to once a reload's listing lands, so a refresh does not move the reader.
	// A reveal outranks it.
	QString _reselectSha;
	// Downgraded to Report once the retry is spent, so a reveal re-runs the query at most once
	RevealMiss _revealOnMiss = RevealMiss::Report;
	// The reveal the finished listing could not satisfy, for the count label to name. Dropped as soon as the
	// listing it was decided against changes: a reload, or a deeper walk
	QString _missedRevealSha;

	QSplitter* _splitter = nullptr;       // log above, the commit's detail below
	QSplitter* _detailSplitter = nullptr; // file list beside the diff
	QFrame* _bodyPane = nullptr;          // above _detailSplitter, hidden while the selected commit has no body
	QPlainTextEdit* _bodyView = nullptr;
	QTreeView* _logView = nullptr;
	FileListView* _filesView = nullptr;
	QComboBox* _scopeBox = nullptr; // whose history is walked: _query.scope
	CLabelElided* _pathsLabel = nullptr; // shown only in a path history
	QLabel* _countLabel = nullptr;
	QLineEdit* _searchEdit = nullptr;
	QTimer* _searchDebounce = nullptr; // batches keystrokes before applySearch
	QPushButton* _pickaxeButton = nullptr;
	QFrame* _pickaxePopup = nullptr; // built on first use; Qt::Popup, so a click outside dismisses it
	QLineEdit* _pickaxeEdit = nullptr;
	QCheckBox* _pickaxeIgnoreCaseBox = nullptr;
	QLabel* _fileCountLabel = nullptr;
	QLabel* _lineTotalsLabel = nullptr;
	QPushButton* _loadMoreButton = nullptr;
	DiffPane* _diffPane = nullptr;
	PushPane* _pushPane = nullptr;
	std::unique_ptr<PushFlow> _pushFlow; // writes to _pushPane's log

	Vcs::Query _logQuery;
	// Repository::historyFingerprint() as of the listing shown; empty where it could not be read
	QString _listedFingerprint;
	Vcs::Query _listedFingerprintQuery;
	Vcs::Query _fingerprintCheckQuery; // reloadIfHistoryChanged()'s
	Vcs::Query _pickaxeQuery;
	Vcs::Query _unpushedQuery;
	Vcs::Query _currentCommitQuery;
	std::vector<BranchTip> _branchTips; // empty until the query answers, and where it failed
	Vcs::Query _branchTipsQuery;
	Vcs::Query _filesQuery;
	Vcs::Query _fileCountsQuery;
	Vcs::Query _diffQuery;
	Vcs::Query _sizeQuery;
	// The current commit's whole diff: a file's diff is cut out of it, and a block moved between files is
	// found across it. Absent where the query failed or the diff passed its cap; a file is then diffed on its own.
	std::optional<ChangeSetDiff> _changeSet;
	Vcs::Query _changeSetQuery;
	bool _changeSetPending = false; // the query is out: a file waits for it instead of being diffed on its own
	bool _fileAwaitsChangeSet = false; // the file shown is waiting, so the set's arrival shows it

	// The file whose diff the pane showed last: a commit whose files are listed again returns to it
	struct ShownFile
	{
		QString sha;
		QString path;
		int topLine = 0; // of its diff, as the pane left it
	};
	ShownFile _lastShownFile;

	// What the pane's header states about the file being shown. A member rather than a value each callback
	// carries: the size arrives on its own query, and the diff must not restate a header without it.
	DiffPane::ItemInfo _currentItem;
};

// This repository's whole history, in the window already showing it or a new one, raised and activated
HistoryWindow* showRepositoryHistory(const RepositoryLocation& location);
