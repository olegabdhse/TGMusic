/*
TG Check: the chats row at the top, see window_top_chats.h.
*/
#include "window/window_top_chats.h"
#include "window/window_lang.h"

#include "window/window_session_controller.h"
#include "main/main_session.h"
#include "data/data_session.h"
#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_row.h"
#include "dialogs/dialogs_common.h"
#include "dialogs/dialogs_key.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_item_preview.h"
#include "window/window_ghost.h"
#include "data/data_chat_filters.h"
#include "data/data_stories.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "window/window_peer_menu.h"
#include "styles/style_chat.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"
#include "ui/painter.h"
#include "base/timer.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "ui/rp_widget.h"
#include "ui/userpic_view.h"
#include "ui/effects/animations.h"
#include "styles/style_basic.h"
#include "styles/style_dialogs.h"

#include <QtWidgets/QApplication>
#include <QtGui/QContextMenuEvent>
#include <QtGui/QKeyEvent>

namespace Window {
namespace {

constexpr auto kStoriesShown = 3;

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QFont FontOf(const style::font &base, int px) {
	auto result = base->f;
	result.setPixelSize(Px(px));
	return result;
}

// The bubble with the name and the last message, at the side of the
// hovered userpic (a child of the main widget: it goes over the cards).
class NameBubble final : public Ui::RpWidget {
public:
	explicit NameBubble(not_null<QWidget*> parent)
	: RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		hide();
	}

	void showFor(QPoint anchor, QString name, QString text) {
		_name = std::move(name);
		_text = std::move(text);
		const auto nameFont = FontOf(st::semiboldFont, 14);
		const auto textFont = FontOf(st::normalFont, 12);
		const auto w = std::clamp(
			std::max(
				QFontMetrics(nameFont).horizontalAdvance(_name),
				QFontMetrics(textFont).horizontalAdvance(_text)) + Px(28),
			Px(120),
			Px(320));
		const auto h = _text.isEmpty() ? Px(38) : Px(58);
		auto x = anchor.x() - w / 2;
		x = std::clamp(x, Px(8), parentWidget()->width() - w - Px(8));
		setGeometry(x, anchor.y(), w, h + Px(8));
		show();
		raise();
		_shown.start([=] { update(); }, 0., 1., 140, anim::easeOutCirc);
		update();
	}

	void hideBubble() {
		hide();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(_shown.value(1.));
		const auto r = QRectF(rect()).adjusted(0, Px(8), 0, 0);
		// A small arrow up to the userpic.
		auto path = QPainterPath();
		path.addRoundedRect(r, Px(12), Px(12));
		const auto c = width() / 2.;
		auto arrow = QPainterPath();
		arrow.moveTo(c - Px(7), r.top() + 1);
		arrow.lineTo(c, r.top() - Px(7));
		arrow.lineTo(c + Px(7), r.top() + 1);
		arrow.closeSubpath();
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 0x50));
		p.drawRoundedRect(r.translated(0, Px(2)), Px(12), Px(12));
		p.setBrush(st::windowBgOver);
		p.drawPath(path.united(arrow));
		const auto nameFont = FontOf(st::semiboldFont, 14);
		const auto textFont = FontOf(st::normalFont, 12);
		const auto inner = int(r.width()) - Px(28);
		p.setPen(st::windowBoldFg);
		p.setFont(nameFont);
		p.drawText(
			QRect(Px(14), int(r.top()) + Px(8), inner, Px(22)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(nameFont).elidedText(_name, Qt::ElideRight, inner));
		if (!_text.isEmpty()) {
			p.setPen(st::windowSubTextFg);
			p.setFont(textFont);
			p.drawText(
				QRect(Px(14), int(r.top()) + Px(30), inner, Px(18)),
				Qt::AlignLeft | Qt::AlignVCenter,
				QFontMetrics(textFont).elidedText(_text, Qt::ElideRight, inner));
		}
	}

private:
	QString _name;
	QString _text;
	Ui::Animations::Simple _shown;

};

