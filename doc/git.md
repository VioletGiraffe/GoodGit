# Git behavior

Facts about git, not about this app. Each was established by a probe, a source read, or a wrong assumption
that cost work; the ones that produced no code have nowhere else to live.

What the app does about these is in `invocation.md`, `encoding.md` and `refresh.md`. This
file states what git does; that one states the rules built on it.

Verified against git 2.37.1.windows.1; what writes the git directory and the `--ignored` modes, against
2.55.0.windows.3. Version floors are named where one is known.

## Version floors

`--pathspec-from-file=-` and `--pathspec-file-nul` arrived in 2.25 (January 2020), and set the floor the
README states. An older git rejects the option with a usage error before doing anything: exit code 129, in any locale.

## Paths

A path is bytes, not text in a known encoding. Git stores what the filesystem gave it.

- Git for Windows stores UTF-8 internally whatever the codepage. On Unix a path is whatever the filesystem
  holds, so the local 8-bit codec applies.
- Commit messages, author names and ref names are UTF-8 by git's own convention, whatever the paths are.
- Under `-z` git emits paths unquoted and gives a rename its own NUL-separated tokens, never the ` -> `
  syntax, so a filename containing ` -> ` stays unambiguous. It is the only output free of quoting.
- Outside `-z` a path is quoted for either of two reasons, and `core.quotepath=false` disposes of one: it
  stops the escaping of bytes outside ASCII. The other holds whatever the setting says: a path containing
  `"`, `\` or a control character is C-quoted, each side of a `diff --git` header independently, and the
  rename and copy lines with it.
- argv on Windows caps near 32 KB, so a long path list travels through
  `--pathspec-from-file=- --pathspec-file-nul` on stdin. A commit message has no length bound at all and
  goes through a temp file.

## Output formats

| query | record layout |
|---|---|
| `status --porcelain=v2 -z`, rename | `2` record followed by its origin path as a bare NUL token |
| `status --porcelain=v2 -z`, unmerged | `u <XY> <sub> <m1> <m2> <m3> <mW> <h1> <h2> <h3> <path>`; path is everything past the tenth space |
| `diff --name-status -z` | `<letter>\0<path>\0`, or `<R\|C><score>\0<old>\0<new>\0` |
| `diff --raw -z` | `:<oldmode> <newmode> <oldsha> <newsha> <letter>\0<path>\0` |
| `diff-index --cached --raw -z` | `:<treemode> <indexmode> <treesha> <indexsha> <letter>\0<path>\0` |
| `diff --numstat -z` | `<added>\t<removed>\t<path>\0`, or `<added>\t<removed>\t\0<old>\0<new>\0` |
| `ls-files -s` | `<mode> <sha1> <stage>\t<path>` |
| `ls-tree` | `<mode> <type> <sha>\t<path>` |
| `packed-refs` | `<sha> <ref>` per line; a peeled tag adds a `^<sha>` line naming no ref |
| `rev-list --parents` | `<sha> <parent>...` per line |

Mode 160000 on either side of a raw record is a gitlink, so that row is a submodule.

Other format facts:

- `%B` carries a trailing newline, and a `log` format separator can occur inside a message, so the tail must
  be rejoined rather than treated as a field.
- `--no-ahead-behind` prints `+? -?` where the counts would be, so presence must come from parsing the
  numbers and not from the key being there.
- `ls-files --others` without `--directory` lists untracked files one by one, but stops at a directory holding
  a repository and lists the directory itself with a trailing slash: the only mark of an untracked repository.
- **`--ignored` does not mean "matched by an ignore pattern".** `status --ignored` in its default mode
  (`traditional`) and `ls-files --others --ignored --directory` report a directory whose untracked contents
  all happen to be ignored as the directory itself, although a new file in it may be untracked: with `*.o`
  ignored, `junk/` holding only `z.o` is listed as `junk/`.
- `status --ignored=matching` lists a directory only when a pattern matches the directory itself. A
  directory holding a tracked file is never listed whole in either mode: its ignored contents are listed
  instead, a level down.
- `diff --name-status HEAD` never reports `U` during a merge. A UU path shows as `M`; a UD path, whose
  worktree content equals HEAD, does not appear at all. The unmerged index entries are the only complete
  record of which paths are conflicted.
- `diff` cannot distinguish a conflict from an edit. Staging a path drops its unmerged entries, which is the
  whole of git's record that a resolution happened.
- Into a pipe git prints nothing until it finishes. `--progress` makes it emit as it goes, as carriage
  returns rewriting one line.
- `-S` counts occurrences and takes its term literally. `-G` matches patch lines with a regex that
  `--fixed-strings` does not apply to, so a term must be escaped - an unescaped `foo(` aborts the query.
- `log` default ordering only guarantees that a commit comes above the child it was first reached through.
  `--date-order` and `--topo-order` guarantee it against every child; the former then sorts by commit date, the
  latter lists each line of history as one block.
- `--first-parent` limits which commits a walk lists, not what it prints about them: `--parents` still prints
  every parent of a merge, and `--boundary` every excluded one.
- `--all` means every ref under `refs/`, `refs/stash` and `refs/notes` included. `--branches --tags
  --remotes HEAD` is the same set without those two, and names a detached checkout, which is on no branch.
- A revision named like a path in the worktree is an ambiguous argument unless `--` follows it, so the walks always
  pass one.
- `@{upstream}` among a walk's revisions fails the whole walk on a detached HEAD, a branch with no upstream, or one
  whose upstream ref is gone; `--ignore-missing` does not cover it. `rev-parse --verify -q @{upstream}` tests for it
  quietly.
- `--follow` tracks one path and rewrites it at each rename it crosses, for the whole walk and not just for
  the tip that crossed the rename. With several starting revisions it therefore carries a path onto a line of
  history that never held it: with `A` renaming `f`->`g` and `B` renaming `f`->`h`, `log --all --follow -- h`
  lists `A`'s rename of `f`, which never touched `h`.

## The git directory on disk

- `HEAD` holds either a sha (detached) or `ref: <name>`. That ref is a loose file under the git dir or a
  line of `packed-refs`.
- `packed-refs` lives in the **common** directory, not in a linked worktree's own git dir. A worktree whose
  ref is packed cannot have its head resolved from its own git dir alone.
- A submodule's `.git` is a file, not a directory.
- **The global ignore file while `core.excludesFile` is unset**: `$XDG_CONFIG_HOME/git/ignore` if that variable is set, whether
  or not the file exists; else, in Git for Windows, `%APPDATA%\Git\ignore` if it exists; else `~/.config/git/ignore`. Set to an
  empty value, `core.excludesFile` means no such file. On Windows `~` is `HOME`, then `HOMEDRIVE` + `HOMEPATH`, then
  `USERPROFILE`, so `git config --path --default` should expand it.
- The empty tree is resolvable in every repository without being written: its sha depends only on the hash
  algorithm, and `hash-object -t tree --stdin` yields it.
- **`git status` writes `index`** after a working-tree file's stat changes, to update the cached stat data.
  `--no-optional-locks` stops that. With it, `status`, `diff`, `ls-files` and `log` write nothing in the
  git directory, except where one of these is in use:
  - `core.fsmonitor`: a cookie file created and deleted in `fsmonitor--daemon/cookies/`.
  - `core.splitIndex`: a new modification time for `sharedindex.<sha>`.
  - Git LFS: temporary files in `lfs/tmp/`, seen with a modified LFS file in the tree.

What each operation writes in the git directory, `objects/` and `logs/` aside:

| operation | writes |
|---|---|
| `add` | `index` |
| `commit` | `refs/heads/<branch>`, `index`, `COMMIT_EDITMSG` |
| `push` | `refs/remotes/<remote>/<branch>`; with `-u`, also `config` |
| `fetch` | `FETCH_HEAD`, rewritten even when nothing was fetched |
| `stash` | `refs/stash`, `index`, `ORIG_HEAD` |
| `gc` | `packed-refs`, deleting the loose refs it packed |

## Operations in progress

Each leaves a marker in the git directory:

| operation | marker | ends with |
|---|---|---|
| merge | `MERGE_HEAD` | `merge --abort` |
| cherry-pick | `CHERRY_PICK_HEAD` | `cherry-pick --abort` |
| revert | `REVERT_HEAD` | `revert --abort` |
| rebase | `rebase-merge`, or `rebase-apply` without `applying` | `rebase --abort` |
| am | `rebase-apply/applying` | `am --abort` |
| bisect | `BISECT_LOG` | `bisect reset` |

An operation started mid-bisect owns the commit until it ends, so the conflict-resolution markers must be
tested before `BISECT_LOG`.

**`git am` and `git rebase` share `.git/rebase-apply`.** The file inside says which wrote it: `applying` for
am, `rebasing` for rebase. Testing only for the directory reports an interrupted am as a rebase, and
`git rebase --abort` then fails with `fatal: It looks like 'git am' is in progress. Cannot rebase.`

**A multi-commit `cherry-pick A..B` or `revert A..B` keeps state the markers above do not cover.**
`.git/sequencer/` holds `todo`, `head` and `abort-safety`. After a plain `git commit` resolves a stopped
pick, `CHERRY_PICK_HEAD` is gone but `.git/sequencer` remains with the rest of the picks; `git status` still
reports "Cherry-pick currently in progress", and `cherry-pick --continue` still works. The first word of
`todo` (`pick` or `revert`) says which command owns the sequencer.

## Continuing an operation

- **`git rebase --continue` requires an editor and has no `--no-edit`.** It resolves one in git's usual
  order - `GIT_EDITOR`, then `core.editor`, then `VISUAL` and `EDITOR` - so an unpinned call inherits
  whatever the machine configures. A GUI editor with a wait flag is the common developer setting, and that
  **blocks until a window is closed** rather than failing. An editor that exits non-zero fails instead, with
  "There was a problem with the editor". `GIT_EDITOR=true` completes the command, keeping the stopped
  commit's message unchanged.
- `git var GIT_EDITOR` reports which editor git would resolve, without running it.
- **A step's commit can be made by hand before `git rebase --continue`**, which then goes on without opening an editor for it. This works
  where the merge backend stopped before committing: `REBASE_HEAD` exists and `rebase-merge/amend` does not. A squash or an `edit` stop
  has `amend`; the apply backend fails with nothing left to commit.
  - A plain `git commit` there makes the user the author, dated now: the author and date are `REBASE_HEAD`'s to pass on.
  - `--continue` runs no pre-commit or commit-msg hooks for the commits it makes; `git commit` does, unless given `--no-verify`.
  - `--continue` refuses over unstaged changes outside submodules, also after such a commit was made.
- `git cherry-pick --continue --no-edit` needs no editor.
- `git merge --continue` rejects `--no-edit` outright ("--continue expects no arguments"). A merge is
  finished by committing.
- `GIT_TERMINAL_PROMPT=0` stops a credential miss from hanging on a prompt. It does not cover editors, and
  Git Credential Manager's own GUI is unaffected by it.

## Unborn HEAD

- `status --porcelain=v2 --branch` reports `branch.oid` as `(initial)`, and omits the `ab` field for want of
  a commit rather than for want of an upstream ref.
- Any query naming `HEAD` fails. The empty tree stands in for it: every change reads as an addition against
  it, which is also what the first commit's diff against its parent tree would show.
- `reset --pathspec-from-file=- --pathspec-file-nul` succeeds against an unborn HEAD, exit 0. It unstages
  exactly the named paths and leaves the files on disk. No special handling is needed for the no-HEAD case.

## Index

- `git commit` takes the whole index, so a path-limited commit has to make the index hold exactly that
  commit and restore it afterwards.
- `git add` fails on a path that is in neither the working tree nor the index.
- With `core.filemode` off, only the index records a file's mode, so re-adding a cleared entry from the
  working tree loses it. `update-index --index-info` restores it.
- `git restore` updates a submodule's working tree only with `--recurse-submodules`: without it, restoring a
  gitlink resets its index entry alone. With it, every submodule the pathspec covers is checked out at the
  recorded commit, detached.
- `submodule.recurse=true` turns on `--recurse-submodules` for every command that has the option, and reaches
  the git processes a command starts: `merge --abort` resets through one. An unset `fetch.recurseSubmodules`
  follows it too, in place of its `on-demand` default.

## Submodules

- `git status` reports a submodule holding its own commits as modified, with no flag needed.
- A submodule's recorded commit is published if any remote reaches it; git's own on-demand test is whether
  no remote does. A commit this clone does not have came from a remote, so a remote has it.
- A push inside a submodule publishes its recorded commit only if that commit is on a branch and that branch
  contains it.
- Children must be pushed before their parent: the parent's tree references commits living in its children.

## Pushing

- A push fast-forwards a remote branch only to a commit descending from its tip. On the first-parent line,
  `rev-list --first-parent --ancestry-path <upstream>..<branch>` lists exactly those; a commit before a merge of the
  upstream is not among them.
- `%(push:remoteref)` reads empty under every `push.default`, so the ref a plain push updates on the remote cannot be
  read. `%(push)`, the remote-tracking ref it updates, can; it is empty under `push.default=nothing`.
- A push of `<sha>:<ref>` updates the remote-tracking ref as a plain push does.
- `--recurse-submodules=check` works with a `<sha>:<ref>` refspec: the push fails while a submodule commit the pushed
  commits reference is on no remote of that submodule.
- Of two pushes moving one ref of one remote at the same time, the remote rejects one, even where both push the same
  commit (a repository on disk answers `incorrect old value provided`). One after the other, the second finds
  everything up to date.
- `%(push:remotename)` is the remote a plain push of a branch contacts, and empty where no configuration names one: the
  push then goes to `origin`. `remote get-url --push --all <remote>` lists the URLs, with `pushurl` and `pushInsteadOf`
  applied.

## Probing git locally

A shell profile or an agent harness may already export the variable under test. `GIT_EDITOR=true` makes
every editor-dependent command look as though it needs no editor. Clear it per command - `env -u GIT_EDITOR
git ...` - before concluding anything about editor behavior.

## Corrections

Each of these was assumed to be otherwise, and acted on or nearly acted on:

- **`git rev-parse --show-toplevel` does not echo the traversed spelling.** Reached through a junction or a
  `subst` drive, it returns the real path, so a root git resolved is already canonical.
- **`git reset` against an unborn HEAD needs no special handling.** See above.
- **The marker files are not a complete test for cherry-pick and revert.** The sequencer outlives
  `CHERRY_PICK_HEAD`; see Operations in progress.
- **An `--ignored` listing is not the set of directories ignored as a whole.** It also lists directories
  holding only ignored files; see Output formats.
- `QFileInfo::canonicalFilePath()` resolves neither a junction, a `subst` drive, nor a second mount of one
  volume in Qt 6.11.2. A Qt fact, not a git one, and the first thing a path-identity question runs into.
