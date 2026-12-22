#pragma once

#include "consolelog.h"

#define Uses_TView
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <deque>

// The push log as a view: the last lines of it, following the output while its end is in view
class ConsoleLogPane final : public TView, public ConsoleLogLines
{
public:
	explicit ConsoleLogPane(const TRect& bounds);

	void draw() override;
	void handleEvent(TEvent& event) override;
	void changeBounds(const TRect& bounds) override;

private:
	void allLinesRemoved() override;
	void lineAppended(const QString& text, LineKind kind) override;
	void lastLineReplaced(const QString& text) override;

	[[nodiscard]] int maxTopLine() const;
	void scrollTo(int topLine, int leftColumn);

private:
	struct Line
	{
		QString text;
		LineKind kind = LineKind::Output;
	};

	std::deque<Line> _lines; // The oldest are dropped past a limit: a chatty remote's hook output is unbounded
	int _topLine = 0;
	int _leftColumn = 0;
};
