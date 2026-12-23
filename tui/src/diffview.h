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

// A DiffDisplay as a scrolling text view: a diff with its added, removed, edited and moved lines coloured, a file's own
// text, or a message wrapped to the view's width. The first two have their line numbers in a gutter, which does not scroll sideways.
// Shows a diff as unifieddiff processed it, or raw: the diff's own lines. Not shown: jumps between a move's two ends.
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
	[[nodiscard]] bool showsDiff() const { return _diff.has_value(); }
	[[nodiscard]] bool showsRawDiff() const { return showsDiff() && _rawDiffChosen; }
	// Switches between the processed and the raw diff, for the diffs shown later too. The line at the top stays there.
	// Does nothing while no diff is shown.
	void toggleRawDiff();
	// Called when any of the above changed
	std::function<void()> onContentChanged;

	void draw() override;
	void handleEvent(TEvent& event) override;
	void changeBounds(const TRect& bounds) override;

private:
	enum class Content : uint8_t { Diff, FileText, Message };

	struct Renderings
	{
		ParsedDiff processed;
		ParsedDiff raw;
	};

	void showDiffRenderings(const ItemInfo& item, Renderings diff);
	// Shows `lines` from their start. For Content::Diff they are the lines of shownDiff().
	void setContent(const ItemInfo& item, Content content, QStringList lines);
	// Only called while a diff is shown
	[[nodiscard]] const ParsedDiff& shownDiff() const { return _rawDiffChosen ? _diff->raw : _diff->processed; }
	void updateNumberWidths();
	// The cells of the number columns, each with the gap after it
	[[nodiscard]] int gutterWidth() const;
	[[nodiscard]] QString gutterText(int line) const;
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
	std::optional<Renderings> _diff; // Set for Content::Diff only
	bool _rawDiffChosen = false;
	// The widths of the line number columns in cells, 0 for a column with no number in it
	int _oldNumberWidth = 0;
	int _newNumberWidth = 0;
	int _topLine = 0;
	int _leftColumn = 0;
	int _tabWidth = 4; // In cells
};
