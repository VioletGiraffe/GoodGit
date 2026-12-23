#pragma once

#include "changefilter.h"
#include "repository.h"

#include <memory>

namespace Git {

// The git answers behind Repository::submoduleDiscardPlan and discardSubmoduleContent, for the repository
// at `workDir`. Free functions: a Mercurial parent may host a git submodule, and answers for it in git's terms.
void uncommittedDiscardPlan(const QString& workDir, const QObject* context, std::function<void(SubmoduleDiscardPlan)> onDone);
void discardAllUncommitted(const QString& workDir, const SubmoduleDiscardPlan& plan, const QObject* context, Vcs::Answer<void> onDone);

} // namespace Git

// The git backend: every Repository operation as one or more `git` subprocesses plus parsing of their
// output. No libgit2, no reimplemented git logic.
class GitRepository final : public Repository
{
public:
	explicit GitRepository(QString rootPath, QObject* parent = nullptr);

	[[nodiscard]] VcsKind kind() const override { return VcsKind::Git; }
	[[nodiscard]] RepoOp probeOperation() const override;
	[[nodiscard]] QString probeHeadSha() const override;

	void commit(const QString& message, const QStringList& pathspec, const QStringList& untrackedPaths, Vcs::Answer<void> onDone) override;
	void commitMergeState(const QString& message, const QStringList& untrackedPaths, Vcs::Answer<void> onDone) override;

	void undoLastCommit(Vcs::Answer<void> onDone) override;
	void abortOperation(Vcs::Answer<void> onDone) override;
	void continueOperation(Vcs::Answer<void> onDone) override;
	void planContinue(const QString& message, Vcs::Answer<ContinuePlan> onDone) override;

	// Every step passes --progress: into a pipe git prints nothing until it finishes.
	// Every step states its recursion explicitly: submodule.recurse varies by machine.
	// The repository's own step recurses on demand, as a backstop.
	// A submodule step never recurses: the plan already ordered its nested pushes, and git's own recursion
	// cannot push a submodule whose branch name differs from the superproject's.
	// A step pushing a commit only checks that the submodule commits it references are published: the submodule steps pushed them.
	void planPush(PushMode mode, const QString& upToCommit, Vcs::Answer<std::vector<PushStep>> onDone) override;
	[[nodiscard]] std::vector<RepositoryLocation> submodulesPushedBy(const std::vector<PushStep>& plan) const override;
	Vcs::Job* runPushStep(const PushStep& step, bool setUpstream, Vcs::Callback onDone) override;
	[[nodiscard]] std::optional<QString> missingUpstreamName(const PushStep& step, const ProcessResult& failure) const override;
	[[nodiscard]] QString pushCommandLabel(const PushStep& step, bool setUpstream) const override;

	void checkIncoming(bool interactive, const QString& detachedHeadBranch, int maxCommits, const QObject* context,
		Vcs::Answer<std::vector<CommitRecord>> onDone) override;

	void addToIndex(const QStringList& paths, Vcs::Answer<void> onDone) override;
	void unAdd(const QStringList& paths, Vcs::Answer<void> onDone) override;
	void markResolved(const QStringList& paths, Vcs::Answer<void> onDone) override;
	void discardChanges(const QStringList& pathspec, Vcs::Answer<void> onDone) override;
	void submoduleDiscardPlan(const QString& repoRelativePath, const QObject* context,
		std::function<void(SubmoduleDiscardPlan)> onDone) const override;
	void discardSubmoduleContent(const QString& repoRelativePath, const SubmoduleDiscardPlan& plan, Vcs::Answer<void> onDone) override;

	void reattachHead(const ReattachCandidate& candidate, Vcs::Answer<void> onDone) override;
	void checkOut(const CheckoutTarget& target, Vcs::Answer<void> onDone) override;

