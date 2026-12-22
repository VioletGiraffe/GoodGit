#include "terminalprompts.h"

#include "ctuidialogs.h"

DISABLE_COMPILER_WARNINGS
#include <QMetaObject>
RESTORE_COMPILER_WARNINGS

namespace {

void addLines(DialogSpec& spec, const QString& text)
{
	// Turbo Vision draws a tab as a symbol in one cell
	for (const QString& line : QString{ text }.replace(u'\t', QStringLiteral("    ")).split(u'\n'))
		spec.lines.push_back({ line });
}

} // namespace

TerminalActivity::DialogScope::DialogScope(TerminalActivity& activity) :
	_activity{ activity }
{
	if (_activity._openDialogs++ == 0)
		emit _activity.deactivated();
}

TerminalActivity::DialogScope::~DialogScope()
{
	if (--_activity._openDialogs > 0)
		return;

	// Queued: the flow that opened the dialog goes on first and takes its write lock, which holds back what an activation starts
	QMetaObject::invokeMethod(&_activity, [&activity = _activity] {
		if (activity.isActive())
			emit activity.activated();
	}, Qt::QueuedConnection);
}

std::optional<int> TerminalPrompts::ask(const QString& title, const QString& text, const QStringList& options)
{
	DialogSpec spec;
	spec.title = title;
	addLines(spec, text);
	spec.buttons = options;
	spec.buttons.push_back(QStringLiteral("Cancel"));
	const auto cancelButton = (size_t)options.size();
	spec.defaultButton = 0;
	spec.focusedButton = 0;
	spec.escapeButton = cancelButton;

	const TerminalActivity::DialogScope dialogOpen{ _activity };
	const DialogAnswer answer = execDialog(spec);
	if (!answer.button || *answer.button == cancelButton)
		return std::nullopt;
	return (int)*answer.button;
}

void TerminalPrompts::notice(const QString& title, const QString& text, const QString& details, NoticeKind /*kind*/)
{
	DialogSpec spec;
	spec.title = title;
	addLines(spec, text);
	if (!details.isEmpty())
	{
		spec.lines.push_back({});
		addLines(spec, details);
	}
	spec.buttons = { QStringLiteral("OK") };
	spec.defaultButton = 0;
	spec.focusedButton = 0;
	spec.escapeButton = 0;

	const TerminalActivity::DialogScope dialogOpen{ _activity };
	(void)execDialog(spec);
}
