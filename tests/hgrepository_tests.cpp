#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "hgcommandserver.h"
#include "hgparsers.h"
#include "hgprocess.h"
#include "hgrepository.h"
#include "incomingchecks.h"
#include "refreshscheduler.h"
#include "repositorytestutils.h"
#include "repositorywatcher.h"

DISABLE_COMPILER_WARNINGS
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTimer>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <chrono>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace {

// Every hg fixture lives under one directory for the whole run: a command server keeps its working directory in
// the first repository it served, which Windows then refuses to delete. main() ends the servers before this goes.
[[nodiscard]] const QTemporaryDir& sharedRoot()
{
	static const QTemporaryDir root;
	return root;
}

// The configuration every hg here reads. Not rewritten with the same content: the command servers would restart for it.
void writeUserConfiguration(const QByteArray& content)
{
	QFile file{ sharedRoot().filePath(QStringLiteral("hgrc")) };
	if (file.open(QIODevice::ReadOnly) && file.readAll() == content)
		return;
	file.close();
	writeFile(sharedRoot().path(), QStringLiteral("hgrc"), content);
}

[[nodiscard]] QByteArray userConfiguration(const QByteArray& userName = "GoodGit tests <tests@goodgit.invalid>")
{
	return "[ui]\nusername = " + userName + "\n[subrepos]\ngit:allowed = true\n";
}

// A Mercurial repository built by running hg itself, reading only the configuration written here
class ScratchHgRepository
{
public:
	ScratchHgRepository()
	{
		REQUIRE(sharedRoot().isValid());
		writeUserConfiguration(userConfiguration());
		qputenv("HGRCPATH", sharedRoot().filePath(QStringLiteral("hgrc")).toUtf8());

		useEmptyGitConfig(sharedRoot().filePath(QStringLiteral("empty.gitconfig")));

		static int repositoryCount = 0;
		_root = sharedRoot().filePath(QStringLiteral("repository%1").arg(++repositoryCount));
		REQUIRE(QDir{}.mkpath(_root));
		run(QStringLiteral("hg"), { QStringLiteral("init") });
	}

	[[nodiscard]] const QString& root() const { return _root; }

	void write(const QString& relativePath, const QByteArray& content) const { writeFile(_root, relativePath, content); }

	void remove(const QString& relativePath) const { REQUIRE(QFile::remove(QDir{ _root }.filePath(relativePath))); }

	// Runs in `relativeDirectory` under the root, and must succeed
	void hg(const QStringList& arguments, const QString& relativeDirectory = {}) const { run(QStringLiteral("hg"), arguments, relativeDirectory); }
	// For the commands expected to fail, such as a merge that stops on conflicts
	void hgMayFail(const QStringList& arguments) const { run(QStringLiteral("hg"), arguments, {}, /*mustSucceed=*/false); }
	[[nodiscard]] QString hgOutput(const QStringList& arguments, const QString& relativeDirectory = {}) const
	{
		return run(QStringLiteral("hg"), arguments, relativeDirectory);
	}

	// Those of `paths` the ignore files exclude, sorted; a path need not exist
	[[nodiscard]] QStringList ignoredPaths(const QStringList& paths) const
	{
		const QString verdict = QStringLiteral(" is ignored"); // hg debugignore's line for an excluded path, in native separators
		QStringList ignored;
		for (const QString& line : hgOutput(QStringList{ QStringLiteral("debugignore"), QStringLiteral("--") } + paths).split(QLatin1Char('\n')))
		{
			if (line.endsWith(verdict))
				ignored << QDir::fromNativeSeparators(line.chopped(verdict.size()));
		}
		return ignored;
	}

	void git(const QStringList& arguments, const QString& relativeDirectory = {}) const
	{
		run(QStringLiteral("git"), QStringList{ QStringLiteral("-c"), QStringLiteral("user.name=GoodGit tests"), QStringLiteral("-c"),
			QStringLiteral("user.email=tests@goodgit.invalid") } + arguments, relativeDirectory);
	}

	void commitAll(const QString& message) const
	{
		hg({ QStringLiteral("addremove"), QStringLiteral("-q") });
		hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), message });
	}

	// An hg subrepo at `relativePath` holding one committed inside.txt, recorded by a commit here
	void addSubrepo(const QString& relativePath) const
	{
		write(relativePath + QStringLiteral("/inside.txt"), "inside\n");
		hg({ QStringLiteral("init") }, relativePath);
		hg({ QStringLiteral("addremove"), QStringLiteral("-q") }, relativePath);
		hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("inside") }, relativePath);
		write(QStringLiteral(".hgsub"), (relativePath + QStringLiteral(" = ") + relativePath + QLatin1Char('\n')).toUtf8());
		hg({ QStringLiteral("add"), QStringLiteral("-q"), QStringLiteral(".hgsub") });
		hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("with a subrepo") });
	}

	// One commit made the way the window makes it, over a refreshed repository. Empty on success, else the error.
	[[nodiscard]] QString commitThroughBackend(const QStringList& pathspec, const QStringList& untrackedPaths) const
	{
		HgRepository repository{ _root };
		refreshToCompletion(repository);
		const std::expected<void, QString> result = awaitAnswer<void>([&](Vcs::Answer<void> onDone) {
			repository.commit(QStringLiteral("through the backend"), pathspec, untrackedPaths, std::move(onDone));
		});
		return result ? QString{} : result.error();
	}

	// The backend's rows and state after one refresh, sorted by path
	[[nodiscard]] std::pair<std::vector<FileEntry>, RepoState> refreshed() const
	{
		HgRepository repository{ _root };
		return refreshedRowsAndState(repository);
	}

	// Requires the query to succeed
	[[nodiscard]] QString historyFingerprint() const
	{
		HgRepository repository{ _root };
		return requireSuccess(awaitAnswer<QString>([&](Vcs::Answer<QString> onDone) { repository.historyFingerprint(&repository, std::move(onDone)); }));
	}

private:
	// Returns the merged output
	QString run(const QString& program, const QStringList& arguments, const QString& relativeDirectory = {}, bool mustSucceed = true) const
	{
		const auto [exitCode, output] = runProcess(program, arguments, QDir{ _root }.filePath(relativeDirectory));
		INFO((program + QLatin1Char(' ') + arguments.join(QLatin1Char(' '))).toStdString() + '\n' + output.toStdString());
		REQUIRE(exitCode != -1); // crashed
		if (mustSucceed)
			REQUIRE(exitCode == 0);
		return output;
	}

	QString _root;
};

struct ActiveView final : ViewActivity
{
	bool isActive() const override { return true; }
};

// `local` gets one commit on default, checked out, and one on the branch other, and `upstream` as its default path.
// `upstream` then gets one commit more on default and two more on other.
void makeBothBranchesBehind(const ScratchHgRepository& upstream, const ScratchHgRepository& local, const QByteArray& localConfiguration = {})
{
	const auto commit = [&](const QString& branch, const QString& subject) {
		upstream.write(branch + QStringLiteral(".txt"), subject.toUtf8());
		upstream.commitAll(subject);
	};
	const auto update = [&](const QString& branch) { upstream.hg({ QStringLiteral("update"), QStringLiteral("-q"), branch }); };

	commit(QStringLiteral("default"), QStringLiteral("base"));
	upstream.hg({ QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("other") });
	commit(QStringLiteral("other"), QStringLiteral("other base"));

	local.write(QStringLiteral(".hg/hgrc"), "[paths]\ndefault = " + upstream.root().toUtf8() + '\n' + localConfiguration);
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q") });
	local.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("default") });

	commit(QStringLiteral("other"), QStringLiteral("other one"));
	commit(QStringLiteral("other"), QStringLiteral("other two"));
	update(QStringLiteral("default"));
	commit(QStringLiteral("default"), QStringLiteral("default one"));
}

[[nodiscard]] QStringList incomingSubjects(HgRepository& repository)
{
	QStringList subjects;
	for (const CommitRecord& commit : requireSuccess(awaitAnswer<std::vector<CommitRecord>>(
		[&](Vcs::Answer<std::vector<CommitRecord>> onDone) { repository.checkIncoming(/*interactive=*/false, {}, 10, &repository, std::move(onDone)); })))
	{
		subjects << commit.subject();
	}
	return subjects;
}

