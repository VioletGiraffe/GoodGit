// The terminal UI, driven as a user drives it: the ggterm built beside the tests runs in a pseudo-terminal
// (terminal-ui-support's test harness), takes keys, and the tests read the screen it draws.

#include "repositorytestutils.h"

#include "settings.h"

#include "cterminalsession.h"
#include "qtcore_helpers/displayformatting.hpp"
#include "terminalinput.h"

DISABLE_COMPILER_WARNINGS
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcessEnvironment>
#include <QSettings>
#include <QTemporaryDir>
RESTORE_COMPILER_WARNINGS

#include <functional>
#include <optional>
#include <string_view>

using namespace std::string_view_literals;
namespace Keys = TerminalKeys;
namespace Mouse = TerminalMouse;

namespace {

// Wide enough for the two-column layout
constexpr int wideScreenRows = 30, wideScreenColumns = 120;
constexpr int wideScreenDivider = 59; // The column of the line between the list and the diff

// tests.pro builds ggterm into the repository's bin/<configuration>, and the tests into tests/bin/<configuration>
[[nodiscard]] QString ggtermPath()
{
	const QString testsDirectory = QCoreApplication::applicationDirPath();
	QString path = QDir::cleanPath(testsDirectory + QStringLiteral("/../../../bin/") + QDir{ testsDirectory }.dirName() + QStringLiteral("/ggterm"));
#ifdef _WIN32
	path += QStringLiteral(".exe");
#endif
	return path;
}

// A git repository with one commit, in a temporary directory that also holds the terminal UI's settings.
// Neither the fixture's commands nor ggterm read the machine's global or system git config.
class TerminalUiRepository
{
public:
	TerminalUiRepository()
	{
		REQUIRE(_directory.isValid());
		useEmptyGitConfig(_directory.filePath(QStringLiteral("empty.gitconfig")));
		REQUIRE(QDir{}.mkpath(root()));
		REQUIRE(QDir{}.mkpath(settingsDirectory()));

		git({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("main") });
		git({ QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("GoodGit tests") });
		git({ QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tests@goodgit.invalid") });
		write(QStringLiteral("tracked.txt"), "one\n");
		git({ QStringLiteral("add"), QStringLiteral("-A") });
		git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("First commit") });
	}

	[[nodiscard]] QString root() const { return _directory.filePath(QStringLiteral("repository")); }
	[[nodiscard]] QString settingsDirectory() const { return _directory.filePath(QStringLiteral("settings")); }

	// The file ggterm keeps its settings in
	[[nodiscard]] QSettings settings() const { return QSettings{ settingsDirectory() + QStringLiteral("/GoodGit/GoodGit.ini"), QSettings::IniFormat }; }

	void write(const QString& relativePath, const QByteArray& content) const { writeFile(root(), relativePath, content); }

	[[nodiscard]] QByteArray contentOf(const QString& relativePath) const
	{
		QFile file{ QDir{ root() }.filePath(relativePath) };
		REQUIRE(file.open(QIODevice::ReadOnly));
		return file.readAll();
	}

	// Must succeed; returns the output
	QString git(const QStringList& arguments) const
	{
		const auto [exitCode, output] = runProcess(QStringLiteral("git"), arguments, root());
		INFO(output.toStdString());
		REQUIRE(exitCode == 0);
		return output;
	}

	// ggterm on this repository, with its settings in the fixture's own directory
	[[nodiscard]] CTerminalSession::Program program(const QString& workingDirectory = {}, const QStringList& moreArguments = {}) const
	{
		CTerminalSession::Program program;
		program.path = ggtermPath();
		program.arguments = QStringList{ QStringLiteral("--settings-dir"), settingsDirectory() } + moreArguments;
		program.workingDir = workingDirectory.isEmpty() ? root() : workingDirectory;
		program.environment = QProcessEnvironment::systemEnvironment(); // With the empty git config the constructor set
		program.environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
		// ncurses draws no character outside ASCII without a UTF-8 locale
#ifdef __APPLE__
		program.environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("en_US.UTF-8"));
#elif !defined _WIN32
		program.environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
#endif
		return program;
	}

private:
	QTemporaryDir _directory;
};

// Fails, showing the screen as it is by then, unless the condition comes to hold in time
void requireOnScreen(CTerminalSession& session, const std::function<bool(const CTerminalScreen&)>& condition)
{
	if (!session.waitFor(condition))
		FAIL("The screen stayed:\n" << session.screen().text().toStdString());
}

void requireText(CTerminalSession& session, const QString& text)
{
	INFO("Waiting for: " << text.toStdString());
	requireOnScreen(session, [&text](const CTerminalScreen& screen) { return screen.contains(text); });
}

void requireTextGone(CTerminalSession& session, const QString& text)
{
	INFO("Waiting for the end of: " << text.toStdString());
	requireOnScreen(session, [&text](const CTerminalScreen& screen) { return !screen.contains(text); });
}

// The changed files' row for `path` without the pane's left border: it starts with the row's check box. Empty when the list shows none.
[[nodiscard]] QString listRowOf(const CTerminalScreen& screen, const QString& path)
{
	for (int row = 0; row < screen.rows(); ++row)
	{
		const QString rowInPane = screen.row(row).sliced(1);
		if (rowInPane.startsWith(u'[') && rowInPane.contains(path))
			return rowInPane;
	}
	return {};
}

// The border around the focused pane is a double line, also between the texts of its title: here every title is on a single one
[[nodiscard]] QString withSingleLines(QString text)
{
	return text.replace(u'═', u'─');
}

