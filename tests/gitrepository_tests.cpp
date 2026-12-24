#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "commitsession.h"
#include "consolelog.h"
#include "diffdisplay.h"
#include "gitrepository.h"
#include "pushflow.h"
#include "refreshscheduler.h"
#include "repositorytestutils.h"
#include "repositorywatcher.h"
#include "settings.h"
#include "userprompts.h"
#include "writeflow.h"

DISABLE_COMPILER_WARNINGS
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSettings>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <semaphore>
#include <string>
#include <utility>
#include <vector>

namespace {

// A git repository in a temporary directory, built by running git itself.
// Neither the fixture commands nor the backend under test read the machine's global or system git config.
class ScratchRepository
{
public:
	ScratchRepository()
	{
		REQUIRE(_directory.isValid());
		useEmptyGitConfig(_directory.filePath(QStringLiteral("empty.gitconfig")));

		QDir{}.mkpath(root());
		git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main") });
		// Not the machine's default: whether that one's directory exists would decide the watched roots.
		// Global, so that the submodules made here read it too.
		git({ QStringLiteral("config"), QStringLiteral("--global"), QStringLiteral("core.excludesFile"), globalExcludesFile() });
	}

	[[nodiscard]] QString root() const { return _directory.filePath(QStringLiteral("repository")); }
	// In a directory that does not exist until a test creates it
	[[nodiscard]] QString globalExcludesFile() const { return _directory.filePath(QStringLiteral("global/ignore")); }

	void write(const QString& relativePath, const QByteArray& content) const { writeFile(root(), relativePath, content); }

	// Runs in `relativeDirectory` under the root, and must succeed
	void git(const QStringList& arguments, const QString& relativeDirectory = {}) const
	{
		const auto [exitCode, output] = runGit(arguments, relativeDirectory);
		INFO(output.toStdString());
		REQUIRE(exitCode == 0);
	}

	// Those of `paths` the ignore files exclude; a path need not exist
	[[nodiscard]] QStringList ignoredPaths(const QStringList& paths) const
	{
		const auto [exitCode, output] = runGit(QStringList{ QStringLiteral("check-ignore"), QStringLiteral("--no-index"), QStringLiteral("--") } + paths, {});
		INFO(output.toStdString());
		REQUIRE((exitCode == 0 || exitCode == 1)); // 1: none of them is excluded
		return output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
	}

	// For the commands expected to fail, such as a merge that stops on conflicts
	void gitMayFail(const QStringList& arguments) const { (void)runGit(arguments, {}); }

	// A nested repository with one commit, at `relativePath`, not known to the outer one
	void createNestedRepository(const QString& relativePath) const
	{
		write(relativePath + QStringLiteral("/inside.txt"), "inside\n");
		git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main") }, relativePath);
		git({ QStringLiteral("add"), QStringLiteral("inside.txt") }, relativePath);
		git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("nested") }, relativePath);
	}

	// A nested repository at `relativePath`, on a main one commit ahead of the main it tracks in a bare repository of its own.
	// Not known to the outer one. Returns the bare repository's URL.
	QString createNestedRepositoryAheadOfItsRemote(const QString& relativePath) const
	{
		createNestedRepository(relativePath);
		const QString remote = _directory.filePath(QStringLiteral("remotes/%1.git").arg(QString{ relativePath }.replace(QLatin1Char('/'), QLatin1Char('-'))));
		git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("--bare"), remote });
		git({ QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), remote }, relativePath);
		git({ QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("--set-upstream"), QStringLiteral("origin"), QStringLiteral("main") }, relativePath);
		write(relativePath + QStringLiteral("/inside.txt"), "unpublished\n");
		git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-am"), QStringLiteral("unpublished") }, relativePath);
		return remote;
	}

	// Commits the repositories at `relativePaths` as submodules, at the commits they are on
	void commitSubmodules(const QStringList& relativePaths) const
	{
		QByteArray gitmodules;
		for (const QString& relativePath : relativePaths)
			gitmodules += QStringLiteral("[submodule \"%1\"]\n\tpath = %1\n\turl = ./%1\n").arg(relativePath).toUtf8();
		write(QStringLiteral(".gitmodules"), gitmodules);
		commitAll(QStringLiteral("records the submodules"));
	}

	// A committed submodule at `relativePath` whose git directory is under this repository's .git/modules
	void addAbsorbedSubmodule(const QString& relativePath) const
	{
		createNestedRepository(relativePath);
		write(QStringLiteral(".gitmodules"),
			QStringLiteral("[submodule \"%1\"]\n\tpath = %1\n\turl = ./%1\n").arg(relativePath).toUtf8());
		commitAll(QStringLiteral("with a submodule"));
		git({ QStringLiteral("submodule"), QStringLiteral("absorbgitdirs") });
	}

	void commitAll(const QString& message) const
	{
		git({ QStringLiteral("add"), QStringLiteral("-A") });
		git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), message });
	}

	// The backend's rows and state after one refresh, sorted by path
	[[nodiscard]] std::pair<std::vector<FileEntry>, RepoState> refreshed() const
	{
		GitRepository repository{ root() };
		return refreshedRowsAndState(repository);
	}

	// Requires the query to succeed
	[[nodiscard]] QString historyFingerprint() const
	{
		GitRepository repository{ root() };
		return requireSuccess(awaitAnswer<QString>([&](Vcs::Answer<QString> onDone) { repository.historyFingerprint(&repository, std::move(onDone)); }));
	}

	// One commit made the way the window makes it, over a refreshed repository: the commit's diff baseline
	// comes from the state
	void commitThroughBackend(const QString& message, const QStringList& pathspec) const
	{
		// The backend runs git without the -c arguments the fixture's own commands carry
		git({ QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("GoodGit tests") });
		git({ QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tests@goodgit.invalid") });

		GitRepository repository{ root() };
		refreshToCompletion(repository);
		requireSuccess(awaitAnswer<void>([&](Vcs::Answer<void> onDone) { repository.commit(message, pathspec, {}, std::move(onDone)); }));
	}

	// Takes a candidate the way the window's strip button does
	void reattachThroughBackend(const ReattachCandidate& candidate) const
	{
		GitRepository repository{ root() };
		requireSuccess(awaitAnswer<void>([&](Vcs::Answer<void> onDone) { repository.reattachHead(candidate, std::move(onDone)); }));
	}

	// main tracks origin/main, whose ref the caller writes. Nothing is ever fetched: the upstream config and the
	// remote-tracking refs are all the branch listings read.
	void setUpstreamOfMainToOriginMain() const
	{
		git({ QStringLiteral("config"), QStringLiteral("remote.origin.url"), QStringLiteral("https://example.invalid/r.git") });
		git({ QStringLiteral("config"), QStringLiteral("remote.origin.fetch"), QStringLiteral("+refs/heads/*:refs/remotes/origin/*") });
		git({ QStringLiteral("config"), QStringLiteral("branch.main.remote"), QStringLiteral("origin") });
		git({ QStringLiteral("config"), QStringLiteral("branch.main.merge"), QStringLiteral("refs/heads/main") });
	}

	[[nodiscard]] QString sha(const QString& revision) const
	{
		return gitOutput({ QStringLiteral("rev-parse"), revision }).trimmed();
	}

	// The commit the nested repository at `relativePath` is on
	[[nodiscard]] QString nestedHeadSha(const QString& relativePath) const
	{
		return gitOutput({ QStringLiteral("-C"), relativePath, QStringLiteral("rev-parse"), QStringLiteral("HEAD") }).trimmed();
	}

	// What `branch` points at in the repository at `url`; empty where it has no such branch
	[[nodiscard]] QString remoteBranchSha(const QString& url, const QString& branch) const
	{
		return gitOutput({ QStringLiteral("ls-remote"), url, QStringLiteral("refs/heads/") + branch }).section(QLatin1Char('\t'), 0, 0);
	}

	// A local main tracking `upstream`'s main as origin/main
	void trackMainOf(const ScratchRepository& upstream) const
	{
		git({ QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), upstream.root() });
		git({ QStringLiteral("fetch"), QStringLiteral("-q"), QStringLiteral("origin") });
		git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--track"), QStringLiteral("-B"), QStringLiteral("main"),
			QStringLiteral("origin/main") });
	}

	// The branch HEAD is on, or "HEAD" when detached
	[[nodiscard]] QString headName() const
	{
		return gitOutput({ QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("HEAD") }).trimmed();
	}

	// What the index holds beyond HEAD, as `<letter>\t<path>` lines in path order
	[[nodiscard]] QString stagedAgainstHead() const
	{
		return gitOutput({ QStringLiteral("diff"), QStringLiteral("--cached"), QStringLiteral("--name-status"), QStringLiteral("HEAD") });
	}

	[[nodiscard]] QString stagedContent(const QString& relativePath) const
	{
		return gitOutput({ QStringLiteral("show"), QStringLiteral(":") + relativePath });
	}

	// Must succeed
	[[nodiscard]] QString gitOutput(const QStringList& arguments) const
	{
		const auto [exitCode, output] = runGit(arguments, {});
		INFO(output.toStdString());
		REQUIRE(exitCode == 0);
		return output;
	}

private:
	[[nodiscard]] std::pair<int, QString> runGit(const QStringList& arguments, const QString& relativeDirectory) const
	{
		const QStringList identity{ QStringLiteral("-c"), QStringLiteral("user.name=GoodGit tests"), QStringLiteral("-c"),
			QStringLiteral("user.email=tests@goodgit.invalid") };
		return runProcess(QStringLiteral("git"), identity + arguments, QDir{ root() }.filePath(relativeDirectory));
	}

	QTemporaryDir _directory;
};

} // namespace

TEST_CASE("Untracked files are listed one by one; an ignored folder not at all; a nested repository as one row", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral(".gitignore"), "ignored/\n");
	scratch.commitAll(QStringLiteral("initial"));

	scratch.write(QStringLiteral("plain/a.txt"), "a\n");
	scratch.write(QStringLiteral("plain/deeper/b.txt"), "b\n");
	scratch.write(QStringLiteral("ignored/x.log"), "x\n");
	scratch.createNestedRepository(QStringLiteral("nested"));

	const auto [files, state] = scratch.refreshed();

	REQUIRE(pathsOf(files) == QStringList{ QStringLiteral("nested"), QStringLiteral("plain/a.txt"), QStringLiteral("plain/deeper/b.txt") });
	for (const FileEntry& file : files)
	{
		INFO(file.path.toStdString());
		CHECK(file.type == ChangeType::Untracked);
		CHECK_FALSE(file.isSubmodule);
		CHECK(file.isUntrackedRepository == (file.path == QStringLiteral("nested")));
	}
}

TEST_CASE("Ignore patterns: a file gets its path / extension / name / parents; a directory gets directory forms and no extension", "[git]")
{
	const ScratchRepository scratch;
	const GitRepository repository{ scratch.root() };

	CHECK(describedPatterns(repository.ignorePatternsFor(QStringLiteral("a/b/c.txt"), /*isDirectory=*/false)) == QStringList{
		QStringLiteral("/a/b/c.txt ExactPath"), QStringLiteral("*.txt Extension"), QStringLiteral("c.txt Name"),
		QStringLiteral("/a/b/ Directory"), QStringLiteral("/a/ Directory") });
	CHECK(describedPatterns(repository.ignorePatternsFor(QStringLiteral("a/sub.d"), /*isDirectory=*/true)) == QStringList{
		QStringLiteral("/a/sub.d/ Directory"), QStringLiteral("sub.d/ Name"), QStringLiteral("/a/ Directory") });

	SECTION("the directory form takes a nested repository's row away")
	{
		scratch.write(QStringLiteral("tracked.txt"), "tracked\n");
		scratch.commitAll(QStringLiteral("initial"));
		scratch.createNestedRepository(QStringLiteral("nested"));
		const std::vector<IgnorePattern> patterns = repository.ignorePatternsFor(QStringLiteral("nested"), /*isDirectory=*/true);
		REQUIRE(!patterns.empty());
		scratch.write(QStringLiteral(".gitignore"), repository.ignoreFileWithPatternAdded({}, patterns.front()));

		CHECK(pathsOf(scratch.refreshed().first) == QStringList{ QStringLiteral(".gitignore") });
	}
}

TEST_CASE("A git ignore pattern excludes exactly its file: trailing spaces / glob characters / '#' and '!' at line start", "[git]")
{
	const ScratchRepository scratch;
	const GitRepository repository{ scratch.root() };
	const std::vector<IgnoreCase> cases{
		{ QStringLiteral("trailing "), IgnoreScope::ExactPath, QStringLiteral("trailing "), QStringLiteral("trailing") },
		{ QStringLiteral("two  "), IgnoreScope::ExactPath, QStringLiteral("two  "), QStringLiteral("two ") },
		{ QStringLiteral("a[1].txt"), IgnoreScope::ExactPath, QStringLiteral("a[1].txt"), QStringLiteral("a1.txt") },
		{ QStringLiteral("star*.txt"), IgnoreScope::ExactPath, QStringLiteral("star*.txt"), QStringLiteral("starX.txt") },
		{ QStringLiteral("#hash"), IgnoreScope::Name, QStringLiteral("x/#hash"), QStringLiteral("x/hash") },
		{ QStringLiteral("!bang"), IgnoreScope::Name, QStringLiteral("x/!bang"), QStringLiteral("x/bang") },
	};
	scratch.write(QStringLiteral(".gitignore"), ignoreFileFor(repository, cases));

	checkIgnoredExactly(cases, [&](const QStringList& paths) { return scratch.ignoredPaths(paths); });
}

TEST_CASE("A staged nested repository is an added submodule row and not an untracked one", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	// The index state `git submodule add` leaves: a gitlink and .gitmodules, both staged
	scratch.createNestedRepository(QStringLiteral("sub"));
	scratch.write(QStringLiteral(".gitmodules"), "[submodule \"sub\"]\n\tpath = sub\n\turl = ./sub\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral(".gitmodules"), QStringLiteral("sub") });

	const auto [files, state] = scratch.refreshed();

	REQUIRE(pathsOf(files) == QStringList{ QStringLiteral(".gitmodules"), QStringLiteral("sub") });
	CHECK(files[0].type == ChangeType::Added);
	CHECK_FALSE(files[0].isSubmodule);

	const FileEntry& submodule = files[1];
	CHECK(submodule.type == ChangeType::Added);
	CHECK(submodule.isSubmodule);
	CHECK(submodule.pointerMoved);
	CHECK_FALSE(submodule.isUntrackedRepository);
	CHECK(submodule.committable());
}

TEST_CASE("A submodule gets a row for modified files inside and none for untracked files alone", "[git]")
{
	const ScratchRepository scratch;
	scratch.createNestedRepository(QStringLiteral("sub"));
	scratch.write(QStringLiteral(".gitmodules"), "[submodule \"sub\"]\n\tpath = sub\n\turl = ./sub\n");
	scratch.commitAll(QStringLiteral("with a submodule"));

	SECTION("untracked files inside")
	{
		scratch.write(QStringLiteral("sub/untracked.txt"), "new\n");
		CHECK(describedRows(scratch.refreshed().first) == "");
	}

	SECTION("a modified tracked file inside")
	{
		scratch.write(QStringLiteral("sub/inside.txt"), "changed\n");
		const auto [files, state] = scratch.refreshed();

		REQUIRE(files.size() == 1);
		const FileEntry& submodule = files[0];
		CHECK(submodule.path == QStringLiteral("sub"));
		CHECK(submodule.isSubmodule);
		CHECK_FALSE(submodule.pointerMoved);
		CHECK(submodule.content == SubmoduleContent::DirtyTracked);
		CHECK_FALSE(submodule.committable());
	}
}

TEST_CASE("Discarding a moved submodule pointer checks the recorded commit out inside it", "[git]")
{
	const ScratchRepository scratch;
	scratch.createNestedRepository(QStringLiteral("sub"));
	scratch.write(QStringLiteral(".gitmodules"), "[submodule \"sub\"]\n\tpath = sub\n\turl = ./sub\n");
	scratch.commitAll(QStringLiteral("with a submodule"));
	// Active, as `git submodule init` leaves it: restore recurses only into an active submodule
	scratch.git({ QStringLiteral("config"), QStringLiteral("submodule.sub.url"), QStringLiteral("./sub") });

	scratch.write(QStringLiteral("sub/inside.txt"), "moved\n");
	scratch.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-am"), QStringLiteral("moved") }, QStringLiteral("sub"));
	const std::vector<FileEntry> moved = scratch.refreshed().first;
	REQUIRE(moved.size() == 1);
	REQUIRE(moved[0].pointerMoved);

	GitRepository repository{ scratch.root() };
	requireSuccess(awaitAnswer<void>([&](Vcs::Answer<void> onDone) { repository.discardChanges({ QStringLiteral("sub") }, std::move(onDone)); }));

	CHECK(describedRows(scratch.refreshed().first) == "");
}

TEST_CASE("A history walk covers every ref / the checkout and its upstream / one branch; a branch named like a file is included", "[git]")
{
	using Scope = Repository::LogQuery::Scope;
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));
	scratch.git({ QStringLiteral("branch"), QStringLiteral("file.txt") }); // at the base
	scratch.write(QStringLiteral("file.txt"), "main\n");
	scratch.commitAll(QStringLiteral("on main"));
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("side"), QStringLiteral("HEAD~1") });
	scratch.write(QStringLiteral("file.txt"), "side\n");
	scratch.commitAll(QStringLiteral("on side"));

	GitRepository repository{ scratch.root() };
	const auto subjects = [&](Repository::LogQuery query) { return loggedSubjects(repository, std::move(query)); };

	CHECK(subjects({}).size() == 3);
	CHECK(subjects({ .scope = Scope::CheckedOut }) == QStringList{ QStringLiteral("on side"), QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("main") }) == QStringList{ QStringLiteral("on main"), QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("file.txt") }) == QStringList{ QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("main"), .paths = { QStringLiteral("file.txt") }, .followRenames = true })
		== QStringList{ QStringLiteral("on main"), QStringLiteral("base") });

	// main behind its upstream, as after a fetch
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("main") });
	scratch.git({ QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--hard"), QStringLiteral("HEAD~1") });
	scratch.setUpstreamOfMainToOriginMain();
	CHECK(subjects({ .scope = Scope::CheckedOut }) == QStringList{ QStringLiteral("on main"), QStringLiteral("base") });
	// Rename tracing walks the checkout alone; a plain path limit keeps the upstream
	CHECK(subjects({ .scope = Scope::CheckedOut, .paths = { QStringLiteral("file.txt") }, .followRenames = true }) == QStringList{ QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::CheckedOut, .paths = { QStringLiteral("file.txt") } }) == QStringList{ QStringLiteral("on main"), QStringLiteral("base") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("-d"), QStringLiteral("refs/remotes/origin/main") }); // the upstream gone
	CHECK(subjects({ .scope = Scope::CheckedOut }) == QStringList{ QStringLiteral("base") });
}

