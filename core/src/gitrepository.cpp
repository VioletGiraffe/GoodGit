#include "gitrepository.h"
#include "gitparsers.h"
#include "gitprocess.h"
#include "queryround.h"
#include "settings.h"

#include "assert/advanced_assert.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QTemporaryFile>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <functional>
#include <map>
#include <optional>

namespace {

// A failed commit would leave the untracked paths staged, and their rows would read Added instead of
// Untracked. The commit's result is what gets reported; the reset's says nothing about why the commit failed.
void rollBackAddThenReport(const QString& workDir, const QObject* context, const QStringList& untrackedPaths,
	const ProcessResult& commitResult, const Vcs::Callback& onDone)
{
	if (commitResult.ok || untrackedPaths.isEmpty())
	{
		onDone(commitResult);
		return;
	}

	Git::run(workDir, { QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--pathspec-from-file=-"),
		QStringLiteral("--pathspec-file-nul") }, context,
		[onDone, commitResult](const ProcessResult&) { onDone(commitResult); }, Git::nulJoinedPaths(untrackedPaths));
}

// The index manipulation a commit of `pathspec` needs: `git commit` takes the whole index.
// `resetPaths`: staged entries the commit must not carry.
// `addPaths`: `pathspec` minus the paths the index already records as deleted - `git add` fails on a path
// that is in neither the working tree nor the index.
// `savedEntries`: `update-index --index-info` records that put the cleared entries back as they were, so
// staging made outside this commit survives it - a new file's entry, the blob `add -p` staged part of, and a
// mode re-adding from the working tree would lose (with core.filemode off, only the index records a mode).
// A record of mode 000000 removes the entry, putting a staged deletion back.
struct CommitIndexPlan
{
	QStringList resetPaths;
	QStringList addPaths;
	QByteArray savedEntries;
};

CommitIndexPlan plannedIndexChange(const std::vector<Git::StagedEntry>& staged, const QStringList& pathspec)
{
	const QSet<QString> committed(pathspec.begin(), pathspec.end());

	CommitIndexPlan plan;
	plan.addPaths = pathspec;

	QSet<QString> stagedDeletions;
	for (const Git::StagedEntry& entry : staged)
	{
		if (entry.indexMode == "000000")
			stagedDeletions.insert(entry.path);

		if (committed.contains(entry.path))
			continue;

		plan.resetPaths << entry.path;
		// An unmerged path reads here as a staged deletion, and putting it back as one would drop the conflict
		if (entry.status != "U")
			plan.savedEntries += entry.indexMode + ' ' + entry.indexSha + '\t' + Git::pathBytes(entry.path) + '\0';
	}

	plan.addPaths.removeIf([&stagedDeletions](const QString& path) { return stagedDeletions.contains(path); });
	return plan;
}

// Shared by the name listing and the line counts of the tracked changes: rename pairing and baseline must
// match, or a count could answer for a row that is not in the list
QStringList trackedDiffArgs(const QString& base, const QString& outputFormat, const QStringList& extraFlags = {})
{
	QStringList args = { QStringLiteral("diff"), outputFormat, QStringLiteral("-M"),
		QStringLiteral("--ignore-submodules=dirty"), QStringLiteral("-z") };
	args += extraFlags;
	args << base;
	return args;
}

QStringList trackedChangesArgs(const QString& base)
{
	return trackedDiffArgs(base, QStringLiteral("--name-status"));
}

// Only the branch header and the unmerged entries are read, so the flags keep git from scanning the working
// tree and recursing into submodules
QStringList branchAndUnmergedStatusArgs()
{
	return { QStringLiteral("status"), QStringLiteral("--porcelain=v2"), QStringLiteral("--branch"),
		QStringLiteral("--untracked-files=no"), QStringLiteral("--ignore-submodules=all"), QStringLiteral("-z") };
}

// The same records, plus every untracked path and the directories ignored as a whole (git.md: --ignored)
QStringList refreshStatusArgs()
{
	return { QStringLiteral("status"), QStringLiteral("--porcelain=v2"), QStringLiteral("--branch"), QStringLiteral("--untracked-files=all"),
		QStringLiteral("--ignored=matching"), QStringLiteral("--ignore-submodules=all"), QStringLiteral("-z") };
}

// The output Git::parseGitDirectories reads
QStringList gitDirectoriesArgs()
{
	return { QStringLiteral("rev-parse"), QStringLiteral("--absolute-git-dir"), QStringLiteral("--git-common-dir") };
}

[[nodiscard]] QString unreadGitDirectoriesError(const QByteArray& output)
{
	return QObject::tr("Unexpected git directories: %1").arg(QString::fromUtf8(output.trimmed()));
}

// Where git reads its global ignore patterns while core.excludesFile is unset.
// "~" is left for git to expand: on Windows its home directory can differ from QDir::homePath() (HOMEDRIVE and HOMEPATH).
[[nodiscard]] QString defaultExcludesFile()
{
	const QString xdgConfigHome = qEnvironmentVariable("XDG_CONFIG_HOME");
	if (!xdgConfigHome.isEmpty())
		return xdgConfigHome + QStringLiteral("/git/ignore");
#ifdef Q_OS_WIN
	// Git for Windows prefers this one where it exists
	const QString appData = qEnvironmentVariable("APPDATA");
	if (const QString file = appData + QStringLiteral("/Git/ignore"); !appData.isEmpty() && QFileInfo::exists(file))
		return file;
#endif
	return QStringLiteral("~/.config/git/ignore");
}

// `directory` with its symlinks resolved, spelled under `root` where it is in that tree, as the root's change paths are.
// Unresolved where it does not exist.
[[nodiscard]] QString resolvedDirectory(const QString& root, const QString& directory)
{
	const auto canonical = [](const QString& path) {
		const QString canonicalPath = QFileInfo{ path }.canonicalFilePath();
		return canonicalPath.isEmpty() ? path : canonicalPath;
	};
	const QString canonicalDirectory = canonical(directory);
	const std::optional<QString> relative = relativePathWithin(canonical(root), canonicalDirectory);
	return relative ? QDir::cleanPath(QDir{ root }.filePath(*relative)) : canonicalDirectory;
}

// `relativePath` is `directory` itself or a path under it
[[nodiscard]] bool isSameOrUnder(QStringView relativePath, QStringView directory)
{
	return relativePath.startsWith(directory) && (relativePath.size() == directory.size() || relativePath[directory.size()] == u'/');
}

// `gitDir`'s object store, and those of the git directories under its modules/, at any depth
void collectObjectStores(const QString& gitDir, ChangeFilter::GitDirectoryProbe& isGitDirectory, QStringList& stores);

// Each directory under modules/ is a submodule's git directory, or one level of a name holding slashes
void collectModuleObjectStores(const QString& directory, ChangeFilter::GitDirectoryProbe& isGitDirectory, QStringList& stores)
{
	for (const QString& name : QDir{ directory }.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
	{
		const QString child = directory + QLatin1Char('/') + name;
		if (isGitDirectory(child))
			collectObjectStores(child, isGitDirectory, stores);
		else
			collectModuleObjectStores(child, isGitDirectory, stores);
	}
}

void collectObjectStores(const QString& gitDir, ChangeFilter::GitDirectoryProbe& isGitDirectory, QStringList& stores)
{
	stores.push_back(gitDir + QStringLiteral("/objects"));
	collectModuleObjectStores(gitDir + QStringLiteral("/modules"), isGitDirectory, stores);
}

// One unfinished operation as the git directory records it, with the arguments that end it.
struct GitOperation
{
	RepoOp op = RepoOp::None;
	OperationHint hint;
	QStringList continueArgs; // empty where committing is what finishes it
	QStringList abortArgs;
};

// The steps a `cherry-pick A..B` or `revert A..B` has left, which outlive the CHERRY_PICK_HEAD or
// REVERT_HEAD of the one that stopped: committing that one clears the marker and leaves these.
// Ended with --quit, not --abort: past the first commit git refuses to rewind and only warns, so ending it
// drops the remaining steps and keeps what is already committed.
GitOperation sequencerOperation(const QDir& gitDir)
{
	QFile todo{ gitDir.filePath(QStringLiteral("sequencer/todo")) };
	if (!todo.open(QIODevice::ReadOnly))
		return {};

	// "<verb> <sha> <subject>" per step; every step of one run carries the same verb
	const QByteArray verb = todo.readLine().trimmed().split(' ').value(0);
	if (verb != "pick" && verb != "revert")
		return {};

	const QString command = verb == "revert" ? QStringLiteral("revert") : QStringLiteral("cherry-pick");
	// --no-edit: the messages are the picked commits' own, and continuing is not an occasion to rewrite them
	return { .op = RepoOp::Unmodelled,
		.hint = { .name = command, .continueCommand = QStringLiteral("git %1 --continue").arg(command),
			.abortRewinds = false },
		.continueArgs = { command, QStringLiteral("--continue"), QStringLiteral("--no-edit") },
		.abortArgs = { command, QStringLiteral("--quit") } };
}

// The operation an unfinished merge, cherry-pick, revert, rebase, am or bisect leaves marked in the git
// directory. The conflict-resolution ops come first: one started mid-bisect owns the commit until it ends.
// A live CHERRY_PICK_HEAD or REVERT_HEAD is finished by committing, so it names no continue command; the
// sequencer outliving that marker is not, and says what to run.
GitOperation operationInGitDir(const QString& gitDirPath)
{
	const QDir gitDir{ gitDirPath };
	if (gitDir.exists(QStringLiteral("MERGE_HEAD")))
		return { .op = RepoOp::Merge, .hint = { .name = QStringLiteral("merge") },
			.abortArgs = { QStringLiteral("merge"), QStringLiteral("--abort") } };
	if (gitDir.exists(QStringLiteral("CHERRY_PICK_HEAD")))
		return { .op = RepoOp::CherryPick, .hint = { .name = QStringLiteral("cherry-pick") },
			.abortArgs = { QStringLiteral("cherry-pick"), QStringLiteral("--abort") } };
	if (gitDir.exists(QStringLiteral("REVERT_HEAD")))
		return { .op = RepoOp::Revert, .hint = { .name = QStringLiteral("revert") },
			.abortArgs = { QStringLiteral("revert"), QStringLiteral("--abort") } };
	if (const GitOperation sequenced = sequencerOperation(gitDir); sequenced.op != RepoOp::None)
		return sequenced;
	// rebase-apply is also where `git am` keeps its state; the file inside says which wrote it.
	if (gitDir.exists(QStringLiteral("rebase-apply/applying")))
		return { .op = RepoOp::Unmodelled,
			.hint = { .name = QStringLiteral("am"), .continueCommand = QStringLiteral("git am --continue") },
			.continueArgs = { QStringLiteral("am"), QStringLiteral("--continue") },
			.abortArgs = { QStringLiteral("am"), QStringLiteral("--abort") } };
	if (gitDir.exists(QStringLiteral("rebase-merge")) || gitDir.exists(QStringLiteral("rebase-apply")))
		return { .op = RepoOp::Rebase,
			.hint = { .name = QStringLiteral("rebase"), .continueCommand = QStringLiteral("git rebase --continue") },
			.continueArgs = { QStringLiteral("rebase"), QStringLiteral("--continue") },
			.abortArgs = { QStringLiteral("rebase"), QStringLiteral("--abort") } };
	if (gitDir.exists(QStringLiteral("BISECT_LOG")))
		return { .op = RepoOp::Bisect, .hint = { .name = QStringLiteral("bisect") },
			.abortArgs = { QStringLiteral("bisect"), QStringLiteral("reset") } };
	return {};
}

// Whether the rebase stopped before making its step's commit, so that the user can make it.
// Not where `rebase-merge/amend` exists: a squash or an `edit` amends the commit before it.
// Not in rebase-apply either: its --continue makes the commit itself, and fails where nothing is left to commit.
bool rebaseStoppedBeforeCommitting(const QString& gitDirPath)
{
	const QDir gitDir{ gitDirPath };
	return gitDir.exists(QStringLiteral("rebase-merge")) && gitDir.exists(QStringLiteral("REBASE_HEAD")) && !gitDir.exists(QStringLiteral("rebase-merge/amend"));
}

// The sha HEAD names, resolved through the ref files: HEAD holds either a sha (detached) or the name of the
// ref that does, and that ref is a loose file or a line of packed-refs.
// Empty on an unborn branch, and empty for a linked worktree whose ref is packed: packed-refs lives in the
// common directory, not in the worktree's own git dir.
QString headShaInGitDir(const QString& gitDirPath)
{
	const QDir gitDir{ gitDirPath };
	QFile head{ gitDir.filePath(QStringLiteral("HEAD")) };
	if (!head.open(QIODevice::ReadOnly))
		return {};

	const QByteArray headText = head.readAll().trimmed();
	if (!headText.startsWith("ref: "))
		return QString::fromLatin1(headText);

	const QByteArray ref = headText.sliced(5); // a ref name is UTF-8 by git's convention, whatever the locale
	QFile loose{ gitDir.filePath(QString::fromUtf8(ref)) };
	if (loose.open(QIODevice::ReadOnly))
		return QString::fromLatin1(loose.readAll().trimmed());

	QFile packed{ gitDir.filePath(QStringLiteral("packed-refs")) };
	if (!packed.open(QIODevice::ReadOnly))
		return {};

	const QByteArray namedRef = ' ' + ref;
	while (!packed.atEnd())
	{
		// "<sha> <ref>"; a peeled tag's "^<sha>" line names no ref and so cannot match
		const QByteArray line = packed.readLine().trimmed();
		if (line.endsWith(namedRef))
			return QString::fromLatin1(line.left(line.indexOf(' ')));
	}
	return {};
}

// Whether a line-endings-only change shows as a change is a display setting.
// The same flags go into every shown diff and every line count, so they agree.
// Either way the row still lists as modified and commits its working-tree content verbatim.
QStringList eolDisplayFlags()
{
	return QSettings{}.value(Settings::ShowLineEndingOnlyChangesKey, Settings::ShowLineEndingOnlyChangesDefault).toBool()
		? QStringList{} : QStringList{ QStringLiteral("--ignore-cr-at-eol") };
}

// The flags of every diff shown as a patch: ChangeSetDiff cuts its sections at the a/ and b/ prefixes,
// which a diff.noprefix config would otherwise drop
QStringList patchDisplayFlags()
{
	return eolDisplayFlags() + QStringList{ QStringLiteral("--src-prefix=a/"), QStringLiteral("--dst-prefix=b/") };
}

QStringList trackedChangeCountsArgs(const QString& base)
{
	return trackedDiffArgs(base, QStringLiteral("--numstat"), eolDisplayFlags());
}

// Shared by the run against HEAD and the empty-tree run that replaces it on an unborn HEAD: both parse into
// one plan, so the flags must match.
// --raw rather than --name-status for the modes: a gitlink among the changes is a nested submodule.
// No --ignore-submodules, unlike the row listing: the restore destroys dirt inside a nested submodule as
// surely as it does a moved pointer, so both must show up here.
QStringList discardPlanDiffArgs(const QString& base)
{
	return { QStringLiteral("diff"), QStringLiteral("--raw"), QStringLiteral("--no-abbrev"),
		QStringLiteral("-M"), QStringLiteral("-z"), base };
}

// Shared by the name listing and the line counts of one commit's files, for the same reason as trackedDiffArgs
QStringList commitFilesArgs(const QString& sha, const QString& outputFormat, const QStringList& extraFlags)
{
	QStringList args = { QStringLiteral("show"), outputFormat, QStringLiteral("-M"), QStringLiteral("-z"),
		QStringLiteral("--format=") };
	args += extraFlags;
	args << sha;
	return args;
}

// The base of every commit-listing query; the caller appends the walk.
// --date-order: no commit above any of its children, which the graph needs; otherwise by commit date, so parallel
// branches interleave. The default order only guarantees the former against the child a commit was first reached
// through, and --topo-order lists each branch as one block.
QStringList commitLogArgs(int maxCommits)
{
	return { QStringLiteral("log"), QStringLiteral("-z"), QStringLiteral("--date-order"),
		QStringLiteral("--max-count=%1").arg(maxCommits),
		QStringLiteral("--format=") + QLatin1String(Git::CommitLogFormat) };
}

// -S counts occurrences and takes the term literally. -G matches patch lines and takes a regex that
// --fixed-strings does not apply to, so the term has to be escaped (an unescaped `foo(` aborts the query).
void appendPickaxe(QStringList& args, const Repository::LogQuery& query, bool countChangesOnly)
{
	if (query.contentSearch.isEmpty())
		return;

	args << (countChangesOnly ? QStringLiteral("-S") + query.contentSearch
		: QStringLiteral("-G") + escapedForRegex(query.contentSearch));
	if (query.ignoreCase)
		args << QStringLiteral("-i");
}

// Every ref: not --all, which also walks refs/stash and refs/notes. HEAD by name: a detached checkout is on no branch.
// Every ref with followRenames: git's default of HEAD alone. --follow tracks one path and rewrites it at each rename it
// crosses, so a second tip in the walk carries that path onto a line of history that never held it.
// `upstreamSha`: CheckedOut only, walked beside HEAD unless empty.
void appendRevisionScope(QStringList& args, const Repository::LogQuery& query, const QString& upstreamSha)
{
	using Scope = Repository::LogQuery::Scope;
	switch (query.scope)
	{
	case Scope::EveryRef:
		if (!query.followRenames)
			args << QStringLiteral("--branches") << QStringLiteral("--tags") << QStringLiteral("--remotes") << QStringLiteral("HEAD");
		break;
	case Scope::CheckedOut:
		args << QStringLiteral("HEAD");
		if (!upstreamSha.isEmpty())
			args << upstreamSha;
		break;
	case Scope::Tip:
		args << query.tip;
		break;
	}
}

// Must come last: the pathspec closes the argument list. Always present: without it a branch named like a file
// in the worktree is an ambiguous argument.
void appendPathLimit(QStringList& args, const Repository::LogQuery& query)
{
	assert_r(!query.followRenames || query.paths.size() == 1); // --follow takes exactly one path
	if (query.followRenames)
		args << QStringLiteral("--follow");
	args << QStringLiteral("--") << query.paths;
}

QSet<QString> shaSet(const QByteArray& output)
{
	const QStringList shas = Git::parseLineList(output);
	return QSet<QString>{ shas.begin(), shas.end() };
}

// `maxOutputBytes` of 0 leaves the answer unbounded; see Job::limitOutput
Vcs::Query runQuery(const QString& workDir, QStringList args, const QObject* context, Vcs::Callback callback,
	qint64 maxOutputBytes = 0)
{
	Vcs::Job* job = Git::run(workDir, std::move(args), context, std::move(callback), {}, /*readOnlyQuery=*/true);
	job->limitOutput(maxOutputBytes);
	return Vcs::Query{ job };
}

// Runs a commit-listing query, `args` holding everything before the walk.
// A CheckedOut walk without followRenames also covers the upstream, resolved first: a walk naming @{upstream} fails where there is none.
Vcs::Query runWalk(const QString& workDir, QStringList args, const Repository::LogQuery& query, const QObject* context, Vcs::Callback callback)
{
	if (query.scope != Repository::LogQuery::Scope::CheckedOut || query.followRenames)
	{
		appendRevisionScope(args, query, {});
		appendPathLimit(args, query);
		return runQuery(workDir, std::move(args), context, std::move(callback));
	}

	Vcs::Query walk;
	walk.attach(Git::run(workDir, { QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("-q"), QStringLiteral("@{upstream}") }, context,
		[walk, workDir, args = std::move(args), query, context, callback = std::move(callback)](const ProcessResult& upstream) mutable {
			// Fails on a detached HEAD, a branch with no upstream, and one whose upstream ref is gone
			appendRevisionScope(args, query, upstream.ok ? QString::fromLatin1(upstream.out.trimmed()) : QString{});
			appendPathLimit(args, query);
			walk.attach(Git::run(workDir, std::move(args), context, std::move(callback), {}, /*readOnlyQuery=*/true));
		}, {}, /*readOnlyQuery=*/true));
	return walk;
}

// A submodule the push plan visits. Filled as the scan answers and read only once every query has, so the
// plan does not depend on the order they finished in.
struct SubmoduleScan
{
	QString workDir;
	QString displayPath; // relative to the repository the push was asked of
	QString branch;      // what a push inside it would publish; read only for a submodule that needs one
	QStringList pushUrls; // where that push goes; read only for a submodule that needs one. Empty where git names none
	bool needsPush = false;
	std::vector<std::shared_ptr<SubmoduleScan>> children;
};

struct PushPlanRun
{
	std::shared_ptr<SubmoduleScan> root = std::make_shared<SubmoduleScan>();
	QString refusal; // why no plan can be formed; the first one stands
	QString branch; // the repository's own; empty while HEAD is detached
	// PushMode::OneByOne and UpTo: the repository's own commits, oldest first, and where each is pushed
	QStringList ownCommits;
	QString remote;
	QString remoteRef;

	void refuse(const QString& reason)
	{
		if (refusal.isEmpty())
			refusal = reason;
	}
};

// Appends a step for every submodule under `node` that needs a push, and returns the indexes of the steps of `node`'s own children.
// A submodule's step waits for the steps of the submodules nested in it: its tree references commits that live in them.
// It also waits for the last earlier step that pushes to one of its URLs: of two pushes moving one ref of one remote at the
// same time, the remote rejects one.
std::vector<size_t> appendSubmodulePushSteps(const SubmoduleScan& node, std::vector<PushStep>& steps, std::map<QString, size_t>& lastStepByPushUrl)
{
	std::vector<size_t> childSteps;
	for (const std::shared_ptr<SubmoduleScan>& child : node.children)
	{
		if (!child->needsPush)
			continue; // nothing nested in it was scanned

		std::vector<size_t> prerequisites = appendSubmodulePushSteps(*child, steps, lastStepByPushUrl);
		const size_t index = steps.size();
		for (const QString& url : child->pushUrls)
		{
			const auto [lastStep, isFirstPushToUrl] = lastStepByPushUrl.try_emplace(url, index);
			if (isFirstPushToUrl)
				continue;
			if (std::ranges::find(prerequisites, lastStep->second) == prerequisites.end())
				prerequisites.push_back(lastStep->second);
			lastStep->second = index;
		}
		steps.push_back({ .workDir = child->workDir, .subject = child->displayPath, .branch = child->branch, .prerequisites = std::move(prerequisites) });
		childSteps.push_back(index);
	}
	return childSteps;
}

// The URLs a plain push of `node`'s branch goes to
void readPushUrls(const std::shared_ptr<SubmoduleScan>& node, QueryRound round)
{
	round.launch(node->workDir, { QStringLiteral("for-each-ref"), QStringLiteral("--format=%(push:remotename)"), QStringLiteral("refs/heads/") + node->branch },
		[node, round](const ProcessResult& forEachRef) mutable {
			if (!forEachRef.ok)
				return;
			// Empty where no configuration names a remote: a push then goes to origin, and so does the retry that sets an upstream
			QString remote = QString::fromUtf8(forEachRef.out.trimmed());
			if (remote.isEmpty())
				remote = QStringLiteral("origin");
			round.launch(node->workDir, { QStringLiteral("remote"), QStringLiteral("get-url"), QStringLiteral("--push"), QStringLiteral("--all"), remote },
				[node](const ProcessResult& getUrl) {
					if (getUrl.ok)
						node->pushUrls = Git::parseLineList(getUrl.out);
				});
		});
}

// For a plain push inside a submodule to publish its recorded commit, it must be on a branch, and that branch
// must contain the commit
void requirePushableBranch(const std::shared_ptr<PushPlanRun>& run, const std::shared_ptr<SubmoduleScan>& node,
	const QString& recordedSha, QueryRound round)
{
	round.launch(node->workDir, { QStringLiteral("symbolic-ref"), QStringLiteral("--short"), QStringLiteral("-q"), QStringLiteral("HEAD") },
		[run, node, round](const ProcessResult& r) {
			node->branch = QString::fromUtf8(r.out.trimmed());
			if (!r.ok || node->branch.isEmpty())
				run->refuse(QObject::tr("Submodule '%1' has commits to push but is not on a branch.\n"
					"Open it and check out a branch first.").arg(node->displayPath));
			else
				readPushUrls(node, round);
		});
	round.launch(node->workDir, { QStringLiteral("merge-base"), QStringLiteral("--is-ancestor"), recordedSha, QStringLiteral("HEAD") },
		[run, node](const ProcessResult& r) {
			if (!r.ok)
				run->refuse(QObject::tr("Submodule '%1' is checked out at a commit that does not contain the commit recorded "
					"for it, so pushing its current branch would not publish the recorded commit.\n"
					"Open it and check out a branch that contains the recorded commit.").arg(node->displayPath));
		});
}

// Scans every gitlink in `parent`'s `commit`, recursing into those whose recorded commit no remote has; nested ones are read from HEAD.
// A submodule whose recorded commit is published needs no push, and neither does anything nested in it: the
// commit could not have been published while what it references was not.
void scanSubmodulesForPush(const std::shared_ptr<PushPlanRun>& run, const std::shared_ptr<SubmoduleScan>& parent, const QString& commit,
	QueryRound round)
{
	round.launch(parent->workDir, { QStringLiteral("ls-tree"), QStringLiteral("-r"), QStringLiteral("-z"), commit },
		[run, parent, round](const ProcessResult& lsTree) mutable {
			if (!lsTree.ok)
				return; // unborn HEAD: no gitlinks, and nothing to push

			for (const Git::GitlinkEntry& gitlink : Git::parseGitlinkEntries(lsTree.out))
			{
				const QString workDir = parent->workDir + QLatin1Char('/') + gitlink.path;
				if (!QFileInfo::exists(workDir + QStringLiteral("/.git")))
					continue; // never initialized

				auto node = std::make_shared<SubmoduleScan>();
				node->workDir = workDir;
				node->displayPath = parent->displayPath.isEmpty() ? gitlink.path
					: parent->displayPath + QLatin1Char('/') + gitlink.path;
				parent->children.push_back(node);

				// git's own on-demand test: the recorded commit is unpublished if no remote reaches it
				round.launch(workDir, { QStringLiteral("rev-list"), QStringLiteral("-n"), QStringLiteral("1"),
						gitlink.sha, QStringLiteral("--not"), QStringLiteral("--remotes") },
					[run, node, round, sha = gitlink.sha](const ProcessResult& revList) {
						// A recorded commit this clone does not have came from a remote, so a remote has it
						if (!revList.ok || revList.out.trimmed().isEmpty())
							return;

						node->needsPush = true;
						requirePushableBranch(run, node, sha, round);
						scanSubmodulesForPush(run, node, QStringLiteral("HEAD"), round);
					});
			}
		});
}

// Refuses the plan, saying why `commit` is not on the line a push by commit steps through
void explainCommitNotPushable(const std::shared_ptr<PushPlanRun>& run, const QString& workDir, const QString& commit,
	const QString& upstream, const QString& branch, QueryRound round)
{
	// `merge-base --is-ancestor`: exit 0 is yes, 1 is no, anything else a failure
	const auto answered = [](const ProcessResult& r) { return r.ok || (r.outcome == ProcessOutcome::Exited && r.exitCode == 1); };
	round.launch(workDir, { QStringLiteral("merge-base"), QStringLiteral("--is-ancestor"), commit, upstream },
		[=](const ProcessResult& inUpstream) mutable {
			if (!answered(inUpstream))
			{
				run->refuse(inUpstream.errorText());
				return;
			}
			if (inUpstream.ok)
			{
				run->refuse(QObject::tr("This commit is on the upstream of '%1' already.").arg(branch));
				return;
			}
			round.launch(workDir, { QStringLiteral("merge-base"), QStringLiteral("--is-ancestor"), commit, QStringLiteral("refs/heads/") + branch },
				[=](const ProcessResult& inBranch) {
					if (!answered(inBranch))
						run->refuse(inBranch.errorText());
					else if (!inBranch.ok)
						run->refuse(QObject::tr("This commit is not on the checked-out branch '%1', the only branch pushed from here.\n"
							"Check out a branch that contains it first.").arg(branch));
					else
						run->refuse(QObject::tr("This commit is on '%1', but not on its first-parent line descending from its upstream: "
							"it came in with a merge, or precedes a merge of the upstream. Only the commits on that line are pushed on their own.\n"
							"This one is published by pushing the merge that brings it into the line.").arg(branch));
				});
		});
}

// The repository's own steps of a push by commit: the commits on the branch's first-parent line that descend from the upstream,
// oldest first. All of them, or only `upToCommit` where given.
// A commit not descending from the upstream, such as one before a merge of it, cannot fast-forward the upstream alone.
// Only the upstream is pushed to: a plain push may be configured elsewhere, and git exposes no destination ref for that.
void planCommitPushes(const std::shared_ptr<PushPlanRun>& run, const QString& workDir, const QString& upToCommit, QueryRound round)
{
	if (run->branch.isEmpty())
	{
		run->refuse(QObject::tr("Not on a branch, so there is no upstream to push commits to."));
		return;
	}

	const QString branch = run->branch;
	const QString branchRef = QStringLiteral("refs/heads/") + branch;
	round.launch(workDir, { QStringLiteral("for-each-ref"), QStringLiteral("--format=") + QLatin1String(Git::BranchPushTargetFormat), branchRef },
		[run, workDir, upToCommit, branch, branchRef, round](const ProcessResult& forEachRef) mutable {
			if (!forEachRef.ok)
			{
				run->refuse(forEachRef.errorText());
				return;
			}
			const std::optional<Git::BranchPushTarget> target = Git::parseBranchPushTarget(forEachRef.out);
			if (!target || target->upstream.isEmpty())
			{
				run->refuse(QObject::tr("The branch '%1' has no upstream to push commits to.\nPush it once to set one.").arg(branch));
				return;
			}
			if (target->push != target->upstream)
			{
				run->refuse(QObject::tr("A push of the branch '%1' is configured to go somewhere other than its upstream "
					"(remote.pushDefault, branch.%1.pushRemote or push.default). Pushing one by one or up to a commit only pushes to the upstream.")
					.arg(branch));
				return;
			}

			run->remote = target->remote;
			run->remoteRef = target->remoteRef;
			round.launch(workDir, { QStringLiteral("rev-list"), QStringLiteral("--reverse"), QStringLiteral("--first-parent"),
					QStringLiteral("--ancestry-path"), target->upstream + QStringLiteral("..") + branchRef },
				[run, workDir, upToCommit, branch, upstream = target->upstream, round](const ProcessResult& revList) {
					if (!revList.ok)
					{
						run->refuse(revList.errorText());
						return;
					}
					const QStringList line = Git::parseLineList(revList.out);
					if (upToCommit.isEmpty())
					{
						run->ownCommits = line;
						if (line.isEmpty())
							run->refuse(QObject::tr("No commit of the branch '%1' can be pushed to its upstream on its own: "
								"everything is pushed already, or the branch has diverged from the upstream.").arg(branch));
					}
					else if (line.contains(upToCommit))
						run->ownCommits = { upToCommit };
					else
						explainCommitNotPushable(run, workDir, upToCommit, upstream, branch, round);
				});
		});
}

// Glob metacharacters in a file name must stay literal; '#' and '!' are special at line start.
// git drops trailing spaces that are not escaped, so each one is; a trailing tab is kept.
QString escapedForGitIgnore(const QString& text)
{
	QString out = backslashEscaped(text, u"\\*?[]");
	qsizetype trailingSpaces = 0;
	while (trailingSpaces < out.size() && out.at(out.size() - 1 - trailingSpaces) == QLatin1Char(' '))
		++trailingSpaces;
	out.chop(trailingSpaces);
	for (qsizetype i = 0; i < trailingSpaces; ++i)
		out += QLatin1String("\\ ");

	if (out.startsWith(QLatin1Char('#')) || out.startsWith(QLatin1Char('!')))
		out.prepend(QLatin1Char('\\'));
	return out;
}

} // namespace

struct GitRepository::RefreshRun
{
	Git::BranchHeader header;
	QString headMessage;
	std::vector<CommitFileChange> diffEntries;
	std::map<QString, LineCounts> changeCounts; // by path; only the tracked changes have one
	QStringList untracked; // a nested repository with a trailing '/'
	QStringList ignoredDirectories; // ignored as a whole
	QStringList submodules; // repo-relative paths of the gitlink entries
	std::map<QString, SubmoduleContent> submoduleContent; // only the submodules that were queried at all
	// Detached only: the listings and HEAD's unpublished history the options are selected from, then the options with their counts
	std::vector<Git::LocalBranchRef> localBranches;
	std::vector<Git::RemoteBranchRef> relatedRemotes; // containing HEAD; where none does, containing HEAD's fork point
	bool remoteBranchesExist = false;
	int refListingsPending = 3;
	Git::UnpublishedHistory unpublishedHistory; // read only when no remote-tracking branch contains HEAD
	Git::ReattachOptions reattachOptions;
	QStringList unpushedSubjects;
	QStringList conflicted; // paths with unmerged index entries
	int headParentCount = 0;

