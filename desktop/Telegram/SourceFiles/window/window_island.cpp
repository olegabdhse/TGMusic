/*
TG Check: the island, see window_island.h.
*/
#include "window/window_island.h"
#include "window/window_system_music.h"
#include "window/window_vsync.h"
#include "ui/widgets/popup_menu.h"
#include <QtGui/QContextMenuEvent>
#include "window/window_lang.h"
#include "window/window_audio_levels.h"
#include "base/random.h"
#include "window/window_music.h"
#include "window/window_cast.h"
#include "data/data_media_types.h"

#include "window/window_session_controller.h"
#include "window/window_controller.h"
#include "window/window_separate_id.h"
#include "window/main_window.h"
#include "mainwindow.h"
#include "core/application.h"
#include "main/main_session.h"
#include "data/data_session.h"
#include "data/data_folder.h"
#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "data/data_chat.h"
#include "data/data_channel.h"
#include "data/data_user.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "history/view/history_view_element.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "media/media_common.h"
#include "core/core_settings.h"
#include "data/data_saved_music.h"
#include "window/window_music_covers.h"
#include "styles/style_media_player.h"

#include <cmath>
#include <numbers>
#include "api/api_common.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "ui/image/image.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "settings.h"
#include "styles/style_basic.h"
#include "styles/style_widgets.h"
#include "styles/style_layers.h"

#include "window/window_lock_widgets.h"
#include "ui/widgets/fields/password_input.h"
#include "base/system_unlock.h"
#include "core/core_settings.h"
#include "lang/lang_keys.h"
#include "styles/style_window_lock_widgets.h"
#include "styles/style_layers.h"
#include "ui/widgets/buttons.h"
#include <QtCore/QSettings>
#include <QtGui/QKeyEvent>
#include <QtGui/QScreen>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QApplication>

namespace Window {
namespace {

using Type = AudioMsgId::Type;

// Margins of the window around the capsule, for the shadow.
constexpr auto kShadowLeft = 22;
constexpr auto kShadowTop = 8;
constexpr auto kShadowRight = 22;
constexpr auto kShadowBottom = 22;
constexpr auto kGap = 4;

constexpr auto kPadAlong = 8;
constexpr auto kPadAcross = 7;
constexpr auto kApp = 42;
constexpr auto kChat = 46;
constexpr auto kChatMargin = 4;
constexpr auto kMusic = 50;
constexpr auto kCross = kChat + 2 * kChatMargin;
constexpr auto kPlayerAlong = 340;
constexpr auto kPlayerAlongVertical = 236;
constexpr auto kRays = 40;
constexpr auto kMaxChats = 4;
constexpr auto kMinimalScale = 0.68;
constexpr auto kPressForDrag = crl::time(380);
constexpr auto kShowDuration = crl::time(380);
constexpr auto kHideDuration = crl::time(200);

const auto kBg = QColor(0x0B, 0x10, 0x16, 0xF2);
const auto kBorder = QColor(0xFF, 0xFF, 0xFF, 0x26);
const auto kAccent = QColor(0x2A, 0xAB, 0xEE);
const auto kAccentOver = QColor(0x46, 0xB9, 0xF3);
const auto kViolet = QColor(0x8E, 0x6B, 0xF5);
const auto kText = QColor(0xF5, 0xF7, 0xFA);
const auto kTextDim = QColor(0xF5, 0xF7, 0xFA, 0x99);
const auto kDivider = QColor(0xFF, 0xFF, 0xFF, 0x33);

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QString PlaceFile() {
	return cWorkingDir() + u"tdata/tgcheck_island.ini"_q;
}

[[nodiscard]] rpl::event_stream<> &SettingsChangesStream() {
	static auto result = rpl::event_stream<>();
	return result;
}

[[nodiscard]] bool ReadFlag(const QString &key) {
	auto settings = QSettings(PlaceFile(), QSettings::IniFormat);
	return settings.value(key, true).toBool();
}

void WriteFlag(const QString &key, bool value) {
	{
		auto settings = QSettings(PlaceFile(), QSettings::IniFormat);
		settings.setValue(key, value);
	}
	SettingsChangesStream().fire({});
}

// When you wrote to each chat last, as LastOutgoingUtc of the TG Check app:
// remembered for every message you send and kept between the starts. The
// history alone knew it only while your message was in its loaded part, so
// the chats where you were answered dropped out of the island.
[[nodiscard]] base::flat_map<uint64, TimeId> &SentDates() {
	static auto result = [] {
		auto map = base::flat_map<uint64, TimeId>();
		auto settings = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat);
		settings.beginGroup(u"sent"_q);
		for (const auto &key : settings.childKeys()) {
			map[key.toULongLong()] = TimeId(settings.value(key).toLongLong());
		}
		return map;
	}();
	return result;
}

void RememberSent(PeerId peer, TimeId date) {
	auto &map = SentDates();
	auto &known = map[peer.value];
	if (known >= date) {
		return;
	}
	known = date;
	// The 300 freshest are enough (with 60 the chats past them were thrown
	// out and taken again on every look at the chats, written each time).
	if (map.size() > 300) {
		auto oldest = map.begin();
		for (auto i = map.begin(); i != map.end(); ++i) {
			if (i->second < oldest->second) {
				oldest = i;
			}
		}
		map.erase(oldest);
	}
	// Written a few seconds later, once for all the changes, and not on
	// the main thread: the file was saved (with a lock and a sync) right
	// here on every new date, the main thread stood for over 100 ms and all
	// the animations froze for a moment.
	static auto scheduled = false;
	if (scheduled) {
		return;
	}
	scheduled = true;
	base::call_delayed(5000, [] {
		scheduled = false;
		const auto copy = SentDates();
		const auto path = cWorkingDir() + u"tdata/tgcheck_island.ini"_q;
		crl::async([=] {
			static auto writing = QMutex();
			QMutexLocker lock(&writing);
			auto settings = QSettings(path, QSettings::IniFormat);
			settings.remove(u"sent"_q);
			settings.beginGroup(u"sent"_q);
			for (const auto &[key, value] : copy) {
				settings.setValue(QString::number(key), qint64(value));
			}
		});
	});
}

[[nodiscard]] bool IslandPeer(not_null<PeerData*> peer) {
	if (peer->isSelf()) {
		return false;
	} else if (const auto user = peer->asUser()) {
		return !user->isBot() && !user->isServiceUser();
	}
	return peer->isChat() || peer->isMegagroup();
}

[[nodiscard]] TimeId LastOutgoing(not_null<History*> history) {
	const auto known = [&] {
		const auto &map = SentDates();
		const auto i = map.find(history->peer->id.value);
		return (i != end(map)) ? i->second : TimeId(0);
	}();
	const auto loaded = [&]() -> TimeId {
	if (const auto last = history->lastMessage()) {
		if (last->out()) {
			return last->date();
		}
	}
	auto checked = 0;
	for (auto b = history->blocks.rbegin(); b != history->blocks.rend(); ++b) {
		const auto &messages = (*b)->messages;
		for (auto m = messages.rbegin(); m != messages.rend(); ++m) {
			const auto item = (*m)->data();
			if (item->out() && !item->isService()) {
				return item->date();
			}
			if (++checked > 40) {
				return 0;
			}
		}
	}
	return 0;
	}();
	if (loaded > known) {
		RememberSent(history->peer->id, loaded);
	}
	return std::max(loaded, known);
}

} // namespace

bool IslandEnabled() {
	return ReadFlag(u"enabled"_q);
}

void SetIslandEnabled(bool enabled) {
	WriteFlag(u"enabled"_q, enabled);
}

bool IslandMusicEnabled() {
	return ReadFlag(u"music"_q);
}

void SetIslandMusicEnabled(bool enabled) {
	WriteFlag(u"music"_q, enabled);
}

rpl::producer<> IslandSettingsChanges() {
	return SettingsChangesStream().events();
}

// Quick reply from the island: the chat name and an input field.

// The passcode asked where the mini chat opens: the chat window itself can
// not exist while the app is locked (Telegram stops the app on it), so a
// small window of the same size takes its place until the code is right.
class IslandUnlock final : public Ui::RpWidget {
public:
	IslandUnlock() : RpWidget(nullptr) {
		setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
		setAttribute(Qt::WA_TranslucentBackground);
		setWindowTitle(u"TGMusic"_q);
		setMouseTracking(true);
		_passcode.create(this, st::passcodeInput, tr::lng_passcode_ph());
		_submit.create(this, tr::lng_passcode_submit(), st::passcodeSubmit);
		_passcode->show();
		_submit->show();
		connect(_passcode, &Ui::MaskedInputField::changed, [=] {
			if (!_error.isEmpty()) {
				_error = QString();
				update();
			}
		});
		connect(_passcode, &Ui::MaskedInputField::submitted, [=] {
			submit();
		});
		_submit->setClickedCallback([=] { submit(); });
		// Windows Hello, when it is turned on in the settings of Telegram.
		if (Core::App().settings().systemUnlockEnabled()) {
			_hello.create(
				this,
				rpl::single(tr::lng_passcode_winhello_unlock(tr::now)),
				st::passcodeSubmit);
			_hello->setClickedCallback([=] { suggestHello(); });
			_hello->hide();
			base::SystemUnlockStatus(
			) | rpl::on_next([=](base::SystemUnlockAvailability status) {
				const auto available = status.known && status.available;
				_hello->setVisible(available);
				if (available && !_helloSuggested && isVisible()) {
					_helloSuggested = true;
					crl::on_main(this, [=] { suggestHello(); });
				}
				resizeEvent(nullptr);
			}, lifetime());
		}
	}

