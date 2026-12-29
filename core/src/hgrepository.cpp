#include "hgrepository.h"
#include "gitparsers.h"
#include "gitprocess.h"
#include "gitrepository.h"
#include "hgparsers.h"
#include "hgprocess.h"
#include "queryround.h"
#include "settings.h"

#include "assert/advanced_assert.h"
#include "fs.hpp" // thin_io
#include "qt_paths.hpp" // thin_io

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
#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <thread>
#include <utility>

namespace {

QByteArray fileContents(const QString& path)
{
	QFile file{ path };
	return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

// A pattern naming a file of NUL-separated paths, so a long list never reaches the command line
QString listfilePattern(const std::shared_ptr<QTemporaryFile>& file)
{
	return QStringLiteral("listfile0:") + file->fileName();
}

// The name as an ignore-file line that reads back as exactly that name (hg.md, Ignore syntax).
// A character hg would read as syntax goes into a one-character class: hg on Windows does not honour a backslash escape in a glob.
// '#' is the exception: comment removal runs on the raw line and honours only "\#".
QString escapedForHgIgnore(const QString& text)
{
	// What hg matches at line start: a syntax switch, or a per-line syntax with or without its colon
	static const QStringView directivePrefixes[] = { u"syntax:", u"include", u"subinclude", u"re:", u"regexp:", u"glob:", u"rootglob:",
		u"relre:", u"relglob:" };
	const bool startsWithDirective = std::ranges::any_of(directivePrefixes, [&text](QStringView prefix) { return text.startsWith(prefix); });

	QString out;
	out.reserve(text.size() * 3);
	for (qsizetype i = 0; i < text.size(); ++i)
	{
		const QChar c = text[i];
		// The whitespace Python's bytes.rstrip() removes, which hg applies to every line
		const bool trailingWhitespace = i == text.size() - 1 && QStringView{ u" \t\n\r\v\f" }.contains(c);
		if (c == QLatin1Char('#'))
			out += QLatin1String("\\#");
		else if (QStringView{ u"*?[{\\" }.contains(c) || (i == 0 && startsWithDirective) || trailingWhitespace)
		{
			out += QLatin1Char('[');
			out += c;
			out += QLatin1Char(']');
		}
		else
			out += c;
	}
	return out;
}

// hg exits with 1 for "nothing to report": no incoming changesets, none outgoing, no search hits, nothing
// to push. That is an ordinary empty answer, not a failure.
Vcs::Callback tolerantOfEmptyResult(Vcs::Callback callback)
{
	return [callback = std::move(callback)](const ProcessResult& result) {
		ProcessResult corrected = result;
		corrected.ok = result.outcome == ProcessOutcome::Exited && result.exitCode <= 1;
		callback(corrected);
	};
}

// Whether `incoming -r <branch>` or `-b .` failed because the remote has no such branch: it was never pushed.
// Not matched by the name in the message: the remote writes it in its own encoding.
bool remoteLacksBranch(const ProcessResult& result)
{
	return result.outcome == ProcessOutcome::Exited && (result.err.contains("unknown revision '") || result.err.contains("unknown branch '"));
}

// `maxOutputBytes` of 0 leaves the answer unbounded; see Job::limitOutput
Vcs::Query runQuery(const QString& workDir, QStringList args, const QObject* context, Vcs::Callback callback,
	qint64 maxOutputBytes = 0)
{
	Vcs::Job* job = Hg::run(workDir, std::move(args), context, std::move(callback));
	job->limitOutput(maxOutputBytes);
	return Vcs::Query{ job };
}

// The working directory's parents and branch, for Hg::parseWorkingDirectory()
QStringList workingDirectoryArgs()
{
	return { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("wdir()"), QStringLiteral("-T"), QStringLiteral("json") };
}

// The configured [paths], whose names pushPathName reads
QStringList configuredPathsArgs()
{
	return { QStringLiteral("paths"), QStringLiteral("-T"), QStringLiteral("json") };
}

// hg has no per-branch upstream: a push contacts default-push where configured, else default.
// Empty: nowhere to push to.
QString pushPathName(const QStringList& pathNames)
{
	return pathNames.contains(QLatin1String("default-push")) ? QStringLiteral("default-push")
		: pathNames.contains(QLatin1String("default")) ? QStringLiteral("default") : QString{};
}

// The drafts among the ancestors of `.` that descend from a public head, or from a draft root while nothing is public; newest first.
// A draft not descending from one, such as one before a merge of the remote's head, would create a new remote head pushed alone.
constexpr char OneByOnePushCandidatesRevset[] = "sort(draft() and ::. and descendants(heads(public() and ::.) or (roots(::.) and draft())), -rev)";

// The first-parent line from the first of `newestFirst` down to where it leaves them, oldest first.
// Walked here: hg has no documented first-parent revset.
QStringList firstParentLineOldestFirst(const std::vector<CommitRecord>& newestFirst)
{
	std::map<QString, const CommitRecord*> bySha;
	for (const CommitRecord& commit : newestFirst)
		bySha.emplace(commit.sha, &commit);

	QStringList line;
	for (const CommitRecord* commit = newestFirst.empty() ? nullptr : &newestFirst.front(); commit;)
	{
		line.prepend(commit->sha);
		const auto parent = commit->parents.isEmpty() ? bySha.cend() : bySha.find(commit->parents.front());
		commit = parent == bySha.cend() ? nullptr : parent->second;
	}
	return line;
}

// Answers a refusal saying why `node` is not on the line a push by changeset steps through
void refuseChangesetNotPushable(const QString& workDir, const QString& node, const QObject* context, Vcs::Answer<std::vector<PushStep>> onDone)
{
	// Empty for a changeset that is not an ancestor of the working directory's parent
	Hg::run(workDir, { QStringLiteral("log"), QStringLiteral("-r"), node + QStringLiteral(" and ::."), QStringLiteral("-T"), QStringLiteral("{phase}") },
		context, [onDone = std::move(onDone)](const ProcessResult& result) {
			const QString phase = QString::fromUtf8(result.out.trimmed());
			if (!result.ok)
				onDone(std::unexpected(result.errorText()));
			else if (phase.isEmpty())
				onDone(std::unexpected(QObject::tr("This changeset is not an ancestor of the working directory's parent, the only line pushed "
					"from here.\nUpdate to a changeset that contains it first.")));
			else if (phase == QLatin1String("public"))
				onDone(std::unexpected(QObject::tr("This changeset is public already: it has been pushed.")));
			else if (phase == QLatin1String("draft"))
				onDone(std::unexpected(QObject::tr("This changeset is not on the first-parent line from the working directory's parent down "
					"to the public changesets: it came in with a merge, or precedes a merge of a pulled head. Only the changesets on that line "
					"are pushed on their own.\nThis one is published by pushing the merge that brings it into the line.")));
			else
				onDone(std::unexpected(QObject::tr("This changeset is secret, so no push publishes it.")));
		});
}

// The shape of a commit listing; the caller appends the walk
QStringList commitLogArgs(int maxCommits)
{
	return { QStringLiteral("log"), QStringLiteral("-l"), QString::number(maxCommits),
		QStringLiteral("-T"), QStringLiteral("json") };
}

// A string as a revset string literal: quoted, since an unquoted symbol takes only a few punctuation characters
QString quotedRevsetString(const QString& text)
{
	return QLatin1Char('"') + backslashEscaped(text, u"\\\"") + QLatin1Char('"');
}

// followRenames, the rename tracing of one file from one revision (doc/history.md): the scope's head and the file as revset strings
struct FollowTarget
{
	QString head;
	QString file;
};

FollowTarget followTarget(const Repository::LogQuery& query)
{
	assert_r(query.followRenames && query.paths.size() == 1);
	return { query.scope == Repository::LogQuery::Scope::Tip ? quotedRevsetString(query.tip) : QStringLiteral("."),
		quotedRevsetString(QStringLiteral("path:") + query.paths.front()) };
}

// The revision followRenames starts from: -f and follow() abort on a revision without the file
struct FollowStart
{
	QString revset; // empty without followRenames
	bool isHead = false; // the scope's head has the file, so no changeset in scope deleted it later
};

// Calls `launch` with the FollowStart, at once without followRenames. `query` follows the probe into the job `launch` attaches.
// The head is probed first: where it has the file, the common case, the start costs one cheap query.
// Otherwise the start is the newest revision in scope that touched the file and still has it, a walk down the scope's ancestry.
// file() reads the file's own revlog, so contains() runs only on the changesets that touched the file.
void withFollowStart(Vcs::Query query, const QString& workDir, const Repository::LogQuery& logQuery, const QObject* context,
	std::function<void(const FollowStart&)> launch)
{
	if (!logQuery.followRenames)
	{
		launch({});
		return;
	}
	const FollowTarget target = followTarget(logQuery);
	query.attach(Hg::run(workDir, { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("%1 and contains(%2)").arg(target.head, target.file),
		QStringLiteral("-T"), QStringLiteral("{node}") }, context,
		[target, launch = std::move(launch)](const ProcessResult& probe) {
			if (probe.ok && !probe.out.trimmed().isEmpty())
				launch({ .revset = target.head, .isHead = true });
			else
				launch({ .revset = QStringLiteral("last(ancestors(%1) and file(%2) and contains(%2))").arg(target.head, target.file) });
		}));
}

// The followed file's listing from `start`: newest first, every name the file had, and the changesets in scope after `start` that
// deleted it. No pathspec goes with it: one would hold only the file's current name.
QString followedFileHistory(const Repository::LogQuery& query, const FollowStart& start)
{
	const FollowTarget target = followTarget(query);
	if (start.isHead)
		return QStringLiteral("reverse(follow(%1, %2))").arg(target.file, start.revset);
	return QStringLiteral("reverse(follow(%2, %1) or (%1:: and ancestors(%3) and file(%2)))").arg(start.revset, target.file, target.head);
}

// Only called without followRenames. Every changeset without -r.
// CheckedOut also walks the public heads of `.`'s named branch: a pull moves them past `.` without updating to them.
// Must precede the pattern and the pathspec, which are positional.
void appendRevisionScope(QStringList& args, const Repository::LogQuery& query)
{
	using Scope = Repository::LogQuery::Scope;
	assert_r(!query.followRenames);
	if (query.scope == Scope::Tip)
		args << QStringLiteral("-r") << QStringLiteral("reverse(ancestors(%1))").arg(quotedRevsetString(query.tip));
	else if (query.scope == Scope::CheckedOut)
		args << QStringLiteral("-r") << QStringLiteral("reverse(ancestors(. or heads(branch(.) and public())))");
}

// Must come last: the pathspec closes the argument list
void appendPathLimit(QStringList& args, const Repository::LogQuery& query)
{
	if (!query.paths.isEmpty())
		args << QStringLiteral("--") << query.paths;
}

// `hg grep` has no fixed-string mode, so the term has to be escaped. It carries the listing's own scope: the
// searched revisions are the ones the result is shown among.
// With followRenames, -f from the FollowStart: a later changeset deleting the file is not searched.
QStringList grepArgs(const Repository::LogQuery& query, const FollowStart& followStart)
{
	QStringList args = { QStringLiteral("grep"), QStringLiteral("--diff"),
		QStringLiteral("-T"), QStringLiteral("json") };
	if (query.ignoreCase)
		args << QStringLiteral("-i");
	if (query.followRenames)
		args << QStringLiteral("-f") << QStringLiteral("-r") << followStart.revset;
	else
		appendRevisionScope(args, query);
	args << escapedForRegex(query.contentSearch);
	appendPathLimit(args, query);
	return args;
}

// The found changesets as one revset, capped and sorted newest first (hg's own order for a union is the
// opposite of the log view's)
QString revsetOf(const std::vector<Hg::GrepMatch>& matches, int maxCommits)
{
	QStringList nodes;
	for (const Hg::GrepMatch& match : matches)
	{
		if (nodes.size() >= maxCommits)
			break;
		nodes << match.node;
	}
	return QStringLiteral("sort(%1, -rev)").arg(nodes.join(QLatin1Char('+')));
}

// --git: names renames and binary files instead of printing every line as added.
// -p: the enclosing function's name in the hunk header, as git prints it.
// -Z (git's --ignore-cr-at-eol): whether a line-endings-only change shows is a display setting.
// The line counts come from these same args, so they always match the shown diff.
// Either way the row still commits its content verbatim.
QStringList diffArgs()
{
	QStringList args = { QStringLiteral("diff"), QStringLiteral("--git"), QStringLiteral("-p") };
	if (!QSettings{}.value(Settings::ShowLineEndingOnlyChangesKey, Settings::ShowLineEndingOnlyChangesDefault).toBool())
		args << QStringLiteral("-Z");
	return args;
}

// No context lines: for line counting
QStringList contextFreeDiffArgs()
{
	QStringList args = diffArgs();
	args << QStringLiteral("-U") << QStringLiteral("0");
	return args;
}

// One changeset's subrepo pointer moves, as the diff of .hgsubstate. `path:` keeps the name a literal path
// rather than a pattern.
QStringList substateDiffArgs(const QString& sha)
{
	QStringList args = contextFreeDiffArgs();
	args << QStringLiteral("-c") << sha << QStringLiteral("--") << QStringLiteral("path:.hgsubstate");
	return args;
}

// A pointer move in .hgsubstate's own format, which the diff view colors like any diff
QByteArray pointerMoveText(const Hg::SubrepoPointerChange& change)
{
	QByteArray text;
	if (!change.oldNode.isEmpty())
		text += "-" + change.oldNode.toUtf8() + " " + change.path.toUtf8() + "\n";
	if (!change.newNode.isEmpty())
		text += "+" + change.newNode.toUtf8() + " " + change.path.toUtf8() + "\n";
	return text;
}

// hg's null node, which the second parent holds unless a merge is uncommitted
constexpr QLatin1String NullNode{ "0000000000000000000000000000000000000000" };

// The two parent nodes dirstate-v1 opens with, 20 bytes each, hex here. Both empty where the file cannot be
// read, and where it is dirstate-v2, whose docket this does not parse.
std::array<QString, 2> dirstateParents(const QString& repoPath)
{
	const QDir repo{ repoPath };
	QFile dirstate{ repo.filePath(QStringLiteral(".hg/dirstate")) };
	// A missing file means a repository without a commit, or on Windows that hg is replacing it (hg.md, "Replacing the dirstate").
	// hg does that under the wlock, and the gap lasts under a millisecond. Without the wlock one more try is enough: the
	// replacement may have ended between the two checks.
	// Few sleeps: this runs on the GUI thread, each can take 15 ms on Windows, and a first commit or a clone holds the wlock for long.
	for (int attempt = 0; !dirstate.open(QIODevice::ReadOnly); ++attempt)
	{
		const bool wlockHeld = QFileInfo::exists(repo.filePath(QStringLiteral(".hg/wlock")));
		if (attempt == 3 || (attempt > 0 && !wlockHeld))
			return {};
		if (wlockHeld)
			std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
	}

	const QByteArray parents = dirstate.read(40);
	if (parents.size() != 40 || parents.startsWith("dirstate-v2"))
		return {};

	return { QString::fromLatin1(parents.left(20).toHex()), QString::fromLatin1(parents.sliced(20).toHex()) };
}

// One unfinished operation as the .hg directory records it, with the arguments that end it.
struct HgOperation
{
	RepoOp op = RepoOp::None;
	OperationHint hint;
	QStringList continueArgs; // empty where committing is what finishes it
	QStringList abortArgs;
};

// Every hg operation but a merge is finished by continuing it, which this app does not do, so each is
// Unmodelled and its hint names the command.
// The mergestate is not tested: graft, rebase and unshelve all leave one when they conflict, so it names no
// operation. An uncommitted merge is the dirstate's second parent instead.
// Bisect last: an operation started mid-bisect owns the commit until it ends, as in git.
// Each operation's extension is enabled per command, as undoLastCommit enables uncommit.
HgOperation operationInHgDir(const QString& repoPath)
{
	const QDir repo{ repoPath };
	const auto leaves = [&repo](QLatin1String marker) {
		return QFileInfo::exists(repo.filePath(QStringLiteral(".hg/") + marker));
	};
	// `prefix` enables the extension the command lives in, empty for one that ships enabled.
	// `ender` differs because not every extension offers --abort.
	const auto continued = [](QLatin1String name, const QStringList& prefix, QLatin1String ender, bool abortRewinds = true) {
		return HgOperation{ .op = RepoOp::Unmodelled,
			.hint = { .name = name, .continueCommand = QStringLiteral("hg %1 --continue").arg(name),
				.abortRewinds = abortRewinds },
			.continueArgs = prefix + QStringList{ name, QStringLiteral("--continue") },
			.abortArgs = prefix + QStringList{ name, ender } };
	};
	const auto enabling = [](QLatin1String extension) {
		return QStringList{ QStringLiteral("--config"), QStringLiteral("extensions.%1=").arg(extension) };
	};

	if (const QString secondParent = dirstateParents(repoPath)[1]; !secondParent.isEmpty() && secondParent != NullNode)
		return { .op = RepoOp::Merge, .hint = { .name = QStringLiteral("merge") },
			.abortArgs = { QStringLiteral("merge"), QStringLiteral("--abort") } };
	if (leaves(QLatin1String("graftstate")))
		return continued(QLatin1String("graft"), {}, QLatin1String("--abort"));
	if (leaves(QLatin1String("rebasestate")))
		return continued(QLatin1String("rebase"), enabling(QLatin1String("rebase")), QLatin1String("--abort"));
	if (leaves(QLatin1String("histedit-state")))
		return continued(QLatin1String("histedit"), enabling(QLatin1String("histedit")), QLatin1String("--abort"));
	if (leaves(QLatin1String("shelvedstate")))
		return continued(QLatin1String("unshelve"), enabling(QLatin1String("shelve")), QLatin1String("--abort"));
	// transplant has no --abort: --stop keeps the changesets it already transplanted
	if (leaves(QLatin1String("transplant/journal")))
		return continued(QLatin1String("transplant"), enabling(QLatin1String("transplant")),
			QLatin1String("--stop"), /*abortRewinds=*/false);
	if (leaves(QLatin1String("bisect.state")))
		return { .op = RepoOp::Bisect, .hint = { .name = QStringLiteral("bisect") },
			.abortArgs = { QStringLiteral("bisect"), QStringLiteral("--reset") } };
	return {};
}

// When .hg/dirstate was last written; absent without the file
std::optional<thin_io::timestamp> dirstateWriteTime(const QString& repoPath)
{
	const auto nativePath = thin_io::native_path(QDir{ repoPath }.filePath(QStringLiteral(".hg/dirstate")));
	const auto status = thin_io::get_entry_status(nativePath.data(), thin_io::link_behavior::follow);
	return status ? std::optional{ status->times.last_write } : std::nullopt;
}

} // namespace

struct HgRepository::RefreshRun
{
	bool inOrder = false; // see repeatRefreshInOrder()
	std::vector<CommitFileChange> status;
	std::map<QString, LineCounts> changeCounts; // by path; only files with countable lines have one
	std::vector<CommitRecord> head; // `.`; the null changeset in an unborn repository
	Hg::WorkingDirectory workingDir;
	QString parentBranchWithChild; // the parent's branch when a child of the parent is on it; empty when the parent is its head
	QStringList pathNames; // the configured [paths] names; which one a push contacts is stateFromRun's call
	std::vector<CommitRecord> unpushed; // the drafts `push -r .` would send
	QStringList conflicted; // only queried while a mergestate exists
	std::map<QString, QString> subrepoNodes; // the changeset each subrepo is actually on; absent if unread
	std::map<QString, SubmoduleContent> subrepoContent; // absent if unread

