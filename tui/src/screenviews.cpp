#include "screenviews.h"

#include "ctuidialogs.h"

#define Uses_TEvent
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <algorithm>

namespace {

constexpr int buttonGap = 2; // At least this many cells between the text and the button beside it
constexpr int buttonPadding = 4; // The cells around the label and the key

} // namespace

int drawText(TDrawBuffer& line, const int x, const QString& text, const TColorAttr color, const int width)
{
	if (width <= 0 || text.isEmpty())
		return 0;
	return line.moveStr((ushort)x, stringView(text.toUtf8()), color, (ushort)width);
}

QStringList wrappedText(const QString& text, const int width)
{
	QStringList lines;
	const int lineWidth = std::max(width, 1);
	for (const QString& paragraph : text.split(u'\n'))
	{
		QString line;
		for (const QString& word : paragraph.split(u' ', Qt::SkipEmptyParts))
		{
			const int wordWidth = cellWidth(word), roomAfterSpace = lineWidth - cellWidth(line) - 1;
			// A word wider than a whole line starts on this one while there is room: a text without spaces is one such word
			if (!line.isEmpty() && wordWidth > roomAfterSpace && (wordWidth <= lineWidth || roomAfterSpace <= 0))
			{
				lines.push_back(line);
				line.clear();
			}
			if (!line.isEmpty())
				line += u' ';
			line += word;
			// A word wider than the line is cut into several lines
			while (cellWidth(line) > lineWidth)
			{
				qsizetype fitting = std::min<qsizetype>(line.size(), lineWidth);
				while (fitting > 1 && cellWidth(line.left(fitting)) > lineWidth)
					--fitting;
				lines.push_back(line.left(fitting));
				line.remove(0, fitting);
			}
		}
		lines.push_back(line);
	}
	return lines;
}

void HeaderRow::setHeader(const CommitHeader& header)
{
	_header = header;
	drawView();
}

void HeaderRow::draw()
{
	TDrawBuffer line;
	line.moveChar(0, ' ', mapColor(spHeaderDetail), (ushort)size.x);
	int x = 1;
	const auto put = [&](const QString& text, ScreenPaletteEntry color) {
		if (text.isEmpty())
			return;
		x += drawText(line, x, text, mapColor(color), size.x - 1 - x) + 2;
	};
	put(_header.repositoryName, spHeaderRepository);
	put(_header.branch, spHeaderBranch);
	put(_header.upstream, spHeaderDetail);
	writeLine(0, 0, (short)size.x, 1, line);
}

TextStrip::TextStrip(const TRect& bounds, const ScreenPaletteEntry color) :
	TView(bounds),
	_color{ color }
{
	eventMask |= evBroadcast;
}

void TextStrip::setButton(const QString& label, const QString& keyText, const ushort command)
{
	_buttonLabel = label;
	_buttonKeyText = keyText;
	_buttonCommand = command;
}

int TextStrip::rowsFor(const int width) const
{
	if (_text.isEmpty())
		return 0;

	const QStringList lines = wrappedText(_text, width - 2);
	const int button = buttonWidth(width);
	const bool buttonNeedsRow = button > 0 && cellWidth(lines.back()) + buttonGap + button > width - 2;
	return (int)lines.size() + (buttonNeedsRow ? 1 : 0);
}

int TextStrip::buttonWidth(const int stripWidth) const
{
	return _buttonLabel.isEmpty() ? 0 : std::min(cellWidth(_buttonLabel) + cellWidth(_buttonKeyText) + buttonPadding, std::max(stripWidth - 2, 0));
}

TRect TextStrip::buttonRect() const
{
	const int right = size.x - 1;
	return { right - buttonWidth(size.x), size.y - 1, right, size.y };
}

void TextStrip::draw()
{
	const TColorAttr color = mapColor(_color);
	const QStringList lines = wrappedText(_text, size.x - 2);
	const TRect button = buttonRect();
	for (int row = 0; row < size.y; ++row)
	{
		const bool hasButton = !_buttonLabel.isEmpty() && row == button.a.y;
		TDrawBuffer line;
		line.moveChar(0, ' ', color, (ushort)size.x);
		// The text reaches the button only in a strip with fewer rows than it needs
		if (row < lines.size())
			drawText(line, 1, lines[row], color, hasButton ? button.a.x - buttonGap - 1 : size.x - 2);
		if (hasButton)
		{
			const bool enabled = commandEnabled(_buttonCommand);
			const TColorAttr labelColor = mapColor(enabled ? spStripButton : spDisabledStripButton);
			const int width = button.b.x - button.a.x, keyWidth = cellWidth(_buttonKeyText);
			line.moveChar((ushort)button.a.x, ' ', labelColor, (ushort)width);
			drawText(line, button.a.x + 1, elidedInTheMiddle(_buttonLabel, std::max(width - keyWidth - buttonPadding, 0)), labelColor, width - 1);
			drawText(line, button.b.x - 1 - keyWidth, _buttonKeyText, enabled ? mapColor(spStripButtonKey) : labelColor, keyWidth);
		}
		writeLine(0, (short)row, (short)size.x, 1, line);
	}
}

void TextStrip::handleEvent(TEvent& event)
{
	TView::handleEvent(event);

	if (event.what == evBroadcast && event.message.command == cmCommandSetChanged && !_buttonLabel.isEmpty())
		drawView();
	else if (event.what == evMouseDown && (event.mouse.buttons & mbLeftButton) && buttonRect().contains(makeLocal(event.mouse.where)))
	{
		// Acts on the press, without waiting for the release: a dialog that opens while the mouse button is held takes the release
		if (commandEnabled(_buttonCommand))
		{
			TEvent click{};
			click.what = evCommand;
			click.message.command = _buttonCommand;
			putEvent(click);
		}
		clearEvent(event);
	}
}