	QString failure; // why this run cannot become the state
	// Separate from `failure`: on an unborn HEAD the tracked-changes query against HEAD is expected to fail,
	// and the re-run against the empty tree answers in its place
	QString trackedError;

	void noteFailure(const ProcessResult& result)
	{
		if (failure.isEmpty())
			failure = result.errorText();
	}
};

GitRepository::GitRepository(QString rootPath, QObject* parent) :
	Repository(std::move(rootPath), parent)
{
}

void GitRepository::startRefresh()
{
	auto run = std::make_shared<RefreshRun>();
	_run = run;
	_gitDirectoryProbe.forget();

	// The independent base queries, plus the one-time per-repository resolutions
	QueryRound round{ Git::readOnlyQueries(this), [self = QPointer<GitRepository>{ this }, run] {
		if (self)
			self->startDependentQueries(run);
	} };

	if (_gitDir.isEmpty())
	{
		round.launch(path(), gitDirectoriesArgs(),
			[this, run](const ProcessResult& r) {
				// Without the git dir a merge in progress is indistinguishable from none
				if (!r.ok)
					run->noteFailure(r);
				else if (!setGitDirectories(r.out))
					run->failure = unreadGitDirectoriesError(r.out);
			});
	}
	if (_emptyTreeSha.isEmpty())
	{
		// Stands in for HEAD where there is none. The sha depends only on the hash algorithm, and git resolves
		// the object in every repository, so nothing has to be written.
		round.launch(path(), { QStringLiteral("hash-object"), QStringLiteral("-t"), QStringLiteral("tree"), QStringLiteral("--stdin") },
			[this](const ProcessResult& r) { _emptyTreeSha = QString::fromUtf8(r.out.trimmed()); });
	}
	round.launch(path(), refreshStatusArgs(),
		[run](const ProcessResult& r) {
			if (r.ok)
			{
				run->header = Git::parseBranchHeader(r.out);
				run->conflicted = Git::parseUnmergedPaths(r.out);
				Git::UntrackedListing listing = Git::parseUntrackedListing(r.out);
				run->untracked = std::move(listing.untracked);
				run->ignoredDirectories = std::move(listing.ignoredDirectories);
			}
			else
				run->noteFailure(r); // an unread header would parse as "on a branch, born"
		});
	// HEAD's message for the message header and the undo action, and its parent count for the undo action.
	// Fails on an unborn branch, by design.
	// Parents first: %P is always one line, possibly empty, and the message is everything after it.
	round.launch(path(), { QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%P%n%B") },
		[run](const ProcessResult& r) {
			const qsizetype parentsEnd = r.out.indexOf('\n');
			if (parentsEnd < 0)
				return;

			const QByteArray parents = r.out.first(parentsEnd).simplified();
			run->headParentCount = parents.isEmpty() ? 0 : int(parents.count(' ')) + 1;
			run->headMessage = QString::fromUtf8(r.out.sliced(parentsEnd + 1)).trimmed();
		});
	round.launch(path(), trackedChangesArgs(QStringLiteral("HEAD")),
		[run](const ProcessResult& r) {
			if (r.ok)
				run->diffEntries = Git::parseNameStatusZ(r.out);
			else
				run->trackedError = r.errorText(); // fails on an unborn HEAD by design; the empty-tree re-run answers instead
		});
	// Failure costs the rows their counts, which is a shorter answer rather than a wrong one
	round.launch(path(), trackedChangeCountsArgs(QStringLiteral("HEAD")),
		[run](const ProcessResult& r) { run->changeCounts = Git::parseNumstatZ(r.out); });
	round.launch(path(), Git::submoduleListingArgs(),
		[run](const ProcessResult& r) {
			if (r.ok)
				run->submodules = Git::parseGitlinkPaths(r.out);
			else
				run->noteFailure(r); // unread, every gitlink would become an ordinary file that discarding may overwrite
		});
}

// The unborn fallback, the detached-HEAD reattach candidates, per-submodule dirtiness, the unpushed subjects.
// All independent of each other.
void GitRepository::startDependentQueries(const std::shared_ptr<RefreshRun>& run)
{
	QueryRound round{ Git::readOnlyQueries(this), [self = QPointer<GitRepository>{ this }] {
		if (self)
			self->finishRefresh();
	} };

	// Unborn: re-run the tracked-changes queries against the empty tree, the first commit's parent tree anyway
	if (run->header.oid == QLatin1String("(initial)"))
	{
		if (_emptyTreeSha.isEmpty())
			run->trackedError = QObject::tr("Could not resolve the empty tree; without it the changes of a repository with no commits cannot be listed.");
		else
		{
			round.launch(path(), trackedChangesArgs(_emptyTreeSha),
				[run](const ProcessResult& r) {
					if (!r.ok)
					{
						run->trackedError = r.errorText();
						return;
					}
					run->diffEntries = Git::parseNameStatusZ(r.out);
					run->trackedError.clear(); // the first-round failure was the expected one
				});
			round.launch(path(), trackedChangeCountsArgs(_emptyTreeSha),
				[run](const ProcessResult& r) { run->changeCounts = Git::parseNumstatZ(r.out); });
		}
	}

	if (run->header.head == QLatin1String("(detached)"))
	{
		// Every failure fails the run: the strip states what the queries found, and an unread one would read as nothing found.
		auto selectAndCountCandidates = [run, round, workDir = path()]() mutable {
			run->reattachOptions = Git::reattachOptions(run->header.oid, run->localBranches, run->relatedRemotes, run->unpublishedHistory);
			std::vector<ReattachCandidate>& candidates = run->reattachOptions.candidates;
			for (size_t i = 0; i < candidates.size(); ++i)
			{
				if (candidates[i].kind == ReattachCandidate::Kind::AtHead)
					continue; // zero both ways

				round.launch(workDir, Git::reattachCountArgs(candidates[i]), [run, i](const ProcessResult& r) {
					if (!r.ok)
						return run->noteFailure(r);
					const std::optional<std::pair<int, int>> counts = Git::parseLeftRightCount(r.out);
					if (!counts)
					{
						if (run->failure.isEmpty())
							run->failure = QObject::tr("Unexpected commit count: %1").arg(QString::fromUtf8(r.out.trimmed()));
						return;
					}
					run->reattachOptions.candidates[i].refOnlyCommits = counts->first;
					run->reattachOptions.candidates[i].headOnlyCommits = counts->second;
				});
			}
		};
		// Called by each listing as it answers; the last one goes on to the selection within this round
		auto afterListing = [run, round, workDir = path(), selectAndCountCandidates]() mutable {
			if (--run->refListingsPending > 0 || !run->failure.isEmpty())
				return;
			// A remote-tracking branch containing HEAD leaves no commit of HEAD's unpublished.
			// Without remote-tracking branches every commit is unpublished: the walk would cover the whole first-parent line for nothing.
			if (!run->relatedRemotes.empty() || !run->remoteBranchesExist)
				return selectAndCountCandidates();

			round.launch(workDir, Git::unpublishedHistoryArgs(), [run, round, workDir, selectAndCountCandidates](const ProcessResult& r) mutable {
				if (!r.ok)
					return run->noteFailure(r);
				run->unpublishedHistory = Git::parseUnpublishedHistory(r.out);
				if (run->unpublishedHistory.forkPoint.isEmpty())
					return selectAndCountCandidates();

				round.launch(workDir, Git::remoteBranchesContainingArgs(run->unpublishedHistory.forkPoint),
					[run, selectAndCountCandidates](const ProcessResult& listing) mutable {
						if (!listing.ok)
							return run->noteFailure(listing);
						run->relatedRemotes = Git::parseRemoteBranchRefs(listing.out);
						selectAndCountCandidates();
					});
			});
		};

		round.launch(path(), { QStringLiteral("for-each-ref"), QStringLiteral("--format=") + QLatin1String(Git::LocalBranchRefFormat),
				QStringLiteral("refs/heads") },
			[run, afterListing](const ProcessResult& r) mutable {
				if (r.ok)
					run->localBranches = Git::parseLocalBranchRefs(r.out);
				else
					run->noteFailure(r);
				afterListing();
			});
		round.launch(path(), Git::remoteBranchesContainingArgs(QStringLiteral("HEAD")),
			[run, afterListing](const ProcessResult& r) mutable {
				if (r.ok)
					run->relatedRemotes = Git::parseRemoteBranchRefs(r.out);
				else
					run->noteFailure(r);
				afterListing();
			});
		round.launch(path(), { QStringLiteral("for-each-ref"), QStringLiteral("--count=1"), QStringLiteral("--format=%(refname)"),
				QStringLiteral("refs/remotes") },
			[run, afterListing](const ProcessResult& r) mutable {
				if (r.ok)
					run->remoteBranchesExist = !r.out.trimmed().isEmpty();
				else
					run->noteFailure(r);
				afterListing();
			});
	}

	for (const QString& subPath : run->submodules)
	{
		const QString workDir = path() + QLatin1Char('/') + subPath;
		if (!QFileInfo::exists(workDir + QLatin1String("/.git")))
			continue; // never initialized: the directory is empty
		round.launch(workDir, { QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("-z") },
			[run, subPath](const ProcessResult& r) {
				run->submoduleContent[subPath] = submoduleContentOf(r.ok, Git::parsePorcelainDirtiness(r.out));
			});
	}

	if (!run->header.upstream.isEmpty() && run->header.ahead > 0)
	{
		round.launch(path(), { QStringLiteral("log"), QStringLiteral("--oneline"), QStringLiteral("--no-decorate"),
				QStringLiteral("-n"), QString::number(MaxUnpushedLogEntries), QStringLiteral("@{upstream}..HEAD") },
			[run](const ProcessResult& r) { run->unpushedSubjects = Git::parseLineList(r.out); });
	}
}

void GitRepository::finishRefresh()
{
	const RefreshRun& run = *_run;

	const QString failure = !run.failure.isEmpty() ? run.failure : run.trackedError;

	RepoState state;
	std::vector<FileEntry> files;
	if (failure.isEmpty())
	{
		state = stateFromRun(run);
		files = filesFromRun(run);
		setUnwatchedDirectories(unwatchedDirectoriesFromRun(run));
	}
	state.readFailure = failure;

	_run.reset();
	completeRefresh(std::move(state), std::move(files));
}

RepoState GitRepository::stateFromRun(const RefreshRun& run) const
{
	RepoState state;
	state.unborn = run.header.oid == QLatin1String("(initial)");
	state.headSha = state.unborn ? QString{} : run.header.oid;
	state.headMessage = run.headMessage;
	state.headParentCount = run.headParentCount;
	state.detached = run.header.head == QLatin1String("(detached)");
	state.branch = state.detached ? QString{} : run.header.head;
	state.upstream = run.header.upstream;
	state.ahead = run.header.ahead;
	state.behind = run.header.behind;
	// Not on an unborn HEAD: the ab field is absent there for want of a commit, not of the upstream ref
	state.upstreamGone = !state.unborn && !run.header.upstream.isEmpty() && !run.header.aheadBehindKnown;
	state.reattachCandidates = run.reattachOptions.candidates;
	state.reattachObstacles = run.reattachOptions.obstacles;
	state.unpushedSubjects = run.unpushedSubjects;
	state.submodules = run.submodules; // ls-files lists the index, which is ordered by path

	if (!_gitDir.isEmpty())
	{
		const GitOperation operation = operationInGitDir(_gitDir);
		state.op = operation.op;
		state.opHint = operation.hint;
	}
	return state;
}

RepoOp GitRepository::probeOperation() const
{
	// The markers are complete for git; the cached value stands in only until the first refresh resolves the git dir
	return _gitDir.isEmpty() ? state().op : operationInGitDir(_gitDir).op;
}

QString GitRepository::probeHeadSha() const
{
	return _gitDir.isEmpty() ? QString{} : headShaInGitDir(_gitDir);
}

std::vector<FileEntry> GitRepository::filesFromRun(const RefreshRun& run) const
{
	std::vector<FileEntry> files;

	// Not queried means never initialized, and an empty directory holds nothing
	const auto contentOf = [&run](const QString& path) {
		const auto it = run.submoduleContent.find(path);
		return it != run.submoduleContent.end() ? it->second : SubmoduleContent::Clean;
	};

	// List membership per row would make the loop O(rows x lists)
	const QSet<QString> submodulePaths{ run.submodules.begin(), run.submodules.end() };
	const QSet<QString> conflictedPaths{ run.conflicted.begin(), run.conflicted.end() };
	QSet<QString> submoduleRowPaths; // the moved-pointer rows, for the dedup below

	// Tracked changes; a diff row at a submodule path is a moved pointer
	for (const CommitFileChange& diffEntry : run.diffEntries)
	{
		FileEntry entry;
		entry.path = diffEntry.path;
		entry.oldPath = diffEntry.oldPath;
		entry.type = diffEntry.type;
		if (submodulePaths.contains(diffEntry.path))
		{
			entry.isSubmodule = true;
			entry.pointerMoved = true;
			entry.content = contentOf(diffEntry.path);
			submoduleRowPaths.insert(diffEntry.path);
		}
		else
		{
			// The diff cannot tell a conflict from an edit; the unmerged index entries can
			if (conflictedPaths.contains(diffEntry.path))
				entry.type = ChangeType::Conflicted;
			if (const auto it = run.changeCounts.find(diffEntry.path); it != run.changeCounts.end())
				entry.lineCounts = it->second;
		}
		files.push_back(std::move(entry));
	}

	// A UD conflict (modified here, deleted there) leaves the worktree equal to HEAD, so the diff has no
	// row for it; the unmerged list is the only evidence
	for (const QString& conflictedPath : run.conflicted)
	{
		if (std::ranges::none_of(files, [&](const FileEntry& f) { return f.path == conflictedPath; }))
			files.push_back({ .path = conflictedPath, .type = ChangeType::Conflicted });
	}

	// status does not descend into a directory holding a repository: it lists the directory, with a trailing slash
	for (const QString& path : run.untracked)
	{
		const bool isRepository = path.endsWith(QLatin1Char('/'));
		files.push_back({ .path = isRepository ? path.chopped(1) : path, .type = ChangeType::Untracked, .isUntrackedRepository = isRepository });
	}

	// Submodules with an unmoved pointer but blocking content get a row too, so the state is visible and the
	// row double-clickable. Untracked-only content does not earn a row.
	for (const QString& subPath : run.submodules)
	{
		FileEntry entry{ .path = subPath, .isSubmodule = true, .content = contentOf(subPath) };
		if (!entry.contentBlocksPointer())
			continue;
		if (submoduleRowPaths.contains(subPath))
			continue; // already present as a moved-pointer row
		files.push_back(std::move(entry));
	}
	return files;
}

void GitRepository::commit(const QString& message, const QStringList& pathspec, const QStringList& untrackedPaths, Vcs::Answer<void> onDone)
{
	// The steps below pass ProcessResults between them (the rollback reports the commit's result, not its
	// own), so the conversion to an Answer happens once, here
	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	const auto messageFile = Vcs::openMessageFile(message.toUtf8(), this, report);
	if (!messageFile)
		return;

	// The index is made to hold exactly this commit, then restored to what it was
	const auto prepareIndexThenCommit = [this, messageFile, pathspec, untrackedPaths, report](const ProcessResult& stagedResult) {
		if (!stagedResult.ok)
		{
			report(stagedResult); // nothing touched yet, nothing to restore
			return;
		}

		const CommitIndexPlan plan = plannedIndexChange(Git::parseStagedRawZ(stagedResult.out), pathspec);

		// Every step from the reset on ends here, with whichever result ended the commit
		const auto restoreThenReport = [this, untrackedPaths, savedEntries = plan.savedEntries, report](const ProcessResult& result) {
			if (savedEntries.isEmpty())
			{
				rollBackAddThenReport(path(), this, untrackedPaths, result, report);
				return;
			}
			Git::run(path(), { QStringLiteral("update-index"), QStringLiteral("-z"), QStringLiteral("--index-info") }, this,
				[this, untrackedPaths, result, report](const ProcessResult&) {
					rollBackAddThenReport(path(), this, untrackedPaths, result, report);
				}, savedEntries);
		};

		const auto runCommit = [this, messageFile, restoreThenReport] {
			// The callback keeps the message file alive until git has read it
			Git::run(path(), { QStringLiteral("commit"), QStringLiteral("-F"), messageFile->fileName() }, this,
				[messageFile, restoreThenReport](const ProcessResult& result) { restoreThenReport(result); });
		};

		const auto addThenCommit = [this, addPaths = plan.addPaths, runCommit, restoreThenReport] {
			if (addPaths.isEmpty()) // every checked path is staged as deleted, so the index already holds the commit
			{
				runCommit();
				return;
			}
			Git::run(path(), { QStringLiteral("add"), QStringLiteral("--pathspec-from-file=-"), QStringLiteral("--pathspec-file-nul") }, this,
				[runCommit, restoreThenReport](const ProcessResult& result) {
					if (result.ok)
						runCommit();
					else
						restoreThenReport(result);
				}, Git::nulJoinedPaths(addPaths));
		};

		if (plan.resetPaths.isEmpty())
		{
			addThenCommit();
			return;
		}
		Git::run(path(), { QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--pathspec-from-file=-"),
				QStringLiteral("--pathspec-file-nul") }, this,
			[addThenCommit, restoreThenReport](const ProcessResult& result) {
				if (result.ok)
					addThenCommit();
				else
					restoreThenReport(result);
			}, Git::nulJoinedPaths(plan.resetPaths));
	};

	Git::run(path(), { QStringLiteral("diff"), QStringLiteral("--cached"), QStringLiteral("--raw"), QStringLiteral("--no-abbrev"),
		QStringLiteral("--no-renames"), QStringLiteral("-z"), diffBase() }, this, prepareIndexThenCommit, {}, /*readOnlyQuery=*/true);
}

void GitRepository::commitMergeState(const QString& message, const QStringList& untrackedPaths, Vcs::Answer<void> onDone)
{
	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	const auto messageFile = Vcs::openMessageFile(message.toUtf8(), this, report);
	if (!messageFile)
		return;

	const auto runCommit = [this, messageFile, untrackedPaths, report] {
		// No pathspec: the index already holds the merge result. add -u above staged the working tree over it,
		// so every conflict must already have been marked resolved (see the declaration)
		Git::run(path(), { QStringLiteral("commit"), QStringLiteral("-F"), messageFile->fileName() }, this,
			[this, messageFile, untrackedPaths, report](const ProcessResult& result) {
				// Only the untracked add is rolled back: resetting a tracked path would drop the resolution
				// staged for it
				rollBackAddThenReport(path(), this, untrackedPaths, result, report);
			});
	};

	const auto addUntracked = [this, untrackedPaths, runCommit, report] {
		if (untrackedPaths.isEmpty())
		{
			runCommit();
			return;
		}
		Git::run(path(), { QStringLiteral("add"), QStringLiteral("--pathspec-from-file=-"), QStringLiteral("--pathspec-file-nul") }, this,
			[runCommit, report](const ProcessResult& result) {
				if (result.ok)
					runCommit();
				else
					report(result);
			}, Git::nulJoinedPaths(untrackedPaths));
	};

	Git::run(path(), { QStringLiteral("add"), QStringLiteral("-u") }, this,
		[addUntracked, report](const ProcessResult& result) {
			if (result.ok)
				addUntracked();
			else
				report(result);
		});
}

void GitRepository::undoLastCommit(Vcs::Answer<void> onDone)
{
	// --soft rather than the default --mixed: a path-limited commit never used the index, so leaving it alone
	// restores exactly the state the commit was made from, and keeps whatever another tool staged
	Git::run(path(), { QStringLiteral("reset"), QStringLiteral("--soft"), QStringLiteral("HEAD~1") },
		this, Vcs::reporting(std::move(onDone)));
}

void GitRepository::abortOperation(Vcs::Answer<void> onDone)
{
	// Read at action time rather than carried in the state: the git directory is the current answer for which
	// operation is running, and each is abandoned through the command that started it.
	QStringList args = operationInGitDir(_gitDir).abortArgs;
	if (args.isEmpty()) // the operation ended or changed outside the app since the refresh that enabled the action
	{
		Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("No operation to abort.")));
		return;
	}

