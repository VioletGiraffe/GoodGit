#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "repository.h"
#include "repositorytestutils.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QTemporaryDir>
RESTORE_COMPILER_WARNINGS

TEST_CASE("A path relative to a root is empty for the root itself and absent outside it", "[paths]")
{
	const QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QString root = directory.path() + QStringLiteral("/repo");
	REQUIRE(QDir{}.mkpath(root + QStringLiteral("/src")));

	CHECK(relativePathOnDisk(root, root) == QString{});
	CHECK(relativePathOnDisk(root, root + QStringLiteral("/src")) == QStringLiteral("src"));
	CHECK(relativePathOnDisk(root, root + QStringLiteral("/src/deleted.txt")) == QStringLiteral("src/deleted.txt"));
	CHECK_FALSE(relativePathOnDisk(root, directory.path()).has_value());
	CHECK_FALSE(relativePathOnDisk(root, directory.path() + QStringLiteral("/other/file.txt")).has_value());
}

#ifdef Q_OS_WIN
TEST_CASE("A path through a junction to the root is inside it", "[paths]")
{
	const QTemporaryDir directory;
	REQUIRE(directory.isValid());
	const QString root = directory.path() + QStringLiteral("/repo");
	REQUIRE(QDir{}.mkpath(root + QStringLiteral("/src")));
	const QString link = directory.path() + QStringLiteral("/link");
	const auto [exitCode, output] = runProcess(QStringLiteral("cmd"),
		{ QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(link), QDir::toNativeSeparators(root) },
		directory.path());
	REQUIRE(exitCode == 0);

	CHECK_FALSE(relativePathWithin(root, link + QStringLiteral("/src/file.txt")).has_value()); // the spelling alone misses it
	CHECK(relativePathOnDisk(root, link) == QString{});
	CHECK(relativePathOnDisk(root, link + QStringLiteral("/src/file.txt")) == QStringLiteral("src/file.txt"));
}
#endif