	QString failure;

	void noteFailure(const ProcessResult& result)
	{
		if (failure.isEmpty())
			failure = result.errorText();
	}

	// Called for each hg repository the run queries, before the queries start
	void recordDirstate([[maybe_unused]] const QString& repoPath)
	{
#ifdef Q_OS_WIN // elsewhere hg replaces the file atomically, and a repeated run would gain nothing
		dirstateWriteTimes.emplace(repoPath, dirstateWriteTime(repoPath));
#endif
	}

	// Whether an answer may be wrong. On Windows hg replaces .hg/dirstate in two steps, and a query reading it in between
	// finds no file: it answers, mostly without an error, that there is no parent changeset and no file is tracked.
	// The run does this to itself: its `status` and `diff` can rewrite the dirstate while its other queries read it
	// (hg.md, "Replacing the dirstate").
	[[nodiscard]] bool dirstateReplaced() const
	{
		return std::ranges::any_of(dirstateWriteTimes, [](const auto& recorded) { return dirstateWriteTime(recorded.first) != recorded.second; });
	}

private:
	std::map<QString, std::optional<thin_io::timestamp>> dirstateWriteTimes; // by repository path, as the run started
};

HgRepository::HgRepository(QString rootPath, QObject* parent) :
	Repository(std::move(rootPath), parent)
{
	Hg::repositoryOpened(path());
}

HgRepository::~HgRepository()
{
	Hg::repositoryClosed(path());
}

void HgRepository::startRefresh()
{
	beginRefreshRun();
	// One round: every hg invocation pays Python startup, so nothing waits that does not have to
	QueryRound round{ refreshQueries(), [self = QPointer<HgRepository>{ this }] {
		if (self)
			self->finishRefresh();
	} };
	launchStatusQueries(round);
	launchDiffQuery(round);
	launchStateQueries(round);
}

// The queries that can rewrite a dirstate run first, one at a time per repository, so that nothing reads one while it is replaced.
// Trying again in parallel would not do: right after a commit every `status` rewrites the dirstate.
// Another hg can still replace one meanwhile. The watch reports that as a change, so another refresh follows.
void HgRepository::repeatRefreshInOrder()
{
	beginRefreshRun();
	_run->inOrder = true;
	const QPointer<HgRepository> self{ this };
	QueryRound statuses{ refreshQueries(), [self] {
		if (!self)
			return;
		QueryRound diff{ self->refreshQueries(), [self] {
			if (!self)
				return;
			QueryRound state{ self->refreshQueries(), [self] {
				if (self)
					self->finishRefresh();
			} };
			self->launchStateQueries(state);
		} };
		self->launchDiffQuery(diff);
	} };
	launchStatusQueries(statuses);
}

void HgRepository::beginRefreshRun()
{
	_run = std::make_shared<RefreshRun>();
	_gitDirectoryProbe.forget();

	// Re-read first: this decides which subrepos are asked about, and which tool answers for each
	_subrepoNodes = Hg::parseSubrepoState(fileContents(QDir{ path() }.filePath(QStringLiteral(".hgsubstate"))));
	_subrepoSources = Hg::parseSubrepoSources(fileContents(QDir{ path() }.filePath(QStringLiteral(".hgsub"))));

	_run->recordDirstate(path());
	for (const auto& subrepo : _subrepoNodes)
	{
		if (!isGitSubrepo(subrepo.first))
			_run->recordDirstate(QDir{ path() }.filePath(subrepo.first));
	}
}

void HgRepository::launchStatusQueries(QueryRound& round)
{
	const std::shared_ptr<RefreshRun> run = _run;

	// Not recursing: a subrepo's content is asked of the subrepo itself, and the parent's list holds the
	// subrepo rather than the files under it.
	// A fresh repository: the untracked rows depend on the ignore files.
	Hg::run(path(), { QStringLiteral("status"), QStringLiteral("-C"), QStringLiteral("-T"), QStringLiteral("json") }, this,
		round.tracked([run](const ProcessResult& r) {
			if (r.ok)
				run->status = Hg::parseStatus(r.out);
			else
				run->noteFailure(r);
		}), {}, Hg::Transport::ServerFreshRepository);

	for (const auto& subrepo : _subrepoNodes)
	{
		const QString& subPath = subrepo.first;
		if (isGitSubrepo(subPath) || !subrepoCloned(subPath))
			continue;

		// Dirtiness is queried in the subrepo, not via the parent's recursing status: that compares against the
		// node .hgsubstate records rather than the subrepo's parent changeset, so after a committed pointer move
		// it reports the files as modified, exactly when the pointer must be committable.
		// The subrepo's own status must recurse: a nested subrepo the enclosing one has not recorded yet is
		// uncommitted work there, which blocks this row.
		// A fresh repository: whether untracked files make the subrepo dirty depends on its ignore files
		Hg::run(QDir{ path() }.filePath(subPath), { QStringLiteral("status"), QStringLiteral("-S"), QStringLiteral("-T"), QStringLiteral("json") }, this,
			round.tracked([run, subPath](const ProcessResult& r) {
				run->subrepoContent[subPath] = submoduleContentOf(r.ok, Hg::parseDirtiness(r.out));
			}), {}, Hg::Transport::ServerFreshRepository);
	}
}

void HgRepository::launchDiffQuery(QueryRound& round)
{
	// Failure costs the rows their counts, which is a shorter answer rather than a wrong one
	round.launch(path(), contextFreeDiffArgs(),
		[run = _run](const ProcessResult& r) { run->changeCounts = Hg::parseDiffCounts(r.out); });
}

// The queries that only read
void HgRepository::launchStateQueries(QueryRound& round)
{
	const std::shared_ptr<RefreshRun> run = _run;

	// The parent changeset: what the next commit builds on, and what the header names
	round.launch(path(), { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("json") },
		[run](const ProcessResult& r) {
			if (r.ok)
				run->head = Hg::parseCommitLog(r.out);
			else
				run->noteFailure(r);
		});
	// The working directory carries the branch a commit would land on (after `hg branch`, the parent
	// changeset does not yet) and has two parents while a merge is uncommitted
	round.launch(path(), workingDirectoryArgs(),
		[run](const ProcessResult& r) {
			if (r.ok)
				run->workingDir = Hg::parseWorkingDirectory(r.out);
			else
				run->noteFailure(r); // unread, a merge in progress is indistinguishable from none
		});
	// Failure costs only the new-head warning
	round.launch(path(), { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("children(.) and branch(.)"), QStringLiteral("-l"),
			QStringLiteral("1"), QStringLiteral("-T"), QStringLiteral("{branch}") },
		[run](const ProcessResult& r) {
			if (r.ok)
				run->parentBranchWithChild = Hg::textFromOutput(r.out).trimmed();
		});
	// No configured path is an answer, not a failure: nowhere to push to
	round.launch(path(), configuredPathsArgs(),
		[run](const ProcessResult& r) { run->pathNames = Hg::parsePathNames(r.out); });
	// Drafts among the ancestors of the parent: what `push -r .` sends, next to which this count is shown.
	// Without a remote every changeset is draft, so stateFromRun only reads this when there is one.
	round.launch(path(), { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("draft() and ::."),
			QStringLiteral("-T"), QStringLiteral("json") },
		[run](const ProcessResult& r) { run->unpushed = Hg::parseCommitLog(r.out); });

	// `status` reports a conflicted file as modified; only the mergestate knows better.
	// Every command that can conflict (merge, graft, rebase, update over local changes) leaves a mergestate
	// until the resolve is committed or aborted, so its absence is a complete answer.
	if (QFileInfo::exists(QDir{ path() }.filePath(QStringLiteral(".hg/merge"))))
	{
		round.launch(path(), { QStringLiteral("resolve"), QStringLiteral("--list"), QStringLiteral("-T"), QStringLiteral("json") },
			[run](const ProcessResult& r) { run->conflicted = Hg::parseUnresolvedPaths(r.out); });
	}

	// Each subrepo's own parent changeset, and a git one's dirtiness
	for (const auto& subrepo : _subrepoNodes)
	{
		const QString& subPath = subrepo.first;
		const QString workDir = QDir{ path() }.filePath(subPath);
		if (!subrepoCloned(subPath))
			continue; // never cloned, or not a repository anymore

		if (isGitSubrepo(subPath))
		{
			// Needs no flag: git status reports a submodule holding its own commits as modified
			round.launch(workDir, { QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("-z") },
				[run, subPath = subPath](const ProcessResult& r) {
					run->subrepoContent[subPath] = submoduleContentOf(r.ok, Git::parsePorcelainDirtiness(r.out));
				});
			round.launch(workDir, { QStringLiteral("rev-parse"), QStringLiteral("HEAD") },
				[run, subPath = subPath](const ProcessResult& r) {
					if (r.ok)
						run->subrepoNodes[subPath] = QString::fromUtf8(r.out.trimmed());
				});
			continue;
		}
		round.launch(workDir, { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("json") },
			[run, subPath = subPath](const ProcessResult& r) {
				const std::vector<CommitRecord> parent = Hg::parseCommitLog(r.out);
				if (r.ok && !parent.empty())
					run->subrepoNodes[subPath] = parent.front().sha;
			});
	}
}

void HgRepository::finishRefresh()
{
	const RefreshRun& run = *_run;
	if (!run.inOrder && run.dirstateReplaced())
	{
		repeatRefreshInOrder();
		return;
	}

	RepoState state;
	std::vector<FileEntry> files;
	if (run.failure.isEmpty())
	{
		state = stateFromRun(run);
		files = filesFromRun(run);
	}
	state.readFailure = run.failure;

	_run.reset();
	completeRefresh(std::move(state), std::move(files));
}

RepoState HgRepository::stateFromRun(const RefreshRun& run) const
{
	const CommitRecord head = run.head.empty() ? CommitRecord{} : run.head.front();

	RepoState state;
	state.unborn = head.sha.isEmpty() || head.sha == QLatin1String(Hg::NullNode);
	state.headSha = state.unborn ? QString{} : head.sha;
	state.headMessage = state.unborn ? QString{} : head.message.trimmed();
	state.headParentCount = int(head.parents.size()); // the parser already drops a root changeset's null parent
	// The named branch (`default` unless another was created); bookmarks are not read, and hg has no detached state
	state.branch = run.workingDir.branch;
	// After `hg branch`, the working directory's branch differs and a commit starts that branch instead
	state.commitAddsHead = !run.parentBranchWithChild.isEmpty() && run.parentBranchWithChild == state.branch;
	state.upstream = pushPathName(run.pathNames);
	// `hg incoming` contacts default alone, and aborts without it
	const QString pullPathName = QStringLiteral("default");
	state.separateIncomingSource = run.pathNames.contains(pullPathName) ? pullPathName : QString{};
	// Set by checkIncoming() and carried over: Mercurial keeps no local ref to read it from
	state.behind = Repository::state().behind;
	state.behindBranch = Repository::state().behindBranch;

	if (!state.upstream.isEmpty())
	{
		state.ahead = int(run.unpushed.size());
		for (const CommitRecord& commit : run.unpushed)
		{
			if (state.unpushedSubjects.size() >= MaxUnpushedLogEntries)
				break;
			state.unpushedSubjects << commit.subject();
		}
	}

	// From .hgsub, which declares subrepos; .hgsubstate lags a newly added one by a commit. The map is keyed
	// by path, so this comes out in path order.
	for (const auto& subrepo : _subrepoSources)
		state.submodules << subrepo.first;

	const HgOperation operation = operationInHgDir(path());
	state.op = operation.op;
	state.opHint = operation.hint;
	// A dirstate-v2 repository hides its parents from operationInHgDir; the run read them through hg
	if (state.op == RepoOp::None && run.workingDir.parents.size() > 1)
	{
		state.op = RepoOp::Merge;
		state.opHint = { .name = QStringLiteral("merge") };
	}
	return state;
}

std::vector<FileEntry> HgRepository::filesFromRun(const RefreshRun& run) const
{
	std::vector<FileEntry> files;

	for (const CommitFileChange& change : run.status)
	{
		const ChangeType type = run.conflicted.contains(change.path) ? ChangeType::Conflicted : change.type;
		FileEntry entry{ .path = change.path, .oldPath = change.oldPath, .type = type };
		if (const auto counted = run.changeCounts.find(change.path); counted != run.changeCounts.end())
			entry.lineCounts = counted->second;
		files.push_back(std::move(entry));
	}

	// A modified-here/deleted-there conflict keeps the local file with an empty status, so it has no row;
	// the mergestate is the only evidence
	for (const QString& conflictedPath : run.conflicted)
	{
		if (std::ranges::none_of(files, [&](const FileEntry& f) { return f.path == conflictedPath; }))
			files.push_back({ .path = conflictedPath, .type = ChangeType::Conflicted });
	}

	for (const auto& [subPath, recordedNode] : _subrepoNodes)
	{
		if (!subrepoCloned(subPath))
			continue; // never cloned, or not a repository anymore

		const auto contentInside = run.subrepoContent.find(subPath);
		const auto currentNode = run.subrepoNodes.find(subPath);
		FileEntry entry{ .path = subPath, .isSubmodule = true,
			.content = contentInside != run.subrepoContent.end() ? contentInside->second : SubmoduleContent::Unknown };
		if (currentNode == run.subrepoNodes.end())
		{
			// Whether the pointer moved is unknown, which blocks committing it as much as dirty content does
			if (entry.content == SubmoduleContent::Clean || entry.content == SubmoduleContent::Untracked)
				entry.content = SubmoduleContent::Unknown;
		}
		else
			entry.pointerMoved = currentNode->second != recordedNode;

		if (entry.pointerMoved || entry.contentBlocksPointer())
			files.push_back(std::move(entry));
	}
	return files;
}

RepoOp HgRepository::probeOperation() const
{
	// An uncommitted merge on a dirstate-v2 repository probes as no operation, its parents being unreadable
	// here; the base contract covers what a probe can and cannot show.
	return operationInHgDir(path()).op;
}

QString HgRepository::probeHeadSha() const
{
	// An empty repository's null parent is a value the stamp can use, not a read failure
	return dirstateParents(path())[0];
}

bool HgRepository::isGitSubrepo(const QString& subrepoPath) const
{
	const auto source = _subrepoSources.find(subrepoPath);
	return source != _subrepoSources.end() && Hg::subrepoKind(source->second) == VcsKind::Git;
}

// Directory existence is not enough: hg queried in a marker-less directory resolves upward and answers for
// the parent. A submodule's .git may be a file, which exists() covers.
bool HgRepository::subrepoCloned(const QString& subrepoPath) const
{
	const QDir workDir{ QDir{ path() }.filePath(subrepoPath) };
	return QFileInfo::exists(workDir.filePath(isGitSubrepo(subrepoPath) ? QStringLiteral(".git") : QStringLiteral(".hg")));
}

QueryRound::Launcher HgRepository::refreshQueries()
{
	return [this](const QString& workDir, QStringList args, Vcs::Callback onResult) {
		if (workDir != path() && isGitSubrepo(QDir{ path() }.relativeFilePath(workDir)))
			Git::run(workDir, std::move(args), this, std::move(onResult), {}, /*readOnlyQuery=*/true);
		else
			Hg::run(workDir, std::move(args), this, std::move(onResult));
	};
}

std::shared_ptr<QTemporaryFile> HgRepository::openPathspecFile(const QStringList& paths, const Vcs::Callback& onFailure)
{
	// Not Git::nulJoinedPaths: hg reads the listfile as local-encoding bytes on every platform, git's
	// pathspec bytes are UTF-8 on Windows
	QByteArray joined;
	for (const QString& path : paths)
	{
		joined += Hg::localBytes(path);
		joined += '\0';
	}
	return Vcs::openTempFile(joined, QStringLiteral("pathspec"), this, onFailure);
}

void HgRepository::runWithPathspec(const QString& workDir, QStringList args, const QStringList& paths, Vcs::Answer<void> onDone)
{
	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	const auto pathspecFile = openPathspecFile(paths, report);
	if (!pathspecFile)
		return;

	args << listfilePattern(pathspecFile);
	Hg::run(workDir, std::move(args), this, [pathspecFile, report](const ProcessResult& result) { report(result); });
}

void HgRepository::rollBackAddThenReport(const QStringList& untrackedPaths, const ProcessResult& result, const Vcs::Callback& report)
{
	if (result.ok || untrackedPaths.isEmpty())
	{
		report(result);
		return;
	}
	unAdd(untrackedPaths, [report, result](std::expected<void, QString>) { report(result); });
}

void HgRepository::commit(const QString& message, const QStringList& pathspec, const QStringList& untrackedPaths, Vcs::Answer<void> onDone)
{
	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	const auto messageFile = Vcs::openMessageFile(Hg::localBytes(message), this, report);
	if (!messageFile)
		return;
	const auto pathspecFile = openPathspecFile(pathspec, report);
	if (!pathspecFile)
		return;

	const auto runCommit = [this, messageFile, pathspecFile, untrackedPaths, report] {
		Hg::run(path(), { QStringLiteral("commit"), QStringLiteral("-l"), messageFile->fileName(), listfilePattern(pathspecFile) }, this,
			[this, messageFile, pathspecFile, untrackedPaths, report](const ProcessResult& result) {
				rollBackAddThenReport(untrackedPaths, result, report);
			});
	};

	// Subrepo paths go to the commit only, which records their pointers: addremove recurses into a listed subrepo
	// and adds every unknown file there
	QStringList filePaths;
	for (const QString& checkedPath : pathspec)
	{
		if (!_subrepoSources.contains(checkedPath))
			filePaths << checkedPath;
	}
	if (filePaths.isEmpty())
	{
		runCommit();
		return;
	}
	const auto filePathsFile = openPathspecFile(filePaths, report);
	if (!filePathsFile)
		return;

	// Adds the untracked files and records the missing ones as removed: a missing file cannot be committed by name.
	// -I: a forgotten file is removed but still on disk, and addremove would add it back.
	// A fresh repository: unknown() depends on the ignore files.
	Hg::run(path(), { QStringLiteral("addremove"), QStringLiteral("-I"), QStringLiteral("set:unknown() or missing()"),
			listfilePattern(filePathsFile) }, this,
		[this, filePathsFile, runCommit, untrackedPaths, report](const ProcessResult& result) {
			if (result.ok)
				runCommit();
			else
				rollBackAddThenReport(untrackedPaths, result, report);
		}, {}, Hg::Transport::ServerFreshRepository);
}

void HgRepository::commitMergeState(const QString& message, const QStringList& untrackedPaths, Vcs::Answer<void> onDone)
{
	const Vcs::Callback report = Vcs::reporting(std::move(onDone));
	const auto messageFile = Vcs::openMessageFile(Hg::localBytes(message), this, report);
	if (!messageFile)
		return;

	const auto runCommit = [this, messageFile, untrackedPaths, report] {
		// No pathspec: a merge cannot be committed in parts. No -A either: unscoped, it would sweep in every
		// unknown file rather than the ticked ones.
		Hg::run(path(), { QStringLiteral("commit"), QStringLiteral("-l"), messageFile->fileName() }, this,
			[this, messageFile, untrackedPaths, report](const ProcessResult& result) {
				rollBackAddThenReport(untrackedPaths, result, report);
			});
	};

	if (untrackedPaths.isEmpty())
	{
		runCommit();
		return;
	}
	const auto pathspecFile = openPathspecFile(untrackedPaths, report);
	if (!pathspecFile)
		return;
	Hg::run(path(), { QStringLiteral("add"), listfilePattern(pathspecFile) }, this,
		[this, pathspecFile, runCommit, untrackedPaths, report](const ProcessResult& result) {
			if (result.ok)
				runCommit();
			else
				rollBackAddThenReport(untrackedPaths, result, report);
		});
}

void HgRepository::undoLastCommit(Vcs::Answer<void> onDone)
{
	// `uncommit` ships with hg but is off by default, so the command enables it for itself.
	// Narrower than `rollback`, which undoes the last transaction of any kind; refuses public and merge changesets.
	// --allow-dirty-working-copy: whatever the commit did not take is still modified.
	Hg::run(path(), { QStringLiteral("--config"), QStringLiteral("extensions.uncommit="),
		QStringLiteral("uncommit"), QStringLiteral("--allow-dirty-working-copy") },
		this, Vcs::reporting(std::move(onDone)));
}

void HgRepository::abortOperation(Vcs::Answer<void> onDone)
{
	// Read at action time rather than carried in the state: the .hg directory is the current answer for which
	// operation is running.
	// bisect --reset only clears the session state: unlike git's, it does not move the working directory.
	QStringList args = operationInHgDir(path()).abortArgs;
	if (args.isEmpty() && state().op == RepoOp::Merge)
		args = { QStringLiteral("merge"), QStringLiteral("--abort") }; // the dirstate-v2 merge only the run saw
	if (args.isEmpty()) // the operation ended or changed outside the app since the refresh that enabled the action
	{
		Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("No operation to abort.")));
		return;
	}

	Hg::run(path(), std::move(args), this, Vcs::reporting(std::move(onDone)));
}