// IncomingChecks over a repository behind on two branches, default checked out: see makeBothBranchesBehind().
// Each `hg incoming` run there is counted, and can be held back once it has started.
struct IncomingChecksFixture
{
	IncomingChecksFixture()
	{
		local.write(QStringLiteral(".hg/hook.py"),
			"import os, time\n"
			"def hold(ui, repo, **kwargs):\n"
			"    directory = os.path.dirname(os.path.abspath(__file__))\n"
			"    with open(os.path.join(directory, 'incoming-runs'), 'ab') as runs:\n"
			"        runs.write(b'x')\n"
			"    deadline = time.time() + 60\n"
			"    while os.path.exists(os.path.join(directory, 'incoming-hold')) and time.time() < deadline:\n"
			"        time.sleep(0.01)\n");
		makeBothBranchesBehind(upstream, local, "[hooks]\npre-incoming = python:" + local.root().toUtf8() + "/.hg/hook.py:hold\n");
		QObject::connect(repository.get(), &Repository::refreshed, &checks, &IncomingChecks::refreshTaken);
	}

	void checkOut(const QString& branch) const { local.hg({ QStringLiteral("update"), QStringLiteral("-q"), branch }); }

	void holdIncoming() const { local.write(QStringLiteral(".hg/incoming-hold"), {}); }
	void releaseIncoming() const { local.remove(QStringLiteral(".hg/incoming-hold")); }
	[[nodiscard]] qint64 incomingRuns() const { return QFileInfo{ local.root() + QStringLiteral("/.hg/incoming-runs") }.size(); }

	void awaitIncomingRuns(qint64 count) const
	{
		QEventLoop loop;
		QTimer poll;
		QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
			if (incomingRuns() >= count)
				loop.quit();
		});
		poll.start(10);
		QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
		loop.exec();
		REQUIRE(incomingRuns() == count);
	}

	const ScratchHgRepository upstream, local;
	const std::shared_ptr<HgRepository> repository = std::make_shared<HgRepository>(local.root());
	const ActiveView view;
	IncomingChecks checks{ repository, view };
};

} // namespace

// First of the hg tests: only a pool with no server yet starts servers on the unreadable repository
TEST_CASE("An hg repository hg cannot read fails the root lookup with hg's own message; once fixed it is found and refreshes", "[hg][root]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "content\n");
	const QString requirements = QDir{ scratch.root() }.filePath(QStringLiteral(".hg/requires"));
	QFile requirementsFile{ requirements };
	REQUIRE(requirementsFile.open(QIODevice::ReadOnly));
	const QByteArray readable = requirementsFile.readAll();
	requirementsFile.close();

	scratch.write(QStringLiteral(".hg/requires"), readable + "goodgit-unknown-requirement\n");
	const std::expected<QString, ProcessResult> unreadable = Hg::findRoot(scratch.root());
	REQUIRE_FALSE(unreadable.has_value());
	CHECK(unreadable.error().errorText().contains(QStringLiteral("goodgit-unknown-requirement")));

	scratch.write(QStringLiteral(".hg/requires"), readable);
	const std::expected<QString, ProcessResult> root = Hg::findRoot(scratch.root());
	REQUIRE(root.has_value());
	HgRepository repository{ *root };
	CHECK(describedRows(refreshedRowsAndState(repository).first) == "file.txt: Untracked\n");
}

TEST_CASE("The hg root is found from the root / a folder below it / a path in another letter case; the repository then refreshes", "[hg][root]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("folder/below/file.txt"), "content\n");
	const QString expected = QDir::fromNativeSeparators(scratch.hgOutput({ QStringLiteral("root") }).trimmed());

	CHECK(Hg::findRoot(scratch.root()) == expected);
	CHECK(Hg::findRoot(QDir{ scratch.root() }.filePath(QStringLiteral("folder/below"))) == expected);
#ifdef Q_OS_WIN
	CHECK(Hg::findRoot(scratch.root().toUpper()) == expected);
#endif

	HgRepository repository{ expected };
	CHECK(describedRows(refreshedRowsAndState(repository).first) == "folder/below/file.txt: Untracked\n");
}

TEST_CASE("The hg root of a linked folder is that of the repository the link leads into; a link out of any repository has none", "[hg][root]")
{
	const ScratchHgRepository around, target;
	target.write(QStringLiteral("folder/file.txt"), "content\n");
	const QString outside = sharedRoot().filePath(QStringLiteral("linkedOutside"));
	REQUIRE(QDir{}.mkpath(outside));
	const QString linkInto = QDir{ around.root() }.filePath(QStringLiteral("linkInto"));
	const QString linkOut = QDir{ around.root() }.filePath(QStringLiteral("linkOut"));
	linkDirectory(linkInto, QDir{ target.root() }.filePath(QStringLiteral("folder")));
	linkDirectory(linkOut, outside);

	CHECK(Hg::findRoot(linkInto) == QDir::fromNativeSeparators(target.hgOutput({ QStringLiteral("root") }).trimmed()));
	CHECK_FALSE(Hg::findRoot(linkOut).has_value());
}

TEST_CASE("An hg root lookup while every command server is busy answers without running their commands' callbacks", "[hg][root]")
{
	const ScratchHgRepository scratch;
	const HgRepository repository{ scratch.root() }; // open, so the servers do not retire mid-test
	constexpr int CommandCount = 12; // more than there are servers
	int answered = 0;
	QEventLoop loop;
	for (int i = 0; i < CommandCount; ++i)
	{
		Hg::run(scratch.root(), { QStringLiteral("status") }, &loop, [&](const ProcessResult& result) {
			CHECK(result.ok);
			if (++answered == CommandCount)
				loop.quit();
		});
	}

	CHECK(Hg::findRoot(scratch.root()).has_value());
	CHECK(answered == 0);

	QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
	loop.exec();
	CHECK(answered == CommandCount);
}

TEST_CASE("An hg root lookup outside a repository fails with hg's own message", "[hg][root]")
{
	const ScratchHgRepository scratch;
	const QString outside = sharedRoot().filePath(QStringLiteral("outside"));
	REQUIRE(QDir{}.mkpath(outside));

	const std::expected<QString, ProcessResult> root = Hg::findRoot(outside);
	REQUIRE_FALSE(root.has_value());
	CHECK(root.error().outcome == ProcessOutcome::Exited);
	CHECK(root.error().errorText().contains(QStringLiteral("no repository found")));
}

TEST_CASE("The hg state carries the working directory parent's whole message", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "content\n");
	scratch.commitAll(QStringLiteral("subject\n\nbody line one\nbody line two\n"));

	const RepoState state = scratch.refreshed().second;
	CHECK(state.headMessage == QStringLiteral("subject\n\nbody line one\nbody line two"));
	CHECK(state.headSubject() == QStringLiteral("subject"));
}

TEST_CASE("The hg history fingerprint moves with a bookmark and a commit and stays put otherwise", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "content\n");
	scratch.commitAll(QStringLiteral("base"));

	const QString base = scratch.historyFingerprint();
	CHECK(scratch.historyFingerprint() == base);

	scratch.hg({ QStringLiteral("bookmark"), QStringLiteral("mark") });
	const QString bookmarked = scratch.historyFingerprint();
	CHECK(bookmarked != base);

	scratch.write(QStringLiteral("file.txt"), "changed\n");
	scratch.commitAll(QStringLiteral("second"));
	CHECK(scratch.historyFingerprint() != bookmarked);
}

TEST_CASE("An hg commit adds a head where the parent has a child on the working directory's branch", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));
	scratch.write(QStringLiteral("file.txt"), "second\n");
	scratch.commitAll(QStringLiteral("second"));
	CHECK_FALSE(scratch.refreshed().second.commitAddsHead);

	scratch.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("-r"), QStringLiteral("0") });
	CHECK(scratch.refreshed().second.commitAddsHead);

	// The commit starts the new branch instead
	scratch.hg({ QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("other") });
	CHECK_FALSE(scratch.refreshed().second.commitAddsHead);
}

