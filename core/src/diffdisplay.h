#pragma once

#include "unifieddiff.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QLocale>
#include <QString>
#include <QStringView>
RESTORE_COMPILER_WARNINGS

#include <optional>

// The unit format every header states a size in
[[nodiscard]] inline QString formattedFileSize(qint64 bytes)
{
	return QLocale{}.formattedDataSize(bytes, 1);
}

// Where a view shows one item's diff or text, under a header naming the item, as its front end implements it.
// The display reads nothing; the caller does, and caps what it reads.
class DiffDisplay
{
public:
	// What the header states about the item shown. Every field may be empty.
	struct ItemInfo
	{
		QString path;
		// The short label at the right of the header: which revisions the text is of, or how the two sides compare
		QString tag;
		QString size; // formatted for display; empty where the item has no size
	};

	virtual ~DiffDisplay() = default;

	virtual void showDiff(const ItemInfo& item, QStringView diff) = 0;
	// One file's section of a change set, with the set's moves.
	// A message instead where the section is over `maxBytes`, as a query's answer would be, or holds no content
	// change - headers alone - which `noContentText` describes.
	virtual void showSection(const ItemInfo& item, const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText) = 0;
	// A file's own contents, for a file no backend is asked to diff
	virtual void showFileText(const ItemInfo& item, const QString& text) = 0;
	// Prose, not file content: a placeholder, a failure, a commit message
	virtual void showMessage(const ItemInfo& item, const QString& text) = 0;

	// The line at the top of the text shown, for scrollLineToTop(); empty while a message is shown
	[[nodiscard]] virtual std::optional<int> topLine() const = 0;
	// Does nothing for a line past the end
	virtual void scrollLineToTop(int line) = 0;
};

// For showSection(): the message to show in place of the section, by the rule stated there; none where the section is to be shown
[[nodiscard]] std::optional<QString> messageInPlaceOfSection(const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText);