void HgRepository::continueOperation(Vcs::Answer<void> onDone)
{
	// A histedit stopped on a `mess` action opens the user's editor here and waits for it to close
	QStringList args = operationInHgDir(path()).continueArgs;
	if (args.isEmpty()) // the operation ended or changed outside the app since the refresh that enabled the action
	{
		Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("No operation to continue.")));
		return;
	}

	Hg::run(path(), std::move(args), this, Vcs::reporting(std::move(onDone)));
}

void HgRepository::planContinue(const QString& /*message*/, Vcs::Answer<ContinuePlan> onDone)
{
	const QStringList args = operationInHgDir(path()).continueArgs;
	if (args.isEmpty()) // the operation ended or changed outside the app since the refresh that enabled the action
	{
		Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("No operation to continue.")));
		return;
	}

	Vcs::answerLater(this, std::move(onDone), ContinuePlan{ .next = { Hg::executablePath(), args } });
}

void HgRepository::planPush(PushMode mode, const QString& upToCommit, Vcs::Answer<std::vector<PushStep>> onDone)
{
	assert_r((mode == PushMode::UpTo) == !upToCommit.isEmpty());
	if (mode == PushMode::Branch)
	{
		Vcs::answerLater(this, std::move(onDone), std::vector<PushStep>{ { .workDir = path() } });
		return;
	}

	Hg::run(path(), { QStringLiteral("log"), QStringLiteral("-r"), QLatin1String(OneByOnePushCandidatesRevset), QStringLiteral("-T"),
			QStringLiteral("json") }, this,
		[this, workDir = path(), upToCommit, onDone = std::move(onDone)](const ProcessResult& result) mutable {
			if (!result.ok)
			{
				onDone(std::unexpected(result.errorText()));
				return;
			}

			const QStringList line = firstParentLineOldestFirst(Hg::parseCommitLog(result.out));
			if (!upToCommit.isEmpty())
			{
				if (line.contains(upToCommit))
					onDone(std::vector<PushStep>{ { .workDir = workDir, .commit = upToCommit } });
				else
					refuseChangesetNotPushable(workDir, upToCommit, this, std::move(onDone));
				return;
			}

			std::vector<PushStep> steps;
			for (const QString& node : line)
				steps.push_back({ .workDir = workDir, .commit = node });
			if (steps.empty())
				onDone(std::unexpected(QObject::tr("Nothing to push one by one: the working directory's parent is public already.")));
			else
				onDone(std::move(steps));
		});
}

