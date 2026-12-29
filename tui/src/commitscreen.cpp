#include "commitscreen.h"
#include "changeslist.h"
#include "completionlist.h"
#include "consolelogpane.h"
#include "diffview.h"
#include "messageeditor.h"
#include "paneborders.h"
#include "refreshscheduler.h"
#include "repositoryfactory.h"
#include "screenviews.h"
#include "terminalpalette.h"

#include "assert/advanced_assert.h"
#include "ctuidialogs.h"
#include "ctuiterminal.h"
#include "qtcore_helpers/displayformatting.hpp"

#define Uses_TEvent
#define Uses_TKeys
#define Uses_TMenuItem
#define Uses_TProgram
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QDir>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <array>
#include <initializer_list>
#include <utility>

namespace {

// From this width the changes and the message are beside the diff; below it the panes are stacked
constexpr int minTwoColumnWidth = 100;
constexpr int maxMessageTitleRows = 2; // The title states the parent commit's subject

// How to do, on this screen, what a shared text tells the user to do
[[nodiscard]] CommitHints commitHints()
{
	return { .refresh = QStringLiteral("Press F5 to refresh."),
		.continueOperation = QStringLiteral("Continue operation is in the Commit menu."),
		.markResolved = QStringLiteral("Mark resolved is in the Files menu."),
		.openNestedRepository = QStringLiteral("Press Enter to open it.") };
}

void setCommandEnabled(ushort command, bool enabled)
{
	if (enabled)
		TView::enableCommand(command);
	else
		TView::disableCommand(command);
}

void setShown(TView* view, bool shown)
{
	if (shown != ((view->state & sfVisible) != 0))
		view->setState(sfVisible, shown ? True : False);
}

// A view pushed off a screen too small for it gets no rows instead of a negative height
void place(TView* view, TRect bounds)
{
	bounds.b.x = std::max(bounds.b.x, bounds.a.x);
	bounds.b.y = std::max(bounds.b.y, bounds.a.y);
	view->changeBounds(bounds);
}

[[nodiscard]] bool standsForNestedRepository(const FileEntry& entry)
{
	return entry.isSubmodule || entry.isUntrackedRepository;
}

struct RowCommandText
{
	ushort command;
	const char* title;
	ushort key; // Bound by the menu bar, so it works from every pane
	const char* keyText; // Without a bound key, a key of the list's own
};

// Every command on the rows the list acts on
const std::array rowCommandTexts{
	RowCommandText{ cmToggleCheck, "~C~heck or uncheck", kbNoKey, "Space" },
	RowCommandText{ cmToggleMark, "Mar~k~ for an action", kbNoKey, "Ins" },
	RowCommandText{ cmOpenNestedRepository, "Open the ~n~ested repository", kbNoKey, "Enter" },
	RowCommandText{ cmAddToIndex, "~A~dd", kbNoKey, "" },
	RowCommandText{ cmUnAdd, "~U~n-add", kbNoKey, "" },
	RowCommandText{ cmMarkResolved, "Mark ~r~esolved", kbNoKey, "" },
	RowCommandText{ cmAddToIgnoreFile, "Add to the ~i~gnore file...", kbNoKey, "" },
	RowCommandText{ cmEditFile, "~E~dit", kbF4, "F4" },
	RowCommandText{ cmCopyPaths, "Copy ~p~ath", kbNoKey, "" },
	RowCommandText{ cmDeleteToTrash, textForPlatform("Delete to the Recycle ~B~in", "Delete to the ~T~rash", "Delete to the ~T~rash"), kbF8, "F8" },
	RowCommandText{ cmDiscard, "~D~iscard changes...", kbF9, "F9" },
};

[[nodiscard]] bool takesRows(ushort command)
{
	return std::ranges::find(rowCommandTexts, command, &RowCommandText::command) != rowCommandTexts.end();
}

} // namespace

TMenuItem& newRowCommandItem(const ushort command)
{
	const auto text = std::ranges::find(rowCommandTexts, command, &RowCommandText::command);
	assert_r(text != rowCommandTexts.end());
	return *new TMenuItem(text->title, command, text->key, hcNoContext, text->keyText);
}