// Two rows: the search, the folders and at the right the stories, the
// archive and the ghost; under them the userpics of the chosen chats.
class TopChats final : public Ui::RpWidget {
public:
	TopChats(
		not_null<QWidget*> parent,
		not_null<SessionController*> controller)
	: RpWidget(parent)
	, _controller(controller)
	, _bubble(Ui::CreateChild<NameBubble>(parent.get()))
	, _search(this, st::dialogsFilter, rpl::single(Window::Tr(u"Поиск чатов"_q))) {
		setObjectName(TopChatsObjectName());
		setMouseTracking(true);
		_search->hide();
		_search->changes() | rpl::on_next([=] {
			_query = _search->getLastText().trimmed().toLower();
			_scroll = 0;
			// As in the usual search: people and channels of all Telegram too.
			_global.clear();
			_listDirty = true;
			_globalTimer.callOnce(_query.size() >= 2 ? 400 : 0);
			update();
		}, lifetime());
		_search->cancelled() | rpl::on_next([=] {
			closeSearch();
		}, lifetime());
		// The list of Telegram stands out of the window while it is here:
		// its search (Ctrl+F, typing) comes to this one instead of the
		// usual search of Telegram.
		QObject::connect(qApp, &QApplication::focusChanged, this, [=](
				QWidget *old,
				QWidget *now) {
			if (!now || isHidden()) {
				return;
			}
			auto w = now;
			while (w && w->parentWidget() != parentWidget()) {
				w = w->parentWidget();
			}
			if (!w || !w->property("tgcheckBoardHidden").toBool()) {
				return;
			}
			// A key (Ctrl+F or typing) opens this search with the text;
			// the focus that came there by itself (leaving the board,
			// closing a chat) goes back to the window, no search.
			if (crl::now() - _lastKeyTime < 400) {
				const auto text = base::take(_lastKeyText);
				openSearch();
				if (!text.isEmpty()) {
					crl::on_main(this, [=] {
						_search->setText(_search->getLastText() + text);
						_search->setCursorPosition(_search->getLastText().size());
					});
				}
			} else {
				crl::on_main(this, [=] {
					if (const auto main = parentWidget()) {
						main->setFocus();
					}
				});
			}
		});
		base::install_event_filter(this, qApp, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::KeyPress && !isHidden()) {
				const auto key = static_cast<QKeyEvent*>(e.get());
				const auto text = key->text();
				const auto find = (key->key() == Qt::Key_F)
					&& (key->modifiers() & Qt::ControlModifier);
				if (find || (!text.isEmpty() && text.at(0).isPrint())) {
					_lastKeyTime = crl::now();
					_lastKeyText = find ? QString() : text;
				}
			}
			return base::EventFilterResult::Continue;
		});
		// Out of the search field with nothing typed: the search closes.
		_search->focusedChanges() | rpl::on_next([=](bool focused) {
			if (!focused && _searchOpen && _query.isEmpty()) {
				closeSearch();
			}
		}, lifetime());
		// Repaints come together: a burst of events is one repaint, the
		// list of chats is counted again only when the chats change.
		_repaint.setCallback([=] { update(); });
		_globalTimer.setCallback([=] { searchGlobal(); });
		const auto changed = [=] {
			_listDirty = true;
			scheduleRepaint();
		};
		const auto session = &controller->session();
		session->data().chatsListChanges(
		) | rpl::on_next(changed, lifetime());
		session->data().unreadBadgeChanges(
		) | rpl::on_next([=] { scheduleRepaint(); }, lifetime());
		session->data().chatsFilters().changed(
		) | rpl::on_next(changed, lifetime());
		session->data().stories().sourcesChanged(
			Data::StorySourcesList::NotHidden
		) | rpl::on_next(changed, lifetime());
		session->changes().historyUpdates(
			Data::HistoryUpdate::Flag::UnreadView
				| Data::HistoryUpdate::Flag::MessageSent
		) | rpl::on_next([=](const Data::HistoryUpdate &update) {
			if (update.flags & Data::HistoryUpdate::Flag::MessageSent) {
				_listDirty = true;
			}
			scheduleRepaint();
		}, lifetime());
		// Every downloaded part of any file comes here (the music plays
		// by parts): the userpics are seen at most 4 times a second.
		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			const auto now = crl::now();
			if (now - _lastDownloadRepaint >= 250) {
				_lastDownloadRepaint = now;
				scheduleRepaint();
			}
		}, lifetime());
		controller->activeChatChanges(
		) | rpl::on_next([=] { scheduleRepaint(); }, lifetime());
		controller->activeChatsFilter(
		) | rpl::on_next([=] {
			_scroll = 0;
			_listDirty = true;
			scheduleRepaint();
		}, lifetime());
		Ghost::EnabledValue() | rpl::on_next([=] { scheduleRepaint(); }, lifetime());
		hide();
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		_search->resizeToWidth(std::max(chipsArea().width(), Px(120)));
		_search->moveToLeft(chipsArea().x(), chipsArea().y() + (chipsArea().height() - _search->height()) / 2);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		p.setPen(Qt::NoPen);
		p.setBrush(st::dialogsBg);
		p.drawRoundedRect(QRectF(rect()), Px(14), Px(14));
		paintTopRow(p);
		paintChats(p);
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		auto over = false;
		for (const auto &hit : _hits) {
			over = over || hit.rect.contains(_mouse);
		}
		const auto item = itemAt(_mouse);
		setCursor((item || over) ? style::cur_pointer : style::cur_default);
		if (item != _hovered) {
			_hovered = item;
			if (item) {
				showBubble(item);
			} else {
				_bubble->hideBubble();
			}
		}
		update();
	}

	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		_hovered = nullptr;
		_bubble->hideBubble();
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (const auto history = itemAt(e->pos())) {
			_bubble->hideBubble();
			if (_stories) {
				_controller->openPeerStories(
					history->peer->id,
					Data::StorySourcesList::NotHidden);
				return;
			}
			// A group with topics: its topics come out as the list, as a
			// click in the usual list does (it opened as one chat before).
			if (const auto forum = history->peer->forum()) {
				if (_controller->shownForum().current() == forum) {
					_controller->closeForum();
					return;
				}
				_controller->showForum(
					forum,
					SectionShow(SectionShow::Way::ClearStack)
						.withChildColumn());
				if (_controller->shownForum().current() == forum
					&& forum->peer()->viewForumAsMessages()) {
					_controller->showThread(
						history,
						ShowAtUnreadMsgId,
						SectionShow::Way::ClearStack);
				}
				return;
			}
			if (_controller->shownForum().current()) {
				_controller->closeForum();
			}
			_controller->showThread(
				history,
				ShowAtUnreadMsgId,
				SectionShow::Way::ClearStack);
			return;
		}
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(e->pos())) {
				if (const auto callback = _hits[i].callback) {
					callback();
				}
				return;
			}
		}
	}

	void contextMenuEvent(QContextMenuEvent *e) override {
		const auto history = _stories ? nullptr : itemAt(e->pos());
		if (!history) {
			return;
		}
		_bubble->hideBubble();
		_menu = base::make_unique_q<Ui::PopupMenu>(
			this,
			st::popupMenuExpandedSeparator);
		Window::FillDialogsEntryMenu(
			_controller,
			Dialogs::EntryState{
				.key = Dialogs::Key(history),
				.section = Dialogs::EntryState::Section::ContextMenu,
				.filterId = _archive ? FilterId(0) : _controller->activeChatsFilterCurrent(),
			},
			Ui::Menu::CreateAddActionCallback(_menu));
		if (_menu->empty()) {
			_menu = nullptr;
			return;
		}
		_menu->popup(e->globalPos());
		e->accept();
	}

	void wheelEvent(QWheelEvent *e) override {
		const auto pixel = e->pixelDelta();
		const auto delta = pixel.isNull()
			? -(e->angleDelta().x() ? e->angleDelta().x() : e->angleDelta().y()) / 2
			: -(pixel.x() ? pixel.x() : pixel.y());
		if (chipsArea().contains(e->position().toPoint())) {
			_chipsScroll = std::clamp(
				_chipsScroll + delta,
				0,
				std::max(0, _chipsWidth - chipsArea().width()));
		} else {
			_scroll = std::clamp(
				_scroll + delta,
				0,
				std::max(0, _contentWidth - width()));
			_hovered = nullptr;
			_bubble->hideBubble();
		}
		update();
		e->accept();
	}

	void hideEvent(QHideEvent *e) override {
		_bubble->hideBubble();
	}