// Read from disk, not from the refreshed state: the history window pushes a repository nothing refreshes
std::vector<RepositoryLocation> HgRepository::submodulesPushedBy(const std::vector<PushStep>& /*plan*/) const
{
	std::vector<RepositoryLocation> subrepos;
	for (const auto& subrepo : Hg::parseSubrepoSources(fileContents(QDir{ path() }.filePath(QStringLiteral(".hgsub")))))
	{
		const RepositoryLocation location = nestedRepositoryLocation(subrepo.first);
		if (location.kind == VcsKind::Git || QFileInfo::exists(QDir{ location.root }.filePath(QStringLiteral(".hg"))))
			subrepos.push_back(location);
	}
	return subrepos;
}

Vcs::Job* HgRepository::runPushStep(const PushStep& step, bool /*setUpstream*/, Vcs::Callback onDone)
{
	// Its own process: a push must not run on a shared server (see Hg::Transport)
	// Status text goes to stderr: hg flushes it per write, while stdout waits in a buffer until exit
	// Meter delays are shortened: a push of many subrepos is a series of short topics
	return Hg::run(step.workDir, { QStringLiteral("--config"), QStringLiteral("ui.message-output=stderr"),
		QStringLiteral("--config"), QStringLiteral("progress.assume-tty=True"),
		QStringLiteral("--config"), QStringLiteral("progress.delay=0.5"),
		QStringLiteral("--config"), QStringLiteral("progress.changedelay=0.3"),
		QStringLiteral("push"), QStringLiteral("-r"), step.commit.isEmpty() ? QStringLiteral(".") : step.commit }, this,
		tolerantOfEmptyResult(std::move(onDone)), {}, Hg::Transport::Process);
}

