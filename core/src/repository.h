#pragma once

#include "vcsprocess.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>
RESTORE_COMPILER_WARNINGS

#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class ChangeSubscription;
class RepositoryWatcher;

// `text` with a backslash before every character in `metacharacters`
[[nodiscard]] QString backslashEscaped(const QString& text, QStringView metacharacters);

// Escapes the metacharacters common to extended and Python regular expressions. LogQuery::contentSearch is
// always a literal, but every backend's content search takes a pattern.
[[nodiscard]] QString escapedForRegex(const QString& literal);

// Caps RepoState::unpushedSubjects, which feed the ahead-count tooltip; state.ahead carries the true count
inline constexpr int MaxUnpushedLogEntries = 30;

// The repository a window is opened on
struct RepositoryLocation
{
	VcsKind kind;
	QString root; // absolute
};

// Case-insensitive: a root's spelling depends on the path it was resolved from, and no platform this runs on
// hosts two repositories differing only in case.
// Compares spellings, not filesystem identity, so one repository reached through a subst drive or a junction
// matches as two. The scans match on this; a decision an alias would break uses sameDirectoryOnDisk().
[[nodiscard]] bool sameRepositoryPath(const QString& left, const QString& right);

// Whether two paths name one directory, resolving the aliases a spelling comparison cannot: a subst drive, a
// junction, a second mount of one volume. QFileInfo::canonicalFilePath() resolves none of them in Qt 6.9.3.
// Falls back to sameRepositoryPath() where a path is gone or its filesystem exposes no identity, so a recent
// entry for an unplugged drive still matches the spelling it was stored under.
// Opens a handle per path: for the few decisions an alias would break, never inside a scan over the list.
// A root the tool resolved is already canonical - rev-parse --show-toplevel follows a junction - so the
// aliases reaching here come from paths the app composed: a submodule's root, a scan hit.
[[nodiscard]] bool sameDirectoryOnDisk(const QString& left, const QString& right);

// `path` relative to `root`: empty for `root` itself, absent where `path` is not under it.
// Compares spellings, case-insensitively on Windows (QDir::relativeFilePath).
[[nodiscard]] std::optional<QString> relativePathWithin(const QString& root, const QString& path);

// The same for an absolute path the user gave, which may reach `root` through an alias the tool resolved: a subst drive, a junction.
// Falls back from the spelling to walking up `path` until an ancestor is `root` on disk (sameDirectoryOnDisk(): a handle per level).
[[nodiscard]] std::optional<QString> relativePathOnDisk(const QString& root, const QString& path);

// The name a repository at `root` is shown under: the directory name, or the root spelling for a drive
// root, which has none. For places that hold only the path; Repository::name() answers for an instance.
[[nodiscard]] QString repositoryDisplayName(const QString& root);

// One command of a push. Usually just the repository's own, but a superproject commit referencing an
// unpublished submodule commit is unfetchable, so such submodules are pushed first.
struct PushStep
{
	QString workDir; // absolute
	QString subject; // empty for the repository itself, else the submodule's path relative to it
	QString branch;  // what this step pushes, for the offer to set an upstream. Empty where the backend has no such notion
	// The commit a one-by-one step pushes; empty for a step that pushes the branch as configured
	QString commit;
	// Where a one-by-one step pushes its commit: the upstream's remote and its ref there.
	// Empty where the backend pushes a commit to its configured destination.
	QString remote;
	QString remoteRef;
	// Indexes of the plan's earlier steps that must succeed before this one starts. Unset: every earlier step.
	// Steps that do not wait for each other may run at the same time.
	std::optional<std::vector<size_t>> prerequisites;
};

// The commands that continue an operation, for a front end that gives them its terminal: they can open an editor and ask questions
struct ContinuePlan
{
	struct Command
	{
		QString program;
		QStringList arguments;
	};

