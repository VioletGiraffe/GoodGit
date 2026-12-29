#include "recentrepositoriespanel.h"
#include "historywindow.h"
#include "recentrepositories.h"
#include "repository.h"
#include "repositorywindows.h"
#include "theme.h"

#include "dialogs/messagedialog.h"
#include "qtcore_helpers/displayformatting.hpp"
#include "utils/filemanager.h"
#include "utils/painterutils.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QFileInfo>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QResizeEvent>
#include <QStyledItemDelegate>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <optional>

namespace {

enum ItemRole
{
	RootRole = Qt::UserRole, // absolute for submodule rows too
	PathRole,          // the line under the name, in native separators; empty where the name says it all
	BadgeRole,         // the kind, where worth showing; empty otherwise
	InvertedBadgeRole, // the badge is filled with its text colour instead of outlined
	CurrentRole,       // this window's own repository
};

constexpr int HorizontalPadding = 5;
constexpr int VerticalPadding = 3;
constexpr int IconSize = 14;
constexpr int IconSpacing = 5;
constexpr int BadgeSpacing = 6;
constexpr int BadgeTextPadding = 6;
constexpr int BadgeVerticalPadding = 2;
constexpr int MinimumTextWidth = 40;
constexpr qreal KeyboardCursorRadius = 2.0;

[[nodiscard]] QFont smallerFont(QFont font)
{
	if (font.pointSizeF() > 0)
		font.setPointSizeF(std::max(1.0, font.pointSizeF() - 1.0));
	else
		font.setPixelSize(std::max(1, font.pixelSize() - 1));
	return font;
}

// Splits `path` across at most two lines at a component boundary, eliding the second in the middle if
// needed. A path that fits stays on one line, one with nothing to break on is elided as is.
[[nodiscard]] QStringList pathLines(const QString& path, const QFont& font, int width)
{
	if (roundedUpTextWidth(font, path) <= width)
		return { path };

	qsizetype split = -1;
	for (qsizetype i = 0; i < path.size(); ++i)
	{
		if (path[i] != QLatin1Char('/') && path[i] != QLatin1Char('\\'))
			continue;
		if (roundedUpTextWidth(font, path.left(i + 1)) > width)
			break;
		split = i;
	}

	const QFontMetrics metrics{ font };
	if (split < 0)
		return { metrics.elidedText(path, Qt::ElideMiddle, width) };
	return { path.left(split + 1), metrics.elidedText(path.mid(split + 1), Qt::ElideMiddle, width) };
}

// Two-line rows, a submodule icon and a kind badge: none of which item roles can express
class RecentRepositoryDelegate final : public QStyledItemDelegate
{
public:
	explicit RecentRepositoryDelegate(QTreeWidget* view) : QStyledItemDelegate{ view }, _view{ view } {}