std::optional<QString> HgRepository::missingUpstreamName(const PushStep& /*step*/, const ProcessResult& /*failure*/) const
{
	return {}; // a push path is repository-wide, with no per-branch upstream to configure
}

QString HgRepository::pushCommandLabel(const PushStep& step, bool /*setUpstream*/) const
{
	return QStringLiteral("hg push -r ") + (step.commit.isEmpty() ? QStringLiteral(".") : step.commit);
}

void HgRepository::checkIncoming(bool /*interactive*/, const QString& /*detachedHeadBranch*/, int maxCommits, const QObject* context,
	Vcs::Answer<std::vector<CommitRecord>> onDone)
{
	// The branch as hg has it now: state() may be older, and is unread for a subrepo no window is open on.
	// Not from `hg branch`, whose output replaces what the local encoding cannot hold.
	runQuery(path(), workingDirectoryArgs(), context, [this, context, maxCommits, onDone = std::move(onDone)](const ProcessResult& workingDir) mutable {
		if (!workingDir.ok)
		{
			onDone(std::unexpected(workingDir.errorText()));
			return;
		}

		const QString branch = Hg::parseWorkingDirectory(workingDir.out).branch;
		// Always one branch: hg downloads what it lists, so a check of the whole repository transfers the other branches a clone lacks.
		// -r is the branch's tip. -b takes every head of the branch, the closed ones included, and looks each up in a request of its own.
		// A name the local encoding cannot hold cannot be passed: `-b .` has hg read it from the working directory.
		const bool canPassName = Hg::textFromOutput(Hg::localBytes(branch)) == branch;
		// No -l: it limits only what hg prints, and the count must be whole
		runQuery(path(), { QStringLiteral("incoming"), QStringLiteral("--newest-first"), canPassName ? QStringLiteral("-r") : QStringLiteral("-b"),
			canPassName ? branch : QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("json") }, context,
			tolerantOfEmptyResult([this, branch, maxCommits, onDone = std::move(onDone)](const ProcessResult& result) {
				if (!result.ok && !remoteLacksBranch(result))
				{
					onDone(std::unexpected(result.errorText()));
					return;
				}

				std::vector<CommitRecord> commits = Hg::parseCommitLog(result.out);
				setBehindCount(int(commits.size()), branch);
				if (commits.size() > size_t(maxCommits))
					commits.resize(size_t(maxCommits));
				// Revision numbers are the remote's; pulling would number these differently
				for (CommitRecord& commit : commits)
					commit.revision.reset();
				onDone(std::move(commits));
			}));
	});
}