	Vcs::Query diffFile(const FileEntry& entry, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query workingTreeDiff(qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query commitDiff(const QString& sha, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;

	Vcs::Query commitLog(const LogQuery& query, const QObject* context, Vcs::Answer<std::vector<CommitRecord>> onDone) override;
	Vcs::Query commitsAddingOrRemovingText(const LogQuery& query, const QObject* context, Vcs::Answer<QSet<QString>> onDone) override;
	Vcs::Query historyFingerprint(const QObject* context, Vcs::Answer<QString> onDone) override;
	Vcs::Query currentCommit(const QObject* context, Vcs::Answer<QString> onDone) override;
	Vcs::Query branchTips(const QObject* context, Vcs::Answer<std::vector<BranchTip>> onDone) override;
	Vcs::Query commitFiles(const QString& sha, const QObject* context, Vcs::Answer<std::vector<CommitFileChange>> onDone) override;
	Vcs::Query commitFileCounts(const QString& sha, const QObject* context, Vcs::Answer<std::map<QString, LineCounts>> onDone) override;
	Vcs::Query commitFileDiff(const QString& sha, const CommitFileChange& file, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query commitFileSize(const QString& sha, const QString& repoRelativePath, const QObject* context, Vcs::Answer<qint64> onDone) override;
	Vcs::Query fileAtRevision(const QString& sha, const QString& repoRelativePath, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone) override;
	Vcs::Query unpushedCommits(const QObject* context, Vcs::Answer<QSet<QString>> onDone) override;
	Vcs::Query submodulePointerLog(const QString& repoRelativePath, const QObject* context, Vcs::Answer<QString> onDone) override;
	// "." in .gitmodules names this repository's own branch as the last refresh read it, and nothing while HEAD is detached
	Vcs::Query submoduleUpdateBranches(const QObject* context, Vcs::Answer<std::map<QString, QString>> onDone) override;

	[[nodiscard]] RepositoryLocation nestedRepositoryLocation(const QString& repoRelativePath) const override;

	[[nodiscard]] QString ignoreFileName() const override;
	[[nodiscard]] std::vector<IgnorePattern> ignorePatternsFor(const QString& repoRelativePath, bool isDirectory) const override;
	[[nodiscard]] QByteArray ignoreFileWithPatternAdded(QByteArray content, const IgnorePattern& pattern) const override;

	// The working tree, the git and common directories, and the directory of the global excludes file, core.excludesFile
	Vcs::Query watchedRoots(const QObject* context, Vcs::Answer<std::vector<WatchedRoot>> onDone) override;
	// modules/ is WorkingTree: a submodule's state changes the parent's rows, never its history
	[[nodiscard]] std::optional<ChangeScope> changeScope(const WatchedRoot& root, QStringView path) const override;
	[[nodiscard]] bool mayChangeWatchedRoots(const WatchedRoot& root, QStringView path) const override;

	void launchExternalDiffTool(const QString& repoRelativePath) const override;

protected:
	void startRefresh() override;

private:
	struct RefreshRun;
	// The second round of the refresh: queries that depend on the first round's answers
	void startDependentQueries(const std::shared_ptr<RefreshRun>& run);
	void finishRefresh();
	// Only called for a run that answered in full
	[[nodiscard]] std::vector<FileEntry> filesFromRun(const RefreshRun& run) const;
	[[nodiscard]] RepoState stateFromRun(const RefreshRun& run) const;
	[[nodiscard]] QStringList unwatchedDirectoriesFromRun(const RefreshRun& run) const;
	// From `rev-parse --absolute-git-dir --git-common-dir` output; false where the output holds no pair
	bool setGitDirectories(const QByteArray& revParseOutput);
	// watchedRoots()'s answer, once the git directories are set; `excludesFile` is empty where git reads none
	[[nodiscard]] std::vector<WatchedRoot> watchedRootsWithExcludesFile(const QString& excludesFile);
	// Whether a change at `path` under `root` is to one of _excludesFiles
	[[nodiscard]] bool isExcludesFile(const WatchedRoot& root, QStringView path) const;
	// Of a recursive root's change: the state directory it is in, and the path relative to that. Absent outside them.
	struct StatePath
	{
		QString directory;
		QStringView path;
	};
	[[nodiscard]] std::optional<StatePath> statePathOf(const WatchedRoot& root, QStringView path) const;
	// HEAD, or the empty tree while there is no HEAD
	[[nodiscard]] QString diffBase() const;
	// The rest of checkIncoming(), once HEAD's comparison is resolved: `range` is HEAD..<that ref>
	void fetchThenListIncoming(bool interactive, const QString& range, int maxCommits, const QObject* context,
		Vcs::Answer<std::vector<CommitRecord>> onDone);

private:
	// In a submodule .git is a file pointing here
	QString _gitDir; // absolute, resolved by the first refresh or watchedRoots()
	QString _commonDir; // resolved with _gitDir
	QStringList _excludesFiles; // absolute: the global excludes file and, where it is a symlink, each target in turn; read by watchedRoots()
	QString _emptyTreeSha; // resolved on first refresh; empty only if that query failed
	mutable ChangeFilter::GitDirectoryProbe _gitDirectoryProbe; // forgotten at every refresh

	std::shared_ptr<RefreshRun> _run; // shared with the async callbacks; reset invalidates stragglers
};
