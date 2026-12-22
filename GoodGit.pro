TEMPLATE = subdirs

win32:SUBDIRS += launcher   # the gg.exe that goes on PATH and loads gg.dll, see launcher/main.cpp
win32:SUBDIRS += terminal_launcher   # the same for the terminal UI: ggterm.exe and ggterm.dll
win32:SUBDIRS += shellmenu  # the Explorer context menu, see shellmenu/shellmenu.cpp
SUBDIRS += app core autoupdater code_editor ksyntaxhighlighting cpputils cpp-template-utils qtutils thin_io
SUBDIRS += tui tvision terminal_ui_support   # ggterm, the terminal UI, and the two libraries under it

autoupdater.subdir = github-releases-autoupdater
tvision.subdir = terminal-ui-support/tvision-lib
terminal_ui_support.subdir = terminal-ui-support
code_editor.subdir = code-editor
ksyntaxhighlighting.subdir = code-editor/ksyntaxhighlighting

win32:launcher.depends = app   # building the launcher builds the dll it loads, though it links nothing of it
win32:terminal_launcher.file = launcher/terminallauncher.pro
win32:terminal_launcher.depends = tui
qtutils.depends = cpputils cpp-template-utils
autoupdater.depends = cpp-template-utils
app.depends = core autoupdater code_editor ksyntaxhighlighting cpputils cpp-template-utils qtutils thin_io
tui.depends = core cpputils cpp-template-utils qtutils thin_io tvision terminal_ui_support