	void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
	{
		QStyleOptionViewItem opt = option;
		initStyleOption(&opt, index);
		opt.text.clear(); // the base paints only the row separator; every glyph is painted here

		// The view is NoSelection, so State_Selected never arrives
		const Theme& theme = activeTheme();
		if (opt.state.testFlag(QStyle::State_MouseOver))
			painter->fillRect(option.rect, theme.palette.selectionBg);
		else if (index.data(CurrentRole).toBool())
			painter->fillRect(option.rect, theme.palette.surfaceAlt);
		// After the fill, so the stylesheet's separator survives it
		opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

		// Over the padding rather than beside it, so the text sits where it does on every other row
		if (index.data(CurrentRole).toBool())
			painter->fillRect(QRect{ option.rect.left(), option.rect.top(), theme.metrics.selectionStripeWidth, option.rect.height() },
				theme.palette.accent);

		// The keyboard cursor: outlined, so it reads apart from the mouse-over fill on the same row
		// QMacStyle draws no item view focus rect, and the sheet's `outline: none` suppresses QCommonStyle's
		if (opt.state.testFlag(QStyle::State_HasFocus))
		{
			painter->save();
			painter->setRenderHint(QPainter::Antialiasing);
			painter->setPen(theme.palette.accent);
			painter->setBrush(Qt::NoBrush);
			// Half a pixel in, for the same reason as the badge's rounded rect below
			painter->drawRoundedRect(QRectF{ option.rect }.adjusted(0.5, 0.5, -0.5, -0.5), KeyboardCursorRadius, KeyboardCursorRadius);
			painter->restore();
		}

		const bool submodule = index.parent().isValid();
		const QFontMetrics nameMetrics{ option.font };
		int x = option.rect.left() + HorizontalPadding;
		int y = option.rect.top() + VerticalPadding;

		if (submodule)
		{
			const QRect iconRect{ x, y + (nameMetrics.height() - IconSize) / 2, IconSize, IconSize };
			submoduleIcon().paint(painter, iconRect);
			x += IconSize + IconSpacing;
		}

		int nameRight = option.rect.right() - HorizontalPadding;
		if (const QString badge = index.data(BadgeRole).toString(); !badge.isEmpty())
		{
			const QFont badgeFont = smallerFont(option.font);
			const QFontMetrics badgeMetrics{ badgeFont };
			const QSize badgeSize{ badgeMetrics.horizontalAdvance(badge) + 2 * BadgeTextPadding,
				badgeMetrics.height() + 2 * BadgeVerticalPadding };
			// Centred on the name's line, the two fonts being different sizes
			const QRect badgeRect{ nameRight - badgeSize.width(), y + (nameMetrics.height() - badgeSize.height()) / 2,
				badgeSize.width(), badgeSize.height() };

			const bool inverted = index.data(InvertedBadgeRole).toBool();
			// accentText is legible on surface in every theme, and contrast is symmetric, so the swap is too
			const QColor badgeBg = inverted ? theme.palette.accentText : theme.palette.surface;
			const QColor badgeFg = inverted ? theme.palette.surface : theme.palette.accentText;

			painter->save();
			painter->setRenderHint(QPainter::Antialiasing);
			// The filled badge outlines itself: a border-coloured ring would halo the fill
			painter->setPen(inverted ? badgeBg : theme.palette.border);
			// Opaque, so the hover and current-repository row fills do not show through
			painter->setBrush(badgeBg);
			painter->setFont(badgeFont);
			// Half a pixel in, so the one-pixel pen lands on a pixel instead of across two
			painter->drawRoundedRect(QRectF{ badgeRect }.adjusted(0.5, 0.5, -0.5, -0.5),
				theme.metrics.controlRadius, theme.metrics.controlRadius);
			painter->setPen(badgeFg);
			painter->drawText(badgeRect, Qt::AlignCenter, badge);
			painter->restore();

			nameRight = badgeRect.left() - BadgeSpacing;
		}

		painter->save();
		painter->setPen(theme.palette.text);
		const QRect nameRect{ x, y, std::max(0, nameRight - x), nameMetrics.height() };
		painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
			nameMetrics.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, nameRect.width()));
		y += nameMetrics.height();

		if (const QString path = index.data(PathRole).toString(); !path.isEmpty())
		{
			const QFont pathFont = smallerFont(option.font);
			const QFontMetrics pathMetrics{ pathFont };
			const int width = textWidth(index);
			painter->setFont(pathFont);
			painter->setPen(theme.palette.textDim);
			for (const QString& line : pathLines(path, pathFont, width))
			{
				painter->drawText(QRect{ x, y, width, pathMetrics.height() }, Qt::AlignLeft | Qt::AlignVCenter, line);
				y += pathMetrics.height();
			}
		}
		painter->restore();
	}

	[[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
	{
		int height = QFontMetrics{ option.font }.height();
		if (const QString path = index.data(PathRole).toString(); !path.isEmpty())
		{
			const QFont pathFont = smallerFont(option.font);
			height += int(pathLines(path, pathFont, textWidth(index)).size()) * QFontMetrics{ pathFont }.height();
		}
		return { MinimumTextWidth, height + 2 * VerticalPadding };
	}

private:
	// From the viewport rather than the item's rect, which is not the row's width while a size hint is being
	// asked for. Painting uses the same width, so both agree.
	[[nodiscard]] int textWidth(const QModelIndex& index) const
	{
		const bool submodule = index.parent().isValid();
		const int indent = _view->indentation() * (submodule ? 2 : 1);
		const int icon = submodule ? IconSize + IconSpacing : 0;
		return std::max(MinimumTextWidth, _view->viewport()->width() - indent - icon - 2 * HorizontalPadding);
	}

private:
	const QTreeWidget* const _view;
};

// Mercurial gets the filled badge, git the outlined one: the rarer kind is the one worth spotting
void setBadge(QTreeWidgetItem* item, VcsKind kind)
{
	const bool mercurial = kind == VcsKind::Mercurial;
	item->setData(0, BadgeRole, mercurial ? QStringLiteral("hg") : QStringLiteral("git"));
	item->setData(0, InvertedBadgeRole, mercurial);
}

} // namespace

