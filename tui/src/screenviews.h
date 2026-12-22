#pragma once

#include "commitpresentation.h"
#include "terminalpalette.h"

#include "compiler/compiler_warnings_control.h"

#define Uses_TDrawBuffer
#define Uses_TView
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

// The views of the commit screen that only show text. None takes the focus.

// Draws `text` into `line` from column x, at most `width` cells of it; returns the cells it took
int drawText(TDrawBuffer& line, int x, const QString& text, TColorAttr color, int width);

// `text` broken at spaces into lines of at most `width` cells. Line feeds in it start new lines.
[[nodiscard]] QStringList wrappedText(const QString& text, int width);

// The screen's first row: the repository, its branch, and where the branch stands against its upstream
class HeaderRow final : public TView
{
public:
	explicit HeaderRow(const TRect& bounds) : TView(bounds) {}

	void setHeader(const CommitHeader& header);
	void draw() override;

private:
	CommitHeader _header;
};

// A notice above the panes: wrapped lines in one colour. Hidden while it has no text.
class TextStrip final : public TView
{
public:
	TextStrip(const TRect& bounds, ScreenPaletteEntry color) : TView(bounds), _color{ color } {}

	void setText(const QString& text) { _text = text; }
	[[nodiscard]] bool hasText() const { return !_text.isEmpty(); }
	// The rows the text takes at this width
	[[nodiscard]] int rowsFor(int width) const;
	void draw() override;

private:
	QString _text;
	const ScreenPaletteEntry _color;
};

// The title above a pane: its name at the left and a detail at the right, highlighted while the pane's view has the focus
class PaneTitle final : public TView
{
public:
	// `pane` must outlive this view
	PaneTitle(const TRect& bounds, QString paneName, const TView* pane, int maxRows = 1);

	// `nameDetail` follows the name; `detail` is at the right edge and gives way to the left side
	void setDetails(const QString& nameDetail, const QString& detail);
	// The rows the title takes at this width: more than one where the name's detail does not fit, up to maxRows
	[[nodiscard]] int rowsFor(int width) const;
	void draw() override;
	void handleEvent(TEvent& event) override;

private:
	struct FirstRow
	{
		int nameDetailX = 0;
		int nameDetailRoom = 0;
		bool detailShown = false;
	};
	[[nodiscard]] FirstRow firstRowFor(int width) const;
	// The name's detail in at most `rows` rows, the last one elided. A row after the first has the whole width.
	[[nodiscard]] QStringList nameDetailRows(int width, int rows) const;

private:
	const QString _name;
	const TView* const _pane;
	const int _maxRows;
	QString _nameDetail;
	QString _detail;
};

// An area in one palette entry's background: the screen's own, and the divider between the columns
class FilledArea final : public TView
{
public:
	FilledArea(const TRect& bounds, ScreenPaletteEntry color) : TView(bounds), _color{ color } {}

	void draw() override;

private:
	const ScreenPaletteEntry _color;
};
