# Mercurial behavior

Facts about Mercurial, not about this app. Each was established by a probe, a read of hg's own Python
sources, or a wrong assumption that cost work; the ones that produced no code have nowhere else to live.

What the app does about these is in `invocation.md`, `encoding.md` and under Backends in `ARCHITECTURE.md`. This
file states what hg does; that one states the rules built on it.

Verified against Mercurial 7.2.2 on Windows. Version floors are named where one is known.

## Invocation

- `HGPLAIN=1` removes localisation, user aliases and defaults rewriting the command.
- **hg line-buffers stdout only when it is a tty.** Into a pipe its status text waits in an 8 KB buffer until
  the process exits, so a long command's log arrives all at once. Only stderr is flushed per write.
- The progress meter is the exception: it prints to stderr, and needs both `HGPLAINEXCEPT=progress` (HGPLAIN
  suppresses it) and `progress.assume-tty=True` (a pipe is not a tty).
- The push, whose log streams, passes `ui.message-output=stderr` so its status text arrives live, and shortens
  the meter's `progress.delay` and `progress.changedelay` (seconds, floats).
- The user's extensions must **not** be disabled: a repository may need one (largefiles, lfs) to be readable
  at all.
- A fresh `hg` process pays interpreter startup on every call. A command server (`hg serve --cmdserver pipe`)
  pays it once, then runs one command per request.
- `-T json` output changes its field set under `-q` or `-v`, so neither may be combined with it.
- `diff.nobinary=True` makes a binary file's diff a one-line note. Without it `--git` mode emits a base85
  patch.
- A long path list travels in a temp file passed as `listfile0:<file>`, and a commit message in a temp file.

**Exit code 1 means "nothing to report", not failure**: no incoming changesets, none outgoing, no search
hits, nothing to push.

## Encoding

- **hg writes and reads the local 8-bit encoding** - the ANSI codepage on Windows - unlike git, which is
  UTF-8 everywhere. This covers command output, argv, `listfile0` contents, and `.hgsub`/`.hgsubstate`,
  which hg reads in that encoding too.
- Encoding argv as local 8-bit matches what hg itself does with argv on Windows. A path the ANSI codepage
  cannot represent is a limitation hg shares, not one a caller introduces.
- **`-T json` is the exception**: hg escapes it to ASCII. A path byte the local encoding cannot decode
  arrives as a lone surrogate U+DC80..DCFF - hg's utf8b scheme - in raw WTF-8, which fails a strict JSON
  parse of the whole document. In WTF-8 those code points are `ED B2..B3 80..BF`, and an `ED B2`/`ED B3`
  pair is never valid UTF-8, so the sequences are findable. Mapping such a surrogate back to its byte
  round-trips the path through a pathspec unharmed.
- A branch name the local encoding cannot hold prints with `?` in it (`hg branch`); `log -r 'wdir()' -T json` gives it whole.

## Output formats

- `incoming` and `outgoing` print `comparing with ...` before their JSON, and no JSON at all when they found
  nothing. The array begins on a fresh line, unlike a bracket inside a remote path.
- `incoming` lists oldest first unless passed `--newest-first`. Its `-l` limits only what it prints: every
  incoming changeset is transferred regardless (`cmd_impls/incoming.py`).
- `incoming -r <name>` resolves the name on the remote, in one request, and transfers nothing where that changeset is known
  here. A bookmark or a tag of that name comes before the branch, whose tip it is otherwise; a hash prefix comes last.
- `incoming -b <branch>` takes every head of the branch, the closed ones included, with a request for each. `-b .` is the
  working directory's branch, also where its name does not fit the local encoding.
- A name the remote does not have fails with "unknown revision '...'" for `-r` and "unknown branch '...'" for `-b`. The
  first message is the remote's, in the remote's encoding.
- Dates are `[seconds since the epoch, seconds *west* of UTC]`. Most time APIs count east.
- `user` is `Name <email>`.
- `tip` is not a stable label: it names whichever changeset is newest.
- **hg has no `--numstat`.** `diff --stat` scales its bars to the widest file, so line counts have to come
  from the diff lines themselves.