private:
	struct Item {
		QRect rect;
		not_null<History*> history;
	};
	struct Hit {
		QRect rect;
		Fn<void()> callback;
	};

	[[nodiscard]] int rowTop() const {
		return Px(10);
	}
	[[nodiscard]] int rowHeight() const {
		return Px(32);
	}
	[[nodiscard]] int rightButtonsWidth() const {
		return storiesWidth() + Px(8) + archiveWidth() + Px(8) + Px(70) + Px(12);
	}
	[[nodiscard]] const std::vector<Data::StoriesSourceInfo> &storySources() const {
		return _controller->session().data().stories().sources(
			Data::StorySourcesList::NotHidden);
	}
	// A few overlapping rings, as the folded stories of the usual list.
	[[nodiscard]] int storiesWidth() const {
		const auto count = std::min(int(storySources().size()), kStoriesShown);
		return Px(36) + std::max(count - 1, 0) * Px(14);
	}
	[[nodiscard]] QString archiveCount() const {
		const auto folder = _controller->session().data().folderLoaded(Data::Folder::kId);
		if (!folder) {
			return QString();
		}
		const auto unread = folder->chatsList()->unreadState();
		const auto count = unread.chats + unread.marks;
		return (count <= 0)
			? QString()
			: (count > 99)
			? u"99+"_q
			: QString::number(count);
	}
	[[nodiscard]] int archivePillWidth(const QString &text) const {
		return std::max(
			Px(18),
			QFontMetrics(FontOf(st::semiboldFont, 11)).horizontalAdvance(text) + Px(8));
	}
	// The whole of the icon and the number: the selection takes them both.
	[[nodiscard]] int archiveWidth() const {
		const auto text = archiveCount();
		return Px(8)
			+ st::menuIconArchive.width()
			+ (text.isEmpty() ? 0 : (Px(2) + archivePillWidth(text)))
			+ Px(8);
	}
	[[nodiscard]] QRect chipsArea() const {
		const auto left = Px(12) + Px(32) + Px(10);
		return QRect(
			left,
			rowTop(),
			std::max(width() - left - rightButtonsWidth() - Px(10), 1),
			rowHeight());
	}

	void openSearch() {
		_searchOpen = true;
		_archive = false;
		_stories = false;
		_search->show();
		_search->raise();
		update();
		// After the click is over: the field keeps the focus.
		crl::on_main(this, [=] {
			_search->setFocusFast();
		});
	}

	void searchGlobal() {
		auto &api = _controller->session().api();
		if (_globalRequest) {
			api.request(base::take(_globalRequest)).cancel();
		}
		const auto query = _query;
		if (query.size() < 2) {
			return;
		}
		const auto session = &_controller->session();
		_globalRequest = api.request(MTPcontacts_Search(
			MTP_flags(0),
			MTP_string(query),
			MTP_int(30)
		)).done([=](const MTPcontacts_Found &result) {
			_globalRequest = 0;
			if (query != _query) {
				return;
			}
			const auto &data = result.data();
			session->data().processUsers(data.vusers());
			session->data().processChats(data.vchats());
			_global.clear();
			for (const auto &list : { data.vmy_results().v, data.vresults().v }) {
				for (const auto &id : list) {
					_global.push_back(session->data().peer(peerFromMTP(id)));
				}
			}
			_listDirty = true;
			update();
		}).fail([=] {
			_globalRequest = 0;
		}).send();
	}

	void closeSearch() {
		_searchOpen = false;
		_global.clear();
		_globalTimer.cancel();
		_query = QString();
		_search->clear();
		_search->hide();
		_scroll = 0;
		update();
	}

	void paintTopRow(QPainter &p) {
		const auto top = rowTop();
		const auto h = rowHeight();
		// The search.
		{
			const auto r = QRect(Px(12), top, Px(32), h);
			const auto on = _searchOpen;
			if (on || r.contains(_mouse)) {
				p.setPen(Qt::NoPen);
				p.setBrush(on ? st::activeButtonBg : st::windowBgOver);
				p.drawEllipse(r);
			}
			const auto &icon = st::menuIconSearch;
			icon.paint(
				p,
				r.x() + (r.width() - icon.width()) / 2,
				r.y() + (r.height() - icon.height()) / 2,
				width(),
				on ? st::activeButtonFg->c : st::windowSubTextFg->c);
			_hits.push_back({ r, [=] {
				if (_searchOpen) {
					closeSearch();
				} else {
					openSearch();
				}
			} });
		}
		// The folders as chips (hidden while searching).
		if (!_searchOpen) {
			const auto area = chipsArea();
			p.save();
			p.setClipRect(area);
			const auto font = FontOf(st::semiboldFont, 12);
			const auto active = _controller->activeChatsFilterCurrent();
			auto chips = std::vector<std::pair<FilterId, QString>>{
				{ FilterId(0), Window::Tr(u"Все"_q) },
			};
			for (const auto &filter : _controller->session().data().chatsFilters().list()) {
				if (filter.id()) {
					chips.emplace_back(filter.id(), filter.title().text.text);
				}
			}
			auto x = area.x() - _chipsScroll;
			for (const auto &[id, title] : chips) {
				const auto w = QFontMetrics(font).horizontalAdvance(title) + Px(24);
				const auto r = QRect(x, top + Px(2), w, h - Px(4));
				x += w + Px(6);
				const auto on = !_archive && !_stories && (id == active);
				p.setPen(Qt::NoPen);
				p.setBrush(on
					? st::activeButtonBg
					: (r.contains(_mouse) ? st::windowBgRipple : st::windowBgOver));
				p.drawRoundedRect(QRectF(r), r.height() / 2., r.height() / 2.);
				p.setPen(on ? st::activeButtonFg : st::windowBoldFg);
				p.setFont(font);
				p.drawText(r, Qt::AlignCenter, title);
				const auto chipId = id;
				if (r.intersects(area)) {
					_hits.push_back({ r.intersected(area), [=] {
						_archive = false;
						_stories = false;
						_scroll = 0;
						_controller->setActiveChatsFilter(chipId);
						update();
					} });
				}
			}
			_chipsWidth = (x + _chipsScroll) - area.x();
			p.restore();
		}
		// At the right: the stories, the archive, the ghost.
		auto right = width() - Px(12);
		{
			// The ghost and its switch, as next to the archive in the list.
			const auto r = QRect(right - Px(70), top, Px(70), h);
			right = r.x() - Px(8);
			if (r.contains(_mouse)) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgOver);
				p.drawRoundedRect(QRectF(r), h / 2., h / 2.);
			}
			const auto on = Ghost::Enabled();
			const auto ghost = QRectF(r.x() + Px(8), r.y() + (h - Px(17)) / 2., Px(17), Px(17));
			Ghost::PaintIcon(p, ghost, on ? st::windowActiveTextFg->c : st::windowSubTextFg->c);
			const auto track = QRectF(ghost.right() + Px(6), r.y() + (h - Px(16)) / 2., Px(30), Px(16));
			p.setPen(Qt::NoPen);
			p.setBrush(on ? st::windowActiveTextFg->c : st::windowBgRipple->c);
			p.drawRoundedRect(track, Px(8), Px(8));
			p.setBrush(QColor(255, 255, 255));
			const auto knob = Px(10);
			p.drawEllipse(QRectF(
				on ? (track.right() - Px(3) - knob) : (track.left() + Px(3)),
				track.center().y() - knob / 2.,
				knob,
				knob));
			_hits.push_back({ r, [=] { Ghost::Toggle(_controller); } });
		}
		{
			// The archive: its chats in the row, the unread count.
			const auto folder = _controller->session().data().folderLoaded(Data::Folder::kId);
			const auto archiveFull = archiveWidth();
			const auto r = QRect(right - archiveFull, top, archiveFull, h);
			right = r.x() - Px(8);
			if (folder) {
				if (_archive || r.contains(_mouse)) {
					p.setPen(Qt::NoPen);
					p.setBrush(_archive ? st::activeButtonBg : st::windowBgOver);
					p.drawRoundedRect(QRectF(r), h / 2., h / 2.);
				}
				const auto &icon = st::menuIconArchive;
				icon.paint(
					p,
					r.x() + Px(8),
					r.y() + (h - icon.height()) / 2,
					width(),
					_archive ? st::activeButtonFg->c : st::windowSubTextFg->c);
				const auto text = archiveCount();
				if (!text.isEmpty()) {
					const auto font = FontOf(st::semiboldFont, 11);
					const auto w = archivePillWidth(text);
					const auto pill = QRectF(r.x() + Px(8) + icon.width() + Px(2), r.y() + (h - Px(18)) / 2., w, Px(18));
					p.setPen(Qt::NoPen);
					p.setBrush(st::dialogsUnreadBgMuted);
					p.drawRoundedRect(pill, Px(9), Px(9));
					p.setPen(st::dialogsUnreadFg);
					p.setFont(font);
					p.drawText(pill, Qt::AlignCenter, text);
				}
				_hits.push_back({ r, [=] {
					_archive = !_archive;
					_stories = false;
					_scroll = 0;
					if (_searchOpen) {
						closeSearch();
					}
					update();
				} });
			}
		}
		{
			// The stories: a few rings, a click shows them all in the row
			// below; there a click on one opens it.
			const auto &sources = storySources();
			const auto storiesFull = storiesWidth();
			const auto r = QRect(right - storiesFull, top - Px(2), storiesFull, Px(36));
			if (!sources.empty()) {
				if (_stories || r.contains(_mouse)) {
					p.setPen(Qt::NoPen);
					p.setBrush(_stories ? st::activeButtonBg : st::windowBgOver);
					p.drawRoundedRect(QRectF(r), r.height() / 2., r.height() / 2.);
				}
				const auto shown = std::min(int(sources.size()), kStoriesShown);
				for (auto i = shown - 1; i >= 0; --i) {
					const auto &source = sources[i];
					const auto one = QRect(r.x() + i * Px(14), r.y(), Px(36), Px(36));
					const auto peer = _controller->session().data().peer(source.id);
					const auto unread = (source.unreadCount > 0);
					p.setPen(Qt::NoPen);
					p.setBrush(st::dialogsBg);
					p.drawEllipse(one.marginsRemoved(QMargins(Px(1), Px(1), Px(1), Px(1))));
					const auto inner = one.marginsRemoved(QMargins(Px(4), Px(4), Px(4), Px(4)));
					peer->paintUserpic(p, _userpics[peer], inner.x(), inner.y(), inner.width(), true);
					paintStoryRing(p, one, unread);
				}
				_hits.push_back({ r, [=] {
					_stories = !_stories;
					_archive = false;
					_scroll = 0;
					if (_searchOpen) {
						closeSearch();
					}
					_bubble->hideBubble();
					update();
				} });
			} else {
				_stories = false;
			}
		}
	}

	void paintStoryRing(QPainter &p, QRect rect, bool unread) {
		auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
		gradient.setColorAt(0., unread ? QColor(0x2A, 0xAB, 0xEE) : st::windowSubTextFg->c);
		gradient.setColorAt(1., unread ? QColor(0x8E, 0x6B, 0xF5) : st::windowSubTextFg->c);
		p.setPen(QPen(QBrush(gradient), Px(2)));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(QRectF(rect).adjusted(Px(1), Px(1), -Px(1), -Px(1)));
	}

	void paintChats(QPainter &p) {
		_items.clear();
		const auto size = Px(40);
		const auto step = size + Px(12);
		const auto top = rowTop() + rowHeight() + Px(10);
		const auto active = _controller->activeChatCurrent().history();
		auto x = Px(14) - _scroll;
		auto index = 0;
		for (const auto history : histories()) {
			const auto rect = QRect(x, top, size, size);
			x += step;
			++index;
			if (rect.right() < 0) {
				continue;
			} else if (rect.x() > width()) {
				continue;
			}
			_items.push_back({ rect, history });
			const auto peer = history->peer;
			const auto over = rect.contains(_mouse);
			if (_stories) {
				auto unread = false;
				for (const auto &source : storySources()) {
					if (source.id == peer->id) {
						unread = (source.unreadCount > 0);
						break;
					}
				}
				paintStoryRing(p, rect.marginsAdded(QMargins(Px(3), Px(3), Px(3), Px(3))), unread);
			} else if (over || history == active) {
				p.setPen(QPen(
					history == active ? st::windowActiveTextFg->c : st::windowSubTextFg->c,
					Px(2)));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(QRectF(rect).adjusted(-Px(3), -Px(3), Px(3), Px(3)));
			}
			p.setPen(Qt::NoPen);
			peer->paintUserpic(p, _userpics[peer], rect.x(), rect.y(), size, true);
			const auto badges = history->chatListBadgesState();
			if (badges.unread || badges.unreadCounter > 0) {
				const auto text = (badges.unreadCounter > 99)
					? u"99+"_q
					: (badges.unreadCounter > 0)
					? QString::number(badges.unreadCounter)
					: QString();
				const auto font = FontOf(st::semiboldFont, 11);
				const auto w = std::max(
					Px(18),
					QFontMetrics(font).horizontalAdvance(text) + Px(10));
				const auto badge = QRectF(
					rect.right() - w + Px(6),
					rect.bottom() - Px(14),
					w,
					Px(18));
				p.setPen(QPen(st::dialogsBg, Px(2)));
				p.setBrush(badges.unreadMuted ? st::dialogsUnreadBgMuted : st::dialogsUnreadBg);
				p.drawRoundedRect(badge, Px(9), Px(9));
				if (!text.isEmpty()) {
					p.setPen(st::dialogsUnreadFg);
					p.setFont(font);
					p.drawText(badge, Qt::AlignCenter, text);
				}
				p.setPen(Qt::NoPen);
			}
		}
		if (!index) {
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 13));
			p.drawText(
				QRect(Px(14), top, width() - Px(28), size),
				Qt::AlignLeft | Qt::AlignVCenter,
				_searchOpen ? Window::Tr(u"Ничего не нашлось"_q) : Window::Tr(u"Здесь пока нет чатов"_q));
		}
		_contentWidth = Px(14) + index * step;
		const auto fade = Px(28);
		auto bg = st::dialogsBg->c;
		auto clear = bg;
		clear.setAlpha(0);
		const auto band = QRect(0, top - Px(4), width(), size + Px(8));
		if (_scroll > 0) {
			auto left = QLinearGradient(0, 0, fade, 0);
			left.setColorAt(0., bg);
			left.setColorAt(1., clear);
			p.fillRect(QRect(0, band.y(), fade, band.height()), left);
		}
		if (_scroll + width() < _contentWidth) {
			auto right = QLinearGradient(width() - fade, 0, width(), 0);
			right.setColorAt(0., clear);
			right.setColorAt(1., bg);
			p.fillRect(QRect(width() - fade, band.y(), fade, band.height()), right);
		}
	}

	void scheduleRepaint() {
		if (!_repaint.isActive()) {
			_repaint.callOnce(30);
		}
	}

	// The chats of the row, counted again only when they or the way of
	// showing them (the folder, the archive, the search) change.
	[[nodiscard]] const std::vector<not_null<History*>> &histories() const {
		const auto key = u"%1|%2|%3|%4"_q
			.arg((_archive ? 1 : 0) + (_stories ? 2 : 0))
			.arg(_searchOpen ? 1 : 0)
			.arg(_query)
			.arg(int(_controller->activeChatsFilterCurrent()));
		if (_listDirty || key != _listKey) {
			_listDirty = false;
			_listKey = key;
			_list = countHistories();
		}
		return _list;
	}

	[[nodiscard]] std::vector<not_null<History*>> countHistories() const {
		auto result = std::vector<not_null<History*>>();
		auto &data = _controller->session().data();
		const auto add = [&](not_null<Dialogs::IndexedList*> list) {
			for (const auto &row : *list) {
				const auto history = row->history();
				if (!history) {
					continue;
				}
				if (!_query.isEmpty()) {
					const auto name = (history->peer->isSelf()
						? Window::Tr(u"Избранное"_q)
						: history->peer->name()).toLower();
					if (!name.contains(_query)
						&& !history->peer->username().toLower().contains(_query)) {
						continue;
					}
				}
				result.push_back(history);
				if (result.size() >= 300) {
					break;
				}
			}
		};
		if (_stories) {
			for (const auto &source : storySources()) {
				result.push_back(data.history(source.id));
			}
		} else if (_archive) {
			if (const auto folder = data.folderLoaded(Data::Folder::kId)) {
				add(folder->chatsList()->indexed());
			}
		} else if (_searchOpen) {
			// Nothing typed: the chats as they are, not the archive with them.
			add(data.chatsList()->indexed());
			if (!_query.isEmpty()) {
				if (const auto folder = data.folderLoaded(Data::Folder::kId)) {
					add(folder->chatsList()->indexed());
				}
				for (const auto &peer : _global) {
					const auto history = data.history(peer);
					if (!ranges::contains(result, history)) {
						result.push_back(history);
					}
				}
			}
		} else if (const auto id = _controller->activeChatsFilterCurrent()) {
			add(data.chatsFilters().chatsList(id)->indexed());
		} else {
			add(data.chatsList()->indexed());
		}
		return result;
	}

	[[nodiscard]] History *itemAt(QPoint point) const {
		for (const auto &item : _items) {
			if (item.rect.contains(point)) {
				return item.history.get();
			}
		}
		return nullptr;
	}

	void showBubble(not_null<History*> history) {
		const auto i = ranges::find(_items, history, &Item::history);
		if (i == end(_items)) {
			return;
		}
		auto text = QString();
		if (const auto last = _stories ? nullptr : history->lastMessage()) {
			text = last->toPreview({ .hideSender = false, .generateImages = false }).text.text;
		}
		const auto anchor = mapTo(
			parentWidget(),
			QPoint(i->rect.center().x(), i->rect.bottom() + Px(6)));
		const auto peer = history->peer;
		_bubble->showFor(
			anchor,
			peer->isSelf() ? Window::Tr(u"Избранное"_q) : peer->name(),
			text.simplified());
	}

	const not_null<SessionController*> _controller;
	const not_null<NameBubble*> _bubble;
	object_ptr<Ui::InputField> _search;
	QString _query;
	bool _searchOpen = false;
	std::vector<not_null<PeerData*>> _global;
	mtpRequestId _globalRequest = 0;
	base::Timer _globalTimer;
	base::Timer _repaint;
	crl::time _lastDownloadRepaint = 0;
	mutable bool _listDirty = true;
	mutable QString _listKey;
	mutable std::vector<not_null<History*>> _list;
	crl::time _lastKeyTime = 0;
	QString _lastKeyText;
	bool _archive = false;
	bool _stories = false;
	base::unique_qptr<Ui::PopupMenu> _menu;
	std::vector<Item> _items;
	std::vector<Hit> _hits;
	History *_hovered = nullptr;
	QPoint _mouse = QPoint(-1, -1);
	int _scroll = 0;
	int _contentWidth = 0;
	int _chipsScroll = 0;
	int _chipsWidth = 0;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpics;

};

} // namespace

QString TopChatsObjectName() {
	return u"tgcheck_top_chats"_q;
}

not_null<QWidget*> CreateTopChats(
		not_null<QWidget*> main,
		not_null<SessionController*> controller) {
	return Ui::CreateChild<TopChats>(main.get(), controller);
}

} // namespace Window
