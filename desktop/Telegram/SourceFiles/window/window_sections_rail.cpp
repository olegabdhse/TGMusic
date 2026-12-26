/*
TG Check: the side rail that replaces the vertical folders column.
*/
#include "window/window_sections_rail.h"
#include "window/window_lang.h"

#include "window/window_island.h"
#include "window/window_music.h"
#include "window/window_profile.h"
#include "window/window_settings_drawer.h"
#include "window/window_scroll_speed.h"
#include "data/data_audio_msg_id.h"
#include "media/player/media_player_instance.h"
#include <QtWidgets/QApplication>
#include <QtGui/QKeyEvent>
#include "base/event_filter.h"
#include "api/api_updates.h"
#include "api/api_news_feed.h"
#include "window/window_ghost.h"
#include "window/window_activity.h"
#include "window/window_connection.h"
#include "window/window_updater.h"
#include "window/window_whats_new.h"
#include "dialogs/dialogs_key.h"
#include "window/window_session_controller.h"
#include "window/window_controller.h"
#include "window/window_main_menu.h"
#include "mainwindow.h"
#include "main/main_session.h"
#include "main/main_account.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/core_settings_proxy.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_unread_value.h"
#include "data/data_changes.h"
#include "data/data_peer.h"
#include "ui/userpic_view.h"
#include "styles/style_menu_icons.h"
#include "boxes/connection_box.h"
#include "ui/filter_icons.h"
#include "ui/painter.h"
#include "ui/effects/ripple_animation.h"
#include "ui/widgets/buttons.h"
#include "styles/style_widgets.h"
#include "styles/style_window.h"
#include "styles/style_dialogs.h"
#include "mtproto/sender.h"
#include "mtproto/mtp_instance.h"
#include "base/timer.h"
#include "base/debug_log.h"
#include "settings.h"
#include "window/themes/window_theme.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>

#include <winsock2.h>
#include <iphlpapi.h>

#pragma comment(lib, "iphlpapi.lib")

namespace Window {
namespace {

// The ping and the speed of the network under each other in the rail, over
// the connection button: the ping by a small request to Telegram every 5 s
// (green, yellow, red), the speed by the network cards of Windows each
// second, down and up.
class RailNetStats final : public Ui::RpWidget {
public:
	RailNetStats(QWidget *parent, not_null<Main::Session*> session)
	: RpWidget(parent)
	, _sender(&session->account().mtp()) {
		setObjectName(u"tgcheck_rail_net"_q);
		setAttribute(Qt::WA_TransparentForMouseEvents);
		_speedTimer.setCallback([=] { measureSpeed(); });
		_speedTimer.callEach(1000);
		_pingTimer.setCallback([=] { measurePing(); });
		_pingTimer.callEach(5000);
		measureSpeed();
		measurePing();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		auto font = st::normalFont->f;
		font.setPixelSize(style::ConvertScale(10));
		const auto line = style::ConvertScale(14);
		auto y = 0;
		const auto row = [&](const QString &text, QColor color, bool bold) {
			auto f = font;
			f.setBold(bold);
			p.setFont(f);
			p.setPen(color);
			p.drawText(QRect(0, y, width(), line), Qt::AlignCenter, text);
			y += line;
		};
		const auto sub = st::windowSubTextFg->c;
		const auto pingColor = (_ping < 0)
			? QColor(0xE5, 0x48, 0x4D)
			: (_ping == 0)
			? sub
			: (_ping < 150)
			? QColor(0x3F, 0xB9, 0x50)
			: (_ping < 400)
			? QColor(0xE8, 0xB3, 0x39)
			: QColor(0xE5, 0x48, 0x4D);
		row((_ping < 0)
			? Window::Tr(u"нет"_q)
			: (_ping == 0)
			? u"…"_q
			: Window::Tr(u"%1 мс"_q).arg(_ping), pingColor, true);
		row(QString::fromUtf8("\xE2\x86\x93 ") + Speed(_down), sub, false);
		row(QString::fromUtf8("\xE2\x86\x91 ") + Speed(_up), sub, false);
	}

private:
	[[nodiscard]] static QString Speed(double bytesPerSecond) {
		if (bytesPerSecond >= 1024. * 1024.) {
			return QString::number(bytesPerSecond / (1024. * 1024.), 'f', 1) + Window::Tr(u"М"_q);
		} else if (bytesPerSecond >= 1024.) {
			return QString::number(int(bytesPerSecond / 1024.)) + Window::Tr(u"К"_q);
		}
		return QString::number(int(bytesPerSecond)) + Window::Tr(u"Б"_q);
	}