- `--git` names renames and binary files instead of printing every line as added. hg **records** copies
  rather than inferring them, so `--git` prints the old path without being asked to detect anything.
- `-Z` is git's `--ignore-cr-at-eol`.
- `cat --decode` applies the `[decode]` filters, so bytes arrive as a working tree would hold them.
- A file missing from disk stays in the dirstate until its removal is recorded, so `hg diff` reports no
  change for it. Diffing the parent against null is the removal such a row would commit.

## Querying history

- `log -f` walks the ancestors of `.` (or of `-r`) only. A plain `hg log` lists every changeset, unrelated
  heads included.
- With a path, `-f` also follows that file across renames. It aborts where the revision it starts from lacks the
  file: "cannot follow file not in parent revision". It lists only that revision's ancestors, so a later changeset
  deleting the file is missing; `follow(P, S)` united with `S::` and `file(P)` lists it.
- `file(P)` is answered from P's own revlog and stays cheap over any history. `contains(P)` reads a manifest per
  changeset, about 1 ms each, so it belongs behind `file(P)` in an `and`. `last(ancestors(X) and ...)` is evaluated
  lazily from X down, but reaching an old match still walks every changeset between, about 13 microseconds each: 0.4 s on a
  30,000-changeset history. `follow(P, X)` with P present in X walks P's revlog alone and costs no more than a plain log.
- `ancestors(X)` comes out oldest first: a log view wants `reverse(ancestors(X))`. A bookmark or branch name is a
  revset symbol, quoted, since an unquoted one takes only a few punctuation characters.
- `branches -T json` lists the open named branches at their heads, `current` marking the working directory's;
  closed ones need `-c`.
- **`hg grep` has no fixed-string mode**, so a search term must be escaped. `-f` confines it to the walked
  line of history; without it every head is searched.
- A revset union comes out oldest first, the opposite of a log view's order.
- `only(., X)` is what the working directory's parent has and X does not.
- No documented revset walks first parents only; `_firstancestors` is internal.
- Every changeset is draft where nothing is configured to push to, so a draft count is only meaningful with
  a path configured.

## Ignore syntax

Unlike git's:

- **`#` starts a comment anywhere in a line**, not only at its start. `\#` is a literal `#`: comment removal runs on the raw
  line and unescapes it before the pattern is parsed. There is no `!` negation.
- Trailing whitespace is stripped from every line, and no escape survives it. A pattern that must end in whitespace
  ends in a one-character class instead: `foo[ ]`.
- A line starting with a syntax name takes that syntax: `include` and `subinclude` even without their colon. A
  pattern for a file named `include` is written `[i]nclude`.
- **On Windows, a backslash escape in a glob does not work**: `foo\[1\].txt` does not match `foo[1].txt`. A
  one-character class does: `foo[[]1].txt`. Python warns "Possible nested set" when it compiles `[[]`; the match is
  still right.
- In a glob, `{` opens an alternation group; `}` and `,` are special only inside one, and `]` only closes a set.
- Lines before the first `syntax:` declaration are **regular expressions**.
- In a `glob` section a pattern matches in any directory. Only `rootglob` anchors it to the repository root.
- A directory pattern needs no trailing slash: hg matches any leading part of a path.

## The .hg directory

- **dirstate-v1** opens with the two parent nodes, 20 bytes each. A null parent is twenty zero bytes.
- **dirstate-v2** puts the parents behind a docket file instead. A repository with
  `format.use-dirstate-v2=1` aborts every command where hg has no Rust extension available.
- Directory existence does not identify a repository: hg queried in a marker-less directory resolves upward
  and answers for the parent.
- **hg resolves its working directory before it looks upward for `.hg`**, on Windows too (`encoding.getcwd`), junctions
  included: in a folder that is a link, it finds the repository around the link's target, not the one around the link. `hg root`
  prints that resolved path, in its letter case on disk.
