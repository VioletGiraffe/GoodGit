TEMPLATE = subdirs

win32:SUBDIRS += launcher   # the gg.exe that goes on PATH and loads gg.dll, see launcher/main.cpp
win32:SUBDIRS += shellmenu  # the Explorer context menu, see shellmenu/shellmenu.cpp
SUBDIRS += app core autoupdater code_editor ksyntaxhighlighting cpputils cpp-template-utils qtutils thin_io

autoupdater.subdir = github-releases-autoupdater
code_editor.subdir = code-editor
ksyntaxhighlighting.subdir = code-editor/ksyntaxhighlighting

win32:launcher.depends = app   # building the launcher builds the dll it loads, though it links nothing of it
qtutils.depends = cpputils cpp-template-utils
autoupdater.depends = cpp-template-utils
app.depends = core autoupdater code_editor ksyntaxhighlighting cpputils cpp-template-utils qtutils thin_io
