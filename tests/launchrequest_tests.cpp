#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "launchrequest.h"

#include <initializer_list>

namespace {

using Kind = LaunchRequest::Kind;

std::expected<LaunchRequest, QString> parsed(std::initializer_list<const char*> arguments)
{
	QStringList list;
	for (const char* argument : arguments)
		list << QString::fromUtf8(argument);
	return parseLaunchArguments(list);
}

} // namespace

TEST_CASE("A launch without arguments asks for the working directory's commit window", "[launch]")
{
	const auto request = parsed({});
	REQUIRE(request.has_value());
	CHECK(request->kind == Kind::Commit);
	CHECK(request->paths.isEmpty());
}

TEST_CASE("A launch with one path asks for that repository's commit window; two paths are refused", "[launch]")
{
	const auto request = parsed({ "repo/sub" });
	REQUIRE(request.has_value());
	CHECK(request->kind == Kind::Commit);
	CHECK(request->paths == QStringList{ QStringLiteral("repo/sub") });

	CHECK_FALSE(parsed({ "a", "b" }).has_value());
}

TEST_CASE("The history option takes any number of paths including none", "[launch]")
{
	const auto none = parsed({ "--history" });
	REQUIRE(none.has_value());
	CHECK(none->kind == Kind::History);
	CHECK(none->paths.isEmpty());

	const auto several = parsed({ "--history", "a.txt", "dir" });
	REQUIRE(several.has_value());
	CHECK(several->kind == Kind::History);
	CHECK(several->paths == QStringList{ QStringLiteral("a.txt"), QStringLiteral("dir") });
}

TEST_CASE("--smoke-test takes exactly one path", "[launch]")
{
	const auto request = parsed({ "--smoke-test", "fixture" });
	REQUIRE(request.has_value());
	CHECK(request->kind == Kind::SmokeTest);
	CHECK(request->paths == QStringList{ QStringLiteral("fixture") });

	CHECK_FALSE(parsed({ "--smoke-test" }).has_value());
	CHECK_FALSE(parsed({ "--smoke-test", "a", "b" }).has_value());
}

TEST_CASE("An unknown option is refused whether first or among the paths", "[launch]")
{
	CHECK_FALSE(parsed({ "--bogus" }).has_value());
	CHECK_FALSE(parsed({ "--history", "a", "--bogus" }).has_value());
	CHECK_FALSE(parsed({ "--history", "--history" }).has_value());
}