- `format.use-dirstate-tracked-hint` (off by default) adds `.hg/dirstate-tracked-hint`, which changes when
  the set of tracked files changes. It is written after the dirstate, not atomically with it.

**Read-only commands write in `.hg`.** hg has no equivalent of git's `--no-optional-locks`:

- `status` re-records as clean a tracked file whose stat changed but whose content did not (touched,
  rewritten identically, just committed), once its mtime is old enough to trust, and writes the dirstate
  (`context._checklookup`, `_poststatusfixup`). It takes the wlock without waiting and skips the write when
  the lock is held.
- Each such change costs one or two dirstate writes over the following runs; `status` on an unchanged tree does
  not write the dirstate.
- `status` creates and deletes `.hg/tmp*` files on every run, an unchanged tree included, and in each subrepo's
  `.hg` too. On Windows hg renames a file to `<name>-<hex>` before deleting it.
- `log -r 'wdir()'` does not perform that write.
- The Rust status can mark the dirstate dirty by itself. It is skipped on case-insensitive filesystems
  (`dirstate.use_rust_status`), so default Windows and macOS installs run only the Python path.
- `log` writes caches under `.hg/cache/`: the first one after a commit writes `tags2-visible`.

**Replacing the dirstate: on Windows, `.hg/dirstate` is missing for a moment each time hg writes it.** hg writes a
temporary file, deletes the old dirstate, then renames the new one into place (`windows.rename`). The gap is
usually under a millisecond. On POSIX the rename replaces the file atomically.

- **A command that reads the dirstate in the gap gives a wrong answer, mostly without an error**: a missing dirstate
  is what a repository without a commit has. `log -r .` answers the null changeset, and `status` lists tracked files
  as untracked.
- The writer can be a read-only command: `status`, in the cases above, and `diff`, which runs the same check. Right
  after a commit, repeated `status` runs rewrote the dirstate every time for up to about half a second.
- So queries that run in parallel can spoil each other's answers. A refresh runs `status` beside `log -r .` in the
  repository and in each subrepo. It showed the repository as having no commits, a subrepo's pointer as moved, or a
  tracked file as untracked.
- `HgRepository` therefore compares each dirstate's write time before and after a refresh's queries. If one changed, it
  repeats them in order: `status`, then `diff`, then the queries that only read. Repeating them in parallel is not
  enough, since the next `status` may rewrite the dirstate again. Always running them in order would slow every refresh.
- The check before discarding a subrepo's changes runs its queries in order from the start: a wrong answer there would
  let the discard destroy an uncommitted merge.
- hg writes the dirstate only under the wlock. A direct read that finds no file can tell the gap from a repository
  without a commit by `.hg/wlock`, which `dirstateParents()` does.

What each operation writes in `.hg`, `.hg/cache/` aside:

| operation | writes |
|---|---|
| `add`, `forget`, `remove` | `dirstate` only |
| `commit` | `dirstate`, `last-message.txt`, `store/00changelog.*`, `store/00manifest.i`, `store/data/*`, the `undo*` files |

## Operations in progress

hg's own registry of these is `addunfinished()` in `mercurial/state.py` and in each extension. As of 7.2.2:

| operation | marker | hg allows commit | continue | end |
|---|---|---|---|---|
| merge | *none* - two working-dir parents | yes | `hg commit` | `merge --abort` |
| bisect | `.hg/bisect.state` | yes (report-only) | - | `bisect --reset` |
| graft | `.hg/graftstate` | no | `graft --continue` | `graft --abort`, or `--stop` to keep what it grafted |
| rebase | `.hg/rebasestate` | no | `rebase --continue` | `rebase --stop` |
| histedit | `.hg/histedit-state` | yes | `histedit --continue` | `histedit --abort` |
| unshelve | `.hg/shelvedstate` | no | `unshelve --continue` | `unshelve --abort` |
| transplant | `.hg/transplant/journal` | no | `transplant --continue` | `transplant --stop` (no `--abort`) |
| interrupted update | `.hg/updatestate` | no | `hg update` | - |

