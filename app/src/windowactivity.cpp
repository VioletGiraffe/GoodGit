#include "windowactivity.h"

DISABLE_COMPILER_WARNINGS
#include <QEvent>
#include <QWidget>
RESTORE_COMPILER_WARNINGS

WindowActivity::WindowActivity(QWidget& window) :
	_window{ window }
{
	_window.installEventFilter(this);
}

bool WindowActivity::isActive() const
{
	return _window.isActiveWindow();
}

bool WindowActivity::eventFilter(QObject* watched, QEvent* event)
{
	if (watched == &_window)
	{
		if (event->type() == QEvent::WindowActivate)
			emit activated();
		else if (event->type() == QEvent::WindowDeactivate)
			emit deactivated();
	}
	return ViewActivity::eventFilter(watched, event);
}
