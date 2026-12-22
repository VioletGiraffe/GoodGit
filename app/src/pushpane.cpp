#include "pushpane.h"
#include "consolelogview.h"

DISABLE_COMPILER_WARNINGS
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
RESTORE_COMPILER_WARNINGS

PushPane::PushPane(QWidget* parent) :
	QWidget{ parent }
{
	auto* pushLogLayout = new QVBoxLayout(this);
	pushLogLayout->setContentsMargins(0, 0, 0, 0);
	pushLogLayout->setSpacing(0);
	auto* pushLogHeader = new QFrame;
	pushLogHeader->setObjectName(QStringLiteral("pushLogHeader"));
	auto* pushLogHeaderLayout = new QHBoxLayout(pushLogHeader);
	pushLogHeaderLayout->setContentsMargins(8, 6, 8, 6);
	pushLogHeaderLayout->addWidget(new QLabel(tr("Push output")));
	pushLogHeaderLayout->addStretch();
	auto* hidePushLogButton = new QPushButton(tr("Hide"));
	pushLogHeaderLayout->addWidget(hidePushLogButton);
	pushLogLayout->addWidget(pushLogHeader);
	_pushLogView = new ConsoleLogView;
	_pushLogView->setMinimumHeight(70);
	_pushLogView->setMaximumHeight(170);
	pushLogLayout->addWidget(_pushLogView);

	connect(hidePushLogButton, &QPushButton::clicked, this, &QWidget::hide);
	hide();
}

ConsoleLog& PushPane::log()
{
	return *_pushLogView;
}