TEST_CASE("A path-limited walk lists the commits touching any of several files and directories; rename tracing follows one file", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("a.txt"), "a\n");
	scratch.commitAll(QStringLiteral("a"));
	scratch.write(QStringLiteral("dir/b.txt"), "b\n");
	scratch.commitAll(QStringLiteral("b"));
	scratch.write(QStringLiteral("c.txt"), "c\n");
	scratch.commitAll(QStringLiteral("c"));
	scratch.git({ QStringLiteral("mv"), QStringLiteral("a.txt"), QStringLiteral("renamed.txt") });
	scratch.commitAll(QStringLiteral("rename"));

	GitRepository repository{ scratch.root() };
	const auto subjects = [&](Repository::LogQuery query) { return loggedSubjects(repository, std::move(query)); };

	CHECK(subjects({ .paths = { QStringLiteral("dir") } }) == QStringList{ QStringLiteral("b") });
	CHECK(subjects({ .paths = { QStringLiteral("c.txt"), QStringLiteral("dir") } }) == QStringList{ QStringLiteral("c"), QStringLiteral("b") });
	CHECK(subjects({ .paths = { QStringLiteral("renamed.txt") } }) == QStringList{ QStringLiteral("rename") });
	CHECK(subjects({ .scope = Repository::LogQuery::Scope::CheckedOut, .paths = { QStringLiteral("renamed.txt") }, .followRenames = true })
		== QStringList{ QStringLiteral("rename"), QStringLiteral("a") });

	// Deleted since: the deletion is listed with the rest
	scratch.write(QStringLiteral("renamed.txt"), "edited\n");
	scratch.commitAll(QStringLiteral("edited"));
	scratch.git({ QStringLiteral("rm"), QStringLiteral("-q"), QStringLiteral("renamed.txt") });
	scratch.commitAll(QStringLiteral("deleted"));
	CHECK(subjects({ .scope = Repository::LogQuery::Scope::CheckedOut, .paths = { QStringLiteral("renamed.txt") }, .followRenames = true })
		== QStringList{ QStringLiteral("deleted"), QStringLiteral("edited"), QStringLiteral("rename"), QStringLiteral("a") });
}

TEST_CASE("A checkout puts HEAD on a branch / on one fast-forwarded to its upstream / on a new branch tracking a remote-tracking one / or detaches it", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "one\n");
	scratch.commitAll(QStringLiteral("one"));
	const QString first = scratch.sha(QStringLiteral("HEAD"));
	scratch.git({ QStringLiteral("branch"), QStringLiteral("side") });
	scratch.write(QStringLiteral("file.txt"), "two\n");
	scratch.commitAll(QStringLiteral("two"));
	const QString second = scratch.sha(QStringLiteral("HEAD"));
	scratch.setUpstreamOfMainToOriginMain(); // the fetch refspec a tracking branch is set up from
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/feature"), first });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), second });

	GitRepository repository{ scratch.root() };
	const auto checkOut = [&](const CheckoutTarget& target) {
		return awaitAnswer<void>([&](Vcs::Answer<void> onDone) { repository.checkOut(target, std::move(onDone)); });
	};

	SECTION("an existing branch")
	{
		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::Branch, .branch = QStringLiteral("side"), .sha = first }));
		CHECK(scratch.headName() == QStringLiteral("side"));
		CHECK(scratch.sha(QStringLiteral("HEAD")) == first);
	}

	SECTION("a new branch tracking a remote-tracking one")
	{
		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::TrackingBranch, .branch = QStringLiteral("feature"),
			.upstream = QStringLiteral("origin/feature"), .sha = first }));
		CHECK(scratch.headName() == QStringLiteral("feature"));
		CHECK(scratch.sha(QStringLiteral("HEAD")) == first);
		CHECK(scratch.sha(QStringLiteral("feature@{upstream}")) == first);
	}

	SECTION("the commit itself")
	{
		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::Commit, .sha = first }));
		CHECK(scratch.headName() == QStringLiteral("HEAD"));
		CHECK(scratch.sha(QStringLiteral("HEAD")) == first);
	}

	SECTION("an uncommitted change the checkout would overwrite fails it, and nothing moves")
	{
		scratch.write(QStringLiteral("file.txt"), "uncommitted\n");
		CHECK_FALSE(checkOut({ .kind = CheckoutTarget::Kind::Branch, .branch = QStringLiteral("side"), .sha = first }).has_value());
		CHECK(scratch.headName() == QStringLiteral("main"));
	}

	SECTION("a branch behind its upstream, fast-forwarded: the current one, or another one HEAD goes on")
	{
		scratch.git({ QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--hard"), first });
		scratch.git({ QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("--set-upstream-to=origin/main"), QStringLiteral("side") });
		const std::vector<BranchTip> tips = requireSuccess(awaitAnswer<std::vector<BranchTip>>(
			[&](Vcs::Answer<std::vector<BranchTip>> onDone) { repository.branchTips(&repository, std::move(onDone)); }));
		const auto mainTip = std::ranges::find(tips, QStringLiteral("main"), &BranchTip::name);
		REQUIRE(mainTip != tips.end());
		CHECK(mainTip->upstream == QStringLiteral("origin/main"));
		CHECK(mainTip->fastForwardable);

		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::FastForward, .branch = QStringLiteral("main"), .sha = second }));
		CHECK(scratch.headName() == QStringLiteral("main"));
		CHECK(scratch.sha(QStringLiteral("HEAD")) == second);
		CHECK(scratch.sha(QStringLiteral("main@{upstream}")) == second); // the upstream kept

		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::FastForward, .branch = QStringLiteral("side"), .sha = second }));
		CHECK(scratch.headName() == QStringLiteral("side"));
		CHECK(scratch.sha(QStringLiteral("HEAD")) == second);
	}

	SECTION("a fast-forward fails, and nothing moves, once the branch has a commit of its own")
	{
		scratch.git({ QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--hard"), first });
		scratch.write(QStringLiteral("other.txt"), "own\n");
		scratch.commitAll(QStringLiteral("own"));
		const QString own = scratch.sha(QStringLiteral("HEAD"));
		CHECK_FALSE(checkOut({ .kind = CheckoutTarget::Kind::FastForward, .branch = QStringLiteral("main"), .sha = second }).has_value());
		CHECK(scratch.sha(QStringLiteral("main")) == own);
	}

	SECTION("a fast-forward fails, and nothing moves, over an uncommitted change it would overwrite")
	{
		scratch.git({ QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--hard"), first });
		scratch.write(QStringLiteral("file.txt"), "uncommitted\n");
		CHECK_FALSE(checkOut({ .kind = CheckoutTarget::Kind::FastForward, .branch = QStringLiteral("main"), .sha = second }).has_value());
		CHECK(scratch.sha(QStringLiteral("main")) == first);
	}
}

TEST_CASE("Both sides of a merge conflict are conflicted rows including a path modified here and deleted there", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("both.txt"), "base\n");
	scratch.write(QStringLiteral("deleted-there.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("other") });
	scratch.write(QStringLiteral("both.txt"), "theirs\n");
	scratch.git({ QStringLiteral("rm"), QStringLiteral("-q"), QStringLiteral("deleted-there.txt") });
	scratch.commitAll(QStringLiteral("theirs"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });
	scratch.write(QStringLiteral("both.txt"), "ours\n");
	scratch.write(QStringLiteral("deleted-there.txt"), "ours\n");
	scratch.commitAll(QStringLiteral("ours"));

	scratch.gitMayFail({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("other") });

	const auto [files, state] = scratch.refreshed();

	CHECK(state.op == RepoOp::Merge);
	REQUIRE(pathsOf(files) == QStringList{ QStringLiteral("both.txt"), QStringLiteral("deleted-there.txt") });
	CHECK(files[0].type == ChangeType::Conflicted);
	CHECK(files[1].type == ChangeType::Conflicted);
}

TEST_CASE("A commit puts back the staging it had to clear: an added file / a partly staged blob / a deletion", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "one\n");
	scratch.write(QStringLiteral("partly.txt"), "first\n");
	scratch.write(QStringLiteral("doomed.txt"), "doomed\n");
	scratch.commitAll(QStringLiteral("initial"));

	// Staged by something else, and none of it in the commit below: a new file, one version of a file the
	// working tree has moved on from (what `add -p` leaves behind), and a deletion
	scratch.write(QStringLiteral("added.txt"), "brand new\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral("added.txt") });
	scratch.write(QStringLiteral("partly.txt"), "second\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral("partly.txt") });
	scratch.write(QStringLiteral("partly.txt"), "third\n");
	scratch.git({ QStringLiteral("rm"), QStringLiteral("-q"), QStringLiteral("doomed.txt") });

	scratch.write(QStringLiteral("committed.txt"), "two\n");
	scratch.commitThroughBackend(QStringLiteral("only committed.txt"), { QStringLiteral("committed.txt") });

	CHECK(scratch.stagedAgainstHead() == QStringLiteral("A\tadded.txt\nD\tdoomed.txt\nM\tpartly.txt\n"));
	CHECK(scratch.stagedContent(QStringLiteral("partly.txt")) == QStringLiteral("second\n"));

	const auto [files, state] = scratch.refreshed();
	REQUIRE(pathsOf(files) == QStringList{ QStringLiteral("added.txt"), QStringLiteral("doomed.txt"), QStringLiteral("partly.txt") });
	CHECK(files[0].type == ChangeType::Added);
	CHECK(files[1].type == ChangeType::Deleted);
	CHECK(files[2].type == ChangeType::Modified);
	CHECK(state.headSubject() == QStringLiteral("only committed.txt"));
}

TEST_CASE("The state carries HEAD's whole message; a root commit's parent count is zero", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "content\n");
	scratch.commitAll(QStringLiteral("subject\n\nbody line one\nbody line two\n"));

	const RepoState state = scratch.refreshed().second;
	CHECK(state.headMessage == QStringLiteral("subject\n\nbody line one\nbody line two"));
	CHECK(state.headSubject() == QStringLiteral("subject"));
	CHECK(state.headParentCount == 0);
}

TEST_CASE("The history fingerprint moves with a new branch / a checkout / a commit and stays put otherwise", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "content\n");
	scratch.commitAll(QStringLiteral("base"));

	const QString base = scratch.historyFingerprint();
	CHECK(scratch.historyFingerprint() == base);

	scratch.git({ QStringLiteral("branch"), QStringLiteral("side") });
	const QString branched = scratch.historyFingerprint();
	CHECK(branched != base);

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("side") }); // the same commit
	const QString checkedOut = scratch.historyFingerprint();
	CHECK(checkedOut != branched);

	scratch.write(QStringLiteral("file.txt"), "changed\n");
	scratch.commitAll(QStringLiteral("second"));
	CHECK(scratch.historyFingerprint() != checkedOut);
}

TEST_CASE("A refresh callback runs after the first run started after the request; the running one coalesces it", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "content\n");
	scratch.commitAll(QStringLiteral("base"));

	GitRepository repository{ scratch.root() };
	QEventLoop loop;
	QTimer::singleShot(60'000, &loop, &QEventLoop::quit);
	int completedRuns = 0;
	QObject::connect(&repository, &Repository::refreshed, &loop, [&] { ++completedRuns; });

	std::vector<int> runsSeenByCallbacks;
	repository.refresh([&] { runsSeenByCallbacks.push_back(completedRuns); });
	repository.refresh([&] {
		runsSeenByCallbacks.push_back(completedRuns);
		loop.quit();
	});
	loop.exec();

	CHECK(runsSeenByCallbacks == std::vector<int>{ 1, 2 });
}

TEST_CASE("A detached HEAD on its upstream's line is offered its branch moved or a new one without the working tree moving", "[git]")
{
	const ScratchRepository scratch;
	for (const char* content : { "1\n", "2\n", "3\n", "4\n" })
	{
		scratch.write(QStringLiteral("file.txt"), content);
		scratch.commitAll(QString::fromLatin1(content).trimmed());
	}
	scratch.setUpstreamOfMainToOriginMain();
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("HEAD") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/feature"), QStringLiteral("HEAD~1") });
	// What a submodule update leaves: HEAD at a commit the upstream has, the local branch behind it
	const QString detachedAt = scratch.sha(QStringLiteral("HEAD~2"));
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach"), detachedAt });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/heads/main"), scratch.sha(QStringLiteral("HEAD~1")) });

	const RepoState detached = scratch.refreshed().second;
	REQUIRE(detached.detached);
	REQUIRE(detached.reattachCandidates.size() == 2);
	const ReattachCandidate& move = detached.reattachCandidates[0];
	CHECK(move.kind == ReattachCandidate::Kind::Move);
	CHECK(move.branch == QStringLiteral("main"));
	CHECK(move.upstream == QStringLiteral("origin/main"));
	CHECK(move.refOnlyCommits == 0);
	CHECK(move.headOnlyCommits == 1);
	const ReattachCandidate& create = detached.reattachCandidates[1];
	CHECK(create.kind == ReattachCandidate::Kind::Create);
	CHECK(create.branch == QStringLiteral("feature"));
	CHECK(create.upstream == QStringLiteral("origin/feature"));
	CHECK(create.refOnlyCommits == 1);
	CHECK(create.headOnlyCommits == 0);

	// The whole case runs once per index, each over a repository of its own
	const ReattachCandidate taken = detached.reattachCandidates[GENERATE(size_t{ 0 }, size_t{ 1 })];
	scratch.reattachThroughBackend(taken);

	const auto [files, attached] = scratch.refreshed();
	CHECK(files.empty());
	CHECK_FALSE(attached.detached);
	CHECK(attached.branch == taken.branch);
	CHECK(attached.headSha == detachedAt);
	CHECK(attached.upstream == taken.upstream);
	CHECK(attached.behind == (taken.kind == ReattachCandidate::Kind::Move ? 2 : 1));
	CHECK(attached.reattachCandidates.empty());
}

TEST_CASE("A branch with unpushed commits is not offered; the state says why", "[git]")
{
	const ScratchRepository scratch;
	for (const char* content : { "1\n", "2\n", "3\n" })
	{
		scratch.write(QStringLiteral("file.txt"), content);
		scratch.commitAll(QString::fromLatin1(content).trimmed());
	}
	scratch.setUpstreamOfMainToOriginMain();
	// main is one commit past origin/main, which contains the detached HEAD
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("HEAD~1") });
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach"), QStringLiteral("HEAD~2") });

	const RepoState state = scratch.refreshed().second;
	CHECK(state.reattachCandidates.empty());
	REQUIRE(state.reattachObstacles.size() == 1);
	CHECK(state.reattachObstacles[0].reason == ReattachObstacle::Reason::Unpushed);
	CHECK(state.reattachObstacles[0].branch == QStringLiteral("main"));
	CHECK(state.reattachObstacles[0].upstream == QStringLiteral("origin/main"));
	CHECK(state.reattachObstacles[0].unpushedCommits == 1);
}

TEST_CASE("A detached HEAD with commits past its upstream is offered its branch fast-forwarded or a new one; no older remote branch", "[git]")
{
	const ScratchRepository scratch;
	for (const char* content : { "1\n", "2\n", "3\n", "4\n" })
	{
		scratch.write(QStringLiteral("file.txt"), content);
		scratch.commitAll(QString::fromLatin1(content).trimmed());
	}
	scratch.setUpstreamOfMainToOriginMain();
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("HEAD~1") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/feature"), QStringLiteral("HEAD~1") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/merged"), QStringLiteral("HEAD~3") }); // merged before the fork point
	// What a commit on a submodule update's detached HEAD leaves: one commit past the upstream, the local branch further behind
	const QString detachedAt = scratch.sha(QStringLiteral("HEAD"));
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/heads/main"), scratch.sha(QStringLiteral("HEAD~2")) });

	const RepoState detached = scratch.refreshed().second;
	REQUIRE(detached.detached);
	REQUIRE(detached.reattachCandidates.size() == 2);
	const ReattachCandidate& move = detached.reattachCandidates[0];
	CHECK(move.kind == ReattachCandidate::Kind::Move);
	CHECK(move.branch == QStringLiteral("main"));
	CHECK(move.upstream == QStringLiteral("origin/main"));
	CHECK(move.upstreamLacksHead);
	CHECK(move.refOnlyCommits == 0);
	CHECK(move.headOnlyCommits == 2);
	const ReattachCandidate& create = detached.reattachCandidates[1];
	CHECK(create.kind == ReattachCandidate::Kind::Create);
	CHECK(create.branch == QStringLiteral("feature"));
	CHECK(create.upstream == QStringLiteral("origin/feature"));
	CHECK(create.upstreamLacksHead);
	CHECK(create.refOnlyCommits == 0);
	CHECK(create.headOnlyCommits == 1);

	// The whole case runs once per index, each over a repository of its own
	const ReattachCandidate taken = detached.reattachCandidates[GENERATE(size_t{ 0 }, size_t{ 1 })];
	scratch.reattachThroughBackend(taken);

	const auto [files, attached] = scratch.refreshed();
	CHECK(files.empty());
	CHECK_FALSE(attached.detached);
	CHECK(attached.branch == taken.branch);
	CHECK(attached.headSha == detachedAt);
	CHECK(attached.upstream == taken.upstream);
	CHECK(attached.ahead == 1);
	CHECK(attached.behind == 0);
}

