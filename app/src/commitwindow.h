#pragma once

#include "changedfiles.h"
#include "changedfilesmodel.h"
#include "dialogprompts.h"
#include "pushflow.h"
#include "repository.h"
#include "unifieddiff.h"
#include "windowactivity.h"

DISABLE_COMPILER_WARNINGS
#include <QElapsedTimer>
#include <QMainWindow>
#include <QPointer>
#include <QSet>
RESTORE_COMPILER_WARNINGS

#include <memory>

class QAction;
class QCheckBox;
class QLabel;
class QPushButton;
class QSplitter;
class DiffPane;
class FileListView;
class IncomingChangesDialog;
class MessageEdit;
class PushPane;
class CLabelElided;

// One window = one repository. Submodule and untracked repository rows open another instance of this window.
class CommitWindow final : public QMainWindow
{
public:
	explicit CommitWindow(const RepositoryLocation& location);

	[[nodiscard]] const QString& repositoryPath() const;

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;
	void changeEvent(QEvent* event) override;
	void closeEvent(QCloseEvent* event) override;

private:
	void buildUi();
	void buildMenuBar();
	// Each returns the widget it built, its child widgets connected
	[[nodiscard]] QWidget* buildLeftPane();
	[[nodiscard]] QWidget* buildRepoBar();
	[[nodiscard]] QWidget* buildDetachedStrip();
	[[nodiscard]] QWidget* buildCounterBar();
	[[nodiscard]] QWidget* buildMessageHeader();
	[[nodiscard]] QWidget* buildMessageArea();
	[[nodiscard]] QWidget* buildRightPane();
	// Returns the action that shows and hides the dock
	[[nodiscard]] QAction* buildRecentRepositoriesDock();
	void installShortcuts();

	void onRefreshed();
	// The left pane's preferred width, capped, taken by widening the window rather than out of the diff pane.
	// Called from the first refresh: only by then do the header labels carry the text their bar sizes to.
	void applyDefaultWindowSize();
	void updateHeader();
	void updateStrips();
	void updateControlStates();
	// The subject a commit is named by in the UI: a commit made with an empty message has none
	[[nodiscard]] static QString subjectOrPlaceholder(const QString& subject);

	// The message a window closes on outlives it, keyed by the repository and the commit it was written against
	void saveDraftMessage();
	void restoreDraftIfParentUnchanged();

	// The completion for a mutation with no follow-up work: ends the mutation, `errorTitle` on failure, refresh
	[[nodiscard]] Vcs::Answer<void> mutationDone(const QString& errorTitle);
	// False while a mutation is in flight, and while the rows are only the last state that could be read
	[[nodiscard]] bool canActOnList() const;

	using StateStamp = Repository::StateStamp;

	void startCommit(bool pushAfterwards);
	void confirmUntrackedThenCommit(bool pushAfterwards, StateStamp decisionStamp);
	// Always calls back, refusal included: the caller is mid-commit and has to end its flow either way
	void reattachHeadForCommit(std::function<void(bool reattached)> onDone);
	// The detached strip's button: any candidate, a branch moving included
	void reattachHeadFromStrip();
	// The only candidate, or the one picked from several. Empty when the dialog is dismissed or the state moved meanwhile.
	[[nodiscard]] std::optional<ReattachCandidate> chooseReattachCandidate(std::vector<ReattachCandidate> candidates, const StateStamp& stamp);
	void doCommit(bool pushAfterwards, StateStamp decisionStamp);
	// The menu's check: opens the dialog, which checks the submodules; this repository's own check joins the one in flight
	void checkForIncomingChanges();
	// The header shows its outcome
	void startIncomingCheck(bool interactive);
	// A background check, where the state has an upstream to check and none is running; due until then
	void startDueIncomingCheck();

	void showHistoryWindow();
	void undoLastCommit();
	// Only called once undoLastCommit()'s refresh has completed, with the mutation held: every refusal is decided on that state.
	// The undone commit's message goes into the message box if the box is blank.
	void confirmThenUndoLastCommit();
	void continueOperation();
	void abortOperation();

	void showDiffForCurrentRow();
	// For an untracked file, which has no diff: the pane shows the file itself, unhighlighted
	void showFileContents(const FileEntry& entry);
	// The file in its default application; failure is reported - a row can outlive its file
	void openEntryExternally(const FileEntry& entry);
	void onRowActivated(const QModelIndex& sourceIndex);
	void openNestedRepositoryWindow(const FileEntry& entry);
	void showContextMenu(const QPoint& pos);
	void showParentCommitContextMenu(const QPoint& pos);

	// A refresh replaces the rows, so the selection is carried across it by path
	struct SelectionByPath
	{
		QSet<QString> paths;
		QString currentPath; // drives the diff pane, so it is restored even when nothing was selected
	};
	[[nodiscard]] SelectionByPath captureSelectionByPath() const;
	void restoreSelectionByPath(const SelectionByPath& selection);

