#include "commitscreen.h"
#include "changeslist.h"
#include "completionlist.h"
#include "consolelogpane.h"
#include "diffview.h"
#include "messageeditor.h"
#include "refreshscheduler.h"
#include "repositoryfactory.h"
#include "screenviews.h"
#include "terminalpalette.h"

#include "assert/advanced_assert.h"
#include "ctuidialogs.h"
#include "ctuiterminal.h"

#define Uses_TEvent
#define Uses_TKeys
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

// Commands on the rows the list acts on
[[nodiscard]] bool takesRows(ushort command)
{
	switch (command)
	{
	case cmToggleCheck:
	case cmToggleMark:
	case cmAddToIndex:
	case cmUnAdd:
	case cmMarkResolved:
	case cmAddToIgnoreFile:
	case cmDeleteToTrash:
	case cmDiscard:
	case cmCopyPaths:
	case cmEditFile:
	case cmOpenNestedRepository:
		return true;
	default:
		return false;
	}
}

} // namespace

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
	auto* const background = new FilledArea(getExtent(), spText);
	background->growMode = gfGrowHiX | gfGrowHiY;
	insert(background);
	_header = add(new HeaderRow(unplaced));
	// First: the other strips describe a state this one says could not be read
	_readFailureStrip = add(new TextStrip(unplaced, spErrorStrip));
	_operationStrip = add(new TextStrip(unplaced, spErrorStrip));
	_detachedStrip = add(new TextStrip(unplaced, spWarningStrip));
	_newHeadStrip = add(new TextStrip(unplaced, spWarningStrip));

	_columnDivider = add(new FilledArea(unplaced, spPaneTitle));
	_diffScrollBar = add(new TScrollBar(unplaced));
	_diff = add(new DiffView(unplaced, _diffScrollBar));
	_diffTitle = add(new PaneTitle(unplaced, QStringLiteral("Diff"), _diff));
	_log = add(new ConsoleLogPane(unplaced));
	_logTitle = add(new PaneTitle(unplaced, QStringLiteral("Push"), _log));
	_completionList = new CompletionList; // Inserted last
	_message = add(new MessageEditor(unplaced, *_completionList));
	_messageTitle = add(new PaneTitle(unplaced, QStringLiteral("Message"), _message, maxMessageTitleRows));

	_session = std::make_unique<CommitSession>(_repo, CommitSession::FrontEnd{ .prompts = _prompts, .message = *_message, .pushLog = *_log,
		.diffDisplay = *_diff, .activity = _activity, .hints = commitHints() });

	_changesScrollBar = add(new TScrollBar(unplaced));
	_changes = add(new ChangesList(unplaced, _changesScrollBar, _session->files()));
	_changesTitle = add(new PaneTitle(unplaced, QStringLiteral("Changes"), _changes));
	add(_completionList); // A view is drawn over those inserted before it

	_changes->onCursorRowChanged = [this] {
		showDiffForCurrentRow();
		updateControls();
	};
	_changes->onMarksChanged = [this] { updateControls(); };
	_diff->onContentChanged = [this] {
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
	_changes->select();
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
	setShown(_logTitle, _logShown);
	setShown(_log, _logShown);
	const bool twoColumns = width >= minTwoColumnWidth;
	setShown(_columnDivider, twoColumns);
	if (twoColumns)
	{
		// Left: the changes over the message
		const int leftWidth = std::clamp(width * 2 / 5, 40, 64);
		const int messageRows = std::clamp(paneRows / 4, 3, 8);
		const int messageTop = height - messageRows;
		const int messageTitleRow = messageTop - _messageTitle->rowsFor(leftWidth);
		place(_changesTitle, { 0, top, leftWidth, top + 1 });
		place(_changes, { 0, top + 1, leftWidth - 1, messageTitleRow });
		place(_changesScrollBar, { leftWidth - 1, top + 1, leftWidth, messageTitleRow });
		place(_messageTitle, { 0, messageTitleRow, leftWidth, messageTop });
		place(_message, { 0, messageTop, leftWidth, height });
		place(_columnDivider, { leftWidth, top, leftWidth + 1, height });

		// Right: the diff over the push log
		const int rightX = leftWidth + 1;
		const int logRows = _logShown ? std::clamp(paneRows / 3, 4, 12) : 0;
		const int diffBottom = _logShown ? height - logRows - 1 : height;
		place(_diffTitle, { rightX, top, width, top + 1 });
		place(_diff, { rightX, top + 1, width - 1, diffBottom });
		place(_diffScrollBar, { width - 1, top + 1, width, diffBottom });
		if (_logShown)
		{
			place(_logTitle, { rightX, diffBottom, width, diffBottom + 1 });
			place(_log, { rightX, diffBottom + 1, width, height });
		}
	}
	else
	{
		// One column: the changes, the diff, the push log, the message
		const int messageRows = std::clamp(paneRows / 5, 2, 5);
		const int logRows = _logShown ? std::clamp(paneRows / 5, 3, 8) : 0;
		const int changesRows = std::clamp((paneRows - messageRows - logRows) * 3 / 10, 2, 12);
		const int messageTop = height - messageRows;
		const int messageTitleRow = messageTop - _messageTitle->rowsFor(width);
		const int diffBottom = _logShown ? messageTitleRow - logRows - 1 : messageTitleRow;

		int row = top;
		place(_changesTitle, { 0, row, width, row + 1 });
		place(_changes, { 0, row + 1, width - 1, row + 1 + changesRows });
		place(_changesScrollBar, { width - 1, row + 1, width, row + 1 + changesRows });
		row += 1 + changesRows;
		place(_diffTitle, { 0, row, width, row + 1 });
		place(_diff, { 0, row + 1, width - 1, diffBottom });
		place(_diffScrollBar, { width - 1, row + 1, width, diffBottom });
		if (_logShown)
		{
			place(_logTitle, { 0, diffBottom, width, diffBottom + 1 });
			place(_log, { 0, diffBottom + 1, width, messageTitleRow });
		}
		place(_messageTitle, { 0, messageTitleRow, width, messageTop });
		place(_message, { 0, messageTop, width, height });
	}

	redraw(); // Also the background where a view left
	unlock();
}

