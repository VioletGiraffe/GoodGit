#pragma once

#include "commitsession.h"
#include "messagecompletion.h"

#define Uses_TEditor
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QByteArray>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

class CompletionList;

// The commit message editor: Turbo Vision's editor with a buffer that grows, holding the text as UTF-8.
// Long lines scroll: the editor does not wrap.
// Completes words: the list opens while typing, as the completion settings say, and on Ctrl+Space. Tab takes the current completion, Esc closes the list.
class MessageEditor final : public TEditor, public CommitMessageText
{
public:
	// `completionList` must outlive this view, in the same group
	MessageEditor(const TRect& bounds, CompletionList& completionList);

	// See MessageCompletion::setSources(). Reads the completion settings: the GUI's settings dialog can change them while this runs.
	void setCompletionSources(const QStringList& changedPaths, const QByteArray& diff);

	// Line ends are line feeds, whatever the editor holds
	[[nodiscard]] QString message() const override;
	// Puts the cursor at the end
	void setMessage(const QString& text) override;

	// True if the text changed since the last call. Turbo Vision's editor reports no edit, so its owner calls this before every event.
	[[nodiscard]] bool takeTextChanged();

	// Called by the editor's own loops. Drops mouse wheel events: a drag passes them to the scroll bars, which this editor does not have.
	void getEvent(TEvent& event) override;
	void handleEvent(TEvent& event) override;
	void setState(ushort aState, Boolean enable) override;
	// Grows the buffer; never shrinks it
	Boolean setBufSize(uint newSize) override;

private:
	// The keys that act on the open list. False for any other.
	bool handleCompletionListKey(TEvent& event);
	// The text before the cursor that a completion replaces
	[[nodiscard]] QString completionPrefix();
	// Opens the list, or closes it where nothing completes the prefix
	void offerCompletions(const QString& prefix);
	void insertCurrentCompletion();

private:
	CompletionList& _completionList;
	MessageCompletion _completion;
	bool _messageSetSinceTaken = false;
};
