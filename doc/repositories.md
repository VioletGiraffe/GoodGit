# Opening a repository

## Opening a repository

Every way in resolves a path the same way, through `findRepository()` (two blocking local probes, git
first), so a mistyped argument, a chosen folder that is not a repository and a stored entry that has moved
all fail with one wording. They differ in which path is asked for.

The command line (`launchrequest`) is `gg [path]` for a commit window, or `gg --history [path...]` for the
history, narrowed to the given files and folders; a path naming the root narrows nothing. A file is looked up
from its folder. A path the user gave may reach the root through a junction or a subst drive the tool resolved, so
it is placed inside the repository by filesystem identity (`relativePathOnDisk`). An explicit request is taken
literally: where it names no repository, the program fails with an exit code, like any command line tool, unless
it was forwarded (see Instances). With no argument, the current directory is the first guess (started from a
shortcut it is wherever that pointed), falling through to the repository opened last and then to the welcome window, which states what the
application needs, asks for a folder, and lists the recent repositories in the panel the dock uses. A folder
dropped on a window opens like a chosen one. **No commit window exists without a repository**, so
`CommitWindow` never handles that case; the welcome window is the one that does. `View > Show Welcome
Screen` opens it at any time, and any open through `openRepositoryWindow()` closes it again. Closing the
last window quits.

On Windows the Explorer context menu (`shellmenu`, see `BUILD.md`) offers Commit in GoodGit and History in GoodGit on
files, folders, a folder's background and drives:
- Commit runs `gg` with the first selected item, History runs `gg --history` with all of them: the app resolves them
  as typed paths.
- Both show only when every selected item is in one repository, found by walking up to the nearest folder holding a
  `.git` entry (directory or file) or a `.hg` one. The menu runs no git or hg and keeps nothing between clicks.
- Neither shows on items inside `.git` or `.hg`, or on items without a filesystem path (inside a zip, a virtual
  folder). History does not show when its command line would exceed what `CreateProcess` takes.
- Whether a file is tracked is not checked: an untracked file's history is empty.

On macOS the same two commands are Finder services (`finderservices_mac`, declared in `Info.plist`), in Finder's
Services menu:
- They run the same requests, in the running GoodGit or in one macOS starts for them. A GoodGit started that way first
  opens the window a launch without arguments opens.
- A service cannot be hidden per selection: both show on every file and folder, and outside a repository the app
  reports that the path is not in one.
- macOS lists the services of an app in `/Applications`; a new or moved one may need a new login, or
  `/System/Library/CoreServices/pbs -update`, to appear.

One repository has one window: a second request raises the existing one. The open windows are the
registry; nothing else tracks them. Requests are matched by filesystem identity (`sameDirectoryOnDisk`, on
thin_io), so one repository reached both directly and through a subst drive or a junction finds its window
either way. Only the decisions an alias would break pay for that: the recent list's scans match on spelling,
where a wrong answer costs a duplicate row and not a second window.

One repository on disk is also one `Repository` object (`sharedRepository()`), matched the same way and held by
every window and dialog on it until the last one closes. They share:

- its state and refresh;
- its write lock: a write started in one window disables the writing actions of every other. The lock records
  which window holds it, and only that one cannot close until the write ends;
- its change watch (`refresh.md`): a write in one window reaches the others.

## Instances

On Windows the first instance of an installation in a user's session is the primary (cpputils
`PrimaryInstanceChannel`). A later launch hands its working directory and arguments to the primary and exits before
Qt starts, so a repository already open is raised rather than opened twice; the primary opens the launch as that
launch would have, and reports what it cannot open. A forwarded launch therefore exits with 0 whatever it named.
It also runs in the primary's environment: the launching shell's PATH and `GIT_*` or `HG*` variables do not apply.
The primary accepts launches from its first window opening until its event loop ends; a launch waits for one
still starting, and stands for election itself if the primary exits meanwhile.

Two instances can still run side by side: the smoke test and a command line that does not parse never forward (a
Qt option such as `-style` among them), a launch that cannot reach the primary in time runs on its own, and on macOS
and Linux every launch does. Instances share the settings store, so the recent list is written as one value, and the
repository, so a write is re-checked against the on-disk state before it runs (`refresh.md`).
