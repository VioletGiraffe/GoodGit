# The terminal UI (`tui/`)

`ggterm [path]` shows the commit view of the repository containing `path`, or the working folder, in a terminal, over SSH included.
On macOS and Linux it is also what `gg` starts for `--tui`, and where a window would not show on the user's screen: Linux without a
display, macOS over SSH (`terminalUiRequested()` in `app/src/main.cpp`; in the AppImage, `scripts/AppRun` first). A set `QT_QPA_PLATFORM`
keeps the GUI. On Windows `gg` cannot hand over: a GUI program has no access to the console it was started from.

It is a second front end over `core`, on Turbo Vision, and links QtCore alone: no display and no GUI libraries are needed.

Settings are the GUI's, under the same keys; ggterm has none of its own and no dialog to change them:
- It follows the git and hg executables, which new rows start checked, line-ending-only changes, the diff size limit, the tab width,
  message completion, and the startup action: with no path given, outside a repository, it opens the last repository if the GUI is set to.
- It records the repositories it opens in the shared recent list.
- An unsent message is shared too. Unlike the GUI, which stores it when its window closes, ggterm stores it within seconds of an edit: a
  dropped connection ends it without closing (`CommitSession::messageEdited()`).
- Settings for what it does not have (fonts, themes, the subject guide) have no effect.

Terminal code with nothing of GoodGit in it is in the `terminal-ui-support` submodule, shared with other applications: the dialogs, the
row list, terminal handling, the tests' pseudo-terminal. Turbo Vision is nested in it. Its [README](../terminal-ui-support/README.md)
has the Turbo Vision workarounds, and which keys reach a program on which terminals.

## Source map

| | |
|---|---|
| `main` | The command line, the settings' identity, the log file |
| `terminalapplication` | The event loop, the menus and the key bar, the stack of open repositories |
| `commitscreen` | The counterpart of `commitwindow`: holds the `Repository` and its `CommitSession`, lays the panes out, enables and carries out the commands |
| `changeslist` | The changed files: cursor, check boxes, marks |
| `diffview` | `DiffDisplay` as a scrolling text view with line numbers, for the processed and the raw diff |
| `messageeditor` | `CommitMessageText` on Turbo Vision's editor, with word completion from `core`'s `messagecompletion` |
| `completionlist` | The list of completions over the other panes. The editor keeps the focus and passes it its keys |
| `consolelogpane` | The push log, over `ConsoleLogLines` |
| `paneborders` | The panes' borders and titles, and the background: one view under all the panes, because neighbors share their lines |
| `screenviews` | The views that only show text: the header row, the notices |
| `terminalprompts` | `UserPrompts` and `ViewActivity`: the screen is active while no dialog is open over it |
| `terminalpalette` | The colors, as entries of Turbo Vision's palette chain |

## Event loop

- One thread. Turbo Vision owns the loop and no Qt event loop runs: `TerminalApplication::getEvent()` delivers Qt's events before every
  Turbo Vision event, so answers also arrive while a dialog is open.
- Nothing is delivered while an event queued with `putEvent()` waits: a dialog that an answer opens would take it.
- Objects deleted with `deleteLater()` go only from the application's own loop. Under a dialog, the code that asked for the deletion may
  still be running.
- Turbo Vision announces changed command states when it is idle. The screen announces them at once: a key read before that would meet
  the menu items' previous states.
- Turbo Vision restores the command states from when a dialog or a menu opened as it closes. A refresh or the end of a write meanwhile
  is undone by that, so the screen sets the states again before the next event is read (`CommitScreen::prepareForNextEvent()`).
- A command chosen in a menu is dropped if a refresh removed the rows it was offered for while the menu was open.
- The editor reports no edit, so the screen checks for one before every event is read.

## Nested repositories

- Enter on a submodule or an untracked repository opens it in a `CommitScreen` of its own over the current one. Esc in its list, or the
  Repository menu, goes back. The header row states the path: `GoodGit > qtutils`.