TEST_CASE("An hg history walk covers every changeset / the working directory's ancestry and its branch's public heads / one bookmark's or named branch's", "[hg]")
{
	using Scope = Repository::LogQuery::Scope;
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));
	scratch.hg({ QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("feat") });
	scratch.write(QStringLiteral("file.txt"), "feat\n");
	scratch.commitAll(QStringLiteral("on feat"));
	scratch.hg({ QStringLiteral("bookmark"), QStringLiteral("-r"), QStringLiteral("1"), QStringLiteral("mark") });
	scratch.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("default") });
	scratch.write(QStringLiteral("file.txt"), "default\n");
	scratch.commitAll(QStringLiteral("on default"));

	HgRepository repository{ scratch.root() };
	const auto subjects = [&](Repository::LogQuery query) { return loggedSubjects(repository, std::move(query)); };

	CHECK(subjects({}).size() == 3);
	CHECK(subjects({ .scope = Scope::CheckedOut }) == QStringList{ QStringLiteral("on default"), QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("feat") }) == QStringList{ QStringLiteral("on feat"), QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("mark") }) == QStringList{ QStringLiteral("on feat"), QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("feat"), .paths = { QStringLiteral("file.txt") }, .followRenames = true })
		== QStringList{ QStringLiteral("on feat"), QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::Tip, .tip = QStringLiteral("feat"), .paths = { QStringLiteral("file.txt") } })
		== QStringList{ QStringLiteral("on feat"), QStringLiteral("base") });

	// The tips: the bookmark, and both named branches at their heads, the working directory's current
	std::vector<BranchTip> tips = requireSuccess(awaitAnswer<std::vector<BranchTip>>(
		[&](Vcs::Answer<std::vector<BranchTip>> onDone) { repository.branchTips(&repository, std::move(onDone)); }));
	std::ranges::sort(tips, {}, &BranchTip::name);
	REQUIRE(tips.size() == 3);
	CHECK(tips[0].name == QStringLiteral("default"));
	CHECK(tips[0].namedBranch);
	CHECK(tips[0].current);
	CHECK(tips[1].name == QStringLiteral("feat"));
	CHECK(tips[1].namedBranch);
	CHECK_FALSE(tips[1].current);
	CHECK(tips[2].name == QStringLiteral("mark"));
	CHECK_FALSE(tips[2].namedBranch);
	CHECK(tips[2].sha == tips[1].sha);

	// The working directory behind the published head of its branch, as after a pull, beside a draft head of its own:
	// the published head is listed, the draft head is not
	scratch.hg({ QStringLiteral("phase"), QStringLiteral("-q"), QStringLiteral("--public"), QStringLiteral("-r"), QStringLiteral("2") });
	scratch.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("-r"), QStringLiteral("0") });
	scratch.write(QStringLiteral("file.txt"), "draft\n");
	scratch.commitAll(QStringLiteral("draft head"));
	scratch.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("-r"), QStringLiteral("0") });
	CHECK(subjects({ .scope = Scope::CheckedOut }) == QStringList{ QStringLiteral("on default"), QStringLiteral("base") });
	// Rename tracing walks the working directory's ancestry alone; a plain path limit keeps the published head
	CHECK(subjects({ .scope = Scope::CheckedOut, .paths = { QStringLiteral("file.txt") }, .followRenames = true }) == QStringList{ QStringLiteral("base") });
	CHECK(subjects({ .scope = Scope::CheckedOut, .paths = { QStringLiteral("file.txt") } }) == QStringList{ QStringLiteral("on default"), QStringLiteral("base") });
}

TEST_CASE("An hg path-limited walk lists the changesets touching any of several files and directories; rename tracing follows one file", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("a.txt"), "a\n");
	scratch.commitAll(QStringLiteral("a"));
	scratch.write(QStringLiteral("dir/b.txt"), "b\n");
	scratch.commitAll(QStringLiteral("b"));
	scratch.write(QStringLiteral("c.txt"), "c\n");
	scratch.commitAll(QStringLiteral("c"));
	scratch.hg({ QStringLiteral("mv"), QStringLiteral("-q"), QStringLiteral("a.txt"), QStringLiteral("renamed.txt") });
	scratch.commitAll(QStringLiteral("rename"));

	HgRepository repository{ scratch.root() };
	const auto subjects = [&](Repository::LogQuery query) { return loggedSubjects(repository, std::move(query)); };

	CHECK(subjects({ .paths = { QStringLiteral("dir") } }) == QStringList{ QStringLiteral("b") });
	CHECK(subjects({ .paths = { QStringLiteral("c.txt"), QStringLiteral("dir") } }) == QStringList{ QStringLiteral("c"), QStringLiteral("b") });
	CHECK(subjects({ .paths = { QStringLiteral("renamed.txt") } }) == QStringList{ QStringLiteral("rename") });
	CHECK(subjects({ .scope = Repository::LogQuery::Scope::CheckedOut, .paths = { QStringLiteral("renamed.txt") }, .followRenames = true })
		== QStringList{ QStringLiteral("rename"), QStringLiteral("a") });

	// Deleted since: -f cannot start from `.`, and the deletion is listed with the rest
	scratch.write(QStringLiteral("renamed.txt"), "edited\n");
	scratch.commitAll(QStringLiteral("edited"));
	scratch.hg({ QStringLiteral("rm"), QStringLiteral("-q"), QStringLiteral("renamed.txt") });
	scratch.commitAll(QStringLiteral("deleted"));
	CHECK(subjects({ .scope = Repository::LogQuery::Scope::CheckedOut, .paths = { QStringLiteral("renamed.txt") }, .followRenames = true })
		== QStringList{ QStringLiteral("deleted"), QStringLiteral("edited"), QStringLiteral("rename"), QStringLiteral("a") });
	CHECK(subjects({ .scope = Repository::LogQuery::Scope::CheckedOut, .paths = { QStringLiteral("never.txt") }, .followRenames = true }).isEmpty());
}

TEST_CASE("An hg checkout updates to a bookmark and activates it; or to a revision leaving no bookmark active", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "one\n");
	scratch.commitAll(QStringLiteral("one"));
	scratch.hg({ QStringLiteral("bookmark"), QStringLiteral("-r"), QStringLiteral("0"), QStringLiteral("side") });
	scratch.write(QStringLiteral("file.txt"), "two\n");
	scratch.commitAll(QStringLiteral("two"));
	scratch.hg({ QStringLiteral("bookmark"), QStringLiteral("work") }); // active, at the tip
	const QString first = scratch.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("0"), QStringLiteral("-T"), QStringLiteral("{node}") }).trimmed();
	const QString second = scratch.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("1"), QStringLiteral("-T"), QStringLiteral("{node}") }).trimmed();

	HgRepository repository{ scratch.root() };
	const auto checkOut = [&](const CheckoutTarget& target) {
		return awaitAnswer<void>([&](Vcs::Answer<void> onDone) { repository.checkOut(target, std::move(onDone)); });
	};
	const auto parentNode = [&] {
		return scratch.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("{node}") }).trimmed();
	};
	const auto activeBookmark = [&] {
		return scratch.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("{activebookmark}") }).trimmed();
	};

	SECTION("a bookmark")
	{
		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::Branch, .branch = QStringLiteral("side"), .sha = first }));
		CHECK(parentNode() == first);
		CHECK(activeBookmark() == QStringLiteral("side"));
	}

	SECTION("a revision")
	{
		requireSuccess(checkOut({ .kind = CheckoutTarget::Kind::Commit, .sha = first }));
		CHECK(parentNode() == first);
		CHECK(activeBookmark().isEmpty());
	}

	SECTION("an uncommitted change the update would overwrite fails it, and nothing moves")
	{
		scratch.write(QStringLiteral("file.txt"), "uncommitted\n");
		CHECK_FALSE(checkOut({ .kind = CheckoutTarget::Kind::Branch, .branch = QStringLiteral("side"), .sha = first }).has_value());
		CHECK(parentNode() == second);
		CHECK(activeBookmark() == QStringLiteral("work"));
	}
}

TEST_CASE("hg status shapes: a move is one renamed row; removed and missing files are both deleted", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("keep.txt"), "keep\n");
	scratch.write(QStringLiteral("old.txt"), "moved\n");
	scratch.write(QStringLiteral("removed.txt"), "removed\n");
	scratch.write(QStringLiteral("missing.txt"), "missing\n");
	scratch.commitAll(QStringLiteral("base"));

	scratch.write(QStringLiteral("keep.txt"), "keep\nmore\n");
	scratch.hg({ QStringLiteral("mv"), QStringLiteral("old.txt"), QStringLiteral("new.txt") });
	scratch.hg({ QStringLiteral("rm"), QStringLiteral("removed.txt") });
	scratch.remove(QStringLiteral("missing.txt"));
	scratch.write(QStringLiteral("untracked.txt"), "new\n");

	const auto [files, state] = scratch.refreshed();

	REQUIRE(pathsOf(files) == QStringList{ QStringLiteral("keep.txt"), QStringLiteral("missing.txt"), QStringLiteral("new.txt"),
		QStringLiteral("removed.txt"), QStringLiteral("untracked.txt") });
	CHECK(files[0].type == ChangeType::Modified);
	REQUIRE(files[0].lineCounts.has_value());
	CHECK(files[0].lineCounts->added == 1);
	CHECK(files[1].type == ChangeType::Deleted);
	CHECK(files[2].type == ChangeType::Renamed);
	CHECK(files[2].oldPath == QStringLiteral("old.txt"));
	CHECK(files[3].type == ChangeType::Deleted);
	CHECK(files[4].type == ChangeType::Untracked);
}

