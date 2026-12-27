#include "pathcategory.h"

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QList>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <span>

using namespace Qt::StringLiterals;

namespace {

constexpr QLatin1StringView VendoredDirectories[]{ "vendor"_L1, "node_modules"_L1, "bower_components"_L1, "third_party"_L1, "thirdparty"_L1,
	"third-party"_L1, "3rdparty"_L1, "3rd_party"_L1, "3rd-party"_L1, "extern"_L1, "external"_L1, "deps"_L1 };

constexpr QLatin1StringView TestDirectories[]{ "__mocks__"_L1, "spec"_L1, "specs"_L1, "testdata"_L1, "fixtures"_L1 };

// Matched against each word of a directory name: gui-tests, __tests__, Project.Tests
constexpr QLatin1StringView TestDirectoryWords[]{ "test"_L1, "tests"_L1, "unittest"_L1, "unittests"_L1 };

constexpr QLatin1StringView DocDirectories[]{ "doc"_L1, "docs"_L1, "documentation"_L1 };

constexpr QLatin1StringView LockFiles[]{ "package-lock.json"_L1, "npm-shrinkwrap.json"_L1, "yarn.lock"_L1, "pnpm-lock.yaml"_L1, "Cargo.lock"_L1,
	"Gemfile.lock"_L1, "composer.lock"_L1, "poetry.lock"_L1, "Pipfile.lock"_L1, "uv.lock"_L1, "go.sum"_L1, "flake.lock"_L1,
	"packages.lock.json"_L1, "Podfile.lock"_L1, "pubspec.lock"_L1, "mix.lock"_L1 };

// Minified files, source maps and code generator output
constexpr QLatin1StringView GeneratedSuffixes[]{ ".min.js"_L1, ".min.css"_L1, ".js.map"_L1, ".css.map"_L1, ".pb.go"_L1, "_pb2.py"_L1, ".pb.h"_L1,
	".pb.cc"_L1, ".designer.cs"_L1, ".g.cs"_L1 };

constexpr QLatin1StringView DocExtensions[]{ "md"_L1, "markdown"_L1, "mdx"_L1, "rst"_L1, "adoc"_L1, "asciidoc"_L1, "rdoc"_L1 };

// Documents by name, with no extension or .txt
constexpr QLatin1StringView DocNames[]{ "README"_L1, "LICENSE"_L1, "LICENCE"_L1, "COPYING"_L1, "AUTHORS"_L1, "CONTRIBUTORS"_L1, "CHANGELOG"_L1,
	"CHANGES"_L1, "NEWS"_L1, "NOTICE"_L1 };

// Extensions that are documents inside a documentation directory, though not elsewhere: CMakeLists.txt is code
constexpr QLatin1StringView DocDirectoryExtensions[]{ "txt"_L1, "html"_L1, "htm"_L1 };

[[nodiscard]] bool isOneOf(QStringView text, std::span<const QLatin1StringView> candidates)
{
	return std::ranges::any_of(candidates, [text](QLatin1StringView candidate) { return text.compare(candidate, Qt::CaseInsensitive) == 0; });
}

[[nodiscard]] bool endsWithOneOf(QStringView text, std::span<const QLatin1StringView> suffixes)
{
	return std::ranges::any_of(suffixes, [text](QLatin1StringView suffix) { return text.endsWith(suffix, Qt::CaseInsensitive); });
}

[[nodiscard]] bool isTestDirectoryName(QStringView name)
{
	if (isOneOf(name, TestDirectories))
		return true;

	qsizetype wordStart = 0;
	for (qsizetype i = 0; i <= name.size(); ++i)
	{
		if (i < name.size() && name[i] != u'-' && name[i] != u'_' && name[i] != u'.')
			continue;
		if (isOneOf(name.sliced(wordStart, i - wordStart), TestDirectoryWords))
			return true;
		wordStart = i + 1;
	}
	return false;
}

// `stem` is the name up to its last dot
[[nodiscard]] bool isTestFileName(QStringView name, QStringView stem)
{
	if (name.contains(".test."_L1, Qt::CaseInsensitive) || name.contains(".spec."_L1, Qt::CaseInsensitive) || name.startsWith("test_"_L1, Qt::CaseInsensitive))
		return true;
	if (stem.endsWith("_test"_L1, Qt::CaseInsensitive) || stem.endsWith("_tests"_L1, Qt::CaseInsensitive) || stem.endsWith("_spec"_L1, Qt::CaseInsensitive))
		return true;
	// Case-sensitive, so a word ending in "test" (latest.c) does not match
	return (stem.endsWith("Test"_L1) && stem.size() > 4) || (stem.endsWith("Tests"_L1) && stem.size() > 5);
}

} // namespace

PathCategory pathCategory(QStringView repoRelativePath)
{
	const QList<QStringView> components = repoRelativePath.split(u'/', Qt::SkipEmptyParts);
	if (components.isEmpty())
		return PathCategory::Code;

	bool inTestDirectory = false;
	bool inDocDirectory = false;
	for (qsizetype i = 0; i + 1 < components.size(); ++i)
	{
		if (isOneOf(components[i], VendoredDirectories))
			return PathCategory::Vendored;
		inTestDirectory = inTestDirectory || isTestDirectoryName(components[i]);
		inDocDirectory = inDocDirectory || isOneOf(components[i], DocDirectories);
	}

	const QStringView name = components.back();
	if (isOneOf(name, LockFiles) || endsWithOneOf(name, GeneratedSuffixes))
		return PathCategory::Generated;

	const qsizetype lastDot = name.lastIndexOf(u'.');
	const bool hasExtension = lastDot > 0; // a leading dot starts a name, not an extension: .gitignore
	const QStringView stem = hasExtension ? name.first(lastDot) : name;
	const QStringView extension = hasExtension ? name.sliced(lastDot + 1) : QStringView{};

	if (inTestDirectory || isTestFileName(name, stem))
		return PathCategory::Tests;

	if (isOneOf(extension, DocExtensions)
		|| (isOneOf(stem, DocNames) && (extension.isEmpty() || extension.compare("txt"_L1, Qt::CaseInsensitive) == 0))
		|| (inDocDirectory && isOneOf(extension, DocDirectoryExtensions)))
		return PathCategory::Docs;

	return PathCategory::Code;
}

void CategorizedLineTotals::add(PathCategory category, const LineCounts& counts)
{
	LineCounts& sum = _byCategory[size_t(category)];
	sum.added += counts.added;
	sum.removed += counts.removed;
	_empty = false;
}

LineCounts CategorizedLineTotals::total() const
{
	LineCounts sum;
	for (const LineCounts& counts : _byCategory)
	{
		sum.added += counts.added;
		sum.removed += counts.removed;
	}
	return sum;
}
