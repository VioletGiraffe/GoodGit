#pragma once

class QWidget;

// Whether the gg link is absent or dangling: the two states installCommandLineToolAndReport() can fix. A link
// that resolves counts as present, wherever it points - another copy of GoodGit, or another program entirely.
[[nodiscard]] bool commandLineToolLinkMissingOrBroken();

// Installs a gg link to this executable, or to the AppImage running it, and shows the outcome over `dialogParent`.
// Every outcome is a message, the ones that did nothing included.
void installCommandLineToolAndReport(QWidget* dialogParent);