- The covered screen keeps its session, its place in the list and its message. To its background refreshes and checks it is inactive, as
  under a dialog, and it leaves the command states alone: Turbo Vision has one set for the application.
- Neither opening nor going back is possible while a write runs in the current repository: its flow can ask the user something, which
  must not appear over another repository.
- A submodule's folder without a repository of its own is refused: git would act on the repository around it.

## The terminal belongs to ggterm

- Child processes have no access to it (`Vcs::startChildrenWithoutControllingTerminal()`): ssh would read the keys the screen reads, and
  draw its prompt over the screen.
- ssh therefore cannot prompt in the terminal for a passphrase, a password or an unknown host key, and a push or a check that needs
  one fails. An ssh agent works, and for HTTPS a credential helper.
- Continue operation gives the terminal to its commands, as Edit does to the editor, so git's editor and its prompts work. Their output
  stays on screen until Enter where one fails, a stop at the next conflict included.
  - Text in the message pane is what the editor opens on, where a git rebase stopped before making its commit and everything is staged. ggterm
    then makes that commit, with the original author and date, and lets `rebase --continue` go on from it (`Repository::planContinue()`).
  - Everywhere else, and with the pane empty, the operation's own command runs alone and the pane is left as it is.
  - Options the rebase was started with (`--signoff`, `--gpg-sign`, `--committer-date-is-author-date`, `--ignore-date`) do not apply to a
    commit ggterm makes. Signing set in the git configuration does.
- Qt's messages go to `ggterm.log` in the temporary folder.

## Screen and keys

- From 100 columns the changes and the message have the left half of the screen and the diff the right one; below that all panes are
  stacked. The message has the focus at first, as in the GUI. Tab and Shift+Tab step through the panes, Esc goes to the changes. The
  mouse wheel scrolls the pane under the pointer.
- A double, highlighted outline marks the pane with the focus. A pane's scroll bar is on its right border, and only while there is
  something to scroll.
- The colors are the GUI's Blackout Violet, whatever theme the GUI is set to. Over SSH a terminal usually gets 256 colors, because ssh does
  not pass `COLORTERM` on: Turbo Vision then replaces each color with the nearest of those, and dark ones can change hue. Check a new dark
  color in both modes.
- The function keys are bound by menu items, so they work from every pane. Most terminals send Ctrl+Enter as Enter: F2 commits.
- The detached HEAD notice has the GUI's button. It takes clicks only, so it shows the key its command has in the Commit menu.
- Ctrl+S, Ctrl+P and Ctrl+R are second keys for commit, push and refresh, for a terminal that keeps the function keys.
- In the diff, `n` and `p` go to the next and the previous hunk, and `r` switches between the processed and the raw diff, as the
  Repository menu does from any pane. Left and Right scroll the diff and the push log sideways.
- In the message, a list of completions opens while typing, or with Ctrl+Space. Up and Down choose, Tab or a click takes the completion,
  Esc closes the list. Enter always starts a new line.
- Ctrl+C is Esc in a dialog or a menu, and exits elsewhere. The editor copies with Ctrl+Ins.
- An action on files takes the marked rows, or else the row under the cursor. Ins, Shift+Up, Shift+Down and Ctrl+click mark rows one at a
  time; a drag marks a range. Esc or a plain click removes the marks. Shift+click does nothing here: most terminals keep it for their own text selection.
- A right click in the list opens a menu with the actions its rows can take. As in the GUI, it acts on all the marked rows if the clicked
  one is marked; if not, the marks are removed and it acts on the clicked row. Some terminals keep the right click to themselves: every
  action is in the menu bar too.
- The key bar is full at 80 columns. A command without a place in it is in the menus.
- Edit (F4) gives the terminal to the program in `VISUAL` or `EDITOR` until it exits. No Qt event is delivered meanwhile, so Edit is
  disabled while a push or another write runs.
- A dialog's text that does not fit the screen scrolls with the arrow and page keys and the mouse wheel.

## What the GUI has and this does not

History, opening a file with the system's handler, jumps between a move's two ends, the message's subject guide, themes, settings.