	// Commits the stopped step under the message given to planContinue(), opening the editor on it. Must succeed before `next` runs.
	// Empty where the operation does not wait for a message, and where `next` would refuse to go on after the commit.
	std::optional<Command> commit;
	Command next; // carries the operation to its next stop, or to its end
	std::shared_ptr<QTemporaryFile> messageFile; // `commit` reads it
};

enum class PushMode : uint8_t
{
	Branch,   // one push per repository, as configured
	UpTo,     // this repository's push publishes one commit and its ancestors, leaving the later commits unpushed
	OneByOne  // one push per commit of this repository, so that each is a push event on the remote and starts CI
};

// The effect of discarding everything uncommitted inside one submodule, or why it cannot be done
struct SubmoduleDiscardPlan
{
	// non-empty: nothing is discarded. A sentence about the submodule, left unnamed here - the caller's
	// message names it
	QString refusal;
	QStringList restored;   // paths that go back to the submodule's last commit
	QStringList keptOnDisk; // paths that commit does not have: taken out of version control, left on disk
};

// One repository's uncommitted changes, classified for a discard of all of them. A path its last commit
// does not have is left on disk rather than deleted: nothing here destroys content that was never committed.
// `nestedSubmoduleChanged`: one of the changes is a nested submodule's - a moved pointer, or uncommitted
// changes inside it - which the discard would check out over.
[[nodiscard]] SubmoduleDiscardPlan discardPlanFor(const std::vector<CommitFileChange>& changes, bool nestedSubmoduleChanged);

// One repository of any kind: its state, file entries and every action on it. A submodule is another Repository.
// One object per repository on disk, shared by every window on it: see sharedRepository().
// The windows and models are written against this interface; a backend supplies the commands.
// Every operation is asynchronous.
// Every answer is parsed before delivery: no raw command output crosses this boundary.
class Repository : public QObject
{
	Q_OBJECT

public:
	explicit Repository(QString rootPath, QObject* parent = nullptr);
	~Repository() override;

	[[nodiscard]] const QString& path() const { return _rootPath; }
	[[nodiscard]] QString name() const;
	[[nodiscard]] virtual VcsKind kind() const = 0;
	[[nodiscard]] RepositoryLocation location() const { return { kind(), _rootPath }; }
	[[nodiscard]] const RepoState& state() const { return _state; }
	[[nodiscard]] const std::vector<FileEntry>& files() const { return _files; }
	[[nodiscard]] bool refreshing() const { return _refreshing; }

	// Re-reads the state and the file list. A call while a refresh is running is coalesced into one more
	// run after it, so two runs' answers never interleave.
	// `onDone` runs after refreshed(), once a run started after this call has completed, whether it read the state or not.
	// Held until then: capture only what outlives this repository.
	void refresh(std::function<void()> onDone = {});

	// Counts the refreshes that replaced the state. A flow whose dialog spins an event loop captures this
	// before and compares after: a difference means the state its decision was made from is gone.
	[[nodiscard]] uint64_t refreshGeneration() const { return _refreshGeneration; }

	// The operation the on-disk markers show right now, read fresh rather than from the cached state.
	// Not comparable to RepoState::op: a backend may read less from the markers alone than a refresh reads
	// through its tool (hg's dirstate-v2 hides the parents an uncommitted merge shows in). Compare two probes
	// with each other: a difference means an operation started or ended outside the app, unseen by any refresh.
	[[nodiscard]] virtual RepoOp probeOperation() const = 0;

	// The commit the working tree is on, read from the on-disk refs rather than from the cached state: this
	// runs at decision time, where a subprocess cannot be waited on.
	// Empty where the refs cannot be read; two empty probes compare equal and so detect nothing.
	// Compare two probes with each other, as with probeOperation(): a difference means a commit, checkout or
	// reset landed outside the app, from another instance or from a shell.
	[[nodiscard]] virtual QString probeHeadSha() const = 0;

