#pragma once

#include "diffdisplay.h"
#include "unifieddiff.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
#include <QStringView>
#include <QWidget>
RESTORE_COMPILER_WARNINGS

#include <optional>

class QLabel;
class QPushButton;
class CLabelElided;
class DiffTextView;

// A header naming what is shown and where it is from, over a read-only monospace view: the app's DiffDisplay
class DiffPane final : public QWidget, public DiffDisplay
{
	Q_OBJECT

public:
	explicit DiffPane(QWidget* parent = nullptr);

	// Parsed both processed and raw, for the header's toggle between the two
	void showDiff(const ItemInfo& item, QStringView diff) override;
	// Parsed as showDiff() does, the processed rendering with the set's moves
	void showSection(const ItemInfo& item, const ChangeSetDiff& set, int file, qint64 maxBytes, const QString& noContentText) override;
	// Numbered, undecorated
	void showFileText(const ItemInfo& item, const QString& text) override;
	// Neither numbered nor decorated
	void showMessage(const ItemInfo& item, const QString& text) override;

	// Restates the header over the content already shown, for a field that arrives after it
	void setHeader(const ItemInfo& item);

	// A line of the diff shown, as ForeignEnd::diffLine names one in the file it points into
	void scrollDiffLineToTop(int diffLine);
	// A diff's line is one of the rendering shown: the toggle maps the top line across itself
	[[nodiscard]] std::optional<int> topLine() const override;
	void scrollLineToTop(int line) override;

signals:
	// A click on the mark of a block moved to or from another file: the window owning the file list shows that file
	void foreignEndActivated(const ForeignEnd& end);

private:
	[[nodiscard]] QWidget* buildHunkNavigator();
	// Follows the view's scrolling as well as its content: the hunk named is the one at the top of it
	void updateHunkNavigator();

	void showRenderings(const ItemInfo& item, ParsedDiff processed, ParsedDiff raw);
	void clearRenderings(); // before anything but a diff is shown
	// Keeps the line at the top of the view at the top, as the other rendering shows it
	void setRawDiffShown(bool raw);

private:
	struct Renderings
	{
		ParsedDiff processed;
		ParsedDiff raw;
	};
	std::optional<Renderings> _diff; // of the diff shown, empty for the other content kinds

	QPushButton* _rawDiffButton = nullptr; // checked: the raw rendering is shown. Disabled without a diff.
	CLabelElided* _pathLabel = nullptr;
	// Doubles as the header's spacer, so it must stay visible even with no size to show
	CLabelElided* _sizeLabel = nullptr;
	QLabel* _tagLabel = nullptr;
	QWidget* _hunkNavigator = nullptr; // hidden whole where the content holds no hunk
	QLabel* _hunkLabel = nullptr;
	QPushButton* _previousHunkButton = nullptr;
	QPushButton* _nextHunkButton = nullptr;
	DiffTextView* _view = nullptr;
};