TEST_CASE("hg ignore patterns: a file gets its path / extension / name / parents; a directory gets no extension and no slashes", "[hg]")
{
	const ScratchHgRepository scratch;
	const HgRepository repository{ scratch.root() };

	CHECK(describedPatterns(repository.ignorePatternsFor(QStringLiteral("a/b/c.txt"), /*isDirectory=*/false)) == QStringList{
		QStringLiteral("a/b/c.txt ExactPath"), QStringLiteral("*.txt Extension"), QStringLiteral("c.txt Name"),
		QStringLiteral("a/b Directory"), QStringLiteral("a Directory") });
	CHECK(describedPatterns(repository.ignorePatternsFor(QStringLiteral("a/sub.d"), /*isDirectory=*/true)) == QStringList{
		QStringLiteral("a/sub.d Directory"), QStringLiteral("sub.d Name"), QStringLiteral("a Directory") });
}

TEST_CASE("An hg ignore pattern excludes exactly its file: glob characters / '#' anywhere / directive prefixes / trailing whitespace", "[hg]")
{
	const ScratchHgRepository scratch;
	const HgRepository repository{ scratch.root() };
	const std::vector<IgnoreCase> cases{
		{ QStringLiteral("notes#1.txt"), IgnoreScope::ExactPath, QStringLiteral("notes#1.txt"), QStringLiteral("notes") },
		{ QStringLiteral("c#.txt"), IgnoreScope::Name, QStringLiteral("x/c#.txt"), QStringLiteral("x/c") },
		{ QStringLiteral("a[1].txt"), IgnoreScope::ExactPath, QStringLiteral("a[1].txt"), QStringLiteral("a1.txt") },
		{ QStringLiteral("b{1,2}.txt"), IgnoreScope::ExactPath, QStringLiteral("b{1,2}.txt"), QStringLiteral("b1.txt") },
		{ QStringLiteral("star*.txt"), IgnoreScope::ExactPath, QStringLiteral("star*.txt"), QStringLiteral("starX.txt") },
		{ QStringLiteral("q?.txt"), IgnoreScope::ExactPath, QStringLiteral("q?.txt"), QStringLiteral("qX.txt") },
		{ QStringLiteral("include"), IgnoreScope::Name, QStringLiteral("x/include"), QStringLiteral("x/includes") },
		{ QStringLiteral("trailing "), IgnoreScope::ExactPath, QStringLiteral("trailing "), QStringLiteral("trailing") },
		{ QStringLiteral("tab\t"), IgnoreScope::ExactPath, QStringLiteral("tab\t"), QStringLiteral("tab") },
	};
	scratch.write(QStringLiteral(".hgignore"), ignoreFileFor(repository, cases));

	checkIgnoredExactly(cases, [&](const QStringList& paths) { return scratch.ignoredPaths(paths); });
}

TEST_CASE("A fresh-repository status on a warm hg command server sees an ignore pattern added since its last command", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral(".hgignore"), "syntax: glob\n*.tmp\n");
	scratch.write(QStringLiteral("tracked.txt"), "tracked\n");
	scratch.commitAll(QStringLiteral("base"));
	scratch.write(QStringLiteral("build/output.o"), "built\n");
	// Older than any dirstate write: the first status records them, and no later one rewrites .hg/dirstate
	for (const QString& tracked : { QStringLiteral(".hgignore"), QStringLiteral("tracked.txt") })
	{
		QFile file{ QDir{ scratch.root() }.filePath(tracked) };
		REQUIRE(file.open(QIODevice::ReadWrite));
		REQUIRE(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
	}

	const HgRepository repository{ scratch.root() }; // open, so the server does not retire mid-test
	const Vcs::Tool tool{ Hg::executablePath(), QStringLiteral("hg"), QProcessEnvironment::systemEnvironment(), TextEncoding::Local };
	HgCommandServer server{ tool, scratch.root(), HgServerPool::instance() };
	{
		// The server signals nothing on its hello
		QEventLoop loop;
		QTimer poll;
		QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
			if (server.idle())
				loop.quit();
		});
		poll.start(10);
		QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
		loop.exec();
		REQUIRE(server.idle());
	}

	const auto untrackedPaths = [&](bool freshRepository) {
		const std::vector<CommitFileChange> changes = requireSuccess(awaitAnswer<std::vector<CommitFileChange>>(
			[&](Vcs::Answer<std::vector<CommitFileChange>> onDone) {
				server.execute(new Hg::ServerJob{ tool, scratch.root(), { QStringLiteral("status"), QStringLiteral("-u"), QStringLiteral("-T"),
					QStringLiteral("json") }, nullptr, Vcs::answering(std::move(onDone), &Hg::parseStatus), freshRepository });
			}));
		QStringList paths;
		for (const CommitFileChange& change : changes)
			paths.push_back(change.path);
		return paths;
	};
	REQUIRE(untrackedPaths(false) == QStringList{ QStringLiteral("build/output.o") });
	REQUIRE(untrackedPaths(false) == QStringList{ QStringLiteral("build/output.o") });

	QFile ignoreFile{ QDir{ scratch.root() }.filePath(QStringLiteral(".hgignore")) };
	REQUIRE(ignoreFile.open(QIODevice::ReadOnly));
	const QByteArray ignoreContent = ignoreFile.readAll();
	ignoreFile.close();
	scratch.write(QStringLiteral(".hgignore"), repository.ignoreFileWithPatternAdded(ignoreContent, { QStringLiteral("build"), IgnoreScope::Directory }));

	CHECK(untrackedPaths(true).isEmpty());
}

TEST_CASE("hg merge conflicts are rows including a file modified here and deleted there; that file has no status record", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("both.txt"), "base\n");
	scratch.write(QStringLiteral("deleted-there.txt"), "base\n");
	scratch.commitAll(QStringLiteral("base"));

	scratch.write(QStringLiteral("both.txt"), "theirs\n");
	scratch.hg({ QStringLiteral("rm"), QStringLiteral("deleted-there.txt") });
	scratch.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("theirs") });

	scratch.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("0") });
	scratch.write(QStringLiteral("both.txt"), "ours\n");
	scratch.write(QStringLiteral("deleted-there.txt"), "ours\n");
	scratch.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("ours") });
	// :fail leaves every conflict unresolved instead of prompting or picking a side; hg then exits 1
	scratch.hgMayFail({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("--tool"), QStringLiteral(":fail"), QStringLiteral("1") });

	const auto [files, state] = scratch.refreshed();

	CHECK(state.op == RepoOp::Merge);
	REQUIRE(pathsOf(files) == QStringList{ QStringLiteral("both.txt"), QStringLiteral("deleted-there.txt") });
	CHECK(files[0].type == ChangeType::Conflicted);
	CHECK(files[1].type == ChangeType::Conflicted);
}

TEST_CASE("An hg subrepo gets a row for modified files inside and none for untracked files alone", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.addSubrepo(QStringLiteral("sub"));
	CHECK(HgRepository{ scratch.root() }.nestedRepositoryLocation(QStringLiteral("sub")).kind == VcsKind::Mercurial);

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
		CHECK(files[0].path == QStringLiteral("sub"));
		CHECK(files[0].isSubmodule);
		CHECK_FALSE(files[0].pointerMoved);
		CHECK(files[0].content == SubmoduleContent::DirtyTracked);
	}
}

TEST_CASE("An hg commit of a subrepo row records its pointer and leaves the unknown files inside untracked", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.addSubrepo(QStringLiteral("sub"));
	scratch.write(QStringLiteral("sub/inside.txt"), "changed\n");
	scratch.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("moves the pointer") }, QStringLiteral("sub"));
	scratch.write(QStringLiteral("sub/unknown.txt"), "new\n");

	REQUIRE(scratch.commitThroughBackend({ QStringLiteral("sub") }, {}).isEmpty());

	CHECK(scratch.hgOutput({ QStringLiteral("status") }, QStringLiteral("sub")) == QStringLiteral("? unknown.txt\n"));
	CHECK(scratch.hgOutput({ QStringLiteral("status") }).isEmpty());
	CHECK(describedRows(scratch.refreshed().first) == ""); // the pointer is recorded
}