**`.hg/merge` is a conflict marker, not an operation marker.** Merge, graft, rebase, unshelve and update
over local changes all leave a mergestate when they conflict, and it outlives its command until the resolve
is committed or aborted. A merge that does not conflict leaves none, and a histedit stopped on an `edit`
action leaves none either, so its absence proves only that nothing is unresolved.

- `status` reports a conflicted file as modified; only the mergestate distinguishes them. Its states: `U` is
  an unresolved content conflict, `P` an unresolved path conflict whose incoming file lands under a
  `~<hash>` name. hg's own commit gate counts both.
- A modified-here/deleted-there conflict keeps the local file with an empty status, so the mergestate is its
  only evidence.
- Marking resolved moves the mergestate entry from `U` to `R` and does not touch the file.
- `bisect --reset` only clears the session state. Unlike git's, it does not move the working directory.
- A merge cannot be committed in parts.

## Continuing and aborting

Both are marked EXPERIMENTAL in 7.2.2, and neither is as generic as its name: each refuses per operation
with `<operation> in progress but does not support 'hg <verb>'`.

- **`hg continue` refuses a graft**, despite graft's registration declaring `continueflag=True`.
- **`hg abort` refuses a bisect**, pointing at `bisect --reset`. Bisect is registered report-only.
- `hg abort` ended a rebase, a graft and an uncommitted merge in testing. It answers "no operation in
  progress" for a histedit unless the histedit extension is loaded, so the operation's own extension should
  be enabled by `--config` regardless.

## uncommit and rollback

`uncommit` ships with hg but is off by default. It is narrower than `rollback`, which undoes the last
transaction of any kind.

- It refuses public and merge changesets.
- **It has no unfinished-operation guard.** `hgext/uncommit.py` never calls `checkunfinished`, and the only
  state check inside `rewriteutil.precheck` is `len(repo[None].parents()) > 1` - a two-parent working
  directory. A graft, rebase or histedit in progress does not stop it.
- Its one working-copy guard is `scmutil.bail_if_changed`, which `--allow-dirty-working-copy` disables. A
  bare `hg uncommit` mid-graft therefore aborts with "uncommitted changes" - because the conflicted file is
  modified, not because a graft is running - while the same command with that flag succeeds and strips the
  commit, leaving `graftstate` pointing at a node that no longer exists.

## Extensions

These ship with hg and are **off by default**: `uncommit`, `extdiff`, `rebase`, `histedit`, `shelve`,
`transplant`. A command can enable the one it needs for itself with `--config extensions.<name>=`, without
touching the user's configuration. Which tool `extdiff` starts is the user's `[extdiff]` configuration.

## Subrepos

- `.hgsub` declares them; `.hgsubstate` records their nodes and lags a newly added one by a commit.
- A path containing `=` is unrepresentable in `.hgsub`: hg's own config regex excludes `=` from the key and
  offers no escape.
- **The parent's recursing `status` compares a subrepo against the node `.hgsubstate` records**, not against
  the subrepo's own parent changeset. After a committed pointer move it reports the subrepo's files as
  modified - exactly when the pointer must be committable. Dirtiness has to be asked of the subrepo itself.
- A subrepo's own status must recurse: a nested subrepo the enclosing one has not recorded yet is
  uncommitted work.
- **`push` recurses into the subrepos `.` records, whatever `-r` names**, and pushes an hg subrepo whole, every
  outgoing changeset included (`commands.push`, `hgsubrepo.push`). One after another, and no option turns it off.
- That recursion skips a subrepo without contacting its remote only while the subrepo's store is as the parent's last
  push or pull of it left it (`storeclean`). A push run inside the subrepo does not count: the parent's next push
  contacts that remote again and finds no changes.
- A subrepo's push destination is its `.hgsub` source: as it is where absolute, else joined to the parent's push path
  (`subrepoutil._abssource`). `hg debugsub` prints each subrepo's source and recorded node.
- The node a parent records is unpushed while it is a draft in the subrepo: read locally, and true only of a publishing
  remote.