	Git::run(path(), std::move(args), this, Vcs::reporting(std::move(onDone)));
}

void GitRepository::continueOperation(Vcs::Answer<void> onDone)
{
	// `rebase --continue` has no --no-edit and opens the user's editor on the message, waiting for it to close
	QStringList args = operationInGitDir(_gitDir).continueArgs;
	if (args.isEmpty()) // the operation ended or changed outside the app since the refresh that enabled the action
	{
		Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("No operation to continue.")));
		return;
	}

	Git::run(path(), std::move(args), this, Vcs::reporting(std::move(onDone)));
}

void GitRepository::planContinue(const QString& message, Vcs::Answer<ContinuePlan> onDone)
{
	const QStringList args = operationInGitDir(_gitDir).continueArgs;
	if (args.isEmpty()) // the operation ended or changed outside the app since the refresh that enabled the action
	{
		Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("No operation to continue.")));
		return;
	}

	// As in Git::run(): the setting varies by machine
	const auto command = [](const QStringList& arguments) {
		return ContinuePlan::Command{ Git::executablePath(), QStringList{ QStringLiteral("-c"), QStringLiteral("submodule.recurse=false") } + arguments };
	};
	const ContinuePlan withoutMessage{ .next = command(args) };
	if (message.trimmed().isEmpty() || !rebaseStoppedBeforeCommitting(_gitDir))
	{
		Vcs::answerLater(this, std::move(onDone), withoutMessage);
		return;
	}

	struct Stop
	{
		bool staged = false;
		bool unstaged = false;
		QStringList authorAndDate;
		QString failure; // of any of the queries
	};
	const auto stop = std::make_shared<Stop>();
	QueryRound round{ Git::readOnlyQueries(this), [self = QPointer<GitRepository>{ this }, stop, message, withoutMessage, command, onDone = std::move(onDone)] {
		if (!self)
			return; // the round also ends when its context dies

		if (!stop->failure.isEmpty())
		{
			onDone(std::unexpected(stop->failure));
			return;
		}
		// Nothing staged: there is no commit to make, and --continue drops the step.
		// Something unstaged: --continue refuses, and must do so before the commit is made.
		if (!stop->staged || stop->unstaged)
		{
			onDone(withoutMessage);
			return;
		}

		const std::shared_ptr<QTemporaryFile> messageFile = Vcs::openMessageFile(message.toUtf8(), self,
			[onDone](const ProcessResult& failure) { onDone(std::unexpected(failure.errorText())); });
		if (!messageFile)
			return;

		// --cleanup=scissors: the default one drops the message's lines that start with '#'.
		// --no-verify: --continue runs no pre-commit and commit-msg hooks for the commits it makes.
		// --author, --date: a plain commit would make the user the author of someone else's commit.
		ContinuePlan plan = withoutMessage;
		plan.commit = command({ QStringLiteral("commit"), QStringLiteral("--edit"), QStringLiteral("--cleanup=scissors"), QStringLiteral("--no-verify"),
			QStringLiteral("-F"), messageFile->fileName(), QStringLiteral("--author=") + stop->authorAndDate[0], QStringLiteral("--date=") + stop->authorAndDate[1] });
		plan.messageFile = messageFile;
		onDone(std::move(plan));
	} };

	// `git diff --quiet` exits with 1 where there is a difference
	const auto readDifference = [stop](bool Stop::* differs) {
		return [stop, differs](const ProcessResult& result) {
			if (result.outcome != ProcessOutcome::Exited || result.exitCode > 1)
				stop->failure = result.errorText();
			else
				(*stop).*differs = result.exitCode == 1;
		};
	};
	round.launch(path(), { QStringLiteral("diff"), QStringLiteral("--cached"), QStringLiteral("--quiet"), QStringLiteral("--ignore-submodules=none") },
		readDifference(&Stop::staged));
	round.launch(path(), { QStringLiteral("diff"), QStringLiteral("--quiet"), QStringLiteral("--ignore-submodules=all") }, // as --continue checks
		readDifference(&Stop::unstaged));
	round.launch(path(), { QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--no-show-signature"), QStringLiteral("--encoding=UTF-8"),
			QStringLiteral("--format=%an <%ae>%n%aI"), QStringLiteral("REBASE_HEAD") },
		[stop](const ProcessResult& result) {
			stop->authorAndDate = QString::fromUtf8(result.out).split(u'\n');
			if (!result.ok || stop->authorAndDate.size() < 2)
				stop->failure = result.errorText();
		});
}