TEST_CASE("An hg commit records a missing file's removal and keeps a forgotten file removed", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("missing.txt"), "missing\n");
	scratch.write(QStringLiteral("forgotten.txt"), "forgotten\n");
	scratch.commitAll(QStringLiteral("base"));
	scratch.remove(QStringLiteral("missing.txt"));
	scratch.hg({ QStringLiteral("forget"), QStringLiteral("forgotten.txt") });
	scratch.write(QStringLiteral("new.txt"), "new\n");

	REQUIRE(scratch.commitThroughBackend({ QStringLiteral("forgotten.txt"), QStringLiteral("missing.txt"), QStringLiteral("new.txt") },
		{ QStringLiteral("new.txt") }).isEmpty());

	CHECK(scratch.hgOutput({ QStringLiteral("files"), QStringLiteral("-r"), QStringLiteral(".") }) == QStringLiteral("new.txt\n"));
	CHECK(scratch.hgOutput({ QStringLiteral("status") }) == QStringLiteral("? forgotten.txt\n"));
}

TEST_CASE("A failed hg commit leaves the checked untracked files untracked here and in a listed subrepo", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.addSubrepo(QStringLiteral("sub"));
	// hg refuses to commit a pointer while the subrepo has uncommitted changes
	scratch.write(QStringLiteral("sub/inside.txt"), "changed\n");
	scratch.write(QStringLiteral("sub/unknown.txt"), "new\n");
	scratch.write(QStringLiteral("new.txt"), "new\n");

	CHECK_FALSE(scratch.commitThroughBackend({ QStringLiteral("new.txt"), QStringLiteral("sub") }, { QStringLiteral("new.txt") }).isEmpty());

	CHECK(scratch.hgOutput({ QStringLiteral("status") }) == QStringLiteral("? new.txt\n"));
	CHECK(scratch.hgOutput({ QStringLiteral("status") }, QStringLiteral("sub")) == QStringLiteral("M inside.txt\n? unknown.txt\n"));
}

TEST_CASE("A git subrepo inside an hg repository is a git location; its content is read with git", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("gsub/inside.txt"), "inside\n");
	scratch.git({ QStringLiteral("init"), QStringLiteral("-q") }, QStringLiteral("gsub"));
	scratch.git({ QStringLiteral("add"), QStringLiteral("inside.txt") }, QStringLiteral("gsub"));
	scratch.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("inside") }, QStringLiteral("gsub"));
	scratch.write(QStringLiteral(".hgsub"), "gsub = [git]gsub\n");
	scratch.hg({ QStringLiteral("add"), QStringLiteral("-q"), QStringLiteral(".hgsub") });
	scratch.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("with a git subrepo") });

	// No refresh: the history window opens nested repositories from a repository it never refreshes
	CHECK(HgRepository{ scratch.root() }.nestedRepositoryLocation(QStringLiteral("gsub")).kind == VcsKind::Git);

	scratch.write(QStringLiteral("gsub/inside.txt"), "changed\n");
	const auto [files, state] = scratch.refreshed();

	REQUIRE(files.size() == 1);
	CHECK(files[0].path == QStringLiteral("gsub"));
	CHECK(files[0].isSubmodule);
	CHECK(files[0].content == SubmoduleContent::DirtyTracked);
}

TEST_CASE("An hg incoming check counts every incoming changeset and lists the newest first without a refresh", "[hg]")
{
	const ScratchHgRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchHgRepository local;
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q"), QStringLiteral("-u"), upstream.root() });
	local.write(QStringLiteral(".hg/hgrc"), (QStringLiteral("[paths]\ndefault = ") + upstream.root() + QLatin1Char('\n')).toUtf8());

	for (const QString& subject : { QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three") })
	{
		upstream.write(QStringLiteral("file.txt"), subject.toUtf8());
		upstream.commitAll(subject);
	}

	HgRepository repository{ local.root() };
	refreshToCompletion(repository);
	CHECK(repository.state().upstream == QStringLiteral("default"));
	CHECK(repository.state().behind == 0); // nothing checked yet
	const uint64_t generation = repository.refreshGeneration();

	const std::vector<CommitRecord> listed = requireSuccess(awaitAnswer<std::vector<CommitRecord>>(
		[&](Vcs::Answer<std::vector<CommitRecord>> onDone) { repository.checkIncoming(/*interactive=*/false, {}, 2, &repository, std::move(onDone)); }));
	REQUIRE(listed.size() == 2);
	CHECK(listed[0].subject() == QStringLiteral("three"));
	CHECK(listed[1].subject() == QStringLiteral("two"));
	CHECK_FALSE(listed[0].revision.has_value()); // the remote's numbering
	CHECK(repository.state().behind == 3);
	CHECK(repository.refreshGeneration() == generation);

	refreshToCompletion(repository);
	CHECK(repository.state().behind == 3); // carried over: no local ref holds it
}

TEST_CASE("An edited user configuration applies to the next hg command although the command servers run", "[hg]")
{
	const ScratchHgRepository scratch;
	const auto committer = [&](const QByteArray& content) {
		scratch.write(QStringLiteral("file.txt"), content);
		CHECK(scratch.commitThroughBackend({ QStringLiteral("file.txt") }, content == "one" ? QStringList{ QStringLiteral("file.txt") } : QStringList{}).isEmpty());
		return scratch.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("{user}") });
	};

	CHECK(committer("one") == QStringLiteral("GoodGit tests <tests@goodgit.invalid>"));
	writeUserConfiguration(userConfiguration("Another <another@goodgit.invalid>"));
	CHECK(committer("two") == QStringLiteral("Another <another@goodgit.invalid>"));
}

TEST_CASE("An edited user configuration applies while an hg command of another repository runs; that command still answers", "[hg][incoming]")
{
	IncomingChecksFixture other;
	const ScratchHgRepository scratch;
	other.holdIncoming();
	refreshToCompletion(*other.repository);
	other.awaitIncomingRuns(1);

	writeUserConfiguration(userConfiguration("Another <another@goodgit.invalid>"));
	scratch.write(QStringLiteral("file.txt"), "content\n");
	CHECK(scratch.commitThroughBackend({ QStringLiteral("file.txt") }, { QStringLiteral("file.txt") }).isEmpty());
	CHECK(scratch.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("."), QStringLiteral("-T"), QStringLiteral("{user}") })
		== QStringLiteral("Another <another@goodgit.invalid>"));

	REQUIRE(other.checks.inFlight());
	other.releaseIncoming();
	REQUIRE(waitForSignal(&other.checks, &IncomingChecks::finished));
	CHECK(other.checks.lastOutcome().outcome == IncomingCheck::Outcome::Succeeded);
	CHECK(other.repository->state().behind == 1);
}

TEST_CASE("An hg repository runs on the command servers again once a broken configuration is fixed", "[hg]")
{
	const ScratchHgRepository scratch;
	// Every `hg status` here records the process it ran in
	scratch.write(QStringLiteral(".hg/hook.py"),
		"import os\n"
		"def record(ui, repo, **kwargs):\n"
		"    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'status-processes'), 'a') as processes:\n"
		"        processes.write('%d\\n' % os.getpid())\n");
	scratch.write(QStringLiteral(".hg/hgrc"), "[hooks]\npre-status = python:" + scratch.root().toUtf8() + "/.hg/hook.py:record\n");
	const HgRepository repository{ scratch.root() }; // open, so the servers do not retire mid-test

	const auto statusSucceeds = [&] {
		QEventLoop loop;
		QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
		std::optional<bool> ok;
		Hg::run(scratch.root(), { QStringLiteral("status") }, &loop, [&](const ProcessResult& result) {
			ok = result.ok;
			loop.quit();
		});
		loop.exec();
		REQUIRE(ok.has_value());
		return *ok;
	};
	// Commands run one after another share a server; without the servers each has a process of its own
	const auto commandsShareProcesses = [&] {
		constexpr int CommandCount = 8; // more than there are servers
		scratch.write(QStringLiteral(".hg/status-processes"), {});
		for (int i = 0; i < CommandCount; ++i)
			REQUIRE(statusSucceeds());
		QFile file{ QDir{ scratch.root() }.filePath(QStringLiteral(".hg/status-processes")) };
		REQUIRE(file.open(QIODevice::ReadOnly));
		const QList<QByteArray> processes = file.readAll().trimmed().split('\n');
		REQUIRE(processes.size() == CommandCount);
		return std::set<QByteArray>{ processes.begin(), processes.end() }.size() < size_t(CommandCount);
	};
	REQUIRE(commandsShareProcesses());

	writeUserConfiguration("[ui\n");
	CHECK_FALSE(statusSucceeds()); // the server that fails to start
	CHECK_FALSE(statusSucceeds()); // a process of its own
	writeUserConfiguration(userConfiguration());
	CHECK(commandsShareProcesses());
}

