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

// The GUI's Blackout Violet theme: these are its values in app/src/theme.cpp
constexpr TColorRGB windowBack = 0x100A17, surface = 0x09060C, raisedBack = 0x1A1128, text = 0xE9E3F2, dimText = 0x9488A8, accent = 0xFFC226,
	modified = 0x6CB0F0, added = 0x38E07C, deleted = 0xFF6A5C, renamed = 0xB394EF, submodule = 0xDDA45C,
	warningBack = 0x46280E, warningText = 0xE8A458, errorBack = 0x401412, errorText = 0xFF8D80,
	diffContext = 0xCEC7DC, diffHunk = 0xA795E8, diffAddedBack = 0x07150B, diffAddedText = 0x52EC92, diffRemovedBack = 0x1B0A09, diffRemovedText = 0xFF8D80;

// Near the theme's border and selection colours, chosen for how Turbo Vision converts them for a 256-colour terminal:
// the theme's selection would turn dark red there, its button border blue.
constexpr TColorRGB passiveCursorBack = 0x302336, selectionBack = 0x3C370D, buttonBack = 0x372A4F, scrollBarText = 0x4A3A66, paneBorder = 0x685A85;
// The rename colour blended into the surface, as the GUI bands moved lines
constexpr TColorRGB movedHereBack = 0x1F1830, movedAwayBack = 0x130F1C;

[[nodiscard]] TPalette makeApplicationPalette()
{
	static constexpr StockColours stock{
		.menuBack = raisedBack, .menuText = text, .menuShortcut = accent, .menuSelectedBack = selectionBack, .menuSelectedText = text, .menuSelectedShortcut = accent,
		.disabledText = dimText, .frameIcons = accent,
		.dialogBack = raisedBack, .dialogText = text, .dialogFrame = text, .dialogShortcut = accent, .focusText = accent,
		.buttonBack = buttonBack, .buttonText = text, .buttonDefaultText = accent, .buttonShortcut = accent, .buttonShadow = surface,
		.controlBack = windowBack, .controlText = text, .inputBack = surface, .inputText = text, .scrollBarText = scrollBarText, .scrollBarBack = surface,
		.selectionText = text };

	// Entry 1: the desktop, which the commit screen covers
	const TColorAttr desktopColors[]{
		{ surface, surface },
	};

	// Entries 8-15: blue windows, whose roles the screen's palette keeps for Turbo Vision's own views
	const TColorAttr blueWindowColors[]{
		{ dimText, surface },                 // Frame passive
		{ text, surface },                    // Frame active
		{ stock.frameIcons, surface },        // Frame icons
		{ scrollBarText, surface },           // Scroll bar page area
		{ scrollBarText, surface },           // Scroll bar controls
		{ text, surface },                    // Scroller normal text: the message editor's
		{ text, selectionBack },              // Scroller selected text: the message editor's
		{ text, surface },                    // Reserved
	};

	// The screen's entries, in ScreenPaletteEntry order
	const TColorAttr screenColors[]{
		{ text, surface },                    // spText
		{ dimText, surface },                 // spDimText
		{ text, windowBack, slBold },         // spHeaderRepository
		{ accent, windowBack },               // spHeaderBranch
		{ dimText, windowBack },              // spHeaderDetail
		{ errorText, errorBack },             // spErrorStrip
		{ warningText, warningBack },         // spWarningStrip
		{ text, buttonBack },                 // spStripButton
		{ accent, buttonBack },               // spStripButtonKey
		{ dimText, buttonBack },              // spDisabledStripButton
		{ paneBorder, surface },              // spPaneBorder
		{ accent, surface },                  // spFocusedPaneBorder
		{ dimText, surface },                 // spPaneTitle
		{ accent, surface, slBold },          // spFocusedPaneTitle
		{ text, surface },                    // spFocusedPaneTitleDetail
		{ modified, surface },                // spStateModified
		{ added, surface },                   // spStateAdded
		{ deleted, surface },                 // spStateDeleted
		{ renamed, surface },                 // spStateRenamed
		{ submodule, surface },               // spStateSubmodule
		{ dimText, surface },                 // spStateUntracked
		{ deleted, surface, slBold },         // spStateConflicted
		{ accent, surface },                  // spMarkedRow
		{ text, selectionBack },              // spCursorRow
		{ accent, selectionBack },            // spMarkedCursorRow
		{ text, passiveCursorBack },          // spPassiveCursorRow
		{ added, surface },                   // spLinesAdded
		{ deleted, surface },                 // spLinesRemoved
		{ diffContext, surface },             // spDiffContext
		{ diffAddedText, diffAddedBack },     // spDiffAdded
		{ diffRemovedText, diffRemovedBack }, // spDiffRemoved
		{ diffHunk, surface },                // spDiffHunkHeader
		{ dimText, surface },                 // spDiffFileHeader
		{ diffAddedText, diffAddedBack },     // spDiffTextAdded
		{ diffRemovedText, diffRemovedBack, slStrike }, // spDiffTextRemoved
		{ diffContext, movedHereBack },       // spDiffMovedHere
		{ dimText, movedAwayBack },           // spDiffMovedAway
		{ dimText, windowBack },              // spDiffLineNumber
		{ added, surface, slBold },           // spLogSuccess
		{ deleted, surface, slBold },         // spLogFailure
		{ text, raisedBack },                 // spCompletion
		{ text, selectionBack },              // spCurrentCompletion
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