	void showAt(QRect geometry) {
		_error = QString();
		_helloSuggested = false;
		setGeometry(geometry);
		show();
		raise();
		activateWindow();
		_passcode->setFocusFast();
		if (_hello && !_hello->isHidden()) {
			_helloSuggested = true;
			crl::on_main(this, [=] { suggestHello(); });
		}
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = style::ConvertScale(14);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(rect()), radius, radius);
		p.setFont(st::passcodeHeaderFont);
		p.setPen(st::windowFg);
		p.drawText(
			QRect(
				0,
				_passcode->y() - st::passcodeHeaderHeight,
				width(),
				st::passcodeHeaderHeight),
			tr::lng_passcode_enter(tr::now),
			style::al_center);
		if (!_error.isEmpty()) {
			p.setFont(st::boxTextFont);
			p.setPen(st::boxTextFgError);
			p.drawText(
				QRect(
					0,
					_passcode->y() + _passcode->height(),
					width(),
					st::passcodeSubmitSkip),
				_error,
				style::al_center);
		}
		// The cross at the top right closes it.
		const auto cross = closeRect();
		auto pen = QPen(
			_closeOver ? st::windowBoldFg : st::windowSubTextFg,
			style::ConvertScale(2));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto c = QPointF(cross.center()) + QPointF(0.5, 0.5);
		const auto d = style::ConvertScale(6);
		p.drawLine(c + QPointF(-d, -d), c + QPointF(d, d));
		p.drawLine(c + QPointF(-d, d), c + QPointF(d, -d));
	}

	void resizeEvent(QResizeEvent *e) override {
		const auto w = std::min(
			st::passcodeInput.width,
			width() - 2 * style::ConvertScale(24));
		_passcode->resize(w, _passcode->height());
		const auto helloShown = _hello && !_hello->isHidden();
		const auto total = st::passcodeHeaderHeight
			+ _passcode->height()
			+ st::passcodeSubmitSkip
			+ _submit->height()
			+ (helloShown ? (style::ConvertScale(12) + _hello->height()) : 0);
		auto top = (height() - total) / 2 + st::passcodeHeaderHeight;
		_passcode->moveToLeft((width() - w) / 2, top);
		top += _passcode->height() + st::passcodeSubmitSkip;
		_submit->resizeToWidth(w);
		_submit->moveToLeft((width() - w) / 2, top);
		top += _submit->height() + style::ConvertScale(12);
		if (_hello) {
			_hello->resizeToWidth(w);
			_hello->moveToLeft((width() - w) / 2, top);
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = closeRect().contains(e->pos());
		if (_closeOver != over) {
			_closeOver = over;
			setCursor(over ? style::cur_pointer : style::cur_default);
			update(closeRect());
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (closeRect().contains(e->pos())) {
			hide();
		}
	}

	void keyPressEvent(QKeyEvent *e) override {
		if (e->key() == Qt::Key_Escape) {
			hide();
		} else {
			RpWidget::keyPressEvent(e);
		}
	}

private:
	[[nodiscard]] QRect closeRect() const {
		const auto size = style::ConvertScale(32);
		return QRect(
			width() - size - style::ConvertScale(8),
			style::ConvertScale(8),
			size,
			size);
	}

	void submit() {
		const auto done = crl::guard(this, [=](bool correct) {
			setDeriving(false);
			if (correct) {
				hide();
				// The island opens the chat when the lock is gone.
				Core::App().unlockPasscode();
			} else {
				_error = tr::lng_passcode_wrong(tr::now);
				_passcode->selectAll();
				_passcode->showError();
				update();
			}
		});
		switch (Window::TryPasscode(_passcode->text(), done)) {
		case Window::PasscodeAttempt::Empty:
			_passcode->showError();
			return;
		case Window::PasscodeAttempt::Flood:
			_error = tr::lng_flood_error(tr::now);
			_passcode->showError();
			update();
			return;
		case Window::PasscodeAttempt::Busy:
			return;
		case Window::PasscodeAttempt::Started:
			setDeriving(true);
			return;
		}
	}

	void setDeriving(bool deriving) {
		_passcode->setDisabled(deriving);
		_submit->setDisabled(deriving);
		if (!deriving) {
			_passcode->setFocusFast();
		}
	}

	void suggestHello() {
		const auto weak = base::make_weak(this);
		base::SuggestSystemUnlock(
			this,
			tr::lng_passcode_winhello_unlock(tr::now),
			[weak](base::SystemUnlockResult result) {
				crl::on_main([=] {
					const auto strong = weak.get();
					if (!strong) {
						return;
					} else if (result == base::SystemUnlockResult::Success) {
						strong->hide();
						Core::App().unlockPasscode();
					} else if (result == base::SystemUnlockResult::FloodError) {
						strong->_error = tr::lng_flood_error(tr::now);
						strong->update();
					}
				});
			});
	}

	object_ptr<Ui::PasswordInput> _passcode = { nullptr };
	object_ptr<Ui::RoundButton> _submit = { nullptr };
	object_ptr<Ui::RoundButton> _hello = { nullptr };
	QString _error;
	bool _helloSuggested = false;
	bool _closeOver = false;

};

class IslandQuickReply final : public Ui::RpWidget {
public:
	IslandQuickReply(
		not_null<History*> history,
		Fn<void()> openFull,
		Fn<void()> closed)
	: RpWidget(nullptr)
	, _history(history)
	, _openFull(std::move(openFull))
	, _closed(std::move(closed))
	, _field(
		this,
		st::defaultInputField,
		Ui::InputField::Mode::MultiLine,
		rpl::single(Window::Tr(u"Ответить…"_q)))
	, _send(this, rpl::single(Window::Tr(u"Отправить"_q)), st::defaultActiveButton)
	, _open(this, Window::Tr(u"Открыть чат"_q))
	, _close(this, st::boxTitleClose) {
		setWindowFlags(Qt::Tool
			| Qt::FramelessWindowHint
			| Qt::WindowStaysOnTopHint
			| Qt::NoDropShadowWindowHint);
		setAttribute(Qt::WA_TranslucentBackground);
		setAttribute(Qt::WA_DeleteOnClose, false);

		_field->setMaxHeight(Px(100));
		_field->heightValue() | rpl::on_next([=] {
			relayout();
		}, lifetime());
		_field->submits() | rpl::on_next([=] {
			send();
		}, lifetime());
		_send->setClickedCallback([=] { send(); });
		_open->setClickedCallback([=] {
			const auto open = _openFull;
			closeLater();
			if (open) {
				open();
			}
		});
		_close->setClickedCallback([=] { closeLater(); });
		resize(Px(340), Px(120));
		relayout();
	}

	// Comes out of the island as a part of it, at the same place for all
	// the chats.
	void showAt(QRect anchor, Island::Edge edge, not_null<QWidget*> island) {
		_anchor = anchor;
		_edge = edge;
		const auto shift = Px(22);
		_slideFrom = (edge == Island::Edge::Top)
			? QPoint(0, -shift)
			: (edge == Island::Edge::Bottom)
			? QPoint(0, shift)
			: (edge == Island::Edge::Left)
			? QPoint(-shift, 0)
			: QPoint(shift, 0);
		_slide.start(
			[=] { applySlide(); },
			0.,
			1.,
			crl::time(180),
			anim::easeOutCubic);
		place();
		show();
		raise();
		activateWindow();
		_field->setFocusFast();
		island->raise();
	}

	[[nodiscard]] not_null<History*> history() const {
		return _history;
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = Px(14);
		const auto inner = rect().marginsRemoved(margins());
		p.setPen(Qt::NoPen);
		for (auto i = 1; i <= 6; ++i) {
			p.setBrush(QColor(0, 0, 0, 10));
			p.drawRoundedRect(
				QRectF(inner).adjusted(-i, -i + 3, i, i + 3),
				radius + i,
				radius + i);
		}
		p.setBrush(st::windowBg);
		p.setPen(QPen(st::windowBgOver, Px(1)));
		p.drawRoundedRect(QRectF(inner), radius, radius);

		const auto size = Px(30);
		_history->peer->paintUserpic(
			p,
			_view,
			inner.x() + Px(14),
			inner.y() + Px(12),
			size);
		p.setPen(st::windowBoldFg);
		p.setFont(st::semiboldFont);
		const auto left = inner.x() + Px(14) + size + Px(10);
		const auto right = _open->x() - Px(8);
		p.drawText(
			QRect(left, inner.y() + Px(12), right - left, size),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::semiboldFont->elided(_history->peer->name(), right - left));
	}

	bool eventHook(QEvent *e) override {
		if (e->type() == QEvent::WindowDeactivate) {
			// Not right away: a click on the island that took the focus
			// would be lost otherwise.
			crl::on_main(this, [=] {
				if (!isActiveWindow()) {
					closeLater();
				}
			});
		}
		return RpWidget::eventHook(e);
	}

	void keyPressEvent(QKeyEvent *e) override {
		if (e->key() == Qt::Key_Escape) {
			closeLater();
		} else {
			RpWidget::keyPressEvent(e);
		}
	}

private:
	[[nodiscard]] QMargins margins() const {
		return { Px(10), Px(8), Px(10), Px(14) };
	}

	void relayout() {
		const auto m = margins();
		const auto width = Px(340);
		const auto inner = width - m.left() - m.right();
		const auto header = Px(12) + Px(30) + Px(8);
		_close->moveToRight(m.right() + Px(4), m.top() + Px(6), width);
		_open->moveToRight(
			m.right() + Px(4) + _close->width() + Px(4),
			m.top() + Px(12) + (Px(30) - _open->height()) / 2,
			width);
		const auto fieldWidth = inner - Px(14) * 2 - _send->width() - Px(8);
		_field->resizeToWidth(fieldWidth);
		_field->moveToLeft(m.left() + Px(14), m.top() + header, width);
		_send->moveToRight(
			m.right() + Px(14),
			m.top() + header + std::max(0, _field->height() - _send->height()),
			width);
		const auto height = m.top()
			+ header
			+ std::max(_field->height(), _send->height())
			+ Px(14)
			+ m.bottom();
		resize(width, height);
		if (isVisible()) {
			place();
		}
		update();
	}

	void place() {
		const auto center = _anchor.center();
		const auto screen = QGuiApplication::screenAt(center);
		const auto area = screen
			? screen->availableGeometry()
			: QGuiApplication::primaryScreen()->availableGeometry();
		// Right next to the island: the margins are the transparent shadow.
		const auto gap = Px(4);
		const auto m = margins();
		auto left = 0;
		auto top = 0;
		switch (_edge) {
		case Island::Edge::Bottom:
			left = center.x() - width() / 2;
			top = _anchor.top() - height() - gap + m.bottom();
			break;
		case Island::Edge::Left:
			left = _anchor.right() + gap - m.left();
			top = center.y() - height() / 2;
			break;
		case Island::Edge::Right:
			left = _anchor.left() - width() - gap + m.right();
			top = center.y() - height() / 2;
			break;
		case Island::Edge::Top:
			left = center.x() - width() / 2;
			top = _anchor.bottom() + gap - m.top();
			break;
		}
		const auto pad = Px(8);
		left = std::clamp(
			left,
			area.left() + pad,
			std::max(area.left() + pad, area.right() - width() - pad));
		top = std::clamp(
			top,
			area.top() + pad,
			std::max(area.top() + pad, area.bottom() - height() - pad));
		_target = QPoint(left, top);
		applySlide();
	}

	void applySlide() {
		const auto progress = _slide.value(1.);
		move(_target + QPoint(
			int(base::SafeRound(_slideFrom.x() * (1. - progress))),
			int(base::SafeRound(_slideFrom.y() * (1. - progress)))));
		setWindowOpacity(progress);
	}

	void send() {
		auto text = _field->getTextWithAppliedMarkdown();
		if (text.text.trimmed().isEmpty()) {
			return;
		}
		auto message = Api::MessageToSend(Api::SendAction(_history));
		message.textWithTags = std::move(text);
		_history->session().api().sendMessage(std::move(message));
		_field->clear();
		_field->setFocusFast();
	}

	void closeLater() {
		if (_closing) {
			return;
		}
		_closing = true;
		hide();
		const auto closed = _closed;
		crl::on_main([=] {
			if (closed) {
				closed();
			}
		});
	}

	const not_null<History*> _history;
	const Fn<void()> _openFull;
	const Fn<void()> _closed;
	object_ptr<Ui::InputField> _field;
	object_ptr<Ui::RoundButton> _send;
	object_ptr<Ui::LinkButton> _open;
	object_ptr<Ui::IconButton> _close;
	Ui::PeerUserpicView _view;
	QRect _anchor;
	Island::Edge _edge = Island::Edge::Top;
	bool _closing = false;
	QPoint _target;
	QPoint _slideFrom;
	Ui::Animations::Simple _slide;

};

Island::Island(not_null<SessionController*> controller)
: RpWidget(nullptr)
, _controller(controller)
, _pressTimer([=] {
	if (!(QGuiApplication::mouseButtons() & Qt::LeftButton)) {
		return;
	}
	_dragging = true;
	_dragged = true;
	if (_quick) {
		_quick = nullptr;
	}
	_grab = QCursor::pos() - pos();
	grabMouse();
	_liftAnimation.start([=] { update(); }, 0., 1., crl::time(120));
})
, _clickTimer([=] {
	const auto index = std::exchange(_pendingChat, -1);
	if (!_toggleOff && index >= 0 && index < int(_chats.size())) {
		openQuickReply(_chats[index]->history, _pendingAnchor);
	}
}) {
	setWindowFlags(Qt::Tool
		| Qt::FramelessWindowHint
		| Qt::WindowStaysOnTopHint
		| Qt::NoDropShadowWindowHint
		| Qt::WindowDoesNotAcceptFocus);
	setAttribute(Qt::WA_TranslucentBackground);
	setAttribute(Qt::WA_ShowWithoutActivating);
	setMouseTracking(true);
	setWindowTitle(u"TGMusic"_q);

	loadPlace();
	setupMusic();
	setupMainWindowTracking();
	_minimal = !ReadFlag(u"normal_size"_q);
	IslandSettingsChanges() | rpl::on_next([=] {
		_minimal = !ReadFlag(u"normal_size"_q);
		if (_musicOpen && !IslandMusicEnabled()) {
			_musicOpen = false;
			_musicOpenAnimation.stop();
		}
		updateGeometryForContent();
		updateVisibility();
	}, lifetime());

	const auto session = &_controller->session();
	session->changes().historyUpdates(
		Data::HistoryUpdate::Flag::UnreadView
			| Data::HistoryUpdate::Flag::MessageSent
	) | rpl::on_next([=](const Data::HistoryUpdate &update) {
		// You wrote here just now: the chat goes first in the island.
		if (update.flags & Data::HistoryUpdate::Flag::MessageSent) {
			RememberSent(update.history->peer->id, base::unixtime::now());
		}
		scheduleRefresh();
	}, lifetime());
	// You write and talk all the time: the list is checked again
	// regularly too, not only on the events.
	_refreshTimer.setCallback([=] { refreshChats(); });
	_refreshTimer.callEach(30 * crl::time(1000));
	// Where you wrote before this start: your last message in the recent
	// chats, asked once from Telegram (the loaded history alone often has
	// none of it).
	base::call_delayed(5000, this, [=] { askSentDates(); });
	session->data().newItemAdded(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		if (item->out() && !item->isService()) {
			RememberSent(item->history()->peer->id, item->date());
		}
		scheduleRefresh();
	}, lifetime());
	session->data().chatsListChanges(
	) | rpl::on_next([=] {
		scheduleRefresh();
	}, lifetime());
	session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		if (isVisible()) {
			update();
		}
	}, lifetime());

	refreshChats();
	crl::on_main(this, [=] { updateVisibility(); });
}