void HgRepository::addToIndex(const QStringList& paths, Vcs::Answer<void> onDone)
{
	runWithPathspec(path(), { QStringLiteral("add") }, paths, std::move(onDone));
}

// The mergestate entry goes from U to R; the file itself is not touched
void HgRepository::markResolved(const QStringList& paths, Vcs::Answer<void> onDone)
{
	runWithPathspec(path(), { QStringLiteral("resolve"), QStringLiteral("-m") }, paths, std::move(onDone));
}

void HgRepository::unAdd(const QStringList& paths, Vcs::Answer<void> onDone)
{
	runWithPathspec(path(), { QStringLiteral("forget") }, paths, std::move(onDone));
}

void HgRepository::discardChanges(const QStringList& pathspec, Vcs::Answer<void> onDone)
{
	// -C: without it every reverted file leaves a .orig copy, which the next refresh would list as untracked
	runWithPathspec(path(), { QStringLiteral("revert"), QStringLiteral("-C"), QStringLiteral("--rev"), QStringLiteral(".") },
		pathspec, std::move(onDone));
}

void HgRepository::submoduleDiscardPlan(const QString& repoRelativePath, const QObject* context,
	std::function<void(SubmoduleDiscardPlan)> onDone) const
{
	const QString workDir = QDir{ path() }.filePath(repoRelativePath);
	if (isGitSubrepo(repoRelativePath))
	{
		Git::uncommittedDiscardPlan(workDir, context, std::move(onDone));
		return;
	}

	// A mergestate outlives its command until the resolve is committed or aborted (see startRefresh), so its
	// presence answers for every command that can conflict. Bisect is refused like the git path refuses it.
	const QString refusal = QFileInfo::exists(QDir{ workDir }.filePath(QStringLiteral(".hg/merge")))
		? QObject::tr("An unfinished merge, graft or rebase is in progress there. Finish or abort it first.")
		: QFileInfo::exists(QDir{ workDir }.filePath(QStringLiteral(".hg/bisect.state")))
			? QObject::tr("A bisect is in progress there. Finish or reset it first.") : QString{};
	if (!refusal.isEmpty())
	{
		Vcs::answerLater(context, std::move(onDone), SubmoduleDiscardPlan{ .refusal = refusal });
		return;
	}

	// One after the other: `status` can rewrite the dirstate, and a log reading it meanwhile would miss an uncommitted merge
	// (hg.md, "Replacing the dirstate"), which the discard would then destroy.
	// Not recursing: `revert` does not either, and a nested subrepo's own content is discarded in its window
	Hg::run(workDir, { QStringLiteral("status"), QStringLiteral("-C"), QStringLiteral("-T"), QStringLiteral("json") }, context,
		[workDir, context, onDone = std::move(onDone)](const ProcessResult& status) {
			Hg::run(workDir, workingDirectoryArgs(), context,
				[status, onDone](const ProcessResult& workingDir) {
					if (!workingDir.ok)
						return onDone({ .refusal = QObject::tr("Its working directory could not be read: %1").arg(workingDir.errorText()) });
					if (Hg::parseWorkingDirectory(workingDir.out).parents.size() > 1)
						return onDone({ .refusal = QObject::tr("A merge is in progress there. Commit or abort it first.") });
					if (!status.ok)
						return onDone({ .refusal = QObject::tr("Its status could not be read: %1").arg(status.errorText()) });

					const std::vector<CommitFileChange> changes = Hg::parseStatus(status.out);
					const bool nestedSubmoduleChanged = std::ranges::any_of(changes,
						[](const CommitFileChange& change) { return change.path == QLatin1String(".hgsubstate"); });
					onDone(discardPlanFor(changes, nestedSubmoduleChanged));
				});
		});
}

void HgRepository::discardSubmoduleContent(const QString& repoRelativePath, const SubmoduleDiscardPlan& plan, Vcs::Answer<void> onDone)
{
	const QString workDir = QDir{ path() }.filePath(repoRelativePath);
	if (isGitSubrepo(repoRelativePath))
	{
		Git::discardAllUncommitted(workDir, plan, this, std::move(onDone));
		return;
	}

	// Reverting a path the parent changeset does not have only takes it out of tracking, so both lists go in
	// one command. -C for the same reason as in discardChanges().
	runWithPathspec(workDir, { QStringLiteral("revert"), QStringLiteral("-C"), QStringLiteral("--rev"), QStringLiteral(".") },
		plan.restored + plan.keptOnDisk, std::move(onDone));
}

void HgRepository::reattachHead(const ReattachCandidate& /*candidate*/, Vcs::Answer<void> onDone)
{
	Vcs::answerLater(this, std::move(onDone), std::unexpected(QObject::tr("Mercurial has no detached state to leave.")));
}

void HgRepository::checkOut(const CheckoutTarget& target, Vcs::Answer<void> onDone)
{
	// branchTips() lists no remote-tracking branch and no upstream
	assert_r(target.kind != CheckoutTarget::Kind::TrackingBranch && target.kind != CheckoutTarget::Kind::FastForward);
	// A bookmark named as the revision is activated; a node leaves none active
	const QString revision = target.kind == CheckoutTarget::Kind::Branch ? target.branch : target.sha;
	Hg::run(path(), { QStringLiteral("--config"), QStringLiteral("commands.update.check=noconflict"), QStringLiteral("update"),
		QStringLiteral("-r"), revision }, this, Vcs::reporting(std::move(onDone)));
}

