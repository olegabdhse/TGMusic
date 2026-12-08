/*
TG Check: the map of a contact's activity, see window_activity.h.
*/
#include "window/window_activity.h"

#include "apiwrap.h"
#include "api/api_updates.h"
#include "base/timer.h"
#include "base/debug_log.h"
#include "base/unixtime.h"
#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "data/data_peer_values.h"
#include "lang/lang_instance.h"
#include "main/main_session.h"
#include "settings.h"
#include "ui/layers/generic_box.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "ui/widgets/labels.h"
#include "window/window_lang.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"

#include <QtCore/QDataStream>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QLocale>
#include <QtWidgets/QApplication>

namespace Window::Activity {
namespace {

constexpr auto kKeepDays = 60;
constexpr auto kPages = 8; // 800 messages of the chat at most.
constexpr auto kPageSize = 100;
constexpr auto kMessageMinutes = 4.; // A message: a few minutes online.
constexpr auto kReplyLimit = 12 * 3600; // Longer is not an answer.

struct Interval {
	TimeId from = 0;
	TimeId till = 0;
};

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/tgcheck_activity/"_q;
}

[[nodiscard]] QString PathFor(UserId id) {
	return Folder() + QString::number(id.bare) + u".on"_q;
}

void Append(UserId id, TimeId from, TimeId till) {
	till = std::min(till, from + 12 * 3600);
	if (till <= from) {
		return;
	}
	QDir().mkpath(Folder());
	auto file = QFile(PathFor(id));
	if (file.open(QIODevice::Append)) {
		auto stream = QDataStream(&file);
		stream << qint32(from) << qint32(till);
	}
}

[[nodiscard]] std::vector<Interval> Load(UserId id) {
	auto result = std::vector<Interval>();
	auto file = QFile(PathFor(id));
	if (!file.open(QIODevice::ReadOnly)) {
		return result;
	}
	const auto oldest = base::unixtime::now() - kKeepDays * 86400;
	auto stream = QDataStream(&file);
	auto dropped = 0;
	while (!stream.atEnd()) {
		auto from = qint32();
		auto till = qint32();
		stream >> from >> till;
		if (stream.status() != QDataStream::Ok) {
			break;
		}
		if (till < oldest) {
			++dropped;
			continue;
		}
		result.push_back({ from, till });
	}
	file.close();
	// The old ones are written out of the file now and then.
	if (dropped > 200) {
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			auto out = QDataStream(&file);
			for (const auto &interval : result) {
				out << qint32(interval.from) << qint32(interval.till);
			}
		}
	}
	return result;
}

struct Watcher {
	base::flat_map<UserId, TimeId> open;
	base::flat_set<not_null<Main::Session*>> sessions;
};

[[nodiscard]] Watcher &Watch() {
	static auto result = Watcher();
	return result;
}

void Observe(not_null<UserData*> user) {
	if (!Available(user) || user->isSelf()) {
		return;
	}
	const auto now = base::unixtime::now();
	const auto lastseen = user->lastseen();
	const auto id = peerToUser(user->id);
	auto &open = Watch().open;
	if (lastseen.isOnline(now)) {
		if (!open.contains(id)) {
			open.emplace(id, now);
		}
		return;
	}
	const auto till = lastseen.onlineTill();
	const auto finish = (till > 0) ? std::min(till, now) : now;
	if (const auto i = open.find(id); i != open.end()) {
		Append(id, i->second, std::max(finish, i->second + 30));
		open.erase(i);
	} else if (till > 0 && now - till < 600) {
		// Online for a moment between the updates: a short visit.
		Append(id, till - 60, till);
	}
}

struct Stats {
	std::array<std::array<float64, 24>, 7> grid = {};
	std::vector<TimeId> replies;
	int messages = 0;
	float64 onlineHours = 0.;
	bool loading = true;
};

