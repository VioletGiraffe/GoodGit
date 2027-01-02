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

// The commit screen's header row and notices. None takes the focus.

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

// A notice above the panes: wrapped lines in one colour, and a button for what the notice offers. Hidden while it has no text.
class TextStrip final : public TView
{
public:
	TextStrip(const TRect& bounds, ScreenPaletteEntry color);

	void setText(const QString& text) { _text = text; }
	// A click on the button posts `command`. keyText: the key bound to that command elsewhere, shown after the label.
	// An empty label removes the button.
	void setButton(const QString& label, const QString& keyText, ushort command);
	// The rows the text and the button take at this width
	[[nodiscard]] int rowsFor(int width) const;
	void draw() override;
	void handleEvent(TEvent& event) override;

private:
	// 0 without a button
	[[nodiscard]] int buttonWidth(int stripWidth) const;
	// In the strip's last row, at its right end. Empty without a button.
	[[nodiscard]] TRect buttonRect() const;

private:
	QString _text;
	QString _buttonLabel;
	QString _buttonKeyText;
	ushort _buttonCommand = 0;
	const ScreenPaletteEntry _color;
};