	// Copies, not references: a menu or a dialog spins an event loop, and a refresh completing in it replaces the rows
	[[nodiscard]] std::vector<FileEntry> selectedEntries() const;
	// The row the view is on; absent when there is none
	[[nodiscard]] std::optional<FileEntry> currentEntry() const;
	void toggleCheckOnSelection();
	void deleteSelection();
	void discardSelection();
	// discardSelection() sends a lone submodule row here: the discard takes what is uncommitted inside it,
	// not its pointer. Builds the plan asynchronously, confirms, then writes.
	void discardSubmoduleContent(const FileEntry& submodule);
	// The write half: only called with a confirmed plan that carries no refusal
	void startSubmoduleContentDiscard(const QString& path, const SubmoduleDiscardPlan& plan);
	void addSelectionToIndex();
	void unAddSelection();
	void markResolvedSelection();
	void addPatternToIgnoreFile(const IgnorePattern& pattern);

	void showError(const QString& title, const QString& details);
	[[nodiscard]] QString absolutePath(const FileEntry& entry) const;

private:
	const std::shared_ptr<Repository> _repo;
	WindowActivity _activity{ *this };
	DialogPrompts _prompts{ this };
	// After _repo: its subscription must end before the repository does. After _activity, which it reads.
	std::unique_ptr<RefreshScheduler> _refreshScheduler;
	ChangedFiles _files;
	ChangedFilesModel _filesModel{ _files };

	QSplitter* _splitter = nullptr;
	CLabelElided* _repoNameLabel = nullptr;
	CLabelElided* _branchLabel = nullptr;
	QLabel* _aheadLabel = nullptr;
	QPushButton* _pushButton = nullptr;
	QAction* _checkIncomingAction = nullptr;
	QAction* _pushOneByOneAction = nullptr;
	QAction* _uncommitAction = nullptr;
	QAction* _continueAction = nullptr;
	QAction* _abortAction = nullptr;
	QLabel* _readFailureStrip = nullptr;
	QLabel* _opStrip = nullptr;
	QWidget* _detachedStrip = nullptr;
	QLabel* _detachedLabel = nullptr;
	QPushButton* _reattachButton = nullptr;
	QLabel* _newHeadStrip = nullptr;
	QCheckBox* _checkAllBox = nullptr;
	QLabel* _lineTotalsLabel = nullptr;
	FileListView* _filesView = nullptr;
	CLabelElided* _parentCommitLabel = nullptr;
	MessageEdit* _messageEdit = nullptr;
	QPushButton* _commitButton = nullptr;
	QPushButton* _commitPushButton = nullptr;
	DiffPane* _diffPane = nullptr;
	PushPane* _pushPane = nullptr;
	std::unique_ptr<PushFlow> _pushFlow; // writes to _pushPane's log

	QPointer<IncomingChangesDialog> _incomingDialog; // open while the menu's check shows; takes this repository's answer

	Vcs::Query _diffQuery; // whatever fills the diff pane: a file's diff, or a submodule's incoming commits
	// The row whose text the pane showed last: a refresh showing it again returns to the same place
	struct ShownRow
	{
		QString path;
		int topLine = 0; // of its text, as the pane left it
	};
	ShownRow _lastShownRow;
	// The working tree's whole diff, once per refresh: a row's diff is cut out of it, the message completion
	// word pool reads it, and a block moved between files is found across it. Absent where the query failed
	// or the diff passed its cap; a row is then diffed on its own.
	std::optional<ChangeSetDiff> _changeSet;
	uint64_t _changeSetHash = 0; // of the bytes _changeSet was built from
	Vcs::Query _changeSetQuery;
	// The query is out: a row waits for it instead of being diffed on its own. The set is the previous
	// refresh's meanwhile, so nothing reads it.
	bool _changeSetPending = false;
	bool _rowAwaitsChangeSet = false; // the row shown is waiting, so the set's arrival shows it
	// The last incoming check to finish in this window. The header shows no count before one has succeeded.
	enum class IncomingCheckOutcome : uint8_t { None, Succeeded, Failed };
	IncomingCheckOutcome _incomingCheckOutcome = IncomingCheckOutcome::None;
	QString _incomingCheckError; // Failed: the reason, for the header's tooltip
	bool _incomingCheckInFlight = false;
	// The window opened, F5 was pressed, a push ended, or the window was activated a while after the last check.
	// The check starts once a refresh has read an upstream to check.
	bool _incomingCheckDue = true;
	QElapsedTimer _sinceIncomingCheck; // started by every check
	// A submodule discard plan is being built; disables the menu's discard action, or a second plan's dialog
	// could stack over the first's
	bool _discardPlanInFlight = false;
	// A refresh has established the state at least once: before that there is no parent sha to judge a stored draft by
	bool _stateWasRead = false;
	bool _initialWidthPending = false; // set when no stored splitter state was restored
};
