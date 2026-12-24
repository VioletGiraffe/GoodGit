# Submodules and push

## Submodules

A submodule is another `Repository` shown in another window. In the parent's list a submodule row exists
when the pointer moved or tracked files inside are modified. Modified tracked content inside blocks
committing the pointer; untracked content neither blocks nor earns a row by itself. A status query that fails
inside a submodule counts as dirty, since it may be; a submodule never initialized is not that case, its
directory being empty. The parent's diff uses `--ignore-submodules=dirty` so a merely dirty submodule does
not masquerade as a committable pointer change. Discarding a submodule row checks the recorded commit out
inside it, leaving a detached HEAD; the same dirtiness that blocks committing the pointer blocks discarding
it, because that checkout would overwrite the changes inside.

Those changes are discarded by the same Discard action: on a lone submodule row it runs the discard inside
the submodule instead of checking its pointer out, so its branch is not moved. `submoduleDiscardPlan()`
reads what that would do and refuses what it must not touch: an operation in progress, unresolved conflicts,
a nested submodule that moved or holds uncommitted changes of its own. It blocks, the plan being what the
confirmation lists, and the plan's paths are the discard's pathspec. Paths the submodule's last commit does
not have (files added there, a rename's new name) come out of version control and stay on disk, and
untracked files are untouched, as in the repository's own discard.

A git repository inside the worktree that the parent does not track is an untracked row, not a submodule
row: it has no pointer. It shares the folder icon and opens a window or its history like a submodule. It can
be ignored or deleted, never committed or added: that would stage a bare gitlink with no `.gitmodules` entry.
Deleting it always asks first.

Mercurial's subrepositories are the same rows, read from `.hgsub` and `.hgsubstate`. A submodule may be a
git repository inside an hg parent, which is why `nestedRepositoryLocation()` answers with a kind and why
per-submodule refresh queries go to whichever tool owns the directory. What is uncommitted inside a
submodule is asked of the submodule itself, never of the parent's recursing `hg status`: that compares
against the node `.hgsubstate` records rather than the submodule's own parent changeset, and so reports a
committed pointer move as modified files inside. One level down, the query does recurse (`-S`): a nested
submodule the enclosing one has not recorded yet is uncommitted work there.

History shows submodule rows too. Git's file listing reads them from the modes (`--raw` rather than
`--name-status`). Mercurial's names only `.hgsubstate`, so that row is replaced with one row per submodule
from that file's own diff, which also serves as such a row's diff. Such a row carries the commit its pointer
names, and activating it opens the submodule's history there: a selection within the ordinary walk, so the
surrounding history stays visible. The all-ref walk holds the recorded commit wherever the submodule's own
checkout stands; one reachable from no ref, or older than the limit, is named in the count label and the
newest row is selected.

Check for Incoming Changes covers the submodules one level down, a detached one compared as
`git submodule update --remote` would compare it (`remotes.md`).

## Push

A superproject commit referencing an unpublished submodule commit is unfetchable, so those submodules must
be pushed first. Git's `--recurse-submodules=on-demand` does that only where every submodule is on a branch
named as the superproject's: it resolves the superproject's refspec and demands the same ref inside each
submodule, failing outright on a name mismatch.

So the plan is the app's. `planPush` walks the gitlinks in HEAD, recursing into each whose recorded commit
no remote reaches (git's own on-demand test, `rev-list -n 1 <sha> --not --remotes`), and returns one step
per submodule needing a push, innermost first, with the repository's own step last. Each step is a plain
push in its own working directory, resolving its own upstream, so no name has to match. The superproject's
step keeps `--recurse-submodules=on-demand` as a backstop; a submodule's step carries
`--recurse-submodules=no`, since letting git recurse there would reintroduce the mismatch. Both are explicit
because `submodule.recurse` varies by machine. A submodule that needs pushing but cannot be (not on a branch,
or on a branch that does not contain its recorded commit) is refused before any step runs.

Submodule steps run at the same time, up to `PushFlow::MaxParallelSteps` of them. A step starts once the steps
it waits for have succeeded:

- A submodule's step waits for the steps of the submodules nested in it.
- Of two submodules pushing to one URL, the later step waits for the earlier one: a remote rejects one of two
  pushes that move one ref at the same time (`git.md`). The URLs are compared as git prints them, so one remote
  reached through two spellings is not recognized.
- The repository's own steps wait for every step before them.

After a failure no further step starts and the running ones finish. The push then ends with every failure
reported; a submodule pushed beside the failed one stays published. A step that failed for want of an upstream
is offered one once nothing runs, and only where nothing else failed. Each accepted offer is retried. The push
goes on if every offer was accepted; otherwise it ends after the retries.

The push log has one entry per push command run, in the order they started, and one entry is open at a time:
the output of a command started later is held until its entry opens.

`hg push -r .` recurses into submodules itself, so Mercurial's plan is one step.

A submodule step publishes the submodule's whole branch, not only the commit its parent records, so commits after that
one are pushed too. hg's own recursion does the same (`hg.md`).

The push holds the push lock of every submodule it writes, so the submodule's own window cannot undo or push
what is being published meanwhile:

- git: every submodule step's repository, nested ones included.
- hg: every cloned subrepo one level down. Deeper ones, which `push -r .` reaches too, are not known to the
  parent and stay unlocked.

If one of them already has a write in flight, the push is refused before any step runs. Their windows see the
push through their change watches.

### One by one

Push One by One pushes the repository's commits one at a time, oldest first, so that each is a push event on the
remote and starts a CI run. A confirmation names the count first.

- Submodules are planned and pushed as for a plain push, before the repository's commits.
- Only commits on the first-parent line that descend from the upstream are steps. Any other commit cannot
  fast-forward the remote alone, and arrives with the merge that brings it in.
- git pushes each as `<sha>:<ref>` to the upstream, so a branch whose plain push is configured to go elsewhere is
  refused. The backstop is `--recurse-submodules=check`: the submodule steps already pushed what the commits reference.
- Mercurial pushes `-r <node>` to the push path. hg has no documented first-parent revset, so the backend walks the
  line itself.

### Up to a commit

Push up to here, on an unpushed commit in the history, publishes that commit and its ancestors in one push: the last
step a one-by-one push would run, after the submodules that commit's tree references. hg's push recurses as it always does.
A commit one-by-one would not step through is refused, the refusal saying why: on the upstream already, not on the
checked-out line, or off its first-parent line. The planning reads nothing from the refreshed state: a history window
may be open on a repository no commit window refreshes.

