# Measuring performance

`scripts/perf/` holds what the process-level performance decisions were made with. Windows only, PowerShell 7.
Each script's `-?` help states its parameters; none takes a repository of its own, so every run names the
repositories to measure.

| script | question it answers |
|---|---|
| `git_throughput.ps1` | how many git processes in flight are worth launching: wall time of a batch of read-only queries at a ladder of concurrency caps. `MaxConcurrentProcesses` in `vcsprocess` is chosen with it |
| `git_command_cost.ps1` | what a single git command costs, split into process startup and the work itself, over a ladder from `--version` to `status`. Comparing two builds shows a regression between git versions |
| `conhost_cost.ps1` | what a child process's console costs: `CREATE_NO_WINDOW`, which Qt asks for, against `DETACHED_PROCESS`. Why `vcsprocess` starts every child detached |
| `cpu_topology.ps1` | which logical processors are the slow cores, for reading the results on a hybrid CPU and for building the affinity masks the others take |

The harnesses launch git the way the app does - `CreateProcess`, output redirected, the read-only invariants
on the command line - so process startup counts as it does in the app.

## Reading the results

- **Process launching is serial and is often the limit.** One thread starts every process, at a few ms each,
  in the harness as in the app. A batch's time therefore flattens near the logical processor count however
  many processes are allowed at once.
- **A hybrid CPU needs the affinity masks.** Pinning to the slow cores stands in for a weaker machine than the
  one measuring; pinning to the fast ones tells whether the scheduler moved the work.
- **An affinity mask sticks for the rest of the PowerShell process.** A run that passes none after one that did
  is not unpinned, so a comparison passes the mask explicitly every time.
- **Keep the measuring app's window focused.** Windows biases a background process tree towards the slow cores.
- **Medians over repeats, one warm-up discarded, cap order shuffled per repeat**, so drift during a run does
  not line up with the ladder.
- **Single-process runs are pessimistic**: a batch at cap 2 comes out more than twice as fast as at cap 1,
  which is frequency ramping between short processes, not scaling.

## What has been measured

On a 16-thread desktop CPU with repositories on NVMe SSDs, against git 2.55 and 2.37 for Windows:

- **Throughput flattens at the logical processor count.** A batch of 173 `status` queries, one per submodule,
  takes the same time at caps 16, 24, 32 and 48. Four slow cores flatten at 4, and oversubscribing them costs
  no throughput.
- **The Git for Windows `cmd\git.exe` wrapper costs ~8.5 ms per query in latency, ~2 ms in a batch.** It is a
  stub that sets `MSYSTEM`, `HOME` and `PATH` before running `mingw64\bin\git.exe`. Going around it means
  taking over that environment: without `usr\bin` on `PATH`, LFS filters, `ssh` and hooks fail, and a
  read-only query can spawn a filter too. Rejected for that reason, not for the measurement.
- **A child's console costs a `conhost.exe` process**, and Qt's `CREATE_NO_WINDOW` hides that console instead
  of doing without one. Starting the child detached saves ~30% of a query's latency where the child is git
  itself, and nothing where it is the Git for Windows wrapper: the wrapper's own child, a console program
  started by a process that has no console, then allocates one instead. One process per query is saved either
  way.
- **Per-command cost dominates small repositories.** `git --version`, which touches nothing, takes ~20 ms of
  the ~30 ms a `status` of a small repository costs.
- **git 2.55 costs ~6 ms more per command than 2.37**, independently of the working directory.

### Mercurial: the server cap

`MaxServers` in `hgcommandserver` against a refresh of a repository with 18 subrepos, 43 hg commands. Measured in a
Release build of `core` whose cap could be varied; that harness is not kept. Mercurial 7.2.6, on the 12 logical processors
of the same CPU's performance cores, files in the OS cache. Median (min-max) of 8 passes, ms:

| cap | first refresh, starts the servers | later refreshes | private memory, all servers, MB |
|---|---|---|---|
| 1 | 451 (444-492) | 245 (238-258) | 60 |
| 2 | 341 (331-345) | 132 (127-135) | 106 |
| 3 | 298 (293-306) | 89 (88-92) | 158 |
| 4 | 292 (283-297) | 74 (72-84) | 205 |
| 6 | 302 (292-328) | 65 (64-69) | 316 |
| 8 | 332 (322-346) | 63 (62-67) | 408 |
| 12 | 394 (387-420) | 60 (59-62) | 574 |

- **4 is where the first refresh stops getting faster**, and from 8 up it gets slower: the first of 12 servers is ready after
  289 ms, the first of 4 after 187 ms.
- **Server startup is most of a first refresh**: 187 of the 292 ms at cap 4.
- **The commands take longer side by side**: a later refresh's 43 add up to 273 ms at cap 4 and 438 ms at cap 12.
- **The repository's own `diff` is the floor of a later refresh**: 40-49 ms by itself from cap 4 up.

### Mercurial: finding the repository

What opening the same repository costs up to its first file list, by how its root is found. Same conditions, 20 passes, a new
process each. `git rev-parse`, which runs first and finds nothing, takes 12 ms (12-14) and is in the total. Median (min-max), ms:

| hg root found by | lookup | first refresh | total |
|---|---|---|---|
| `hg root` in a process of its own | 181 (177-188) | 282 (275-289) | 477 (468-486) |
| `root` on one command server, the refresh starts the other three | 176 (173-185) | 230 (227-248) | 420 (415-440) |
| `root` on a command server, all four started at once | 191 (185-196) | 92 (90-97) | 296 (290-305) |
| the nearest `.hg` upwards, resolved by the OS | 0 | 281 (276-289) | 294 (289-304) |

- **Interpreter startup is paid once or twice**: with a separate `hg root`, once for it and again for the servers.
- **One server for the lookup saves a third of what four do**: the other three then start only with the refresh.
- **`Hg::findRoot()` starts all four**, in the nearest folder upwards holding a `.hg`. Through the app's own calls an opening takes
  294 ms (288-304), against 463 (457-576) with a separate `hg root`. Opening a git repository takes 118 ms (116-127) either way.

### Mercurial: the incoming check

`hg incoming` over HTTPS by what it asks for, first check of a new command server. Mercurial 7.0.1 on a Raspberry Pi 4 on Wi-Fi,
default CPU governor, server with login. Median (min-max) of 5 checks, of 3 in the first row, ms:

| clone | whole repository | `-r <branch>` | `-b <branch>` |
|---|---|---|---|
| holds one branch and lacks 469 changesets of others, 9 MB | 18792 (18531-19375) | 2079 (1906-2171) | 5298 (5041-5400) |
| lacks nothing | 1916 (1810-2029) | | 3232 (3129-3291) |
| 5 changesets behind on the branch | | 4033 (3879-4742) | |

- **Counting costs the download**: 17 s of the 18.8 s come after hg has found that something is incoming, 11.6 s of them CPU time.
- **Without a download the check waits for the server**: 0.2 s of its 2 s are CPU time.
- **A check without a download makes three requests**: for the capabilities, refused for lack of a login and repeated with it, and one lookup.