TEST_CASE("A detached HEAD with commits of its own is still offered its branch once the upstream has moved on", "[git]")
{
	const ScratchRepository scratch;
	for (const char* content : { "1\n", "2\n" })
	{
		scratch.write(QStringLiteral("file.txt"), content);
		scratch.commitAll(QString::fromLatin1(content).trimmed());
	}
	scratch.setUpstreamOfMainToOriginMain();
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/old"), QStringLiteral("HEAD~1") }); // older than the fork point
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });
	scratch.write(QStringLiteral("file.txt"), "upstream\n");
	scratch.commitAll(QStringLiteral("upstream"));
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("HEAD") });
	scratch.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/feature"), QStringLiteral("HEAD") });
	// A commit on the fork point, which main is still at, after both remote-tracking branches moved past it
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach"), QStringLiteral("main") });
	scratch.write(QStringLiteral("file.txt"), "local\n");
	scratch.commitAll(QStringLiteral("local"));
	const QString detachedAt = scratch.sha(QStringLiteral("HEAD"));

	const RepoState detached = scratch.refreshed().second;
	REQUIRE(detached.detached);
	REQUIRE(detached.reattachCandidates.size() == 2);
	const ReattachCandidate& move = detached.reattachCandidates[0];
	CHECK(move.kind == ReattachCandidate::Kind::Move);
	CHECK(move.branch == QStringLiteral("main"));
	CHECK(move.upstreamLacksHead);
	CHECK(move.refOnlyCommits == 0);
	CHECK(move.headOnlyCommits == 1);
	const ReattachCandidate& create = detached.reattachCandidates[1];
	CHECK(create.kind == ReattachCandidate::Kind::Create);
	CHECK(create.branch == QStringLiteral("feature"));
	CHECK(create.upstreamLacksHead);
	CHECK(create.refOnlyCommits == 1);
	CHECK(create.headOnlyCommits == 1);

	// The whole case runs once per index, each over a repository of its own
	const ReattachCandidate taken = detached.reattachCandidates[GENERATE(size_t{ 0 }, size_t{ 1 })];
	scratch.reattachThroughBackend(taken);

	const auto [files, attached] = scratch.refreshed();
	CHECK(files.empty());
	CHECK(attached.branch == taken.branch);
	CHECK(attached.headSha == detachedAt);
	CHECK(attached.upstream == taken.upstream);
	CHECK(attached.ahead == 1);
	CHECK(attached.behind == 1);
}

TEST_CASE("A detached HEAD in a repository without remote-tracking branches is offered nothing; the refresh succeeds", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "1\n");
	scratch.commitAll(QStringLiteral("1"));
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });
	scratch.write(QStringLiteral("file.txt"), "2\n");
	scratch.commitAll(QStringLiteral("2")); // main is behind HEAD but has no upstream, so it is unrelated

	const RepoState state = scratch.refreshed().second;
	CHECK(state.known());
	CHECK(state.detached);
	CHECK(state.reattachCandidates.empty());
	CHECK(state.reattachObstacles.empty());
}

TEST_CASE("An incoming check fetches / counts every incoming commit / lists the newest without a refresh", "[git]")
{
	const ScratchRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchRepository local;
	local.trackMainOf(upstream);

	for (const QString& subject : { QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three") })
	{
		upstream.write(QStringLiteral("file.txt"), subject.toUtf8());
		upstream.commitAll(subject);
	}

	GitRepository repository{ local.root() };
	refreshToCompletion(repository);
	CHECK(repository.state().behind == 0); // nothing fetched yet
	const uint64_t generation = repository.refreshGeneration();

	const std::vector<CommitRecord> listed = requireSuccess(awaitAnswer<std::vector<CommitRecord>>(
		[&](Vcs::Answer<std::vector<CommitRecord>> onDone) { repository.checkIncoming(/*interactive=*/false, {}, 2, &repository, std::move(onDone)); }));
	REQUIRE(listed.size() == 2);
	CHECK(listed[0].subject() == QStringLiteral("three"));
	CHECK(listed[1].subject() == QStringLiteral("two"));
	CHECK(repository.state().behind == 3);
	CHECK(repository.refreshGeneration() == generation);

	refreshToCompletion(repository);
	CHECK(repository.state().behind == 3); // read from the ref the fetch moved
}

TEST_CASE("A detached HEAD's incoming check compares against origin/HEAD or the branch it is given", "[git]")
{
	const ScratchRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));
	upstream.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("dev") });
	upstream.write(QStringLiteral("file.txt"), "dev\n");
	upstream.commitAll(QStringLiteral("on dev"));
	upstream.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });

	const ScratchRepository local;
	local.git({ QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), upstream.root() });
	local.git({ QStringLiteral("fetch"), QStringLiteral("-q"), QStringLiteral("origin") });
	local.git({ QStringLiteral("remote"), QStringLiteral("set-head"), QStringLiteral("origin"), QStringLiteral("main") });
	local.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach"), QStringLiteral("origin/main") });

	for (const QString& subject : { QStringLiteral("one"), QStringLiteral("two") })
	{
		upstream.write(QStringLiteral("file.txt"), subject.toUtf8());
		upstream.commitAll(subject);
	}

	GitRepository repository{ local.root() };
	const auto checkIncoming = [&](const QString& detachedHeadBranch) {
		return requireSuccess(awaitAnswer<std::vector<CommitRecord>>([&](Vcs::Answer<std::vector<CommitRecord>> onDone) {
			repository.checkIncoming(/*interactive=*/false, detachedHeadBranch, 10, &repository, std::move(onDone));
		}));
	};

	const std::vector<CommitRecord> fromDefault = checkIncoming({});
	REQUIRE(fromDefault.size() == 2);
	CHECK(fromDefault[0].subject() == QStringLiteral("two"));
	CHECK(repository.state().behind == 2);

	const std::vector<CommitRecord> fromDev = checkIncoming(QStringLiteral("dev"));
	REQUIRE(fromDev.size() == 1);
	CHECK(fromDev[0].subject() == QStringLiteral("on dev"));
	CHECK(repository.state().behind == 1);
}

TEST_CASE("Submodule update branches come from .gitmodules; '.' names the repository's own branch", "[git]")
{
	const ScratchRepository scratch;
	{
		GitRepository repository{ scratch.root() };
		const std::map<QString, QString> none = requireSuccess(awaitAnswer<std::map<QString, QString>>(
			[&](Vcs::Answer<std::map<QString, QString>> onDone) { repository.submoduleUpdateBranches(&repository, std::move(onDone)); }));
		CHECK(none.empty()); // no .gitmodules at all
	}

	scratch.write(QStringLiteral(".gitmodules"),
		"[submodule \"lib\"]\n\tpath = libs/lib\n\turl = ../lib\n\tbranch = release\n"
		"[submodule \"own\"]\n\tpath = own\n\turl = ../own\n\tbranch = .\n"
		"[submodule \"plain\"]\n\tpath = plain\n\turl = ../plain\n");
	scratch.commitAll(QStringLiteral("base"));
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("feature") });

	GitRepository repository{ scratch.root() };
	refreshToCompletion(repository); // the state names the branch "." stands for
	const std::map<QString, QString> branches = requireSuccess(awaitAnswer<std::map<QString, QString>>(
		[&](Vcs::Answer<std::map<QString, QString>> onDone) { repository.submoduleUpdateBranches(&repository, std::move(onDone)); }));
	CHECK(branches == std::map<QString, QString>{ { QStringLiteral("libs/lib"), QStringLiteral("release") }, { QStringLiteral("own"), QStringLiteral("feature") } });
}

TEST_CASE("A one-by-one push steps through the first-parent commits descending from the upstream; each moves it by one", "[git]")
{
	const ScratchRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchRepository local;
	local.trackMainOf(upstream);

	upstream.write(QStringLiteral("upstream.txt"), "upstream\n");
	upstream.commitAll(QStringLiteral("upstream"));
	upstream.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") }); // a checked-out branch refuses pushes

	// Two commits that only the merge of the upstream publishes, then the merge and one on top of it
	for (const QString& subject : { QStringLiteral("before 1"), QStringLiteral("before 2") })
	{
		local.write(QStringLiteral("file.txt"), subject.toUtf8());
		local.commitAll(subject);
	}
	local.git({ QStringLiteral("fetch"), QStringLiteral("-q"), QStringLiteral("origin") });
	local.git({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("--no-edit"), QStringLiteral("origin/main") });
	local.write(QStringLiteral("file.txt"), "after\n");
	local.commitAll(QStringLiteral("after"));

	GitRepository repository{ local.root() };
	refreshToCompletion(repository);
	CHECK(repository.state().ahead == 4);

	const std::vector<PushStep> steps = requireSuccess(awaitAnswer<std::vector<PushStep>>(
		[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::OneByOne, {}, std::move(onDone)); }));
	REQUIRE(steps.size() == 2);
	CHECK(steps[0].commit == local.sha(QStringLiteral("HEAD~1")));
	CHECK(steps[1].commit == local.sha(QStringLiteral("HEAD")));
	for (const PushStep& step : steps)
	{
		CHECK(step.subject.isEmpty());
		CHECK(step.remote == QStringLiteral("origin"));
		CHECK(step.remoteRef == QStringLiteral("refs/heads/main"));
	}

	runPushStepToSuccess(repository, steps[0]);
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == steps[0].commit);
	runPushStepToSuccess(repository, steps[1]);
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == steps[1].commit);

	refreshToCompletion(repository);
	CHECK(repository.state().ahead == 0); // the remote-tracking ref moved with each push
}

TEST_CASE("A one-by-one push is refused for a diverged branch and for one whose plain push goes elsewhere", "[git]")
{
	const ScratchRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchRepository local;
	local.trackMainOf(upstream);
	local.write(QStringLiteral("file.txt"), "local\n");
	local.commitAll(QStringLiteral("local"));

	GitRepository repository{ local.root() };
	const auto planOneByOne = [&] {
		refreshToCompletion(repository);
		return awaitAnswer<std::vector<PushStep>>(
			[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::OneByOne, {}, std::move(onDone)); });
	};

	SECTION("diverged")
	{
		upstream.write(QStringLiteral("upstream.txt"), "upstream\n");
		upstream.commitAll(QStringLiteral("upstream"));
		local.git({ QStringLiteral("fetch"), QStringLiteral("-q"), QStringLiteral("origin") });
		const std::expected<std::vector<PushStep>, QString> plan = planOneByOne();
		REQUIRE_FALSE(plan.has_value());
		CHECK(plan.error().contains(QLatin1String("diverged")));
	}

	SECTION("pushRemote")
	{
		local.git({ QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("fork"), upstream.root() });
		local.git({ QStringLiteral("config"), QStringLiteral("branch.main.pushRemote"), QStringLiteral("fork") });
		const std::expected<std::vector<PushStep>, QString> plan = planOneByOne();
		REQUIRE_FALSE(plan.has_value());
		CHECK(plan.error().contains(QLatin1String("pushRemote")));
	}
}

TEST_CASE("A push up to a commit publishes it and its ancestors; one it cannot push alone is refused with the reason", "[git]")
{
	const ScratchRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchRepository local;
	local.trackMainOf(upstream);

	upstream.write(QStringLiteral("upstream.txt"), "upstream\n");
	upstream.commitAll(QStringLiteral("upstream"));
	upstream.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") }); // a checked-out branch refuses pushes

	// A commit only the merge of the upstream publishes, then the merge, one on top of it, and one on another branch
	local.write(QStringLiteral("file.txt"), "before\n");
	local.commitAll(QStringLiteral("before"));
	local.git({ QStringLiteral("fetch"), QStringLiteral("-q"), QStringLiteral("origin") });
	local.git({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("--no-edit"), QStringLiteral("origin/main") });
	local.write(QStringLiteral("file.txt"), "after\n");
	local.commitAll(QStringLiteral("after"));
	local.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("side") });
	local.write(QStringLiteral("side.txt"), "side\n");
	local.commitAll(QStringLiteral("side"));
	const QString side = local.sha(QStringLiteral("HEAD"));
	local.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });

	// Never refreshed: the plan reads nothing from the state
	GitRepository repository{ local.root() };
	const auto planUpTo = [&](const QString& commit) {
		return awaitAnswer<std::vector<PushStep>>(
			[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::UpTo, commit, std::move(onDone)); });
	};

	// The refusals first: they leave the repository as it is, and the push below changes it
	const std::expected<std::vector<PushStep>, QString> beforeMerge = planUpTo(local.sha(QStringLiteral("HEAD~1^1")));
	REQUIRE_FALSE(beforeMerge.has_value());
	CHECK(beforeMerge.error().contains(QLatin1String("first-parent line")));

	const std::expected<std::vector<PushStep>, QString> onAnotherBranch = planUpTo(side);
	REQUIRE_FALSE(onAnotherBranch.has_value());
	CHECK(onAnotherBranch.error().contains(QLatin1String("not on the checked-out branch")));

	const QString merge = local.sha(QStringLiteral("HEAD~1"));
	const std::vector<PushStep> steps = requireSuccess(planUpTo(merge));
	REQUIRE(steps.size() == 1);
	CHECK(steps[0].commit == merge);
	CHECK(steps[0].remote == QStringLiteral("origin"));
	CHECK(steps[0].remoteRef == QStringLiteral("refs/heads/main"));

	runPushStepToSuccess(repository, steps[0]);
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == merge);

	const std::expected<std::vector<PushStep>, QString> pushedAlready = planUpTo(merge);
	REQUIRE_FALSE(pushedAlready.has_value());
	CHECK(pushedAlready.error().contains(QLatin1String("on the upstream")));
}

TEST_CASE("A push up to a commit pushes the submodules that commit references and not the ones HEAD does", "[git]")
{
	const ScratchRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchRepository local;
	local.trackMainOf(upstream);
	local.createNestedRepository(QStringLiteral("sub"));
	local.write(QStringLiteral(".gitmodules"), "[submodule \"sub\"]\n\tpath = sub\n\turl = ./sub\n");
	local.commitAll(QStringLiteral("records a published submodule commit"));
	// A remote-tracking ref is what makes a submodule commit published
	local.git({ QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("HEAD") }, QStringLiteral("sub"));
	local.write(QStringLiteral("sub/inside.txt"), "unpublished\n");
	local.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-am"), QStringLiteral("unpublished") }, QStringLiteral("sub"));
	local.commitAll(QStringLiteral("records the unpublished one"));

	GitRepository repository{ local.root() };
	const auto planUpTo = [&](const QString& commit) {
		return requireSuccess(awaitAnswer<std::vector<PushStep>>(
			[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::UpTo, commit, std::move(onDone)); }));
	};

	const std::vector<PushStep> toPublished = planUpTo(local.sha(QStringLiteral("HEAD~1")));
	REQUIRE(toPublished.size() == 1);
	CHECK(toPublished[0].subject.isEmpty());

	const std::vector<PushStep> toUnpublished = planUpTo(local.sha(QStringLiteral("HEAD")));
	REQUIRE(toUnpublished.size() == 2);
	CHECK(toUnpublished[0].subject == QStringLiteral("sub"));
	CHECK(toUnpublished[1].commit == local.sha(QStringLiteral("HEAD")));
}