void CommitScreen::onRefreshed()
{
	if (!_changes->rowsReplaced() && TopView() != TProgram::application)
		_actedOnRowsGone = true;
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
	const int titleRowsBefore = _messageTitle->rowsFor(_messageTitle->size.x);
	_messageTitle->setDetails(header.parent, {});
	if (_messageTitle->rowsFor(_messageTitle->size.x) != titleRowsBefore)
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

void CommitScreen::updateControls()
{
	if (_covered)
		return; // The command states are one set for the application

	_controlsSetUnderModalView = TopView() != TProgram::application;
	const CommitControls controls = _session->controls();

	QString lineTotals;
	if (!controls.checkedLineTotals.empty())
	{
		const LineCounts total = controls.checkedLineTotals.total();
		lineTotals = QStringLiteral("+%1 -%2").arg(total.added).arg(total.removed);
	}
	_changesTitle->setDetails(controls.checkedSummary, lineTotals);

	setCommandEnabled(cmCommit, controls.canCommit);
	setCommandEnabled(cmCommitAndPush, controls.canCommitAndPush);
	setCommandEnabled(cmPush, controls.canPush);
	setCommandEnabled(cmPushOneByOne, controls.canPushOneByOne);
	setCommandEnabled(cmCheckIncoming, controls.canCheckIncoming);
	setCommandEnabled(cmUndoLastCommit, controls.canUndoLastCommit);
	setCommandEnabled(cmReattachHead, controls.canReattach);
	setCommandEnabled(cmAbortOperation, controls.canAbortOperation);
	setCommandEnabled(cmContinueOperation, controls.canContinueOperation);

	// A row action is enabled while the rows it would take offer it and the repository's state allows it
	const std::vector<FileEntry> entries = _changes->entriesToActOn();
	const RowActions offered = rowActionsFor(entries);
	const bool canAct = _session->canActOnList();
	setCommandEnabled(cmToggleMark, !entries.empty());
	setCommandEnabled(cmCopyPaths, !entries.empty());
	// No event is delivered while the editor has the terminal, and a push or another write would stand still for as long
	setCommandEnabled(cmEditFile, offered.edit && !_session->holdsWrite());
	setCommandEnabled(cmOpenNestedRepository, entries.size() == 1 && standsForNestedRepository(entries.front()));
	setCommandEnabled(cmBackToOuterRepository, !_outerRepositories.isEmpty());
	setCommandEnabled(cmAddToIndex, offered.add && canAct);
	setCommandEnabled(cmUnAdd, offered.unAdd && canAct);
	setCommandEnabled(cmMarkResolved, offered.markResolved && canAct);
	setCommandEnabled(cmAddToIgnoreFile, offered.addToIgnoreFile && canAct);
	setCommandEnabled(cmDeleteToTrash, offered.deleteToTrash && canAct);
	setCommandEnabled(cmDiscard, offered.discard && _session->canDiscard());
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
	_diffTitle->setDetails(item.path, details.join(QStringLiteral("  ")));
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