Island::~Island() {
	_quick = nullptr;
}

void Island::setupMainWindowTracking() {
	const auto window = _controller->widget();
	// Another app became active (or ours again).
	QObject::connect(
		qApp,
		&QGuiApplication::applicationStateChanged,
		this,
		[=] { crl::on_main(this, [=] { updateVisibility(); }); });
	base::install_event_filter(this, window, [=](not_null<QEvent*> e) {
		switch (e->type()) {
		case QEvent::WindowStateChange:
		case QEvent::Show:
		case QEvent::Hide:
		case QEvent::ActivationChange:
			crl::on_main(this, [=] { updateVisibility(); });
			break;
		default:
			break;
		}
		return base::EventFilterResult::Continue;
	});
}

void Island::updateVisibility() {
	// As in the TG Check app: the island shows while the main window is
	// minimized, in tray or when another app is active; it hides when the
	// main window is active again. Our own windows (quick reply, the small
	// chat) leave it as it is.
	const auto window = _controller->widget();
	if (!IslandEnabled()) {
		hideIsland();
	} else if (window->isHidden() || window->isMinimized()) {
		showIsland();
	} else if (window->isActiveWindow()) {
		hideIsland();
	} else if (!QApplication::activeWindow()) {
		// v2.0: no window active for a moment (a page opens, a menu or a
		// box takes the focus and gives it back): the island shows only if
		// it stays so, not for a frame (shown and hidden at once, the
		// transparent window flashed as a black square).
		if (_shown && !_hiding) {
			return;
		}
		const auto generation = ++_visibilityCheck;
		base::call_delayed(400, this, [=] {
			if (generation != _visibilityCheck) {
				return;
			}
			const auto window = _controller->widget();
			if (IslandEnabled()
				&& !window->isActiveWindow()
				&& !QApplication::activeWindow()) {
				showIsland();
			}
		});
		return;
	}
	++_visibilityCheck;
}

void Island::showIsland() {
	if (_shown && !_hiding) {
		return;
	}
	const auto reversing = _shown && _hiding;
	_hiding = false;
	_shown = true;
	refreshChats();
	updateGeometryForContent();
	if (reversing) {
		_shownAnimation.start(
			[=] { update(); },
			_shownAnimation.value(1.),
			1.,
			kHideDuration);
		return;
	}
	show();
	raise();
	_shownAnimation.start(
		[=] { update(); },
		0.,
		1.,
		kShowDuration,
		anim::easeOutCirc);
}

void Island::hideIsland() {
	_quick = nullptr;
	if (!_shown || _hiding) {
		return;
	}
	_hiding = true;
	_shownAnimation.start([=] {
		update();
		if (_hiding && !_shownAnimation.animating()) {
			_hiding = false;
			_shown = false;
			hide();
		}
	}, 1., 0., kHideDuration);
}

void Island::scheduleRefresh() {
	if (_refreshScheduled) {
		return;
	}
	_refreshScheduled = true;
	crl::on_main(this, [=] {
		_refreshScheduled = false;
		refreshChats();
	});
}

std::vector<not_null<History*>> Island::collectChats() const {
	// As RecentOutgoing of the TG Check app: the chats you wrote to last,
	// wherever they are (the archive too), people and groups only.
	const auto session = &_controller->session();
	auto dates = base::flat_map<not_null<History*>, TimeId>();
	const auto remember = [&](not_null<History*> history, TimeId date) {
		if (!date || !IslandPeer(history->peer)) {
			return;
		}
		auto &known = dates[history];
		known = std::max(known, date);
	};
	for (const auto &[peer, date] : SentDates()) {
		if (const auto history = session->data().historyLoaded(PeerId(PeerIdHelper(peer)))) {
			remember(history, date);
		}
	}
	const auto scan = [&](not_null<Dialogs::IndexedList*> list) {
		auto scanned = 0;
		for (const auto &row : *list) {
			if (++scanned > 400) {
				break;
			}
			if (const auto history = row->history()) {
				remember(history, LastOutgoing(history));
			}
		}
	};
	scan(session->data().chatsList()->indexed());
	if (const auto folder = session->data().folderLoaded(Data::Folder::kId)) {
		scan(folder->chatsList()->indexed());
	}
	auto sorted = std::vector<std::pair<TimeId, not_null<History*>>>();
	for (const auto &[history, date] : dates) {
		sorted.emplace_back(date, history);
	}
	ranges::stable_sort(sorted, std::greater<>(), &std::pair<TimeId, not_null<History*>>::first);
	auto result = std::vector<not_null<History*>>();
	for (const auto &[date, history] : sorted) {
		if (result.size() == kMaxChats) {
			break;
		}
		result.push_back(history);
	}
	if (result.empty()) {
		// Nothing known yet: the top of the list meanwhile.
		for (const auto &row : *session->data().chatsList()->indexed()) {
			if (result.size() == kMaxChats) {
				break;
			}
			if (const auto history = row->history()) {
				if (IslandPeer(history->peer)) {
					result.push_back(history);
				}
			}
		}
	}
	return result;
}

void Island::askSentDates() {
	const auto session = &_controller->session();
	auto peers = std::vector<not_null<PeerData*>>();
	const auto collect = [&](not_null<Dialogs::IndexedList*> list, int limit) {
		auto added = 0;
		for (const auto &row : *list) {
			if (added >= limit) {
				break;
			}
			if (const auto history = row->history()) {
				if (IslandPeer(history->peer)
					&& !ranges::contains(peers, history->peer)) {
					peers.push_back(history->peer);
					++added;
				}
			}
		}
	};
	collect(session->data().chatsList()->indexed(), 60);
	if (const auto folder = session->data().folderLoaded(Data::Folder::kId)) {
		collect(folder->chatsList()->indexed(), 20);
	}
	// The chats list is not loaded yet right after the start: ask when it is.
	static auto tries = 0;
	if (peers.size() < 4 && ++tries < 40) {
		base::call_delayed(3000, this, [=] { askSentDates(); });
		return;
	}
	const auto queue = std::make_shared<std::vector<not_null<PeerData*>>>(std::move(peers));
	const auto next = std::make_shared<Fn<void()>>();
	const auto weak = QPointer<QWidget>(this);
	*next = [=] {
		if (!weak || queue->empty()) {
			*next = nullptr;
			if (weak) {
				refreshChats();
			}
			return;
		}
		const auto peer = queue->front();
		queue->erase(begin(*queue));
		using Flag = MTPmessages_Search::Flag;
		session->api().request(MTPmessages_Search(
			MTP_flags(Flag::f_from_id),
			peer->input(),
			MTP_string(QString()),
			MTP_inputPeerSelf(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0),
			MTP_inputMessagesFilterEmpty(),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(0),
			MTP_int(1),
			MTP_int(0),
			MTP_int(0),
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &result) {
			result.match([&](const MTPDmessages_messagesNotModified &) {
			}, [&](const auto &data) {
				for (const auto &message : data.vmessages().v) {
					message.match([&](const MTPDmessage &data) {
						RememberSent(peer->id, data.vdate().v);
					}, [](const auto &) {});
				}
			});
			if (weak) {
				base::call_delayed(250, weak.data(), [=] {
					if (const auto go = *next) {
						go();
					}
				});
			}
		}).fail([=] {
			if (weak) {
				base::call_delayed(250, weak.data(), [=] {
					if (const auto go = *next) {
						go();
					}
				});
			}
		}).send();
	};
	(*next)();
}