	// The state a write was decided against, captured before any dialog that precedes it
	struct StateStamp
	{
		uint64_t refreshGeneration = 0;
		RepoOp probedOp = RepoOp::None;
		QString probedHeadSha;
	};
	[[nodiscard]] StateStamp stateStamp() const;
	// False once a refresh replaced the state since `stamp`, or an operation, commit or checkout landed outside the
	// app - from a second instance, or from a shell
	[[nodiscard]] bool stateMatches(const StateStamp& stamp) const;

	// The write lock every view of this repository shares. Each one disables what would start a second write, and
	// writeStateChanged() tells it when to re-check.
	// A mutation writes the index, the working tree or the refs. It is held for a whole flow, dialogs and asynchronous
	// steps included: two flows would meet at index.lock, and the second would commit a pathspec the first already took.
	// `holder`: the object whose flow takes the lock, where its answers arrive. Compared, never dereferenced.
	void beginMutation(const QObject* holder);
	void endMutation();
	// A push is held from its plan to its last step, the confirmation and the upstream dialog included
	void beginPush(const QObject* holder);
	void endPush();
	[[nodiscard]] bool mutationInFlight() const { return _mutationHolder != nullptr; }
	[[nodiscard]] bool pushInFlight() const { return _pushHolder != nullptr; }
	[[nodiscard]] bool writeInFlight() const { return mutationInFlight() || pushInFlight(); }
	// A holder's view must not close while the holder has a lock: the answers would arrive after it is gone
	[[nodiscard]] bool mutationHeldBy(const QObject* holder) const { return _mutationHolder == holder; }
	[[nodiscard]] bool pushHeldBy(const QObject* holder) const { return _pushHolder == holder; }

	// An action below without a context answers while this object lives, which may be past the caller.
	// Each such action runs under the write lock, and its caller must stay alive until the lock is released.

	// Commits the pathspec (which must include both sides of every rename). untrackedPaths (a subset of the
	// pathspec) is added to tracking first, and un-added if the commit fails.
	virtual void commit(const QString& message, const QStringList& pathspec, const QStringList& untrackedPaths, Vcs::Answer<void> onDone) = 0;

	// Merge/rebase mode: commits every tracked change plus the given untracked paths, with no pathspec -
	// backends that have in-progress operations forbid a path-limited commit during one.
	// The caller must screen out a still-conflicted path: a backend may take the working tree copy as the
	// resolution, committing the conflict markers with it.
	virtual void commitMergeState(const QString& message, const QStringList& untrackedPaths, Vcs::Answer<void> onDone) = 0;

	// Undoes the last commit, leaving its changes as uncommitted changes.
	// Only called when RepoState::lastCommitUndoRefusal() returns None; every refusal is decided there.
	// A backend that refuses anyway reports it like any failure.
	virtual void undoLastCommit(Vcs::Answer<void> onDone) = 0;

	// Returns the repository to the state it was in before the operation in progress started. Every conflict
	// resolution is lost with it, and a change already uncommitted when the operation began may not survive.
	// Only called while an operation is in progress; which one it is, the backend reads off its own state.
	virtual void abortOperation(Vcs::Answer<void> onDone) = 0;

	// Carries the operation in progress to its next stop, or to its end. Every conflict must be marked resolved
	// first, as the commands this runs require.
	// Only called while RepoState::opHint names a continue command; which operation it is, the backend reads off
	// its own state, as abortOperation() does.
	// The command may open the user's editor and wait on it, so the answer can be a long time coming.
	virtual void continueOperation(Vcs::Answer<void> onDone) = 0;
	// The commands continueOperation() stands for, to be run in a terminal. Changes nothing.
	// `message`: the user's for the stopped step; blank leaves the one the operation has. Used only where the operation waits for one.
	virtual void planContinue(const QString& message, Vcs::Answer<ContinuePlan> onDone) = 0;

