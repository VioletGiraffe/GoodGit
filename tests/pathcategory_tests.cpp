#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "pathcategory.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <initializer_list>

namespace {

void checkCategory(std::initializer_list<const char*> paths, PathCategory expected)
{
	for (const char* path : paths)
	{
		INFO(path);
		CHECK(pathCategory(QString::fromLatin1(path)) == expected);
	}
}

} // namespace

TEST_CASE("Vendored: any directory level and before every other rule", "[pathcategory]")
{
	checkCategory({ "vendor/lib.c", "src/third_party/zlib/inflate.c", "3rdparty/catch2/catch.hpp", "web/node_modules/x/index.js",
		"external/tests/test_a.py", "deps/README.md", "ThirdParty/lib.h" }, PathCategory::Vendored);
	checkCategory({ "vendor.c", "src/vendors.h" }, PathCategory::Code);
}

TEST_CASE("Generated: lock files by name and generator output by suffix", "[pathcategory]")
{
	checkCategory({ "package-lock.json", "web/yarn.lock", "Cargo.lock", "go.sum", "tests/poetry.lock", "dist/app.min.js", "site.min.css",
		"app.js.map", "api/service.pb.go", "proto/msg_pb2.py", "Form1.Designer.cs" }, PathCategory::Generated);
	checkCategory({ "package.json", "Cargo.toml", "go.mod", "app.js", "lock.c" }, PathCategory::Code);
}

TEST_CASE("Tests: test directories and the usual test file names", "[pathcategory]")
{
	checkCategory({ "tests/filelist_tests.cpp", "test/a.c", "src/__tests__/app.js", "spec/models/user_spec.rb", "pkg/testdata/in.txt",
		"tests/fixtures/README.md", "app.test.ts", "button.spec.tsx", "test_parser.py", "parser_test.go", "parser_tests.cpp",
		"src/FooTest.java", "src/FooTests.cs" }, PathCategory::Tests);
	checkCategory({ "latest.c", "contest/main.c", "Test.java", "testing.h", "attest.py" }, PathCategory::Code);
}

TEST_CASE("Tests: a test word anywhere in a directory name", "[pathcategory]")
{
	checkCategory({ "app/gui-tests/filelist/filelist.pro", "core-tests/main.cpp", "lib_test/main.cpp", "test-utils/tree.h", "a-test-b/main.cpp",
		"Project.Tests/Main.cs", "unit-tests/main.cpp", "core-unittests/main.cpp", "UnitTest/main.cpp" }, PathCategory::Tests);
	checkCategory({ "latest-build/main.c", "my-contest/main.c", "hooks-testhooks/main.c", "testapp/main.c", "src-/main.c" }, PathCategory::Code);
	checkCategory({ "gui-tests/3rdparty/catch.hpp" }, PathCategory::Vendored);
}

TEST_CASE("Docs: markup files and well-known documents; text and HTML only inside a doc directory", "[pathcategory]")
{
	checkCategory({ "README.md", "doc/ARCHITECTURE.md", "guide.rst", "manual.adoc", "LICENSE", "COPYING.txt", "CHANGELOG", "docs/notes.txt",
		"doc/UI/mockup.html" }, PathCategory::Docs);
	checkCategory({ "CMakeLists.txt", "requirements.txt", "doc/UI/mockup.gen.js", "web/index.html", "src/README.c", ".gitignore" },
		PathCategory::Code);
}

TEST_CASE("Line totals: summed per category; empty until a file with counts is added", "[pathcategory]")
{
	CategorizedLineTotals totals;
	CHECK(totals.empty());

	totals.add(PathCategory::Code, { .added = 10, .removed = 2 });
	totals.add(PathCategory::Code, { .added = 5, .removed = 1 });
	totals.add(PathCategory::Tests, { .added = 100, .removed = 0 });
	totals.add(PathCategory::Docs, { .added = 0, .removed = 0 });

	CHECK_FALSE(totals.empty());
	CHECK(totals.of(PathCategory::Code).added == 15);
	CHECK(totals.of(PathCategory::Code).removed == 3);
	CHECK(totals.of(PathCategory::Tests).added == 100);
	CHECK(totals.of(PathCategory::Docs).added == 0);
	CHECK(totals.total().added == 115);
	CHECK(totals.total().removed == 3);
}
