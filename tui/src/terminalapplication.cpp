#include "terminalapplication.h"
#include "changeslist.h"
#include "commitscreen.h"
#include "recentrepositories.h"
#include "terminalpalette.h"

#include "ctuiterminal.h"

#define Uses_TDeskTop
#define Uses_TEvent
#define Uses_TKeys
#define Uses_TMenu
#define Uses_TMenuBar
#define Uses_TMenuItem
#define Uses_TObject
#define Uses_TStatusDef
#define Uses_TStatusItem
#define Uses_TStatusLine
#define Uses_TSubMenu
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QCoreApplication>
#include <QEvent>
RESTORE_COMPILER_WARNINGS

TerminalApplication::TerminalApplication(const RepositoryLocation& location) :
	TProgInit(&TerminalApplication::initStatusLine, &TerminalApplication::initMenuBar, &TApplication::initDeskTop)
{
	disableWin32InputMode();
	openScreen(location, {});
}

void TerminalApplication::openScreen(const RepositoryLocation& location, const QStringList& outerRepositories)
{
	RecentRepositories::recordOpen(location);
	auto* const screen = new CommitScreen(deskTop->getExtent(), location, outerRepositories);
	screen->onOpenNestedRepository = [this](const RepositoryLocation& nested) { openOverCurrentScreen(nested); };
	_screens.push_back(screen);
	deskTop->insert(screen);
}

void TerminalApplication::openOverCurrentScreen(const RepositoryLocation& nested)
{
	CommitScreen* const outer = _screens.back();
	outer->setCovered(true); // First: the new screen sets the command states
	openScreen(nested, outer->repositoryPath());
	outer->hide(); // Draws nothing while covered. The insertion gave the focus to the new screen.
}

void TerminalApplication::goBackToOuterRepository()
{
	if (_screens.size() < 2 || !_screens.back()->valid(cmBackToOuterRepository))
		return;

	CommitScreen* const nested = _screens.back();
	_screens.pop_back();
	CommitScreen* const outer = _screens.back();
	outer->show();
	nested->hide(); // It gives the focus back
	TObject::destroy(nested);
	outer->setCovered(false);
}

void TerminalApplication::getEvent(TEvent& event)
{
	if (pending.what == evNothing)
	{
		QCoreApplication::processEvents();
		// With no Qt event loop running, an object deleted later from outside an event's delivery stays until this.
		// Only from the application's own loop: under a dialog, the code that asked for the deletion may still be running.
		if (TopView() == this)
			QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	}
	_screens.back()->prepareForNextEvent(pending.what != evNothing);
	TApplication::getEvent(event);

	// Ctrl+C is Esc in a dialog or a menu. This must run before the view: Turbo Vision's controls read Ctrl+C as PgDn.
	if (event.what == evKeyDown && event.keyDown.keyCode == kbCtrlC && TopView() != this)
	{
		event.keyDown = {};
		event.keyDown.keyCode = kbEsc;
	}
}

void TerminalApplication::handleEvent(TEvent& event)
{
	TApplication::handleEvent(event);

	// Here, and not in the screen: no function of the screen it destroys is running
	if (event.what == evCommand && event.message.command == cmBackToOuterRepository)
	{
		goBackToOuterRepository();
		clearEvent(event);
	}

	// After the base class: no view took the key
	if (event.what == evKeyDown && event.keyDown.keyCode == kbCtrlC)
	{
		endModal(cmQuit);
		clearEvent(event);
	}
}

void TerminalApplication::resume()
{
	TApplication::resume();
	disableWin32InputMode();
}

TPalette& TerminalApplication::getPalette() const
{
	return applicationPalette();
}