	// The commands the push needs, each listed after the steps it waits for (PushStep::prerequisites); this repository's own come
	// last, so the answer is never an empty list.
	// Nothing has run yet, so a submodule that cannot be pushed is a refusal here rather than a failure halfway through.
	// OneByOne: submodules are pushed as in Branch. Then each commit on the first-parent line that descends from the upstream
	// is a step, oldest first, pushed to the upstream; a commit off that line is published with the merge that brings it in.
	// Refuses where no commit qualifies.
	// UpTo: `upToCommit` is one step pushed as in OneByOne, after the submodules its tree references. A commit OneByOne would
	// not step through is refused, the refusal saying why. `upToCommit` is empty in every other mode.
	// Reads nothing from state(): a history window pushes a repository nothing refreshes.
	virtual void planPush(PushMode mode, const QString& upToCommit, Vcs::Answer<std::vector<PushStep>> onDone) = 0;
	// The other repositories a planned push writes: each submodule step's, and each subrepo the tool's own push
	// recurses into. One level deep where the tool recurses: the levels below are not known here. Reads nothing from state().
	[[nodiscard]] virtual std::vector<RepositoryLocation> submodulesPushedBy(const std::vector<PushStep>& plan) const = 0;
	// Runs one planned step. Returns the job so the caller can stream its output into the push log.
	// Reported as a process rather than an answer: the push log shows the exit code when there was no output.
	// `setUpstream` retries a step that reported having no upstream.
	virtual Vcs::Job* runPushStep(const PushStep& step, bool setUpstream, Vcs::Callback onDone) = 0;
	// The upstream a retry with `setUpstream` would configure, when a missing upstream is why the step failed.
	// Nothing for any other failure, and nothing from a backend with no upstream notion.
	[[nodiscard]] virtual std::optional<QString> missingUpstreamName(const PushStep& step, const ProcessResult& failure) const = 0;
	// The command line the push log shows. Not the literal argument list: the invocation invariants and
	// progress flags are noise there.
	[[nodiscard]] virtual QString pushCommandLabel(const PushStep& step, bool setUpstream) const = 0;

	// Contacts the upstream and sets state().behind from it without a refresh, so refreshGeneration stays.
	// Answers the commits the upstream has and HEAD lacks, newest first, at most maxCommits; state().behind counts them all.
	// hg: the upstream's commits on the checked out branch that the repository lacks, so one pulled but not updated to does not count.
	// `interactive`: a credential helper may show its sign-in window. Without it, a missing credential fails the check.
	// `detachedHeadBranch`: what a detached HEAD compares against, as `submodule update --remote` would - that branch on
	// origin, or origin/HEAD when empty. A HEAD on a branch compares against its upstream.
	// This and push are the only operations that touch the network.
	// Dies with `context`, as a query does: steps not yet run are dropped, and the answer with them.
	virtual void checkIncoming(bool interactive, const QString& detachedHeadBranch, int maxCommits, const QObject* context,
		Vcs::Answer<std::vector<CommitRecord>> onDone) = 0;

	// Puts untracked paths under version control, and takes them back out. Every backend has an "added but
	// not committed" state, under some name.
	virtual void addToIndex(const QStringList& paths, Vcs::Answer<void> onDone) = 0;
	virtual void unAdd(const QStringList& paths, Vcs::Answer<void> onDone) = 0;

	// Records conflicted paths as resolved, the working tree copy standing as the resolution. Kept apart from
	// the file's content by every backend, so a resolved file is an ordinary modification from then on.
	virtual void markResolved(const QStringList& paths, Vcs::Answer<void> onDone) = 0;

	// Restores the pathspec (both sides of every rename) to the last commit, on disk and in the staging area.
	// The caller must screen out:
	//   a path the backend does not know - may abort the whole command
	//   an added-but-not-committed path - deleted outright
	//   a submodule with changes inside - checked out to the recorded commit, silently overwriting them
	virtual void discardChanges(const QStringList& pathspec, Vcs::Answer<void> onDone) = 0;

