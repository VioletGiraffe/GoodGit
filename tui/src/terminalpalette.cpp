#include "terminalpalette.h"

#include "ctuistockpalette.h"

#define Uses_TWindow
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

#include <array>
#include <iterator>
#include <span>
#include <vector>

namespace {

constexpr size_t screenEntryCount = spLastEntry - spText + 1;
// The screen's entries follow Turbo Vision's
constexpr uchar firstScreenApplicationEntry = stockApplicationEntryCount + 1;

// The colours are in the xterm 256-colour cube or grey ramp, so they look the same on 256-colour and true-colour terminals
constexpr TColorRGB screenBack = 0x1C1C1C, text = 0xD0D0D0, dimText = 0x8A8A8A, barBack = 0x303030, focusBack = 0x005F87, white = 0xFFFFFF,
	green = 0x87D75F, red = 0xFF5F5F, amber = 0xD7AF5F, blue = 0x5FAFD7, violet = 0xAF87D7, orange = 0xFF8700, yellow = 0xFFD75F, cyan = 0x5FAFAF,
	black = 0x000000, lightGrey = 0xA8A8A8, darkGrey = 0x3A3A3A, darkRed = 0x870000, darkGreen = 0x005F00, darkYellow = 0xD7AF00, paleBlue = 0xAFD7FF,
	greyBlue = 0x5F87AF;

[[nodiscard]] TPalette makeApplicationPalette()
{
	static constexpr StockColours stock{
		.menuBack = barBack, .menuText = text, .menuShortcut = 0xFFAF00, .menuSelectedBack = focusBack, .menuSelectedText = white, .menuSelectedShortcut = yellow,
		.disabledText = 0x6C6C6C, .frameIcons = 0x5FD75F,
		.dialogBack = barBack, .dialogText = text, .dialogFrame = white, .dialogShortcut = 0xFFAF00, .focusText = white,
		.buttonBack = 0x4E4E4E, .buttonText = white, .buttonDefaultText = yellow, .buttonShortcut = 0xFFAF00, .buttonShadow = 0x121212,
		.controlBack = 0x3A3A3A, .controlText = text, .inputBack = 0x121212, .inputText = white, .scrollBarText = 0x585858, .scrollBarBack = screenBack,
		.selectionText = white };

	// Entry 1: the desktop, which the commit screen covers
	const TColorAttr desktopColors[]{
		{ screenBack, screenBack },
	};

	// Entries 8-15: blue windows, whose roles the screen's palette keeps for Turbo Vision's own views
	const TColorAttr blueWindowColors[]{
		{ dimText, screenBack },              // Frame passive
		{ text, screenBack },                 // Frame active
		{ stock.frameIcons, screenBack },     // Frame icons
		{ stock.scrollBarText, screenBack },  // Scroll bar page area
		{ stock.scrollBarText, screenBack },  // Scroll bar controls
		{ text, screenBack },                 // Scroller normal text: the message editor's
		{ white, focusBack },                 // Scroller selected text: the message editor's
		{ text, screenBack },                 // Reserved
	};

	// The screen's entries, in ScreenPaletteEntry order
	const TColorAttr screenColors[]{
		{ text, screenBack },                 // spText
		{ dimText, screenBack },              // spDimText
		{ white, barBack, slBold },           // spHeaderRepository
		{ yellow, barBack },                  // spHeaderBranch
		{ lightGrey, barBack },                // spHeaderDetail
		{ white, darkRed },                   // spErrorStrip
		{ black, darkYellow },                // spWarningStrip
		{ text, barBack },                    // spPaneTitle
		{ dimText, barBack },                 // spPaneTitleDetail
		{ white, focusBack, slBold },         // spFocusedPaneTitle
		{ paleBlue, focusBack },              // spFocusedPaneTitleDetail
		{ amber, screenBack },                // spStateModified
		{ green, screenBack },                // spStateAdded
		{ red, screenBack },                  // spStateDeleted
		{ blue, screenBack },                 // spStateRenamed
		{ violet, screenBack },               // spStateSubmodule
		{ dimText, screenBack },              // spStateUntracked
		{ orange, screenBack, slBold },       // spStateConflicted
		{ yellow, screenBack },               // spMarkedRow
		{ white, focusBack },                 // spCursorRow
		{ yellow, focusBack },                // spMarkedCursorRow
		{ text, darkGrey },                   // spPassiveCursorRow
		{ green, screenBack },                // spLinesAdded
		{ red, screenBack },                  // spLinesRemoved
		{ green, screenBack },                // spDiffAdded
		{ red, screenBack },                  // spDiffRemoved
		{ cyan, screenBack },                 // spDiffHunkHeader
		{ dimText, screenBack },              // spDiffFileHeader
		{ white, darkGreen },                // spDiffTextAdded
		{ white, darkRed, slStrike },        // spDiffTextRemoved
		{ blue, screenBack },                 // spDiffMovedHere
		{ greyBlue, screenBack },             // spDiffMovedAway
		{ green, screenBack, slBold },        // spLogSuccess
		{ red, screenBack, slBold },          // spLogFailure
	};
	static_assert(std::size(blueWindowColors) == 8 && std::size(screenColors) == screenEntryCount);

	std::vector<TColorAttr> entries = stockApplicationEntries(stock);
	entries.resize(firstScreenApplicationEntry - 1 + screenEntryCount);
	const auto place = [&entries](size_t firstEntry, std::span<const TColorAttr> colors) {
		for (size_t i = 0; i < colors.size(); ++i)
			entries[firstEntry - 1 + i] = colors[i];
	};
	place(1, desktopColors);
	place(8, blueWindowColors);
	place(firstScreenApplicationEntry, screenColors);
	return TPalette{ entries.data(), (ushort)entries.size() };
}

} // namespace

TPalette& applicationPalette()
{
	static TPalette palette = makeApplicationPalette();
	return palette;
}

TPalette& screenPalette()
{
	static TPalette palette = [] {
		static constexpr uchar firstBlueWindowApplicationEntry = 8;
		std::array<TColorAttr, spLastEntry> entries{};
		for (int entry = 1; entry <= spLastEntry; ++entry)
		{
			entries[(size_t)entry - 1] = TColorAttr{ entry < spText ? firstBlueWindowApplicationEntry + entry - 1
				: firstScreenApplicationEntry + entry - spText };
		}
		return TPalette{ entries.data(), (ushort)entries.size() };
	}();
	return palette;
}
