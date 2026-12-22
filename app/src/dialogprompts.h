#pragma once

#include "userprompts.h"

#include "dialogs/messagedialog.h"

// A window's prompts as message dialogs over it
class DialogPrompts final : public UserPrompts
{
public:
	// `parent` must outlive this object
	explicit DialogPrompts(QWidget* parent) : _parent{ parent } {}

	[[nodiscard]] std::optional<int> ask(const QString& title, const QString& text, const QStringList& options) override
	{
		return MessageDialog::question(_parent, title, text, options);
	}

	void notice(const QString& title, const QString& text, const QString& details = {}, NoticeKind kind = NoticeKind::Warning) override
	{
		MessageDialog::notice(_parent, title, text, details, kind == NoticeKind::Information ? QMessageBox::Information : QMessageBox::Warning);
	}

private:
	QWidget* const _parent;
};