	// Discarding everything uncommitted inside the submodule at a repo-relative path. A row whose content
	// blocks its pointer needs this; the pointer itself is not touched.
	// Read-only queries inside the submodule; the answer dies with `context`. A refusal is in the plan.
	virtual void submoduleDiscardPlan(const QString& repoRelativePath, const QObject* context,
		std::function<void(SubmoduleDiscardPlan)> onDone) const = 0;
	// Carries out that plan: `restored` goes back to the submodule's last commit, `keptOnDisk` comes out of
	// version control and stays on disk. Untracked files are untouched and the submodule stays on its branch.
	// Only called with a plan that carries no refusal.
	virtual void discardSubmoduleContent(const QString& repoRelativePath, const SubmoduleDiscardPlan& plan, Vcs::Answer<void> onDone) = 0;

	// Puts a detached HEAD on the candidate's branch, as its Kind describes; the working tree does not move.
	// Only called with a candidate from RepoState::reattachCandidates.
	virtual void reattachHead(const ReattachCandidate& candidate, Vcs::Answer<void> onDone) = 0;

	// Moves HEAD and the working tree to `target`, submodules to the commits it records.
	// Uncommitted changes the move leaves alone are carried along; one it would overwrite fails the whole checkout
	// before anything changes.
	virtual void checkOut(const CheckoutTarget& target, Vcs::Answer<void> onDone) = 0;

	// Read-only queries. Each parses its output before answering. The query dies with `context`, so pass
	// the object that will display the answer - not the Repository, which outlives any one view of it.

	// Diffs; the bytes are the caller's to decode. Cancel the returned query when the selection moves on.
	// `maxBytes` is what the caller will accept: past it the query fails instead of buffering the rest, so a
	// caller that would refuse an oversize answer never holds one. Its own message is the failure's.

	// One tracked change against the last commit. Untracked files are not asked of the backend: the window
	// reads and shows the file itself.
	virtual Vcs::Query diffFile(const FileEntry& entry, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) = 0;
	// Every tracked change against the last commit in one diff, each file's section as diffFile prints it,
	// so ChangeSetDiff cuts out what the file's own query would answer. Also feeds the message completion word pool.
	virtual Vcs::Query workingTreeDiff(qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) = 0;
	// One commit's whole diff, each file's section as commitFileDiff prints it
	virtual Vcs::Query commitDiff(const QString& sha, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) = 0;

	// The parameters of one history view's walk
	struct LogQuery
	{
		// Whose ancestry is walked
		enum class Scope : uint8_t
		{
			EveryRef,   // every branch, tag and the checkout; with followRenames, the checkout alone
			CheckedOut, // the working tree's commit and its upstream, so incoming commits are listed; with followRenames, the commit alone
			Tip,        // the branch `tip` names
		};

		int maxCommits = 0;
		Scope scope = Scope::EveryRef;
		QString tip; // Scope::Tip: a BranchTip::name
		// Repo-relative files and directories. Empty: the whole history; otherwise only the commits touching any of them.
		QStringList paths;
		// Only with one file in `paths`: follows it across renames, from a single tip. Rename tracing rewrites the path
		// at each rename it crosses, for the whole walk (doc/history.md).
		bool followRenames = false;
		// empty: no content search. Always a literal string, never a pattern
		QString contentSearch;
		bool ignoreCase = true;
	};