void GitRepository::planPush(PushMode mode, const QString& upToCommit, Vcs::Answer<std::vector<PushStep>> onDone)
{
	assert_r((mode == PushMode::UpTo) == !upToCommit.isEmpty());
	auto run = std::make_shared<PushPlanRun>();
	run->root->workDir = path();

	QueryRound round{ Git::readOnlyQueries(this), [run, mode, onDone = std::move(onDone), self = QPointer<GitRepository>{ this }] {
		if (!self)
			return; // the round also ends when its context dies

		if (!run->refusal.isEmpty())
		{
			onDone(std::unexpected(run->refusal));
			return;
		}

		std::vector<PushStep> steps;
		std::map<QString, size_t> lastStepByPushUrl;
		appendSubmodulePushSteps(*run->root, steps, lastStepByPushUrl);
		// The repository's own steps wait for every step before them: their prerequisites stay unset
		if (mode == PushMode::Branch)
			steps.push_back({ .workDir = self->path(), .branch = run->branch });
		for (const QString& commit : run->ownCommits)
			steps.push_back({ .workDir = self->path(), .commit = commit, .remote = run->remote, .remoteRef = run->remoteRef });
		onDone(std::move(steps));
	} };

	scanSubmodulesForPush(run, run->root, mode == PushMode::UpTo ? upToCommit : QStringLiteral("HEAD"), round);
	round.launch(path(), { QStringLiteral("symbolic-ref"), QStringLiteral("--short"), QStringLiteral("-q"), QStringLiteral("HEAD") },
		[run, mode, upToCommit, workDir = path(), round](const ProcessResult& headRef) {
			run->branch = QString::fromUtf8(headRef.out.trimmed());
			if (mode == PushMode::Branch)
				return; // the branch only names what an upstream would be set for
			const bool detached = headRef.outcome == ProcessOutcome::Exited && headRef.exitCode == 1;
			if (!headRef.ok && !detached)
				run->refuse(headRef.errorText());
			else
				planCommitPushes(run, workDir, upToCommit, round);
		});
}

