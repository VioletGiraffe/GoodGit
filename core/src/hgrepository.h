#pragma once

#include "changefilter.h"
#include "queryround.h"
#include "repository.h"

#include <map>
#include <memory>

// The Mercurial backend: every Repository operation as `hg` subprocesses plus parsing. No reimplemented hg logic.
// Two structural differences from git:
//   No index: "added but not committed" is hg's own `A` state, and nothing is staged on the way to a commit.
//   No remote-tracking refs: what the upstream holds is only known from a network query (checkIncoming()).
class HgRepository final : public Repository
{
public:
	explicit HgRepository(QString rootPath, QObject* parent = nullptr);
	~HgRepository() override;

	[[nodiscard]] VcsKind kind() const override { return VcsKind::Mercurial; }
	[[nodiscard]] RepoOp probeOperation() const override;
	[[nodiscard]] QString probeHeadSha() const override;

	void commit(const QString& message, const QStringList& pathspec, const QStringList& untrackedPaths, Vcs::Answer<void> onDone) override;
	void commitMergeState(const QString& message, const QStringList& untrackedPaths, Vcs::Answer<void> onDone) override;

	void undoLastCommit(Vcs::Answer<void> onDone) override;
	void abortOperation(Vcs::Answer<void> onDone) override;
	void continueOperation(Vcs::Answer<void> onDone) override;
	// `message` is not used: hg's own command asks for one where the operation needs it
	void planContinue(const QString& message, Vcs::Answer<ContinuePlan> onDone) override;

	// `hg push -r` recurses into subrepositories itself, so the plan is this repository alone.
	// A step pushing a commit goes to the configured push path, as a plain push does.
	// `setUpstream` never arrives true: missingUpstreamName never names one here.
	void planPush(PushMode mode, const QString& upToCommit, Vcs::Answer<std::vector<PushStep>> onDone) override;
	// Every cloned subrepo .hgsub declares, whatever the plan: each step's `push -r` recurses into all of them
	[[nodiscard]] std::vector<RepositoryLocation> submodulesPushedBy(const std::vector<PushStep>& plan) const override;
	Vcs::Job* runPushStep(const PushStep& step, bool setUpstream, Vcs::Callback onDone) override;
	[[nodiscard]] std::optional<QString> missingUpstreamName(const PushStep& step, const ProcessResult& failure) const override;
	[[nodiscard]] QString pushCommandLabel(const PushStep& step, bool setUpstream) const override;

	// Never prompts, `interactive` or not: ui.interactive=False is an invocation invariant.
	// `detachedHeadBranch` is unused: Mercurial has no detached state.
	void checkIncoming(bool interactive, const QString& detachedHeadBranch, int maxCommits, const QObject* context,
		Vcs::Answer<std::vector<CommitRecord>> onDone) override;

	void addToIndex(const QStringList& paths, Vcs::Answer<void> onDone) override;
	void unAdd(const QStringList& paths, Vcs::Answer<void> onDone) override;
	void markResolved(const QStringList& paths, Vcs::Answer<void> onDone) override;
	void discardChanges(const QStringList& pathspec, Vcs::Answer<void> onDone) override;
	// A subrepo may be a git repository, which answers in git's terms
	void submoduleDiscardPlan(const QString& repoRelativePath, const QObject* context,
		std::function<void(SubmoduleDiscardPlan)> onDone) const override;
	void discardSubmoduleContent(const QString& repoRelativePath, const SubmoduleDiscardPlan& plan, Vcs::Answer<void> onDone) override;

	// Always fails: Mercurial has no detached state, so the state never offers a candidate
	void reattachHead(const ReattachCandidate& candidate, Vcs::Answer<void> onDone) override;
	// commands.update.check=noconflict: uncommitted changes go along only where they do not conflict, as with git.
	// hg's default merges them in on a linear update, leaving any conflict behind.
	void checkOut(const CheckoutTarget& target, Vcs::Answer<void> onDone) override;