TEST_CASE("A push plan puts a nested submodule before its parent and two pushes to one remote one after the other; no other submodule waits", "[git]")
{
	const ScratchRepository local;
	local.write(QStringLiteral("file.txt"), "base\n");
	local.commitAll(QStringLiteral("base"));

	local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("a/n"));
	local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("a"));
	local.git({ QStringLiteral("add"), QStringLiteral("n") }, QStringLiteral("a"));
	local.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("records n") }, QStringLiteral("a"));
	const QString remoteOfB = local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("b"));
	local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("c"));
	local.git({ QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"), remoteOfB }, QStringLiteral("c"));
	local.commitSubmodules({ QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c") });

	GitRepository repository{ local.root() };
	const std::vector<PushStep> steps = requireSuccess(awaitAnswer<std::vector<PushStep>>(
		[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::Branch, {}, std::move(onDone)); }));

	// Each step with the steps it waits for; "all": every step before it
	QStringList described;
	for (const PushStep& step : steps)
	{
		QStringList prerequisites{ QStringLiteral("all") };
		if (step.prerequisites)
		{
			prerequisites.clear();
			for (const size_t prerequisite : *step.prerequisites)
				prerequisites.push_back(steps.at(prerequisite).subject);
		}
		described.push_back(QStringLiteral("%1 after [%2]").arg(step.subject.isEmpty() ? QStringLiteral("own") : step.subject, prerequisites.join(QLatin1Char(' '))));
	}
	CHECK(described == QStringList{ QStringLiteral("a/n after []"), QStringLiteral("a after [a/n]"), QStringLiteral("b after []"),
		QStringLiteral("c after [b]"), QStringLiteral("own after [all]") });
}

TEST_CASE("The watched roots are the working tree and every state directory including an absorbed submodule's or a linked worktree's", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	const auto requireRoots = [](const std::vector<WatchedRoot>& roots, const QStringList& expectedPaths) {
		REQUIRE(roots.size() == static_cast<size_t>(expectedPaths.size()));
		QStringList paths;
		for (const WatchedRoot& root : roots)
		{
			paths.push_back(root.path);
			CHECK(root.recursive);
			CHECK(root.scope == (paths.size() == 1 ? ChangeScope::WorkingTree : ChangeScope::StateDirectory));
		}
		requireSameDirectories(paths, expectedPaths);
	};

	SECTION("a repository with its .git inside")
	{
		GitRepository repository{ scratch.root() };
		requireRoots(requireWatchedRoots(repository), { scratch.root(), QDir{ scratch.root() }.filePath(QStringLiteral(".git")) });
	}

	SECTION("an absorbed submodule")
	{
		scratch.addAbsorbedSubmodule(QStringLiteral("sub"));
		const QString submoduleRoot = QDir{ scratch.root() }.filePath(QStringLiteral("sub"));

		GitRepository repository{ submoduleRoot };
		requireRoots(requireWatchedRoots(repository), { submoduleRoot, QDir{ scratch.root() }.filePath(QStringLiteral(".git/modules/sub")) });
	}

	SECTION("a linked worktree, whose git directory is under the common one")
	{
		const QString worktree = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../worktree")));
		scratch.git({ QStringLiteral("worktree"), QStringLiteral("add"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("wt"), worktree });

		GitRepository repository{ worktree };
		requireRoots(requireWatchedRoots(repository), { worktree, QDir{ scratch.root() }.filePath(QStringLiteral(".git")) });
	}
}

// QFile::link makes a .lnk shortcut on Windows, not a symlink
#ifndef Q_OS_WIN
TEST_CASE("A repository opened through a symlink watches its git directory once and spells it under the path it was opened by", "[git]")
{
	const ScratchRepository scratch;
	const QString link = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../link")));
	REQUIRE(QFile::link(scratch.root(), link));

	GitRepository repository{ link };
	const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
	REQUIRE(roots.size() == 2);
	CHECK(roots[1].path == link + QStringLiteral("/.git"));
	CHECK(repository.changeScope(roots[0], u".git/HEAD") == ChangeScope::StateDirectory);
	CHECK_FALSE(repository.changeScope(roots[0], u".git/objects/ab/cdef"));
}
#endif

TEST_CASE("The global excludes file's directory is watched alone for that file", "[git]")
{
	const ScratchRepository scratch;
	writeFile(QFileInfo{ scratch.globalExcludesFile() }.absolutePath(), QStringLiteral("ignore"), "*.log\n");

	GitRepository repository{ scratch.root() };
	const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
	REQUIRE(roots.size() == 3);
	const WatchedRoot& excludesRoot = roots[2];
	CHECK_FALSE(excludesRoot.recursive);
	CHECK(sameDirectoryOnDisk(excludesRoot.path, QFileInfo{ scratch.globalExcludesFile() }.absolutePath()));
	CHECK(repository.changeScope(excludesRoot, u"ignore") == ChangeScope::WorkingTree);
	CHECK_FALSE(repository.changeScope(excludesRoot, u"other"));
	// It may become a symlink
	CHECK(repository.mayChangeWatchedRoots(excludesRoot, u"ignore"));
	CHECK_FALSE(repository.mayChangeWatchedRoots(excludesRoot, u"other"));
}

TEST_CASE("No global excludes file is watched where core.excludesFile is set to nothing", "[git]")
{
	const ScratchRepository scratch;
	scratch.git({ QStringLiteral("config"), QStringLiteral("core.excludesFile"), QString{} });
	const QString configHome = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../config")));
	writeFile(configHome, QStringLiteral("git/ignore"), "*.log\n");

	const QByteArray previous = qgetenv("XDG_CONFIG_HOME");
	qputenv("XDG_CONFIG_HOME", configHome.toUtf8());
	GitRepository repository{ scratch.root() };
	const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
	previous.isNull() ? qunsetenv("XDG_CONFIG_HOME") : qputenv("XDG_CONFIG_HOME", previous);
	CHECK(roots.size() == 2); // the tree and .git
}

// QFile::link makes a .lnk shortcut on Windows, not a symlink
#ifndef Q_OS_WIN
TEST_CASE("The target of a symlinked global excludes file is watched too", "[git]")
{
	const ScratchRepository scratch;
	const QFileInfo excludesFile{ scratch.globalExcludesFile() };
	const QString dotfiles = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../dotfiles")));
	writeFile(dotfiles, QStringLiteral("gitignore"), "*.log\n");
	REQUIRE(QDir{}.mkpath(excludesFile.absolutePath()));
	REQUIRE(QFile::link(dotfiles + QStringLiteral("/gitignore"), excludesFile.filePath()));

	GitRepository repository{ scratch.root() };
	const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
	REQUIRE(roots.size() == 4);
	requireSameDirectories({ roots[2].path, roots[3].path }, { excludesFile.absolutePath(), dotfiles });
	CHECK(repository.changeScope(roots[2], u"ignore") == ChangeScope::WorkingTree);
	CHECK(repository.changeScope(roots[3], u"gitignore") == ChangeScope::WorkingTree);
}

TEST_CASE("Every symlink from the global excludes file to its target is watched even while the target is missing", "[git]")
{
	const ScratchRepository scratch;
	const QFileInfo excludesFile{ scratch.globalExcludesFile() };
	const QDir outside{ QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../links"))) };
	REQUIRE(QDir{}.mkpath(excludesFile.absolutePath()));
	REQUIRE(outside.mkpath(QStringLiteral("middle")));
	REQUIRE(outside.mkpath(QStringLiteral("target")));
	REQUIRE(QFile::link(outside.filePath(QStringLiteral("middle/link")), excludesFile.filePath()));

	QStringList expected{ excludesFile.absolutePath(), outside.filePath(QStringLiteral("middle")) };
	SECTION("a missing target")
	{
		REQUIRE(QFile::link(QStringLiteral("../target/missing"), outside.filePath(QStringLiteral("middle/link"))));
		expected.push_back(outside.filePath(QStringLiteral("target")));
	}
	SECTION("a cycle")
	{
		REQUIRE(QFile::link(excludesFile.filePath(), outside.filePath(QStringLiteral("middle/link"))));
	}

	GitRepository repository{ scratch.root() };
	const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
	QStringList excludesDirectories;
	for (size_t i = 2; i < roots.size(); ++i)
		excludesDirectories.push_back(roots[i].path);
	requireSameDirectories(excludesDirectories, expected);
}

TEST_CASE("A global excludes file reached through a directory symlink in the tree is watched at its real place", "[git]")
{
	const ScratchRepository scratch;
	const QString outside = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../outside")));
	writeFile(outside, QStringLiteral("excludes"), "*.log\n");
	REQUIRE(QFile::link(outside, scratch.root() + QStringLiteral("/linked")));
	scratch.git({ QStringLiteral("config"), QStringLiteral("core.excludesFile"), scratch.root() + QStringLiteral("/linked/excludes") });

	GitRepository repository{ scratch.root() };
	const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
	REQUIRE(roots.size() == 3);
	CHECK(sameDirectoryOnDisk(roots[2].path, outside));
	CHECK_FALSE(relativePathWithin(scratch.root(), roots[2].path).has_value());
	CHECK(repository.changeScope(roots[2], u"excludes") == ChangeScope::WorkingTree);
}
#endif

TEST_CASE("The watched roots may change with the .git entry and with the repository's configuration", "[git]")
{
	const ScratchRepository scratch;
	scratch.addAbsorbedSubmodule(QStringLiteral("sub"));

	GitRepository parent{ scratch.root() };
	const std::vector<WatchedRoot> parentRoots = requireWatchedRoots(parent);
	CHECK(parent.mayChangeWatchedRoots(parentRoots[0], u".git"));
	CHECK(parent.mayChangeWatchedRoots(parentRoots[0], u".git/config"));
	CHECK(parent.mayChangeWatchedRoots(parentRoots[1], u"config"));
	CHECK(parent.mayChangeWatchedRoots(parentRoots[0], u".git/config.worktree"));
	CHECK(parent.mayChangeWatchedRoots(parentRoots[1], u"worktrees/linked/config.worktree"));
	for (const char* path : { "config", "committed.txt", "sub/.git", ".git/HEAD", ".git/modules/sub/config", ".gitignore" })
	{
		INFO(path);
		CHECK_FALSE(parent.mayChangeWatchedRoots(parentRoots[0], QString::fromLatin1(path)));
	}

	GitRepository submodule{ QDir{ scratch.root() }.filePath(QStringLiteral("sub")) };
	const std::vector<WatchedRoot> submoduleRoots = requireWatchedRoots(submodule);
	CHECK(submodule.mayChangeWatchedRoots(submoduleRoots[0], u".git"));
	CHECK(submodule.mayChangeWatchedRoots(submoduleRoots[1], u"config"));
}

TEST_CASE("A change in the git directory is noise or reaches every view; one in a submodule's reaches the parent's rows only", "[git]")
{
	const ScratchRepository scratch;
	scratch.addAbsorbedSubmodule(QStringLiteral("sub"));

	GitRepository parent{ scratch.root() };
	const std::vector<WatchedRoot> parentRoots = requireWatchedRoots(parent);
	REQUIRE(parentRoots.size() == 2);
	const auto parentScope = [&](const char* path) { return parent.changeScope(parentRoots[0], QString::fromLatin1(path)); };

	CHECK(parentScope("committed.txt") == ChangeScope::WorkingTree);
	CHECK(parentScope("sub/inside.txt") == ChangeScope::WorkingTree);
	CHECK(parentScope(".git/HEAD") == ChangeScope::StateDirectory);
	CHECK(parentScope(".git/refs/heads/objects/x") == ChangeScope::StateDirectory);
	CHECK(parentScope(".git/modules/sub/HEAD") == ChangeScope::WorkingTree);
	CHECK_FALSE(parentScope(".git/objects/ab/cdef"));
	CHECK_FALSE(parentScope(".git/index.lock"));
	// The same directory watched as a state root
	CHECK(parent.changeScope(parentRoots[1], u"HEAD") == ChangeScope::StateDirectory);
	CHECK_FALSE(parent.changeScope(parentRoots[1], u"objects/ab/cdef"));
	CHECK_FALSE(parentScope(".git/modules/sub/objects/ab/cdef"));

	GitRepository submodule{ QDir{ scratch.root() }.filePath(QStringLiteral("sub")) };
	const std::vector<WatchedRoot> submoduleRoots = requireWatchedRoots(submodule);
	REQUIRE(submoduleRoots.size() == 2);
	CHECK(submodule.changeScope(submoduleRoots[0], u".git") == ChangeScope::WorkingTree);
	CHECK(submodule.changeScope(submoduleRoots[1], u"refs/heads/main") == ChangeScope::StateDirectory);
	CHECK_FALSE(submodule.changeScope(submoduleRoots[1], u"objects/ab/cdef"));
}

TEST_CASE("The unwatched directories are those ignored whole / a nested untracked repository / every object store", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral(".gitignore"), "build/\n*.o\n");
	scratch.addAbsorbedSubmodule(QStringLiteral("sub"));

	scratch.write(QStringLiteral("build/out.bin"), "out\n");
	// Holds only ignored files, which --ignored=matching still lists one by one: a new file there would be untracked
	scratch.write(QStringLiteral("junk/z.o"), "z\n");
	scratch.createNestedRepository(QStringLiteral("nested"));

	GitRepository repository{ scratch.root() };
	refreshToCompletion(repository);

	const QDir root{ scratch.root() };
	requireSameDirectories(repository.unwatchedDirectories(), { root.filePath(QStringLiteral("build")), root.filePath(QStringLiteral("nested")),
		root.filePath(QStringLiteral(".git/objects")), root.filePath(QStringLiteral(".git/modules/sub/objects")) });
}

TEST_CASE("A subscription is ready once the watch is set up; then it reports a write in the tree and nothing for the object store", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));
	CHECK(subscription->trusted());

	scratch.write(QStringLiteral("new.txt"), "new\n");
	CHECK(waitForSignal(subscription.get(), &ChangeSubscription::changed));
	settle(*subscription);

	scratch.write(QStringLiteral(".git/objects/zz/not-an-object"), "x\n");
	CHECK_FALSE(waitForSignal(subscription.get(), &ChangeSubscription::changed, QuietPeriodMs));
}

TEST_CASE("A refresh reports no change of its own in a repository with a split index", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.git({ QStringLiteral("config"), QStringLiteral("core.splitIndex"), QStringLiteral("true") });
	scratch.git({ QStringLiteral("update-index"), QStringLiteral("--split-index") });

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));
	settle(*subscription);

	CHECK_FALSE(refreshReportsChange(repository, *subscription));
}

TEST_CASE("A history subscription sees the state directory alone and keeps seeing it while a tree subscription comes and goes", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));

	scratch.write(QStringLiteral("a.txt"), "a\n");
	CHECK_FALSE(waitForSignal(history.get(), &ChangeSubscription::changed, QuietPeriodMs));
	scratch.git({ QStringLiteral("branch"), QStringLiteral("first") });
	CHECK(waitForSignal(history.get(), &ChangeSubscription::changed));
	settle(*history);

	std::unique_ptr<ChangeSubscription> commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	scratch.write(QStringLiteral("b.txt"), "b\n");
	CHECK(waitForSignal(commit.get(), &ChangeSubscription::changed));
	settle(*history);

	commit.reset();
	scratch.git({ QStringLiteral("branch"), QStringLiteral("second") });
	CHECK(waitForSignal(history.get(), &ChangeSubscription::changed));
}

TEST_CASE("A tree subscription ending before its watch is set up leaves the next one a whole tree watch; the history subscription keeps working", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));

	// No event loop runs in between: the tree watch is still being set up when its only subscription ends
	repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory }).reset();
	const std::unique_ptr<ChangeSubscription> commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	CHECK(commit->trusted());
	scratch.write(QStringLiteral("a.txt"), "a\n");
	CHECK(waitForSignal(commit.get(), &ChangeSubscription::changed));
	settle(*history);

	CHECK(history->trusted());
	scratch.git({ QStringLiteral("branch"), QStringLiteral("first") });
	CHECK(waitForSignal(history.get(), &ChangeSubscription::changed));
}

TEST_CASE("Moving the repository root loses the subscription's trust; watching again once it is back restores it", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));
	REQUIRE(subscription->trusted());

	const QString moved = scratch.root() + QStringLiteral("-moved");
	REQUIRE(QDir{}.rename(scratch.root(), moved));
	CHECK(waitForSignal(subscription.get(), &ChangeSubscription::trustLost));
	CHECK_FALSE(subscription->trusted());

	REQUIRE(QDir{}.rename(moved, scratch.root()));
	subscription->rearmIfStopped();
	CHECK(waitForSignal(subscription.get(), &ChangeSubscription::trustRestored));
	CHECK(subscription->trusted());
}

#ifndef Q_OS_MACOS // FSEvents delivers a change only after its latency: nothing is queued at once
TEST_CASE("A stopped watch set up again for another window tells the first one that changes may have been missed", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> first = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(first.get(), &ChangeSubscription::ready));

	const QString moved = scratch.root() + QStringLiteral("-moved");
	REQUIRE(QDir{}.rename(scratch.root(), moved));
	REQUIRE(waitForSignal(first.get(), &ChangeSubscription::trustLost));
	writeFile(moved, QStringLiteral("missed.txt"), "missed\n");
	REQUIRE(QDir{}.rename(moved, scratch.root()));
	settle(*first);

	int changes = 0;
	QObject::connect(first.get(), &ChangeSubscription::changed, [&changes] { ++changes; });
	const std::unique_ptr<ChangeSubscription> second = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(second.get(), &ChangeSubscription::ready));
	CHECK(first->trusted());
	CHECK(changes == 1);
}

TEST_CASE("Watching again without success reports no change", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));

	const QString moved = scratch.root() + QStringLiteral("-moved");
	REQUIRE(QDir{}.rename(scratch.root(), moved));
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::trustLost));
	settle(*subscription);

	subscription->rearmIfStopped();
	CHECK_FALSE(waitForSignal(subscription.get(), &ChangeSubscription::changed, QuietPeriodMs));
	CHECK_FALSE(subscription->trusted());
	REQUIRE(QDir{}.rename(moved, scratch.root())); // for the cleanup
}

TEST_CASE("A directory no longer ignored is watched where the refresh finding it ran during the watch's setup", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral(".gitignore"), "build/\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("build/one.txt"), "one\n");

	GitRepository repository{ scratch.root() };
	refreshToCompletion(repository);
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));

	// The tree's watch waits for the pool's only thread, and the refresh ends first
	QThreadPool* const pool = QThreadPool::globalInstance();
	const int threadCount = pool->maxThreadCount();
	pool->setMaxThreadCount(1);
	std::binary_semaphore refreshed{ 0 };
	pool->start([&refreshed] { refreshed.acquire(); });
	const std::unique_ptr<ChangeSubscription> commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	scratch.write(QStringLiteral(".gitignore"), "\n");
	refreshToCompletion(repository);
	refreshed.release();
	REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	pool->setMaxThreadCount(threadCount);
	settle(*commit);

	scratch.write(QStringLiteral("build/two.txt"), "two\n");
	CHECK(waitForSignal(commit.get(), &ChangeSubscription::changed, NotificationTimeoutMs));
}

TEST_CASE("A change in a directory leaving the ignored ones is reported although the watch still excluded it", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral(".gitignore"), "build/\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("build/one.txt"), "one\n");

	GitRepository repository{ scratch.root() };
	// Connected before the watcher exists, so called before it takes over the refresh's directories
	bool writeOnRefresh = false;
	std::unique_ptr<ChangeSubscription> subscription;
	QObject::connect(&repository, &Repository::refreshed, [&] {
		if (!std::exchange(writeOnRefresh, false))
			return;
		scratch.write(QStringLiteral("build/two.txt"), "two\n");
		settle(*subscription); // the watch drops it
	});
	subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));
	refreshToCompletion(repository);

	scratch.write(QStringLiteral(".gitignore"), "\n");
	settle(*subscription);
	int changes = 0;
	QObject::connect(subscription.get(), &ChangeSubscription::changed, [&changes] { ++changes; });
	writeOnRefresh = true;
	refreshToCompletion(repository);
	settle(*subscription);
	CHECK(changes == 1);

	// The excluded directories are the same again, so one more refresh is the end of it
	refreshToCompletion(repository);
	settle(*subscription);
	CHECK(changes == 1);
}

