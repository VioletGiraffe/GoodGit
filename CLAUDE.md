# GoodGit

Read `doc/ARCHITECTURE.md` before changing anything: it is the map of the code and the index into the
per-concern documents beside it. Read the one for the concern being changed, and keep them in sync with the
code: current structure and rationale only, no history, no implementation detail.

Read `doc/conventions.md` before writing code.

`scripts/build_tests.bat` builds the unit tests; run it after changing any source `tests/unittests.pro` compiles, or `core`, `tui`, `terminal-ui-support`, `qtutils`, `cpputils` or `thin_io`, which `tests/tests.pro` builds first.
`scripts/run_tests.bat` runs them. Run only the test cases the change can affect, not the whole suite (CI runs that): pass their Catch2 tag, one tag per run, since the `.bat` splits a comma-separated list.
`scripts/build_app.bat` builds the app; run it after changing any source under `app/src` or `core/src`: the tests compile only part of `app/src`.
Each has a `.sh` twin for macOS and Linux. Locally, pass `debug` to each (release is the default): release defines `NDEBUG`, which compiles out the asserts guarding invariants. CI tests both.
A run's output goes to a log file in the scratchpad, never into context; surface only the exit code and the informative lines:

```
(scripts/build_tests.bat debug && for TAG in '[pathcategory]' '[filelist]'; do scripts/run_tests.bat debug "$TAG" || exit 1; done) > "$LOG" 2>&1; echo "EXIT: $?"; grep -E "error [A-Z]+[0-9]+|All tests passed|FAILED" "$LOG" | head -30
scripts/build_app.bat debug > "$LOG" 2>&1; echo "EXIT: $?"; grep -E "error [A-Z]+[0-9]+" "$LOG" | head -30
```

The pattern matches MSVC errors and the Catch2 summary; adjust it for other toolchains, not by falling back to `tail`.
