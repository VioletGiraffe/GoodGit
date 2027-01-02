#pragma once

#include "compiler/compiler_warnings_control.h"

#define Uses_TPalette
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

// The commit screen's palette: the blue window's eight entries, which Turbo Vision's scroll bars and editor index, then these.
// The screen's own views pass them to mapColor: a view without a palette hands its index to the owner unchanged.
enum ScreenPaletteEntry : uchar
{
	spText = 9, // On the screen's background, as every entry is unless it says otherwise
	spDimText,
	spHeaderRepository, // The header row's entries have a background of their own
	spHeaderBranch,
	spHeaderDetail,
	spErrorStrip,
	spWarningStrip,
	spStripButton, // The button's entries have a background of their own
	spStripButtonKey,
	spDisabledStripButton,
	spPaneBorder,
	spFocusedPaneBorder,
	spPaneTitle, // The name and the details: only the focused pane's have a colour each
	spFocusedPaneTitle,
	spFocusedPaneTitleDetail,
	spStateModified, // A row's state, by change type
	spStateAdded,
	spStateDeleted,
	spStateRenamed,
	spStateSubmodule,
	spStateUntracked,
	spStateConflicted,
	spMarkedRow,
	spCursorRow,
	spMarkedCursorRow,
	spPassiveCursorRow, // While the list is not focused
	spLinesAdded,
	spLinesRemoved,
	spDiffContext,
	spDiffAdded,
	spDiffRemoved,
	spDiffHunkHeader,
	spDiffFileHeader,
	spDiffTextAdded, // Within a line: the text an edit put in
	spDiffTextRemoved,
	spDiffMovedHere,
	spDiffMovedAway,
	spDiffLineNumber, // On the gutter's background
	spLogSuccess,
	spLogFailure,
	spCompletion, // The completion list has the menus' background
	spCurrentCompletion,
	spLastEntry = spCurrentCompletion
};

// Turbo Vision's application palette in RGB, followed by the commit screen's entries
[[nodiscard]] TPalette& applicationPalette();
[[nodiscard]] TPalette& screenPalette();