std::vector<RepositoryLocation> GitRepository::submodulesPushedBy(const std::vector<PushStep>& plan) const
{
	std::vector<RepositoryLocation> submodules;
	for (const PushStep& step : plan)
	{
		if (!step.subject.isEmpty())
			submodules.push_back({ VcsKind::Git, step.workDir });
	}
	return submodules;
}

Vcs::Job* GitRepository::runPushStep(const PushStep& step, bool setUpstream, Vcs::Callback onDone)
{
	if (!step.commit.isEmpty())
	{
		return Git::run(step.workDir, { QStringLiteral("push"), QStringLiteral("--progress"), QStringLiteral("--recurse-submodules=check"),
			step.remote, step.commit + QLatin1Char(':') + step.remoteRef }, this, std::move(onDone));
	}

	QStringList args = { QStringLiteral("push"), QStringLiteral("--progress"),
		step.subject.isEmpty() ? QStringLiteral("--recurse-submodules=on-demand") : QStringLiteral("--recurse-submodules=no") };
	if (setUpstream)
		args << QStringLiteral("--set-upstream") << QStringLiteral("origin") << QStringLiteral("HEAD");

	return Git::run(step.workDir, std::move(args), this, std::move(onDone));
}

std::optional<QString> GitRepository::missingUpstreamName(const PushStep& step, const ProcessResult& failure) const
{
	// git's own wording: a localized git is not matched, and the failure is reported like any other
	if (!QString::fromUtf8(failure.err).contains(QLatin1String("has no upstream branch")))
		return {};

	return QStringLiteral("origin/") + step.branch; // the remote runPushStep sets
}