	// The classic table of Windows: 32-bit counters, the difference of
	// each card is taken modulo 2^32 (a counter goes round at 4 GB).
	// v2.0: the table is read off the main thread (with the adapters of
	// a VPN it took up to 120 ms, every second: the window stuttered).
	using Counters = base::flat_map<DWORD, std::pair<DWORD, DWORD>>;

	[[nodiscard]] static std::optional<Counters> ReadCounters() {
		auto size = ULONG(0);
		if (GetIfTable(nullptr, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER
			|| !size) {
			return std::nullopt;
		}
		auto buffer = QByteArray(int(size), Qt::Uninitialized);
		const auto table = reinterpret_cast<PMIB_IFTABLE>(buffer.data());
		if (GetIfTable(table, &size, FALSE) != NO_ERROR) {
			return std::nullopt;
		}
		auto result = Counters();
		for (auto i = DWORD(0); i != table->dwNumEntries; ++i) {
			const auto &row = table->table[i];
			if (row.dwType == MIB_IF_TYPE_LOOPBACK
				|| row.dwOperStatus != IF_OPER_STATUS_OPERATIONAL) {
				continue;
			}
			result[row.dwIndex] = { row.dwInOctets, row.dwOutOctets };
		}
		return result;
	}

	void measureSpeed() {
		if (_measuring) {
			return;
		}
		_measuring = true;
		const auto weak = QPointer<RailNetStats>(this);
		crl::async([=] {
			auto counters = ReadCounters();
			crl::on_main([=, counters = std::move(counters)]() mutable {
				if (!weak) {
					return;
				}
				_measuring = false;
				if (counters) {
					applyCounters(std::move(*counters));
				}
			});
		});
	}

	void applyCounters(Counters seen) {
		auto in = quint64(0);
		auto out = quint64(0);
		for (const auto &[index, octets] : seen) {
			const auto was = _cards.find(index);
			if (was != end(_cards)) {
				in += DWORD(octets.first - was->second.first);
				out += DWORD(octets.second - was->second.second);
			}
		}
		const auto now = crl::now();
		if (_lastAt && now > _lastAt) {
			const auto seconds = (now - _lastAt) / 1000.;
			_down = in / seconds;
			_up = out / seconds;
		}
		_lastAt = now;
		_cards = std::move(seen);
		update();
	}

	void measurePing() {
		if (_pending) {
			if (crl::now() - _pending > 4000) {
				_ping = -1;
				update();
			}
			return;
		}
		const auto started = _pending = crl::now();
		_sender.request(MTPhelp_GetNearestDc(
		)).done([=] {
			_pending = 0;
			_ping = std::max(int(crl::now() - started), 1);
			update();
		}).fail([=] {
			_pending = 0;
			_ping = -1;
			update();
		}).send();
	}

	MTP::Sender _sender;
	base::Timer _speedTimer;
	base::Timer _pingTimer;
	crl::time _lastAt = 0;
	base::flat_map<DWORD, std::pair<DWORD, DWORD>> _cards;
	bool _measuring = false;
	double _down = 0.;
	double _up = 0.;
	int _ping = 0;
	crl::time _pending = 0;

};

} // namespace

// Proxy state at a glance, as in the TG Check rail:
// a shield with a tick when a proxy is on, signal bars when direct.
class RailProxyButton final : public Ui::RippleButton {
public:
	explicit RailProxyButton(QWidget *parent)
	: RippleButton(parent, st::windowFiltersButton.ripple) {
		Core::App().settings().proxy().connectionTypeValue(
		) | rpl::on_next([=] {
			_viaProxy = Core::App().settings().proxy().isEnabled();
			setAccessibleName(_viaProxy
				? Window::Tr(u"Соединение через прокси"_q)
				: Window::Tr(u"Соединение напрямую"_q));
			update();
		}, lifetime());
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		paintRipple(p, 0, 0);
		auto hq = PainterHighQualityEnabler(p);
		const auto size = st::windowFiltersMainMenu.icon.width();
		const auto unit = size / 24.;
		const auto left = (width() - size) / 2.;
		const auto top = (height() - size) / 2.;
		const auto at = [&](double x, double y) {
			return QPointF(left + x * unit, top + y * unit);
		};
		if (_viaProxy) {
			auto shield = QPainterPath();
			shield.moveTo(at(12, 2));
			shield.lineTo(at(20, 5.2));
			shield.lineTo(at(20, 11.3));
			shield.cubicTo(at(20, 16.3), at(16.6, 20.3), at(12, 22));
			shield.cubicTo(at(7.4, 20.3), at(4, 16.3), at(4, 11.3));
			shield.lineTo(at(4, 5.2));
			shield.closeSubpath();
			auto pen = QPen(st::sideBarIconFgActive, 1.8 * unit);
			pen.setJoinStyle(Qt::RoundJoin);
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			p.drawPath(shield);
			auto tick = QPainterPath();
			tick.moveTo(at(8, 12));
			tick.lineTo(at(10.8, 14.8));
			tick.lineTo(at(16, 9.2));
			p.drawPath(tick);
		} else {
			p.setPen(Qt::NoPen);
			p.setBrush(st::sideBarIconFg);
			const auto bar = [&](double x, double y, double h) {
				p.drawRoundedRect(
					QRectF(at(x, y), QSizeF(3.4 * unit, h * unit)),
					1.2 * unit,
					1.2 * unit);
			};
			bar(2.5, 14.5, 6);
			bar(7.8, 11, 9.5);
			bar(13.1, 7.5, 13);
			bar(18.4, 4, 16.5);
		}
	}

