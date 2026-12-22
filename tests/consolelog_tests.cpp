#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "consolelog.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

namespace {

// Keeps the lines as a view would show them, and counts the replacements
class RecordedLog final : public ConsoleLogLines
{
public:
	QStringList lines;
	QStringList kinds; // "output", "success" or "failure" per line: LineKind is protected
	int replacements = 0;

private:
	void allLinesRemoved() override
	{
		lines.clear();
		kinds.clear();
	}

	void lineAppended(const QString& text, LineKind kind) override
	{
		lines.push_back(text);
		kinds.push_back(kind == LineKind::Output ? QStringLiteral("output") : kind == LineKind::SuccessNote ? QStringLiteral("success") : QStringLiteral("failure"));
	}

	void lastLineReplaced(const QString& text) override
	{
		REQUIRE(!lines.isEmpty());
		REQUIRE(kinds.back() == QStringLiteral("output"));
		lines.back() = text;
		++replacements;
	}
};

} // namespace

TEST_CASE("Console log: a carriage return rewrites the line and a line feed ends it", "[consolelog]")
{
	RecordedLog log;
	log.beginEntry(QStringLiteral("git push"));
	// A line shows with the chunk that holds it, so each later state of it replaces the one shown
	log.appendOutput("Writing objects:  10%\r");
	log.appendOutput("Writing objects:  50%\r");
	log.appendOutput("Writing objects: 100%\ndone\n");

	CHECK(log.lines == QStringList{ QStringLiteral("> git push"), QStringLiteral("Writing objects: 100%"), QStringLiteral("done") });
	CHECK(log.replacements == 2);
}

TEST_CASE("Console log: CRLF ends a line once whether or not a chunk boundary splits it", "[consolelog]")
{
	RecordedLog log;
	log.beginEntry(QStringLiteral("entry"));
	log.appendOutput("one\r\ntwo\r");
	log.appendOutput("\nthree");

	CHECK(log.lines == QStringList{ QStringLiteral("> entry"), QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three") });
}

TEST_CASE("Console log: a chunk ending mid-line shows what it has and the next chunk extends that line", "[consolelog]")
{
	RecordedLog log;
	log.beginEntry(QStringLiteral("entry"));
	log.appendOutput("remote: Compress");
	CHECK(log.lines.back() == QStringLiteral("remote: Compress"));
	log.appendOutput("ing\n\nnext\n");

	CHECK(log.lines == QStringList{ QStringLiteral("> entry"), QStringLiteral("remote: Compressing"), QString{}, QStringLiteral("next") });
}

TEST_CASE("Console log: a multi-byte character split between two chunks is decoded whole", "[consolelog]")
{
	RecordedLog log;
	log.beginEntry(QStringLiteral("entry"));
	const QByteArray utf8 = QStringLiteral("naïve\n").toUtf8();
	const qsizetype splitInsideCharacter = utf8.indexOf('\xC3') + 1;
	log.appendOutput(utf8.left(splitInsideCharacter));
	log.appendOutput(utf8.mid(splitInsideCharacter));

	CHECK(log.lines.back() == QStringLiteral("naïve"));
}

TEST_CASE("Console log: a note follows an open line without rewriting it and the next entry starts after a blank line", "[consolelog]")
{
	RecordedLog log;
	log.beginEntry(QStringLiteral("first"));
	log.appendOutput("progress 50%\r");
	log.appendNote(QStringLiteral("Push failed"), ConsoleLog::NoteKind::Failure);
	log.beginEntry(QStringLiteral("second"));
	log.appendOutput("ok\n");
	log.appendNote(QStringLiteral("Pushed"), ConsoleLog::NoteKind::Success);

	CHECK(log.lines == QStringList{ QStringLiteral("> first"), QStringLiteral("progress 50%"), QStringLiteral("Push failed"), QString{},
		QStringLiteral("> second"), QStringLiteral("ok"), QStringLiteral("Pushed") });
	CHECK(log.kinds[2] == QStringLiteral("failure"));
	CHECK(log.kinds[6] == QStringLiteral("success"));
	CHECK(log.replacements == 0);
}

TEST_CASE("Console log: clearing drops the lines and the first entry after it starts with no blank line", "[consolelog]")
{
	RecordedLog log;
	log.beginEntry(QStringLiteral("first"));
	log.appendOutput("half a line");
	log.clearLog();
	log.beginEntry(QStringLiteral("second"));
	log.appendOutput("text\n");

	CHECK(log.lines == QStringList{ QStringLiteral("> second"), QStringLiteral("text") });
}