TEST_CASE("A window subscribing in another one's signal is ready only once its watch is set up", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));
	QDir root{ scratch.root() };
	REQUIRE(root.rename(QStringLiteral(".git"), QStringLiteral("moved")));
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::trustLost));
	REQUIRE(root.rename(QStringLiteral("moved"), QStringLiteral(".git")));

	QThreadPool* const pool = QThreadPool::globalInstance();
	const int threadCount = pool->maxThreadCount();
	std::binary_semaphore treeMayBeWatched{ 0 };
	std::unique_ptr<ChangeSubscription> commit;
	bool ready = false;
	QObject::connect(history.get(), &ChangeSubscription::trustRestored, [&] {
		pool->setMaxThreadCount(1);
		pool->start([&treeMayBeWatched] { treeMayBeWatched.acquire(); });
		commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
		QObject::connect(commit.get(), &ChangeSubscription::ready, [&ready] { ready = true; });
	});
	history->rearmIfStopped();
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::trustRestored));
	settle(*history);
	CHECK_FALSE(ready);

	treeMayBeWatched.release();
	if (!ready)
		REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	pool->setMaxThreadCount(threadCount);
	scratch.write(QStringLiteral("new.txt"), "new\n");
	CHECK(waitForSignal(commit.get(), &ChangeSubscription::changed));
}

TEST_CASE("What the tree's watch has not reported yet is reported when the state directory's watch replaces it", "[watcher]")
{
	const ScratchRepository scratch, other;
	for (const ScratchRepository* const repository : { &scratch, &other })
	{
		repository->write(QStringLiteral("committed.txt"), "committed\n");
		repository->commitAll(QStringLiteral("initial"));
	}

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	std::unique_ptr<ChangeSubscription> commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	settle(*history);
	int changes = 0;
	QObject::connect(history.get(), &ChangeSubscription::changed, [&changes] { ++changes; });

	// The state directory's watch waits for the pool's only thread, so it is set up after the change
	QThreadPool* const pool = QThreadPool::globalInstance();
	const int threadCount = pool->maxThreadCount();
	pool->setMaxThreadCount(1);
	std::binary_semaphore changeMade{ 0 };
	pool->start([&changeMade] { changeMade.acquire(); });
	commit.reset();
	SECTION("A change")
	{
		scratch.write(QStringLiteral(".git/refs/heads/not-a-ref"), "x\n");
	}
	SECTION("The end of the watch, its root replaced")
	{
		CHECK(QDir{}.rename(scratch.root(), scratch.root() + QStringLiteral("-moved")));
		CHECK(QDir{}.rename(other.root(), scratch.root()));
	}
	changeMade.release();
	pool->waitForDone();
	pool->setMaxThreadCount(threadCount);

	// Only the answer from the pool: no notifier runs, so nothing else can have read the tree's watch
	QCoreApplication::sendPostedEvents(QCoreApplication::instance());
	CHECK(changes == 1);
	// Where the watch ended, the roots are queried again
	CHECK((history->trusted() || waitForSignal(history.get(), &ChangeSubscription::trustRestored)));
}

TEST_CASE("A window opening where another repository took the watched one's place has the changes in the new state directories reported", "[watcher]")
{
	const ScratchRepository scratch, other;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	other.write(QStringLiteral("other.txt"), "other\n");
	other.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));
	REQUIRE(QDir{ scratch.root() }.rename(QStringLiteral(".git"), QStringLiteral("moved")));
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::trustLost));
	REQUIRE(QDir{}.rename(scratch.root(), scratch.root() + QStringLiteral("-moved")));
	// Its git directory is in the other repository, outside this tree
	other.git({ QStringLiteral("worktree"), QStringLiteral("add"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("second"), scratch.root() });

	const std::unique_ptr<ChangeSubscription> commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	CHECK(commit->trusted());
	settle(*commit);
	scratch.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("--allow-empty"), QStringLiteral("-m"), QStringLiteral("second") });
	CHECK(waitForSignal(commit.get(), &ChangeSubscription::changed));
}

TEST_CASE("A stopped watch that several repositories share is not taken over by one more", "[watcher]")
{
	const ScratchRepository first, second, third; // the last one's global config is in effect
	writeFile(QFileInfo{ third.globalExcludesFile() }.path(), QStringLiteral("ignore"), "*.log\n");
	const QString excludesDirectory = QFileInfo{ third.globalExcludesFile() }.path();
	const QString moved = excludesDirectory + QStringLiteral("-moved");

	GitRepository firstRepository{ first.root() }, secondRepository{ second.root() }, thirdRepository{ third.root() };
	const std::unique_ptr<ChangeSubscription> firstCommit = firstRepository.subscribeToChanges({ ChangeScope::WorkingTree });
	REQUIRE(waitForSignal(firstCommit.get(), &ChangeSubscription::ready));
	const std::unique_ptr<ChangeSubscription> secondCommit = secondRepository.subscribeToChanges({ ChangeScope::WorkingTree });
	REQUIRE(waitForSignal(secondCommit.get(), &ChangeSubscription::ready));
	// Has the roots already, so that it looks for the shared watch as soon as the tree is wanted
	const std::unique_ptr<ChangeSubscription> history = thirdRepository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));

	std::unique_ptr<ChangeSubscription> thirdCommit;
	QObject::connect(firstCommit.get(), &ChangeSubscription::trustLost, [&] {
		QDir{}.rename(moved, excludesDirectory);
		thirdCommit = thirdRepository.subscribeToChanges({ ChangeScope::WorkingTree });
	});
	REQUIRE(QDir{}.rename(excludesDirectory, moved));
	REQUIRE(waitForSignal(secondCommit.get(), &ChangeSubscription::trustLost));
	REQUIRE(thirdCommit);
	REQUIRE(waitForSignal(thirdCommit.get(), &ChangeSubscription::ready));
	settle(*thirdCommit);

	writeFile(excludesDirectory, QStringLiteral("ignore"), "*.txt\n");
	CHECK(waitForSignal(thirdCommit.get(), &ChangeSubscription::changed));
}

TEST_CASE("A change reported as a refresh starts or ends may destroy the repository", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral(".gitignore"), "build/\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("build/one.txt"), "one\n");

	auto repository = std::make_unique<GitRepository>(scratch.root());
	std::unique_ptr<ChangeSubscription> subscription = repository->subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));
	refreshToCompletion(*repository);
	settle(*subscription);
	const auto destroyWhenChanged = [&] {
		QObject::connect(subscription.get(), &ChangeSubscription::changed, [&] {
			subscription.reset();
			repository.reset();
		});
	};

	SECTION("As it starts")
	{
		// No event loop runs in between: the refresh reads the change
		scratch.write(QStringLiteral("new.txt"), "new\n");
		destroyWhenChanged();
		repository->refresh();
	}
	SECTION("As it ends")
	{
		scratch.write(QStringLiteral(".gitignore"), "\n");
		settle(*subscription);
		QEventLoop loop;
		QObject::connect(repository.get(), &QObject::destroyed, &loop, &QEventLoop::quit);
		QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
		bool answered = false;
		repository->refresh([&answered] { answered = true; });
		repository->refresh(); // runs after the first one, unless the repository is gone
		destroyWhenChanged();
		loop.exec();
		CHECK_FALSE(answered);
	}
	CHECK_FALSE(repository);
}

TEST_CASE("An ignored directory is watched where it holds the git directory or the global excludes file", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral(".gitignore"), "private/\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("private/other.txt"), "other\n");

	std::function<void()> change;
	SECTION("the git directory")
	{
		scratch.git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("--separate-git-dir"), QStringLiteral("private/store") });
		change = [&scratch] { scratch.git({ QStringLiteral("branch"), QStringLiteral("new") }); };
	}
	SECTION("the global excludes file")
	{
		scratch.write(QStringLiteral("private/excludes"), "*.log\n");
		scratch.git({ QStringLiteral("config"), QStringLiteral("core.excludesFile"), scratch.root() + QStringLiteral("/private/excludes") });
		change = [&scratch] { scratch.write(QStringLiteral("private/excludes"), "*.txt\n"); };
	}

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));
	refreshToCompletion(repository);
	settle(*subscription);
	REQUIRE(repository.unwatchedDirectories().contains(scratch.root() + QStringLiteral("/private")));

	change();
	CHECK(waitForSignal(subscription.get(), &ChangeSubscription::changed, NotificationTimeoutMs));
}

TEST_CASE("A git directory moving out of the watched tree is watched at its new place", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));

	const QString store = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../store")));
	scratch.git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("--separate-git-dir"), store });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::changed));
	settle(*subscription);
	CHECK(subscription->trusted());

	scratch.git({ QStringLiteral("branch"), QStringLiteral("new") });
	CHECK(waitForSignal(subscription.get(), &ChangeSubscription::changed, NotificationTimeoutMs));
}

TEST_CASE("A git directory moving out before the tree's watch is set up is watched at its new place", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> history = repository.subscribeToChanges({ ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(history.get(), &ChangeSubscription::ready));

	// The tree's watch waits for the pool's only thread, so the state directory's watch alone sees the move
	QThreadPool* const pool = QThreadPool::globalInstance();
	const int threadCount = pool->maxThreadCount();
	pool->setMaxThreadCount(1);
	std::binary_semaphore moved{ 0 };
	pool->start([&moved] { moved.acquire(); });
	const std::unique_ptr<ChangeSubscription> commit = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	const QString store = QDir::cleanPath(QDir{ scratch.root() }.filePath(QStringLiteral("../store")));
	scratch.git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("--separate-git-dir"), store });
	CHECK(waitForSignal(history.get(), &ChangeSubscription::trustLost));
	moved.release();
	REQUIRE(waitForSignal(commit.get(), &ChangeSubscription::ready));
	pool->setMaxThreadCount(threadCount);
	settle(*commit);
	CHECK(commit->trusted());

	scratch.git({ QStringLiteral("branch"), QStringLiteral("new") });
	CHECK(waitForSignal(commit.get(), &ChangeSubscription::changed, NotificationTimeoutMs));
}

TEST_CASE("A refresh starting reports the changes already queued before it signals its start", "[watcher]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));

	std::vector<std::string> sequence;
	QObject::connect(subscription.get(), &ChangeSubscription::changed, [&sequence] { sequence.emplace_back("changed"); });
	QObject::connect(&repository, &Repository::refreshStarted, [&sequence] { sequence.emplace_back("started"); });

	// No event loop runs between the write and the refresh: only the refresh can have read the change
	scratch.write(QStringLiteral("new.txt"), "new\n");
	repository.refresh();
	REQUIRE(sequence.size() >= 2);
	CHECK(sequence.front() == "changed");
	CHECK(sequence.back() == "started");
	refreshToCompletion(repository);
}
#endif

namespace {

// Gives every question the same answer, and records the titles of what it is asked and told
struct ScriptedPrompts final : UserPrompts
{
	std::optional<int> ask(const QString& title, const QString&, const QStringList&) override
	{
		questions.push_back(title);
		if (whileAsked)
			whileAsked();
		return answer;
	}
	void notice(const QString& title, const QString&, const QString&, NoticeKind) override { notices.push_back(title); }

	std::optional<int> answer; // nothing: every question is declined
	std::function<void()> whileAsked; // what happens elsewhere while a question is open
	QStringList questions, notices;
};

struct RecordingLog final : ConsoleLog
{
	void clearLog() override
	{
		entries.clear();
		outputs.clear();
		notes.clear();
	}
	void beginEntry(const QString& label) override
	{
		entries.push_back(label);
		outputs.push_back({});
	}
	void appendOutput(const QByteArray& chunk) override { outputs.back() += QString::fromUtf8(chunk); }
	void setEncoding(QStringConverter::Encoding) override {}
	void appendNote(const QString&, NoteKind kind) override { notes.push_back(kind); }

	QStringList entries;
	QStringList outputs; // per entry, in order: the output it was given
	std::vector<NoteKind> notes;
};

// A local repository one commit ahead of the main it tracks in `upstream`, which accepts pushes
void makeOneCommitAhead(const ScratchRepository& upstream, const ScratchRepository& local)
{
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));
	local.trackMainOf(upstream);
	upstream.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") }); // a checked-out branch refuses pushes

	local.write(QStringLiteral("file.txt"), "changed\n");
	local.commitAll(QStringLiteral("local"));
}

// Starts a push and returns once the flow has announced its end
void pushToEnd(PushFlow& flow, PushMode mode)
{
	bool ended = false;
	const QMetaObject::Connection connection = QObject::connect(&flow, &PushFlow::ended, [&ended] { ended = true; });
	flow.start(mode);
	if (!ended)
		REQUIRE(waitForSignal(&flow, &PushFlow::ended));
	QObject::disconnect(connection);
}

} // namespace

TEST_CASE("A write decided before a refresh replaced the state is refused with one notice", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	GitRepository repository{ scratch.root() };
	refreshToCompletion(repository);
	ScriptedPrompts prompts;
	const Repository::StateStamp stamp = repository.stateStamp();

	CHECK_FALSE(stateMovedSince(prompts, repository, stamp));
	CHECK(prompts.notices.isEmpty());

	refreshToCompletion(repository);
	CHECK(stateMovedSince(prompts, repository, stamp));
	CHECK(prompts.notices.size() == 1);

	refreshToCompletion(repository); // the one stateMovedSince() queued
}

TEST_CASE("A branch push moves the remote and logs one entry that ends in success", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	const auto repository = std::make_shared<GitRepository>(local.root());
	refreshToCompletion(*repository);
	ScriptedPrompts prompts;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };
	int stepsStarting = 0;
	QObject::connect(&flow, &PushFlow::stepStarting, [&stepsStarting] { ++stepsStarting; });

	pushToEnd(flow, PushMode::Branch);

	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == local.sha(QStringLiteral("HEAD")));
	CHECK_FALSE(flow.running());
	CHECK_FALSE(repository->pushInFlight());
	CHECK(stepsStarting == 1);
	CHECK(log.entries.size() == 1);
	CHECK(log.notes == std::vector{ ConsoleLog::NoteKind::Success });
	CHECK(prompts.questions.isEmpty());
	CHECK(prompts.notices.isEmpty());

	refreshToCompletion(*repository); // the one the flow started after its push
}

TEST_CASE("A declined one-by-one push pushes nothing and releases the push lock", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);
	const QString upstreamMainBefore = upstream.sha(QStringLiteral("refs/heads/main"));

	const auto repository = std::make_shared<GitRepository>(local.root());
	refreshToCompletion(*repository);
	ScriptedPrompts prompts;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };

	pushToEnd(flow, PushMode::OneByOne);

	CHECK(prompts.questions.size() == 1);
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == upstreamMainBefore);
	CHECK(log.entries.isEmpty());
	CHECK_FALSE(flow.running());
	CHECK_FALSE(repository->pushInFlight());
}

TEST_CASE("An accepted one-by-one push publishes each commit with a push of its own in order", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);
	local.write(QStringLiteral("file.txt"), "changed again\n");
	local.commitAll(QStringLiteral("second"));

	const auto repository = std::make_shared<GitRepository>(local.root());
	refreshToCompletion(*repository);
	ScriptedPrompts prompts;
	prompts.answer = 0;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };

	pushToEnd(flow, PushMode::OneByOne);

	CHECK(prompts.questions == QStringList{ QStringLiteral("Push one by one?") });
	CHECK(prompts.notices.isEmpty());
	REQUIRE(log.entries.size() == 2);
	CHECK(log.entries[0].contains(local.sha(QStringLiteral("HEAD~1"))));
	CHECK(log.entries[1].contains(local.sha(QStringLiteral("HEAD"))));
	CHECK(log.notes == std::vector(2, ConsoleLog::NoteKind::Success));
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == local.sha(QStringLiteral("HEAD")));

	refreshToCompletion(*repository); // the one the flow started after its push
}

namespace {

// A repository ahead of the main it tracks in `upstream`, with a submodule at each of `submodulePaths` whose recorded commit
// its remote lacks. Returns the submodules' remotes, in the order of the paths.
QStringList makeAheadWithUnpushedSubmodules(const ScratchRepository& upstream, const ScratchRepository& local, const QStringList& submodulePaths)
{
	makeOneCommitAhead(upstream, local);
	QStringList remotes;
	for (const QString& path : submodulePaths)
		remotes.push_back(local.createNestedRepositoryAheadOfItsRemote(path));
	local.commitSubmodules(submodulePaths);
	return remotes;
}

// A pre-receive hook for the bare repository at `remote`, one of several sharing a parent directory.
// Lets its push through once `pushesAtOnce` pushes wait in such hooks together, and fails it where they have not after 150 checks,
// which take 15 seconds or more: the push must fail before the test stops waiting for it (TestTimeoutMs).
// Then waits a second for one push more to arrive, and writes the number of pushes in such hooks at that moment to
// `../gathering/together-<name>`.
void installGatheringHook(const QString& remote, const QString& name, int pushesAtOnce)
{
	const QString script = QStringLiteral(
		"#!/bin/sh\n"
		"dir=../gathering\n"
		"count() { ls \"$dir\" | grep -c \"^$1-\"; }\n"
		"mkdir -p \"$dir\"\n"
		"touch \"$dir/arrived-%1\"\n"
		"tries=0\n"
		"while [ \"$(count arrived)\" -lt %2 ]; do\n"
		"\ttries=$((tries + 1))\n"
		"\tif [ \"$tries\" -gt 150 ]; then exit 1; fi\n"
		"\tsleep 0.1\n"
		"done\n"
		"sleep 1\n"
		"left=$(count left)\n"
		"echo $(($(count arrived) - left)) > \"$dir/together-%1\"\n"
		"touch \"$dir/left-%1\"\n").arg(name).arg(pushesAtOnce);

	writeFile(remote, QStringLiteral("hooks/pre-receive"), script.toUtf8());
	const QString hook = remote + QStringLiteral("/hooks/pre-receive");
	REQUIRE(QFile::setPermissions(hook, QFile::permissions(hook) | QFileDevice::ExeOwner));
}

} // namespace