TEST_CASE("An hg push goes to default-push and an incoming check to default; without a default path there is nothing to check", "[hg][incoming]")
{
	const ScratchHgRepository scratch;
	const auto refreshedWithPaths = [&](const QByteArray& paths) {
		scratch.write(QStringLiteral(".hg/hgrc"), "[paths]\n" + paths);
		return scratch.refreshed().second;
	};

	const RepoState both = refreshedWithPaths("default = ../pull\ndefault-push = ../push\n");
	CHECK(both.upstream == QStringLiteral("default-push"));
	CHECK(both.incomingSource() == QStringLiteral("default"));

	const RepoState defaultAlone = refreshedWithPaths("default = ../pull\n");
	CHECK(defaultAlone.upstream == QStringLiteral("default"));
	CHECK(defaultAlone.incomingSource() == QStringLiteral("default"));

	const RepoState pushAlone = refreshedWithPaths("default-push = ../push\n");
	CHECK(pushAlone.upstream == QStringLiteral("default-push"));
	CHECK(pushAlone.incomingSource().isEmpty());

	const RepoState none = refreshedWithPaths("");
	CHECK(none.upstream.isEmpty());
	CHECK(none.incomingSource().isEmpty());
}

TEST_CASE("An hg incoming check covers the checked out branch alone; a branch the remote lacks has nothing incoming", "[hg][incoming]")
{
	const ScratchHgRepository upstream, local;
	makeBothBranchesBehind(upstream, local);

	HgRepository repository{ local.root() }; // never refreshed, as a subrepo the incoming dialog checks
	CHECK(incomingSubjects(repository) == QStringList{ QStringLiteral("default one") });
	CHECK(repository.state().behind == 1);

	local.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("other") });
	CHECK(incomingSubjects(repository) == QStringList{ QStringLiteral("other two"), QStringLiteral("other one") });
	CHECK(repository.state().behind == 2);

	local.hg({ QStringLiteral("branch"), QStringLiteral("-q"), QStringLiteral("never pushed") });
	CHECK(incomingSubjects(repository).isEmpty());
	CHECK(repository.state().behind == 0);
}

#ifdef Q_OS_WIN // elsewhere the local encoding is UTF-8, which holds every name
TEST_CASE("An hg incoming check covers a branch whose name the local encoding cannot hold", "[hg][incoming]")
{
	const QString branch = QStringLiteral("枝"), neverPushed = QStringLiteral("葉");
	if (QString::fromLocal8Bit(branch.toLocal8Bit()) == branch)
		WARN("The ANSI codepage here is UTF-8, which holds the name: this run covers nothing more than an ASCII one");
	// As `hg branch` would write it, which cannot be passed the name either
	const auto setBranch = [](const ScratchHgRepository& scratch, const QString& name) { scratch.write(QStringLiteral(".hg/branch"), name.toUtf8()); };
	const auto commit = [](const ScratchHgRepository& scratch, const QString& subject) {
		scratch.write(QStringLiteral("file.txt"), subject.toUtf8());
		scratch.commitAll(subject);
	};

	const ScratchHgRepository upstream, local;
	commit(upstream, QStringLiteral("base"));
	setBranch(upstream, branch);
	commit(upstream, QStringLiteral("branch base"));
	local.write(QStringLiteral(".hg/hgrc"), "[paths]\ndefault = " + upstream.root().toUtf8() + '\n');
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q") });
	local.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("tip") });
	commit(upstream, QStringLiteral("branch one"));
	upstream.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("default") });
	commit(upstream, QStringLiteral("default one"));

	HgRepository repository{ local.root() };
	CHECK(incomingSubjects(repository) == QStringList{ QStringLiteral("branch one") });
	CHECK(repository.state().behindBranch == branch);

	setBranch(local, neverPushed);
	CHECK(incomingSubjects(repository).isEmpty());
	CHECK(repository.state().behindBranch == neverPushed);
}
#endif

TEST_CASE("An hg incoming check that cannot reach the remote fails", "[hg][incoming]")
{
	const ScratchHgRepository local;
	local.write(QStringLiteral(".hg/hgrc"), "[paths]\ndefault = " + sharedRoot().filePath(QStringLiteral("gone")).toUtf8() + '\n');

	HgRepository repository{ local.root() };
	const auto answer = awaitAnswer<std::vector<CommitRecord>>(
		[&](Vcs::Answer<std::vector<CommitRecord>> onDone) { repository.checkIncoming(/*interactive=*/false, {}, 10, &repository, std::move(onDone)); });
	REQUIRE_FALSE(answer.has_value());
	CHECK_FALSE(answer.error().isEmpty());
}

TEST_CASE("Checking out another hg branch voids the last incoming check and starts one", "[hg][incoming]")
{
	IncomingChecksFixture fixture;
	IncomingChecks& checks = fixture.checks;

	refreshToCompletion(*fixture.repository);
	REQUIRE(waitForSignal(&checks, &IncomingChecks::finished));
	CHECK(fixture.repository->state().behind == 1);
	refreshToCompletion(*fixture.repository);
	CHECK_FALSE(checks.inFlight()); // the same branch: nothing new is due

	fixture.checkOut(QStringLiteral("other"));
	refreshToCompletion(*fixture.repository);
	CHECK(checks.lastOutcome().outcome == IncomingCheck::Outcome::None);
	REQUIRE(checks.inFlight());
	REQUIRE(waitForSignal(&checks, &IncomingChecks::finished));
	CHECK(checks.lastOutcome().outcome == IncomingCheck::Outcome::Succeeded);
	CHECK(fixture.repository->state().behind == 2);
}

TEST_CASE("An incoming check started before the refresh that finds another hg branch is the only one", "[hg][incoming]")
{
	IncomingChecksFixture fixture;
	IncomingChecks& checks = fixture.checks;
	refreshToCompletion(*fixture.repository);
	REQUIRE(waitForSignal(&checks, &IncomingChecks::finished));
	fixture.checkOut(QStringLiteral("other"));

	SECTION("The refresh completes first")
	{
		fixture.holdIncoming();
		checks.checkNow();
		fixture.awaitIncomingRuns(2);
		refreshToCompletion(*fixture.repository);
		CHECK(checks.inFlight());
		CHECK(checks.lastOutcome().outcome == IncomingCheck::Outcome::None);
		fixture.releaseIncoming();
		REQUIRE(waitForSignal(&checks, &IncomingChecks::finished));
	}
	SECTION("The check answers first")
	{
		checks.checkNow();
		REQUIRE(waitForSignal(&checks, &IncomingChecks::finished));
		CHECK(checks.lastOutcome().outcome == IncomingCheck::Outcome::None); // the state is still on default
		refreshToCompletion(*fixture.repository);
	}

	CHECK_FALSE(checks.inFlight());
	CHECK(checks.lastOutcome().outcome == IncomingCheck::Outcome::Succeeded);
	CHECK(fixture.repository->state().behind == 2);
	CHECK(fixture.incomingRuns() == 2);
}

TEST_CASE("An incoming check overtaken by a checkout of another hg branch starts over; one overtaken there and back does not", "[hg][incoming]")
{
	IncomingChecksFixture fixture;
	IncomingChecks& checks = fixture.checks;
	fixture.holdIncoming();
	refreshToCompletion(*fixture.repository);
	fixture.awaitIncomingRuns(1);

	fixture.checkOut(QStringLiteral("other"));
	refreshToCompletion(*fixture.repository);
	REQUIRE(checks.inFlight());
	const bool thereAndBack = GENERATE(false, true);
	if (thereAndBack)
	{
		fixture.checkOut(QStringLiteral("default"));
		refreshToCompletion(*fixture.repository);
	}

	int finishedCount = 0;
	QObject::connect(&checks, &IncomingChecks::finished, &checks, [&] { ++finishedCount; });
	fixture.releaseIncoming();
	REQUIRE(waitForSignal(&checks, &IncomingChecks::finished));
	refreshToCompletion(*fixture.repository);
	CHECK_FALSE(checks.inFlight());
	CHECK(finishedCount == 1); // an outdated answer is not reported
	CHECK(checks.lastOutcome().outcome == IncomingCheck::Outcome::Succeeded);
	CHECK(fixture.repository->state().behind == (thereAndBack ? 1 : 2));
	CHECK(fixture.incomingRuns() == (thereAndBack ? 1 : 2));
}

