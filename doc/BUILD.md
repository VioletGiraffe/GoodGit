# Building, testing and releasing

## Build

qmake subdirs: `app`, the static library `core` it links (`ARCHITECTURE.md`), `tui`, plus the first-party submodules `cpputils`, `cpp-template-utils`, `qtutils`, `thin_io`,
`code-editor` and `github-releases-autoupdater` (static libs). `thin_io` supplies the directory watch behind the change watch (`refresh.md`) and the filesystem entry identity behind
`sameDirectoryOnDisk`, which Qt does not expose. `code-editor` is the editor window's content, and builds two libraries: its own
and the vendored KDE syntax-highlighting library. Its license texts go into the Windows installer. `github-releases-autoupdater`
serves the update check (`updates.md`) and is why the app links Qt Network. Compiler configuration lives in `global.pri`, included by
the app, `core`, `tui`, the launcher and the tests; `cpputils`, `qtutils`, `thin_io`, `github-releases-autoupdater` and
`terminal-ui-support` include it if it exists.

`tui` is `ggterm`, the terminal UI (`terminal-ui.md`). It links `core` and two libraries of the `terminal-ui-support` submodule: the
module's own, and Turbo Vision, a third-party submodule nested in it. Building it on Linux needs the ncurses development package
(`libncurses-dev`). Each package ships it, see Release.

The `.sln`, `.vcxproj` and `Makefile*` files in the tree are qmake output (`qmake -tp vc -r` on Windows),
git-ignored and never edited.

`scripts/build_app.bat` (`.sh` on macOS and Linux) builds it into `bin/<config>`, release unless given `debug`; CI
builds the packages with it. It and the tests' build script share their setup through `scripts/build_env.bat` /
`build_env.sh`: the Qt kit, the MSVC environment, and a sweep of stale `.qmake.stash` files.

`app/res` holds `theme.qrc` (the monochrome glyph SVGs the theme tints at load, and the window icon), the
platform icons, `Info.plist` and the Linux desktop file. `goodgit.svg` is the master of every app icon: the
`.ico`, the `.icns` and the AppImages' `.png` are generated from it with
`python qtutils/scripts/svg_to_icons.py app/res/goodgit.svg app/res/goodgit.ico`, then the same with `.icns` and `.png`.

## `gg` on PATH

- **Windows**: the application is `gg.dll`, exporting `ggMain`; the `launcher` subproject builds the `gg.exe`
  that loads it out of the `lib` directory beside itself. Only the executable's own directory goes on PATH, so
  the Qt DLLs deployed into `lib` are not offered to every process's DLL search. The launcher loads `gg.dll` with a search path
  that finds them beside it, and sets nothing that child processes inherit, as `SetDllDirectory` would be. A Qt plugin can
  therefore import only the Qt DLLs that `gg.dll` imports itself. The launcher also passes `lib` to `ggMain`: Qt looks for the deployed
  plugins in the executable's directory, which is not where they are. The installer adds that directory to PATH.
  The terminal UI is split the same way, so `ggterm` works in every terminal too: `launcher/terminallauncher.pro` builds
  `ggterm.exe` from the same source, with a console, and it loads `ggterm.dll`.
- **macOS and Linux**: File > Install 'gg' Command Line Tool (also offered on the welcome window) points a `gg` link at
  the running executable (`commandlinetool`):
  - macOS: `/usr/local/bin/gg`. macOS asks for administrator credentials where that directory is not user-writable.
  - Linux: `~/.local/bin/gg`. Whether that directory is on PATH varies by distribution and shell; the result message
    says when it is not. Run from an AppImage, the link points at the AppImage file: the executable inside it lives
    in a mount that is gone once the app exits.
  - The link serves the terminal UI too: `gg` starts `ggterm` from beside itself (`terminal-ui.md`).

## Explorer menu (Windows)

- The `shellmenu` subproject builds `GoodGitShellMenu.dll`, the context menu handler (`IContextMenu`) behind the menu
  `repositories.md` describes. It goes beside `gg.exe`, which it starts. It is loaded into Explorer and into every
  process showing a file dialog. No Qt, and a static CRT: it imports only system DLLs. Its selection logic, `menucommands`, is in the unit tests.
- It has its own version in `shellmenu.pro`, bumped on every change to the DLL. The installer installs it as
  `GoodGitShellMenu-<version>.dll` and does not replace an installed file of the same version. Explorer keeps a loaded
  copy in use, so a new version installs beside it; the copies not in use are deleted at the next install, and Setup
  never offers to close Explorer.
- The installer registers it in HKLM as an optional task, absent on ARM64: Explorer there cannot load an x64 DLL.

## Tests

`tests/tests.pro` is a subdirs project of its own, outside `GoodGit.pro`: it builds the `thin_io`, `cpputils`, `qtutils` and `core` static libraries and
`ggterm` with its own two, then `tests/unittests.pro`, a Catch2 app. That app compiles the `app/src` sources under test itself and links the four
libraries as the app does.

Kinds of tests:
- **Pure logic**: the modules `ARCHITECTURE.md` lists as tested directly (parsers, diff alignment, moved blocks,
  commit graph). Diffs captured from real changes are fixtures under `tests/fixtures/`.
- **Models, views and icons**: run inside a `QApplication` on the platform's own plugin, so they behave as in the
  app; settings go to a throwaway INI file. A machine with no display runs the tests under `xvfb-run`, as CI does on Linux.