TEST_CASE("A branch push publishes a nested submodule before its parent and the repository last; each push is a log entry with its own output", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);
	const QString remoteOfNested = local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("a/n"));
	const QString remoteOfA = local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("a"));
	local.git({ QStringLiteral("add"), QStringLiteral("n") }, QStringLiteral("a"));
	local.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("records n") }, QStringLiteral("a"));
	const QString remoteOfB = local.createNestedRepositoryAheadOfItsRemote(QStringLiteral("b"));
	local.commitSubmodules({ QStringLiteral("a"), QStringLiteral("b") });

	const auto repository = std::make_shared<GitRepository>(local.root());
	ScriptedPrompts prompts;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };
	int stepsStarting = 0;
	QObject::connect(&flow, &PushFlow::stepStarting, [&stepsStarting] { ++stepsStarting; });

	pushToEnd(flow, PushMode::Branch);

	CHECK(local.remoteBranchSha(remoteOfNested, QStringLiteral("main")) == local.nestedHeadSha(QStringLiteral("a/n")));
	CHECK(local.remoteBranchSha(remoteOfA, QStringLiteral("main")) == local.nestedHeadSha(QStringLiteral("a")));
	CHECK(local.remoteBranchSha(remoteOfB, QStringLiteral("main")) == local.nestedHeadSha(QStringLiteral("b")));
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == local.sha(QStringLiteral("HEAD")));

	// In the order the pushes started: b beside a/n, a once a/n was published, the repository's own after them all
	CHECK(log.entries == QStringList{ QStringLiteral("git -C a/n push"), QStringLiteral("git -C b push"), QStringLiteral("git -C a push"),
		QStringLiteral("git push") });
	const QStringList destinations{ remoteOfNested, remoteOfB, remoteOfA, upstream.root() };
	REQUIRE(log.outputs.size() == destinations.size());
	for (qsizetype entry = 0; entry < log.outputs.size(); ++entry)
	{
		INFO(log.outputs[entry].toStdString());
		for (qsizetype destination = 0; destination < destinations.size(); ++destination)
			CHECK(log.outputs[entry].contains(destinations[destination]) == (entry == destination));
	}
	CHECK(log.notes == std::vector(4, ConsoleLog::NoteKind::Success));
	CHECK(stepsStarting == 4);
	CHECK(prompts.questions.isEmpty());
	CHECK(prompts.notices.isEmpty());
	CHECK_FALSE(flow.running());

	refreshToCompletion(*repository); // the one the flow started after its push
}

TEST_CASE("Submodule pushes run at once and no more of them than the flow's limit", "[git]")
{
	QStringList submodulePaths;
	for (int i = 0; i <= PushFlow::MaxParallelSteps; ++i) // one more than may run at once
		submodulePaths.push_back(QStringLiteral("s%1").arg(i));

	const ScratchRepository upstream, local;
	const QStringList remotes = makeAheadWithUnpushedSubmodules(upstream, local, submodulePaths);
	for (qsizetype i = 0; i < remotes.size(); ++i)
		installGatheringHook(remotes[i], submodulePaths[i], PushFlow::MaxParallelSteps);

	const auto repository = std::make_shared<GitRepository>(local.root());
	ScriptedPrompts prompts;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };

	pushToEnd(flow, PushMode::Branch);

	// A hook fails its push where the pushes do not run at once
	CHECK(prompts.notices.isEmpty());
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == local.sha(QStringLiteral("HEAD")));

	int mostPushesAtOnce = 0;
	for (const QString& path : submodulePaths)
	{
		QFile seen{ QFileInfo{ remotes.front() }.dir().filePath(QStringLiteral("gathering/together-") + path) };
		REQUIRE(seen.open(QIODevice::ReadOnly));
		mostPushesAtOnce = std::max(mostPushesAtOnce, seen.readAll().trimmed().toInt());
	}
	CHECK(mostPushesAtOnce == PushFlow::MaxParallelSteps);

	refreshToCompletion(*repository); // the one the flow started after its push
}

TEST_CASE("A failed submodule push lets the pushes running beside it finish and leaves the repository unpushed with one notice", "[git]")
{
	const ScratchRepository upstream, local;
	const QStringList remotes = makeAheadWithUnpushedSubmodules(upstream, local, { QStringLiteral("a"), QStringLiteral("b") });
	local.git({ QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"), remotes[0] + QStringLiteral(".missing") }, QStringLiteral("a"));
	const QString upstreamMainBefore = upstream.sha(QStringLiteral("refs/heads/main"));

	const auto repository = std::make_shared<GitRepository>(local.root());
	ScriptedPrompts prompts;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };

	pushToEnd(flow, PushMode::Branch);

	CHECK(local.remoteBranchSha(remotes[1], QStringLiteral("main")) == local.nestedHeadSha(QStringLiteral("b")));
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == upstreamMainBefore);
	CHECK(log.entries == QStringList{ QStringLiteral("git -C a push"), QStringLiteral("git -C b push") });
	CHECK(log.notes == std::vector{ ConsoleLog::NoteKind::Failure, ConsoleLog::NoteKind::Success });
	CHECK(prompts.notices == QStringList{ QStringLiteral("Push failed") });
	CHECK(prompts.questions.isEmpty());
	CHECK_FALSE(flow.running());
	CHECK_FALSE(repository->pushInFlight());
}

TEST_CASE("A submodule push that lacks an upstream is offered one once the other pushes have ended", "[git]")
{
	const ScratchRepository upstream, local;
	const QStringList remotes = makeAheadWithUnpushedSubmodules(upstream, local, { QStringLiteral("a"), QStringLiteral("b") });
	local.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("topic") }, QStringLiteral("a"));
	const QString upstreamMainBefore = upstream.sha(QStringLiteral("refs/heads/main"));

	const auto repository = std::make_shared<GitRepository>(local.root());
	ScriptedPrompts prompts;
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };
	// By the time of the offer the push beside the failed one has ended
	prompts.whileAsked = [&] { CHECK(local.remoteBranchSha(remotes[1], QStringLiteral("main")) == local.nestedHeadSha(QStringLiteral("b"))); };

	SECTION("accepted: the push is retried with the upstream set and the repository's own follows")
	{
		prompts.answer = 0;
		pushToEnd(flow, PushMode::Branch);

		CHECK(local.remoteBranchSha(remotes[0], QStringLiteral("topic")) == local.nestedHeadSha(QStringLiteral("a")));
		CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == local.sha(QStringLiteral("HEAD")));
		CHECK(log.entries == QStringList{ QStringLiteral("git -C a push"), QStringLiteral("git -C b push"),
			QStringLiteral("git -C a push --set-upstream origin HEAD"), QStringLiteral("git push") });
		CHECK(log.notes == std::vector{ ConsoleLog::NoteKind::Failure, ConsoleLog::NoteKind::Success, ConsoleLog::NoteKind::Success,
			ConsoleLog::NoteKind::Success });

		refreshToCompletion(*repository); // the one the flow started after its push
	}

	SECTION("declined: the push ends there")
	{
		pushToEnd(flow, PushMode::Branch);

		CHECK(local.remoteBranchSha(remotes[0], QStringLiteral("topic")).isEmpty());
		CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == upstreamMainBefore);
		CHECK(log.entries == QStringList{ QStringLiteral("git -C a push"), QStringLiteral("git -C b push") });
	}

	CHECK(prompts.questions == QStringList{ QStringLiteral("No upstream branch") });
	CHECK(prompts.notices.isEmpty());
	CHECK_FALSE(flow.running());
	CHECK_FALSE(repository->pushInFlight());
}

TEST_CASE("An accepted upstream offer is retried though the next one is declined; the repository stays unpushed", "[git]")
{
	const ScratchRepository upstream, local;
	const QStringList remotes = makeAheadWithUnpushedSubmodules(upstream, local, { QStringLiteral("a"), QStringLiteral("b") });
	for (const QString& path : { QStringLiteral("a"), QStringLiteral("b") })
		local.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("topic") }, path);
	const QString upstreamMainBefore = upstream.sha(QStringLiteral("refs/heads/main"));

	const auto repository = std::make_shared<GitRepository>(local.root());
	ScriptedPrompts prompts;
	prompts.answer = 0;
	// The second offer is declined
	prompts.whileAsked = [&prompts] {
		if (prompts.questions.size() == 2)
			prompts.answer.reset();
	};
	RecordingLog log;
	PushFlow flow{ repository, prompts, log };

	pushToEnd(flow, PushMode::Branch);

	CHECK(prompts.questions == QStringList{ QStringLiteral("No upstream branch"), QStringLiteral("No upstream branch") });
	CHECK(local.remoteBranchSha(remotes[0], QStringLiteral("topic")) == local.nestedHeadSha(QStringLiteral("a")));
	CHECK(local.remoteBranchSha(remotes[1], QStringLiteral("topic")).isEmpty());
	CHECK(upstream.sha(QStringLiteral("refs/heads/main")) == upstreamMainBefore);
	CHECK(log.entries == QStringList{ QStringLiteral("git -C a push"), QStringLiteral("git -C b push"),
		QStringLiteral("git -C a push --set-upstream origin HEAD") });
	CHECK(log.notes == std::vector{ ConsoleLog::NoteKind::Failure, ConsoleLog::NoteKind::Failure, ConsoleLog::NoteKind::Success });
	CHECK(prompts.notices.isEmpty());
	CHECK_FALSE(flow.running());
	CHECK_FALSE(repository->pushInFlight());
}

namespace {

struct HeldMessage final : CommitMessageText
{
	QString message() const override { return text; }
	void setMessage(const QString& newText) override { text = newText; }

	QString text;
};

struct RecordingDisplay final : DiffDisplay
{
	enum class Kind : uint8_t { Diff, Section, FileText, Message };
	struct Shown
	{
		Kind kind;
		ItemInfo item;
		QString text; // empty for a section: the set holds it
	};

	void showDiff(const ItemInfo& item, QStringView diff) override { show(Kind::Diff, item, diff.toString(), 0); }
	void showSection(const ItemInfo& item, const ChangeSetDiff&, int, qint64, const QString&) override { show(Kind::Section, item, {}, 0); }
	void showFileText(const ItemInfo& item, const QString& text) override { show(Kind::FileText, item, text, 0); }
	void showMessage(const ItemInfo& item, const QString& text) override { show(Kind::Message, item, text, {}); }
	std::optional<int> topLine() const override { return top; }
	void scrollLineToTop(int line) override { top = line; }

	void show(Kind kind, const ItemInfo& item, const QString& text, std::optional<int> newTop)
	{
		shown.push_back({ kind, item, text });
		top = newTop;
	}

	std::vector<Shown> shown;
	std::optional<int> top; // a test sets it to stand for the reader's scrolling
};

// A view that is always the one its user works in; a test emits activated() to stand for a return to it
struct SteadyActivity final : ViewActivity
{
	bool isActive() const override { return true; }
};

// A commit session on a scratch repository, with stand-ins for its front end
struct SessionFixture
{
	// `heldMessage`: what the front end's editor holds before the first refresh
	explicit SessionFixture(const ScratchRepository& scratch, const QString& heldMessage = {}) :
		repository{ std::make_shared<GitRepository>(scratch.root()) }
	{
		QObject::connect(&session, &CommitSession::refreshed, &session, [this] { changeSetBeingRead = true; });
		QObject::connect(&session.diffs(), &RowDiffs::changeSetRead, &session, [this] { changeSetBeingRead = false; });
		message.text = heldMessage;
		refreshToCompletion(*repository);
	}

	// Waits for the whole-diff process the last refresh started, and for an incoming check's: they run in the scratch
	// directory, and Windows removes no directory a process is running in
	~SessionFixture()
	{
		if (changeSetBeingRead)
			(void)waitForSignal(&session.diffs(), &RowDiffs::changeSetRead);
		if (session.incoming().inFlight())
			(void)waitForSignal(&session.incoming(), &IncomingChecks::finished);
	}

	// Returns once the session has taken in the refresh a flow ends with
	void awaitFlowEnd() { REQUIRE(waitForSignal(&session, &CommitSession::refreshed)); }

	// Returns with the session's rows new and the working tree's whole diff still being read
	void refreshRows()
	{
		repository->refresh();
		awaitFlowEnd();
	}

	[[nodiscard]] const std::vector<FileEntry>& rows() const { return repository->files(); }

	const std::shared_ptr<GitRepository> repository;
	ScriptedPrompts prompts;
	HeldMessage message;
	RecordingLog log;
	RecordingDisplay display;
	SteadyActivity activity;
	// The session's trash: no test moves a file to the real one. A file it takes is removed from the scratch directory.
	QStringList trashAttempts; // file names, in order
	QString untrashable;       // the file name it refuses
	CommitSession session{ repository, { .prompts = prompts, .message = message, .pushLog = log, .diffDisplay = display,
		.activity = activity, .hints = { .openNestedRepository = QStringLiteral("OPEN HINT.") },
		.moveToTrash = [this](const QString& path) {
			const QString name = QFileInfo{ path }.fileName();
			trashAttempts.push_back(name);
			return name != untrashable && QFile::remove(path);
		} } };
	bool changeSetBeingRead = false; // from a refresh until RowDiffs::changeSetRead
};

// A merge of `other` into main stopped on both.txt
void makeMergeConflict(const ScratchRepository& scratch)
{
	scratch.write(QStringLiteral("both.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("other") });
	scratch.write(QStringLiteral("both.txt"), "theirs\n");
	scratch.commitAll(QStringLiteral("theirs"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });
	scratch.write(QStringLiteral("both.txt"), "ours\n");
	scratch.commitAll(QStringLiteral("ours"));

	scratch.gitMayFail({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("other") });
}

// A rebase of `topic` onto main stopped on its first commit, whose conflict in both.txt is resolved and staged. Another commit follows it.
void makeResolvedRebaseConflict(const ScratchRepository& scratch)
{
	// Continuing commits without the -c arguments the fixture's own commands carry
	scratch.git({ QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("GoodGit tests") });
	scratch.git({ QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tests@goodgit.invalid") });

	scratch.write(QStringLiteral("both.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("topic") });
	scratch.write(QStringLiteral("both.txt"), "topic\n");
	scratch.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-a"), QStringLiteral("-m"), QStringLiteral("Original message"),
		QStringLiteral("--author=Someone Else <else@goodgit.invalid>"), QStringLiteral("--date=2020-01-02T03:04:05+00:00") });
	scratch.write(QStringLiteral("second.txt"), "second\n");
	scratch.commitAll(QStringLiteral("Second commit"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });
	scratch.write(QStringLiteral("both.txt"), "main\n");
	scratch.commitAll(QStringLiteral("main's change"));

	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("topic") });
	scratch.gitMayFail({ QStringLiteral("rebase"), QStringLiteral("--merge"), QStringLiteral("main") });
	scratch.write(QStringLiteral("both.txt"), "resolved\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral("both.txt") });
}

// Stands in for a front end's terminal: runs each program with `editor` as git's, and counts them
struct FakeTerminal
{
	QString editor;
	int programsRun = 0;

	std::expected<int, QString> operator()(const QString& program, const QStringList& arguments, const QString& workDir)
	{
		++programsRun;
		QProcess process;
		auto environment = QProcessEnvironment::systemEnvironment();
		environment.insert(QStringLiteral("GIT_EDITOR"), editor);
		process.setProcessEnvironment(environment);
		process.setWorkingDirectory(workDir);
		process.start(program, arguments);
		if (!process.waitForFinished())
			return std::unexpected(process.errorString());
		return process.exitCode();
	}
};

} // namespace

TEST_CASE("A session continues a rebase in a terminal with its own message and the original author", "[git]")
{
	const ScratchRepository scratch;
	makeResolvedRebaseConflict(scratch);
	// Git's editor takes a line that starts with '#' for a comment by default
	SessionFixture fixture{ scratch, QStringLiteral("#12 Message from the front end") };
	REQUIRE(fixture.session.controls().canContinueOperation);

	FakeTerminal terminal{ .editor = QStringLiteral("true") };
	fixture.session.continueOperationInTerminal(std::ref(terminal));
	fixture.awaitFlowEnd();

	CHECK(terminal.programsRun == 2);
	CHECK(fixture.repository->state().op == RepoOp::None);
	CHECK(fixture.message.text.isEmpty());
	CHECK(fixture.prompts.notices.isEmpty());
	CHECK(scratch.gitOutput({ QStringLiteral("log"), QStringLiteral("-2"), QStringLiteral("--format=%s|%an|%ae|%ad"), QStringLiteral("--date=short") }).trimmed().split(u'\n').back()
		== QStringLiteral("#12 Message from the front end|Someone Else|else@goodgit.invalid|2020-01-02"));
}

TEST_CASE("A session without a message continues a rebase with the message the commit had", "[git]")
{
	const ScratchRepository scratch;
	makeResolvedRebaseConflict(scratch);
	SessionFixture fixture{ scratch };

	FakeTerminal terminal{ .editor = QStringLiteral("true") };
	fixture.session.continueOperationInTerminal(std::ref(terminal));
	fixture.awaitFlowEnd();

	CHECK(terminal.programsRun == 1);
	CHECK(fixture.repository->state().op == RepoOp::None);
	CHECK(scratch.gitOutput({ QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%s|%an"), QStringLiteral("HEAD~1") }).trimmed()
		== QStringLiteral("Original message|Someone Else"));
}

TEST_CASE("A session keeps its message and the rebase stays stopped where the editor fails", "[git]")
{
	const ScratchRepository scratch;
	makeResolvedRebaseConflict(scratch);
	SessionFixture fixture{ scratch, QStringLiteral("Message from the front end") };

	FakeTerminal terminal{ .editor = QStringLiteral("false") };
	fixture.session.continueOperationInTerminal(std::ref(terminal));
	fixture.awaitFlowEnd();

	CHECK(terminal.programsRun == 1);
	CHECK(fixture.repository->state().op == RepoOp::Rebase);
	CHECK(fixture.message.text == QStringLiteral("Message from the front end"));
	CHECK_FALSE(fixture.repository->mutationInFlight());
}

TEST_CASE("Only a rebase stopped before its commit with its whole resolution staged takes a message to continue", "[git]")
{
	const ScratchRepository scratch;
	const auto planTakesMessage = [&scratch] {
		GitRepository repository{ scratch.root() };
		refreshToCompletion(repository); // It finds the git directory, which names the operation
		return requireSuccess(awaitAnswer<ContinuePlan>([&](Vcs::Answer<ContinuePlan> onDone) {
			repository.planContinue(QStringLiteral("message"), std::move(onDone)); })).commit.has_value();
	};
	makeResolvedRebaseConflict(scratch);
	CHECK(planTakesMessage());

	// Git refuses to continue over an unstaged change: the commit must not be made before it does
	scratch.write(QStringLiteral("both.txt"), "resolved, then edited\n");
	CHECK_FALSE(planTakesMessage());

	// Resolved to what the branch already has: no commit is left to make
	scratch.write(QStringLiteral("both.txt"), "main\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral("both.txt") });
	CHECK_FALSE(planTakesMessage());

	// The other rebase backend makes the commit itself
	scratch.git({ QStringLiteral("rebase"), QStringLiteral("--abort") });
	scratch.gitMayFail({ QStringLiteral("rebase"), QStringLiteral("--apply"), QStringLiteral("main") });
	scratch.write(QStringLiteral("both.txt"), "resolved\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral("both.txt") });
	CHECK_FALSE(planTakesMessage());
}

TEST_CASE("A session adds an untracked file and takes it back out with the mutation lock held meanwhile", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("new.txt"), "new\n");

	SessionFixture fixture{ scratch };
	REQUIRE(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("new.txt") });
	CHECK(fixture.rows().front().type == ChangeType::Untracked);
	CHECK(fixture.session.canActOnList());

	fixture.session.addToIndex(fixture.rows());
	CHECK(fixture.session.holdsWrite());
	CHECK_FALSE(fixture.session.canActOnList());
	fixture.awaitFlowEnd();
	CHECK_FALSE(fixture.session.holdsWrite());
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.rows().front().type == ChangeType::Added);

	fixture.session.unAdd(fixture.rows());
	fixture.awaitFlowEnd();
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.rows().front().type == ChangeType::Untracked);
	CHECK(fixture.prompts.notices.isEmpty());
}

TEST_CASE("A session asks before aborting a merge: declined leaves it and accepted ends it", "[git]")
{
	const ScratchRepository scratch;
	makeMergeConflict(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.repository->state().op == RepoOp::Merge);

	fixture.session.abortOperation();
	CHECK(fixture.prompts.questions.size() == 1);
	CHECK_FALSE(fixture.session.holdsWrite());

	fixture.prompts.answer = 0;
	fixture.session.abortOperation();
	fixture.awaitFlowEnd();
	CHECK(fixture.repository->state().op == RepoOp::None);
	CHECK(fixture.rows().empty());
	CHECK(fixture.prompts.notices.isEmpty());
}

TEST_CASE("A session marks a conflicted file resolved and its operation strip stops counting it", "[git]")
{
	const ScratchRepository scratch;
	makeMergeConflict(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.rows().front().type == ChangeType::Conflicted);
	CHECK(fixture.session.strips().operation.endsWith(QStringLiteral("1 file(s) are still conflicted and must be marked resolved first.")));

	scratch.write(QStringLiteral("both.txt"), "resolved\n");
	fixture.session.markResolved(fixture.rows());
	fixture.awaitFlowEnd();

	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.rows().front().type != ChangeType::Conflicted);
	CHECK(fixture.session.strips().operation == QStringLiteral("Merge in progress: all changes must be committed together."));
}

TEST_CASE("A session adds a pattern to the ignore file and the ignored row goes", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("build.log"), "log\n");

	SessionFixture fixture{ scratch };
	REQUIRE(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("build.log") });
	const std::vector<IgnorePattern> patterns = fixture.repository->ignorePatternsFor(QStringLiteral("build.log"), /*isDirectory=*/false);
	REQUIRE_FALSE(patterns.empty());