	QImage prepareRippleMask() const override {
		return Ui::RippleAnimation::RectMask(size());
	}

	bool _viaProxy = false;

};

// Settings: a gear without a caption.
class RailGearButton final : public Ui::RippleButton {
public:
	explicit RailGearButton(QWidget *parent)
	: RippleButton(parent, st::windowFiltersButton.ripple) {
		setAccessibleName(Window::Tr(u"Настройки"_q));
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		paintRipple(p, 0, 0);
		const auto &icon = st::menuIconSettings;
		icon.paint(
			p,
			(width() - icon.width()) / 2,
			(height() - icon.height()) / 2,
			width(),
			isOver() ? st::sideBarIconFgActive->c : st::sideBarIconFg->c);
	}

	void onStateChanged(State was, StateChangeSource source) override {
		RippleButton::onStateChanged(was, source);
		update();
	}

	QImage prepareRippleMask() const override {
		return Ui::RippleAnimation::RectMask(size());
	}

};

// The account's small userpic in place of the "Profile" icon,
// with a ring while the profile section is active.
class RailUserpic final : public Ui::RpWidget {
public:
	RailUserpic(QWidget *parent, not_null<Main::Session*> session)
	: RpWidget(parent)
	, _user(session->user()) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		session->changes().peerUpdates(
			_user,
			Data::PeerUpdate::Flag::Photo
		) | rpl::on_next([=] {
			update();
		}, lifetime());
		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			if (_waiting) {
				update();
			}
		}, lifetime());
	}

	void setActive(bool active) {
		if (_active != active) {
			_active = active;
			update();
		}
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto ring = st::lineWidth * 2;
		const auto size = width() - 4 * ring;
		_user->paintUserpic(p, _view, 2 * ring, 2 * ring, size, true);
		_waiting = _user->hasUserpic() && _view.cached.isNull();
		if (_active) {
			p.setPen(QPen(st::sideBarIconFgActive, ring));
			p.setBrush(Qt::NoBrush);
			const auto half = ring / 2.;
			p.drawEllipse(
				QRectF(half, half, width() - ring, height() - ring));
		}
	}

	const not_null<UserData*> _user;
	Ui::PeerUserpicView _view;
	bool _active = false;
	bool _waiting = true;

};