QString GitRepository::pushCommandLabel(const PushStep& step, bool setUpstream) const
{
	if (!step.commit.isEmpty())
		return QStringLiteral("git push %1 %2:%3").arg(step.remote, step.commit, step.remoteRef);

	const QString command = setUpstream ? QStringLiteral("push --set-upstream origin HEAD") : QStringLiteral("push");
	return step.subject.isEmpty() ? QStringLiteral("git ") + command : QStringLiteral("git -C %1 %2").arg(step.subject, command);
}

void GitRepository::checkIncoming(bool interactive, const QString& detachedHeadBranch, int maxCommits, const QObject* context,
	Vcs::Answer<std::vector<CommitRecord>> onDone)
{
	assert_r(context); // a null one would read as dead once the fetch is done
	// Exit 1: HEAD is detached
	runQuery(path(), { QStringLiteral("symbolic-ref"), QStringLiteral("-q"), QStringLiteral("HEAD") }, context,
		[this, interactive, detachedHeadBranch, maxCommits, context, onDone = std::move(onDone)](const ProcessResult& headRef) mutable {
			const bool detached = headRef.outcome == ProcessOutcome::Exited && headRef.exitCode == 1;
			if (!headRef.ok && !detached)
			{
				onDone(std::unexpected(headRef.errorText()));
				return;
			}

			const QString comparedWith = !detached ? QStringLiteral("@{upstream}")
				: QStringLiteral("origin/") + (detachedHeadBranch.isEmpty() ? QStringLiteral("HEAD") : detachedHeadBranch);
			fetchThenListIncoming(interactive, QStringLiteral("HEAD..") + comparedWith, maxCommits, context, std::move(onDone));
		});
}

void GitRepository::fetchThenListIncoming(bool interactive, const QString& range, int maxCommits, const QObject* context,
	Vcs::Answer<std::vector<CommitRecord>> onDone)
{
	// Not a read-only query: it writes the remote-tracking refs.
	// credential.interactive is Git Credential Manager's: false fails a missing credential instead of showing its window.
	// on-demand is git's default, stated: an explicit submodule.recurse, such as the invocation invariants' false, overrides it.
	QStringList fetchArgs = interactive ? QStringList{ QStringLiteral("fetch") }
		: QStringList{ QStringLiteral("-c"), QStringLiteral("credential.interactive=false"), QStringLiteral("fetch") };
	fetchArgs << QStringLiteral("--recurse-submodules=on-demand");
	Git::run(path(), fetchArgs, context, [this, range, maxCommits, context, onDone = std::move(onDone)](const ProcessResult& fetched) mutable {
		if (!fetched.ok)
		{
			onDone(std::unexpected(fetched.errorText()));
			return;
		}

		// A refresh already running may have read the refs from before the fetch, and would overwrite the count.
		// `guard`: the context may die while that refresh runs.
		runAfterCurrentRefresh([this, range, maxCommits, guard = QPointer<const QObject>{ context }, onDone = std::move(onDone)]() mutable {
			if (!guard)
				return;

			const QStringList countArgs{ QStringLiteral("rev-list"), QStringLiteral("--count"), range };
			runQuery(path(), countArgs, guard.data(), [this, range, maxCommits, guard, onDone = std::move(onDone)](const ProcessResult& counted) mutable {
				if (!counted.ok)
				{
					onDone(std::unexpected(counted.errorText()));
					return;
				}

				setBehindCount(counted.out.trimmed().toInt());
				QStringList listArgs = commitLogArgs(maxCommits);
				listArgs << range;
				runQuery(path(), std::move(listArgs), guard.data(), Vcs::answering(std::move(onDone), Git::parseCommitLog));
			});
		});
	});
}

void GitRepository::addToIndex(const QStringList& paths, Vcs::Answer<void> onDone)
{
	Git::run(path(), { QStringLiteral("add"), QStringLiteral("--pathspec-from-file=-"), QStringLiteral("--pathspec-file-nul") },
		this, Vcs::reporting(std::move(onDone)), Git::nulJoinedPaths(paths));
}

// Staging a path drops its unmerged entries, which is the whole of git's record of a resolution
void GitRepository::markResolved(const QStringList& paths, Vcs::Answer<void> onDone)
{
	addToIndex(paths, std::move(onDone));
}

