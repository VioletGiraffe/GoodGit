#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QWidget>
RESTORE_COMPILER_WARNINGS

class ConsoleLog;
class ConsoleLogView;

// The pane a window shows a push's output in: the log under a header that can hide the pane. Hidden until shown.
class PushPane final : public QWidget
{
public:
	explicit PushPane(QWidget* parent = nullptr);

	// What a PushFlow writes to
	[[nodiscard]] ConsoleLog& log();

private:
	ConsoleLogView* _pushLogView = nullptr;
};