namespace {

// The rail follows the Telegram theme: the color of the chats list card,
// the captions in the theme's text colors; it used to keep the side bar
// color of the theme, alien to it.
struct RailColors {
	style::owned_color card = style::owned_color(QColor(0, 0, 0));
	style::owned_color outer = style::owned_color(QColor(0, 0, 0));
	style::owned_color bg = style::owned_color(QColor(0, 0, 0, 0));
	style::owned_color bgActive = style::owned_color(QColor(0, 0, 0));
	style::owned_color fg = style::owned_color(QColor(0, 0, 0));
	style::owned_color fgActive = style::owned_color(QColor(0, 0, 0));
	style::SideBarButton button;
	style::SideBarButton menu;
};

void SetColor(const style::owned_color &owned, QColor color) {
	owned.color().set(color.red(), color.green(), color.blue(), color.alpha());
}

[[nodiscard]] QColor Mix(QColor a, QColor b, double share) {
	return QColor(
		int(a.red() * (1. - share) + b.red() * share),
		int(a.green() * (1. - share) + b.green() * share),
		int(a.blue() * (1. - share) + b.blue() * share));
}

void RefreshRailColors(RailColors &colors) {
	// The same color as the card of the chats list, not the background
	// around the cards.
	// The rail is a card as the chats list: its color on the darker
	// background, the buttons themselves are transparent over the card.
	SetColor(colors.card, st::dialogsBg->c);
	SetColor(colors.outer, CardsOuterColor());
	// The buttons paint their own background (opaque, a transparent one
	// came out black): the card color, the active one a little tinted.
	SetColor(colors.bg, st::dialogsBg->c);
	SetColor(colors.bgActive, Mix(st::dialogsBg->c, st::windowBgActive->c, 0.12));
	SetColor(colors.fg, st::windowSubTextFg->c);
	SetColor(colors.fgActive, st::windowActiveTextFg->c);
}

// The title of the window with its system buttons follows the theme too:
// the color around the cards, the icons in the text colors of the theme.
void RefreshTitleColors() {
	const auto outer = CardsOuterColor();
	const auto over = Mix(outer, st::windowFg->c, 0.08);
	const auto set = [](const style::color &color, QColor value) {
		color.set(value.red(), value.green(), value.blue(), value.alpha());
	};
	for (const auto color : {
			&st::titleBg,
			&st::titleBgActive,
			&st::titleButtonBg,
			&st::titleButtonBgActive,
			&st::titleButtonCloseBg,
			&st::titleButtonCloseBgActive }) {
		set(*color, outer);
	}
	set(st::titleButtonBgOver, over);
	set(st::titleButtonBgActiveOver, over);
	set(st::titleButtonFg, st::windowSubTextFg->c);
	set(st::titleButtonFgActive, st::windowSubTextFg->c);
	set(st::titleButtonFgOver, st::windowBoldFg->c);
	set(st::titleButtonFgActiveOver, st::windowBoldFg->c);
	set(st::titleButtonCloseFg, st::windowSubTextFg->c);
	set(st::titleButtonCloseFgActive, st::windowSubTextFg->c);
	set(st::titleFg, st::windowSubTextFg->c);
	set(st::titleFgActive, st::windowBoldFg->c);
	set(st::titleShadow, QColor(0, 0, 0, 0));
}

[[nodiscard]] RailColors &Rail() {
	static const auto result = [] {
		const auto colors = new RailColors();
		RefreshRailColors(*colors);
		for (const auto st : { &colors->button, &colors->menu }) {
			*st = (st == &colors->button)
				? st::windowFiltersButton
				: st::windowFiltersMainMenu;
			st->textBg = colors->bg.color();
			st->textBgActive = colors->bgActive.color();
			st->textFg = colors->fg.color();
			st->textFgActive = colors->fgActive.color();
		}
		return colors;
	}();
	return *result;
}

// The rail is a card with the same margins as the chats list card: at the
// left, the top and the bottom; the list card keeps its own left margin.
[[nodiscard]] QRect RailCardRect(QSize size) {
	const auto left = style::ConvertScale(8);
	const auto vertical = style::ConvertScale(14);
	return QRect(
		left,
		vertical,
		std::max(size.width() - left, 1),
		std::max(size.height() - 2 * vertical, 1));
}

[[nodiscard]] TextWithEntities Title(const QString &text) {
	return TextWithEntities{ text };
}

} // namespace

