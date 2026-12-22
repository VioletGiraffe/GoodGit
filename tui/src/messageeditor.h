#pragma once

#include "commitsession.h"

#define Uses_TEditor
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
RESTORE_COMPILER_WARNINGS

// The commit message editor: Turbo Vision's editor with a buffer that grows, holding the text as UTF-8.
// Long lines scroll: the editor does not wrap.
class MessageEditor final : public TEditor, public CommitMessageText
{
public:
	explicit MessageEditor(const TRect& bounds);

	// Line ends are line feeds, whatever the editor holds
	[[nodiscard]] QString message() const override;
	// Puts the cursor at the end
	void setMessage(const QString& text) override;

	// True if the text changed since the last call. Turbo Vision's editor reports no edit, so its owner calls this before every event.
	[[nodiscard]] bool takeTextChanged();

	// Called by the editor's own loops. Drops mouse wheel events: a drag passes them to the scroll bars, which this editor does not have.
	void getEvent(TEvent& event) override;
	void handleEvent(TEvent& event) override;
	// Grows the buffer; never shrinks it
	Boolean setBufSize(uint newSize) override;

private:
	bool _messageSetSinceTaken = false;
};