void AddTime(Stats &stats, TimeId from, TimeId till, float64 weight) {
	auto t = from;
	while (t < till) {
		const auto local = QDateTime::fromSecsSinceEpoch(t);
		const auto hourEnd = TimeId(local.toSecsSinceEpoch())
			+ (3600 - (local.time().minute() * 60 + local.time().second()));
		const auto next = std::min(till, hourEnd);
		const auto day = local.date().dayOfWeek() - 1;
		const auto hour = local.time().hour();
		if (day >= 0 && day < 7 && hour >= 0 && hour < 24) {
			stats.grid[day][hour] += (next - t) / 60. * weight;
		}
		t = std::max(next, t + 1);
	}
}

using Message = std::pair<TimeId, bool>; // The date, outgoing.

void LoadPage(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		int32 offset,
		int page,
		std::shared_ptr<std::vector<Message>> list,
		Fn<void()> done) {
	session->api().request(MTPmessages_GetHistory(
		peer->input(),
		MTP_int(offset),
		MTP_int(0), // offset_date
		MTP_int(0), // add_offset
		MTP_int(kPageSize),
		MTP_int(0), // max_id
		MTP_int(0), // min_id
		MTP_long(0) // hash
	)).done([=](const MTPmessages_Messages &result) {
		auto count = 0;
		auto last = int32(0);
		const auto handle = [&](const QVector<MTPMessage> &messages) {
			for (const auto &message : messages) {
				message.match([&](const MTPDmessage &data) {
					list->emplace_back(data.vdate().v, data.is_out());
					last = data.vid().v;
					++count;
				}, [&](const MTPDmessageService &data) {
					last = data.vid().v;
					++count;
				}, [&](const MTPDmessageEmpty &data) {
					last = data.vid().v;
				});
			}
		};
		result.match([&](const MTPDmessages_messagesNotModified &) {
		}, [&](const auto &data) {
			handle(data.vmessages().v);
		});
		if (count >= kPageSize && page + 1 < kPages && last > 0) {
			LoadPage(session, peer, last, page + 1, list, done);
		} else {
			done();
		}
	}).fail([=] {
		done();
	}).send();
}

[[nodiscard]] QString DurationText(TimeId seconds) {
	if (seconds < 60) {
		return Tr(u"меньше минуты"_q);
	} else if (seconds < 3600) {
		return Tr(u"%1 мин"_q).arg(seconds / 60);
	}
	const auto hours = seconds / 3600;
	const auto minutes = (seconds % 3600) / 60;
	return minutes
		? Tr(u"%1 ч %2 мин"_q).arg(hours).arg(minutes)
		: Tr(u"%1 ч"_q).arg(hours);
}

[[nodiscard]] QLocale AppLocale() {
	const auto id = Lang::GetInstance().id();
	return id.isEmpty() ? QLocale() : QLocale(id.section('-', 0, 0));
}

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

} // namespace

bool Available(not_null<UserData*> user) {
	return !user->isBot()
		&& !user->isServiceUser()
		&& !user->isInaccessible();
}

void Attach(not_null<Main::Session*> session) {
	auto &watch = Watch();
	if (watch.sessions.contains(session)) {
		return;
	}
	watch.sessions.emplace(session);
	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::OnlineStatus
	) | rpl::on_next([](const Data::PeerUpdate &update) {
		if (const auto user = update.peer->asUser()) {
			Observe(user);
		}
	}, session->lifetime());
	session->lifetime().add([=] {
		Watch().sessions.remove(session);
	});
	// Your own map: the times TGMusic is open and used (the window is
	// active, Telegram does not count you away), checked each half minute.
	// Kept here only: the ghost mode or not, nothing goes anywhere.
	const auto self = peerToUser(session->userPeerId());
	const auto last = std::make_shared<TimeId>(0);
	const auto timer = session->lifetime().make_state<base::Timer>([=] {
		const auto now = base::unixtime::now();
		const auto used = (QApplication::activeWindow() != nullptr)
			&& !session->updates().isIdle();
		auto &open = Watch().open;
		const auto i = open.find(self);
		if (used) {
			if (i == open.end()) {
				open.emplace(self, now);
			}
			*last = now;
		} else if (i != open.end()) {
			Append(self, i->second, std::max(*last + 30, i->second + 30));
			open.erase(i);
		}
	});
	timer->callEach(30 * 1000);
	static const auto quit = [] {
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
			// The ones online now: kept up to the quit.
			const auto now = base::unixtime::now();
			for (const auto &[id, from] : Watch().open) {
				Append(id, from, std::max(now, from + 30));
			}
			Watch().open.clear();
		});
		return true;
	}();
	(void)quit;
}