struct NewsShown {
	not_null<SessionController*> session;
	bool shown = false;
};

[[nodiscard]] rpl::event_stream<NewsShown> &NewsShownStream() {
	static auto result = rpl::event_stream<NewsShown>();
	return result;
}

void NotifyNewsShown(not_null<SessionController*> session, bool shown) {
	NewsShownStream().fire({ session, shown });
}

SectionsRail::SectionsRail(
	not_null<Ui::RpWidget*> parent,
	not_null<SessionController*> session)
: _session(session)
, _parent(parent)
, _outer(_parent)

, _menu(&_outer, TextWithEntities(), Rail().menu)
, _chats(&_outer, Title(Window::Tr(u"Чаты"_q)), Rail().button)
, _profile(&_outer, Title(Window::Tr(u"Профиль"_q)), Rail().button)
, _music(&_outer, Title(Window::Tr(u"Музыка"_q)), Rail().button)
, _news(&_outer, Title(Window::Tr(u"Новости"_q)), Rail().button)
, _userpic(std::make_unique<RailUserpic>(&_profile, &session->session()))
, _settings(std::make_unique<RailGearButton>(&_outer))
, _proxy(std::make_unique<RailProxyButton>(&_outer)) {
	setup();
}

SectionsRail::~SectionsRail() = default;

void RefreshEmbeddedTheme() {
	const auto applied = QFileInfo(
		Window::Theme::Background()->themeObject().pathAbsolute
	).absoluteFilePath();
	if (applied.isEmpty()) {
		return;
	}
	for (const auto &file : {
			u"tgcheck.tdesktop-theme"_q,
			u"tgcheck-dark.tdesktop-theme"_q }) {
		const auto path = QFileInfo(
			cWorkingDir() + u"tdata/tgcheck_themes/"_q + file
		).absoluteFilePath();
		if (applied.compare(path, Qt::CaseInsensitive)) {
			continue;
		}
		auto source = QFile(u":/gui/tgcheck/"_q + file);
		if (!source.open(QIODevice::ReadOnly)) {
			return;
		}
		const auto bytes = source.readAll();
		{
			auto current = QFile(path);
			if (current.open(QIODevice::ReadOnly)
				&& current.readAll() == bytes) {
				return;
			}
		}
		{
			auto target = QFile(path);
			if (!target.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
				return;
			}
			target.write(bytes);
		}
		if (Window::Theme::Apply(path)) {
			Window::Theme::KeepApplied();
			LOG(("TG Check: the theme %1 made anew from the app.").arg(file));
		}
		return;
	}
}

