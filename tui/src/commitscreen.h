#pragma once

#include "commitsession.h"
#include "terminalprompts.h"

#define Uses_TGroup
#define Uses_TScrollBar
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class ChangesList;
class CompletionList;
class ConsoleLogPane;
class DiffView;
class HeaderRow;
class MessageEditor;
class PaneBorders;
class RefreshScheduler;
class TextStrip;
class TMenuItem;

// The commands the application's menus and status line post; the screen carries them out, and enables each while it can.
// Below 256: Turbo Vision can disable no other command. See changeslist.h for 200 to 202.
inline constexpr ushort cmCommit = 210, cmCommitAndPush = 211, cmPush = 212, cmPushOneByOne = 213, cmRefresh = 214, cmCheckIncoming = 215,
	cmUndoLastCommit = 216, cmReattachHead = 217, cmAbortOperation = 218, cmCheckAllOrNone = 219, cmCheckModifiedOnly = 220, cmToggleMark = 221,
	cmAddToIndex = 222, cmUnAdd = 223, cmMarkResolved = 224, cmAddToIgnoreFile = 225, cmDiscard = 226, cmCopyPaths = 227, cmTogglePushLog = 228,
	cmEditFile = 229, cmOpenNestedRepository = 230, cmContinueOperation = 232, cmToggleRawDiff = 233;
// The key the Commit menu binds to cmReattachHead, as the menu and the detached strip's button show it
inline constexpr const char* reattachHeadKeyText = "Alt-B";
// Carried out by the application: it destroys the screen that has the focus
inline constexpr ushort cmBackToOuterRepository = 231;

// A new menu item for a command on the rows the list acts on: the same text in the menu bar and in the list's context menu.
// The menu it is added to owns it.
[[nodiscard]] TMenuItem& newRowCommandItem(ushort command);

// One repository's commit view, filling the desktop: the header row, the notices under it, and the panes - the changed files,
// the diff of the file under the cursor, the commit message, and the push log while it is shown.
// Holds the repository and its CommitSession: shows what the session computes, and calls its flows with the rows the list acts on.
class CommitScreen final : public TGroup
{
public:
	// `outerRepositories`: the names of the repositories this one was opened from, the outermost first
	CommitScreen(const TRect& bounds, const RepositoryLocation& location, QStringList outerRepositories);

	// Called with a submodule or an untracked repository to open over this screen
	std::function<void(const RepositoryLocation& nested)> onOpenNestedRepository;
	// This repository's name after those it was opened from
	[[nodiscard]] QStringList repositoryPath() const;
	// Must be true while another screen is over this one: the command states then belong to that screen, and nothing refreshes here
	void setCovered(bool covered);

	// Must be called before every event is read: brings the commands' states up to date.
	// Turbo Vision's editor reports no edit, and closing a dialog or a menu restores the states from when it opened.
	// eventPending: an event waits to be delivered, such as the command chosen in a menu that just closed.
	void prepareForNextEvent(bool eventPending);

	void handleEvent(TEvent& event) override;
	void changeBounds(const TRect& bounds) override;
	// cmQuit and cmBackToOuterRepository are refused, after a notice, while a write is in flight: its answer would arrive after the screen is gone
	Boolean valid(ushort command) override;
	// Keeps the unsent message for the next session
	void shutDown() override;
	TPalette& getPalette() const override;

private:
	// Gives every view its place for the screen's size, the notices' texts and whether the push log is shown
	void layOut();
	// Hides a scroll bar with nothing to scroll: the pane's border shows in its place
	void showNeededScrollBars();
	void onRefreshed();
	void updateHeader();
	void updateStrips();
	struct RowCommand
	{
		ushort command;
		int group; // The context menu separates the groups
		bool offered; // The rows can take the action
		bool possibleNow; // The repository's state allows it
	};
	// The context menu's commands in its order, for the rows the list acts on
	[[nodiscard]] std::vector<RowCommand> rowCommands() const;
	void showContextMenu(TPoint where);
	// The pane titles' counts and the commands' enabled states
	void updateControls();
	void updateDiffTitle();
	void showDiffForCurrentRow();
	void setLogShown(bool shown);
	void focusNextPane(bool forwards);
	// Turbo Vision itself offers the wheel to every view in turn, wherever the mouse is
	void passWheelToViewUnderMouse(TEvent& event);
	// False for a command that is not the screen's
	bool runCommand(ushort command);
	void toggleCheck(const std::vector<int>& rows);
	void addToIgnoreFile();
	void copyPaths();
	void editFile();
	void openNestedRepository(const FileEntry& entry);
	// Shows a notice and returns true while a write is in flight. `action` completes "Wait for it to finish, then ...".
	bool refusedByWriteInFlight(const QString& title, const QString& action);
	void reportIncomingCommits(const std::expected<std::vector<CommitRecord>, QString>& commits);

private:
	const std::shared_ptr<Repository> _repo;
	TerminalActivity _activity;
	TerminalPrompts _prompts{ _activity };
	const QStringList _outerRepositories;
	std::optional<TerminalActivity::DialogScope> _covered; // Set while covered: to the refreshes and checks, a screen over this one is a dialog

	// The views, owned by the group
	PaneBorders* _borders = nullptr; // Under the others
	HeaderRow* _header = nullptr;
	TextStrip* _readFailureStrip = nullptr;
	TextStrip* _operationStrip = nullptr;
	TextStrip* _detachedStrip = nullptr;
	TextStrip* _newHeadStrip = nullptr;
	ChangesList* _changes = nullptr;
	TScrollBar* _changesScrollBar = nullptr;
	MessageEditor* _message = nullptr;
	DiffView* _diff = nullptr;
	TScrollBar* _diffScrollBar = nullptr;
	ConsoleLogPane* _log = nullptr;
	CompletionList* _completionList = nullptr; // Over the others while open

	// Destroyed in shutDown(), before the views they write to
	std::unique_ptr<CommitSession> _session;
	std::unique_ptr<RefreshScheduler> _refreshScheduler;

	bool _logShown = false;
	bool _controlsSetUnderModalView = false; // updateControls() ran under an open dialog or menu, whose closing undoes its command states
	bool _actedOnRowsGone = false; // A refresh under an open menu removed the rows its commands were offered for
	bool _incomingCheckRequested = false; // The user asked for the check in flight: its outcome is reported in a dialog
};