- **Backends**: scratch repositories built with the `git` and `hg` on PATH (both must be installed), and a backend
  refreshed on them. They read no user or system config of either tool. The hg fixtures share one directory for the
  whole run: a command server keeps its working directory in the repository it is bound to.
- **Terminal UI**: the built `ggterm` in a pseudo-terminal, by the harness in `terminal-ui-support`: the tests send it keys and read
  the screen it draws. It runs on a scratch git repository, with its settings in a folder of its own.
- **Smoke test**: the app itself. `gg --smoke-test <repository>` checks the plugins only a deployment can lack
  (svg, TLS), opens the repository and exits 0 once its file list shows a row, or 1 with the reason on stderr.
  CI runs it on each platform's deployed build against a fresh repository holding one untracked file.
  - Needs a display, or `QT_QPA_PLATFORM` set: on Linux without either, and on a Mac over SSH, `gg` hands over to `ggterm`, which rejects the option.
- **Terminal UI launch test**: the packaged `ggterm`, on CI. On macOS and Linux `scripts/test_terminal_launch.py` starts it in a
  pseudo-terminal, waits for a file to show and exits it; on macOS through `gg` as over SSH, on Linux both AppImages in a container
  without desktop libraries. On Windows it runs `ggterm --help` with the Qt kit off PATH.

Objects go under `tests/build/<Qt version>`: make rebuilds by timestamp only, and a new kit's headers can predate
objects compiled against the old ones. On Windows the scripts build a generated `tests.sln` with msbuild, which also
rebuilds on a changed compiler command line.

`scripts/build_tests.bat` builds it and `scripts/run_tests.bat` runs the result (`.sh` on macOS and Linux; `debug`
as the argument for the debug configuration); `scripts/debug_tests.bat` runs the built tests under cdb. The Qt kit is
`QT_ROOT_DIR` if set, else the git-ignored `scripts/local-env.bat` / `local-env.sh`; the shell script also falls
back to a `qmake6` or `qmake` on PATH. Failing that the scripts stop with an explanation. CI builds and runs the
tests on all three platforms, as separate steps.

`scripts/qt_kit.ps1` sets the same `QT_ROOT_DIR` in the calling PowerShell session and puts the kit's `bin` on its PATH.

## Version

`app/src/version.h` is the one place the version is written. `version.pri` parses it for the binaries'
file-version metadata and the macOS plist; the installer reads it back from the built `gg.dll`. A release tag
must spell the same value: the update check compares `GG_VERSION` against the tag names.

## Release

`.github/workflows/CI.yml` builds on Windows, macOS, and Linux x86_64 and arm64 on every push. Windows gets Qt from
the trimmed kit released by `VioletGiraffe/qt-for-win`, pinned by release tag; macOS and Linux install it with
`install-qt-action`.

- **Windows**: tests, msbuild, windeployqt into `dist/` (the TLS plugins stay, for the update check), then
  Inno Setup with `installer.iss` produces `GoodGit.exe`.
- **macOS**: `scripts/create_dmg.sh <Qt dir>` runs macdeployqt on the release bundle, thins the universal Qt
  binaries to the app's own architecture, re-signs the bundle ad-hoc, and packs it into `GoodGit.dmg`. `ggterm` goes
  into the bundle beside `gg` there, so `gg --tui` works from the packaged bundle, not from `bin/<config>/GoodGit.app`.
- **Linux**: `scripts/create_appimage.sh <Qt dir>` runs linuxdeploy and its Qt plugin (continuous builds, downloaded
  into `build/`) on the release binary with `app/res/goodgit.desktop`, deploying the xcb and Wayland platform plugins,
  and produces `GoodGit-x86_64.AppImage` or `GoodGit-arm64.AppImage`. The AppImage uses the system's glibc and
  libstdc++, so it runs only where both are at least as new as the build machine's: CI pins Ubuntu 24.04.
  - It holds `ggterm` too. Its entry point `scripts/AppRun` starts one of the two: `gg` itself cannot choose on a server, since it
    needs the system's X11 and GL libraries to load.
  - The script also produces `ggterm_x86_64.AppImage` or `ggterm_arm64.AppImage`: the terminal UI alone, for a server. The underscore
    keeps GoodGit 1.5.0 from installing it as an update: that version takes the first asset with its architecture between dashes or dots.
  - Run from an AppImage, the app adds itself to the applications menu through qtutils `AppImageDesktopEntry`: Help >
    Install Desktop Entry, also offered once at startup. The entry is built from the desktop file and icon at the AppDir
    root, found by `QGuiApplication::desktopFileName()`, so `main` sets that to the desktop file's name.
  - Each AppImage holds its AppStream metadata for software catalogs: `app/res/*.metainfo.xml` and `tui/*.metainfo.xml`, named after
    the application id inside. CI validates both, and a warning fails the validation too.

A tag push creates a draft GitHub release with every artifact and a changelog of the commits since the previous
tag. The update check skips drafts: a release reaches users once published by hand, after editing the notes and
setting the pre-release flag if it applies.

## Workspace scripts

`update_repository.bat`/`.sh` fast-forward the checkout to the remote's default branch and pull every
submodule on its own default branch. `push_repository.bat` pushes every submodule, then this repository.

**Submodule policy:** all submodules of this repository are first-party. When a helper almost fits, extend it in the library,
in library shape; ask before changing existing behavior, since other projects share them. Each such change
is a commit in the submodule plus a pointer bump here.