CommitScreen::CommitScreen(const TRect& bounds, const RepositoryLocation& location, QStringList outerRepositories) :
	TGroup(bounds),
	_repo{ sharedRepository(location) },
	_outerRepositories{ std::move(outerRepositories) }
{
	growMode = gfGrowHiX | gfGrowHiY;

	const TRect unplaced{ 0, 0, 1, 1 }; // layOut() places every view
	const auto add = [this](auto* view) {
		view->growMode = 0;
		insert(view);
		return view;
	};
	_borders = add(new PaneBorders(unplaced)); // A view is drawn over those inserted before it
	_header = add(new HeaderRow(unplaced));
	// First: the other strips describe a state this one says could not be read
	_readFailureStrip = add(new TextStrip(unplaced, spErrorStrip));
	_operationStrip = add(new TextStrip(unplaced, spErrorStrip));
	_detachedStrip = add(new TextStrip(unplaced, spWarningStrip));
	_newHeadStrip = add(new TextStrip(unplaced, spWarningStrip));

	_diffScrollBar = add(new TScrollBar(unplaced));
	_diff = add(new DiffView(unplaced, _diffScrollBar));
	_log = add(new ConsoleLogPane(unplaced));
	_completionList = new CompletionList; // Inserted last, over the others
	_message = add(new MessageEditor(unplaced, *_completionList));

	_session = std::make_unique<CommitSession>(_repo, CommitSession::FrontEnd{ .prompts = _prompts, .message = *_message, .pushLog = *_log,
		.diffDisplay = *_diff, .activity = _activity, .hints = commitHints() });

	_changesScrollBar = add(new TScrollBar(unplaced));
	_changes = add(new ChangesList(unplaced, _changesScrollBar, _session->files()));
	add(_completionList);

	_borders->addPane(_changes, QStringLiteral("Changes"));
	_borders->addPane(_message, QStringLiteral("Message"), maxMessageTitleRows);
	_borders->addPane(_diff, QStringLiteral("Diff"));
	_borders->addPane(_log, QStringLiteral("Push"));

	_changes->onCursorRowChanged = [this] {
		showDiffForCurrentRow();
		updateControls();
	};
	_changes->onMarksChanged = [this] { updateControls(); };
	_changes->onContextMenuRequested = [this](const TPoint where) { showContextMenu(where); };
	_diff->onContentChanged = [this] {
		showNeededScrollBars();
		updateDiffTitle();
		updateControls();
	};

	// The session is the context of every connection: none outlives it
	QObject* const context = _session.get();
	QObject::connect(_session.get(), &CommitSession::rowsAboutToChange, context, [this] { _changes->rowsAboutToBeReplaced(); });
	QObject::connect(_session.get(), &CommitSession::refreshed, context, [this] { onRefreshed(); });
	QObject::connect(_session.get(), &CommitSession::controlsChanged, context, [this] { updateControls(); });
	QObject::connect(&_session->files(), &ChangedFiles::checksChanged, context, [this] { _changes->drawView(); });
	// A diff that could not be read arrives empty: the editor then completes from the paths alone
	QObject::connect(&_session->diffs(), &RowDiffs::changeSetRead, context, [this](const QStringList& changedPaths, const QByteArray& diff) {
		_message->setCompletionSources(changedPaths, diff);
	});
	QObject::connect(&_session->incoming(), &IncomingChecks::finished, context, [this](const std::expected<std::vector<CommitRecord>, QString>& commits) {
		updateHeader();
		if (std::exchange(_incomingCheckRequested, false))
			reportIncomingCommits(commits);
	});
	QObject::connect(&_session->push(), &PushFlow::stepStarting, context, [this] { setLogShown(true); });

	_refreshScheduler = std::make_unique<RefreshScheduler>(_activity, *_repo, std::initializer_list<ChangeScope>{ ChangeScope::WorkingTree, ChangeScope::StateDirectory },
		[repo = _repo.get()] { repo->refresh(); });
	// Whatever started it, a refresh of the repository reads what the scheduler has pending
	QObject::connect(_repo.get(), &Repository::refreshStarted, _refreshScheduler.get(), &RefreshScheduler::cancelPending);

	layOut();
	// Only a TWindow sets it on its views. The list draws its cursor by it, and the editor updates the clipboard commands by it.
	setState(sfActive, True);
	_message->select();
	updateHeader();
	updateControls();
}