QColor CardsOuterColor() {
	const auto card = st::dialogsBg->c;
	const auto light = card.lightnessF();
	if (light >= 0.25) {
		return card.darker(140);
	} else if (light < 0.1) {
		// Near black cards (the dark theme of TGMusic): the background
		// around them a tone lighter, graphite (darker than black was not
		// to be seen).
		const auto fg = st::windowFg->c;
		const auto mix = [&](int a, int b) {
			return a + int(std::round((b - a) * 0.07));
		};
		return QColor(
			mix(card.red(), fg.red()),
			mix(card.green(), fg.green()),
			mix(card.blue(), fg.blue()));
	}
	// A dark card: half of its brightness (darker(140) of a dark card gave
	// a few levels of difference: no edges were seen).
	return QColor(card.red() / 2, card.green() / 2, card.blue() / 2);
}

QColor RailOuterColor() {
	return Rail().outer.color()->c;
}

QColor RailCardColor() {
	return Rail().card.color()->c;
}

void SectionsRail::setup() {
	_outer.setAttribute(Qt::WA_OpaquePaintEvent);
	_outer.show();
	Ui::CreateChild<RailNetStats>(&_outer, &_session->session());
	_outer.paintRequest(
	) | rpl::on_next([=](QRect clip) {
		auto p = QPainter(&_outer);
		auto hq = PainterHighQualityEnabler(p);
		p.fillRect(clip, Rail().outer.color());
		p.setPen(Qt::NoPen);
		p.setBrush(Rail().card.color());
		const auto radius = style::ConvertScale(14);
		const auto card = RailCardRect(_outer.size());
		p.drawRoundedRect(QRectF(card), radius, radius);
		if (_drawerShown) {
			// The settings go on from the rail: no corners at the right.
			p.drawRect(QRect(
				card.x() + card.width() - radius,
				card.y(),
				radius,
				card.height()));
		}
	}, _outer.lifetime());
	SettingsDrawerShownValue(
	) | rpl::on_next([=](bool shown) {
		_drawerShown = shown;
		_outer.update();
	}, _outer.lifetime());
	// The theme of TGMusic in use, as this version of the app has it.
	crl::on_main(&_outer, [] { RefreshEmbeddedTheme(); });
	RefreshTitleColors();
	style::PaletteChanged(
	) | rpl::on_next([=] {
		RefreshTitleColors();
		if (const auto window = _outer.window()) {
			window->update();
			for (const auto child : window->findChildren<QWidget*>()) {
				child->update();
			}
		}
		RefreshRailColors(Rail());
		_outer.update();
		for (const auto button : { &_menu, &_chats, &_profile, &_music, &_news }) {
			button->update();
		}
	}, _outer.lifetime());

	const auto icon = [](Ui::FilterIcon id) {
		return &Ui::LookupFilterIcon(id);
	};
	_chats.setIconOverride(
		icon(Ui::FilterIcon::All)->normal,
		icon(Ui::FilterIcon::All)->active);
	// No icon for the profile: the userpic is drawn on top instead.
	_music.setIconOverride(
		icon(Ui::FilterIcon::Note)->normal,
		icon(Ui::FilterIcon::Note)->active);

	_menu.setIsMenuButton(true);
	_menu.setAccessibleName(Window::Tr(u"Меню"_q));
	_menu.setClickedCallback([=] {
		_session->widget()->showMainMenu();
	});
	_chats.setClickedCallback([=] { open(Section::Chats); });
	_profile.setClickedCallback([=] { open(Section::Profile); });
	_music.setClickedCallback([=] { open(Section::Music); });
	_news.setClickedCallback([=] { open(Section::News); });
	_settings->setClickedCallback([=] {
		ToggleSettingsDrawer(_session);
	});
	_proxy->setClickedCallback([=] {
		ShowConnectionPanel(_session);
	});
	// The saved connection (the VPN mode starts its tunnel).
	RestoreConnection();
	// The updates of TG Check (GitHub Releases, patches).
	Updater::Start();
	// Once after an update: the notes of the new version.
	WhatsNew::ShowIfNeeded(_session->uiShow());
	setActive(Section::Chats);
	// The island lives while this account's main window does.
	_island = std::make_unique<Island>(_session);
	EnsureMusicSidePanel(_session);
	// A chat opened from anywhere closes the music page.
	_session->activeChatChanges(
	) | rpl::on_next([=](Dialogs::Key key) {
		if (key && (MusicPageShown(_session) || ProfilePageShown(_session))) {
			HideMusicPage(_session);
			HideProfilePage(_session);
			setActive(_newsShown ? Section::News : Section::Chats);
		}
	}, _outer.lifetime());
	setupChatsBadge();
	setupMainMenuIcon();
	setupNews();
	// The ghost mode keeps you offline in this account.
	Ghost::Attach(&_session->session());
	// The online times of the contacts, for their maps of activity.
	Activity::Attach(&_session->session());
	// The speed of the wheel chosen in the settings.
	ScrollSpeed::Install();
	base::install_event_filter(&_outer, qApp, [=](not_null<QEvent*> e) {
		if (e->type() != QEvent::KeyPress) {
			return base::EventFilterResult::Continue;
		}
		const auto key = static_cast<QKeyEvent*>(e.get());
		// The music keys, as on a keyboard: F8 back, F9 play / pause,
		// F10 next (and the media keys), by the queue of the picks.
		if (QApplication::activeWindow() == _session->widget()->window()
			&& !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier))) {
			switch (key->key()) {
			case Qt::Key_F8:
			case Qt::Key_MediaPrevious:
				MusicPlayPrevious(_session);
				return base::EventFilterResult::Cancel;
			case Qt::Key_F9:
			case Qt::Key_MediaPlay:
			case Qt::Key_MediaPause:
			case Qt::Key_MediaTogglePlayPause:
				Media::Player::instance()->playPause(AudioMsgId::Type::Song);
				return base::EventFilterResult::Cancel;
			case Qt::Key_F10:
			case Qt::Key_MediaNext:
				MusicPlayNext(_session);
				return base::EventFilterResult::Cancel;
			}
		}
		if (key->key() != Qt::Key_G
			|| (key->modifiers() & ~Qt::KeypadModifier) != Qt::ControlModifier
			|| QApplication::activeWindow() != _session->widget()->window()) {
			return base::EventFilterResult::Continue;
		}
		Ghost::Toggle(_session);
		return base::EventFilterResult::Cancel;
	});

	_parent->heightValue(
	) | rpl::on_next([=](int height) {
		layout(height);
	}, _outer.lifetime());
}

