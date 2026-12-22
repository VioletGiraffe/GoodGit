#pragma once

#include "compiler/compiler_warnings_control.h"

#define Uses_TApplication
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

class CommitScreen;
struct RepositoryLocation;
class TDeskTop;
class TMenuBar;
class TStatusLine;

// The terminal UI's application: the menu bar, one commit screen filling the desktop, and the key bar.
// Turbo Vision owns the event loop and no Qt event loop runs.
class TerminalApplication final : public TApplication
{
public:
	explicit TerminalApplication(const RepositoryLocation& location);

	// Delivers Qt's events before every Turbo Vision event, so the repository's answers also arrive while a dialog is open.
	// Not before an event queued with putEvent: a dialog that an answer opens would take it.
	void getEvent(TEvent& event) override;
	void handleEvent(TEvent& event) override;
	void resume() override;
	TPalette& getPalette() const override;

private:
	static TMenuBar* initMenuBar(TRect r);
	static TStatusLine* initStatusLine(TRect r);

private:
	CommitScreen* _screen = nullptr; // Owned by the desktop
};