Vcs::Query HgRepository::diffFile(const FileEntry& entry, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	// No need to name a rename's source: hg records copies rather than inferring them, so --git prints the
	// old path on its own
	QStringList args = diffArgs();
	if (entry.type == ChangeType::Deleted)
	{
		// A file missing from disk stays in the dirstate until its removal is recorded, so `hg diff` would report
		// no change. Parent against null is the removal this row commits, and the same diff for an `hg remove`d file.
		args << QStringLiteral("-r") << QStringLiteral(".") << QStringLiteral("-r") << QStringLiteral("null");
	}
	args << QStringLiteral("--") << entry.path;
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query HgRepository::workingTreeDiff(qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	return runQuery(path(), diffArgs(), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query HgRepository::commitDiff(const QString& sha, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	QStringList args = diffArgs();
	args << QStringLiteral("-c") << sha;
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query HgRepository::commitLog(const LogQuery& query, const QObject* context, Vcs::Answer<std::vector<CommitRecord>> onDone)
{
	if (query.contentSearch.isEmpty() && !query.followRenames)
	{
		QStringList args = commitLogArgs(query.maxCommits);
		appendRevisionScope(args, query);
		appendPathLimit(args, query);
		return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), Hg::parseCommitLog));
	}

	Vcs::Query walk;
	if (query.contentSearch.isEmpty())
	{
		withFollowStart(walk, path(), query, context, [this, walk, query, context, onDone = std::move(onDone)](const FollowStart& start) mutable {
			QStringList args = commitLogArgs(query.maxCommits);
			args << QStringLiteral("-r") << followedFileHistory(query, start);
			walk.attach(Hg::run(path(), std::move(args), context, Vcs::answering(std::move(onDone), Hg::parseCommitLog)));
		});
		return walk;
	}

	// grep only names changesets; a second query lists them
	const int maxCommits = query.maxCommits;
	withFollowStart(walk, path(), query, context, [this, walk, query, context, maxCommits, onDone = std::move(onDone)](const FollowStart& start) mutable {
		walk.attach(Hg::run(path(), grepArgs(query, start), context,
			tolerantOfEmptyResult([this, walk, context, maxCommits, onDone = std::move(onDone)](const ProcessResult& result) mutable {
				if (!result.ok)
				{
					onDone(std::unexpected(result.errorText()));
					return;
				}
				const std::vector<Hg::GrepMatch> matches = Hg::parseGrepDiff(result.out);
				if (matches.empty())
				{
					onDone(std::vector<CommitRecord>{});
					return;
				}
				walk.attach(Hg::run(path(), { QStringLiteral("log"), QStringLiteral("-r"), revsetOf(matches, maxCommits),
					QStringLiteral("-T"), QStringLiteral("json") }, context, Vcs::answering(std::move(onDone), Hg::parseCommitLog)));
			})));
	});
	return walk;
}

Vcs::Query HgRepository::commitsAddingOrRemovingText(const LogQuery& query, const QObject* context, Vcs::Answer<QSet<QString>> onDone)
{
	// The same grep as the listing's: a changeset whose added and removed matching lines differ in number
	// gained or lost the text rather than editing around it
	const auto changedOccurrences = [maxCommits = query.maxCommits](const QByteArray& output) {
		QSet<QString> nodes;
		for (const Hg::GrepMatch& match : Hg::parseGrepDiff(output))
		{
			if (nodes.size() >= maxCommits)
				break;
			if (match.matchedLines.added != match.matchedLines.removed)
				nodes.insert(match.node);
		}
		return nodes;
	};
	Vcs::Query search;
	withFollowStart(search, path(), query, context,
		[this, search, query, context, changedOccurrences, onDone = std::move(onDone)](const FollowStart& start) mutable {
			search.attach(Hg::run(path(), grepArgs(query, start), context,
				tolerantOfEmptyResult(Vcs::answering(std::move(onDone), changedOccurrences))));
		});
	return search;
}

Vcs::Query HgRepository::historyFingerprint(const QObject* context, Vcs::Answer<QString> onDone)
{
	// Every head and the checkout, plus whatever a bookmark or tag names, with those names: a new changeset,
	// a strip or an amend moves a head. A branch name is fixed per changeset.
	return runQuery(path(), { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("heads(all()) or . or bookmark() or tag()"),
		QStringLiteral("-T"), QStringLiteral("{node} {bookmarks} {tags}\n") }, context,
		Vcs::answering(std::move(onDone), Vcs::outputAsTrimmedText));
}

Vcs::Query HgRepository::currentCommit(const QObject* context, Vcs::Answer<QString> onDone)
{
	return runQuery(path(), { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."),
		QStringLiteral("-T"), QStringLiteral("{node}") }, context, Vcs::answering(std::move(onDone), Vcs::outputAsTrimmedText));
}

Vcs::Query HgRepository::branchTips(const QObject* context, Vcs::Answer<std::vector<BranchTip>> onDone)
{
	// Bookmarks, then the named branches: two commands, so two processes
	Vcs::Query query;
	query.attach(Hg::run(path(), { QStringLiteral("bookmarks"), QStringLiteral("-T"), QStringLiteral("json") }, context,
		[this, query, context, onDone = std::move(onDone)](const ProcessResult& bookmarks) mutable {
			if (!bookmarks.ok)
			{
				onDone(std::unexpected(bookmarks.errorText()));
				return;
			}
			query.attach(Hg::run(path(), { QStringLiteral("branches"), QStringLiteral("-T"), QStringLiteral("json") }, context,
				[tips = Hg::parseBookmarks(bookmarks.out), onDone = std::move(onDone)](const ProcessResult& branches) mutable {
					if (!branches.ok)
					{
						onDone(std::unexpected(branches.errorText()));
						return;
					}
					std::vector<BranchTip> named = Hg::parseBranches(branches.out);
					tips.insert(tips.end(), std::make_move_iterator(named.begin()), std::make_move_iterator(named.end()));
					onDone(std::move(tips));
				}));
		}));
	return query;
}

Vcs::Query HgRepository::commitFiles(const QString& sha, const QObject* context, Vcs::Answer<std::vector<CommitFileChange>> onDone)
{
	// An .hgsubstate row is replaced by one row per subrepo pointer move, read from its diff
	Vcs::Query query;
	query.attach(Hg::run(path(), { QStringLiteral("status"), QStringLiteral("--change"), sha, QStringLiteral("-C"),
			QStringLiteral("-T"), QStringLiteral("json") }, context,
		[this, query, sha, context, onDone = std::move(onDone)](const ProcessResult& result) mutable {
			if (!result.ok)
			{
				onDone(std::unexpected(result.errorText()));
				return;
			}

			std::vector<CommitFileChange> entries = Hg::parseStatus(result.out);
			const auto substate = std::ranges::find_if(entries,
				[](const CommitFileChange& entry) { return entry.path == QLatin1String(".hgsubstate"); });
			if (substate == entries.end())
			{
				onDone(std::move(entries));
				return;
			}
			const qsizetype insertAt = substate - entries.begin(); // the subrepo rows take .hgsubstate's place
			entries.erase(substate);

			query.attach(Hg::run(path(), substateDiffArgs(sha), context,
				[entries = std::move(entries), insertAt, onDone = std::move(onDone)](const ProcessResult& diffResult) mutable {
					if (!diffResult.ok)
					{
						onDone(std::unexpected(diffResult.errorText()));
						return;
					}

					std::vector<CommitFileChange> rows;
					for (Hg::SubrepoPointerChange& change : Hg::parseSubstateDiff(diffResult.out))
					{
						const ChangeType type = change.oldNode.isEmpty() ? ChangeType::Added
							: change.newNode.isEmpty() ? ChangeType::Deleted : ChangeType::Modified;
						QString node = change.newNode.isEmpty() ? std::move(change.oldNode) : std::move(change.newNode);
						rows.push_back({ .type = type, .path = std::move(change.path), .isSubmodule = true,
							.submoduleSha = std::move(node) });
					}
					entries.insert(entries.begin() + insertAt, rows.begin(), rows.end());
					onDone(std::move(entries));
			}));
		}));
	return query;
}

Vcs::Query HgRepository::commitFileCounts(const QString& sha, const QObject* context, Vcs::Answer<std::map<QString, LineCounts>> onDone)
{
	// hg has no --numstat, and `diff --stat` scales its bars to the widest file, so the counts come from the
	// diff lines themselves
	QStringList args = contextFreeDiffArgs();
	args << QStringLiteral("-c") << sha;
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), Hg::parseDiffCounts));
}

