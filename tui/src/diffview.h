#pragma once

#include "diffdisplay.h"

#define Uses_TDrawBuffer
#define Uses_TScrollBar
#define Uses_TView
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// A DiffDisplay as a scrolling text view: a diff with its added, removed, edited and moved lines coloured, a file's own
// text, or a message wrapped to the view's width.
// Shows a diff as unifieddiff processed it. Not shown: the diff's own lines, line numbers, jumps between a move's two ends.
class DiffView final : public TView, public DiffDisplay
{
public:
	DiffView(const TRect& bounds, TScrollBar* verticalScrollBar);

	void showDiff(const ItemInfo& item, QStringView diff) override;
	void showSection(const ItemInfo& item, const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText) override;
	void showFileText(const ItemInfo& item, const QString& text) override;
	void showMessage(const ItemInfo& item, const QString& text) override;
	[[nodiscard]] std::optional<int> topLine() const override;
	void scrollLineToTop(int line) override;

	// What the pane's title states about the item shown
	[[nodiscard]] const ItemInfo& item() const { return _item; }
	// Called when item() changed
	std::function<void()> onItemChanged;

	void draw() override;
	void handleEvent(TEvent& event) override;
	void changeBounds(const TRect& bounds) override;

private:
	enum class Content : uint8_t { Diff, FileText, Message };

	void showParsedDiff(const ItemInfo& item, ParsedDiff parsed);
	// Shows `lines` from their start
	void setContent(const ItemInfo& item, Content content, QStringList lines);
	void drawLine(TDrawBuffer& buffer, int line);
	void scrollTo(int topLine, int leftColumn);
	// To the nearest hunk header below or above the top line
	void goToHunk(bool forwards);

private:
	TScrollBar* const _verticalScrollBar;
	ItemInfo _item;
	Content _content = Content::Message;
	QStringList _lines;
	QString _message; // Content::Message: the text _lines wrap, kept for another width
	// Content::Diff
	std::vector<DiffLine> _diffLines; // One per line
	std::vector<DiffSpan> _spans;
	std::vector<size_t> _firstSpanOfLine; // One more entry than lines: a line's spans end where the next line's start
	int _topLine = 0;
	int _leftColumn = 0;
	int _tabWidth = 4; // In cells
};
