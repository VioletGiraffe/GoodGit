# Remotes

## The incoming check

A commit window starts an incoming check when it opens, on F5, after a push, when a refresh finds another hg branch checked
out than the last check counted for, and when it is activated a minute or more after its last check: the change watch cannot
see the remote. Not while one is in flight or a push runs, nor
where the branch has no upstream or a gone one. Nothing pulls or merges.

- git: `git fetch`, then `rev-list --count` and `log` from HEAD to what it compares against: its upstream, or for
  a detached HEAD what `submodule update --remote` follows (below). The check is the only thing that fetches, and
  so the only thing besides a push that moves a remote-tracking ref.
- hg: `hg incoming -r <branch>`, for the working directory's branch as the check starts. A branch the remote lacks has
  nothing incoming.
  - Mercurial has no remote-tracking refs, so the behind count is carried from the last check and holds for the branch it
    was made on. Checking out another branch voids it: the header says "checking" again, and a new check starts. A check
    overtaken by such a checkout starts over without reporting.
  - Without `-r` hg downloads the changesets of every branch the clone lacks, on every check, to count them (`perf.md`).
  - Accepted: where the branch has several open heads on the remote, only what its tip reaches counts.
  - Accepted: hg offers no way to say that the name is a branch. Where the remote has a tag or a bookmark of that name, or
    lacks the branch and has a changeset whose hash starts with it, the check compares against that instead.
  - A name the local encoding cannot hold cannot be passed to hg: `-b .` asks for it, at the cost of a request per head.

The check sets the behind count without a refresh: a refresh would invalidate the `StateStamp` of a write flow
whose dialog is open (`refresh.md`).

The header shows no count before a check in that window has succeeded: "checking" until the first answer,
"could not check" after a failure, with the reason in the tooltip. A re-check in flight keeps the last answer up.

Mercurial pushes to `default-push` where configured, but checks and pulls from `default`. The header names each count's own
path. With `default-push` alone there is nothing to check, and the header states only what a push would send.

A background check never shows Git Credential Manager's sign-in window; a missing credential fails it.

## Check for Incoming Changes

Ctrl+I opens a window-modal dialog (`IncomingChangesDialog`) checking the repository and every cloned submodule
one level down; nested submodules are not visited. Every check is interactive, except the repository's own when
it joins a background check in flight. The checks run in parallel, and each repository's row appears as it
answers, in path order. The dialog shows how many have answered, which are still waited on, and the elapsed time.

A submodule is usually on a detached HEAD, with no upstream. It then compares against what
`git submodule update --remote` would follow: the branch `.gitmodules` names for it on origin (`.` meaning the
superproject's branch), else `origin/HEAD`. A clone without `origin/HEAD` fails its check with git's error.
Mercurial's `.hgsub` names no branch, and a Mercurial subrepository is checked on the branch it has checked out, against its
own default path.
