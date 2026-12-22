#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <optional>

// The dialogs a flow shows its user, implemented by each front end.
// Both calls return once the user has answered. Events are delivered meanwhile, so a refresh can complete
// inside either: a flow re-checks its Repository::StateStamp afterwards.
class UserPrompts
{
public:
	virtual ~UserPrompts() = default;

	// One button per option, and a way to cancel.
	// Returns the index of the option chosen; nothing when the user cancelled or dismissed the dialog.
	[[nodiscard]] virtual std::optional<int> ask(const QString& title, const QString& text, const QStringList& options) = 0;

	enum class NoticeKind : uint8_t { Warning, Information };
	// `details`: text whose length the input decides, such as a command's output or one line per file. Empty: none to show.
	virtual void notice(const QString& title, const QString& text, const QString& details = {}, NoticeKind kind = NoticeKind::Warning) = 0;
};