void CommitScreen::prepareForNextEvent(const bool eventPending)
{
	if (!_session)
		return;

	const bool underModalView = TopView() != TProgram::application;
	const bool messageChanged = _message->takeTextChanged();
	if (messageChanged)
		_session->messageEdited();
	if (messageChanged || (_controlsSetUnderModalView && !underModalView))
		updateControls();
	if (!underModalView && !eventPending)
		_actedOnRowsGone = false;
}

void CommitScreen::handleEvent(TEvent& event)
{
	const bool takesCompletion = _completionList->isOpen() && event.what == evKeyDown && event.keyDown.keyCode == kbTab;
	if (event.what == evKeyDown && (event.keyDown.keyCode == kbTab || event.keyDown.keyCode == kbShiftTab) && !takesCompletion)
	{
		focusNextPane(event.keyDown.keyCode == kbTab);
		clearEvent(event);
		return;
	}

	if (event.what == evMouseWheel)
	{
		passWheelToViewUnderMouse(event);
		return;
	}

	TGroup::handleEvent(event);

	if (event.what == evCommand && runCommand(event.message.command))
		clearEvent(event);
	else if (event.what == evKeyDown && event.keyDown.keyCode == kbEsc)
	{
		// Esc returns from any other pane to the list, and from the list to the repository this one was opened from
		if (current != _changes)
			_changes->select();
		else if (!_outerRepositories.isEmpty())
		{
			// Queued: carrying it out destroys this screen
			TEvent back{};
			back.what = evCommand;
			back.message.command = cmBackToOuterRepository;
			putEvent(back);
		}
		clearEvent(event);
	}
}

QStringList CommitScreen::repositoryPath() const
{
	return _outerRepositories + QStringList{ _repo->name() };
}

void CommitScreen::setCovered(const bool covered)
{
	if (covered)
	{
		_incomingCheckRequested = false; // Its dialog would open over the other repository; the header still states the outcome
		_covered.emplace(_activity);
		return;
	}

	_covered.reset();
	updateControls();
	_repo->refresh(); // The nested repository may have a new commit
}

void CommitScreen::changeBounds(const TRect& bounds)
{
	TGroup::changeBounds(bounds);
	layOut();
}

Boolean CommitScreen::valid(ushort command)
{
	if (command == cmQuit && refusedByWriteInFlight(QStringLiteral("Cannot exit yet"), QStringLiteral("exit")))
		return False;
	if (command == cmBackToOuterRepository && refusedByWriteInFlight(QStringLiteral("Cannot go back yet"), QStringLiteral("go back")))
		return False;
	return TGroup::valid(command);
}

bool CommitScreen::refusedByWriteInFlight(const QString& title, const QString& action)
{
	if (!_session || !_session->holdsWrite())
		return false;

	const bool pushRunning = _session->push().running();
	if (pushRunning)
		setLogShown(true); // It shows how far the push has got
	_prompts.notice(title, (pushRunning ? QStringLiteral("A push is running.") : QStringLiteral("An operation that changes the repository is running."))
		+ QStringLiteral(" Wait for it to finish, then %1.").arg(action));
	return true;
}

void CommitScreen::shutDown()
{
	if (_session)
	{
		_session->saveDraft();
		// The list reads the session's rows when it draws, and hiding the views below may draw it once more
		_changes->rowsAboutToBeReplaced();
		_refreshScheduler.reset();
		_session.reset();
	}
	TGroup::shutDown();
}

TPalette& CommitScreen::getPalette() const
{
	return screenPalette();
}