// The row with the title of the pane whose border starts in this column; -1 when there is none
[[nodiscard]] int titleRowOf(const CTerminalScreen& screen, const QString& paneName, const int column = 0)
{
	for (int row = 0; row < screen.rows(); ++row)
	{
		if (withSingleLines(screen.row(row)).sliced(column + 1).startsWith(QStringLiteral("─ ") + paneName + u' '))
			return row;
	}
	return -1;
}

[[nodiscard]] bool showsTitle(const CTerminalScreen& screen, const QString& paneName, const QString& detail)
{
	return withSingleLines(screen.text()).contains(QStringLiteral("─ %1 ─ %2").arg(paneName, detail));
}

void requireTitle(CTerminalSession& session, const QString& paneName, const QString& detail)
{
	INFO("Waiting for the title: " << paneName.toStdString() << ", " << detail.toStdString());
	requireOnScreen(session, [&](const CTerminalScreen& screen) { return showsTitle(screen, paneName, detail); });
}

// Esc from the message editor, which has the focus at first, then waits for the list's double outline:
// an Esc and the key after it can arrive together, as Alt on that key.
void focusList(CTerminalSession& session)
{
	session.send(Keys::Escape);
	INFO("Waiting for the outline around the list");
	requireOnScreen(session, [](const CTerminalScreen& screen) {
		const int titleRow = titleRowOf(screen, QStringLiteral("Changes"));
		return titleRow >= 0 && screen.row(titleRow).startsWith(u'╔');
	});
}

// Tab from the list, then waits for a visible cursor in the editor's first row: a hidden one can be there before the Tab arrives.
// Text sent in the same burst as the Tab would arrive with it as one paste, in the list.
void focusMessageEditor(CTerminalSession& session, const int titleRows = 1)
{
	session.send(Keys::Tab);
	INFO("Waiting for the cursor in the message editor");
	requireOnScreen(session, [titleRows](const CTerminalScreen& screen) {
		const int titleRow = titleRowOf(screen, QStringLiteral("Message"));
		return titleRow >= 0 && screen.cursorVisible() && screen.cursorRow() == titleRow + titleRows;
	});
}

// The screen row of the list's row for `path`
[[nodiscard]] int requireListRow(CTerminalSession& session, const QString& path)
{
	int listRow = -1;
	INFO("Waiting for the row of: " << path.toStdString());
	requireOnScreen(session, [&](const CTerminalScreen& screen) {
		for (int row = 0; row < screen.rows() && listRow < 0; ++row)
		{
			if (screen.row(row).left(wideScreenDivider).contains(path))
				listRow = row;
		}
		return listRow >= 0;
	});
	return listRow;
}

// Puts the focus in the list and its cursor on the row for `path`, which must not be the cursor's row already.
// Waits for the row's title over the diff: a key sent before the click is handled would overtake it (terminalinput.h).
// The diff's text does not show that: on a half-drawn screen, lines of an earlier diff can still be there.
void clickListRow(CTerminalSession& session, const QString& path)
{
	REQUIRE(!showsTitle(session.screen(), QStringLiteral("Diff"), path));
	session.send(Mouse::leftClick(20, requireListRow(session, path)));
	requireTitle(session, QStringLiteral("Diff"), path);
}

// Exits through the menu's key, so that no child process is left running in the fixture's directory
void exitTerminalUi(CTerminalSession& session)
{
	session.send(Keys::alt('x'));
	const std::optional<int> exitCode = session.waitForExit();
	if (exitCode != 0)
		FAIL("ggterm did not exit with 0. The screen:\n" << session.screen().text().toStdString());
}

} // namespace

