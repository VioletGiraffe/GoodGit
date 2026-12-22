#include "diffdisplay.h"
#include "vcsprocess.h"

std::optional<QString> messageInPlaceOfSection(const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText)
{
	const QStringView section = set.fileDiff(file);
	// Characters against a byte limit: a section of that many characters is at least that many bytes, so
	// one over the limit is caught, and one under it by less than its non-ASCII share is let through
	if (section.size() > maxBytes)
		return outputTooLargeText(maxBytes);
	if (!diffHasContent(section))
		return noContentText;
	return std::nullopt;
}