void Island::refreshChats() {
	const auto list = collectChats();
	const auto same = (list.size() == _chats.size())
		&& ranges::equal(list, _chats, std::equal_to<>(), [](auto h) {
			return h.get();
		}, [](const std::unique_ptr<Chat> &chat) {
			return chat->history.get();
		});
	if (same) {
		update();
		return;
	}
	auto now = std::vector<std::unique_ptr<Chat>>();
	now.reserve(list.size());
	for (const auto history : list) {
		const auto i = ranges::find_if(_chats, [&](const auto &chat) {
			return chat && (chat->history == history);
		});
		if (i != end(_chats)) {
			now.push_back(std::move(*i));
		} else {
			now.push_back(std::make_unique<Chat>(Chat{ .history = history }));
		}
	}
	_chats = std::move(now);
	updateGeometryForContent();
}

void Island::setupMusic() {
	const auto player = Media::Player::instance();
	SystemMusic::Start();
	// The player sends the position many times a second: the whole island
	// (the shadow, the chats) was repainted each time and the frames of the
	// waves came late. Only a real change repaints it all; the moving
	// position is drawn by the running waves anyway.
	const auto shownKey = std::make_shared<QString>();
	const auto updateWaves = [=] {
		if (_musicPlaying && isVisible()) {
			if (!_wavesAnimation.animating()) {
				_wavesAnimation.start();
			}
		} else {
			_wavesAnimation.stop();
		}
		const auto key = _musicTitle
			+ QChar(' ') + _musicPerformer
			+ (_musicPlaying ? u"p"_q : QString())
			+ (_musicActive ? u"a"_q : QString())
			+ (_external ? u"e"_q : QString())
			+ (_musicOpen ? u"o"_q : QString());
		if (key == *shownKey && _wavesAnimation.animating()) {
			return;
		}
		*shownKey = key;
		update();
	};
	const auto refresh = [=] {
		// The remote of another device: what plays there, running on.
		const auto session = &_controller->session();
		_musicRemote = false;
		_remoteLocked = false;
		if (Cast::CurrentMode(session) == Cast::Mode::Remote) {
			const auto remote = Cast::Remote(session);
			if (_musicLoading && !remote.starting) {
				_musicLoading = false;
				_pendingCover = QImage();
				_loadingAnimation.stop();
			} else if (remote.starting) {
				// v2.0: chosen here, starting on the host: the turning arc.
				_musicLoading = true;
				_pendingCover = QImage();
				if (!_loadingAnimation.animating()) {
					_loadingAnimation.start();
				}
			}
			if (!remote.valid()) {
				_castTimer.cancel();
				if (_musicActive) {
					_musicActive = false;
					if (_musicOpen) {
						_musicOpen = false;
						_musicOpenAnimation.stop();
					}
					updateGeometryForContent();
				}
				updateWaves();
				return;
			}
			const auto &song = remote.queue[remote.index];
			const auto item = song.id
				? session->data().message(song.id)
				: nullptr;
			const auto media = item ? item->media() : nullptr;
			const auto document = media ? media->document() : nullptr;
			if (song.title != _musicTitle
				|| song.performer != _musicPerformer
				|| document != _musicDocument) {
				_coverCache = QImage();
				_coverMissAt = 0;
				_coverFor = nullptr;
			}
			_musicRemote = true;
			_remoteLocked = remote.locked;
			_external = false;
			_musicDocument = document;
			_musicContext = document ? song.id : FullMsgId();
			_musicTitle = song.title;
			_musicPerformer = song.performer;
			_musicPlaying = remote.playing;
			_musicProgress = (remote.duration > 0)
				? std::clamp(remote.position / double(remote.duration), 0., 1.)
				: 0.;
			if (!remote.playing) {
				_castTimer.cancel();
			} else if (!_castTimer.isActive()) {
				_castTimer.callEach(500);
			}
			if (!_musicActive) {
				_musicActive = true;
				updateGeometryForContent();
			}
			updateWaves();
			update();
			return;
		}
		_castTimer.cancel();
		// A song chosen on the music page: shown at once, loading, until
		// it really plays.
		if (const auto pending = MusicPending()) {
			_musicLoading = true;
			_musicTitle = pending->title;
			_musicPerformer = pending->performer;
			_pendingCover = pending->cover;
			_musicDocument = nullptr; // Read again once it plays.
			_coverCache = QImage();
			_musicPlaying = false;
			_musicProgress = 0.;
			_external = false;
			if (!_loadingAnimation.animating()) {
				_loadingAnimation.start();
			}
			if (!_musicActive) {
				_musicActive = true;
				updateGeometryForContent();
			}
			updateWaves();
			return;
		} else if (_musicLoading) {
			_musicLoading = false;
			_pendingCover = QImage();
			_loadingAnimation.stop();
		}
		const auto state = player->getState(Type::Song);
		const auto active = state.id
			&& !Media::Player::IsStoppedOrStopping(state.state);
		// Telegram plays nothing: the music of the computer, the same way.
		const auto &outside = SystemMusic::Current();
		_external = !active && outside.valid();
		if (_external) {
			_musicDocument = nullptr;
			_musicContext = FullMsgId();
			_musicTitle = outside.title;
			_musicPerformer = outside.performer.isEmpty()
				? outside.source
				: outside.performer;
			_musicPlaying = outside.playing;
			_musicProgress = (outside.duration > 0)
				? std::clamp(outside.position / double(outside.duration), 0., 1.)
				: 0.;
			if (!_musicActive) {
				_musicActive = true;
				updateGeometryForContent();
			}
			updateWaves();
			return;
		}
		const auto document = active ? state.id.audio() : nullptr;
		_musicPlaying = active
			&& Media::Player::ShowPauseIcon(state.state);
		_musicProgress = (active && state.length > 0)
			? std::clamp(state.position / double(state.length), 0., 1.)
			: 0.;
		if (document != _musicDocument) {
			_musicDocument = document;
			_musicContext = active ? state.id.contextId() : FullMsgId();
			_coverCache = QImage();
			_coverMissAt = 0;
			_coverFor = nullptr;
			const auto song = document ? document->song() : nullptr;
			_musicTitle = (song && !song->title.isEmpty())
				? song->title
				: document
				? document->filename()
				: QString();
			_musicPerformer = song ? song->performer : QString();
		}
		if (_musicActive != active) {
			if (!active) {
				// Between two songs the player stops for a moment: the
				// open player stays unless the music is really over.
				base::call_delayed(1500, this, [=] {
					const auto now = Media::Player::instance()->getState(
						AudioMsgId::Type::Song);
					const auto still = SystemMusic::Current().valid()
						|| (now.id
							&& !Media::Player::IsStoppedOrStopping(now.state));
					if (!still && _musicActive) {
						_musicActive = false;
						if (_musicOpen) {
							_musicOpen = false;
							_musicOpenAnimation.stop();
						}
						updateGeometryForContent();
					}
				});
			} else {
				_musicActive = true;
				updateGeometryForContent();
			}
		}
		updateWaves();
	};
	// Only the song part is repainted on each frame of the waves: the whole
	// island (the shadow, the chats) 60 times a second made frames late.
	// Every frame: a 40 fps cut on a 60 Hz screen made the steps between
	// frames uneven, the waves stuttered.
	_wavesAnimation.init([=] {
		const auto still = !_shownAnimation.animating()
			&& !_liftAnimation.animating()
			&& !_dragging
			&& !_musicOpen
			&& !_musicOpenAnimation.animating()
			&& !_musicRect.isEmpty();
		if (still) {
			const auto m = Px(4);
			update(_musicRect.marginsAdded(QMargins(m, m, m, m)));
		} else {
			update();
		}
	});
	SystemMusic::Changes() | rpl::on_next(refresh, lifetime());
	MusicPendingChanges() | rpl::on_next(refresh, lifetime());
	Cast::Changes() | rpl::on_next(refresh, lifetime());
	_castTimer.setCallback(refresh);
	_loadingAnimation.init([=] {
		const auto m = Px(4);
		update(_musicRect.marginsAdded(QMargins(m, m, m, m)));
	});
	MusicCovers::Updates() | rpl::on_next([=] {
		_coverCache = QImage();
		_coverMissAt = 0;
		update();
	}, lifetime());
	_controller->session().data().savedMusic().changed(
	) | rpl::on_next([=] {
		update();
	}, lifetime());
	player->updatedNotifier(
	) | rpl::filter([](const Media::Player::TrackState &state) {
		return (state.id.type() == Type::Song);
	}) | rpl::on_next([=] {
		refresh();
	}, lifetime());
	player->trackChanged(
	) | rpl::filter(rpl::mappers::_1 == Type::Song) | rpl::on_next([=] {
		refresh();
	}, lifetime());
	player->stops(Type::Song) | rpl::on_next([=] {
		refresh();
	}, lifetime());
	refresh();
}

// The small look: the open player is small too.
int Island::scaled(int value) const {
	return _minimal
		? int(base::SafeRound(value * kMinimalScale))
		: value;
}

int Island::playerAlong() const {
	return vertical()
		? (_minimal ? 160 : kPlayerAlongVertical)
		: (_minimal ? 270 : kPlayerAlong);
}

bool Island::vertical() const {
	return (_edge == Edge::Left) || (_edge == Edge::Right);
}

bool Island::musicShown() const {
	return _musicActive && IslandMusicEnabled();
}

QSize Island::pillSize() const {
	auto along = scaled(kPadAlong) * 2 + scaled(kApp) + scaled(10 + 1 + 6)
		+ int(_chats.size()) * (scaled(kChat) + 2 * scaled(kChatMargin));
	if (musicShown()) {
		along += scaled(6 + 1 + 4) + scaled(kMusic);
		const auto open = _musicOpenAnimation.value(_musicOpen ? 1. : 0.);
		along += int(base::SafeRound(open * playerAlong()));
	}
	const auto across = scaled(kPadAcross) * 2 + scaled(kChat) + 2 * scaled(kChatMargin);
	return vertical()
		? QSize(Px(across), Px(along))
		: QSize(Px(along), Px(across));
}

QRect Island::pillRect() const {
	return QRect(QPoint(Px(kShadowLeft), Px(kShadowTop)), pillSize());
}

void Island::updateGeometryForContent() {
	const auto pill = pillSize();
	resize(
		pill.width() + Px(kShadowLeft) + Px(kShadowRight),
		pill.height() + Px(kShadowTop) + Px(kShadowBottom));
	layoutParts();
	if (!_dragging) {
		placeAtEdge();
	}
	update();
}