	fixture.session.addPatternToIgnoreFile(patterns.front());
	fixture.awaitFlowEnd();

	CHECK(pathsOf(fixture.rows()) == QStringList{ QStringLiteral(".gitignore") });
	CHECK(fixture.prompts.notices.isEmpty());
}

TEST_CASE("A session's commit action needs a message in its front end's editor", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("committed.txt"), "changed\n");

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);
	fixture.session.files().setRowChecked(0, true);
	CHECK_FALSE(fixture.session.controls().canCommit);

	fixture.message.text = QStringLiteral("  \n");
	CHECK_FALSE(fixture.session.controls().canCommit);

	fixture.message.text = QStringLiteral("Subject");
	CHECK(fixture.session.controls().canCommit);
}

namespace {

// One commit, a working tree with committed.txt modified, and the identity the backend's own commits need
void makeModifiedFile(const ScratchRepository& scratch)
{
	scratch.git({ QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("GoodGit tests") });
	scratch.git({ QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tests@goodgit.invalid") });
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("committed.txt"), "changed\n");
}

[[nodiscard]] QString headSubject(const ScratchRepository& scratch)
{
	return scratch.refreshed().second.headSubject();
}

} // namespace

TEST_CASE("A session commits the checked rows and clears the message it committed", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);
	fixture.session.files().setRowChecked(0, true);
	fixture.message.text = QStringLiteral("Second");

	fixture.session.commit(/*pushAfterwards=*/false);
	CHECK(fixture.session.holdsWrite());
	fixture.awaitFlowEnd();

	CHECK_FALSE(fixture.session.holdsWrite());
	CHECK(fixture.rows().empty());
	CHECK(fixture.repository->state().headSubject() == QStringLiteral("Second"));
	CHECK(fixture.message.text.isEmpty());
	CHECK(fixture.prompts.questions.isEmpty());
	CHECK(fixture.prompts.notices.isEmpty());
}

TEST_CASE("A session asks before a commit starts tracking a file and commits nothing when declined", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.write(QStringLiteral("new.txt"), "new\n");

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 2);
	fixture.session.files().setAllChecked(true);
	fixture.message.text = QStringLiteral("Second");

	fixture.session.commit(false);

	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Start tracking new files?") });
	CHECK_FALSE(fixture.session.holdsWrite());
	CHECK(headSubject(scratch) == QStringLiteral("initial"));
	CHECK(fixture.message.text == QStringLiteral("Second"));
}

TEST_CASE("A session refuses to commit over an unresolved conflict and says where to resolve it", "[git]")
{
	const ScratchRepository scratch;
	makeMergeConflict(scratch);

	SessionFixture fixture{ scratch };
	fixture.message.text = QStringLiteral("Merge");

	fixture.session.commit(false);

	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Unresolved conflicts") });
	CHECK_FALSE(fixture.session.holdsWrite());
}

TEST_CASE("A session commits on a detached HEAD by checking out the branch that points at it", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.repository->state().detached);
	fixture.session.files().setRowChecked(0, true);
	fixture.message.text = QStringLiteral("Second");

	fixture.session.commit(false);
	fixture.awaitFlowEnd();

	CHECK(scratch.headName() == QStringLiteral("main"));
	CHECK(fixture.repository->state().headSubject() == QStringLiteral("Second"));
	CHECK(fixture.prompts.questions.isEmpty()); // one candidate: nothing to choose
}

TEST_CASE("A session puts a detached HEAD back on its branch", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });

	SessionFixture fixture{ scratch };
	fixture.session.reattachHead();
	fixture.awaitFlowEnd();

	CHECK(scratch.headName() == QStringLiteral("main"));
	CHECK_FALSE(fixture.repository->state().detached);
	CHECK(fixture.prompts.notices.isEmpty());
}

TEST_CASE("A session asks which branch a detached HEAD goes on when several qualify and leaves it detached when declined", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.git({ QStringLiteral("branch"), QStringLiteral("other") });
	scratch.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });

	SessionFixture fixture{ scratch };
	const std::vector<ReattachCandidate> candidates = fixture.repository->state().reattachCandidates;
	REQUIRE(candidates.size() == 2);

	fixture.session.reattachHead(); // declined
	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Not on a branch") });
	CHECK_FALSE(fixture.session.holdsWrite());
	CHECK(scratch.headName() == QStringLiteral("HEAD"));

	// A push that starts while the question is open blocks the answer
	const QObject otherView;
	fixture.prompts.answer = 1;
	fixture.prompts.whileAsked = [&] { fixture.repository->beginPush(&otherView); };
	fixture.session.reattachHead();
	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Repository is busy") });
	CHECK_FALSE(fixture.session.holdsWrite());
	fixture.repository->endPush();
	fixture.prompts.whileAsked = nullptr;

	fixture.session.reattachHead();
	fixture.awaitFlowEnd();
	CHECK(scratch.headName() == candidates[1].branch);
	CHECK_FALSE(fixture.repository->state().detached);
}

TEST_CASE("A session undoes the last commit after asking and hands its message back", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.commitAll(QStringLiteral("Second"));

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().empty());
	fixture.prompts.answer = 0;

	fixture.session.undoLastCommit();
	fixture.awaitFlowEnd(); // the refresh the refusals are decided on
	fixture.awaitFlowEnd(); // the one after the undo

	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Undo the last commit?") });
	CHECK(fixture.repository->state().headSubject() == QStringLiteral("initial"));
	CHECK(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("committed.txt") });
	CHECK(fixture.message.text == QStringLiteral("Second"));
	CHECK_FALSE(fixture.session.holdsWrite());
}

TEST_CASE("A session says why the only commit of a repository cannot be undone", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));

	SessionFixture fixture{ scratch };
	fixture.session.undoLastCommit();
	fixture.awaitFlowEnd();

	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Cannot undo the last commit") });
	CHECK(fixture.prompts.questions.isEmpty());
	CHECK_FALSE(fixture.session.holdsWrite());
	CHECK(headSubject(scratch) == QStringLiteral("initial"));
}

TEST_CASE("A session discards a file's changes only after the question is answered", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.session.canDiscard());

	fixture.session.discard(fixture.rows());
	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Discard changes?") });
	CHECK_FALSE(fixture.session.holdsWrite());

	fixture.prompts.answer = 0;
	fixture.session.discard(fixture.rows());
	fixture.awaitFlowEnd();
	CHECK(fixture.rows().empty());
	CHECK(fixture.prompts.notices.isEmpty());
}

TEST_CASE("A session allows no discard during an operation and does none when called anyway", "[git]")
{
	const ScratchRepository scratch;
	makeMergeConflict(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.repository->state().operationInProgress());
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.session.canActOnList());
	CHECK_FALSE(fixture.session.canDiscard());

	fixture.prompts.answer = 0;
	fixture.session.discard(fixture.rows());
	CHECK(fixture.prompts.questions.isEmpty());
	CHECK_FALSE(fixture.session.holdsWrite());
}

TEST_CASE("A session's row flows do nothing and say so while another view holds the mutation lock", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.write(QStringLiteral("new.txt"), "new\n");

	SessionFixture fixture{ scratch };
	const std::vector<FileEntry> rows = fixture.rows();
	REQUIRE(pathsOf(rows) == QStringList{ QStringLiteral("committed.txt"), QStringLiteral("new.txt") });
	const std::vector<FileEntry> modified{ rows[0] }, untracked{ rows[1] };

	const QObject otherView;
	fixture.repository->beginMutation(&otherView);
	const QString busy = QStringLiteral("Repository is busy");

	fixture.session.addToIndex(untracked);
	CHECK(fixture.prompts.notices == QStringList{ busy });

	fixture.session.deleteToTrash(untracked); // one untracked file: no question comes first
	CHECK(fixture.prompts.notices == QStringList{ busy, busy });
	CHECK(QFile::exists(QDir{ scratch.root() }.filePath(QStringLiteral("new.txt"))));

	fixture.prompts.answer = 0;
	fixture.session.discard(modified);
	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Discard changes?") });
	CHECK(fixture.prompts.notices == QStringList{ busy, busy, busy });

	CHECK(fixture.repository->mutationHeldBy(&otherView));
	CHECK_FALSE(fixture.session.holdsWrite());
	fixture.repository->endMutation();
}

TEST_CASE("A session discards nothing when another view takes the mutation lock while its question is open", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);

	const QObject otherView;
	fixture.prompts.answer = 0;
	fixture.prompts.whileAsked = [&] { fixture.repository->beginMutation(&otherView); };
	fixture.session.discard(fixture.rows());

	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Discard changes?") });
	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Repository is busy") });
	CHECK(fixture.repository->mutationHeldBy(&otherView));
	fixture.repository->endMutation();

	refreshToCompletion(*fixture.repository);
	CHECK(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("committed.txt") }); // still modified
}

TEST_CASE("A lone submodule row discards the changes inside it once its plan is confirmed and allows no second discard meanwhile", "[git]")
{
	const ScratchRepository scratch;
	scratch.addAbsorbedSubmodule(QStringLiteral("sub"));
	scratch.write(QStringLiteral("sub/inside.txt"), "changed\n");
	const auto textInside = [&scratch] {
		QFile file{ QDir{ scratch.root() }.filePath(QStringLiteral("sub/inside.txt")) };
		REQUIRE(file.open(QIODevice::ReadOnly));
		return file.readAll();
	};

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);
	REQUIRE(fixture.rows().front().contentDiscardable());
	CHECK(fixture.session.canDiscard());

	// Declined: the plan is built and the question asked, and nothing is written
	{
		QEventLoop untilAsked;
		QTimer::singleShot(TestTimeoutMs, &untilAsked, &QEventLoop::quit);
		fixture.prompts.whileAsked = [&untilAsked] { untilAsked.quit(); };
		fixture.session.discard(fixture.rows());
		CHECK_FALSE(fixture.session.canDiscard()); // the plan is being built
		CHECK(fixture.prompts.questions.isEmpty());
		untilAsked.exec();
		fixture.prompts.whileAsked = nullptr;
	}
	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Discard changes?") });
	CHECK(fixture.prompts.notices.isEmpty());
	CHECK(fixture.session.canDiscard());
	CHECK_FALSE(fixture.session.holdsWrite());
	CHECK(textInside() == "changed\n");

	fixture.prompts.answer = 0;
	fixture.session.discard(fixture.rows());
	fixture.awaitFlowEnd();
	CHECK(fixture.prompts.questions.size() == 2);
	CHECK(fixture.prompts.notices.isEmpty());
	CHECK(fixture.rows().empty());
	CHECK(textInside() == "inside\n");
}

TEST_CASE("A session leaves a merge as it is when another view takes the mutation lock while its abort question is open", "[git]")
{
	const ScratchRepository scratch;
	makeMergeConflict(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.repository->state().op == RepoOp::Merge);
	REQUIRE(fixture.rows().size() == 1);

	const QObject otherView;
	const QString busy = QStringLiteral("Repository is busy");
	fixture.prompts.answer = 0;
	fixture.prompts.whileAsked = [&] { fixture.repository->beginMutation(&otherView); };
	fixture.session.abortOperation();
	CHECK(fixture.prompts.questions.size() == 1);
	CHECK(fixture.prompts.notices == QStringList{ busy });

	fixture.session.markResolved(fixture.rows());
	CHECK(fixture.prompts.notices == QStringList{ busy, busy });

	CHECK(fixture.repository->mutationHeldBy(&otherView));
	fixture.repository->endMutation();

	refreshToCompletion(*fixture.repository);
	CHECK(fixture.repository->state().op == RepoOp::Merge);
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.rows().front().type == ChangeType::Conflicted);
}

TEST_CASE("A session leaves a merge as it is when a push starts while its abort question is open", "[git]")
{
	const ScratchRepository scratch;
	makeMergeConflict(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.repository->state().op == RepoOp::Merge);

	const QObject otherView;
	fixture.prompts.answer = 0;
	fixture.prompts.whileAsked = [&] { fixture.repository->beginPush(&otherView); };
	fixture.session.abortOperation();
	CHECK(fixture.prompts.questions.size() == 1);
	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Repository is busy") });
	CHECK_FALSE(fixture.session.holdsWrite());
	fixture.repository->endPush();

	refreshToCompletion(*fixture.repository);
	CHECK(fixture.repository->state().op == RepoOp::Merge);
}

TEST_CASE("A session replaces its rows on every refresh and announces the refresh before and after", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.session.files().rowCount() == 1);

	// Each signal with the row count at that moment. The rows' own signals too: a view clears its selection on
	// rowsAboutToChange, which must come before a model over the rows starts its layout change.
	const QObject context;
	QStringList signalsSeen;
	const auto record = [&](const char* name) {
		return [&signalsSeen, &fixture, name] { signalsSeen.push_back(QStringLiteral("%1 %2").arg(QLatin1String(name)).arg(fixture.session.files().rowCount())); };
	};
	QObject::connect(&fixture.session, &CommitSession::rowsAboutToChange, &context, record("rowsAboutToChange"));
	QObject::connect(&fixture.session.files(), &ChangedFiles::rowsAboutToBeReplaced, &context, record("rowsAboutToBeReplaced"));
	QObject::connect(&fixture.session.files(), &ChangedFiles::rowsReplaced, &context, record("rowsReplaced"));
	QObject::connect(&fixture.session, &CommitSession::refreshed, &context, record("refreshed"));

	scratch.write(QStringLiteral("new.txt"), "new\n");
	refreshToCompletion(*fixture.repository);
	CHECK(signalsSeen == QStringList{ QStringLiteral("rowsAboutToChange 1"), QStringLiteral("rowsAboutToBeReplaced 1"),
		QStringLiteral("rowsReplaced 2"), QStringLiteral("refreshed 2") });
	CHECK(fixture.session.files().entryAt(1).path == QStringLiteral("new.txt"));
}