TEST_CASE("An hg one-by-one push steps through the first-parent drafts descending from the public head", "[hg]")
{
	const ScratchHgRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchHgRepository local;
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q"), QStringLiteral("-u"), upstream.root() });
	local.write(QStringLiteral(".hg/hgrc"), (QStringLiteral("[paths]\ndefault = ") + upstream.root() + QLatin1Char('\n')).toUtf8());

	upstream.write(QStringLiteral("upstream.txt"), "upstream\n");
	upstream.commitAll(QStringLiteral("upstream"));

	// Two drafts that only the merge of the pulled head publishes, then the merge and one on top of it
	for (const QString& subject : { QStringLiteral("before 1"), QStringLiteral("before 2") })
	{
		local.write(QStringLiteral("file.txt"), subject.toUtf8());
		local.commitAll(subject);
	}
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q") });
	local.hg({ QStringLiteral("merge"), QStringLiteral("-q") });
	local.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("merge") });
	local.write(QStringLiteral("file.txt"), "after\n");
	local.commitAll(QStringLiteral("after"));

	const auto node = [&](const QString& revision) {
		return local.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), revision, QStringLiteral("-T"), QStringLiteral("{node}") }).trimmed();
	};
	const auto upstreamHeads = [&] {
		return upstream.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("heads(all())"), QStringLiteral("-T"),
			QStringLiteral("{node}\n") }).trimmed();
	};

	HgRepository repository{ local.root() };
	refreshToCompletion(repository);
	CHECK(repository.state().ahead == 4);

	const std::vector<PushStep> steps = requireSuccess(awaitAnswer<std::vector<PushStep>>(
		[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::OneByOne, {}, std::move(onDone)); }));
	REQUIRE(steps.size() == 2);
	CHECK(steps[0].commit == node(QStringLiteral(".^")));
	CHECK(steps[1].commit == node(QStringLiteral(".")));

	runPushStepToSuccess(repository, steps[0]);
	CHECK(upstreamHeads() == steps[0].commit);
	runPushStepToSuccess(repository, steps[1]);
	CHECK(upstreamHeads() == steps[1].commit);

	refreshToCompletion(repository);
	CHECK(repository.state().ahead == 0);

	const std::expected<std::vector<PushStep>, QString> nothingLeft = awaitAnswer<std::vector<PushStep>>(
		[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::OneByOne, {}, std::move(onDone)); });
	CHECK_FALSE(nothingLeft.has_value());
}

TEST_CASE("An hg push up to a changeset publishes it and its ancestors; one it cannot push alone is refused with the reason", "[hg]")
{
	const ScratchHgRepository upstream;
	upstream.write(QStringLiteral("file.txt"), "base\n");
	upstream.commitAll(QStringLiteral("base"));

	const ScratchHgRepository local;
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q"), QStringLiteral("-u"), upstream.root() });
	local.write(QStringLiteral(".hg/hgrc"), (QStringLiteral("[paths]\ndefault = ") + upstream.root() + QLatin1Char('\n')).toUtf8());

	upstream.write(QStringLiteral("upstream.txt"), "upstream\n");
	upstream.commitAll(QStringLiteral("upstream"));

	const auto node = [&](const QString& revision) {
		return local.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), revision, QStringLiteral("-T"), QStringLiteral("{node}") }).trimmed();
	};

	// A draft on a head of its own, then one only the merge of the pulled head publishes, the merge, and one on top of it
	local.write(QStringLiteral("side.txt"), "side\n");
	local.commitAll(QStringLiteral("side"));
	const QString side = node(QStringLiteral("."));
	local.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("-r"), QStringLiteral("0") });
	local.write(QStringLiteral("file.txt"), "before\n");
	local.commitAll(QStringLiteral("before"));
	local.hg({ QStringLiteral("pull"), QStringLiteral("-q") });
	local.hg({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("-r"), QStringLiteral("public() and head()") });
	local.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("merge") });
	local.write(QStringLiteral("file.txt"), "after\n");
	local.commitAll(QStringLiteral("after"));

	// Never refreshed: the plan reads nothing from the state
	HgRepository repository{ local.root() };
	const auto planUpTo = [&](const QString& commit) {
		return awaitAnswer<std::vector<PushStep>>(
			[&](Vcs::Answer<std::vector<PushStep>> onDone) { repository.planPush(PushMode::UpTo, commit, std::move(onDone)); });
	};

	// The refusals first: they leave the repository as it is, and the push below changes it
	const std::expected<std::vector<PushStep>, QString> beforeMerge = planUpTo(node(QStringLiteral(".^^")));
	REQUIRE_FALSE(beforeMerge.has_value());
	CHECK(beforeMerge.error().contains(QLatin1String("first-parent line")));

	const std::expected<std::vector<PushStep>, QString> notAnAncestor = planUpTo(side);
	REQUIRE_FALSE(notAnAncestor.has_value());
	CHECK(notAnAncestor.error().contains(QLatin1String("not an ancestor")));

	const QString merge = node(QStringLiteral(".^"));
	const std::vector<PushStep> steps = requireSuccess(planUpTo(merge));
	REQUIRE(steps.size() == 1);
	CHECK(steps[0].commit == merge);

	runPushStepToSuccess(repository, steps[0]);
	CHECK(upstream.hgOutput({ QStringLiteral("log"), QStringLiteral("-r"), QStringLiteral("heads(all())"), QStringLiteral("-T"),
		QStringLiteral("{node}\n") }).trimmed() == merge);

	const std::expected<std::vector<PushStep>, QString> pushedAlready = planUpTo(merge);
	REQUIRE_FALSE(pushedAlready.has_value());
	CHECK(pushedAlready.error().contains(QLatin1String("public already")));
}

TEST_CASE("The hg watched roots are the working tree and .hg plus a share's source .hg directory; its caches are noise", "[hg]")
{
	const ScratchHgRepository source;
	source.write(QStringLiteral("file.txt"), "x\n");
	source.commitAll(QStringLiteral("initial"));

	SECTION("a repository")
	{
		HgRepository repository{ source.root() };
		const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
		REQUIRE(roots.size() == 2);
		CHECK(roots[1].scope == ChangeScope::StateDirectory);
		requireSameDirectories({ roots[0].path, roots[1].path }, { source.root(), QDir{ source.root() }.filePath(QStringLiteral(".hg")) });

		CHECK(repository.changeScope(roots[0], u"file.txt") == ChangeScope::WorkingTree);
		CHECK(repository.changeScope(roots[0], u".hg/dirstate") == ChangeScope::StateDirectory);
		CHECK_FALSE(repository.changeScope(roots[0], u".hg/cache/branch2-served"));
		CHECK_FALSE(repository.changeScope(roots[0], u"gitsub/.git/objects/ab/cdef"));
	}

	SECTION("a share")
	{
		const QString share = source.root() + QStringLiteral("-share");
		source.hg({ QStringLiteral("--config"), QStringLiteral("extensions.share="), QStringLiteral("share"), QStringLiteral("-q"), source.root(), share });

		HgRepository repository{ share };
		const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
		REQUIRE(roots.size() == 3);
		CHECK(roots[2].scope == ChangeScope::StateDirectory);
		requireSameDirectories({ roots[0].path, roots[1].path, roots[2].path },
			{ share, QDir{ share }.filePath(QStringLiteral(".hg")), QDir{ source.root() }.filePath(QStringLiteral(".hg")) });

		CHECK(repository.changeScope(roots[2], u"store/phaseroots") == ChangeScope::StateDirectory);
		CHECK_FALSE(repository.changeScope(roots[2], u"cache/branch2-served"));
	}

	SECTION("a share whose source is in its own tree")
	{
		const QString share = source.root() + QStringLiteral("-around");
		source.hg({ QStringLiteral("--config"), QStringLiteral("extensions.share="), QStringLiteral("share"), QStringLiteral("-q"), source.root(), share });
		REQUIRE(QDir{}.rename(source.root(), share + QStringLiteral("/source")));
		writeFile(share, QStringLiteral(".hg/sharedpath"), (share + QStringLiteral("/source/.hg")).toUtf8());

		HgRepository repository{ share };
		const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
		REQUIRE(roots.size() == 3);
		// Through the tree's watch, which covers it
		CHECK(repository.changeScope(roots[0], u"source/.hg/store/phaseroots") == ChangeScope::StateDirectory);
		CHECK_FALSE(repository.changeScope(roots[0], u"source/.hg/cache/branch2-served"));
		CHECK(repository.changeScope(roots[0], u"source/file.txt") == ChangeScope::WorkingTree);
	}

	SECTION("what changes them")
	{
		HgRepository repository{ source.root() };
		const std::vector<WatchedRoot> roots = requireWatchedRoots(repository);
		CHECK(repository.mayChangeWatchedRoots(roots[0], u".hg"));
		CHECK(repository.mayChangeWatchedRoots(roots[0], u".hg/sharedpath"));
		CHECK(repository.mayChangeWatchedRoots(roots[1], u"sharedpath"));
		CHECK_FALSE(repository.mayChangeWatchedRoots(roots[0], u".hg/dirstate"));
		CHECK_FALSE(repository.mayChangeWatchedRoots(roots[0], u"sharedpath"));
	}
}