void Island::layoutParts() {
	const auto pill = pillRect();
	const auto isVertical = vertical();
	const auto crossSize = Px(scaled(kChat) + 2 * scaled(kChatMargin));
	auto along = Px(scaled(kPadAlong));
	const auto rectAt = [&](int length, int thickness) {
		const auto crossStart = Px(scaled(kPadAcross)) + (crossSize - thickness) / 2;
		return isVertical
			? QRect(
				pill.x() + crossStart,
				pill.y() + along,
				thickness,
				length)
			: QRect(
				pill.x() + along,
				pill.y() + crossStart,
				length,
				thickness);
	};
	_appRect = rectAt(Px(scaled(kApp)), Px(scaled(kApp)));
	along += Px(scaled(kApp)) + Px(scaled(10 + 1 + 6));
	_chatRects.clear();
	for (auto i = 0; i != int(_chats.size()); ++i) {
		along += Px(scaled(kChatMargin));
		_chatRects.push_back(rectAt(Px(scaled(kChat)), Px(scaled(kChat))));
		along += Px(scaled(kChat)) + Px(scaled(kChatMargin));
	}
	if (musicShown()) {
		along += Px(scaled(6 + 1 + 4));
		_musicRect = rectAt(Px(scaled(kMusic)), Px(scaled(kMusic)));
		along += Px(scaled(kMusic));
		const auto full = Px(playerAlong());
		_playerRect = rectAt(full, Px(scaled(kMusic)));
		const auto r = _playerRect;
		if (isVertical) {
			const auto x = r.x();
			const auto w = r.width();
			const auto at = [&](int &y, int size, int gap) {
				const auto result = QRect(x + (w - Px(scaled(size))) / 2, y, Px(scaled(size)), Px(scaled(size)));
				y += Px(scaled(size)) + Px(scaled(gap));
				return result;
			};
			auto y = r.y() + Px(scaled(8));
			_likeRect = at(y, 30, 6);
			_playRect = at(y, 38, 6);
			_prevRect = at(y, 32, 4);
			_nextRect = at(y, 32, 4);
			_loopRect = at(y, 30, 4);
			_closeRect = at(y, 28, 0);
			_seekRect = QRect();
			_titleRect = QRect();
		} else {
			auto x = r.x() + Px(scaled(8));
			const auto y = r.y();
			const auto h = r.height();
			const auto at = [&](int size, int gap) {
				const auto result = QRect(x, y + (h - Px(scaled(size))) / 2, Px(scaled(size)), Px(scaled(size)));
				x += Px(scaled(size)) + Px(scaled(gap));
				return result;
			};
			_likeRect = at(30, 6);
			// The small look: one line of the name over the bar.
			_titleRect = _minimal
				? QRect(x, y + Px(3), Px(118), h - Px(14))
				: QRect(x, y + Px(6), Px(118), Px(30));
			_seekRect = _minimal
				? QRect(x, y + h - Px(10), Px(118), Px(6))
				: QRect(x, y + h - Px(14), Px(118), Px(8));
			x += Px(118) + Px(6);
			_prevRect = at(30, 2);
			_playRect = at(38, 2);
			_nextRect = at(30, 2);
			_loopRect = at(30, 2);
			_closeRect = at(26, 0);
		}
	} else {
		_musicRect = _playerRect = QRect();
		_prevRect = _playRect = _nextRect = QRect();
		_closeRect = _seekRect = _titleRect = QRect();
		_likeRect = _loopRect = QRect();
	}
}

QScreen *Island::placeScreen() const {
	if (!_screenName.isEmpty()) {
		for (const auto screen : QGuiApplication::screens()) {
			if (screen->name() == _screenName) {
				return screen;
			}
		}
	}
	return QGuiApplication::primaryScreen();
}

void Island::placeAtEdge() {
	const auto screen = placeScreen();
	if (!screen) {
		return;
	}
	const auto a = screen->availableGeometry();
	const auto w = width();
	const auto h = height();
	const auto gap = Px(kGap);
	auto x = 0;
	auto y = 0;
	switch (_edge) {
	case Edge::Left:
		x = a.left() + gap - Px(kShadowLeft);
		y = a.top() + int((a.height() - h) * _along);
		break;
	case Edge::Right:
		x = a.left() + a.width() - w + Px(kShadowRight) - gap;
		y = a.top() + int((a.height() - h) * _along);
		break;
	case Edge::Bottom:
		x = a.left() + int((a.width() - w) * _along);
		y = a.top() + a.height() - h + Px(kShadowBottom) - gap;
		break;
	case Edge::Top:
		x = a.left() + int((a.width() - w) * _along);
		y = a.top() + gap - Px(kShadowTop);
		break;
	}
	move(x, y);
}

void Island::snapToNearestEdge() {
	const auto center = geometry().center();
	const auto screen = QGuiApplication::screenAt(center)
		? QGuiApplication::screenAt(center)
		: QGuiApplication::primaryScreen();
	_screenName = screen->name();
	const auto a = screen->availableGeometry();
	const auto distances = std::array<std::pair<int, Edge>, 4>{ {
		{ center.y() - a.top(), Edge::Top },
		{ a.bottom() - center.y(), Edge::Bottom },
		{ center.x() - a.left(), Edge::Left },
		{ a.right() - center.x(), Edge::Right },
	} };
	_edge = ranges::min_element(distances, std::less<>(), [](const auto &d) {
		return d.first;
	})->second;
	updateGeometryForContent();
	const auto w = width();
	const auto h = height();
	_along = vertical()
		? std::clamp(
			(center.y() - h / 2. - a.top()) / std::max(1, a.height() - h),
			0.,
			1.)
		: std::clamp(
			(center.x() - w / 2. - a.left()) / std::max(1, a.width() - w),
			0.,
			1.);
	placeAtEdge();
	savePlace();
}

void Island::loadPlace() {
	auto settings = QSettings(PlaceFile(), QSettings::IniFormat);
	const auto edge = settings.value(u"edge"_q, 0).toInt();
	_edge = (edge >= 0 && edge <= 3) ? Edge(edge) : Edge::Top;
	_along = std::clamp(settings.value(u"along"_q, 0.5).toDouble(), 0., 1.);
	_screenName = settings.value(u"screen"_q).toString();
}

void Island::savePlace() const {
	auto settings = QSettings(PlaceFile(), QSettings::IniFormat);
	settings.setValue(u"edge"_q, int(_edge));
	settings.setValue(u"along"_q, _along);
	settings.setValue(u"screen"_q, _screenName);
}

Island::Hit Island::hitTest(QPoint point) const {
	if (_appRect.contains(point)) {
		return { Part::App };
	}
	for (auto i = 0; i != int(_chatRects.size()); ++i) {
		if (_chatRects[i].contains(point)) {
			return { Part::Chat, i };
		}
	}
	if (musicShown()) {
		if (_musicRect.contains(point)) {
			return { Part::Music };
		}
		if (_musicOpen && pillRect().contains(point)) {
			if (_likeRect.contains(point)) {
				return { Part::Like };
			} else if (_loopRect.contains(point)) {
				return { Part::Loop };
			} else if (_playRect.contains(point)) {
				return { Part::PlayPause };
			} else if (_prevRect.contains(point)) {
				return { Part::Prev };
			} else if (_nextRect.contains(point)) {
				return { Part::Next };
			} else if (_closeRect.contains(point)) {
				return { Part::Close };
			} else if (!_seekRect.isEmpty()
				&& _seekRect.marginsAdded({ Px(4), Px(10), Px(4), Px(10) }).contains(point)) {
				return { Part::Seek };
			}
		}
	}
	return {};
}

void Island::setOver(Hit hit) {
	if (_over.part == hit.part && _over.index == hit.index) {
		return;
	}
	for (auto i = 0; i != int(_chats.size()); ++i) {
		const auto over = (hit.part == Part::Chat && hit.index == i);
		auto &chat = *_chats[i];
		if (chat.over != over) {
			chat.over = over;
			chat.hover.start(
				[=] { update(); },
				over ? 0. : 1.,
				over ? 1. : 0.,
				crl::time(160),
				anim::easeOutCirc);
		}
	}
	_over = hit;
	setCursor((hit.part == Part::None) ? style::cur_default : style::cur_pointer);
	update();
}

void Island::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressed = hitTest(e->pos());
	_dragged = false;
	const auto inPlayer = _musicOpen
		&& (_pressed.part == Part::PlayPause
			|| _pressed.part == Part::Like
			|| _pressed.part == Part::Loop
			|| _pressed.part == Part::Prev
			|| _pressed.part == Part::Next
			|| _pressed.part == Part::Close
			|| _pressed.part == Part::Seek);
	if (_pressed.part == Part::Seek) {
		// Seeking by a drag along the bar, as in the player of Telegram:
		// the song jumps where the mouse is released.
		_seeking = true;
		if (!_external) {
			Media::Player::instance()->startSeeking(Type::Song);
		}
		_seekProgress = seekProgressAt(e->pos());
		update();
	}
	if (!inPlayer) {
		_pressTimer.callOnce(kPressForDrag);
	}
}

void Island::mouseMoveEvent(QMouseEvent *e) {
	if (_seeking) {
		_seekProgress = seekProgressAt(e->pos());
		update();
		return;
	}
	if (_dragging) {
		move(QCursor::pos() - _grab);
		return;
	}
	setOver(hitTest(e->pos()));
}

void Island::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressTimer.cancel();
	if (_seeking) {
		_seeking = false;
		_pressed = Hit();
		_seekProgress = seekProgressAt(e->pos());
		if (_musicRemote) {
			Cast::RemoteSeek(&_controller->session(), _seekProgress);
		} else if (_external) {
			SystemMusic::Seek(_seekProgress);
		} else {
			Media::Player::instance()->finishSeeking(Type::Song, _seekProgress);
		}
		_musicProgress = _seekProgress;
		update();
		return;
	}
	if (_dragging) {
		_dragging = false;
		releaseMouse();
		_liftAnimation.start([=] { update(); }, 1., 0., crl::time(160));
		snapToNearestEdge();
		return;
	}
	if (_dragged) {
		return;
	}
	const auto pressed = std::exchange(_pressed, Hit());
	const auto released = hitTest(e->pos());
	if (pressed.part != released.part || pressed.index != released.index) {
		return;
	}
	switch (released.part) {
	case Part::App: clickApp(); break;
	case Part::Chat: clickChat(released.index); break;
	case Part::Music: toggleMusic(); break;
	case Part::PlayPause:
		if (_musicRemote) {
			Cast::RemoteTogglePlay(&_controller->session());
		} else if (_external) {
			SystemMusic::TogglePlayPause();
		} else {
			Media::Player::instance()->playPause(Type::Song);
		}
		break;
	case Part::Prev:
		if (_musicRemote) {
			Cast::RemotePrevious(&_controller->session());
		} else if (_external) {
			SystemMusic::Previous();
		} else {
			MusicPlayPrevious(_controller);
		}
		break;
	case Part::Next:
		if (_musicRemote) {
			Cast::RemoteNext(&_controller->session());
		} else if (_external) {
			SystemMusic::Next();
		} else {
			MusicPlayNext(_controller);
		}
		break;
	case Part::Close: toggleMusic(); break;
	case Part::Like: {
		// The heart saves the song to the profile music, as in TG Check.
		if (_musicRemote) {
			// The remote: the heart of the song on the host.
			const auto session = &_controller->session();
			Cast::RemoteLike(session, !Cast::Remote(session).liked);
			update();
		} else if (_external) {
			MusicToggleOutsideLike(_controller);
			update();
		} else if (_musicDocument) {
			auto &saved = _controller->session().data().savedMusic();
			if (saved.has(_musicDocument)) {
				saved.remove(_musicDocument);
			} else {
				saved.save(_musicDocument, Data::FileOrigin(_musicContext));
			}
			update();
		}
	} break;
	case Part::Loop: {
		if (_external) {
			break;
		}
		auto &settings = Core::App().settings();
		settings.setPlayerRepeatMode(
			(settings.playerRepeatMode() == Media::RepeatMode::One)
				? Media::RepeatMode::None
				: Media::RepeatMode::One);
		Core::App().saveSettingsDelayed();
		update();
	} break;
	case Part::Seek:
	case Part::None: break;
	}
}

