#include "screenviews.h"

#include "ctuidialogs.h"

#include <algorithm>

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

int TextStrip::rowsFor(const int width) const
{
	return _text.isEmpty() ? 0 : (int)wrappedText(_text, width - 2).size();
}

void TextStrip::draw()
{
	const TColorAttr color = mapColor(_color);
	const QStringList lines = wrappedText(_text, size.x - 2);
	for (int row = 0; row < size.y; ++row)
	{
		TDrawBuffer line;
		line.moveChar(0, ' ', color, (ushort)size.x);
		if (row < lines.size())
			drawText(line, 1, lines[row], color, size.x - 2);
		writeLine(0, (short)row, (short)size.x, 1, line);
	}
}
