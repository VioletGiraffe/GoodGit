#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "messagecompletion.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QSettings>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

namespace {

// Stores the completion settings for its lifetime, in the tests' own settings
class CompletionSettings
{
public:
	CompletionSettings(bool autoPopup, int minPrefixLength)
	{
		QSettings settings;
		settings.setValue(Settings::CompletionAutoPopupKey, autoPopup);
		settings.setValue(Settings::CompletionMinPrefixLengthKey, minPrefixLength);
	}

	~CompletionSettings()
	{
		QSettings settings;
		settings.remove(Settings::CompletionAutoPopupKey);
		settings.remove(Settings::CompletionMinPrefixLengthKey);
	}
};

} // namespace

TEST_CASE("Completion offers a changed path in every spelling", "[messagecompletion]")
{
	MessageCompletion completion;
	completion.setSources({ QStringLiteral("core/src/rowdiffs.cpp") }, {});

	CHECK(completion.completionsOf(QStringLiteral("cor")) == QStringList{ QStringLiteral("core"), QStringLiteral("core/"), QStringLiteral("core/src/"),
		QStringLiteral("core/src/rowdiffs.cpp") });
	CHECK(completion.completionsOf(QStringLiteral("src")).isEmpty()); // Typed out already
	CHECK(completion.completionsOf(QStringLiteral("row")) == QStringList{ QStringLiteral("rowdiffs.cpp") });
}

TEST_CASE("Completion takes words from the diff's lines but not from its headers", "[messagecompletion]")
{
	const CompletionSettings settings{ true, 3 };
	MessageCompletion completion;
	completion.setSources({}, QByteArrayLiteral("diff --git a/headerword b/headerword\n"
		"--- a/oldheader\n"
		"+++ b/newheader\n"
		"@@ -1,3 +1,3 @@ void enclosingFunction()\n"
		" contextWord abc\n"
		"-removedWord because\n"
		"+addedWord deadbeef1 x1234\n"));

	CHECK(completion.completionsOf({}) == QStringList{ QStringLiteral("addedWord"), QStringLiteral("contextWord"), QStringLiteral("enclosingFunction"),
		QStringLiteral("removedWord"), QStringLiteral("void") });
}

TEST_CASE("Completion matches in any case and puts the words in the prefix's case first", "[messagecompletion]")
{
	MessageCompletion completion;
	completion.setSources({}, QByteArrayLiteral("+DiffView diffPane DiffAlpha diffuse\n"));

	CHECK(completion.completionsOf(QStringLiteral("diff")) == QStringList{ QStringLiteral("diffPane"), QStringLiteral("diffuse"), QStringLiteral("DiffAlpha"),
		QStringLiteral("DiffView") });
	CHECK(completion.completionsOf(QStringLiteral("Diff")) == QStringList{ QStringLiteral("DiffAlpha"), QStringLiteral("DiffView"), QStringLiteral("diffPane"),
		QStringLiteral("diffuse") });
	CHECK(completion.completionsOf(QStringLiteral("DiffView")).isEmpty()); // Typed out already
	CHECK(completion.completionsOf(QStringLiteral("diffview")) == QStringList{ QStringLiteral("DiffView") }); // Corrects the case
}

TEST_CASE("The prefix to complete is the path or identifier before the cursor", "[messagecompletion]")
{
	CHECK(MessageCompletion::prefixAtEndOf(QStringLiteral("Fix core/src/my-file_2.cp")) == QStringLiteral("core/src/my-file_2.cp"));
	CHECK(MessageCompletion::prefixAtEndOf(QStringLiteral("first\nsecond")) == QStringLiteral("second"));
	CHECK(MessageCompletion::prefixAtEndOf(QStringLiteral("call(")).isEmpty());
	CHECK(MessageCompletion::prefixAtEndOf({}).isEmpty());
}

TEST_CASE("Completions are offered while typing as the settings say", "[messagecompletion]")
{
	const QString shortPrefix = QStringLiteral("a"), longPrefix = QStringLiteral("abcd");
	{
		const CompletionSettings settings{ true, 4 };
		const MessageCompletion completion;
		CHECK(completion.offeredAfterKey(longPrefix, false));
		CHECK(!completion.offeredAfterKey(longPrefix.left(3), true));
	}
	{
		// A list opened by Ctrl+Space follows the typing until the word ends
		const CompletionSettings settings{ false, 4 };
		const MessageCompletion completion;
		CHECK(!completion.offeredAfterKey(longPrefix, false));
		CHECK(completion.offeredAfterKey(shortPrefix, true));
		CHECK(!completion.offeredAfterKey({}, true));
	}
}

TEST_CASE("The completion pool is rebuilt only where its sources or the shortest word differ", "[messagecompletion]")
{
	const QStringList paths{ QStringLiteral("file.txt") };
	const QByteArray diff = QByteArrayLiteral("+word longerWord\n");
	MessageCompletion completion;
	CHECK(completion.setSources(paths, diff));
	CHECK(!completion.setSources(paths, diff));
	CHECK(completion.setSources(paths, diff + "+another\n"));
	CHECK(completion.setSources({}, diff));
	CHECK(completion.completionsOf(QStringLiteral("wor")) == QStringList{ QStringLiteral("word") });

	const CompletionSettings settings{ true, 5 };
	completion.readSettings();
	CHECK(completion.setSources({}, diff));
	CHECK(completion.completionsOf({}) == QStringList{ QStringLiteral("longerWord") });
}
