#pragma once

#include "ctuirowlist.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <functional>

// Completions to choose from, in a list over the other views next to the text being completed. Closed when constructed.
// Never takes the focus: the editor it serves passes it the keys that move its cursor.
class CompletionList final : public CTuiRowList
{
public:
	CompletionList();

	// Called after a click on a completion, which is then the current one
	std::function<void()> onClicked;

	// Opens the list, or replaces the completions in it, with the first one current. `completions` must not be empty.
	// `textStart`: the cell of the owner where the text to complete starts. The list goes under its row, or above it where there is more room.
	void open(QStringList completions, TPoint textStart);
	void close();
	[[nodiscard]] bool isOpen() const { return (state & sfVisible) != 0; }
	// Only called while the list is open
	[[nodiscard]] const QString& current() const { return _completions[cursorRow()]; }

	void draw() override;

protected:
	[[nodiscard]] int rowCount() const noexcept override { return (int)_completions.size(); }
	void rowClicked() override;

private:
	QStringList _completions;
};
