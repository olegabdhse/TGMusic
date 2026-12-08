/*
TG Check: the ghost mode, see window_ghost.h.
*/
#include "window/window_ghost.h"
#include "base/unixtime.h"
#include "window/window_lang.h"

#include "settings.h"
#include "window/window_session_controller.h"
#include "main/main_session.h"
#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/timer.h"
#include "base/call_delayed.h"
#include "base/debug_log.h"
#include "data/components/scheduled_messages.h"
#include "data/data_messages.h"
#include "data/data_channel.h"
#include "data/data_peer.h"
#include "history/history.h"
#include "history/history_item.h"
#include "base/weak_ptr.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "ui/vertical_list.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "styles/style_layers.h"
#include "styles/style_boxes.h"
#include "styles/style_widgets.h"

#include <QtCore/QSettings>

namespace Window::Ghost {
namespace {

// Read from the disk at the first use, before the connection: after a
// restart "online" never goes out even by chance.
struct State {
	bool enabled = false;
	bool hideRead = true;
	bool hideTyping = true;
	bool hideListened = true;
	bool hideStoryViews = true;
	bool delaySends = true;
	bool showNotice = true;
	rpl::event_stream<bool> changes;
};

[[nodiscard]] QString File() {
	return cWorkingDir() + u"tdata/tgcheck_ghost.ini"_q;
}

[[nodiscard]] State &Current() {
	static auto result = [] {
		auto state = new State();
		auto settings = QSettings(File(), QSettings::IniFormat);
		state->enabled = settings.value(u"enabled"_q, false).toBool();
		state->hideRead = settings.value(u"hide_read"_q, true).toBool();
		state->hideTyping = settings.value(u"hide_typing"_q, true).toBool();
		state->hideListened = settings.value(u"hide_listened"_q, true).toBool();
		state->hideStoryViews = settings.value(u"hide_story_views"_q, true).toBool();
		state->delaySends = settings.value(u"delay_sends"_q, true).toBool();
		state->showNotice = settings.value(u"show_notice"_q, true).toBool();
		return state;
	}();
	return *result;
}

void Save(const QString &key, bool value) {
	auto settings = QSettings(File(), QSettings::IniFormat);
	settings.setValue(key, value);
}

} // namespace

bool Enabled() {
	return Current().enabled;
}

void SetEnabled(bool enabled) {
	auto &state = Current();
	if (state.enabled != enabled) {
		state.enabled = enabled;
		Save(u"enabled"_q, enabled);
		state.changes.fire_copy(enabled);
	}
}

rpl::producer<bool> EnabledValue() {
	return rpl::single(Enabled()) | rpl::then(Current().changes.events());
}

bool HideRead() {
	return Current().hideRead;
}
void SetHideRead(bool value) {
	Current().hideRead = value;
	Save(u"hide_read"_q, value);
}
bool HideTyping() {
	return Current().hideTyping;
}
void SetHideTyping(bool value) {
	Current().hideTyping = value;
	Save(u"hide_typing"_q, value);
}
bool HideListened() {
	return Current().hideListened;
}
void SetHideListened(bool value) {
	Current().hideListened = value;
	Save(u"hide_listened"_q, value);
}
bool HideStoryViews() {
	return Current().hideStoryViews;
}
void SetHideStoryViews(bool value) {
	Current().hideStoryViews = value;
	Save(u"hide_story_views"_q, value);
}
bool DelaySends() {
	return Current().delaySends;
}
void SetDelaySends(bool value) {
	Current().delaySends = value;
	Save(u"delay_sends"_q, value);
}

bool ShowNotice() {
	return Current().showNotice;
}
void SetShowNotice(bool value) {
	Current().showNotice = value;
	Save(u"show_notice"_q, value);
}

void PaintIcon(QPainter &p, QRectF rect, QColor color) {
	// F0 M12,2 C7.6,2 4,5.6 4,10 V22 L6.7,20 L9.3,22 L12,20 L14.7,22
	// L17.3,20 L20,22 V10 C20,5.6 16.4,2 12,2 Z, the eyes at (9, 9.6) and
	// (15, 9.6) of 1.6.
	auto hq = PainterHighQualityEnabler(p);
	const auto s = std::min(rect.width(), rect.height()) / 20.;
	const auto o = rect.center() - QPointF(12 * s, 12 * s);
	const auto at = [&](double x, double y) {
		return o + QPointF(x * s, y * s);
	};
	auto path = QPainterPath();
	path.moveTo(at(12, 2));
	path.cubicTo(at(7.6, 2), at(4, 5.6), at(4, 10));
	path.lineTo(at(4, 22));
	path.lineTo(at(6.7, 20));
	path.lineTo(at(9.3, 22));
	path.lineTo(at(12, 20));
	path.lineTo(at(14.7, 22));
	path.lineTo(at(17.3, 20));
	path.lineTo(at(20, 22));
	path.lineTo(at(20, 10));
	path.cubicTo(at(20, 5.6), at(16.4, 2), at(12, 2));
	path.closeSubpath();
	auto eyes = QPainterPath();
	eyes.addEllipse(at(9, 9.6), 1.6 * s, 1.6 * s);
	eyes.addEllipse(at(15, 9.6), 1.6 * s, 1.6 * s);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawPath(path.subtracted(eyes));
}

namespace {

void Apply(not_null<SessionController*> controller, bool enabled) {
	SetEnabled(enabled);
	controller->session().updates().updateOnline(crl::now());
	controller->showToast(enabled
		? Window::Tr(u"Режим призрака включён"_q)
		: Window::Tr(u"Режим призрака выключен"_q));
}

// Before the mode is on: what it does, "Включить" turns it on, the cancel
// (or the box closed any way) leaves it off.
void ShowEnableNotice(not_null<SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(style::ConvertScale(400));
		const auto icon = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::al_top);
		icon->resize(style::ConvertScale(44), style::ConvertScale(44));
		icon->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(icon);
			PaintIcon(p, QRectF(icon->rect()), st::windowActiveTextFg->c);
		}, icon->lifetime());
		Ui::AddSkip(box->verticalLayout());
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(Window::Tr(u"Режим призрака"_q)),
			st::boxTitle), style::al_top);
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(Window::Tr(u"Все сообщения будут отправляться отложенно: текст, стикеры и голосовые — через %1 секунд, файлы и видео — через %2 секунд."_q)
				.arg(kMessageDelay)
				.arg(kFileDelay)),
			st::boxLabel));
		Ui::AddSkip(box->verticalLayout());
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(Window::Tr(u"Используйте при стабильном подключении."_q)),
			st::boxLabel));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(Window::Tr(u"Чтобы отключить эту функцию, перейдите в Настройки → Режим призрака."_q)),
			st::boxDividerLabel));
		const auto hide = box->addRow(object_ptr<Ui::Checkbox>(
			box,
			Window::Tr(u"Больше не показывать"_q),
			false,
			st::defaultBoxCheckbox));
		box->addButton(rpl::single(Window::Tr(u"Включить"_q)), [=] {
			if (hide->checked()) {
				SetShowNotice(false);
			}
			box->closeBox();
			Apply(controller, true);
		});
		box->addButton(rpl::single(Window::Tr(u"Отмена"_q)), [=] {
			box->closeBox();
		});
	}));
}

} // namespace