// A key bound here reaches no view, the message editor included: only keys a text field has no use for are bound.
// Space, Ins and Del are the list's own keys, so their items only show them.
TMenuBar* TerminalApplication::initMenuBar(TRect r)
{
	r.b.y = r.a.y + 1;
	return new TMenuBar(r,
		*new TSubMenu("~C~ommit", kbAltC) +
			*new TMenuItem("~C~ommit", cmCommit, kbF2, hcNoContext, "F2") +
			*new TMenuItem("Commit and ~p~ush", cmCommitAndPush, kbF3, hcNoContext, "F3") +
			newLine() +
			*new TMenuItem("~U~ndo last commit", cmUndoLastCommit, kbNoKey) +
			*new TMenuItem("Put HEAD on a ~b~ranch...", cmReattachHead, kbAltB, hcNoContext, reattachHeadKeyText) +
			*new TMenuItem("Con~t~inue operation", cmContinueOperation, kbNoKey) +
			*new TMenuItem("~A~bort operation...", cmAbortOperation, kbNoKey) +
			newLine() +
			*new TMenuItem("E~x~it", cmQuit, kbAltX, hcNoContext, "Alt-X") +
		*new TSubMenu("~F~iles", kbAltF) +
			newRowCommandItem(cmToggleCheck) +
			*new TMenuItem("Check all or ~n~one", cmCheckAllOrNone, kbNoKey) +
			*new TMenuItem("Check ~m~odified only", cmCheckModifiedOnly, kbNoKey) +
			newRowCommandItem(cmToggleMark) +
			newLine() +
			newRowCommandItem(cmAddToIndex) +
			newRowCommandItem(cmUnAdd) +
			newRowCommandItem(cmMarkResolved) +
			newRowCommandItem(cmAddToIgnoreFile) +
			newRowCommandItem(cmEditFile) +
			newRowCommandItem(cmCopyPaths) +
			newLine() +
			newRowCommandItem(cmDeleteToTrash) +
			newRowCommandItem(cmDiscard) +
		*new TSubMenu("~R~epository", kbAltR) +
			*new TMenuItem("~R~efresh", cmRefresh, kbF5, hcNoContext, "F5") +
			*new TMenuItem("Check for ~i~ncoming changes", cmCheckIncoming, kbF7, hcNoContext, "F7") +
			*new TMenuItem("~P~ush", cmPush, kbF6, hcNoContext, "F6") +
			*new TMenuItem("Push ~o~ne by one...", cmPushOneByOne, kbNoKey) +
			newLine() +
			newRowCommandItem(cmOpenNestedRepository) +
			*new TMenuItem("~B~ack to the outer repository", cmBackToOuterRepository, kbNoKey, hcNoContext, "Esc") +
			newLine() +
			*new TMenuItem("Raw or processed ~d~iff", cmToggleRawDiff, kbNoKey, hcNoContext, "r in the diff") +
			*new TMenuItem("Show or hide the push ~l~og", cmTogglePushLog, kbNoKey)
	);
}

// The menus bind the function keys: their items here respond to clicks only.
// Binds F10, which opens the menus, and second keys for a terminal that keeps the function keys to itself.
TStatusLine* TerminalApplication::initStatusLine(TRect r)
{
	r.a.y = r.b.y - 1;
	return new TStatusLine(r,
		*new TStatusDef(0, 0xFFFF) +
			*new TStatusItem("~F2~ Commit", kbNoKey, cmCommit) +
			*new TStatusItem("~F3~ Commit & push", kbNoKey, cmCommitAndPush) +
			*new TStatusItem("~F4~ Edit", kbNoKey, cmEditFile) +
			*new TStatusItem("~F6~ Push", kbNoKey, cmPush) +
			*new TStatusItem("~F8~ Delete", kbNoKey, cmDeleteToTrash) +
			*new TStatusItem("~F9~ Discard", kbNoKey, cmDiscard) +
			*new TStatusItem("~F10~ Menu", kbF10, cmMenu) +
			*new TStatusItem(nullptr, kbCtrlS, cmCommit) +
			*new TStatusItem(nullptr, kbCtrlP, cmPush) +
			*new TStatusItem(nullptr, kbCtrlR, cmRefresh)
	);
}