void CommitScreen::layOut()
{
	const int width = size.x, height = size.y;
	lock();
	_completionList->close(); // It is placed by the message editor's cursor

	int y = 0;
	place(_borders, getExtent());
	place(_header, { 0, y, width, y + 1 });
	++y;
	for (TextStrip* strip : { _readFailureStrip, _operationStrip, _detachedStrip, _newHeadStrip })
	{
		// The strips together leave the panes at least half of the screen
		const int rows = std::min(strip->rowsFor(width), std::max(height / 2 - y, 0));
		setShown(strip, rows > 0);
		if (rows > 0)
			place(strip, { 0, y, width, y + rows });
		y += rows;
	}

	const int top = y;
	const int paneRows = std::max(height - top, 0);
	setShown(_log, _logShown);
	// `frame` includes the pane's border, whose top row is the title's first. Adjacent frames share the line between them. A scroll bar is on the right line.
	const auto placePane = [this](TView* view, TScrollBar* scrollBar, const TRect& frame) {
		_borders->setFrame(view, frame);
		const int right = frame.b.x - 1, contentTop = frame.a.y + _borders->titleRows(view), bottom = frame.b.y - 1;
		place(view, { frame.a.x + 1, contentTop, right, bottom });
		if (scrollBar)
			place(scrollBar, { right, contentTop, right + 1, bottom });
	};
	if (width >= minTwoColumnWidth)
	{
		// Left: the changes over the message
		const int dividerX = (width - 1) / 2;
		const int messageRows = std::clamp(paneRows / 4, 3, 8);
		const int messageTop = height - 1 - messageRows - _borders->titleRowsFor(_message, dividerX + 1);
		placePane(_changes, _changesScrollBar, { 0, top, dividerX + 1, messageTop + 1 });
		placePane(_message, nullptr, { 0, messageTop, dividerX + 1, height });

		// Right: the diff over the push log
		const int logRows = std::clamp(paneRows / 3, 4, 12);
		const int logTop = _logShown ? height - 1 - logRows - 1 : height - 1;
		placePane(_diff, _diffScrollBar, { dividerX, top, width, logTop + 1 });
		if (_logShown)
			placePane(_log, nullptr, { dividerX, logTop, width, height });
	}
	else
	{
		// One column: the changes, the diff, the push log, the message
		const int messageRows = std::clamp(paneRows / 5, 2, 5);
		const int logRows = _logShown ? std::clamp(paneRows / 5, 3, 8) : 0;
		const int changesRows = std::clamp((paneRows - messageRows - logRows) * 3 / 10, 2, 12);
		const int messageTop = height - 1 - messageRows - _borders->titleRowsFor(_message, width);
		const int logTop = _logShown ? messageTop - logRows - 1 : messageTop;
		const int diffTop = top + 1 + changesRows;
		placePane(_changes, _changesScrollBar, { 0, top, width, diffTop + 1 });
		placePane(_diff, _diffScrollBar, { 0, diffTop, width, logTop + 1 });
		if (_logShown)
			placePane(_log, nullptr, { 0, logTop, width, messageTop + 1 });
		placePane(_message, nullptr, { 0, messageTop, width, height });
	}
	showNeededScrollBars();

	redraw(); // Also the borders and the background
	unlock();
}

void CommitScreen::showNeededScrollBars()
{
	for (TScrollBar* const scrollBar : { _changesScrollBar, _diffScrollBar })
		setShown(scrollBar, scrollBar->maxVal > scrollBar->minVal);
}

void CommitScreen::onRefreshed()
{
	if (!_changes->rowsReplaced() && TopView() != TProgram::application)
		_actedOnRowsGone = true;
	showNeededScrollBars();
	updateHeader();
	updateStrips();
	updateControls();
	// Even if the cursor's row did not change: the list may have emptied, or the content changed underneath
	showDiffForCurrentRow();
}

void CommitScreen::updateHeader()
{
	CommitHeader header = _session->header();
	header.repositoryName = repositoryPath().join(QStringLiteral(" > "));
	_header->setHeader(header);
	const int titleRowsBefore = _borders->titleRows(_message);
	_borders->setTitleDetails(_message, header.parent, {});
	if (_borders->titleRows(_message) != titleRowsBefore)
		layOut();
}

void CommitScreen::updateStrips()
{
	const CommitStrips strips = _session->strips();
	const std::array<int, 4> rowsBefore{ _readFailureStrip->rowsFor(size.x), _operationStrip->rowsFor(size.x), _detachedStrip->rowsFor(size.x),
		_newHeadStrip->rowsFor(size.x) };

	_readFailureStrip->setText(strips.readFailure);
	_operationStrip->setText(strips.operation);
	// The strip's action is a menu item here
	_detachedStrip->setText(strips.reattachAction.isEmpty() || strips.detached.isEmpty() ? strips.detached
		: strips.detached + QStringLiteral(" To do that now, use Put HEAD on a branch in the Commit menu."));
	_newHeadStrip->setText(strips.newHead);

	const std::array<int, 4> rowsNow{ _readFailureStrip->rowsFor(size.x), _operationStrip->rowsFor(size.x), _detachedStrip->rowsFor(size.x),
		_newHeadStrip->rowsFor(size.x) };
	if (rowsNow != rowsBefore)
		layOut();
	else
	{
		for (TextStrip* strip : { _readFailureStrip, _operationStrip, _detachedStrip, _newHeadStrip })
			strip->drawView();
	}
}