- A push verifies that the subrepo revisions its outgoing changesets record exist in the working directory's subrepos
  (`exchange._checksubrepostate`), so a parent cannot be pushed from a share without a working directory.

## Working-directory and branch facts

- **hg has no detached state.** The working directory carries a named branch (`default` unless one was
  created), and it carries the branch a commit would land on before the parent changeset does - `hg branch`
  sets it ahead of the commit.
- The working directory has two parents while a merge is uncommitted.
- **hg has no per-branch upstream.** A push contacts `default-push` where configured, else `default`. No
  configured path is an answer - nowhere to push to - not a failure.
- `incoming` and `pull` without a source contact `default`, never `default-push`, and abort where there is no `default`.
- A push that would leave a branch with a second remote head is refused without `-f`: a draft from before a merge
  of the remote's head cannot be pushed alone.
- A repository publishes by default (`phases.publish`): changesets pulled from one arrive public, and drafts pushed
  to one become public.
- hg keeps no remote-tracking state, so what a remote holds must be read from the remote.
- A missing file cannot be committed by name until its removal is recorded (`addremove`, `remove --after`).
- `addremove` (and `commit -A`) adds every unknown file its pattern reaches: unscoped, the whole tree; a listed
  subrepo, all of it, recursively.
- `addremove` also re-adds a forgotten file: removed, but still on disk.
- `revert` leaves a `.orig` copy of every reverted file unless `-C` is passed.
- `revert` of a subrepo path updates the subrepo to the revision `.hgsubstate` records.
- A commit that takes a dirty subrepo aborts, unless `ui.commitsubrepos` is set: then it commits inside the subrepo first.
- Reverting a path the parent changeset does not have only takes it out of tracking.
- `update` merges uncommitted changes into a linear update by default (`commands.update.check=linear`), leaving any
  conflict behind. `noconflict` refuses an update that would conflict instead.

## Command server protocol

- Channels are single letters. A lowercase channel may be skipped; an uppercase one may not, so a client
  that meets an uppercase channel it does not implement cannot use that server.
- The hello block is `capabilities: ... runcommand ...` then `encoding: ...`.
- An input request's length field is how much input is wanted; no payload follows it.
- Arguments are NUL-separated bytes, the same ones hg would read from a real command line.
- Every frame is flushed as it is written, so output arrives live here even though the same command into a
  pipe would batch it. A subprocess hg spawns still inherits the real stderr, which is the server's own.
- Without `-R` a command runs on the bound repository whatever the cwd; without `--cwd` relative paths
  resolve against the server's cwd. A command with `-R` gets a repository object built for it alone.
- **The bound repository rereads `.hgignore` only after `.hg/dirstate` changes on disk.** The ignore matcher
  is cached on the dirstate object, and a command clears that object's caches only when the file changed.
  Taking the wlock checks the same way.
- In a repository whose tracked files are all older than the dirstate's last write, `status` does not rewrite
  it: files a new pattern ignores stay untracked, and `unknown()` keeps matching them, for as long as the
  server lives.
- **A server reads the configuration once.** The bound repository keeps the `.hg/hgrc` the server started with, and every
  command keeps the user's files. Only a command with `-R` rereads that repository's `.hg/hgrc`.
- A syntax error in any configuration file ends a server before its hello.
- A desynced stream is only catchable at the frame header: past it, a garbage length is waited on forever by
  a server that stays alive and so never reports anything.

## Probing hg locally

A configured GUI merge tool that fails or is cancelled leaves the conflicted file unmodified, and every
dirty-working-copy behavior then reads backwards. Pass `--tool internal:merge` for real conflict markers.

## Corrections

Each of these was assumed to be otherwise:

- **`hg uncommit` is not blocked by an operation in progress.** See above.
- **`hg continue` does not work for every operation that declares it.** See above.
- **A clean uncommitted merge leaves no `.hg/merge`**, so a mergestate test does not detect one.
- **A histedit `edit` stop leaves no mergestate at all**, so nothing about the working directory reveals it
  except `.hg/histedit-state`.