RecentRepositoriesPanel::RecentRepositoriesPanel(QString currentRepositoryRoot, QWidget* parent) :
	QTreeWidget{ parent },
	_currentRoot{ std::move(currentRepositoryRoot) }
{
	setColumnCount(1);
	setHeaderHidden(true);
	header()->setSectionResizeMode(0, QHeaderView::Stretch); // the rows are laid out against the viewport's width
	setRootIsDecorated(true);
	setIndentation(14);
	// Without this the delegate never sees State_MouseOver: only the Windows style sets it itself
	viewport()->setAttribute(Qt::WA_Hover);
	// A row is opened, never selected; the keyboard focus still shows while the panel has focus
	setSelectionMode(QAbstractItemView::NoSelection);
	setExpandsOnDoubleClick(false); // a double click opens the repository
	setContextMenuPolicy(Qt::CustomContextMenu);
	setItemDelegate(new RecentRepositoryDelegate{ this });

	connect(this, &QAbstractItemView::activated, this, [this](const QModelIndex& index) {
		openRepository(rootOf(itemFromIndex(index)), rootOf(itemFromIndex(index.parent())));
	});
	connect(this, &QWidget::customContextMenuRequested, this, &RecentRepositoriesPanel::showContextMenu);
	connect(&RecentRepositories::Notifier::instance(), &RecentRepositories::Notifier::changed,
		this, &RecentRepositoriesPanel::rebuild);

	rebuild();

	// Only the initial state: rememberExpansion() keeps whatever the user leaves it in
	for (int i = 0; i < topLevelItemCount(); ++i)
	{
		QTreeWidgetItem* item = topLevelItem(i);
		for (int child = 0; child < item->childCount(); ++child)
		{
			if (item->child(child)->data(0, CurrentRole).toBool())
				item->setExpanded(true);
		}
	}
}

void RecentRepositoriesPanel::resizeEvent(QResizeEvent* event)
{
	QTreeWidget::resizeEvent(event);
	if (event->size().width() != event->oldSize().width())
		scheduleDelayedItemsLayout(); // the cached row heights were computed against the old width
}

bool RecentRepositoriesPanel::eventFilter(QObject* watched, QEvent* event)
{
	const QEvent::Type type = event->type();
	if (type != QEvent::KeyPress && type != QEvent::ShortcutOverride)
		return QTreeWidget::eventFilter(watched, event);

	auto* field = static_cast<QLineEdit*>(watched); // createFilterField() installs this filter on nothing else
	const int key = static_cast<QKeyEvent*>(event)->key();
	const bool cancellingSearch = key == Qt::Key_Escape && !field->text().isEmpty();

	// QLineEdit does not claim Escape, so a window shortcut gets it first: in a repository window that closes the window.
	// Accepting the override sends it to the field as a key press instead.
	if (type == QEvent::ShortcutOverride)
	{
		if (!cancellingSearch)
			return QTreeWidget::eventFilter(watched, event);

		event->accept();
		return true;
	}

	// The field is where a search starts and the list is where it ends, so these keys move on to it
	switch (key)
	{
	case Qt::Key_Down:
	case Qt::Key_Return:
	case Qt::Key_Enter: // the numpad one
		focusRow(firstVisibleRow());
		return true;
	case Qt::Key_Up:
		focusRow(lastVisibleRow());
		return true;
	case Qt::Key_Escape:
		if (!cancellingSearch)
			break; // nothing to cancel: Escape stays the window's, and closes a repository window

		field->clear();
		focusRow(currentItem() ? currentItem() : firstVisibleRow()); // the cursor kept its row through the unfiltering
		return true;
	default:
		break;
	}

	return QTreeWidget::eventFilter(watched, event);
}