TEST_CASE("Terminal UI: lists the changed files with the diff of the first and commits the checked ones", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "one\ntwo\n");
	repository.write(QStringLiteral("new.txt"), "new\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 2 checked"));
	CHECK(listRowOf(session.screen(), QStringLiteral("tracked.txt")).startsWith(QStringLiteral("[x] Modified")));
	CHECK(listRowOf(session.screen(), QStringLiteral("new.txt")).startsWith(QStringLiteral("[ ] Untracked")));
	// The cursor starts on the first row, and the diff pane shows that row's diff
	requireText(session, QStringLiteral("+two"));
	CHECK(session.screen().row(1).contains(QStringLiteral("main")));

	session.typeText(QStringLiteral("Second commit")); // The message editor has the focus at first
	requireText(session, QStringLiteral("Second commit"));
	session.send(Keys::F2);
	// The committed row is gone, the message pane's title names the new parent, and the editor no longer holds the message
	requireOnScreen(session, [](const CTerminalScreen& screen) {
		int rowsHoldingMessage = 0;
		for (int row = 0; row < screen.rows(); ++row)
			rowsHoldingMessage += screen.row(row).contains(QStringLiteral("Second commit")) ? 1 : 0;
		return screen.contains(QStringLiteral("0 of 1 checked")) && screen.contains(QStringLiteral("Parent: Second commit")) && rowsHoldingMessage == 1;
	});

	CHECK(repository.git({ QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%s") }).trimmed() == QStringLiteral("Second commit"));
	CHECK(repository.git({ QStringLiteral("status"), QStringLiteral("--porcelain") }).trimmed() == QStringLiteral("?? new.txt"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: Space checks and unchecks the row under the cursor", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));

	focusList(session);
	session.send(" "sv);
	requireText(session, QStringLiteral("0 of 1 checked"));
	CHECK(listRowOf(session.screen(), QStringLiteral("tracked.txt")).startsWith(QStringLiteral("[ ] Modified")));
	session.send(" "sv);
	requireText(session, QStringLiteral("1 of 1 checked"));
	CHECK(listRowOf(session.screen(), QStringLiteral("tracked.txt")).startsWith(QStringLiteral("[x] Modified")));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: discarding from the Files menu asks first and Esc declines", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));

	const auto askToDiscard = [&session] {
		session.send(Keys::alt('f'));
		requireText(session, QStringLiteral("Discard changes..."));
		session.send("d"sv);
		requireText(session, QStringLiteral("Discard changes?"));
	};

	askToDiscard();
	session.send(Keys::Escape);
	requireTextGone(session, QStringLiteral("Discard changes?"));
	CHECK(repository.contentOf(QStringLiteral("tracked.txt")) == "changed\n");
	CHECK(session.screen().contains(QStringLiteral("1 of 1 checked")));

	askToDiscard();
	session.send(Keys::Enter);
	requireText(session, QStringLiteral("0 of 0 checked"));
	CHECK(repository.contentOf(QStringLiteral("tracked.txt")) == "one\n");

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: F9 discards the marked files after one question", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("a.txt"), "one\n");
	repository.write(QStringLiteral("b.txt"), "one\n");
	repository.git({ QStringLiteral("add"), QStringLiteral("-A") });
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("More files") });
	for (const char* const path : { "a.txt", "b.txt", "tracked.txt" })
		repository.write(QString::fromLatin1(path), "changed\n");

	CTerminalSession session{ repository.program(), 24, 80 };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("3 of 3 checked"));
	const QString keyBar = session.screen().row(23);
	CHECK(keyBar.contains(QStringLiteral("F9 Discard")));
	CHECK(keyBar.contains(QStringLiteral("F10 Menu")));

	focusList(session);
	session.send(Keys::Insert);
	session.send(Keys::Insert);
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("tracked.txt"));
	session.send(Keys::F9);
	requireText(session, QStringLiteral("Discard changes?"));
	session.send(Keys::Enter);
	requireText(session, QStringLiteral("1 of 1 checked"));
	CHECK(repository.contentOf(QStringLiteral("a.txt")) == "one\n");
	CHECK(repository.contentOf(QStringLiteral("b.txt")) == "one\n");
	CHECK(repository.contentOf(QStringLiteral("tracked.txt")) == "changed\n");

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a right click in the list opens a menu for the marked rows or else for the clicked one", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("a.txt"), "one\n");
	repository.git({ QStringLiteral("add"), QStringLiteral("-A") });
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("One more file") });
	for (const char* const path : { "a.txt", "tracked.txt", "untracked.txt" })
		repository.write(QString::fromLatin1(path), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("2 of 3 checked"));

	// In the menu's order: the screen is drawn from the top, so a check of the items above can follow the wait for the last one
	const QString nested = QStringLiteral("Open the nested repository"), ignore = QStringLiteral("Add to the ignore file..."),
		trash = QStringLiteral("Delete to the ") + trashName(), discard = QStringLiteral("Discard changes...");
	const auto rightClick = [&session](const QString& path) { session.send(Mouse::rightClick(20, requireListRow(session, path))); };

	// Below the last row no menu opens, which would take the Space
	session.send(Mouse::rightClick(20, requireListRow(session, QStringLiteral("untracked.txt")) + 2));
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("untracked.txt")); // The cursor went to the last row
	session.send(" "sv);
	requireText(session, QStringLiteral("3 of 3 checked"));
	session.send(" "sv);
	requireText(session, QStringLiteral("2 of 3 checked"));

	session.send(Keys::Home);
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("a.txt"));
	session.send(Keys::Insert);
	session.send(Keys::Insert);
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("untracked.txt"));

	// On a marked row: for both marked ones
	rightClick(QStringLiteral("a.txt"));
	requireText(session, discard);
	CHECK(session.screen().contains(trash));
	CHECK_FALSE(session.screen().contains(ignore));
	CHECK_FALSE(session.screen().contains(nested));
	session.send("d"sv);
	requireText(session, QStringLiteral("2 file(s)"));
	session.send(Keys::Escape);
	requireTextGone(session, QStringLiteral("Discard changes?"));

	// On another row: for that one alone, with the actions it can take
	rightClick(QStringLiteral("untracked.txt"));
	requireText(session, trash);
	CHECK(session.screen().contains(ignore));
	CHECK_FALSE(session.screen().contains(discard));
	session.send(Keys::Escape);
	requireTextGone(session, trash);
	rightClick(QStringLiteral("tracked.txt")); // The marks are gone
	requireText(session, discard);
	for (int row = 0; row < session.screen().rows(); ++row)
	{
		if (const qsizetype column = session.screen().row(row).indexOf(discard); column >= 0)
		{
			session.send(Mouse::leftClick((int)column + 1, row));
			break;
		}
	}
	requireText(session, QStringLiteral("Discard changes?"));
	session.send(Keys::Enter);
	requireText(session, QStringLiteral("1 of 2 checked"));
	CHECK(repository.contentOf(QStringLiteral("a.txt")) == "changed\n");
	CHECK(repository.contentOf(QStringLiteral("tracked.txt")) == "one\n");

	// The message editor has a menu of its own. Without the focus, it takes the first click for the focus alone.
	focusMessageEditor(session);
	session.send(Mouse::rightClick(5, titleRowOf(session.screen(), QStringLiteral("Message")) + 1));
	requireText(session, QStringLiteral("Paste"));
	session.send(Keys::Escape);
	requireTextGone(session, QStringLiteral("Paste"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: Ctrl+click and a drag mark rows of the list", "[terminalui]")
{
	const TerminalUiRepository repository;
	const QStringList paths{ QStringLiteral("a.txt"), QStringLiteral("b.txt"), QStringLiteral("c.txt"), QStringLiteral("tracked.txt") };
	for (const QString& path : paths)
		repository.write(path, "one\n");
	repository.git({ QStringLiteral("add"), QStringLiteral("-A") });
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("More files") });
	for (const QString& path : paths)
		repository.write(path, "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("4 of 4 checked"));
	const auto requireDiffOf = [&session](const QString& path) { requireTitle(session, QStringLiteral("Diff"), path); };
	const auto ctrlClick = [&](const QString& path) {
		session.send(Mouse::ctrlLeftClick(20, requireListRow(session, path)));
		requireDiffOf(path);
	};
	const auto askToDiscard = [&session](const QString& files) {
		session.send(Keys::F9);
		requireText(session, files);
	};
	const auto decline = [&session] {
		session.send(Keys::Escape);
		requireTextGone(session, QStringLiteral("Discard changes?"));
	};

	// The first one adds to the cursor's row
	requireDiffOf(QStringLiteral("a.txt"));
	ctrlClick(QStringLiteral("c.txt"));
	askToDiscard(QStringLiteral("2 file(s)"));
	decline();
	clickListRow(session, QStringLiteral("b.txt")); // Removes both marks
	askToDiscard(QStringLiteral("1 file(s)"));
	decline();
	ctrlClick(QStringLiteral("c.txt"));
	ctrlClick(QStringLiteral("b.txt")); // Removes its mark: c.txt alone is left
	askToDiscard(QStringLiteral("1 file(s)"));
	session.send(Keys::Enter);
	requireText(session, QStringLiteral("3 of 3 checked"));
	CHECK(repository.contentOf(QStringLiteral("b.txt")) == "changed\n");
	CHECK(repository.contentOf(QStringLiteral("c.txt")) == "one\n");

	// A drag marks the rows up to the pointer, also when it comes back part of the way
	const int firstRow = requireListRow(session, QStringLiteral("a.txt"));
	const int column = 20;
	session.send(Mouse::leftPress(column, firstRow) + Mouse::leftDragTo(column, firstRow + 2));
	requireDiffOf(QStringLiteral("tracked.txt"));
	session.send(Mouse::leftDragTo(column, firstRow + 1));
	requireDiffOf(QStringLiteral("b.txt"));
	session.send(Mouse::leftRelease(column, firstRow + 1));
	askToDiscard(QStringLiteral("2 file(s)"));
	session.send(Keys::Enter);
	requireText(session, QStringLiteral("1 of 1 checked"));
	CHECK(repository.contentOf(QStringLiteral("a.txt")) == "one\n");
	CHECK(repository.contentOf(QStringLiteral("b.txt")) == "one\n");
	CHECK(repository.contentOf(QStringLiteral("tracked.txt")) == "changed\n");

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a drag held below the list scrolls it and marks the rows it passes", "[terminalui]")
{
	const TerminalUiRepository repository;
	for (int file = 10; file < 50; ++file)
		repository.write(QStringLiteral("file-%1.txt").arg(file), "untracked\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("0 of 40 checked"));
	REQUIRE(listRowOf(session.screen(), QStringLiteral("file-40.txt")).isEmpty());

	session.send(Mouse::leftPress(20, requireListRow(session, QStringLiteral("file-20.txt"))));
	const int rowBelowList = titleRowOf(session.screen(), QStringLiteral("Message"));
	session.send(Mouse::leftDragTo(20, rowBelowList));
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("file-49.txt"));
	session.send(Mouse::leftRelease(20, rowBelowList));
	session.send(" "sv);
	requireText(session, QStringLiteral("30 of 40 checked"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: an unsent message is there again at the next start", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	{
		CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
		REQUIRE(session.startError().isEmpty());
		requireText(session, QStringLiteral("1 of 1 checked"));
		session.typeText(QStringLiteral("Half a thought"));
		requireText(session, QStringLiteral("Half a thought"));
		exitTerminalUi(session);
	}

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("Half a thought"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: an unsent message survives the terminal closing without an exit", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	{
		CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
		REQUIRE(session.startError().isEmpty());
		requireText(session, QStringLiteral("1 of 1 checked"));
		session.typeText(QStringLiteral("Cut off"));
		requireText(session, QStringLiteral("Cut off"));
		// The screen stays as it is, so the condition only paces the checks of the file
		REQUIRE(session.waitFor([&repository](const CTerminalScreen&) { return repository.settings().allKeys().filter(QStringLiteral("CommitDrafts")).size() == 2; }));
	} // Kills ggterm

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("Cut off"));
	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a file named on the command line opens the repository it is in", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");
	const QTemporaryDir notARepository;
	REQUIRE(notARepository.isValid());

	CTerminalSession session{ repository.program(notARepository.path(), { repository.root() + QStringLiteral("/tracked.txt") }), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));
	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: opens the last repository outside of one where the startup setting says so", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");
	const QTemporaryDir notARepository;
	REQUIRE(notARepository.isValid());

	{
		CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
		REQUIRE(session.startError().isEmpty());
		requireText(session, QStringLiteral("1 of 1 checked"));
		exitTerminalUi(session);
	}
	repository.settings().setValue(QLatin1String(Settings::StartupActionKey), QLatin1String(Settings::StartupActionLastRepository));

	CTerminalSession session{ repository.program(notARepository.path()), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));
	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: showing and hiding the push log leaves the focus in the message editor", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));

	const auto toggleLog = [&session] {
		session.send(Keys::alt('r'));
		requireText(session, QStringLiteral("Show or hide the push log"));
		session.send("l"sv);
		requireTextGone(session, QStringLiteral("Show or hide the push log"));
	};
	toggleLog();
	requireOnScreen(session, [](const CTerminalScreen& screen) { return titleRowOf(screen, QStringLiteral("Push"), wideScreenDivider) >= 0; });
	session.typeText(QStringLiteral("typed with the log shown"));
	requireText(session, QStringLiteral("typed with the log shown"));

	toggleLog();
	session.typeText(QStringLiteral(" and hidden"));
	requireText(session, QStringLiteral("typed with the log shown and hidden"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the mouse wheel scrolls the pane under the pointer", "[terminalui]")
{
	const TerminalUiRepository repository;
	QByteArray lines;
	for (int line = 1; line <= 100; ++line)
		lines += "line " + QByteArray::number(line) + '\n';
	repository.write(QStringLiteral("tracked.txt"), lines);
	repository.write(QStringLiteral("untracked.txt"), "untracked\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("+line 2 "));

	static constexpr int listColumn = 10, diffColumn = 80, row = 5;
	session.send(Mouse::wheel(diffColumn, row, false).repeated(4)); // Past the diff's header lines
	requireTextGone(session, QStringLiteral("+line 2 "));
	CHECK(session.screen().contains(QStringLiteral("+line 20 ")));
	CHECK(showsTitle(session.screen(), QStringLiteral("Diff"), QStringLiteral("tracked.txt")));

	session.send(Mouse::wheel(listColumn, row, false));
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("untracked.txt"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the diff has line numbers and switches between processed and raw", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "alpha\nsome old line to edit here\nomega\n");
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-a"), QStringLiteral("-m"), QStringLiteral("Three lines") });
	repository.write(QStringLiteral("tracked.txt"), "first\nalpha\nsome new line to edit here\nomega\n");
	repository.write(QStringLiteral("untracked.txt"), "untracked text\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	// The old line's number, then the new one's. The edited line is one line with both, after the marker of a merged line.
	const QString editedLineProcessed = QStringLiteral("2 3 ~some oldnew line to edit here");
	const QString removedLineRaw = QStringLiteral("2   -some old line to edit here"), addedLineRaw = QStringLiteral("  3 +some new line to edit here");
	requireText(session, editedLineProcessed);
	CHECK(session.screen().contains(QStringLiteral("  1 +first")));
	CHECK(session.screen().contains(QStringLiteral("1 2  alpha")));

	focusList(session);
	session.send(Keys::Enter); // The focus goes to the diff
	session.send("r"sv);
	requireText(session, addedLineRaw); // The lower of the two rows: the screen is drawn from the top
	CHECK(session.screen().contains(removedLineRaw));
	CHECK(session.screen().contains(QStringLiteral("raw diff")));

	// A file's own text has one column of numbers and no raw form. The next diff is raw again.
	clickListRow(session, QStringLiteral("untracked.txt"));
	requireText(session, QStringLiteral("1 untracked text"));
	CHECK(!session.screen().contains(QStringLiteral("raw diff")));
	clickListRow(session, QStringLiteral("tracked.txt"));
	requireText(session, removedLineRaw);

	session.send(Keys::alt('r'));
	requireText(session, QStringLiteral("Raw or processed diff"));
	session.send("d"sv);
	requireText(session, editedLineProcessed);
	CHECK(!session.screen().contains(QStringLiteral("raw diff")));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the message pane completes words of the change", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "one\nzebraFirst zebraSecond zebraSecondary zebraThird end\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("+zebraFirst")); // The completions come from the diff shown

	// As the list pads them to its longest word: neither the diff nor the message has these spaces
	const QString first = QStringLiteral(" zebraFirst  "), second = QStringLiteral(" zebraSecond  "), third = QStringLiteral(" zebraThird  ");
	session.typeText(QStringLiteral("Add zeb"));
	requireText(session, third);
	CHECK(session.screen().contains(first));

	// Tab takes the current completion instead of going to the next pane
	for (int i = 0; i < 3; ++i)
		session.send(Keys::Down);
	session.send(Keys::Tab);
	requireText(session, QStringLiteral("Add zebraThird"));
	requireTextGone(session, first);

	// Esc closes the list and stays in the message; the next typed letter opens it again
	session.typeText(QStringLiteral(" zebraS"));
	requireText(session, second);
	session.send(Keys::Escape);
	requireTextGone(session, second);
	session.typeText(QStringLiteral("e"));
	requireText(session, second);

	// Enter is a line end with the list open too
	session.send(Keys::Enter);
	requireTextGone(session, second);
	requireText(session, QStringLiteral("Add zebraThird zebraSe"));

	// Ctrl+Space offers completions of a prefix too short for the list to open by itself
	session.typeText(QStringLiteral("ze"));
	session.send(Keys::ctrl(' '));
	requireText(session, third);
	for (int row = 0; row < session.screen().rows(); ++row)
	{
		if (const qsizetype column = session.screen().row(row).indexOf(second); column >= 0)
		{
			session.send(Mouse::leftClick((int)column + 1, row));
			break;
		}
	}
	requireTextGone(session, third);
	session.typeText(QStringLiteral("!"));
	requireText(session, QStringLiteral("zebraSecond!"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a parent subject too long for the message title's row continues on a second one", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("--allow-empty"), QStringLiteral("-m"),
		QStringLiteral("Subject too long for one row of the title above the message editor") });
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));
	requireTitle(session, QStringLiteral("Message"), QStringLiteral("Parent: Subject too long"));
	requireText(session, QStringLiteral("above the message editor "));
	const int titleRow = titleRowOf(session.screen(), QStringLiteral("Message"));
	CHECK(session.screen().row(titleRow + 1).contains(QStringLiteral("above the message editor ")));

	session.typeText(QStringLiteral("Short"));
	requireText(session, QStringLiteral("Short"));
	session.send(Keys::F2);
	requireTitle(session, QStringLiteral("Message"), QStringLiteral("Parent: Short"));
	CHECK(titleRowOf(session.screen(), QStringLiteral("Message")) == titleRow + 1);

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a refresh that changes the message title's height leaves a scrolled list on its row", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("--allow-empty"), QStringLiteral("-m"),
		QStringLiteral("Subject too long for one row of the title above the message editor") });
	repository.write(QStringLiteral("tracked.txt"), "changed\n");
	for (int file = 10; file < 50; ++file)
		repository.write(QStringLiteral("file-%1.txt").arg(file), "untracked\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 41 checked"));
	focusList(session);
	session.send(Keys::End);
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("file-49.txt"));
	CHECK(session.screen().row(titleRowOf(session.screen(), QStringLiteral("Changes")) + 1)[wideScreenDivider] == u'▲'); // The scroll bar is on the border

	focusMessageEditor(session, 2);
	session.typeText(QStringLiteral("Short"));
	requireText(session, QStringLiteral("Short"));
	session.send(Keys::F2);
	requireTitle(session, QStringLiteral("Message"), QStringLiteral("Parent: Short"));
	requireText(session, QStringLiteral("0 of 40 checked"));
	CHECK_FALSE(listRowOf(session.screen(), QStringLiteral("file-49.txt")).isEmpty());
	CHECK(showsTitle(session.screen(), QStringLiteral("Diff"), QStringLiteral("file-49.txt")));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: F4 gives the file under the cursor to the editor and comes back to a fresh view", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("folder/new file.txt"), "new\n");
	// The stand-in editor writes this file, which the refresh after it must list
	const QString record = QDir{ repository.root() }.filePath(QStringLiteral("written-by-the-editor"));

	CTerminalSession::Program program = repository.program();
	program.environment.insert(QStringLiteral("VISUAL"), QStringLiteral("\"%1\" --record \"%2\"").arg(QCoreApplication::applicationFilePath(), record));
	CTerminalSession session{ program, wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("0 of 1 checked"));

	session.send(Keys::F4);
	requireText(session, QStringLiteral("0 of 2 checked"));
	// The ends of the paths: the temporary folder can have several names, through a symbolic link or as a short name on Windows
	const QStringList lines = QDir::fromNativeSeparators(QString::fromUtf8(repository.contentOf(QStringLiteral("written-by-the-editor")))).split(u'\n', Qt::SkipEmptyParts);
	REQUIRE(lines.size() == 2);
	CHECK(lines[0].endsWith(QStringLiteral("/repository/folder")));
	CHECK(lines[1].endsWith(QStringLiteral("/repository/folder/new file.txt")));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a nested repository opens over the outer one and Esc goes back to it as it was", "[terminalui]")
{
	const TerminalUiRepository repository;
	const auto gitInNested = [&repository](const QStringList& arguments) { return repository.git(QStringList{ QStringLiteral("-C"), QStringLiteral("nested") } + arguments); };
	repository.write(QStringLiteral("nested/inside.txt"), "one\n");
	gitInNested({ QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("nested-branch") });
	gitInNested({ QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("GoodGit tests") });
	gitInNested({ QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("tests@goodgit.invalid") });
	gitInNested({ QStringLiteral("add"), QStringLiteral("-A") });
	gitInNested({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("Nested commit") });
	repository.write(QStringLiteral("nested/inside.txt"), "two\n");
	repository.write(QStringLiteral("nested/new-a.txt"), "a\n");
	repository.write(QStringLiteral("nested/new-b.txt"), "b\n");
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked")); // The nested repository's row has no check box
	focusList(session);
	session.send(" "sv); // Unchecks tracked.txt
	requireText(session, QStringLiteral("0 of 1 checked"));
	focusMessageEditor(session);
	session.typeText(QStringLiteral("Outer message"));
	requireText(session, QStringLiteral("Outer message"));
	clickListRow(session, QStringLiteral("nested"));
	requireText(session, QStringLiteral("Press Enter to open it."));

	session.send(Keys::Enter);
	requireText(session, QStringLiteral(" repository > nested  nested-branch"));
	requireText(session, QStringLiteral("Parent: Nested commit"));
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("inside.txt"));
	CHECK_FALSE(session.screen().contains(QStringLiteral("Outer message")));

	// The commands act on the nested repository, and its message editor has the focus
	session.typeText(QStringLiteral("Committed inside"));
	requireText(session, QStringLiteral("Committed inside"));
	session.send(Keys::F2);
	requireText(session, QStringLiteral("Parent: Committed inside"));
	CHECK(gitInNested({ QStringLiteral("log"), QStringLiteral("-1"), QStringLiteral("--format=%s") }).trimmed() == QStringLiteral("Committed inside"));

	requireText(session, QStringLiteral("0 of 2 checked"));
	clickListRow(session, QStringLiteral("new-b.txt"));
	session.send(Keys::Escape);
	requireText(session, QStringLiteral("Outer message"));
	requireText(session, QStringLiteral("0 of 1 checked"));
	requireText(session, QStringLiteral("Press Enter to open it."));
	CHECK_FALSE(session.screen().contains(QStringLiteral("repository > nested")));

	// The commands are the outer repository's again
	session.send(Keys::Home);
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("tracked.txt"));
	session.send(" "sv);
	requireText(session, QStringLiteral("1 of 1 checked"));
	session.send(Keys::F2);
	requireText(session, QStringLiteral("Parent: Outer message"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: Continue operation opens git's editor on the message pane's text and finishes the rebase", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("-b"), QStringLiteral("topic") });
	repository.write(QStringLiteral("tracked.txt"), "topic\n");
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-a"), QStringLiteral("-m"), QStringLiteral("Original message") });
	repository.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("main") });
	repository.write(QStringLiteral("tracked.txt"), "main\n");
	repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-a"), QStringLiteral("-m"), QStringLiteral("Main's change") });
	repository.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("topic") });
	(void)runProcess(QStringLiteral("git"), { QStringLiteral("rebase"), QStringLiteral("--merge"), QStringLiteral("main") }, repository.root()); // Stops on the conflict
	repository.write(QStringLiteral("tracked.txt"), "resolved\n");
	repository.git({ QStringLiteral("add"), QStringLiteral("tracked.txt") });

	const QString record = repository.settingsDirectory() + QStringLiteral("/editor-record");
	CTerminalSession::Program program = repository.program();
	program.environment.insert(QStringLiteral("GIT_EDITOR"), QStringLiteral("\"%1\" --record \"%2\"").arg(QCoreApplication::applicationFilePath(), record));
	CTerminalSession session{ program, wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("Rebase in progress"));

	session.typeText(QStringLiteral("Typed in ggterm"));
	requireText(session, QStringLiteral("Typed in ggterm"));
	session.send(Keys::alt('c'));
	requireText(session, QStringLiteral("Undo last commit")); // The menu is open: the notice above the panes names Continue operation too
	session.send("t"sv);

	requireText(session, QStringLiteral("Parent: Typed in ggterm"));
	requireTextGone(session, QStringLiteral("Rebase in progress"));
	CHECK(QFile::exists(record));
	CHECK(repository.git({ QStringLiteral("log"), QStringLiteral("-2"), QStringLiteral("--format=%s") }).trimmed().split(u'\n')
		== QStringList{ QStringLiteral("Typed in ggterm"), QStringLiteral("Main's change") });

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the detached HEAD notice has a button that puts HEAD on the branch and so does its key", "[terminalui]")
{
	struct Variant { int columns; bool byKey; };
	// At 80 columns the button does not fit beside the text and has a row of its own
	const Variant variant = GENERATE(Variant{ wideScreenColumns, false }, Variant{ 80, false }, Variant{ wideScreenColumns, true });
	CAPTURE(variant.columns, variant.byKey);

	const TerminalUiRepository repository;
	repository.git({ QStringLiteral("checkout"), QStringLiteral("-q"), QStringLiteral("--detach") });

	CTerminalSession session{ repository.program(), wideScreenRows, variant.columns };
	REQUIRE(session.startError().isEmpty());
	const QString notice = QStringLiteral("Not on a branch."), button = QStringLiteral(" Check out 'main'  Alt-B ");
	requireText(session, button);

	int noticeRow = -1, buttonRow = -1, buttonColumn = -1;
	for (int row = 0; row < session.screen().rows(); ++row)
	{
		const QString& text = session.screen().row(row);
		if (text.contains(notice))
			noticeRow = row;
		if (const qsizetype column = text.indexOf(button); column >= 0)
		{
			buttonRow = row;
			buttonColumn = (int)column;
		}
	}
	CHECK(buttonRow == noticeRow + (variant.columns == 80 ? 1 : 0));
	CHECK(buttonColumn + button.size() == variant.columns - 1);

	if (variant.byKey)
		session.send(Keys::alt('b')); // From the message editor, which has the focus at first
	else
		session.send(Mouse::leftClick(buttonColumn + 3, buttonRow));
	requireTextGone(session, notice);
	CHECK(repository.git({ QStringLiteral("symbolic-ref"), QStringLiteral("--short"), QStringLiteral("HEAD") }).trimmed() == QStringLiteral("main"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a submodule folder without a repository of its own is not opened", "[terminalui]")
{
	const TerminalUiRepository repository;
	REQUIRE(QDir{ repository.root() }.mkdir(QStringLiteral("empty")));
	const QString commit = repository.git({ QStringLiteral("rev-parse"), QStringLiteral("HEAD") }).trimmed();
	repository.git({ QStringLiteral("update-index"), QStringLiteral("--add"), QStringLiteral("--cacheinfo"), QStringLiteral("160000,%1,empty").arg(commit) });

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireTitle(session, QStringLiteral("Diff"), QStringLiteral("empty"));

	focusList(session);
	session.send(Keys::Enter);
	requireText(session, QStringLiteral("initialized")); // One word of the message: the dialog breaks the line that starts with the path
	session.send(Keys::Enter);
	requireTextGone(session, QStringLiteral("initialized"));
	CHECK_FALSE(session.screen().contains(QStringLiteral("repository > ")));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: a dialog's text that does not fit the screen scrolls", "[terminalui]")
{
	const TerminalUiRepository repository;
	const QString remote = repository.settingsDirectory() + QStringLiteral("/remote.git");
	repository.git({ QStringLiteral("clone"), QStringLiteral("-q"), QStringLiteral("--bare"), QStringLiteral("."), remote });
	repository.git({ QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), remote });
	static constexpr int commitCount = 40; // More than the screen has rows
	for (int commit = 1; commit <= commitCount; ++commit)
		repository.git({ QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("--allow-empty"), QStringLiteral("-m"), QStringLiteral("Incoming number %1.").arg(commit) });
	repository.git({ QStringLiteral("push"), QStringLiteral("-q"), QStringLiteral("-u"), QStringLiteral("origin"), QStringLiteral("main") });
	repository.git({ QStringLiteral("reset"), QStringLiteral("-q"), QStringLiteral("--hard"), QStringLiteral("HEAD~%1").arg(commitCount) });

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("Parent: First commit")); // The first refresh, which enables the check

	session.send(Keys::F7);
	requireText(session, QStringLiteral("Incoming number 40."));
	CHECK_FALSE(session.screen().contains(QStringLiteral("Incoming number 1.")));
	// The newest commit is the third line of the text
	for (int line = 0; line < 3; ++line)
		session.send(Keys::Down);
	requireTextGone(session, QStringLiteral("Incoming number 40."));
	for (int page = 0; page < 3; ++page)
		session.send(Keys::PageDown);
	requireText(session, QStringLiteral("Incoming number 1."));

	session.send(Keys::Enter);
	requireTextGone(session, QStringLiteral("Incoming number 1."));
	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the mouse wheel during a drag in the message editor does nothing", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireTitle(session, QStringLiteral("Message"), QStringLiteral("Parent: First commit"));

	const int column = 2, row = titleRowOf(session.screen(), QStringLiteral("Message")) + 1;
	session.send(Mouse::leftPress(column, row) + Mouse::wheel(column, row, true) + Mouse::leftRelease(column, row));
	session.typeText(QStringLiteral("Still here"));
	requireText(session, QStringLiteral("Still here"));

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: an 80-column terminal gets every pane in one column", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "one\ntwo\n");

	CTerminalSession session{ repository.program(), 24, 80 };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("+two"));

	const CTerminalScreen& screen = session.screen();
	const int changesTitleRow = titleRowOf(screen, QStringLiteral("Changes")), diffTitleRow = titleRowOf(screen, QStringLiteral("Diff")),
		messageTitleRow = titleRowOf(screen, QStringLiteral("Message"));
	CHECK(changesTitleRow > 0);
	CHECK(diffTitleRow > changesTitleRow);
	CHECK(messageTitleRow > diffTitleRow);

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the focused pane has a double outline and the others share single lines", "[terminalui]")
{
	const TerminalUiRepository repository;
	repository.write(QStringLiteral("tracked.txt"), "changed\n");

	CTerminalSession session{ repository.program(), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("1 of 1 checked"));
	requireText(session, QStringLiteral("+changed"));

	static constexpr int topRow = 2, bottomRow = wideScreenRows - 2;
	const CTerminalScreen& screen = session.screen();
	const int messageRow = titleRowOf(screen, QStringLiteral("Message"));
	REQUIRE(messageRow > topRow);
	// The characters where the panes' borders meet: on the list's top row, on the message title's row and on the last one,
	// each at the left edge, at the divider and at the right edge. The right edge has no corner on the middle row.
	const auto corners = [messageRow](const CTerminalScreen& shown) {
		QString text;
		for (const int row : { topRow, messageRow, bottomRow })
		{
			for (const int column : { 0, wideScreenDivider, wideScreenColumns - 1 })
				text += shown.row(row)[column];
		}
		return text;
	};
	const auto requireCorners = [&](const QString& expected) {
		INFO("Waiting for the corners: " << expected.toStdString());
		requireOnScreen(session, [&](const CTerminalScreen& shown) { return corners(shown) == expected; });
	};

	// The message has the focus at first
	requireCorners(QStringLiteral("┌┬┐" "╔╗│" "╚╝┘"));
	CHECK(screen.row(messageRow).startsWith(QStringLiteral("╔═ Message ═ Parent: First commit ═")));

	session.send(Keys::Tab);
	requireCorners(QStringLiteral("┌╔╗" "├╢║" "└╚╝"));

	session.send(Keys::Tab);
	requireCorners(QStringLiteral("╔╗┐" "╚╝│" "└┴┘"));
	CHECK(screen.row(topRow).startsWith(QStringLiteral("╔═ Changes ═ 1 of 1 checked ═")));
	CHECK(screen.row(topRow).sliced(wideScreenDivider).startsWith(QStringLiteral("╗─ Diff ─ tracked.txt ─")));
	// Nothing to scroll: the border shows in place of the scroll bar
	CHECK(screen.row(topRow + 1)[wideScreenDivider] == u'║');

	exitTerminalUi(session);
}

TEST_CASE("Terminal UI: the history option gg passes on is refused with an explanation", "[terminalui]")
{
	const TerminalUiRepository repository;
	CTerminalSession session{ repository.program({}, { QStringLiteral("--history") }), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	requireText(session, QStringLiteral("The history is not available in the terminal UI"));
	CHECK(session.waitForExit() == 1);
}

TEST_CASE("Terminal UI: started outside a repository it says so and exits with 1", "[terminalui]")
{
	const TerminalUiRepository repository;
	const QTemporaryDir notARepository;
	REQUIRE(notARepository.isValid());

	CTerminalSession session{ repository.program(notARepository.path()), wideScreenRows, wideScreenColumns };
	REQUIRE(session.startError().isEmpty());
	// Before waiting for the exit, which does not wait for the output still on its way.
	// The rows joined: the terminal wraps the sentence wherever the path's length puts its edge.
	requireOnScreen(session, [](const CTerminalScreen& screen) {
		QString shownText;
		for (int row = 0; row < screen.rows(); ++row)
			shownText += screen.row(row);
		return shownText.contains(QStringLiteral("is not inside a repository"));
	});
	CHECK(session.waitForExit() == 1);
}