void Island::contextMenuEvent(QContextMenuEvent *e) {
	_pressTimer.cancel();
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::defaultPopupMenu);
	_menu->addAction(
		(_minimal
			? Window::Tr(u"Обычный размер"_q)
			: Window::Tr(u"Сделать минималистичным"_q)),
		[=] { WriteFlag(u"normal_size"_q, _minimal); });
	_menu->addAction(
		Window::Tr(u"Закрыть островок"_q),
		[=] { SetIslandEnabled(false); });
	_menu->popup(e->globalPos());
	e->accept();
}

void Island::leaveEventHook(QEvent *e) {
	if (!_dragging) {
		setOver({});
	}
}

void Island::clickApp() {
	hideIsland();
	const auto window = _controller->widget();
	crl::on_main(window, [=] {
		window->showFromTray();
	});
}

void Island::clickChat(int index) {
	if (index < 0 || index >= int(_chats.size())) {
		return;
	}
	const auto history = _chats[index]->history;
	const auto rect = _chatRects[index];
	const auto anchor = QRect(mapToGlobal(rect.topLeft()), rect.size());
	if (miniVisible()) {
		// The small window is open: a click just switches the chat in it.
		_clickTimer.cancel();
		_pendingChat = -1;
		openSeparate(history);
		return;
	}
	if (_clickTimer.isActive() && _pendingChat == index) {
		// The second click in a row: the chat in a separate window.
		_clickTimer.cancel();
		_pendingChat = -1;
		openSeparate(history);
		return;
	}
	const auto quickOpen = (_quick && _quick->isVisible())
		|| (crl::now() - _quickClosedAt < crl::time(400));
	if (quickOpen && _quickHistory != history.get()) {
		_clickTimer.cancel();
		_pendingChat = -1;
		openQuickReply(history, anchor);
		return;
	}
	// A click on the chat of the open quick reply closes it,
	// but the second click in a row still opens the separate window.
	_toggleOff = quickOpen;
	_quick = nullptr;
	_pendingChat = index;
	_pendingAnchor = anchor;
	_clickTimer.callOnce(QApplication::doubleClickInterval());
}

void Island::openQuickReply(not_null<History*> history, QRect anchor) {
	if (anchor.isEmpty()) {
		return;
	} else if (askPasscodeFirst([=] { openQuickReply(history, anchor); })) {
		return;
	}
	_quickHistory = history;
	_quick = base::make_unique_q<IslandQuickReply>(
		history,
		[=] { openSeparate(history); },
		[=] {
			_quick = nullptr;
			_quickHistory = nullptr;
			_quickClosedAt = crl::now();
		});
	_quick->showAt(
		QRect(mapToGlobal(pillRect().topLeft()), pillSize()),
		_edge,
		this);
}

bool Island::miniVisible() const {
	if (!_miniHistory) {
		return false;
	}
	const auto window = Core::App().separateWindowFor(
		SeparateId(_miniHistory->peer));
	return window
		&& !window->widget()->isHidden()
		&& !window->widget()->isMinimized();
}

void Island::placeMini(not_null<QWidget*> widget) const {
	const auto pill = QRect(mapToGlobal(pillRect().topLeft()), pillSize());
	const auto screen = QGuiApplication::screenAt(pill.center())
		? QGuiApplication::screenAt(pill.center())
		: QGuiApplication::primaryScreen();
	const auto a = screen->availableGeometry();
	const auto w = std::min(Px(390), a.width() - Px(16));
	auto x = 0;
	auto y = 0;
	auto h = Px(720);
	switch (_edge) {
	case Edge::Top:
		x = pill.center().x() - w / 2;
		y = pill.bottom() + Px(8);
		h = std::min(h, a.bottom() - y - Px(8));
		break;
	case Edge::Bottom:
		x = pill.center().x() - w / 2;
		h = std::min(h, pill.top() - Px(8) - a.top() - Px(8));
		y = pill.top() - Px(8) - h;
		break;
	case Edge::Left:
		x = pill.right() + Px(8);
		h = std::min(h, a.height() - Px(16));
		y = pill.center().y() - h / 2;
		break;
	case Edge::Right:
		x = pill.left() - Px(8) - w;
		h = std::min(h, a.height() - Px(16));
		y = pill.center().y() - h / 2;
		break;
	}
	h = std::max(h, Px(360));
	x = std::clamp(
		x,
		a.left() + Px(8),
		std::max(a.left() + Px(8), a.right() - w - Px(8)));
	y = std::clamp(
		y,
		a.top() + Px(8),
		std::max(a.top() + Px(8), a.bottom() - h - Px(8)));
	// The window frame position, the same way it is read when switching.
	widget->resize(w, h);
	widget->move(x, y);
}

bool Island::askPasscodeFirst(Fn<void()> then) {
	if (!Core::App().passcodeLocked()) {
		return false;
	}
	_quick = nullptr;
	_afterUnlock = std::move(then);
	if (!_unlockWatched) {
		_unlockWatched = true;
		Core::App().passcodeLockChanges(
		) | rpl::filter(!rpl::mappers::_1) | rpl::on_next([=] {
			if (const auto callback = base::take(_afterUnlock)) {
				crl::on_main(this, callback);
			}
		}, lifetime());
	}
	// Where the mini chat would be: the window of the same size asks
	// for the code (or Windows Hello) right there.
	if (!_unlock) {
		_unlock = base::make_unique_q<IslandUnlock>();
		// Unlocked here or elsewhere: it is not needed any more.
		Core::App().passcodeLockChanges(
		) | rpl::filter(!rpl::mappers::_1) | rpl::on_next([=] {
			if (_unlock) {
				_unlock->hide();
			}
		}, _unlock->lifetime());
	}
	const auto unlock = static_cast<IslandUnlock*>(_unlock.get());
	placeMini(unlock);
	unlock->showAt(unlock->geometry());
	return true;
}

void Island::openSeparate(not_null<History*> history) {
	if (askPasscodeFirst([=] { openSeparate(history); })) {
		return;
	}
	_quick = nullptr;
	// One small window for all the chats of the island: a click on another
	// chat switches it, in the same place and size.
	auto oldPeer = (PeerData*)nullptr;
	auto oldPos = QPoint();
	auto oldSize = QSize();
	if (_miniHistory && _miniHistory != history.get()) {
		if (const auto old = Core::App().separateWindowFor(
				SeparateId(_miniHistory->peer))) {
			oldPeer = _miniHistory->peer;
			// pos() is where the window frame is, move() puts it there:
			// with geometry() the window crept up by the frame each time.
			oldPos = old->widget()->pos();
			oldSize = old->widget()->size();
		}
	}
	const auto had = Core::App().separateWindowFor(
		SeparateId(history->peer));
	if (oldPeer && !had && &oldPeer->session() == &history->session()) {
		// The same window goes on with the other chat, nothing is created.
		const auto old = Core::App().separateWindowFor(SeparateId(oldPeer));
		if (CanShowSeparateWindow(SeparateId(history->peer))) {
			_miniHistory = history;
			old->switchChat(history);
			old->widget()->showFromTray();
			old->activate();
			return;
		}
	}
	const auto window = Core::App().ensureSeparateWindowFor(
		SeparateId(history->peer));
	const auto widget = window->widget();
	_miniHistory = history;
	const auto place = [=] {
		if (oldPeer) {
			widget->resize(oldSize);
			widget->move(oldPos);
		} else {
			placeMini(widget);
		}
	};
	place();
	widget->showFromTray();
	// Escape closes the mini chat, as in the TG Check app (a menu or a box
	// open in it takes the Escape first).
	if (!widget->property("tgcheckEscape").toBool()) {
		widget->setProperty("tgcheckEscape", true);
		const auto weak = base::make_weak(window.get());
		base::install_event_filter(widget, qApp, [=](not_null<QEvent*> e) {
			if (e->type() != QEvent::KeyPress
				|| static_cast<QKeyEvent*>(e.get())->key() != Qt::Key_Escape
				|| QApplication::activeWindow() != widget.get()
				|| QApplication::activePopupWidget()) {
				return base::EventFilterResult::Continue;
			}
			const auto strong = weak.get();
			if (!strong || strong->isLayerShown()) {
				return base::EventFilterResult::Continue;
			}
			crl::on_main(widget, [=] {
				if (const auto still = weak.get()) {
					Core::App().closeWindow(still);
				}
			});
			return base::EventFilterResult::Cancel;
		});
	}
	// Telegram restores the saved place of the window while showing it,
	// so put it under the island once more right after that.
	crl::on_main(widget, place);
	if (oldPeer) {
		crl::on_main(this, [=] {
			// The old one may be closed already by now.
			if (const auto still = Core::App().separateWindowFor(
					SeparateId(oldPeer))) {
				Core::App().closeWindow(still);
			}
		});
	}
}

void Island::toggleMusic() {
	_musicOpen = !_musicOpen;
	_musicOpenAnimation.start(
		[=] { updateGeometryForContent(); },
		_musicOpen ? 0. : 1.,
		_musicOpen ? 1. : 0.,
		_musicOpen ? crl::time(240) : crl::time(180),
		anim::easeOutCubic);
}

double Island::seekProgressAt(QPoint point) const {
	return std::clamp(
		(point.x() - _seekRect.x()) / double(std::max(1, _seekRect.width())),
		0.,
		1.);
}

void Island::seekMusic(QPoint point) {
	if (_seekRect.isEmpty()) {
		return;
	}
	const auto progress = std::clamp(
		(point.x() - _seekRect.x()) / double(std::max(1, _seekRect.width())),
		0.,
		1.);
	const auto player = Media::Player::instance();
	player->startSeeking(Type::Song);
	player->finishSeeking(Type::Song, progress);
}

void Island::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto shown = _shownAnimation.value(_shown && !_hiding ? 1. : 0.);
	if (shown <= 0.) {
		return;
	}
	const auto pill = pillRect();
	const auto lift = _liftAnimation.value(_dragging ? 1. : 0.);
	const auto origin = [&] {
		switch (_edge) {
		case Edge::Bottom: return QPointF(pill.center().x(), pill.bottom());
		case Edge::Left: return QPointF(pill.left(), pill.center().y());
		case Edge::Right: return QPointF(pill.right(), pill.center().y());
		case Edge::Top: break;
		}
		return QPointF(pill.center().x(), pill.top());
	}();
	const auto growAlong = 0.55 + 0.45 * shown;
	const auto growAcross = 0.8 + 0.2 * shown;
	const auto scaleX = (vertical() ? growAcross : growAlong)
		* (1. + 0.06 * lift);
	const auto scaleY = (vertical() ? growAlong : growAcross)
		* (1. + 0.06 * lift);
	p.setOpacity(shown);
	p.translate(origin);
	p.scale(scaleX, scaleY);
	p.translate(-origin);

	paintPill(p, pill);
	paintChats(p);
	if (musicShown()) {
		paintMusic(p);
		if (_musicOpen || _musicOpenAnimation.animating()) {
			p.save();
			p.setClipRect(pill.marginsRemoved(
				QMargins(Px(2), Px(2), Px(2), Px(2))));
			paintPlayer(p);
			p.restore();
		}
	}
}