	Vcs::Query diffFile(const FileEntry& entry, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query workingTreeDiff(qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query commitDiff(const QString& sha, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;

	Vcs::Query commitLog(const LogQuery& query, const QObject* context, Vcs::Answer<std::vector<CommitRecord>> onDone) override;
	Vcs::Query commitsAddingOrRemovingText(const LogQuery& query, const QObject* context, Vcs::Answer<QSet<QString>> onDone) override;
	Vcs::Query historyFingerprint(const QObject* context, Vcs::Answer<QString> onDone) override;
	Vcs::Query currentCommit(const QObject* context, Vcs::Answer<QString> onDone) override;
	// The bookmarks: Mercurial's named branches need no entry, a commit carrying its own
	Vcs::Query branchTips(const QObject* context, Vcs::Answer<std::vector<BranchTip>> onDone) override;
	Vcs::Query commitFiles(const QString& sha, const QObject* context, Vcs::Answer<std::vector<CommitFileChange>> onDone) override;
	Vcs::Query commitFileCounts(const QString& sha, const QObject* context, Vcs::Answer<std::map<QString, LineCounts>> onDone) override;
	Vcs::Query commitFileDiff(const QString& sha, const CommitFileChange& file, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query commitFileSize(const QString& sha, const QString& repoRelativePath, const QObject* context, Vcs::Answer<qint64> onDone) override;
	Vcs::Query fileAtRevision(const QString& sha, const QString& repoRelativePath, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query unpushedCommits(const QObject* context, Vcs::Answer<QSet<QString>> onDone) override;
	Vcs::Query submodulePointerLog(const QString& repoRelativePath, const QObject* context, Vcs::Answer<QString> onDone) override;
	Vcs::Query submoduleUpdateBranches(const QObject* context, Vcs::Answer<std::map<QString, QString>> onDone) override;

	[[nodiscard]] RepositoryLocation nestedRepositoryLocation(const QString& repoRelativePath) const override;

	[[nodiscard]] QString ignoreFileName() const override;
	[[nodiscard]] std::vector<IgnorePattern> ignorePatternsFor(const QString& repoRelativePath, bool isDirectory) const override;
	// .hgignore is read in sections, each introduced by a `syntax:` line (regular expressions before the
	// first), so a pattern goes into the section matching its scope rather than at the end
	[[nodiscard]] QByteArray ignoreFileWithPatternAdded(QByteArray content, const IgnorePattern& pattern) const override;

	// The working tree and .hg. A share's store is in the source's .hg directory, watched as a third root.
	Vcs::Query watchedRoots(const QObject* context, Vcs::Answer<std::vector<WatchedRoot>> onDone) override;
	[[nodiscard]] std::optional<ChangeScope> changeScope(const WatchedRoot& root, QStringView path) const override;
	[[nodiscard]] bool mayChangeWatchedRoots(const WatchedRoot& root, QStringView path) const override;

	void launchExternalDiffTool(const QString& repoRelativePath) const override;

protected:
	void startRefresh() override;

private:
	struct RefreshRun;
	void beginRefreshRun();
	// These answer into _run
	void launchStatusQueries(QueryRound& round);
	void launchDiffQuery(QueryRound& round);
	void launchStateQueries(QueryRound& round);
	// Applies the run's answers, or repeats a run whose answers a replaced dirstate may have spoiled
	void finishRefresh();
	void repeatRefreshInOrder();
	[[nodiscard]] std::vector<FileEntry> filesFromRun(const RefreshRun& run) const;
	[[nodiscard]] RepoState stateFromRun(const RefreshRun& run) const;

	// Runs a refresh query with whichever tool owns the directory: a subrepo of an hg repository may be a
	// git one, and the arguments are then git's
	[[nodiscard]] QueryRound::Launcher refreshQueries();

	// Whether .hgsub names this subrepo's source as a git repository
	[[nodiscard]] bool isGitSubrepo(const QString& subrepoPath) const;
	// Whether the subrepo's directory holds its kind's repository marker; only then may it be queried
	[[nodiscard]] bool subrepoCloned(const QString& subrepoPath) const;
	// A temp file of NUL-separated paths, to pass as `listfile0:<name>`. Null if the file could not be
	// created; `onFailure` is then already queued with the reason.
	[[nodiscard]] std::shared_ptr<QTemporaryFile> openPathspecFile(const QStringList& paths, const Vcs::Callback& onFailure);
	// Runs `args` with the listfile pattern for `paths` appended, holding the pathspec file until the command
	// is done. A failure to create the file answers `onDone` without running anything.
	void runWithPathspec(const QString& workDir, QStringList args, const QStringList& paths, Vcs::Answer<void> onDone);
	// A commit failing at any step would leave the untracked paths added, and their rows would read Added instead of
	// Untracked. `result` is what gets reported, not the un-add's.
	void rollBackAddThenReport(const QStringList& untrackedPaths, const ProcessResult& result, const Vcs::Callback& report);

private:
	// .hgsubstate and .hgsub, re-read at the start of every refresh: the recorded node per subrepo path, and
	// each one's source, which names the tool its queries run with
	std::map<QString, QString> _subrepoNodes;
	std::map<QString, QString> _subrepoSources;
	QString _sharedStateDir; // a share's source .hg directory, empty otherwise; read by watchedRoots()
	mutable ChangeFilter::GitDirectoryProbe _gitDirectoryProbe; // for git subrepos; forgotten at every refresh

	std::shared_ptr<RefreshRun> _run; // shared with the async callbacks; reset invalidates stragglers
};
