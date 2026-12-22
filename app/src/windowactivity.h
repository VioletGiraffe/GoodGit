#pragma once

#include "refreshscheduler.h"

class QWidget;

// A window's activity: it is active while it is the active window.
// An event filter on the window. One installed after it runs before it, and must not consume WindowActivate or WindowDeactivate.
class WindowActivity final : public ViewActivity
{
public:
	// `window` must outlive this object
	explicit WindowActivity(QWidget& window);

	// False under a modal dialog: the dialog is the active window
	[[nodiscard]] bool isActive() const override;

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	QWidget& _window;
};