void Island::paintPill(QPainter &p, QRect pill) {
	const auto radius = std::min(pill.width(), pill.height()) / 2.;
	p.setPen(Qt::NoPen);
	for (auto i = 1; i <= 8; ++i) {
		p.setBrush(QColor(0, 0, 0, 14));
		p.drawRoundedRect(
			QRectF(pill).adjusted(-i, -i + 4, i, i + 4),
			radius + i,
			radius + i);
	}
	p.setBrush(kBg);
	p.setPen(QPen(kBorder, Px(1)));
	p.drawRoundedRect(QRectF(pill).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

	// The app button.
	p.setPen(Qt::NoPen);
	p.setBrush(_over.part == Part::App ? kAccentOver : kAccent);
	p.drawEllipse(_appRect);
	// A small house (no door): back to the app.
	{
		const auto r = QRectF(_appRect);
		const auto u = r.width() / 24.;
		const auto at = [&](double x, double y) {
			return QPointF(r.x() + x * u, r.y() + y * u);
		};
		auto house = QPainterPath();
		house.moveTo(at(6.5, 11.5));
		house.lineTo(at(12, 6.5));
		house.lineTo(at(17.5, 11.5));
		house.moveTo(at(8, 10.3));
		house.lineTo(at(8, 17.5));
		house.lineTo(at(16, 17.5));
		house.lineTo(at(16, 10.3));
		auto pen = QPen(QColor(255, 255, 255), std::max(1.6 * u, 1.5));
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawPath(house);
		p.setPen(Qt::NoPen);
	}

	// The divider after the app button.
	p.setBrush(kDivider);
	if (vertical()) {
		p.drawRect(QRect(
			_appRect.center().x() - _appRect.width() * 13 / 42,
			_appRect.bottom() + Px(scaled(10)),
			_appRect.width() * 26 / 42,
			Px(1)));
	} else {
		p.drawRect(QRect(
			_appRect.right() + Px(scaled(10)),
			_appRect.center().y() - _appRect.height() * 13 / 42,
			Px(1),
			_appRect.height() * 26 / 42));
	}
}

void Island::paintChats(QPainter &p) {
	auto badgeFont = st::semiboldFont->f;
	badgeFont.setPixelSize(Px(10));
	for (auto i = 0; i != int(_chats.size()); ++i) {
		auto &chat = *_chats[i];
		const auto base = _chatRects[i];
		const auto hover = chat.hover.value(chat.over ? 1. : 0.);
		const auto grow = 1. + 0.12 * hover;
		const auto size = int(base::SafeRound(base.width() * grow));
		const auto rect = QRect(
			base.center().x() - size / 2 + 1,
			base.center().y() - size / 2 + 1,
			size,
			size);
		const auto history = chat.history;
		const auto unread = history->unreadCount()
			+ (history->unreadMark() ? 1 : 0);
		if (unread > 0) {
			// The ring around chats with unread messages.
			auto gradient = QLinearGradient(rect.bottomLeft(), rect.topRight());
			gradient.setColorAt(0., kAccent);
			gradient.setColorAt(1., kViolet);
			p.setPen(QPen(QBrush(gradient), Px(2)));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QRectF(rect).adjusted(1, 1, -1, -1));
			const auto inner = rect.marginsRemoved(
				QMargins(Px(4), Px(4), Px(4), Px(4)));
			history->peer->paintUserpic(
				p,
				chat.view,
				inner.x(),
				inner.y(),
				inner.width(),
				true);
		} else {
			history->peer->paintUserpic(
				p,
				chat.view,
				rect.x(),
				rect.y(),
				rect.width(),
				true);
		}
		if (unread > 0) {
			const auto text = (unread > 99)
				? u"99+"_q
				: QString::number(unread);
			const auto metrics = QFontMetrics(badgeFont);
			const auto h = Px(16);
			const auto w = std::max(h, metrics.horizontalAdvance(text) + Px(8));
			const auto badge = QRectF(
				rect.right() - w + Px(4),
				rect.top() - Px(3),
				w,
				h);
			p.setPen(QPen(QColor(0x0B, 0x10, 0x16), Px(1) * 1.5));
			p.setBrush(history->muted() ? QColor(0x6D, 0x7B, 0x8A) : kAccent);
			p.drawRoundedRect(badge, h / 2., h / 2.);
			p.setPen(Qt::white);
			p.setFont(badgeFont);
			p.drawText(badge, Qt::AlignCenter, text);
		}
	}
}

QImage Island::coverImage(int size) {
	const auto externalKey = _external
		? SystemMusic::Current().key
		: _musicRemote
		? (u"cast:"_q + _musicPerformer + '|' + _musicTitle)
		: QString();
	if (_coverFor == _musicDocument
		&& _coverExternal == externalKey
		&& !_coverCache.isNull()
		&& _coverCache.width() == size * style::DevicePixelRatio()) {
		return _coverCache;
	}
	// No cover yet: looked up again once a second, not on every frame of
	// the waves (the search by the name each frame made them jerk).
	const auto now = crl::now();
	if (_coverCache.isNull()
		&& _coverMissAt
		&& _coverFor == _musicDocument
		&& _coverExternal == externalKey
		&& now - _coverMissAt < crl::time(1000)) {
		return QImage();
	}
	// Its own cover or the album cover found by performer and title.
	// No cover found: the picture Windows shows in its media controls,
	// then the album cover by the name.
	auto original = _external
		? SystemMusic::Current().cover
		: _musicDocument
		? MusicCovers::Get(_musicDocument, _musicContext)
		: QImage();
	if (original.isNull() && !_musicTitle.isEmpty()) {
		const auto &outside = SystemMusic::Current();
		if (!_external
			&& outside.valid()
			&& !outside.cover.isNull()
			&& MusicCovers::Normalized(outside.title)
				== MusicCovers::Normalized(_musicTitle)) {
			original = outside.cover;
		} else if (_external || _musicRemote) {
			original = MusicCovers::GetByName(_musicPerformer, _musicTitle);
		}
	}
	if (original.isNull()) {
		_coverFor = _musicDocument;
		_coverExternal = externalKey;
		_coverMissAt = now;
		return QImage();
	}
	_coverMissAt = 0;
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(
		QSize(size, size) * ratio,
		QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	{
		auto q = QPainter(&result);
		auto hq = PainterHighQualityEnabler(q);
		auto path = QPainterPath();
		path.addEllipse(QRectF(0, 0, size, size));
		q.setClipPath(path);
		const auto side = std::min(original.width(), original.height());
		q.drawImage(
			QRect(0, 0, size, size),
			original,
			QRect(
				(original.width() - side) / 2,
				(original.height() - side) / 2,
				side,
				side));
	}
	_coverCache = result;
	_coverFor = _musicDocument;
	_coverExternal = externalKey;
	return _coverCache;
}

void Island::paintMusic(QPainter &p) {
	// The divider before the song.
	p.setPen(Qt::NoPen);
	p.setBrush(kDivider);
	if (vertical()) {
		p.drawRect(QRect(
			_musicRect.center().x() - _musicRect.width() * 13 / 50,
			_musicRect.top() - Px(scaled(4)) - Px(1),
			_musicRect.width() * 26 / 50,
			Px(1)));
	} else {
		p.drawRect(QRect(
			_musicRect.left() - Px(scaled(4)) - Px(1),
			_musicRect.center().y() - _musicRect.height() * 13 / 50,
			Px(1),
			_musicRect.height() * 26 / 50));
	}

	const auto center = QPointF(_musicRect.center()) + QPointF(0.5, 0.5);
	const auto outer = _musicRect.width() / 2.;
	// The cover 1.5 times smaller than it was: more room for the waves.
	const auto coverRadius = outer * 0.43;

	// Waves: as MusicWaves of the TG Check app. The loudness of the moment
	// heard now, normalized by its recent peak, rises fast and falls
	// slowly; the last 20 values (one per 40 ms frame) go around the cover,
	// so a beat runs as a wave; now and then the circle turns into a star
	// of 5, 6 or 8 points, slowly turning. The cover pulses on the bass.
	struct WaveState {
		std::array<double, kRays / 2> history = {};
		int head = 0;
		double amp = 0.;
		double peak = 0.3;
		double shape = 0.;
		double shapeTarget = 0.;
		double turn = 0.;
		int points = 6;
		crl::time nextShape = 0;
		crl::time lastFrame = 0;
		double bass = 0.;
		double bassPeak = 0.2;
	};
	static auto waves = WaveState();
	// The time of the frame of the screen: evenly spaced, as it is shown.
	const auto frameTime = Window::Vsync::FrameTime();
	const auto now = crl::time(std::floor(frameTime));
	// Steady steps of 40 ms: a late frame catches up the missed steps (it
	// jerked before), the rays go smoothly between the steps.
	if (now - waves.lastFrame > 400) {
		waves.lastFrame = now - 40;
	}
	while (now - waves.lastFrame >= 40) {
		waves.lastFrame += 40;
		// The remote: nothing plays here, a made-up beat while the host
		// plays.
		const auto synthetic = _musicRemote
			? Cast::SyntheticBeat(waves.lastFrame)
			: Cast::Beat();
		const auto level = !_musicPlaying
			? 0.
			: _musicRemote
			? synthetic.level
			: _external
			? double(SystemMusic::Level())
			: double(AudioLevels::RawLevel());
		waves.peak = std::max(level, waves.peak * 0.992);
		const auto norm = (waves.peak > 0.02)
			? std::min(1., level / waves.peak)
			: 0.;
		waves.amp += (norm - waves.amp) * (norm > waves.amp ? 0.81 : 0.27);
		waves.head = (waves.head + 1) % int(waves.history.size());
		waves.history[waves.head] = waves.amp;
		if (now >= waves.nextShape) {
			waves.nextShape = now + 4000 + base::RandomIndex(3000);
			const auto star = (waves.shapeTarget < 0.5);
			waves.shapeTarget = star ? 1. : 0.;
			if (star) {
				static constexpr auto kPoints = std::array<int, 4>{ 3, 5, 6, 8 };
				waves.points = kPoints[base::RandomIndex(4)];
			}
		}
		waves.shape += (waves.shapeTarget - waves.shape) * 0.063;
		waves.turn += 0.0064;
		const auto bass = !_musicPlaying
			? 0.
			: _musicRemote
			? synthetic.bass
			: _external
			? double(SystemMusic::Level())
			: double(AudioLevels::RawBass());
		waves.bassPeak = std::max(bass, waves.bassPeak * 0.992);
		auto beat = (waves.bassPeak > 0.02)
			? std::min(1., bass / waves.bassPeak)
			: 0.;
		// Only the beats, not the background.
		beat = (beat > 0.55) ? (beat - 0.55) / 0.45 : 0.;
		waves.bass += (beat - waves.bass) * (beat > waves.bass ? 0.85 : 0.23);
	}
	const auto pulsedRadius = coverRadius * (1. + 0.07 * waves.bass);
	if (_musicPlaying || waves.amp > 0.01) {
		const auto t = now / 1000.;
		const auto maxLen = outer - pulsedRadius - Px(3);
		auto pen = QPen(QColor(255, 255, 255, 0xCC), std::max(1.5, Px(50) / 40.));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto count = int(waves.history.size());
		const auto frac = std::clamp((frameTime - waves.lastFrame) / 40., 0., 1.);
		// The minimal island: half the rays, sparser and calmer.
		const auto rays = _minimal ? (kRays / 2) : kRays;
		const auto every = kRays / rays;
		for (auto i = 0; i != rays; ++i) {
			const auto a = 2. * std::numbers::pi * i / rays;
			// The ray i is the value i frames ago (the two halves alike).
			const auto k = std::min(
				((i < rays / 2) ? i : (rays - 1 - i)) * every,
				count - 1);
			// Between the steps the wave runs on smoothly: the ray k is
			// the value k - frac steps ago.
			const auto older = waves.history[(waves.head - k + count) % count];
			const auto newer = waves.history[(waves.head - k + 1 + count) % count];
			const auto v = (k == 0)
				? older
				: (older + (newer - older) * frac);
			const auto star = 1.
				- waves.shape * 0.75
					* (0.5 - 0.5 * std::cos(waves.points * (a + waves.turn)));
			const auto len = 1.5
				+ std::max(maxLen, 1.) * v * star * (0.85 + 0.15 * std::sin(t * 3 + i));
			const auto from = center + QPointF(
				std::cos(a) * (pulsedRadius + Px(3)),
				std::sin(a) * (pulsedRadius + Px(3)));
			const auto to = center + QPointF(
				std::cos(a) * (pulsedRadius + Px(3) + len),
				std::sin(a) * (pulsedRadius + Px(3) + len));
			p.drawLine(from, to);
		}
	}

	// Progress around the cover.
	const auto ring = QRectF(
		center.x() - pulsedRadius - Px(3),
		center.y() - pulsedRadius - Px(3),
		(pulsedRadius + Px(3)) * 2,
		(pulsedRadius + Px(3)) * 2);
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(kDivider, Px(2)));
	p.drawEllipse(ring);
	if (_musicLoading) {
		// Loading: a turning arc until the chosen song plays.
		auto pen = QPen(kAccent, Px(2));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto turn = int((crl::now() % 1000) * 360 / 1000);
		p.drawArc(ring, -turn * 16, 100 * 16);
	} else if (_musicProgress > 0.) {
		auto pen = QPen(kAccent, Px(2));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.drawArc(ring, 90 * 16, -int(_musicProgress * 360 * 16));
	}

	const auto size = int(coverRadius * 2);
	auto cover = coverImage(size);
	if (_musicLoading && !_pendingCover.isNull()) {
		// The chosen song's cover, round, while it loads.
		const auto ratio = style::DevicePixelRatio();
		auto round = QImage(
			QSize(size, size) * ratio,
			QImage::Format_ARGB32_Premultiplied);
		round.fill(Qt::transparent);
		round.setDevicePixelRatio(ratio);
		{
			auto q = QPainter(&round);
			q.setRenderHint(QPainter::Antialiasing);
			q.setRenderHint(QPainter::SmoothPixmapTransform);
			auto clip = QPainterPath();
			clip.addEllipse(QRectF(0, 0, size, size));
			q.setClipPath(clip);
			q.drawImage(QRectF(0, 0, size, size), _pendingCover);
		}
		cover = std::move(round);
	}
	// The picture of the usual size, drawn a bit larger on the bass.
	const auto target = QRectF(
		center.x() - pulsedRadius,
		center.y() - pulsedRadius,
		pulsedRadius * 2,
		pulsedRadius * 2);
	if (!cover.isNull()) {
		p.save();
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(target, cover);
		p.restore();
	} else {
		p.setPen(Qt::NoPen);
		p.setBrush(kAccent);
		p.drawEllipse(center, coverRadius, coverRadius);
		// A note.
		p.setBrush(Qt::white);
		const auto u = coverRadius / 10.;
		p.drawEllipse(center + QPointF(-2.5 * u, 3.5 * u), 2.6 * u, 2.1 * u);
		p.drawRect(QRectF(center + QPointF(-0.2 * u, -5 * u), QSizeF(1.4 * u, 8.6 * u)));
		p.drawRect(QRectF(center + QPointF(-0.2 * u, -5 * u), QSizeF(4.6 * u, 1.6 * u)));
	}
}