void RecentRepositoriesPanel::rebuild()
{
	rememberExpansion(); // clear() is about to destroy the rows holding it
	const QString currentRowRoot = rootOf(currentItem()); // and the row the keyboard cursor is on with them
	clear();

	for (const RecentRepository& repository : RecentRepositories::list())
	{
		auto* item = new QTreeWidgetItem{ this };
		item->setText(0, repositoryDisplayName(repository.root));
		item->setData(0, RootRole, repository.root);
		item->setData(0, PathRole, QDir::toNativeSeparators(repository.root));
		setBadge(item, repository.kind);
		item->setData(0, CurrentRole, sameRepositoryPath(repository.root, _currentRoot));
		item->setToolTip(0, QDir::toNativeSeparators(repository.root));

		for (const Submodule& submodule : repository.submodules)
		{
			const QString root = repository.root + QLatin1Char('/') + submodule.path;
			const QString name = submodule.path.section(QLatin1Char('/'), -1);

			auto* submoduleItem = new QTreeWidgetItem{ item };
			submoduleItem->setText(0, name);
			submoduleItem->setData(0, RootRole, root);
			// Only shown for a submodule deeper than the parent's root directory
			submoduleItem->setData(0, PathRole, name == submodule.path ? QString{} : QDir::toNativeSeparators(submodule.path));
			if (submodule.kind != repository.kind) // only shown where the kind differs from the parent's
				setBadge(submoduleItem, submodule.kind);
			submoduleItem->setData(0, CurrentRole, sameRepositoryPath(root, _currentRoot));
			submoduleItem->setToolTip(0, QDir::toNativeSeparators(root));
		}
	}

	applyFilter(); // also sets each row's expansion

	// After applyFilter(): a row it hid is not one the cursor may sit on
	if (QTreeWidgetItem* item = itemForRoot(currentRowRoot); item && !item->isHidden())
		setCurrentItem(item);
}

void RecentRepositoriesPanel::setFilter(const QString& text)
{
	QString filter = text.trimmed();
	filter.replace(QLatin1Char('\\'), QLatin1Char('/'));
	if (filter == _filter)
		return;

	rememberExpansion(); // applyFilter() is about to expand whatever the filter matches
	_filter = filter;
	applyFilter();
}

QLineEdit* RecentRepositoriesPanel::createFilterField()
{
	auto* field = new QLineEdit;
	field->setPlaceholderText(tr("Search repositories..."));
	field->setToolTip(tr("Show only the repositories whose path contains this text"));
	field->setClearButtonEnabled(true);
	field->installEventFilter(this);
	connect(field, &QLineEdit::textChanged, this, &RecentRepositoriesPanel::setFilter);
	return field;
}

void RecentRepositoriesPanel::focusFirstRow()
{
	focusRow(firstVisibleRow());
}

void RecentRepositoriesPanel::focusRow(QTreeWidgetItem* item)
{
	if (!item)
		return;

	setCurrentItem(item); // the cursor, not a selection: the view is NoSelection
	setFocus();
}

QTreeWidgetItem* RecentRepositoriesPanel::firstVisibleRow()
{
	for (int i = 0; i < topLevelItemCount(); ++i)
	{
		// A hidden repository hides its submodules too, so the first row shown is always a repository
		if (!topLevelItem(i)->isHidden())
			return topLevelItem(i);
	}
	return nullptr;
}

QTreeWidgetItem* RecentRepositoriesPanel::lastVisibleRow()
{
	QTreeWidgetItem* last = firstVisibleRow();
	if (!last)
		return nullptr;

	while (QTreeWidgetItem* below = itemBelow(last))
		last = below;
	return last;
}

QTreeWidgetItem* RecentRepositoriesPanel::itemForRoot(const QString& root)
{
	if (root.isEmpty())
		return nullptr;

	for (int i = 0; i < topLevelItemCount(); ++i)
	{
		QTreeWidgetItem* item = topLevelItem(i);
		if (rootOf(item) == root)
			return item;

		for (int child = 0; child < item->childCount(); ++child)
		{
			if (rootOf(item->child(child)) == root)
				return item->child(child);
		}
	}
	return nullptr;
}