void SectionsRail::layout(int height) {
	_outer.setGeometry({ 0, 0, st::windowFiltersWidth, height });
	const auto card = RailCardRect(_outer.size());
	// The buttons stay inside the rounded corners of the card.
	const auto inset = style::ConvertScale(10);
	const auto width = card.width();
	auto top = card.y() + inset;
	for (const auto button : { &_menu, &_chats, &_profile, &_music, &_news }) {
		if (button == &_news && !_newsAvailable) {
			continue;
		}
		button->resizeToWidth(width);
		button->move(card.x(), top);
		top += button->height();
	}
	// The userpic sits where the profile icon would be.
	const auto &chatsIcon = *Ui::LookupFilterIcon(Ui::FilterIcon::All).normal;
	const auto userpicSize = chatsIcon.height() + 4 * st::lineWidth;
	_userpic->setGeometry(
		(width - userpicSize) / 2,
		st::windowFiltersButton.iconPosition.y()
			+ (chatsIcon.height() - userpicSize) / 2,
		userpicSize,
		userpicSize);
	_userpic->show();

	const auto buttonHeight = st::windowFiltersMainMenu.minHeight;
	auto bottom = card.y() + card.height() - inset - buttonHeight;
	_settings->setGeometry(card.x(), bottom, width, buttonHeight);
	bottom -= buttonHeight;
	_proxy->setGeometry(card.x(), bottom, width, buttonHeight);
	// The ping and the speed over the connection button.
	if (const auto net = _outer.findChild<QWidget*>(
			u"tgcheck_rail_net"_q,
			Qt::FindDirectChildrenOnly)) {
		const auto netHeight = style::ConvertScale(14) * 3;
		net->setGeometry(card.x(), bottom - netHeight, width, netHeight);
		net->show();
	}
}