void Island::paintPlayer(QPainter &p) {
	const auto over = [&](Part part) {
		return _over.part == part;
	};
	if (!_titleRect.isEmpty() && _minimal) {
		const auto line = _musicPerformer.isEmpty()
			? _musicTitle
			: (_musicTitle + QString::fromUtf8(" — ") + _musicPerformer);
		p.setPen(kText);
		p.setFont(st::normalFont);
		p.drawText(
			_titleRect,
			Qt::AlignLeft | Qt::AlignVCenter,
			st::normalFont->elided(line, _titleRect.width()));
	} else if (!_titleRect.isEmpty()) {
		p.setPen(kText);
		p.setFont(st::semiboldFont);
		const auto w = _titleRect.width();
		p.drawText(
			QRect(_titleRect.x(), _titleRect.y(), w, _titleRect.height() / 2),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(_musicTitle, w));
		p.setPen(kTextDim);
		p.setFont(st::normalFont);
		p.drawText(
			QRect(
				_titleRect.x(),
				_titleRect.y() + _titleRect.height() / 2,
				w,
				_titleRect.height() / 2),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::normalFont->elided(_musicPerformer, w));
	}
	if (!_seekRect.isEmpty()) {
		const auto bar = QRectF(
			_seekRect.x(),
			_seekRect.center().y() - Px(3) / 2.,
			_seekRect.width(),
			Px(3));
		p.setPen(Qt::NoPen);
		p.setBrush(kDivider);
		p.drawRoundedRect(bar, Px(3) / 2., Px(3) / 2.);
		p.setBrush(kAccent);
		p.drawRoundedRect(
			QRectF(bar.x(), bar.y(), bar.width() * (_seeking ? _seekProgress : _musicProgress), bar.height()),
			Px(3) / 2.,
			Px(3) / 2.);
	}

	const auto triangle = [&](QPointF c, double r, bool right) {
		auto path = QPainterPath();
		const auto dir = right ? 1. : -1.;
		path.moveTo(c + QPointF(-r * 0.6 * dir, -r));
		path.lineTo(c + QPointF(r * 0.9 * dir, 0));
		path.lineTo(c + QPointF(-r * 0.6 * dir, r));
		path.closeSubpath();
		p.drawPath(path);
	};
	const auto skipIcon = [&](QRect rect, bool next) {
		p.setPen(Qt::NoPen);
		p.setBrush(over(next ? Part::Next : Part::Prev) ? kText : kTextDim);
		const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
		const auto r = rect.width() / 6.;
		triangle(c + QPointF(next ? -r * 0.5 : r * 0.5, 0), r, next);
		const auto barX = next ? (c.x() + r * 0.9) : (c.x() - r * 1.2);
		p.drawRect(QRectF(barX, c.y() - r, r * 0.35, 2 * r));
	};
	// Waiting for the device it is cast to: the buttons dimmed.
	const auto wasOpacity = p.opacity();
	p.setOpacity(wasOpacity * (_remoteLocked ? 0.4 : 1.));
	skipIcon(_prevRect, false);
	skipIcon(_nextRect, true);

	// Play / pause.
	p.setPen(Qt::NoPen);
	p.setBrush(over(Part::PlayPause) ? kAccentOver : kAccent);
	p.drawEllipse(_playRect);
	p.setBrush(Qt::white);
	const auto c = QPointF(_playRect.center()) + QPointF(0.5, 0.5);
	const auto r = _playRect.width() / 5.;
	if (_musicPlaying) {
		p.drawRoundedRect(
			QRectF(c.x() - r * 0.75, c.y() - r, r * 0.5, 2 * r),
			r * 0.12,
			r * 0.12);
		p.drawRoundedRect(
			QRectF(c.x() + r * 0.25, c.y() - r, r * 0.5, 2 * r),
			r * 0.12,
			r * 0.12);
	} else {
		triangle(c + QPointF(r * 0.15, 0), r, true);
	}
	p.setOpacity(wasOpacity);

	// The heart: the song is in the profile music.
	if (!_likeRect.isEmpty()
		&& (_musicDocument || _external || _musicRemote)) {
		const auto liked = _musicRemote
			? Cast::Remote(&_controller->session()).liked
			: _external
			? MusicOutsideLiked(_controller)
			: _controller->session().data().savedMusic().has(_musicDocument);
		const auto hc = QPointF(_likeRect.center()) + QPointF(0.5, 1.);
		const auto s = _likeRect.width() / 30.;
		auto heart = QPainterPath();
		heart.moveTo(hc + QPointF(0, 6 * s));
		heart.cubicTo(
			hc + QPointF(-9 * s, 0),
			hc + QPointF(-7 * s, -9 * s),
			hc + QPointF(0, -4.5 * s));
		heart.cubicTo(
			hc + QPointF(7 * s, -9 * s),
			hc + QPointF(9 * s, 0),
			hc + QPointF(0, 6 * s));
		const auto red = QColor(0xFF, 0x4D, 0x6A);
		auto heartPen = QPen(
			liked ? red : (over(Part::Like) ? kText : kTextDim),
			1.6 * s);
		heartPen.setJoinStyle(Qt::RoundJoin);
		p.setPen(heartPen);
		p.setBrush(liked ? QBrush(red) : QBrush(Qt::NoBrush));
		p.drawPath(heart);
	}

	// Repeat the song.
	if (!_loopRect.isEmpty() && !_external) {
		// Telegram's own repeat icons.
		const auto looping = (Core::App().settings().playerRepeatMode()
			== Media::RepeatMode::One);
		const auto &icon = looping
			? st::mediaPlayerRepeatOneIcon
			: st::mediaPlayerRepeatDisabledIcon;
		icon.paint(
			p,
			_loopRect.x() + (_loopRect.width() - icon.width()) / 2,
			_loopRect.y() + (_loopRect.height() - icon.height()) / 2,
			width(),
			looping ? kAccent : (over(Part::Loop) ? kText : kTextDim));
	}

	// Close (the song keeps playing).
	auto pen = QPen(over(Part::Close) ? kText : kTextDim, Px(2));
	pen.setCapStyle(Qt::RoundCap);
	p.setPen(pen);
	const auto x = QPointF(_closeRect.center()) + QPointF(0.5, 0.5);
	const auto d = _closeRect.width() / 6.;
	p.drawLine(x + QPointF(-d, -d), x + QPointF(d, d));
	p.drawLine(x + QPointF(-d, d), x + QPointF(d, -d));
}

} // namespace Window