Vcs::Query HgRepository::commitFileDiff(const QString& sha, const CommitFileChange& file, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	// A subrepo row's diff is its pointer move, read from .hgsubstate's diff
	if (file.isSubmodule)
	{
		const auto pointerMove = [path = file.path](const QByteArray& diff) {
			for (const Hg::SubrepoPointerChange& change : Hg::parseSubstateDiff(diff))
			{
				if (change.path == path)
					return pointerMoveText(change);
			}
			return QByteArray{};
		};
		return runQuery(path(), substateDiffArgs(sha), context, Vcs::answering(std::move(onDone), pointerMove), maxBytes);
	}

	QStringList args = diffArgs();
	args << QStringLiteral("-c") << sha << QStringLiteral("--") << file.path;
	return runQuery(path(), std::move(args), context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query HgRepository::commitFileSize(const QString& sha, const QString& repoRelativePath, const QObject* context, Vcs::Answer<qint64> onDone)
{
	// A scalar template: the size is absent from `-T json` unless -v is passed, which changes the whole field set
	return runQuery(path(), { QStringLiteral("files"), QStringLiteral("-r"), sha, QStringLiteral("-T"),
		QStringLiteral("{size}"), QStringLiteral("--"), repoRelativePath },
		context, Vcs::answering(std::move(onDone), Hg::parseFileSize));
}

Vcs::Query HgRepository::fileAtRevision(const QString& sha, const QString& repoRelativePath, qint64 maxBytes, const QObject* context, Vcs::Answer<QByteArray> onDone)
{
	// --decode applies the [decode] filters: the bytes arrive as a working tree would hold them
	return runQuery(path(), { QStringLiteral("cat"), QStringLiteral("--decode"), QStringLiteral("-r"), sha,
		QStringLiteral("--"), repoRelativePath }, context, Vcs::answering(std::move(onDone), std::identity{}), maxBytes);
}

Vcs::Query HgRepository::unpushedCommits(const QObject* context, Vcs::Answer<QSet<QString>> onDone)
{
	// The configured paths are read here rather than taken from state(): a history window owns a Repository
	// it never refreshes, so its state is the default one.
	Vcs::Query query;
	query.attach(Hg::run(path(), configuredPathsArgs(), context,
		[query, workDir = path(), context, onDone = std::move(onDone)](const ProcessResult& result) mutable {
			// With nothing configured to push to, every changeset is draft and the whole history would
			// ring. The header count is suppressed on the same condition (stateFromRun).
			if (pushPathName(Hg::parsePathNames(result.out)).isEmpty())
			{
				onDone(std::unexpected(QStringLiteral("No push path is configured.")));
				return;
			}

			// Every draft changeset, wherever it sits; the header's count covers only what one push would send
			const auto nodes = [](const QByteArray& output) {
				QSet<QString> shas;
				for (const CommitRecord& commit : Hg::parseCommitLog(output))
					shas.insert(commit.sha);
				return shas;
			};
			query.attach(Hg::run(workDir, { QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("draft()"),
				QStringLiteral("-T"), QStringLiteral("json") }, context, Vcs::answering(std::move(onDone), nodes)));
		}));
	return query;
}

Vcs::Query HgRepository::submodulePointerLog(const QString& repoRelativePath, const QObject* context, Vcs::Answer<QString> onDone)
{
	const auto recorded = _subrepoNodes.find(repoRelativePath);
	if (recorded == _subrepoNodes.end())
	{
		return Vcs::Query{ Vcs::answerLater(context, std::move(onDone),
			std::unexpected(QStringLiteral("'%1' is not recorded in .hgsubstate.").arg(repoRelativePath))) };
	}

	const QString workDir = QDir{ path() }.filePath(repoRelativePath);
	if (isGitSubrepo(repoRelativePath))
	{
		return Vcs::Query{ Git::run(workDir, { QStringLiteral("log"), QStringLiteral("--oneline"), QStringLiteral("--no-decorate"),
			recorded->second + QStringLiteral("..HEAD") }, context, Vcs::answering(std::move(onDone), Vcs::outputAsText), {}, /*readOnlyQuery=*/true) };
	}

	// only(., X): what the working directory's parent has and X does not
	return Vcs::Query{ Hg::run(workDir, { QStringLiteral("log"), QStringLiteral("-r"),
		QStringLiteral("only(., %1)").arg(recorded->second), QStringLiteral("-T"), QStringLiteral("{node|short} {desc|firstline}\n") },
		context, Vcs::answering(std::move(onDone), Hg::textFromOutput)) };
}

// .hgsub names no branch, so a git subrepo compares against origin/HEAD
Vcs::Query HgRepository::submoduleUpdateBranches(const QObject* context, Vcs::Answer<std::map<QString, QString>> onDone)
{
	return Vcs::Query{ Vcs::answerLater(context, std::move(onDone), std::map<QString, QString>{}) };
}

// Read from disk, not from .hgsub: the history window calls this on a repository it never refreshes
RepositoryLocation HgRepository::nestedRepositoryLocation(const QString& repoRelativePath) const
{
	const QDir root{ QDir{ path() }.filePath(repoRelativePath) };
	return { QFileInfo::exists(root.filePath(QStringLiteral(".git"))) ? VcsKind::Git : VcsKind::Mercurial, root.path() };
}

QString HgRepository::ignoreFileName() const
{
	return QStringLiteral(".hgignore");
}

// No directory pattern gets a trailing slash: hg matches any leading part of a path, so the directory itself is the pattern
std::vector<IgnorePattern> HgRepository::ignorePatternsFor(const QString& repoRelativePath, bool isDirectory) const
{
	const qsizetype slash = repoRelativePath.lastIndexOf(QLatin1Char('/'));
	const QString fileName = repoRelativePath.mid(slash + 1);
	const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));

	std::vector<IgnorePattern> patterns;
	patterns.push_back({ escapedForHgIgnore(repoRelativePath), isDirectory ? IgnoreScope::Directory : IgnoreScope::ExactPath });
	if (!isDirectory && dot > 0 && dot < fileName.size() - 1)
		patterns.push_back({ QStringLiteral("*.") + escapedForHgIgnore(fileName.mid(dot + 1)), IgnoreScope::Extension });
	patterns.push_back({ escapedForHgIgnore(fileName), IgnoreScope::Name });
	// Every ancestor directory, deepest first
	for (qsizetype s = slash; s > 0; s = repoRelativePath.lastIndexOf(QLatin1Char('/'), s - 1))
		patterns.push_back({ escapedForHgIgnore(repoRelativePath.left(s)), IgnoreScope::Directory });
	return patterns;
}

QByteArray HgRepository::ignoreFileWithPatternAdded(QByteArray content, const IgnorePattern& pattern) const
{
	// In a glob section a path matches in any directory; only rootglob anchors it to the repository root
	const bool rooted = pattern.scope == IgnoreScope::ExactPath || pattern.scope == IgnoreScope::Directory;
	const QByteArray section = rooted ? QByteArrayLiteral("rootglob") : QByteArrayLiteral("glob");
	const QByteArray eol = content.contains("\r\n") ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");

	// The end of the last section of the right kind. Lines before the first `syntax:` are regular
	// expressions, so there is nothing to extend until one is declared.
	qsizetype insertAt = -1;
	bool inSection = false;
	for (qsizetype lineStart = 0; lineStart < content.size(); )
	{
		const qsizetype newline = content.indexOf('\n', lineStart);
		const qsizetype lineEnd = newline < 0 ? content.size() : newline + 1;
		const QByteArray line = content.mid(lineStart, lineEnd - lineStart).trimmed();

		if (line.startsWith("syntax:"))
			inSection = line.mid(7).trimmed().toLower() == section;
		if (inSection)
			insertAt = lineEnd;

		lineStart = lineEnd;
	}

	if (insertAt >= 0)
	{
		QByteArray addition;
		if (insertAt > 0 && content.at(insertAt - 1) != '\n')
			addition += eol; // the section's last line is unterminated
		addition += Hg::localBytes(pattern.text) + eol;
		content.insert(insertAt, addition);
		return content;
	}

	if (!content.isEmpty() && !content.endsWith('\n'))
		content += eol;
	return content + "syntax: " + section + eol + Hg::localBytes(pattern.text) + eol;
}

Vcs::Query HgRepository::watchedRoots(const QObject* context, Vcs::Answer<std::vector<WatchedRoot>> onDone)
{
	const QDir stateDir{ QDir{ path() }.filePath(QStringLiteral(".hg")) };
	std::vector<WatchedRoot> roots{ { path(), ChangeScope::WorkingTree }, { stateDir.path(), ChangeScope::StateDirectory } };
	// Holds the path of the source's .hg directory, relative to this one's under share.relative
	const QByteArray sharedPath = fileContents(stateDir.filePath(QStringLiteral("sharedpath"))).trimmed();
	_sharedStateDir = sharedPath.isEmpty() ? QString{} : QDir::cleanPath(stateDir.absoluteFilePath(Hg::textFromOutput(sharedPath)));
	if (!_sharedStateDir.isEmpty())
		roots.push_back({ _sharedStateDir, ChangeScope::StateDirectory });

	// Answered from the event loop, never before this returns, as a query is
	QMetaObject::invokeMethod(this, [contextGuard = QPointer<const QObject>{ context }, hasContext = context != nullptr, onDone = std::move(onDone),
		roots = std::move(roots)]() mutable {
		if (!hasContext || contextGuard)
			onDone(std::move(roots));
	}, Qt::QueuedConnection);
	return {};
}

std::optional<ChangeScope> HgRepository::changeScope(const WatchedRoot& root, QStringView path) const
{
	const auto stateScope = [](QStringView statePath) {
		return ChangeFilter::isHgNoise(statePath) ? std::nullopt : std::optional{ ChangeScope::StateDirectory };
	};

	if (root.scope == ChangeScope::StateDirectory)
		return stateScope(path);
	if (path == u".hg")
		return stateScope({});
	if (path.startsWith(u".hg/"))
		return stateScope(path.sliced(4));
	// A share's source can be a repository in the share's own tree
	if (!_sharedStateDir.isEmpty())
	{
		const std::optional<QString> shared = relativePathWithin(root.path, _sharedStateDir);
		if (shared && path.startsWith(*shared + QLatin1Char('/')))
			return stateScope(path.sliced(shared->size() + 1));
	}
	if (ChangeFilter::isNestedStateNoise(root.path, path, std::ref(_gitDirectoryProbe)))
		return std::nullopt;
	return ChangeScope::WorkingTree;
}

bool HgRepository::mayChangeWatchedRoots(const WatchedRoot& root, QStringView path) const
{
	if (root.scope == ChangeScope::StateDirectory)
		return path == u"sharedpath";
	return path == u".hg" || path == u".hg/sharedpath";
}

void HgRepository::launchExternalDiffTool(const QString& repoRelativePath) const
{
	// extdiff ships with hg but is off by default; which tool it starts is the user's `[extdiff]` configuration
	QProcess::startDetached(Hg::executablePath(),
		Hg::invariantArgs() + QStringList{ QStringLiteral("--config"), QStringLiteral("extensions.extdiff="),
			QStringLiteral("extdiff"), QStringLiteral("--"), repoRelativePath },
		path());
}