TEST_CASE("Repeated hg refreshes stop reporting changes once the dirstate is up to date", "[hg][watcher]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "one\n");
	scratch.commitAll(QStringLiteral("initial"));

	HgRepository repository{ scratch.root() };
	const std::unique_ptr<ChangeSubscription> subscription = repository.subscribeToChanges({ ChangeScope::WorkingTree, ChangeScope::StateDirectory });
	REQUIRE(waitForSignal(subscription.get(), &ChangeSubscription::ready));

	// Every status rewrites the dirstate, a change, until the committed file's mtime is old enough for hg to trust.
	// Settling between the refreshes gives it that time.
	bool reported = true;
	for (int refresh = 0; refresh < 10 && reported; ++refresh)
	{
		settle(*subscription);
		reported = refreshReportsChange(repository, *subscription);
	}
	CHECK_FALSE(reported);
}

#ifdef Q_OS_WIN

namespace {

// Replaces .hg/dirstate by an identical file the way hg does on Windows: the new file is written under another name, the old
// one is deleted, and the new one is renamed into place (hg.md)
class DirstateReplacement
{
public:
	// Starts the replacement: the file is gone when this returns
	explicit DirstateReplacement(const QString& repositoryPath) :
		_path{ QDir{ repositoryPath }.filePath(QStringLiteral(".hg/dirstate")) }
	{
		QFile old{ _path };
		REQUIRE(old.open(QIODevice::ReadOnly));
		QFile replacement{ _newPath };
		REQUIRE(replacement.open(QIODevice::WriteOnly)); // not QFile::copy(), which would keep the old write time
		replacement.write(old.readAll());
		replacement.close();
		old.close();
		REQUIRE(old.remove());
		_removedAt = std::chrono::steady_clock::now();
	}

	// Ends the replacement on another thread, once the file has been gone for `gap`. The future holds how long it was gone, and
	// must be destroyed before this object.
	// Neither a timer nor a sleep: on Windows both can be 16 ms late.
	[[nodiscard]] std::future<std::chrono::milliseconds> finishAfter(std::chrono::milliseconds gap) const
	{
		return std::async(std::launch::async, [this, gap] {
			while (std::chrono::steady_clock::now() - _removedAt < gap) {}
			QFile::rename(_newPath, _path); // Not checked: Catch2's assertions are for the main thread
			return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - _removedAt);
		});
	}

private:
	const QString _path;
	const QString _newPath = _path + QStringLiteral(".new");
	std::chrono::steady_clock::time_point _removedAt;
};

} // namespace

TEST_CASE("An hg refresh during which the dirstate is replaced still reads the state right", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "one\n");
	scratch.addSubrepo(QStringLiteral("sub"));
	scratch.commitAll(QStringLiteral("with a file"));

	HgRepository repository{ scratch.root() };
	refreshToCompletion(repository);
	const QString head = repository.state().headSha;
	REQUIRE_FALSE(head.isEmpty());
	REQUIRE(repository.files().empty());

	const char* replacedIn = GENERATE("", "sub");
	INFO("replaced in: '" << replacedIn << "'");

	// Several times: whether a query reads the dirstate within the gap is a matter of timing
	for (int i = 0; i < 5; ++i)
	{
		QEventLoop loop;
		bool done = false;
		repository.refresh([&] {
			done = true;
			loop.quit();
		});
		const DirstateReplacement replacement{ QDir{ scratch.root() }.filePath(QLatin1String{ replacedIn }) };
		std::future<std::chrono::milliseconds> gap = replacement.finishAfter(std::chrono::milliseconds{ 5 });
		QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
		loop.exec();
		REQUIRE(done);
		// The real gap is far shorter than a round of queries. One that lasted longer, on a loaded machine, can reach into the repeat.
		const bool endedDuringRefresh = gap.wait_for(std::chrono::seconds{ 0 }) == std::future_status::ready;
		if (gap.get() > std::chrono::milliseconds{ 7 } || !endedDuringRefresh)
			continue;
		CHECK(repository.state().headSha == head);
		CHECK(describedRows(repository.files()) == "");
	}
}

TEST_CASE("The hg head probe waits out a replacement of the dirstate", "[hg]")
{
	const ScratchHgRepository scratch;
	scratch.write(QStringLiteral("file.txt"), "one\n");
	scratch.commitAll(QStringLiteral("initial"));
	const HgRepository repository{ scratch.root() };
	const QString head = repository.probeHeadSha();
	REQUIRE(head.size() == 40);

	scratch.write(QStringLiteral(".hg/wlock"), "held by the replacing process");
	const DirstateReplacement replacement{ scratch.root() };
	const std::future<std::chrono::milliseconds> gap = replacement.finishAfter(std::chrono::milliseconds{ 1 });
	CHECK(repository.probeHeadSha() == head);
}

#endif

namespace {

// `whileAsking` runs once the plan's queries are started
[[nodiscard]] SubmoduleDiscardPlan discardPlanOf(const HgRepository& repository, const QString& subrepo, const std::function<void()>& whileAsking = {})
{
	QEventLoop loop;
	std::optional<SubmoduleDiscardPlan> plan;
	repository.submoduleDiscardPlan(subrepo, &loop, [&](SubmoduleDiscardPlan answer) {
		plan = std::move(answer);
		loop.quit();
	});
	if (whileAsking)
		whileAsking();
	QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
	loop.exec();
	REQUIRE(plan.has_value());
	return *std::move(plan);
}

} // namespace

TEST_CASE("Discarding an hg subrepo's changes is planned for a modified file and refused during an uncommitted merge", "[hg]")
{
	const QString sub = QStringLiteral("sub");
	const ScratchHgRepository scratch;
	scratch.addSubrepo(sub);
	const HgRepository repository{ scratch.root() };

	SECTION("a modified file")
	{
		scratch.write(QStringLiteral("sub/inside.txt"), "changed\n");
		const SubmoduleDiscardPlan plan = discardPlanOf(repository, sub);
		CHECK(plan.refusal == "");
		CHECK(plan.restored == QStringList{ QStringLiteral("inside.txt") });
	}

	SECTION("a merge without conflicts")
	{
		const auto commitFile = [&](const QString& name) {
			scratch.write(QStringLiteral("sub/") + name, "text\n");
			scratch.hg({ QStringLiteral("add"), name }, sub);
			scratch.hg({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), name }, sub);
		};
		commitFile(QStringLiteral("one.txt"));
		scratch.hg({ QStringLiteral("update"), QStringLiteral("-q"), QStringLiteral("0") }, sub);
		commitFile(QStringLiteral("other.txt"));
		scratch.hg({ QStringLiteral("merge"), QStringLiteral("-q"), QStringLiteral("1") }, sub);
		REQUIRE_FALSE(QFileInfo::exists(QDir{ scratch.root() }.filePath(QStringLiteral("sub/.hg/merge")))); // it would refuse before any query

		CHECK(discardPlanOf(repository, sub).refusal.contains(QStringLiteral("merge")));
#ifdef Q_OS_WIN
		// The first query rewriting the dirstate must not hide the merge from the second
		for (int i = 0; i < 5; ++i)
		{
			std::optional<DirstateReplacement> replacement;
			std::future<std::chrono::milliseconds> gap;
			const SubmoduleDiscardPlan plan = discardPlanOf(repository, sub, [&] {
				replacement.emplace(QDir{ scratch.root() }.filePath(sub));
				gap = replacement->finishAfter(std::chrono::milliseconds{ 2 });
			});
			CHECK(plan.refusal.contains(QStringLiteral("merge")));
		}
#endif
	}
}