void GitRepository::unAdd(const QStringList& paths, Vcs::Answer<void> onDone)
{
	Git::run(path(), { QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--pathspec-from-file=-"), QStringLiteral("--pathspec-file-nul") },
		this, Vcs::reporting(std::move(onDone)), Git::nulJoinedPaths(paths));
}

void GitRepository::discardChanges(const QStringList& pathspec, Vcs::Answer<void> onDone)
{
	// --recurse-submodules: without it a submodule row's restore resets only the index entry, and the moved pointer stays
	Git::run(path(), { QStringLiteral("restore"), QStringLiteral("--recurse-submodules"), QStringLiteral("--source=HEAD"), QStringLiteral("--staged"),
		QStringLiteral("--worktree"), QStringLiteral("--pathspec-from-file=-"), QStringLiteral("--pathspec-file-nul") }, this,
		Vcs::reporting(std::move(onDone)), Git::nulJoinedPaths(pathspec));
}

void GitRepository::submoduleDiscardPlan(const QString& repoRelativePath, const QObject* context,
	std::function<void(SubmoduleDiscardPlan)> onDone) const
{
	Git::uncommittedDiscardPlan(path() + QLatin1Char('/') + repoRelativePath, context, std::move(onDone));
}

void GitRepository::discardSubmoduleContent(const QString& repoRelativePath, const SubmoduleDiscardPlan& plan, Vcs::Answer<void> onDone)
{
	Git::discardAllUncommitted(path() + QLatin1Char('/') + repoRelativePath, plan, this, std::move(onDone));
}

// switch rather than checkout: it takes only a branch name, never a path or a ref it would detach at
void GitRepository::reattachHead(const ReattachCandidate& candidate, Vcs::Answer<void> onDone)
{
	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	// `second` runs only after `first` succeeded; whichever result ends the pair is reported
	const auto runInTurn = [this, report](QStringList first, QStringList second) {
		Git::run(path(), std::move(first), this, [this, second = std::move(second), report](const ProcessResult& result) {
			if (result.ok)
				Git::run(path(), second, this, report);
			else
				report(result);
		});
	};

	switch (candidate.kind)
	{
	case ReattachCandidate::Kind::AtHead:
		Git::run(path(), { QStringLiteral("switch"), candidate.branch }, this, report);
		return;
	case ReattachCandidate::Kind::Move:
		// The old value makes the update fail if the branch moved after the state was read
		runInTurn({ QStringLiteral("update-ref"), QStringLiteral("refs/heads/") + candidate.branch, QStringLiteral("HEAD"), candidate.branchSha },
			{ QStringLiteral("switch"), candidate.branch });
		return;
	case ReattachCandidate::Kind::Create:
		// Not `switch -c <branch> --track <upstream>`: that starts the branch at the upstream's tip, moving the working tree
		runInTurn({ QStringLiteral("switch"), QStringLiteral("-c"), candidate.branch },
			{ QStringLiteral("branch"), QStringLiteral("--set-upstream-to=refs/remotes/") + candidate.upstream });
		return;
	}
}

void GitRepository::checkOut(const CheckoutTarget& target, Vcs::Answer<void> onDone)
{
	QStringList args{ QStringLiteral("switch"), QStringLiteral("--recurse-submodules") };
	switch (target.kind)
	{
	case CheckoutTarget::Kind::Branch:
		args << target.branch;
		break;
	case CheckoutTarget::Kind::TrackingBranch:
		// The full ref: a local branch may be named like a remote-tracking one
		args << QStringLiteral("-c") << target.branch << QStringLiteral("--track") << QStringLiteral("refs/remotes/") + target.upstream;
		break;
	case CheckoutTarget::Kind::FastForward:
		args << QStringLiteral("-C") << target.branch << target.sha;
		break;
	case CheckoutTarget::Kind::Commit:
		args << QStringLiteral("--detach") << target.sha;
		break;
	}
	if (target.kind != CheckoutTarget::Kind::FastForward)
	{
		Git::run(path(), std::move(args), this, Vcs::reporting(std::move(onDone)));
		return;
	}

	// -C resets the branch to any commit, so the move is checked to be a fast-forward: the branch may have moved since the menu was built
	Git::run(path(), { QStringLiteral("merge-base"), QStringLiteral("--is-ancestor"), QStringLiteral("refs/heads/") + target.branch, target.sha }, this,
		[this, args = std::move(args), branch = target.branch, onDone = std::move(onDone)](const ProcessResult& ancestry) mutable {
			if (ancestry.ok)
				Git::run(path(), std::move(args), this, Vcs::reporting(std::move(onDone)));
			else if (ancestry.outcome == ProcessOutcome::Exited && ancestry.exitCode == 1) // not an ancestor
				onDone(std::unexpected(QObject::tr("'%1' has commits that are not in the selected commit, so it cannot be fast-forwarded to it.").arg(branch)));
			else
				onDone(std::unexpected(ancestry.errorText()));
		}, {}, /*readOnlyQuery=*/true);
}

QString GitRepository::diffBase() const
{
	return state().unborn ? _emptyTreeSha : QStringLiteral("HEAD");
}

Vcs::Query GitRepository::diffFile(const FileEntry& entry, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	QStringList args = QStringList{ QStringLiteral("diff") } + patchDisplayFlags();
	args << QStringLiteral("-M") << diffBase() << QStringLiteral("--") << entry.path;
	if (!entry.oldPath.isEmpty())
		args.push_back(entry.oldPath);
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query GitRepository::workingTreeDiff(qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	// --ignore-submodules=dirty: a submodule's own changes are shown from inside it, and finding them means
	// scanning its working tree
	QStringList args = QStringList{ QStringLiteral("diff") } + patchDisplayFlags();
	args << QStringLiteral("-M") << QStringLiteral("--ignore-submodules=dirty") << diffBase();
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query GitRepository::commitDiff(const QString& sha, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	QStringList args = QStringList{ QStringLiteral("show"), QStringLiteral("-M") } + patchDisplayFlags();
	args << QStringLiteral("--format=") << sha;
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query GitRepository::commitLog(const LogQuery& query, const QObject* context, Vcs::Answer<std::vector<CommitRecord>> onDone)
{
	QStringList args = commitLogArgs(query.maxCommits);
	appendPickaxe(args, query, /*countChangesOnly=*/false);
	return runWalk(path(), std::move(args), query, context, Vcs::answering(std::move(onDone), Git::parseCommitLog));
}

Vcs::Query GitRepository::commitsAddingOrRemovingText(const LogQuery& query, const QObject* context, Vcs::Answer<QSet<QString>> onDone)
{
	QStringList args = { QStringLiteral("log"), QStringLiteral("--max-count=%1").arg(query.maxCommits),
		QStringLiteral("--format=%H") };
	appendPickaxe(args, query, /*countChangesOnly=*/true);
	return runWalk(path(), std::move(args), query, context, Vcs::answering(std::move(onDone), shaSet));
}

Vcs::Query GitRepository::historyFingerprint(const QObject* context, Vcs::Answer<QString> onDone)
{
	// The tips a pathless walk starts from, each with the ref names the listing shows on it
	QStringList args{ QStringLiteral("log"), QStringLiteral("--no-walk"), QStringLiteral("--format=%H %D") };
	appendRevisionScope(args, LogQuery{}, {});
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), Vcs::outputAsTrimmedText));
}

Vcs::Query GitRepository::currentCommit(const QObject* context, Vcs::Answer<QString> onDone)
{
	return runQuery(path(), { QStringLiteral("rev-parse"), QStringLiteral("HEAD") },
		context, Vcs::answering(std::move(onDone), Vcs::outputAsTrimmedText));
}

Vcs::Query GitRepository::branchTips(const QObject* context, Vcs::Answer<std::vector<BranchTip>> onDone)
{
	return runQuery(path(), { QStringLiteral("for-each-ref"), QStringLiteral("--format=") + QLatin1String(Git::BranchTipFormat),
		QStringLiteral("refs/heads"), QStringLiteral("refs/remotes") }, context, Vcs::answering(std::move(onDone), Git::parseBranchTips));
}

Vcs::Query GitRepository::commitFiles(const QString& sha, const QObject* context, Vcs::Answer<std::vector<CommitFileChange>> onDone)
{
	// --raw rather than --name-status for the modes and object names, which identify submodule rows and the
	// commit their pointer moved to. --no-abbrev because those shas are opened as revisions.
	return runQuery(path(), commitFilesArgs(sha, QStringLiteral("--raw"), { QStringLiteral("--no-abbrev") }),
		context, Vcs::answering(std::move(onDone), Git::parseRawZ));
}

Vcs::Query GitRepository::commitFileCounts(const QString& sha, const QObject* context, Vcs::Answer<std::map<QString, LineCounts>> onDone)
{
	return runQuery(path(), commitFilesArgs(sha, QStringLiteral("--numstat"), eolDisplayFlags()),
		context, Vcs::answering(std::move(onDone), Git::parseNumstatZ));
}

Vcs::Query GitRepository::commitFileDiff(const QString& sha, const CommitFileChange& file, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	QStringList args = QStringList{ QStringLiteral("show"), QStringLiteral("-M") } + patchDisplayFlags();
	args << QStringLiteral("--format=") << sha << QStringLiteral("--") << file.path;
	if (!file.oldPath.isEmpty())
		args.push_back(file.oldPath); // both sides, or the pathspec filters the rename out before -M can pair it
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query GitRepository::commitFileSize(const QString& sha, const QString& repoRelativePath, const QObject* context, Vcs::Answer<qint64> onDone)
{
	return runQuery(path(), { QStringLiteral("cat-file"), QStringLiteral("-s"), sha + QLatin1Char(':') + repoRelativePath },
		context, Vcs::answering(std::move(onDone), Git::parseObjectSize));
}

Vcs::Query GitRepository::fileAtRevision(const QString& sha, const QString& repoRelativePath, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	// --filters runs the checkout conversion: the bytes arrive as a working tree would hold them, LFS content
	// and line endings included
	return runQuery(path(), { QStringLiteral("cat-file"), QStringLiteral("--filters"), sha + QLatin1Char(':') + repoRelativePath },
		context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query GitRepository::unpushedCommits(const QObject* context, Vcs::Answer<QSet<QString>> onDone)
{
	// The listing walks every ref, so the marks must too: @{upstream}..HEAD leaves every other branch's
	// unpushed commits looking pushed, and resolves to nothing at all on a detached HEAD.
	// With no remote-tracking ref every commit is unpushed and the whole list would ring, so nothing is marked.
	Vcs::Query query;
	query.attach(Git::run(path(), { QStringLiteral("for-each-ref"), QStringLiteral("--count=1"),
		QStringLiteral("--format=%(refname)"), QStringLiteral("refs/remotes") }, context,
		[query, workDir = path(), context, onDone = std::move(onDone)](const ProcessResult& result) mutable {
			if (!result.ok)
			{
				onDone(std::unexpected(result.errorText()));
				return;
			}
			if (result.out.trimmed().isEmpty())
			{
				onDone(std::unexpected(QStringLiteral("No remote-tracking branch to compare against.")));
				return;
			}
			query.attach(Git::run(workDir, { QStringLiteral("rev-list"), QStringLiteral("--branches"),
				QStringLiteral("HEAD"), QStringLiteral("--not"), QStringLiteral("--remotes") }, context,
				Vcs::answering(std::move(onDone), shaSet), {}, /*readOnlyQuery=*/true));
		}, {}, /*readOnlyQuery=*/true));
	return query;
}

Vcs::Query GitRepository::submodulePointerLog(const QString& repoRelativePath, const QObject* context, Vcs::Answer<QString> onDone)
{
	const QString subPath = path() + QLatin1Char('/') + repoRelativePath;
	Vcs::Query query;
	query.attach(Git::run(path(), { QStringLiteral("rev-parse"), QStringLiteral("HEAD:") + repoRelativePath }, context,
		[query, subPath, context, onDone = std::move(onDone)](const ProcessResult& revResult) mutable {
			if (!revResult.ok)
			{
				onDone(std::unexpected(revResult.errorText()));
				return;
			}
			const QString oldSha = QString::fromUtf8(revResult.out.trimmed());
			query.attach(Git::run(subPath, { QStringLiteral("log"), QStringLiteral("--oneline"), QStringLiteral("--no-decorate"),
				oldSha + QStringLiteral("..HEAD") }, context, Vcs::answering(std::move(onDone), Vcs::outputAsText), {}, /*readOnlyQuery=*/true));
		}, {}, /*readOnlyQuery=*/true));
	return query;
}

Vcs::Query GitRepository::submoduleUpdateBranches(const QObject* context, Vcs::Answer<std::map<QString, QString>> onDone)
{
	const QString ownBranch = state().branch;
	return runQuery(path(), { QStringLiteral("config"), QStringLiteral("-f"), QStringLiteral(".gitmodules"), QStringLiteral("-z"),
		QStringLiteral("--get-regexp"), QStringLiteral("^submodule\\..*\\.(path|branch)$") }, context,
		[ownBranch, onDone = std::move(onDone)](const ProcessResult& result) {
			// Exit 1: no .gitmodules, or no entry matched
			if (result.outcome == ProcessOutcome::Exited && result.exitCode == 1)
			{
				onDone(std::map<QString, QString>{});
				return;
			}
			if (!result.ok)
			{
				onDone(std::unexpected(result.errorText()));
				return;
			}

			std::map<QString, QString> branches = Git::parseSubmoduleBranches(result.out);
			for (auto& [subPath, branch] : branches)
			{
				if (branch == QLatin1String("."))
					branch = ownBranch;
			}
			onDone(std::move(branches));
		});
}

RepositoryLocation GitRepository::nestedRepositoryLocation(const QString& repoRelativePath) const
{
	return { VcsKind::Git, path() + QLatin1Char('/') + repoRelativePath }; // git sees a nested repository only where it finds a .git
}

QString GitRepository::ignoreFileName() const
{
	return QStringLiteral(".gitignore");
}

// Literal path patterns are anchored to the repo root with a leading '/'.
// A trailing '/' makes a pattern match directories only.
std::vector<IgnorePattern> GitRepository::ignorePatternsFor(const QString& repoRelativePath, bool isDirectory) const
{
	const qsizetype slash = repoRelativePath.lastIndexOf(QLatin1Char('/'));
	const QString fileName = repoRelativePath.mid(slash + 1);
	const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
	const QString directorySuffix = isDirectory ? QStringLiteral("/") : QString{};

	std::vector<IgnorePattern> patterns;
	patterns.push_back({ QLatin1Char('/') + escapedForGitIgnore(repoRelativePath) + directorySuffix,
		isDirectory ? IgnoreScope::Directory : IgnoreScope::ExactPath });
	if (!isDirectory && dot > 0 && dot < fileName.size() - 1)
		patterns.push_back({ QStringLiteral("*.") + escapedForGitIgnore(fileName.mid(dot + 1)), IgnoreScope::Extension });
	patterns.push_back({ escapedForGitIgnore(fileName) + directorySuffix, IgnoreScope::Name });
	// Every ancestor directory, deepest first
	for (qsizetype s = slash; s > 0; s = repoRelativePath.lastIndexOf(QLatin1Char('/'), s - 1))
		patterns.push_back({ QLatin1Char('/') + escapedForGitIgnore(repoRelativePath.left(s)) + QLatin1Char('/'), IgnoreScope::Directory });
	return patterns;
}

// .gitignore has no sections, so the pattern always goes at the end
QByteArray GitRepository::ignoreFileWithPatternAdded(QByteArray content, const IgnorePattern& pattern) const
{
	const QByteArray eol = content.contains("\r\n") ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
	if (!content.isEmpty() && !content.endsWith('\n'))
		content += eol;
	// A pattern is matched against path bytes, so it is written as one
	return content + Git::pathBytes(pattern.text) + eol;
}

Vcs::Query GitRepository::watchedRoots(const QObject* context, Vcs::Answer<std::vector<WatchedRoot>> onDone)
{
	Vcs::Query query;
	query.attach(Git::run(path(), gitDirectoriesArgs(), context, [this, query, context, onDone = std::move(onDone)](const ProcessResult& r) mutable {
		if (!r.ok)
		{
			onDone(std::unexpected(r.errorText()));
			return;
		}
		if (!setGitDirectories(r.out))
		{
			onDone(std::unexpected(unreadGitDirectoriesError(r.out)));
			return;
		}

		// Empty where the setting is: git reads no such file then
		query.attach(Git::run(path(), { QStringLiteral("config"), QStringLiteral("--path"), QStringLiteral("--default"), defaultExcludesFile(),
				QStringLiteral("--get"), QStringLiteral("core.excludesFile") }, context,
			[this, onDone = std::move(onDone)](const ProcessResult& excludes) {
				if (excludes.ok)
					onDone(watchedRootsWithExcludesFile(Git::pathFromOutput(excludes.out.trimmed())));
				else
					onDone(std::unexpected(excludes.errorText()));
			}, {}, /*readOnlyQuery=*/true));
	}, {}, /*readOnlyQuery=*/true));
	return query;
}

std::vector<WatchedRoot> GitRepository::watchedRootsWithExcludesFile(const QString& excludesFile)
{
	// A state directory under another is watched with it: a linked worktree's git dir is under the common dir
	std::vector<WatchedRoot> roots{ { path(), ChangeScope::WorkingTree } };
	for (const QString& stateDir : { _commonDir, _gitDir })
	{
		if (std::ranges::none_of(roots, [&stateDir](const WatchedRoot& root) {
				return root.scope == ChangeScope::StateDirectory && relativePathWithin(root.path, stateDir).has_value(); }))
			roots.push_back({ stateDir, ChangeScope::StateDirectory });
	}

	_excludesFiles.clear();
	// A relative path is relative to the working directory
	QString next = excludesFile.isEmpty() ? QString{} : QDir{ path() }.absoluteFilePath(excludesFile);
	// Follows the symlinks one by one: the directory of each reports no change to its target, which may not exist yet
	while (!next.isEmpty())
	{
		const QFileInfo nextInfo{ next };
		// Resolved: the tree's watch does not follow a directory symlink
		const WatchedRoot directory{ resolvedDirectory(path(), nextInfo.absolutePath()), ChangeScope::WorkingTree, /*recursive=*/false };
		const QString file = QDir{ directory.path }.filePath(nextInfo.fileName());
		if (_excludesFiles.contains(file))
			break; // the symlinks form a cycle
		_excludesFiles.push_back(file);
		// Only an existing directory can be watched
		if (QFileInfo{ directory.path }.isDir() && std::ranges::find(roots, directory) == roots.end())
			roots.push_back(directory);
		next = QFileInfo{ file }.symLinkTarget();
	}
	return roots;
}

bool GitRepository::isExcludesFile(const WatchedRoot& root, QStringView path) const
{
	// Case-insensitive: a needless refresh costs less than a missed one
	return _excludesFiles.contains(QDir{ root.path }.filePath(path.toString()), Qt::CaseInsensitive);
}

std::optional<ChangeScope> GitRepository::changeScope(const WatchedRoot& root, QStringView path) const
{
	if (isExcludesFile(root, path))
		return ChangeScope::WorkingTree;
	// The global excludes file's directory holds unrelated files too
	if (!root.recursive)
		return std::nullopt;

	const ChangeFilter::IsGitDirectory isGitDirectory = std::ref(_gitDirectoryProbe);
	if (const std::optional<StatePath> state = statePathOf(root, path))
	{
		if (ChangeFilter::isGitNoise(state->directory, state->path, isGitDirectory))
			return std::nullopt;
		return isSameOrUnder(state->path, u"modules") ? ChangeScope::WorkingTree : ChangeScope::StateDirectory;
	}
	if (ChangeFilter::isNestedStateNoise(root.path, path, isGitDirectory))
		return std::nullopt;
	return ChangeScope::WorkingTree;
}

std::optional<GitRepository::StatePath> GitRepository::statePathOf(const WatchedRoot& root, QStringView path) const
{
	if (root.scope == ChangeScope::StateDirectory)
		return StatePath{ root.path, path };

	for (const QString& stateDir : { _gitDir, _commonDir })
	{
		const std::optional<QString> relative = relativePathWithin(root.path, stateDir);
		if (relative && !relative->isEmpty() && isSameOrUnder(path, *relative))
			return StatePath{ stateDir, path.sliced(std::min(relative->size() + 1, path.size())) };
	}
	return std::nullopt;
}

bool GitRepository::mayChangeWatchedRoots(const WatchedRoot& root, QStringView path) const
{
	// It can become a symlink, or get another target
	if (isExcludesFile(root, path))
		return true;
	if (!root.recursive)
		return false;
	// A directory, or a file naming one: a repository's git directory can move out, as `git submodule absorbgitdirs` does
	if (root.scope == ChangeScope::WorkingTree && path == u".git")
		return true;
	// core.excludesFile. config.worktree is in each worktree's own git directory (extensions.worktreeConfig).
	const std::optional<StatePath> state = statePathOf(root, path);
	return state && (state->path == u"config" || state->path.endsWith(u"config.worktree"));
}

bool GitRepository::setGitDirectories(const QByteArray& revParseOutput)
{
	const std::optional<Git::GitDirectories> directories = Git::parseGitDirectories(revParseOutput, path());
	if (!directories)
		return false;

	// Both are resolved: they are related by path prefix, and git resolves symlinks in the git directory but not in a relative common directory
	_gitDir = resolvedDirectory(path(), directories->gitDir);
	_commonDir = resolvedDirectory(path(), directories->commonDir);
	return true;
}

QStringList GitRepository::unwatchedDirectoriesFromRun(const RefreshRun& run) const
{
	const QDir root{ path() };
	QStringList directories;
	for (const QString& ignored : run.ignoredDirectories)
		directories.push_back(root.filePath(ignored));
	for (const QString& untracked : run.untracked)
	{
		if (untracked.endsWith(QLatin1Char('/')))
			directories.push_back(root.filePath(untracked.chopped(1)));
	}
	if (!_commonDir.isEmpty())
		collectObjectStores(_commonDir, _gitDirectoryProbe, directories);
	return directories;
}

void GitRepository::launchExternalDiffTool(const QString& repoRelativePath) const
{
	QProcess::startDetached(Git::executablePath(),
		{ QStringLiteral("difftool"), QStringLiteral("-y"), QStringLiteral("HEAD"), QStringLiteral("--"), repoRelativePath },
		path());
}

namespace Git {

void uncommittedDiscardPlan(const QString& workDir, const QObject* context, std::function<void(SubmoduleDiscardPlan)> onDone)
{
	// The queries are independent, so they run concurrently; the refusal precedence is applied once all
	// have answered
	struct PlanQueries
	{
		ProcessResult gitDir;
		ProcessResult status;
		ProcessResult changes;
		ProcessResult emptyTree;
	};
	auto run = std::make_shared<PlanQueries>();

	QueryRound round{ readOnlyQueries(context),
		[run, workDir, context = QPointer<const QObject>{ context }, onDone = std::move(onDone)] {
			if (!context)
				return; // the queries died with it, unanswered

			if (!run->gitDir.ok)
				return onDone({ .refusal = QObject::tr("Its git directory could not be found: %1").arg(run->gitDir.errorText()) });
			if (operationInGitDir(Git::pathFromOutput(run->gitDir.out.trimmed())).op != RepoOp::None)
				return onDone({ .refusal = QObject::tr("An operation is in progress there. Finish or abort it first.") });
			if (!run->status.ok)
				return onDone({ .refusal = QObject::tr("Its status could not be read: %1").arg(run->status.errorText()) });
			if (!Git::parseUnmergedPaths(run->status.out).isEmpty())
				return onDone({ .refusal = QObject::tr("There are unresolved conflicts there. Resolve or abort them first.") });

			const auto planFrom = [onDone](const ProcessResult& changes) {
				if (!changes.ok)
					return onDone({ .refusal = QObject::tr("Its changes could not be listed: %1").arg(changes.errorText()) });

				const std::vector<CommitFileChange> entries = Git::parseRawZ(changes.out);
				const bool nestedSubmoduleChanged = std::ranges::any_of(entries, [](const CommitFileChange& entry) { return entry.isSubmodule; });
				onDone(discardPlanFor(entries, nestedSubmoduleChanged));
			};

			// Unborn HEAD: the run against it was bound to fail, and the empty tree answers in its place.
			// Every change is an addition against it, so such a discard is the reset alone.
			// Without the sha there is no stand-in, and the original failure is reported instead.
			const QString emptyTree = QString::fromUtf8(run->emptyTree.out.trimmed());
			const bool substituteEmptyTree = !run->changes.ok && !emptyTree.isEmpty()
				&& Git::parseBranchHeader(run->status.out).oid == QLatin1String("(initial)");

			if (substituteEmptyTree)
				Git::run(workDir, discardPlanDiffArgs(emptyTree), context, planFrom, {}, /*readOnlyQuery=*/true);
			else
				planFrom(run->changes);
		} };

	round.launch(workDir, { QStringLiteral("rev-parse"), QStringLiteral("--absolute-git-dir") },
		[run](const ProcessResult& r) { run->gitDir = r; });
	// The unmerged entries, which no diff names: a conflict is reported as an ordinary modification, and
	// restoring one to HEAD would resolve it
	round.launch(workDir, branchAndUnmergedStatusArgs(),
		[run](const ProcessResult& r) { run->status = r; });
	round.launch(workDir, discardPlanDiffArgs(QStringLiteral("HEAD")),
		[run](const ProcessResult& r) { run->changes = r; });
	// Stands in for HEAD where there is none (see startRefresh). Resolved every time: the status answers in
	// this same round, too late to decide whether to launch this.
	round.launch(workDir, { QStringLiteral("hash-object"), QStringLiteral("-t"), QStringLiteral("tree"), QStringLiteral("--stdin") },
		[run](const ProcessResult& r) { run->emptyTree = r; });
}

void discardAllUncommitted(const QString& workDir, const SubmoduleDiscardPlan& plan, const QObject* context, Vcs::Answer<void> onDone)
{
	assert_r(!plan.restored.isEmpty() || !plan.keptOnDisk.isEmpty());

	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	// Exactly the paths the plan named, never a whole-tree pathspec: the confirmation listed these.
	// The reset comes first and takes both lists: with the paths the last commit does not have out of the
	// index, the restore below cannot delete them.
	Git::run(workDir, { QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--pathspec-from-file=-"),
			QStringLiteral("--pathspec-file-nul") }, context,
		[workDir, restored = plan.restored, context, report](const ProcessResult& resetResult) {
			if (!resetResult.ok || restored.isEmpty()) // nothing to restore: the reset was the whole discard
			{
				report(resetResult);
				return;
			}
			Git::run(workDir, { QStringLiteral("restore"), QStringLiteral("--source=HEAD"), QStringLiteral("--staged"),
					QStringLiteral("--worktree"), QStringLiteral("--pathspec-from-file=-"), QStringLiteral("--pathspec-file-nul") },
				context, report, Git::nulJoinedPaths(restored));
		}, Git::nulJoinedPaths(plan.restored + plan.keptOnDisk));
}

} // namespace Git