void Set(not_null<SessionController*> controller, bool enabled) {
	if (Enabled() == enabled) {
		return;
	}
	if (enabled && ShowNotice()) {
		ShowEnableNotice(controller);
	} else {
		Apply(controller, enabled);
	}
}

void Toggle(not_null<SessionController*> controller) {
	Set(controller, !Enabled());
}

namespace {

void SendOffline(not_null<Main::Session*> session) {
	session->api().request(MTPaccount_UpdateStatus(
		MTP_bool(true)
	)).send();
}

} // namespace

void Attach(not_null<Main::Session*> session) {
	struct Keeper {
		std::vector<base::weak_ptr<Main::Session>> sessions;
		base::Timer timer;
		rpl::lifetime lifetime;
	};
	static auto keeper = [] {
		const auto result = new Keeper();
		result->timer.setCallback([=] {
			if (!Enabled()) {
				return;
			}
			auto &list = result->sessions;
			list.erase(ranges::remove_if(list, [](const auto &weak) {
				return !weak.get();
			}), end(list));
			for (const auto &weak : list) {
				if (const auto strong = weak.get()) {
					SendOffline(strong);
				}
			}
		});
		result->timer.callEach(10 * crl::time(1000));
		Current().changes.events(
		) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
			for (const auto &weak : result->sessions) {
				if (const auto strong = weak.get()) {
					SendOffline(strong);
				}
			}
		}, result->lifetime);
		return result;
	}();
	keeper->sessions.push_back(base::make_weak(session.get()));
	if (Enabled()) {
		SendOffline(session);
	}
}

bool BlocksRead() {
	return Enabled() && HideRead();
}
bool BlocksTyping() {
	return Enabled() && HideTyping();
}
bool BlocksListened() {
	return Enabled() && HideListened();
}
bool BlocksStoryViews() {
	return Enabled() && HideStoryViews();
}
bool DelaysNow() {
	return Enabled() && DelaySends();
}

bool IsDelay(TimeId scheduled) {
	return (scheduled > 0)
		&& (scheduled <= base::unixtime::now() + kFileDelay + 5);
}

namespace {

void CheckDelayed(not_null<History*> history, TimeId scheduled, bool last) {
	const auto session = &history->session();
	auto &list = session->scheduledMessages();
	const auto now = base::unixtime::now();
	// Still among the scheduled though its time is past?
	auto overdue = false;
	for (const auto &id : list.list(history).ids) {
		if (const auto item = list.lookupItem(id)) {
			if (item->date() > 0 && item->date() + 2 <= now) {
				overdue = true;
				break;
			}
		}
	}
	// Or published, but not in the chat?
	const auto lastItem = history->lastMessage();
	const auto missing = !lastItem || (lastItem->date() + 1 < scheduled);
	if (!overdue && !missing) {
		return;
	}
	LOG(("TG Check ghost: a delayed message is late (%1%2), asking again."
		).arg(overdue ? "still scheduled" : "not in the chat"
		).arg(last ? ", the last try" : ""));
	session->updates().getDifference();
	if (history->peer->isChannel()) {
		session->updates().requestChannelRangeDifference(history);
	}
	list.refresh(history);
}

} // namespace

void Watch(not_null<History*> history, TimeId scheduled) {
	const auto session = &history->session();
	const auto wait = std::max(0, scheduled - base::unixtime::now());
	constexpr auto kTries = std::array{ 4, 15, 45 };
	for (auto i = 0; i != int(kTries.size()); ++i) {
		const auto last = (i + 1 == int(kTries.size()));
		base::call_delayed(
			crl::time(wait + kTries[i]) * 1000,
			session,
			[=] { CheckDelayed(history, scheduled, last); });
	}
}

} // namespace Window::Ghost
