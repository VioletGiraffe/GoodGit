# The unit tests, built on their own: not part of GoodGit.pro.
# The static libraries the tests link are built first, and the terminal UI the tests run, then the tests themselves (unittests.pro).

TEMPLATE = subdirs

SUBDIRS += thin_io cpputils qtutils core tvision terminal_ui_support tui unittests

# .subdir, not .file: with .file, qmake -r writes Makefile.thin_io while the subdirs Makefile runs Makefile
thin_io.subdir = ../thin_io
cpputils.subdir = ../cpputils
qtutils.subdir = ../qtutils
core.subdir = ../core
tvision.subdir = ../terminal-ui-support/tvision-lib
terminal_ui_support.subdir = ../terminal-ui-support
tui.subdir = ../tui
tui.depends = thin_io cpputils qtutils core tvision terminal_ui_support
unittests.file = unittests.pro
unittests.depends = thin_io cpputils qtutils core tui
win32 {
	SUBDIRS += terminal_launcher   # the ggterm.exe that loads the terminal UI's dll
	terminal_launcher.file = ../launcher/terminallauncher.pro
	terminal_launcher.depends = tui
	unittests.depends += terminal_launcher
}