// Goes through _expandedRoots rather than the row: a rebuild while the menu is open destroys the row.
// applyFilter() then re-applies the state to whatever rows exist.
void RecentRepositoriesPanel::setRepositoryExpanded(const QString& root, bool expanded)
{
	if (expanded)
		_expandedRoots.insert(root);
	else
		_expandedRoots.remove(root);

	applyFilter();
}

// Records only while unfiltered: what a filter expanded is not the user's choice
void RecentRepositoriesPanel::rememberExpansion()
{
	if (!_filter.isEmpty())
		return;

	_expandedRoots.clear();
	for (int i = 0; i < topLevelItemCount(); ++i)
	{
		if (topLevelItem(i)->isExpanded())
			_expandedRoots.insert(rootOf(topLevelItem(i)));
	}
}

void RecentRepositoriesPanel::applyFilter()
{
	for (int i = 0; i < topLevelItemCount(); ++i)
	{
		QTreeWidgetItem* item = topLevelItem(i);
		// A repository that matches brings its submodules with it: they are part of what was matched
		const bool repositoryMatches = matchesFilter(item);

		int shownSubmodules = 0;
		for (int child = 0; child < item->childCount(); ++child)
		{
			const bool show = repositoryMatches || matchesFilter(item->child(child));
			item->child(child)->setHidden(!show);
			shownSubmodules += show ? 1 : 0;
		}

		item->setHidden(!repositoryMatches && shownSubmodules == 0);
		// A match inside a repository has to be unfolded to be seen; one on the repository itself does not
		const bool matchIsInside = !repositoryMatches && shownSubmodules > 0;
		item->setExpanded(matchIsInside || _expandedRoots.contains(rootOf(item)));
	}
}

bool RecentRepositoriesPanel::matchesFilter(const QTreeWidgetItem* item) const
{
	return _filter.isEmpty() || rootOf(item).contains(_filter, Qt::CaseInsensitive);
}

void RecentRepositoriesPanel::openRepository(const QString& root, const QString& parentRoot)
{
	if (root.isEmpty())
		return;

	if (parentRoot.isEmpty())
		openRecentRepository(root, this); // only a listed repository can be dropped from the list
	else
		openSubmoduleRepositoryWindow(root, this);
}

void RecentRepositoriesPanel::showContextMenu(const QPoint& pos)
{
	if (topLevelItemCount() == 0)
		return; // an empty list has nothing to act on

	QMenu menu{ this };
	if (const QTreeWidgetItem* item = itemAt(pos))
	{
		// By value: opening a repository rebuilds this tree, and the items are gone by the time the action returns
		const QString root = rootOf(item);
		const QString parentRoot = rootOf(item->parent());

		menu.addAction(tr("&Open"), this, [this, root, parentRoot] { openRepository(root, parentRoot); });
		if (!parentRoot.isEmpty())
		{
			menu.addAction(tr("&View commit history"), this, [this, root] {
				if (const std::optional<RepositoryLocation> location = findSubmoduleRepository(root, this))
					showRepositoryHistory(*location);
			});
		}
		menu.addAction(textForPlatform(tr("Open in &Explorer"), tr("Open in &Finder"), tr("Open in &file manager")), this, [this, root] {
			if (!openFolderInFileManager(root))
			{
				MessageDialog::notice(this, tr("Folder not found"), tr("The folder does not exist - deleted, renamed, or on an unmounted drive."),
					QDir::toNativeSeparators(root));
			}
		});
		if (parentRoot.isEmpty()) // a submodule has no rows under it, and only its parent is listed
		{
			if (item->childCount() > 0)
			{
				const bool expanded = item->isExpanded();
				menu.addAction(expanded ? tr("&Hide submodules") : tr("&Show submodules"), this,
					[this, root, expanded] { setRepositoryExpanded(root, !expanded); });
			}
			menu.addAction(tr("&Remove from list"), this, [root] { RecentRepositories::forget(root); });
		}
		menu.addSeparator();
	}

	// Also in the Repository menu, which the welcome window does not have
	menu.addAction(tr("&Clear the list..."), this, [this] { clearRecentRepositories(this); });
	menu.exec(viewport()->mapToGlobal(pos));
}

QString RecentRepositoriesPanel::rootOf(const QTreeWidgetItem* item)
{
	return item ? item->data(0, RootRole).toString() : QString{};
}