TEST_CASE("A session reports a control change when a check mark or a write lock changes", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.session.files().isChecked(0));

	const QObject context;
	int changes = 0;
	QObject::connect(&fixture.session, &CommitSession::controlsChanged, &context, [&] { ++changes; });

	fixture.session.files().setRowChecked(0, false);
	CHECK(changes == 1);

	const QObject otherView;
	fixture.repository->beginMutation(&otherView);
	CHECK(changes == 2);
	fixture.repository->endMutation();
	CHECK(changes == 3);
}

TEST_CASE("A session's unsent message returns to the next session while HEAD is still the commit it was written on", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	const QString draft = QStringLiteral("Subject\n\nBody");

	{
		SessionFixture closing{ scratch };
		closing.message.text = draft;
		closing.session.saveDraft();
	}
	{
		SessionFixture next{ scratch };
		CHECK(next.message.text == draft);

		next.message.text = QStringLiteral(" \n");
		next.session.saveDraft(); // a blank message removes the stored one
	}
	{
		SessionFixture next{ scratch };
		CHECK(next.message.text.isEmpty());

		next.message.text = draft;
		next.session.saveDraft();
	}
	{
		const SessionFixture typedInto{ scratch, QStringLiteral("typed before the first refresh") };
		CHECK(typedInto.message.text == QStringLiteral("typed before the first refresh"));
	}

	scratch.commitAll(QStringLiteral("another commit"));
	const SessionFixture afterCommit{ scratch };
	CHECK(afterCommit.message.text.isEmpty());
}

TEST_CASE("A session closing with a blank message leaves a draft that another session stored meanwhile", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	const QString draft = QStringLiteral("written in the other front end");

	SessionFixture idle{ scratch };
	{
		SessionFixture other{ scratch };
		other.message.text = draft;
		other.session.saveDraft();
	}
	idle.session.saveDraft();

	const SessionFixture next{ scratch };
	CHECK(next.message.text == draft);
}

TEST_CASE("A session told of an edit stores the message without being closed and stores it again when HEAD moves", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	const QString draft = QStringLiteral("typed and never saved on closing");

	SessionFixture open{ scratch };
	// Whether the draft is stored for the commit HEAD is at now, which is what the next session restores it by
	const auto storedForHead = [&] {
		QSettings settings;
		settings.beginGroup(QLatin1String(Settings::CommitDraftsGroupKey));
		return std::ranges::any_of(settings.childGroups(), [&](const QString& group) {
			return settings.value(group + QLatin1Char('/') + QLatin1String(Settings::CommitDraftMessageKey)).toString() == draft
				&& settings.value(group + QLatin1Char('/') + QLatin1String(Settings::CommitDraftParentShaKey)).toString() == open.repository->state().headSha;
		});
	};
	const auto awaitStoredForHead = [&] {
		QEventLoop loop;
		QTimer poll;
		QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (storedForHead()) loop.quit(); });
		poll.start(50);
		QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
		loop.exec();
		return storedForHead();
	};

	open.message.text = draft;
	open.session.messageEdited();
	CHECK_FALSE(storedForHead());
	REQUIRE(awaitStoredForHead());

	scratch.commitAll(QStringLiteral("made elsewhere"));
	open.refreshRows();
	CHECK_FALSE(storedForHead());
	REQUIRE(awaitStoredForHead());

	const SessionFixture next{ scratch };
	CHECK(next.message.text == draft);
}

TEST_CASE("A changed file's row waits for the working tree's whole diff and then shows its section of it", "[git]")
{
	using Kind = RecordingDisplay::Kind;
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	RowDiffs& diffs = fixture.session.diffs();
	const QObject context;
	QStringList changedPaths;
	QObject::connect(&diffs, &RowDiffs::changeSetRead, &context, [&](const QStringList& paths) { changedPaths = paths; });

	fixture.refreshRows();
	REQUIRE(fixture.rows().size() == 1);
	diffs.showRow(fixture.rows().front());
	REQUIRE_FALSE(fixture.display.shown.empty());
	CHECK(fixture.display.shown.back().kind == Kind::Message);
	CHECK(fixture.display.shown.back().text == QStringLiteral("Loading..."));

	REQUIRE(waitForSignal(&diffs, &RowDiffs::changeSetRead));
	CHECK(changedPaths == QStringList{ QStringLiteral("committed.txt") });
	const RecordingDisplay::Shown& shown = fixture.display.shown.back();
	CHECK(shown.kind == Kind::Section);
	CHECK(shown.item.path == QStringLiteral("committed.txt"));
	CHECK(shown.item.tag == QStringLiteral("HEAD %1 working tree").arg(QChar(0x2192)));
	CHECK_FALSE(shown.item.size.isEmpty());
}

TEST_CASE("A row shown again after a refresh keeps its text up and returns to the line the reader left it on", "[git]")
{
	using Kind = RecordingDisplay::Kind;
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	RowDiffs& diffs = fixture.session.diffs();
	fixture.refreshRows();
	diffs.showRow(fixture.rows().front());
	REQUIRE(waitForSignal(&diffs, &RowDiffs::changeSetRead));
	REQUIRE(fixture.display.shown.back().kind == Kind::Section);

	fixture.display.top = 7; // the reader scrolled
	scratch.write(QStringLiteral("committed.txt"), "changed again\n");
	fixture.refreshRows();
	const size_t shownBeforeTheSet = fixture.display.shown.size();
	diffs.showRow(fixture.rows().front());
	CHECK(fixture.display.shown.size() == shownBeforeTheSet); // no placeholder over the text still up

	REQUIRE(waitForSignal(&diffs, &RowDiffs::changeSetRead));
	CHECK(fixture.display.shown.size() == shownBeforeTheSet + 1);
	CHECK(fixture.display.shown.back().kind == Kind::Section);
	CHECK(fixture.display.top == 7);
}

TEST_CASE("A new file's row shows the file itself or says why it has no text to show", "[git]")
{
	using Kind = RecordingDisplay::Kind;
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("new.txt"), "first\nsecond\n");
	scratch.write(QStringLiteral("empty.txt"), "");
	scratch.write(QStringLiteral("image.bin"), QByteArray{ "\x89PNG\0\0\0\x0d", 8 });

	SessionFixture fixture{ scratch };
	RowDiffs& diffs = fixture.session.diffs();
	const auto untracked = [](const char* path) { return FileEntry{ .path = QLatin1String(path), .type = ChangeType::Untracked }; };

	diffs.showRow(untracked("new.txt"));
	CHECK(fixture.display.shown.back().kind == Kind::FileText);
	CHECK(fixture.display.shown.back().text == QStringLiteral("first\nsecond\n"));
	CHECK(fixture.display.shown.back().item.tag == QStringLiteral("new file"));

	diffs.showRow(untracked("empty.txt"));
	CHECK(fixture.display.shown.back().kind == Kind::Message);
	CHECK(fixture.display.shown.back().text == QStringLiteral("The file is empty."));

	diffs.showRow(untracked("image.bin"));
	CHECK(fixture.display.shown.back().kind == Kind::Message);
	CHECK(fixture.display.shown.back().text.startsWith(QStringLiteral("Binary file (")));

	diffs.showRow(untracked("missing.txt"));
	CHECK(fixture.display.shown.back().kind == Kind::Message);
	CHECK(fixture.display.shown.back().text.startsWith(QStringLiteral("Could not read ")));
}

TEST_CASE("A row with nothing to diff gets a sentence ending in the front end's hint and no row clears the display", "[git]")
{
	using Kind = RecordingDisplay::Kind;
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	RowDiffs& diffs = fixture.session.diffs();

	diffs.showRow(FileEntry{ .path = QStringLiteral("sub"), .isSubmodule = true, .content = SubmoduleContent::DirtyTracked });
	CHECK(fixture.display.shown.back().kind == Kind::Message);
	CHECK(fixture.display.shown.back().item.tag == QStringLiteral("submodule"));
	CHECK(fixture.display.shown.back().text.endsWith(QStringLiteral("\nOPEN HINT.")));

	diffs.showRow(FileEntry{ .path = QStringLiteral("nested"), .type = ChangeType::Untracked, .isUntrackedRepository = true });
	CHECK(fixture.display.shown.back().item.tag == QStringLiteral("repository"));
	CHECK(fixture.display.shown.back().text.endsWith(QStringLiteral("\nOPEN HINT.")));

	diffs.showRow({});
	CHECK(fixture.display.shown.back().kind == Kind::Message);
	CHECK(fixture.display.shown.back().item.path.isEmpty());
	CHECK(fixture.display.shown.back().text.isEmpty());
}

TEST_CASE("A session checks its upstream from its first refresh and its header then says where the branch stands", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	SessionFixture fixture{ local };
	IncomingChecks& incoming = fixture.session.incoming();
	CHECK(incoming.inFlight());
	CHECK(incoming.lastOutcome().outcome == IncomingCheck::Outcome::None);
	CHECK(fixture.session.header().upstream == QStringLiteral("checking origin/main..."));

	const QObject context;
	std::optional<qsizetype> listedCommits;
	QObject::connect(&incoming, &IncomingChecks::finished, &context, [&](const std::expected<std::vector<CommitRecord>, QString>& commits) {
		if (commits)
			listedCommits = qsizetype(commits->size());
	});
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
	CHECK_FALSE(incoming.inFlight());
	CHECK(incoming.lastOutcome().outcome == IncomingCheck::Outcome::Succeeded);
	CHECK(listedCommits == 0);
	CHECK(fixture.session.header().upstream == QStringLiteral("1 to push to origin/main"));
}

TEST_CASE("No incoming check starts on a branch without an upstream", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	CHECK_FALSE(fixture.session.incoming().inFlight());
	CHECK(fixture.session.incoming().lastOutcome().outcome == IncomingCheck::Outcome::None);
}

TEST_CASE("After an incoming check the next one waits to be made due: an activation soon after starts none", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	SessionFixture fixture{ local };
	IncomingChecks& incoming = fixture.session.incoming();
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));

	emit fixture.activity.activated();
	CHECK_FALSE(incoming.inFlight());
	fixture.refreshRows();
	CHECK_FALSE(incoming.inFlight());

	incoming.setDue(); // the user's refresh, or the end of a push
	CHECK_FALSE(incoming.inFlight()); // the refresh starts it
	fixture.refreshRows();
	CHECK(incoming.inFlight());
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
}

TEST_CASE("An activation before a session's first refresh starts no incoming check though another view has read the state", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	SessionFixture first{ local };
	REQUIRE(waitForSignal(&first.session.incoming(), &IncomingChecks::finished));

	// A second view of the same repository object, which no refresh has reached yet
	ScriptedPrompts prompts;
	HeldMessage message;
	RecordingLog log;
	RecordingDisplay display;
	SteadyActivity activity;
	CommitSession second{ first.repository, { .prompts = prompts, .message = message, .pushLog = log, .diffDisplay = display,
		.activity = activity, .hints = {} } };
	const QObject context;
	bool secondDiffRead = false;
	QObject::connect(&second.diffs(), &RowDiffs::changeSetRead, &context, [&] { secondDiffRead = true; });

	emit activity.activated();
	CHECK_FALSE(second.incoming().inFlight());

	first.refreshRows(); // reaches both sessions
	CHECK(second.incoming().inFlight());
	CHECK_FALSE(first.session.incoming().inFlight()); // its own check is not due again

	// Both of the second session's processes end before the scratch directory goes
	REQUIRE(waitForSignal(&second.incoming(), &IncomingChecks::finished));
	if (!secondDiffRead)
		REQUIRE(waitForSignal(&second.diffs(), &RowDiffs::changeSetRead));
}

TEST_CASE("The refresh after a session's push starts an incoming check", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	SessionFixture fixture{ local };
	IncomingChecks& incoming = fixture.session.incoming();
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));

	pushToEnd(fixture.session.push(), PushMode::Branch);
	CHECK_FALSE(incoming.inFlight());
	fixture.awaitFlowEnd(); // the refresh the push ends with
	CHECK(incoming.inFlight());
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
	CHECK(fixture.session.header().upstream == QStringLiteral("in sync with origin/main"));
}

TEST_CASE("The user's incoming check joins the one in flight and starts one when none is", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	SessionFixture fixture{ local };
	IncomingChecks& incoming = fixture.session.incoming();
	const QObject context;
	int finishedChecks = 0;
	QObject::connect(&incoming, &IncomingChecks::finished, &context, [&] { ++finishedChecks; });

	REQUIRE(incoming.inFlight());
	incoming.checkNow();
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
	CHECK(finishedChecks == 1);
	CHECK_FALSE(incoming.inFlight());

	incoming.checkNow();
	CHECK(incoming.inFlight());
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
	CHECK(finishedChecks == 2);
}

TEST_CASE("A failed incoming check is the last outcome with its reason and the header says the check failed", "[git]")
{
	const ScratchRepository upstream, local;
	makeOneCommitAhead(upstream, local);

	SessionFixture fixture{ local };
	IncomingChecks& incoming = fixture.session.incoming();
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
	REQUIRE(incoming.lastOutcome().outcome == IncomingCheck::Outcome::Succeeded);

	local.git({ QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"), upstream.root() + QStringLiteral("-gone") });
	incoming.setDue();
	fixture.refreshRows();
	REQUIRE(waitForSignal(&incoming, &IncomingChecks::finished));
	CHECK(incoming.lastOutcome().outcome == IncomingCheck::Outcome::Failed);
	CHECK_FALSE(incoming.lastOutcome().error.isEmpty());
	CHECK(fixture.session.header().upstream == QStringLiteral("could not check origin/main"));
}

TEST_CASE("A session asks before deleting a tracked file and leaves it when declined", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);

	SessionFixture fixture{ scratch };
	fixture.session.deleteToTrash(fixture.rows());

	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Delete files?") });
	CHECK(QFile::exists(QDir{ scratch.root() }.filePath(QStringLiteral("committed.txt"))));
	CHECK_FALSE(fixture.session.holdsWrite());
	CHECK(fixture.trashAttempts.isEmpty());
}

TEST_CASE("An accepted delete un-adds an added file and then moves every selected file to the trash", "[git]")
{
	const ScratchRepository scratch;
	makeModifiedFile(scratch);
	scratch.write(QStringLiteral("added.txt"), "added\n");
	scratch.git({ QStringLiteral("add"), QStringLiteral("added.txt") });
	scratch.write(QStringLiteral("new.txt"), "new\n");

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 3);
	fixture.prompts.answer = 0;
	fixture.session.deleteToTrash(fixture.rows());
	CHECK(fixture.prompts.questions == QStringList{ QStringLiteral("Delete files?") });
	CHECK(fixture.session.holdsWrite()); // through the un-add
	CHECK(fixture.trashAttempts.isEmpty()); // nothing goes before the un-add has answered
	fixture.awaitFlowEnd();

	CHECK(fixture.trashAttempts == QStringList{ QStringLiteral("new.txt"), QStringLiteral("committed.txt"), QStringLiteral("added.txt") });
	CHECK(scratch.stagedAgainstHead().isEmpty()); // the index no longer lists the added file
	REQUIRE(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("committed.txt") });
	CHECK(fixture.rows().front().type == ChangeType::Deleted);
	CHECK(fixture.prompts.notices.isEmpty());
	CHECK_FALSE(fixture.session.holdsWrite());
}

TEST_CASE("One untracked file goes to the trash without a question", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("new.txt"), "new\n");

	SessionFixture fixture{ scratch };
	fixture.session.deleteToTrash(fixture.rows());
	fixture.awaitFlowEnd();

	CHECK(fixture.prompts.questions.isEmpty());
	CHECK(fixture.trashAttempts == QStringList{ QStringLiteral("new.txt") });
	CHECK(fixture.rows().empty());
}

TEST_CASE("A delete that cannot move a file to the trash says so and leaves the files after it", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("a.txt"), "a\n");
	scratch.write(QStringLiteral("b.txt"), "b\n");

	SessionFixture fixture{ scratch };
	REQUIRE(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("a.txt"), QStringLiteral("b.txt") });
	fixture.untrashable = QStringLiteral("a.txt");
	fixture.prompts.answer = 0;
	fixture.session.deleteToTrash(fixture.rows());
	fixture.awaitFlowEnd();

	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Delete failed") });
	CHECK(fixture.trashAttempts == QStringList{ QStringLiteral("a.txt") });
	CHECK(pathsOf(fixture.rows()) == QStringList{ QStringLiteral("a.txt"), QStringLiteral("b.txt") });
}

TEST_CASE("A session's flow that fails says so and releases the mutation lock", "[git]")
{
	const ScratchRepository scratch;
	scratch.write(QStringLiteral("committed.txt"), "committed\n");
	scratch.commitAll(QStringLiteral("initial"));
	scratch.write(QStringLiteral("new.txt"), "new\n");

	SessionFixture fixture{ scratch };
	REQUIRE(fixture.rows().size() == 1);
	scratch.write(QStringLiteral(".git/index.lock"), ""); // as a crashed git leaves it: nothing can write the index

	fixture.session.addToIndex(fixture.rows());
	CHECK(fixture.session.holdsWrite());
	fixture.awaitFlowEnd();

	CHECK(fixture.prompts.notices == QStringList{ QStringLiteral("Add failed") });
	CHECK_FALSE(fixture.session.holdsWrite());
	REQUIRE(fixture.rows().size() == 1);
	CHECK(fixture.rows().front().type == ChangeType::Untracked);
}