std::vector<CommitScreen::RowCommand> CommitScreen::rowCommands() const
{
	const ChangedFiles& files = _session->files();
	const std::vector<FileEntry> entries = _changes->entriesToActOn();
	const RowActions offered = rowActionsFor(entries);
	const bool checkable = std::ranges::any_of(_changes->rowsToActOn(), [&files](int row) { return files.isUserCheckable(row); });
	const bool nestedRepository = entries.size() == 1 && standsForNestedRepository(entries.front());
	const bool canAct = _session->canActOnList();
	return {
		{ cmToggleCheck, 0, checkable, true },
		{ cmOpenNestedRepository, 0, nestedRepository, true },
		{ cmAddToIndex, 1, offered.add, canAct },
		{ cmUnAdd, 1, offered.unAdd, canAct },
		{ cmMarkResolved, 1, offered.markResolved, canAct },
		{ cmAddToIgnoreFile, 1, offered.addToIgnoreFile, canAct },
		// No event is delivered while the editor has the terminal, and a push or another write would stand still for as long
		{ cmEditFile, 1, offered.edit, !_session->holdsWrite() },
		{ cmCopyPaths, 1, !entries.empty(), true },
		{ cmDeleteToTrash, 2, offered.deleteToTrash, canAct },
		{ cmDiscard, 2, offered.discard, _session->canDiscard() },
	};
}

void CommitScreen::showContextMenu(const TPoint where)
{
	// A command that is not possible now is shown disabled: a new item takes the command's state
	TMenuItem* items = nullptr;
	int lastGroup = 0;
	for (const RowCommand& row : rowCommands())
	{
		if (!row.offered)
			continue;

		TMenuItem& item = newRowCommandItem(row.command);
		if (!items)
			items = &item;
		else if (row.group != lastGroup)
			*items + newLine() + item;
		else
			*items + item;
		lastGroup = row.group;
	}
	if (items)
		popupMenu(where, *items, TProgram::application); // Queues the chosen command, as the menu bar does
}

void CommitScreen::updateControls()
{
	if (_covered)
		return; // The command states are one set for the application

	_controlsSetUnderModalView = TopView() != TProgram::application;
	const CommitControls controls = _session->controls();

	QStringList lineTotals;
	if (!controls.checkedLineTotals.empty())
	{
		const LineCounts total = controls.checkedLineTotals.total();
		lineTotals.push_back(QStringLiteral("+%1 -%2").arg(total.added).arg(total.removed));
	}
	_borders->setTitleDetails(_changes, controls.checkedSummary, lineTotals);

	setCommandEnabled(cmCommit, controls.canCommit);
	setCommandEnabled(cmCommitAndPush, controls.canCommitAndPush);
	setCommandEnabled(cmPush, controls.canPush);
	setCommandEnabled(cmPushOneByOne, controls.canPushOneByOne);
	setCommandEnabled(cmCheckIncoming, controls.canCheckIncoming);
	setCommandEnabled(cmUndoLastCommit, controls.canUndoLastCommit);
	setCommandEnabled(cmReattachHead, controls.canReattach);
	setCommandEnabled(cmAbortOperation, controls.canAbortOperation);
	setCommandEnabled(cmContinueOperation, controls.canContinueOperation);

	for (const RowCommand& row : rowCommands())
		setCommandEnabled(row.command, row.offered && row.possibleNow);
	setCommandEnabled(cmToggleMark, _changes->currentRow().has_value());
	setCommandEnabled(cmBackToOuterRepository, !_outerRepositories.isEmpty());
	setCommandEnabled(cmToggleRawDiff, _diff->showsDiff());

	// Not left to the application's idle(): a key read before then would meet the menu items' previous states
	if (commandSetChanged)
	{
		message(TProgram::application, evBroadcast, cmCommandSetChanged, nullptr);
		commandSetChanged = False;
	}
}

