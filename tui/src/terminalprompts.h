#pragma once

#include "refreshscheduler.h"
#include "userprompts.h"

// The commit screen's activity: it is active while no dialog is open over it
class TerminalActivity final : public ViewActivity
{
public:
	[[nodiscard]] bool isActive() const override { return _openDialogs == 0; }

	// Must live for as long as a dialog is open over the screen: a refresh must not land inside a flow's confirmation
	class DialogScope
	{
	public:
		explicit DialogScope(TerminalActivity& activity);
		~DialogScope();

		DialogScope(const DialogScope&) = delete;
		DialogScope& operator=(const DialogScope&) = delete;

	private:
		TerminalActivity& _activity;
	};

private:
	int _openDialogs = 0;
};

// A flow's prompts as Turbo Vision dialogs
class TerminalPrompts final : public UserPrompts
{
public:
	// `activity` must outlive this object
	explicit TerminalPrompts(TerminalActivity& activity) : _activity{ activity } {}

	[[nodiscard]] std::optional<int> ask(const QString& title, const QString& text, const QStringList& options) override;
	// Details that do not fit the screen are cut, with "..." in their place
	void notice(const QString& title, const QString& text, const QString& details = {}, NoticeKind kind = NoticeKind::Warning) override;

private:
	TerminalActivity& _activity;
};