	// At most maxCommits, newest first.
	// No commit is listed before any of its children: the lane diagram depends on that ordering.
	// Widening the window means re-running with a larger cap: the walk has no resumable cursor (doc/ARCHITECTURE.md).
	// With a content search: every commit that changed a line containing the text.
	virtual Vcs::Query commitLog(const LogQuery& query, const QObject* context, Vcs::Answer<std::vector<CommitRecord>> onDone) = 0;
	// The narrower half of a content search: commits where the number of occurrences changed.
	// A subset of commitLog's result, except inside binary files, which the listing cannot see.
	virtual Vcs::Query commitsAddingOrRemovingText(const LogQuery& query, const QObject* context, Vcs::Answer<QSet<QString>> onDone) = 0;
	// Changes whenever any history listing could: a listed ref or the checkout moving. Compare two answers for
	// equality only. Fails on an unborn git repository.
	virtual Vcs::Query historyFingerprint(const QObject* context, Vcs::Answer<QString> onDone) = 0;
	// The commit the working tree is on: git's HEAD, Mercurial's `.`. Fails on an unborn repository.
	virtual Vcs::Query currentCommit(const QObject* context, Vcs::Answer<QString> onDone) = 0;
	// Every local and remote-tracking branch with the commit it points at. A symbolic ref (origin/HEAD) is left out.
	virtual Vcs::Query branchTips(const QObject* context, Vcs::Answer<std::vector<BranchTip>> onDone) = 0;
	// The files one commit touched. A merge yields nothing here, so detect merges from the parent count
	// rather than from an empty result.
	virtual Vcs::Query commitFiles(const QString& sha, const QObject* context, Vcs::Answer<std::vector<CommitFileChange>> onDone) = 0;
	// Line counts for those files, keyed by path.
	// A separate query: it may answer before or after commitFiles(), and the list is built from whichever arrives first.
	// A file the backend cannot count is absent rather than zero; a backend that cannot count at all answers empty.
	virtual Vcs::Query commitFileCounts(const QString& sha, const QObject* context, Vcs::Answer<std::map<QString, LineCounts>> onDone) = 0;
	virtual Vcs::Query commitFileDiff(const QString& sha, const CommitFileChange& file, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) = 0;
	// The size one commit stores for a file. Filters convert content on checkout, so a working tree holds a
	// different number wherever one applies - most visibly under LFS, whose stored content is a pointer file.
	// Fails where the commit's tree holds no file at the path: a deleted one, or a submodule pointer.
	virtual Vcs::Query commitFileSize(const QString& sha, const QString& repoRelativePath, const QObject* context, Vcs::Answer<qint64> onDone) = 0;
	// One file's whole content as of one commit, converted the way a checkout would write it: a caller that
	// compares it against the working tree sees the differences in content alone.
	// Fails where the commit does not have the path, so the caller decides which revision has it.
	virtual Vcs::Query fileAtRevision(const QString& sha, const QString& repoRelativePath, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) = 0;
	// Commits the upstream does not have. A backend names as many as it can cheaply (git: only those on HEAD's
	// line), so an unlisted commit is not necessarily pushed.
	// Fails without an upstream to compare against (none configured, or detached HEAD); not an error to report.
	virtual Vcs::Query unpushedCommits(const QObject* context, Vcs::Answer<QSet<QString>> onDone) = 0;
	// For a moved submodule pointer at a repo-relative path: the commits being pulled in, one line each
	virtual Vcs::Query submodulePointerLog(const QString& repoRelativePath, const QObject* context, Vcs::Answer<QString> onDone) = 0;
	// Per repo-relative submodule path: the branch `submodule update --remote` follows, for the submodules naming
	// one - the detachedHeadBranch of that submodule's checkIncoming(). Absent where none is named.
	virtual Vcs::Query submoduleUpdateBranches(const QObject* context, Vcs::Answer<std::map<QString, QString>> onDone) = 0;

	// The location of the repository at a repo-relative path - a submodule, or an untracked repository - for opening a
	// window on it. The parent names the kind: a nested repository need not be of the same kind.
	[[nodiscard]] virtual RepositoryLocation nestedRepositoryLocation(const QString& repoRelativePath) const = 0;

	// The ignore file at the repository root, and the patterns that would exclude `repoRelativePath` from
	// it - most specific first, in that file's syntax.
	// A directory gets the directory forms of its own patterns and no extension pattern.
	[[nodiscard]] virtual QString ignoreFileName() const = 0;
	[[nodiscard]] virtual std::vector<IgnorePattern> ignorePatternsFor(const QString& repoRelativePath, bool isDirectory) const = 0;
	// `content` with `pattern` added in the section its scope belongs to, creating the section if absent.
	// Empty `content` means the file does not exist yet.
	// The caller does the file I/O; only the placement is the backend's.
	[[nodiscard]] virtual QByteArray ignoreFileWithPatternAdded(QByteArray content, const IgnorePattern& pattern) const = 0;

