#pragma once

#include "compiler/compiler_warnings_control.h"

#define Uses_TApplication
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <vector>

class CommitScreen;
struct RepositoryLocation;
class TDeskTop;
class TMenuBar;
class TStatusLine;

// The terminal UI's application: the menu bar, a commit screen filling the desktop, and the key bar.
// A nested repository opens in a screen over the current one, which stays as it is until the user goes back.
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

	void openScreen(const RepositoryLocation& location, const QStringList& outerRepositories);
	void openOverCurrentScreen(const RepositoryLocation& nested);
	// Closes the current screen and shows the one it was opened over, unless a write is in flight
	void goBackToOuterRepository();

private:
	std::vector<CommitScreen*> _screens; // Owned by the desktop. The last one is shown; each was opened over the one before it.
};
