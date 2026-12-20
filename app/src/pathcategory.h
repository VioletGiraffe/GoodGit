#pragma once

#include "vcstypes.h"

#include <array>

// What a changed file most likely holds, guessed from its path alone, so line totals can set apart the lines nobody reviews as code.
// UI- and VCS-free, so the rules can be tested directly.
enum class PathCategory { Code, Tests, Docs, Vendored, Generated, Count };

// `repoRelativePath` is '/'-separated. The first matching rule wins: vendored, generated, tests, docs; code otherwise.
[[nodiscard]] PathCategory pathCategory(QStringView repoRelativePath);

// Line counts summed per PathCategory
class CategorizedLineTotals
{
public:
	void add(PathCategory category, const LineCounts& counts);

	// No file with counts was added, as opposed to files that changed no lines
	[[nodiscard]] bool empty() const { return _empty; }
	[[nodiscard]] LineCounts total() const;
	[[nodiscard]] const LineCounts& of(PathCategory category) const { return _byCategory[size_t(category)]; }

private:
	std::array<LineCounts, size_t(PathCategory::Count)> _byCategory{};
	bool _empty = true;
};
