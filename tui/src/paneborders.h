#pragma once

#include "compiler/compiler_warnings_control.h"

#define Uses_TDrawBuffer
#define Uses_TRect
#define Uses_TView
DISABLE_COMPILER_WARNINGS
#include <tvision/tv.h>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <vector>

// The borders and titles of the screen's panes, and the background behind them. Must have the same origin as the panes' group.
// Must be inserted into the group before the panes: a group draws later views on top, and destroys the first ones first.
// Adjacent panes share the line between them. The pane whose view has the focus has a double, highlighted outline.
class PaneBorders final : public TView
{
public:
	explicit PaneBorders(const TRect& bounds);

	// The pane is drawn while `view` is visible. A title too long for one row continues below the border, on up to maxTitleRows rows in all.
	void addPane(const TView* view, QString paneName, int maxTitleRows = 1);

	// The functions below take the view of an added pane.

	// `nameDetail` follows the name; `detail` is at the right edge and gives way to the left side
	void setTitleDetails(const TView* view, const QString& nameDetail, const QString& detail);
	// `frame` includes the border: the frames of adjacent panes overlap by the row or column of their common line. Does not redraw.
	void setFrame(const TView* view, const TRect& frame);
	// The rows of the title at this frame width, the border's row included
	[[nodiscard]] int titleRowsFor(const TView* view, int frameWidth) const;
	[[nodiscard]] int titleRows(const TView* view) const;

	void draw() override;
	void handleEvent(TEvent& event) override;

private:
	struct Pane
	{
		const TView* view = nullptr;
		QString name;
		int maxTitleRows = 1;
		QString nameDetail;
		QString detail;
		TRect frame{ 0, 0, 0, 0 };
	};
	struct FirstTitleRow
	{
		int nameDetailX = 0; // From the frame's left edge
		int nameDetailRoom = 0;
		bool detailShown = false;
	};

	[[nodiscard]] const Pane& paneOf(const TView* view) const;
	[[nodiscard]] Pane& paneOf(const TView* view);
	[[nodiscard]] static FirstTitleRow firstTitleRowFor(const Pane& pane, int frameWidth);
	// The name's detail in at most maxTitleRows rows, the last one elided
	[[nodiscard]] static QStringList nameDetailRows(const Pane& pane, int frameWidth);

	void drawLines(TDrawBuffer& line, int y, const Pane* focusedPane);
	void drawTitle(TDrawBuffer& line, int y, const Pane& pane, bool focused);

private:
	std::vector<Pane> _panes;
};
