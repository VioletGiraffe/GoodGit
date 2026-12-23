#pragma once

#include "compiler/compiler_warnings_control.h"
#include "settings.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QStringView>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <optional>

// Word completion for a commit message without its UI: the pool of words, which of them complete a prefix, and when to offer them
class MessageCompletion
{
public:
	MessageCompletion() { readSettings(); }

	// Must be called after the completion settings change. The pool follows them from the next setSources().
	void readSettings();

	// Rebuilds the pool: every changed path in every spelling, plus identifier-shaped words from `diff`.
	// Keeps it and returns false when the paths, the diff and the settings the pool depends on all match the last call.
	bool setSources(const QStringList& changedPaths, QByteArray diff);

	// The token before the cursor, which completions replace: path and identifier characters.
	// `textBeforeCursor` starts at the start of the cursor's line or before it.
	[[nodiscard]] static QString prefixAtEndOf(QStringView textBeforeCursor);
	// Whether to offer completions once a key has changed the text or moved the cursor. `offeredNow`: a list of them is open.
	[[nodiscard]] bool offeredAfterKey(const QString& prefix, bool offeredNow) const;
	// The words starting with `prefix` in any case, alphabetically: first those that match its case.
	// Empty where the only one is `prefix` itself.
	[[nodiscard]] QStringList completionsOf(const QString& prefix) const;

private:
	QStringList _words; // Sorted case-insensitively
	// What the pool was built from
	struct Sources
	{
		QStringList changedPaths;
		uint64_t diffHash = 0;
		int minLetters = 0;

		bool operator==(const Sources&) const = default;
	};
	std::optional<Sources> _sources; // Empty until the first build
	bool _autoPopup = Settings::CompletionAutoPopupDefault;
	int _minPrefixLength = Settings::CompletionMinPrefixLengthDefault;
};