void SectionsRail::setupChatsBadge() {
	// The same count the "All chats" folder shows.
	rpl::combine(
		Data::UnreadStateValue(&_session->session(), FilterId()),
		Data::IncludeMutedCounterFoldersValue()
	) | rpl::on_next([=](
			const Dialogs::UnreadState &state,
			bool includeMuted) {
		const auto muted = (state.chatsMuted + state.marksMuted);
		const auto count = (state.chats + state.marks)
			- (includeMuted ? 0 : muted);
		const auto string = !count
			? QString()
			: (count > 999)
			? u"99+"_q
			: QString::number(count);
		_chats.setBadge(string, includeMuted && (count == muted));
	}, _outer.lifetime());
}

void SectionsRail::setupMainMenuIcon() {
	OtherAccountsUnreadState(
		&_session->session().account()
	) | rpl::on_next([=](const OthersUnreadState &state) {
		const auto icon = !state.count
			? nullptr
			: !state.allMuted
			? &st::windowFiltersMainMenuUnread
			: &st::windowFiltersMainMenuUnreadMuted;
		_menu.setIconOverride(icon, icon);
	}, _outer.lifetime());
}

void SectionsRail::setupNews() {
	_news.setIconOverride(
		Ui::LookupFilterIcon(Ui::FilterIcon::Channels).normal,
		Ui::LookupFilterIcon(Ui::FilterIcon::Channels).active);
	_news.hide();
	// They open from the main menu and close by themselves too.
	NewsShownStream().events(
	) | rpl::filter([=](const NewsShown &update) {
		return (update.session == _session);
	}) | rpl::on_next([=](const NewsShown &update) {
		_newsShown = update.shown;
		if (update.shown) {
			HideMusicPage(_session);
			HideProfilePage(_session);
			setActive(Section::News);
		} else if (_active == Section::News) {
			setActive(Section::Chats);
		}
	}, _outer.lifetime());
	// Not in every account: Telegram decides who has them.
	Api::NewsAvailableValue(
		&_session->session()
	) | rpl::on_next([=](bool available) {
		_newsAvailable = available;
		_news.setVisible(available);
		if (!available && _active == Section::News) {
			setActive(Section::Chats);
		}
		layout(_parent->height());
	}, _outer.lifetime());
}

not_null<Ui::SideBarButton*> SectionsRail::sectionButton(Section section) {
	switch (section) {
	case Section::Profile: return &_profile;
	case Section::Music: return &_music;
	case Section::News: return &_news;
	case Section::Chats: break;
	}
	return &_chats;
}

void SectionsRail::setActive(Section section) {
	_active = section;
	for (const auto each : {
			Section::Chats,
			Section::Profile,
			Section::Music,
			Section::News }) {
		sectionButton(each)->setActive(each == section);
	}
	_userpic->setActive(section == Section::Profile);
}

void SectionsRail::open(Section section) {
	switch (section) {
	case Section::Chats:
		HideMusicPage(_session);
		HideProfilePage(_session);
		_session->closeNews();
		_session->clearSectionStack();
		break;
	case Section::Profile:
		// "Мой профиль" of TG Check over the list and the chat. The news
		// leave the place of the list, as with the other sections.
		_session->closeNews();
		HideMusicPage(_session);
		ShowProfilePage(_session);
		break;
	case Section::Music:
		_session->closeNews();
		HideProfilePage(_session);
		ShowMusicPage(_session);
		break;
	case Section::News:
		// The news of Telegram, in the place of the list of chats.
		HideMusicPage(_session);
		HideProfilePage(_session);
		_session->openNews();
		// They may be open in another window already.
		section = _newsShown ? Section::News : Section::Chats;
		break;
	}
	setActive(section);
}

} // namespace Window