void CommitScreen::updateDiffTitle()
{
	const DiffDisplay::ItemInfo& item = _diff->item();
	QStringList details;
	for (const QString& detail : { _diff->showsRawDiff() ? QStringLiteral("raw diff") : QString{}, item.tag, item.size })
	{
		if (!detail.isEmpty())
			details.push_back(detail);
	}
	_borders->setTitleDetails(_diff, item.path, details);
}

void CommitScreen::showDiffForCurrentRow()
{
	_session->diffs().showRow(_changes->currentEntry());
}

void CommitScreen::setLogShown(const bool shown)
{
	if (shown == _logShown)
		return;

	_logShown = shown;
	// Turbo Vision moves the focus to the group's first pane whenever a pane is shown or hidden
	TView* const focusedBefore = current;
	layOut();
	if (focusedBefore == _log && !shown)
		_changes->select();
	else
		focusedBefore->select();
}

void CommitScreen::focusNextPane(const bool forwards)
{
	std::vector<TView*> panes{ _changes, _message, _diff };
	if (_logShown)
		panes.push_back(_log);

	const auto focused = std::ranges::find(panes, current);
	const size_t index = focused == panes.end() ? 0 : (size_t)(focused - panes.begin());
	panes[(index + (forwards ? 1 : panes.size() - 1)) % panes.size()]->select();
}

void CommitScreen::passWheelToViewUnderMouse(TEvent& event)
{
	for (TView* const view : std::initializer_list<TView*>{ _completionList, _changes, _changesScrollBar, _diff, _diffScrollBar, _log })
	{
		if (view->containsMouse(event))
		{
			view->handleEvent(event);
			break;
		}
	}
	clearEvent(event);
}

bool CommitScreen::runCommand(const ushort command)
{
	// A menu queues the chosen command by the states and the rows from when it opened
	if (!commandEnabled(command) || (_actedOnRowsGone && takesRows(command)))
		return false;

	switch (command)
	{
	case cmCommit: _session->commit(false); break;
	case cmCommitAndPush: _session->commit(true); break;
	case cmPush: _session->push().start(PushMode::Branch); break;
	case cmPushOneByOne: _session->push().start(PushMode::OneByOne); break;
	case cmRefresh:
		_session->incoming().setDue();
		_repo->refresh();
		break;
	case cmCheckIncoming:
		_incomingCheckRequested = true;
		_session->incoming().checkNow();
		break;
	case cmUndoLastCommit: _session->undoLastCommit(); break;
	case cmReattachHead: _session->reattachHead(); break;
	case cmAbortOperation: _session->abortOperation(); break;
	case cmContinueOperation:
		_session->continueOperationInTerminal([](const QString& program, const QStringList& arguments, const QString& workDir) {
			return runInTerminal(program, arguments, workDir, WaitForEnter::AfterFailure);
		});
		break;

	case cmToggleCheck: toggleCheck(_changes->rowsToActOn()); break;
	case cmToggleCheckUnderCursor:
		if (const std::optional<int> row = _changes->currentRow())
			toggleCheck({ *row });
		break;
	case cmCheckAllOrNone: _session->files().setAllChecked(_session->files().checkedCount() < _session->files().checkableCount()); break;
	case cmCheckModifiedOnly: _session->files().checkAllExceptUntracked(); break;
	case cmToggleMark: _changes->toggleMarkUnderCursor(); break;
	case cmAddToIndex: _session->addToIndex(_changes->entriesToActOn()); break;
	case cmUnAdd: _session->unAdd(_changes->entriesToActOn()); break;
	case cmMarkResolved: _session->markResolved(_changes->entriesToActOn()); break;
	case cmAddToIgnoreFile: addToIgnoreFile(); break;
	case cmDeleteToTrash: _session->deleteToTrash(_changes->entriesToActOn()); break;
	case cmDiscard: _session->discard(_changes->entriesToActOn()); break;
	case cmCopyPaths: copyPaths(); break;
	case cmEditFile: editFile(); break;

	case cmToggleRawDiff: _diff->toggleRawDiff(); break;
	case cmTogglePushLog: setLogShown(!_logShown); break;
	case cmOpenNestedRepository: openNestedRepository(_changes->entriesToActOn().front()); break; // Enabled for one row only
	case cmActivateRowUnderCursor: // Enter or a double click on a row
		if (const std::optional<FileEntry> entry = _changes->currentEntry(); entry && standsForNestedRepository(*entry))
			openNestedRepository(*entry);
		else
			_diff->select();
		break;
	default: return false;
	}
	return true;
}