	// The directories a change to this repository can land in: the root, and every state directory, in the tree or outside it
	// (an absorbed submodule's, a linked worktree's). A state directory in the tree is listed too: a history window watches the
	// state directories alone. So is any other directory holding a file the listing reads: the watcher leaves out the ones a
	// watch covers already, and never excludes a directory holding a root.
	// Read from the tool or the disk, never from the state: a history window runs no refresh.
	virtual Vcs::Query watchedRoots(const QObject* context, Vcs::Answer<std::vector<WatchedRoot>> onDone) = 0;
	// The views a change at `path`, '/'-separated and relative to `root`, can make stale; empty where it alters nothing a
	// view reads. Only called with a root watchedRoots() answered.
	[[nodiscard]] virtual std::optional<ChangeScope> changeScope(const WatchedRoot& root, QStringView path) const = 0;
	// Whether watchedRoots() may answer differently after a change at `path`; the arguments are changeScope()'s
	[[nodiscard]] virtual bool mayChangeWatchedRoots(const WatchedRoot& root, QStringView path) const = 0;
	// Absolute directories under which no view reads anything, as of the last refresh that read the state: those ignored as
	// a whole, the untracked repositories nested in the tree, the object stores. Empty before the first.
	[[nodiscard]] const QStringList& unwatchedDirectories() const { return _unwatchedDirectories; }
	// Reports the changes in `scopes` to one window. Watching starts with the first subscription and ends with the last:
	// the dialogs that hold a repository watch nothing.
	[[nodiscard]] std::unique_ptr<ChangeSubscription> subscribeToChanges(std::initializer_list<ChangeScope> scopes);

	// Opens the configured external diff tool on one path, detached from the job queue: the tool blocks the
	// process that launched it until closed, and a queue slot held for minutes would starve refreshes.
	virtual void launchExternalDiffTool(const QString& repoRelativePath) const = 0;

signals:
	// A refresh run is starting. Its queries read every change the subscriptions reported before it.
	void refreshStarted();
	void refreshed();
	void writeStateChanged(); // a write flow began or ended

protected:
	// Runs whatever queries the backend needs and calls completeRefresh() exactly once, when the last has answered
	virtual void startRefresh() = 0;

	// A run that could not establish the state (readFailure set) leaves the previous state and rows in place:
	// rows built from partial answers would look as complete as full ones.
	// Only the failure is recorded; a view refuses to act on what it shows.
	void completeRefresh(RepoState state, std::vector<FileEntry> files);
	// Only called before completeRefresh(), for a run that read the state
	void setUnwatchedDirectories(QStringList directories) { _unwatchedDirectories = std::move(directories); }

	// For checkIncoming(): the count is not a new state, so refreshGeneration stays. `branch`: RepoState::behindBranch.
	void setBehindCount(int behind, std::optional<QString> branch = {})
	{
		_state.behind = behind;
		_state.behindBranch = std::move(branch);
	}
	// Runs `fn` now, or once the running refresh completes: that run may have read what a change since overwrote
	void runAfterCurrentRefresh(std::function<void()> fn);

private:
	const QString _rootPath;

	RepoState _state;
	std::vector<FileEntry> _files;
	QStringList _unwatchedDirectories;

	bool _refreshing = false;
	bool _refreshPending = false;
	std::vector<std::function<void()>> _runningRefreshCallbacks;
	std::vector<std::function<void()>> _pendingRefreshCallbacks; // for the coalesced run after the running one
	uint64_t _refreshGeneration = 0;

	const QObject* _mutationHolder = nullptr;
	const QObject* _pushHolder = nullptr;

	std::unique_ptr<RepositoryWatcher> _watcher; // created with the first subscription
};