void ShowBox(
		not_null<SessionController*> controller,
		not_null<UserData*> user) {
	const auto session = &controller->session();
	const auto id = peerToUser(user->id);
	const auto stats = std::make_shared<Stats>();
	const auto now = base::unixtime::now();
	auto intervals = Load(id);
	if (const auto i = Watch().open.find(id); i != end(Watch().open)) {
		intervals.push_back({ i->second, now });
	}
	for (const auto &interval : intervals) {
		AddTime(*stats, interval.from, interval.till, 1.);
		stats->onlineHours += (interval.till - interval.from) / 3600.;
	}
	const auto hidden = user->lastseen().isHidden();

	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(Px(480));
		box->setTitle(rpl::single(Tr(u"Карта активности"_q)));
		// The name and when the contact was online last (Telegram's own
		// words, in the language of the app).
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(user->name()
				+ u" · "_q
				+ Data::OnlineText(user, base::unixtime::now())),
			st::boxDividerLabel));
		const auto map = box->addRow(object_ptr<Ui::RpWidget>(box));
		map->resize(Px(420), Px(7 * 24 + 26));
		const auto summary = std::make_shared<rpl::variable<QString>>(
			Tr(u"Загрузка…"_q));
		Ui::AddSkip(box->verticalLayout());
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			summary->value(),
			st::boxLabel));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(hidden
				? Tr(u"Время захода скрыто: карта строится по сообщениям."_q)
				: Tr(u"Время в сети запоминается, пока TGMusic открыт; карта точнее со временем."_q)),
			st::boxDividerLabel));
		box->addButton(rpl::single(Tr(u"Закрыть"_q)), [=] {
			box->closeBox();
		});

		// While the messages load: a soft wave over empty cells.
		const auto shimmer = map->lifetime().make_state<Ui::Animations::Basic>([=] {
			map->update();
		});
		shimmer->start();
		map->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(map);
			auto hq = PainterHighQualityEnabler(p);
			const auto labelWidth = Px(30);
			const auto top = Px(4);
			const auto cellW = (map->width() - labelWidth) / 24.;
			const auto cellH = double(Px(24));
			auto max = 0.;
			for (const auto &row : stats->grid) {
				for (const auto value : row) {
					max = std::max(max, value);
				}
			}
			const auto locale = AppLocale();
			p.setFont(st::normalFont->f);
			for (auto day = 0; day != 7; ++day) {
				const auto y = top + day * cellH;
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRectF(0, y, labelWidth - Px(4), cellH),
					Qt::AlignLeft | Qt::AlignVCenter,
					locale.dayName(day + 1, QLocale::ShortFormat));
				for (auto hour = 0; hour != 24; ++hour) {
					if (stats->loading) {
						const auto phase = crl::now() / 450. - hour * 0.25 - day * 0.15;
						auto color = st::windowBgOver->c;
						color.setAlphaF(0.45 + 0.4 * (0.5 + 0.5 * std::sin(phase)));
						p.setPen(Qt::NoPen);
						p.setBrush(color);
						p.drawRoundedRect(
							QRectF(labelWidth + hour * cellW + 1.5, y + 1.5, cellW - 3., cellH - 3.),
							Px(3),
							Px(3));
						continue;
					}
					const auto value = stats->grid[day][hour];
					const auto k = (max > 0.) ? std::sqrt(value / max) : 0.;
					const auto cell = QRectF(
						labelWidth + hour * cellW + 1.5,
						y + 1.5,
						cellW - 3.,
						cellH - 3.);
					auto color = st::windowActiveTextFg->c;
					if (k > 0.02) {
						color.setAlphaF(0.12 + 0.88 * k);
					} else {
						color = st::windowBgOver->c;
					}
					p.setPen(Qt::NoPen);
					p.setBrush(color);
					p.drawRoundedRect(cell, Px(3), Px(3));
				}
			}
			if (stats->loading) {
				p.setPen(st::windowBoldFg);
				p.setFont(st::semiboldFont->f);
				p.drawText(
					QRectF(labelWidth, top, map->width() - labelWidth, 7 * cellH),
					Qt::AlignCenter,
					Tr(u"Загрузка…"_q));
				p.setFont(st::normalFont->f);
			}
			p.setPen(st::windowSubTextFg);
			for (auto hour = 0; hour <= 24; hour += 6) {
				const auto x = labelWidth + hour * cellW;
				// The last one ends at the edge of the map (it was cut).
				const auto last = (hour == 24);
				const auto right = std::min(double(x), double(map->width()));
				p.drawText(
					(last
						? QRectF(right - Px(40), top + 7 * cellH + Px(2), Px(40), Px(18))
						: QRectF(x - Px(20), top + 7 * cellH + Px(2), Px(40), Px(18))),
					(last ? Qt::AlignRight : Qt::AlignHCenter) | Qt::AlignVCenter,
					QString::number(hour % 24) + u":00"_q);
			}
		}, map->lifetime());

		const auto list = std::make_shared<std::vector<Message>>();
		const auto finish = crl::guard(map, [=] {
			// The messages of the contact: a few minutes online each; the
			// time from your message to the first answer after it.
			auto ordered = *list;
			ranges::sort(ordered, ranges::less(), &Message::first);
			auto lastOut = TimeId(0);
			for (const auto &[date, out] : ordered) {
				if (out) {
					if (!lastOut) {
						lastOut = date;
					}
					continue;
				}
				++stats->messages;
				AddTime(
					*stats,
					date - TimeId(kMessageMinutes * 30),
					date + TimeId(kMessageMinutes * 30),
					1.);
				if (lastOut && date - lastOut < kReplyLimit) {
					stats->replies.push_back(date - lastOut);
				}
				lastOut = 0;
			}
			stats->loading = false;
			shimmer->stop();

			auto lines = QStringList();
			auto total = 0.;
			auto byHour = std::array<float64, 24>();
			for (const auto &row : stats->grid) {
				for (auto hour = 0; hour != 24; ++hour) {
					byHour[hour] += row[hour];
					total += row[hour];
				}
			}
			if (total < 30.) {
				lines.push_back(Tr(u"Пока мало данных."_q));
			} else {
				// The best three hours in a row.
				auto best = 0;
				auto bestSum = -1.;
				for (auto hour = 0; hour != 24; ++hour) {
					const auto sum = byHour[hour]
						+ byHour[(hour + 1) % 24]
						+ byHour[(hour + 2) % 24];
					if (sum > bestSum) {
						bestSum = sum;
						best = hour;
					}
				}
				lines.push_back(Tr(u"Чаще всего в сети: %1"_q).arg(
					u"%1:00–%2:00"_q.arg(best).arg((best + 3) % 24)));
			}
			*summary = lines.join('\n');
			map->update();
		});
		if (user->isSelf()) {
			finish(); // Your own: the times online only.
		} else {
			LoadPage(session, user, 0, 0, list, finish);
		}
	}));
}

} // namespace Window::Activity