void CommitScreen::toggleCheck(const std::vector<int>& rows)
{
	const ChangedFiles& files = _session->files();
	const bool allChecked = std::ranges::none_of(rows, [&files](int row) { return files.isUserCheckable(row) && !files.isChecked(row); });
	_session->files().setRowsChecked(rows, !allChecked);
}

void CommitScreen::addToIgnoreFile()
{
	const std::vector<FileEntry> entries = _changes->entriesToActOn();
	assert_and_return_r(entries.size() == 1, ); // The command is enabled for one untracked row only

	const std::vector<IgnorePattern> patterns = _repo->ignorePatternsFor(entries.front().path, entries.front().isUntrackedRepository);
	QStringList items;
	for (const IgnorePattern& pattern : patterns)
		items.push_back(pattern.text);
	if (items.isEmpty())
		return;

	std::optional<size_t> chosen;
	{
		const TerminalActivity::DialogScope dialogOpen{ _activity };
		chosen = chooseFromList(QStringLiteral("Add to %1").arg(_repo->ignoreFileName()), items, 0, {}, QStringLiteral("Add"));
	}
	// Events were delivered while the dialog was open
	if (chosen && _session->canActOnList())
		_session->addPatternToIgnoreFile(patterns[*chosen]);
}

void CommitScreen::copyPaths()
{
	QStringList paths;
	for (const FileEntry& entry : _changes->entriesToActOn())
		paths.push_back(entry.path);
	copyToClipboard(paths.join(u'\n'));
}

void CommitScreen::editFile()
{
	const std::vector<FileEntry> entries = _changes->entriesToActOn();
	assert_and_return_r(entries.size() == 1, ); // The command is enabled for one row only

	_session->saveDraft(); // The timer that stores it does not run while the editor has the terminal
	if (const std::expected<void, QString> edited = editFileInTerminal(QDir{ _repo->path() }.filePath(entries.front().path)); !edited)
	{
		_prompts.notice(QStringLiteral("Failed to open the editor"), edited.error());
		return;
	}
	_repo->refresh();
}

void CommitScreen::openNestedRepository(const FileEntry& entry)
{
	// A write's flow can ask the user something, and a covered screen must not
	const QString title = QStringLiteral("Cannot open the nested repository");
	if (refusedByWriteInFlight(title, QStringLiteral("open it")))
		return;

	const RepositoryLocation location = _repo->nestedRepositoryLocation(entry.path);
	const std::expected<RepositoryLocation, std::vector<ProcessResult>> found = findRepository(location.root);
	if (!found)
		_prompts.notice(title, noRepositoryMessage(location.root, found.error()));
	else if (!sameDirectoryOnDisk(found->root, location.root))
		_prompts.notice(title, notItsOwnRepositoryMessage(location.root)); // Its commands would act on the repository around it
	else if (onOpenNestedRepository)
		onOpenNestedRepository(*found);
}

void CommitScreen::reportIncomingCommits(const std::expected<std::vector<CommitRecord>, QString>& commits)
{
	const QString title = QStringLiteral("Incoming changes");
	if (!commits)
	{
		_prompts.notice(title, QStringLiteral("The check for incoming commits failed."), commits.error());
		return;
	}
	if (commits->empty())
	{
		_prompts.notice(title, QStringLiteral("The upstream has no commits that this branch lacks."), {}, UserPrompts::NoticeKind::Information);
		return;
	}

	QStringList lines;
	for (const CommitRecord& commit : *commits)
		lines.push_back(shortSha(commit.sha) + QStringLiteral("  ") + subjectOrPlaceholder(commit.subject()));
	_prompts.notice(title, QStringLiteral("Commits on the upstream that this branch lacks: %1").arg(_repo->state().behind), lines.join(u'\n'),
		UserPrompts::NoticeKind::Information);
}
