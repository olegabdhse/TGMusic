/*
TG Check: the music cast to another device, see window_cast.h and
notes/cast-protocol.md (the same protocol as the Android app: the fields,
the prefix and the behavior must stay the same in both).
*/
#include "window/window_cast.h"

#include "window/window_music.h"
#include "window/window_music_covers.h"
#include "window/window_lang.h"
#include "window/window_connection.h"
#include "window/window_session_controller.h"
#include "window/window_controller.h"
#include "window/notifications_manager.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "media/media_common.h"
#include "mainwindow.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/random.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_saved_music.h"
#include "data/data_media_types.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "mtproto/facade.h"
#include "mtproto/mtp_instance.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "settings.h"
#include "ui/effects/animations.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/widgets/labels.h"
#include "styles/style_basic.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSettings>
#include <QtCore/QSysInfo>
#include <QtWidgets/QApplication>

namespace Window::Cast {
namespace {

using Type = AudioMsgId::Type;

constexpr auto kVersion = 1;
constexpr auto kMaxLength = 4096;
constexpr auto kScheduleDays = 300;
constexpr auto kDeleteDelay = crl::time(20000);
constexpr auto kMaxSkew = 60; // Seconds between "at" and now.
constexpr auto kSearchSpinner = crl::time(2000);
constexpr auto kSearchEmpty = crl::time(3000);
constexpr auto kFirstStateWait = crl::time(12000);
constexpr auto kAnswerTimeout = crl::time(60000);
constexpr auto kPromptTimeout = crl::time(60000);
constexpr auto kHeartbeat = crl::time(60000);
constexpr auto kHeartbeatPlaying = crl::time(30000);
constexpr auto kMaxLag = 60000LL; // Milliseconds of "atms" trusted.
constexpr auto kHostLost = crl::time(150000);
constexpr auto kStateDelay = crl::time(700);
constexpr auto kStateGap = crl::time(5000);
constexpr auto kRetryDelay = crl::time(3000);
constexpr auto kPingBefore = crl::time(20000); // "who" before the link is lost.
constexpr auto kLocalPlayGrace = crl::time(2500);
constexpr auto kResolveTimeout = crl::time(15000);
constexpr auto kSeenLimit = 1000;
constexpr auto kLockTimeout = crl::time(8000);
constexpr auto kLockSettle = crl::time(3000);
// v2.0: the longest a chosen song is shown as starting on the host.
constexpr auto kStartingMax = crl::time(30000);
// v2.0: the longest a choice waits for the host to get it at all.
constexpr auto kChoiceAckMax = crl::time(12000);
// v1.7: a cmd / fy goes again until the state of the host acks it.
constexpr auto kResendDelay = crl::time(4000);
constexpr auto kResendFor = crl::time(60000);
constexpr auto kStuckSend = crl::time(15000);
constexpr auto kChannelShift = 1000000000000LL;

[[nodiscard]] QString Prefix() {
	return u"TGMCAST1 "_q;
}

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QFont FontOf(const style::font &base, int px) {
	auto result = base->f;
	result.setPixelSize(Px(px));
	return result;
}

[[nodiscard]] QString SettingsPath() {
	return cWorkingDir() + u"tdata/tgcheck_cast.ini"_q;
}

// The id of this install (8 hex chars, made once) and its name.
struct Identity {
	QString id;
	QString name;
};

[[nodiscard]] const Identity &Self() {
	static const auto result = [] {
		auto settings = QSettings(SettingsPath(), QSettings::IniFormat);
		auto id = settings.value(u"id"_q).toString();
		const auto valid = (id.size() == 8)
			&& ranges::all_of(id, [](QChar c) {
				return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
			});
		if (!valid) {
			id = u"%1"_q.arg(
				QRandomGenerator::system()->generate(),
				8,
				16,
				QChar('0')).toLower().right(8);
			settings.setValue(u"id"_q, id);
		}
		auto host = QSysInfo::machineHostName().trimmed();
		if (host.isEmpty()) {
			host = u"Windows"_q;
		}
		return Identity{ id, u"ПК · "_q + host };
	}();
	return result;
}

// "s" grows over the restarts too: the receivers drop a (from, s) seen.
[[nodiscard]] qint64 NextSequence() {
	auto settings = QSettings(SettingsPath(), QSettings::IniFormat);
	const auto result = settings.value(u"seq"_q, 0).toLongLong() + 1;
	settings.setValue(u"seq"_q, result);
	return result;
}

[[nodiscard]] rpl::event_stream<> &ChangesStream() {
	static auto result = rpl::event_stream<>();
	return result;
}

// The text of a command when the message is one (Saved Messages, the
// prefix), else a null string.
[[nodiscard]] QString CommandText(
		not_null<Main::Session*> session,
		const MTPMessage &message) {
	auto result = QString();
	message.match([&](const MTPDmessage &data) {
		if (peerFromMTP(data.vpeer_id()) != session->userPeerId()) {
			return;
		}
		const auto text = qs(data.vmessage());
		if (text.startsWith(Prefix())) {
			result = text.mid(Prefix().size());
		}
	}, [](const auto &) {});
	return result;
}

[[nodiscard]] MsgId SentId(const MTPUpdates &result) {
	auto id = MsgId();
	const auto scan = [&](const MTPVector<MTPUpdate> &updates) {
		for (const auto &update : updates.v) {
			update.match([&](const MTPDupdateNewScheduledMessage &data) {
				data.vmessage().match([&](const MTPDmessage &message) {
					id = message.vid().v;
				}, [](const auto &) {});
			}, [](const auto &) {});
		}
		if (id) {
			return;
		}
		for (const auto &update : updates.v) {
			update.match([&](const MTPDupdateMessageID &data) {
				id = data.vid().v;
			}, [](const auto &) {});
		}
	};
	result.match([&](const MTPDupdates &data) {
		scan(data.vupdates());
	}, [&](const MTPDupdatesCombined &data) {
		scan(data.vupdates());
	}, [](const auto &) {});
	return id;
}

// The song object of the protocol.
[[nodiscard]] QJsonObject SongToJson(
		not_null<Main::Session*> session,
		const MusicCastSong &song) {
	auto result = QJsonObject();
	const auto peerId = song.id.peer;
	if (song.id && IsServerMsgId(song.id.msg)) {
		auto c = qint64(0);
		auto hash = uint64(0);
		if (const auto userId = peerToUser(peerId)) {
			c = qint64(userId.bare);
			if (const auto user = session->data().userLoaded(userId)) {
				hash = user->accessHash();
			}
		} else if (const auto chatId = peerToChat(peerId)) {
			c = -qint64(chatId.bare);
		} else if (const auto channelId = peerToChannel(peerId)) {
			c = -(kChannelShift + qint64(channelId.bare));
			if (const auto channel = session->data().channelLoaded(channelId)) {
				hash = channel->accessHash();
			}
		}
		if (c) {
			result.insert(u"c"_q, QJsonValue(c));
			result.insert(u"m"_q, QJsonValue(qint64(song.id.msg.bare)));
			result.insert(u"h"_q, QString::number(hash));
		}
	}
	result.insert(u"a"_q, song.performer);
	result.insert(u"ti"_q, song.title);
	result.insert(u"d"_q, song.duration);
	return result;
}

[[nodiscard]] QJsonArray QueueToJson(
		not_null<Main::Session*> session,
		const std::vector<MusicCastSong> &queue) {
	auto result = QJsonArray();
	for (const auto &song : queue) {
		result.append(SongToJson(session, song));
	}
	return result;
}

// A song of a received queue, before its message is fetched.
struct IncomingSong {
	PeerId peer = 0;
	MsgId msg = 0;
	uint64 hash = 0;
	QString performer;
	QString title;
	int duration = 0;
	QString cover; // v2.0: the address of the cover the host shows.
};

[[nodiscard]] PeerId PeerFromDialogId(qint64 c) {
	if (c > 0) {
		return peerFromUser(UserId(BareId(c)));
	} else if (c <= -kChannelShift) {
		return peerFromChannel(ChannelId(BareId(-c - kChannelShift)));
	} else if (c < 0) {
		return peerFromChat(ChatId(BareId(-c)));
	}
	return PeerId();
}

// The value of a seek / like: "val" since v2.0. "v" is the version of the
// protocol: a value put there was overwritten by it (or dropped the
// command as one of an old version).
[[nodiscard]] double CommandValue(const QJsonObject &c) {
	return c.contains(u"val"_q)
		? c.value(u"val"_q).toDouble()
		: c.value(u"v"_q).toDouble();
}

[[nodiscard]] IncomingSong SongFromJson(const QJsonObject &song) {
	auto result = IncomingSong();
	const auto c = qint64(song.value(u"c"_q).toDouble());
	const auto m = qint64(song.value(u"m"_q).toDouble());
	if (c && m > 0) {
		result.peer = PeerFromDialogId(c);
		result.msg = MsgId(m);
		const auto h = song.value(u"h"_q);
		result.hash = h.isString()
			? h.toString().toULongLong()
			: uint64(h.toDouble());
	}
	result.performer = song.value(u"a"_q).toString();
	result.title = song.value(u"ti"_q).toString();
	result.duration = int(song.value(u"d"_q).toDouble());
	const auto cover = song.value(u"cv"_q).toString();
	if (cover.startsWith(u"https://"_q)) {
		result.cover = cover;
	}
	return result;
}

[[nodiscard]] std::vector<IncomingSong> QueueFromJson(const QJsonArray &q) {
	auto result = std::vector<IncomingSong>();
	result.reserve(q.size());
	for (const auto &value : q) {
		result.push_back(SongFromJson(value.toObject()));
	}
	return result;
}

[[nodiscard]] QString SongLine(const QJsonObject &song) {
	const auto performer = song.value(u"a"_q).toString();
	const auto title = song.value(u"ti"_q).toString();
	return (performer.isEmpty() || title.isEmpty())
		? (performer + title)
		: (performer + u" — "_q + title);
}

// The key of a song of a queue: its message, else its names.
[[nodiscard]] QString SongKey(const QJsonObject &song) {
	const auto m = qint64(song.value(u"m"_q).toDouble());
	if (m > 0) {
		return QString::number(qint64(song.value(u"c"_q).toDouble()))
			+ ':'
			+ QString::number(m);
	}
	return song.value(u"a"_q).toString().toLower()
		+ '|'
		+ song.value(u"ti"_q).toString().toLower();
}

// A song of the host for the players: with its message id when the
// message is loaded here (the cover is the song's own thumbnail then).
[[nodiscard]] MusicCastSong SongForPlayer(
		not_null<Main::Session*> session,
		const QJsonObject &json) {
	const auto song = SongFromJson(json);
	const auto loaded = song.peer
		&& song.msg
		&& session->data().message(song.peer, song.msg);
	return MusicCastSong{
		.id = loaded ? FullMsgId(song.peer, song.msg) : FullMsgId(),
		.performer = song.performer,
		.title = song.title,
		.duration = song.duration,
		.cover = song.cover,
	};
}

// Short lines of the cast in log.txt.
void CastLog(const QString &text) {
	LOG(("TG Cast: %1").arg(text));
}

// v1.5 "qk": a short key of the queue as it was sent.
[[nodiscard]] QString QueueKey(const QJsonArray &queue) {
	const auto bytes = QJsonDocument(queue).toJson(QJsonDocument::Compact);
	return QString::fromLatin1(QCryptographicHash::hash(
		bytes,
		QCryptographicHash::Md5).toHex().left(8));
}

// v1.6 "fyk": the key of a "For you" list by its songs' names, the same
// in both apps: MD5 of the lines lower(a) + "|" + lower(ti) joined by a
// line feed, the first 8 hex digits.
[[nodiscard]] QString ForYouKey(const QJsonArray &list) {
	auto lines = QStringList();
	for (const auto &value : list) {
		const auto song = value.toObject();
		lines.push_back(song.value(u"a"_q).toString().toLower()
			+ QChar('|')
			+ song.value(u"ti"_q).toString().toLower());
	}
	return QString::fromLatin1(QCryptographicHash::hash(
		lines.join(QChar(0x0A)).toUtf8(),
		QCryptographicHash::Md5).toHex().left(8));
}

// FLOOD_WAIT_X: X seconds, else 0.
[[nodiscard]] int FloodWait(const QString &type) {
	const auto prefix = u"FLOOD_WAIT_"_q;
	return type.startsWith(prefix) ? type.mid(prefix.size()).toInt() : 0;
}

// The unix time of the server in milliseconds (the clock of this computer
// moved by the whole seconds the server's time differs from it).
[[nodiscard]] qint64 SyncedMs() {
	const auto local = QDateTime::currentMSecsSinceEpoch();
	const auto shift = qint64(base::unixtime::now()) - (local / 1000);
	return local + shift * 1000;
}

// The cover as the music page finds it for a track: the thumbnail of the
// song's document, else the album cover by performer and title.
[[nodiscard]] QImage SongCover(
		not_null<Main::Session*> session,
		const MusicCastSong &song) {
	if (song.id) {
		if (const auto item = session->data().message(song.id)) {
			const auto media = item->media();
			if (const auto document = media ? media->document() : nullptr) {
				return MusicCovers::Get(document, song.id);
			}
		}
	}
	if (const auto cached = MusicCovers::Cached(song.performer, song.title)
		; !cached.isNull()) {
		return cached;
	}
	// v2.0: the host told the cover it shows: the same picture here, not
	// a search of our own that may find another one (or none).
	if (!song.cover.isEmpty()) {
		const auto image = MusicCovers::GetByUrl(song.cover);
		if (!image.isNull()) {
			MusicCovers::Remember(song.performer, song.title, image);
		}
		return image;
	}
	return MusicCovers::GetByName(song.performer, song.title);
}

[[nodiscard]] QString TimeText(double seconds) {
	const auto value = std::max(int(seconds), 0);
	return u"%1:%2"_q.arg(value / 60).arg(value % 60, 2, 10, QChar('0'));
}

void PaintSkip(QPainter &p, QRectF rect, bool forward, QColor color) {
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	const auto c = rect.center();
	const auto u = rect.width() / 5.;
	const auto dir = forward ? 1. : -1.;
	auto path = QPainterPath();
	path.moveTo(c + QPointF(-u * 0.8 * dir, -u));
	path.lineTo(c + QPointF(u * 0.6 * dir, 0));
	path.lineTo(c + QPointF(-u * 0.8 * dir, u));
	path.closeSubpath();
	p.drawPath(path);
	p.drawRect(QRectF(
		c.x() + (forward ? u * 0.6 : -u * 0.9),
		c.y() - u,
		u * 0.3,
		2 * u));
}

void PaintPlay(QPainter &p, QRectF rect, bool playing, bool over) {
	p.setPen(Qt::NoPen);
	p.setBrush(over ? st::activeButtonBgOver : st::activeButtonBg);
	p.drawEllipse(rect);
	p.setBrush(st::activeButtonFg);
	const auto c = rect.center();
	const auto u = rect.width() / 5.;
	if (playing) {
		p.drawRoundedRect(QRectF(c.x() - u * 0.8, c.y() - u, u * 0.55, 2 * u), 2, 2);
		p.drawRoundedRect(QRectF(c.x() + u * 0.25, c.y() - u, u * 0.55, 2 * u), 2, 2);
	} else {
		auto path = QPainterPath();
		path.moveTo(c + QPointF(-u * 0.5, -u));
		path.lineTo(c + QPointF(u, 0));
		path.lineTo(c + QPointF(-u * 0.5, u));
		path.closeSubpath();
		p.drawPath(path);
	}
}

// A computer or a phone, for the rows of the devices.
void PaintDeviceIcon(QPainter &p, QRectF rect, bool phone, QColor color) {
	auto pen = QPen(color, Px(2));
	pen.setJoinStyle(Qt::RoundJoin);
	pen.setCapStyle(Qt::RoundCap);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	const auto c = rect.center();
	const auto u = rect.width() / 24.;
	if (phone) {
		p.drawRoundedRect(QRectF(c.x() - 6 * u, c.y() - 10 * u, 12 * u, 20 * u), 2.5 * u, 2.5 * u);
		p.drawLine(c + QPointF(-1.5 * u, 7 * u), c + QPointF(1.5 * u, 7 * u));
	} else {
		p.drawRoundedRect(QRectF(c.x() - 10 * u, c.y() - 8 * u, 20 * u, 13 * u), 2 * u, 2 * u);
		p.drawLine(c + QPointF(-4 * u, 9 * u), c + QPointF(4 * u, 9 * u));
		p.drawLine(c + QPointF(0, 5 * u), c + QPointF(0, 9 * u));
	}
}

class Manager;

// v3: the place in the relay of this device, the same for all accounts.
qint64 RelayAfter = -1;

// The devices that answered "here": the rows of the sheet.
class DevicesList final : public Ui::RpWidget {
public:
	DevicesList(QWidget *parent, not_null<Manager*> manager);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	void refresh();

	const not_null<Manager*> _manager;
	Ui::Animations::Basic _spin;
	QPoint _mouse = QPoint(-1, -1);
	std::vector<std::pair<QRect, QString>> _rows;

};

// The remote: the song playing on the other device, its buttons and its
// queue.
class RemotePanel final : public Ui::RpWidget {
public:
	RemotePanel(QWidget *parent, not_null<Manager*> manager);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;

private:
	struct Hit {
		QRect rect;
		Fn<void()> callback;
	};
	void refresh();

	const not_null<Manager*> _manager;
	base::Timer _timer;
	QPoint _mouse = QPoint(-1, -1);
	std::vector<Hit> _hits;
	// The queue scrolls inside its own place, the box keeps its height.
	QRect _listRect;
	int _listScroll = 0;
	int _listIndex = -1;

};

class Manager final : public base::has_weak_ptr {
public:
	explicit Manager(not_null<Main::Session*> session);

	struct Device {
		QString id;
		QString name;
		QString platform;
		QJsonObject now; // Empty: nothing plays there.
		bool playing = false;
	};
	struct Remote {
		QJsonArray queue;
		int index = -1;
		double position = 0.;
		double duration = 0.;
		bool playing = false;
		TimeId at = 0;
		TimeId receivedAt = 0;
		crl::time received = 0;
		qint64 atMs = 0; // v1.2: when the state was made, precisely.
		qint64 receivedMs = 0;
		bool liked = false;
		double volume = -1.; // v2.1: the host's volume of the songs.
		// v1.5: the song shown ("now" of the state), the key of the queue
		// held here, the order of the states.
		QJsonObject now;
		bool hasNow = false;
		QString queueKey;
		bool queueOk = true;
		qint64 lastSequence = -1;
		crl::time syncAt = 0;
		// v2.0: the host fetches the song (its "buf"), the last "ack".
		bool buffering = false;
		qint64 ack = 0;
	};

	void received(const QString &json);
	void dropLeftover(MsgId id);

	[[nodiscard]] Mode mode() const {
		return _mode;
	}
	[[nodiscard]] QString linkedName() const {
		return _linkName;
	}
	[[nodiscard]] const std::vector<Device> &devices() const {
		return _devices;
	}
	[[nodiscard]] crl::time searchElapsed() const {
		return crl::now() - _searchStarted;
	}
	[[nodiscard]] QString waitingName() const {
		return _pending ? _pending->name : QString();
	}
	[[nodiscard]] const Remote &remote() const {
		return _remote;
	}
	[[nodiscard]] double remotePosition() const;
	[[nodiscard]] rpl::producer<> updates() const {
		return _updates.events();
	}

	void openSheet();
	void castTo(const QString &id);
	void command(const QString &c, double value = 0.);
	void like(bool liked);
	void volume(double value);
	void sendVolume();
	void load(QJsonArray queue, int index);
	[[nodiscard]] not_null<Main::Session*> session() const {
		return _session;
	}
	[[nodiscard]] bool locked() const {
		return _lock.has_value();
	}
	[[nodiscard]] RemoteState remoteState() const;
	[[nodiscard]] std::vector<MusicCastSong> hostForYou() const;
	void take();
	void disconnect();

private:
	struct Pending {
		QString id;
		QString name;
		QJsonArray queue;
		int index = 0;
		double position = 0.;
		double duration = 0.;
		bool playing = false;
		QJsonArray forYou;
	};
	struct Prompt {
		QString from;
		QString name;
		QJsonObject command;
	};

	[[nodiscard]] SessionController *window() const;
	void toast(const QString &text);
	void changed();

	// Returns the queue and index as they were sent (cut to fit).
	// done(ok, seconds to wait before a retry).
	std::pair<QJsonArray, int> send(
		QJsonObject command,
		Fn<void(bool, int)> done = nullptr);
	void cleanupScheduled();
	void deleteSent(MsgId id);
	// v1.9: the relay of our server (see cast-protocol.md).
	void sendViaTelegram(
		QString text,
		QString what,
		qint64 sequence,
		Fn<void(bool, int)> done);
	void relaySend(
		QString json,
		QString what,
		qint64 sequence,
		Fn<void(bool, int)> done);
	void relayPoll();
	// v3.1: the WebSocket of the cast (the poll only while it cannot open).
	void socketStart();
	void socketMessage(const QJsonObject &o);
	std::unique_ptr<CastSocket> _socket;
	crl::time _socketRetryAt = 0;
	int _socketKey = 0;
	base::flat_map<int, Fn<void(bool, int)>> _socketAcks;
	[[nodiscard]] bool relayUsable() const;
	crl::time _relayOkAt = 0;
	crl::time _relayBackoff = 2000;
	bool _relayBound = true;
	bool _relayWasOk = false;
	base::flat_set<QString> _relayOnline;
	base::Timer _relayTimer;
	// v1.7: a cmd / fy kept until acked (sent again after 4, 8, 16, 30 s; 60 s).
	qint64 sendAcked(QJsonObject command);
	void resendPending();
	void acked(const QJsonObject &state);
	// v1.7: the host, a cmd / fy / cast of the remote applied: false
	// when it is older than one applied already (a late copy).
	[[nodiscard]] bool applyAck(const QJsonObject &c);
	// v1.7: the commands missed while offline, from the scheduled list.
	void catchUp(const QString &reason);
	void checkConnection();

	void handleWho(const QString &from);
	void handleHere(const QString &from, const QJsonObject &c);
	void handleCast(const QString &from, const QJsonObject &c);
	void handleAccept(const QString &from, const QJsonObject &c);
	void handleDecline(const QString &from);
	void handleState(const QString &from, const QJsonObject &c);
	void handleCommand(const QString &from, const QJsonObject &c);
	void handleBye(const QString &from, const QJsonObject &c);
	void handleForYou(const QString &from, const QJsonObject &c);
	[[nodiscard]] QJsonArray ownForYou() const;
	void sendForYou(bool force = false);

	void acceptPrompt();
	void declinePrompt();
	void playReceived(
		const QJsonArray &q,
		int index,
		double position,
		bool play,
		bool beforeIsHistory);
	bool notify(const QString &title, const QString &text);
	void loadStarted(const Media::Player::TrackState &state);
	void closePrompt();

	void startLink(Mode mode, const QString &id, const QString &name);
	void endLink(const QString &reason = QString());
	void sendBye(bool take);

	void scheduleState();
	void sendState();
	void checkHost();
	void watchPlayer();

	void resolve(
		std::vector<IncomingSong> songs,
		Fn<void(std::vector<MusicCastSong>)> done);

	void showDevicesSheet();
	void showRemoteSheet();
	void showHostSheet();
	void closeSheet();

	const not_null<Main::Session*> _session;

	Mode _mode = Mode::None;
	QString _linkId;
	QString _linkName;
	crl::time _lastHeard = 0;

	base::flat_set<QString> _seen;
	std::deque<QString> _seenOrder;

	std::vector<Device> _devices;
	crl::time _searchStarted = 0;
	std::optional<Pending> _pending;
	base::Timer _pendingTimer;

	std::optional<Prompt> _prompt;
	QPointer<Ui::GenericBox> _promptBox;
	base::Timer _promptTimer;

	QPointer<Ui::GenericBox> _sheet;
	Mode _sheetMode = Mode::None;

	// The host.
	QJsonArray _lastSentQueue;
	QString _lastSentQueueKey; // v1.5 "qk" of the queue the remote has.
	QJsonArray _lastSentForYou; // The remote: its "For you" as sent.
	QJsonArray _hostForYou; // The host: the "For you" of the remote.
	QString _recordedKey; // The remote: the last song put to history.
	base::Timer _forYouTimer; // The remote: "fy" after the list settles.
	crl::time _forYouResentAt = 0;
	int _sentOffset = 0;
	base::Timer _stateTimer;
	base::Timer _heartbeat;
	DocumentData *_hostDocument = nullptr;
	bool _hostPlaying = false;
	crl::time _hostPosition = 0;
	crl::time _hostPositionAt = 0;

	// The remote.
	Remote _remote;
	base::Timer _watchdog;
	crl::time _remoteSince = 0;
	bool _localPlaying = false;

	// A command of the remote waiting for the state that shows it done.
	struct Lock {
		QString command;
		crl::time sent = 0;
		int index = -1;
		QString key;
		double position = 0.;
		bool playing = false;
		// v2.0: the "s" of the command; another song chosen (load, jump,
		// next, previous): shown here at once, starting until it plays.
		qint64 seq = 0;
		bool move = false;
	};
	void showChosen(int index);
	qint64 _likeSeq = 0;
	// v2.1: the volume line of the remote: one "vol" in 200 ms while it
	// moves, the last value always.
	qint64 _volumeSeq = 0;
	double _volumePending = -1.;
	base::Timer _volumeTimer;
	bool _applyingVolume = false;
	qint64 _repeatSeq = 0;
	bool _applyingRepeat = false;
	// v2.0: what the host showed before the choice, and its last state
	// kept out meanwhile: the choice not applied there (the command lost,
	// the device asleep), all of it comes back, nothing "plays" here.
	std::optional<Remote> _beforeChosen;
	QJsonObject _skippedState;
	void lockFor(const QString &command, double value);
	void checkLock();
	void unlock();
	[[nodiscard]] QString currentKey() const;
	[[nodiscard]] QJsonObject currentSong() const;
	void prefetch(const QJsonArray &queue);
	std::optional<Lock> _lock;
	base::Timer _lockTimer;
	base::flat_set<QString> _prefetched;

	base::flat_set<MsgId> _leftovers;
	base::Timer _leftoversTimer;
	bool _cleaning = false;

	// The host: one state on the way at a time, the latest one; a failed
	// one is sent again (after the wait of FLOOD_WAIT, else 3 s).
	bool _stateInFlight = false;
	bool _stateDirty = false;
	base::Timer _stateRetry;
	// v1.8: Telegram limits the messages of the account (shared by all the
	// devices): FLOOD_WAIT_X stops every send for X s, a state goes at most
	// once in kStateGap, the sent ones are deleted together.
	crl::time _floodUntil = 0;
	crl::time _lastStateAt = 0;
	std::vector<MsgId> _toDelete;
	base::Timer _deleteTimer;
	// The remote: "who" sent before the link is given up.
	bool _pinged = false;

	// v1.7.
	struct Outgoing {
		QJsonObject command;
		qint64 sequence = 0;
		QString what;
		crl::time first = 0;
		crl::time last = 0;
		int sends = 1;
	};
	std::vector<Outgoing> _outgoing; // The remote: waiting for an ack.
	base::Timer _resendTimer;
	qint64 _ackIn = 0; // The host: the highest s applied of the remote.
	int _stateSendId = 0; // The host: the state on the way.
	base::Timer _stuckTimer;
	base::Timer _connectionTimer;
	bool _wasConnected = true;
	bool _catchingUp = false;

	rpl::event_stream<> _updates;
	rpl::lifetime _lifetime;

};

Manager::Manager(not_null<Main::Session*> session)
: _session(session)
, _pendingTimer([=] {
	if (const auto pending = base::take(_pending)) {
		toast(Tr(u"Нет ответа от %1"_q).arg(pending->name));
		changed();
	}
})
, _promptTimer([=] { declinePrompt(); })
, _stateTimer([=] { sendState(); })
, _heartbeat([=] { sendState(); })
, _watchdog([=] { checkHost(); })
, _lockTimer([=] {
	// v2.0: a choice got there (acked) and its song loads: up to 30 s;
	// not got there in 12 s: back to what the host shows.
	if (_lock
		&& _lock->move
		&& _lock->seq > 0
		&& _remote.ack >= _lock->seq) {
		const auto left = kStartingMax - (crl::now() - _lock->sent);
		if (left > 0) {
			_lockTimer.callOnce(left);
			return;
		}
	}
	unlock();
})
, _leftoversTimer([=] {
	auto ids = QVector<MTPint>();
	for (const auto &id : base::take(_leftovers)) {
		ids.push_back(MTP_int(int(id.bare)));
	}
	if (!ids.isEmpty()) {
		CastLog(u"delete %1 leftovers"_q.arg(ids.size()));
	}
	if (!ids.isEmpty()) {
		_session->api().request(MTPmessages_DeleteScheduledMessages(
			MTP_inputPeerSelf(),
			MTP_vector<MTPint>(ids)
		)).send();
	}
}) {
	_stateRetry.setCallback([=] { sendState(); });
	_relayTimer.setCallback([=] { relayPoll(); });
	if (CastRelayAvailable()) {
		relayPoll();
	}
	_resendTimer.setCallback([=] { resendPending(); });
	_deleteTimer.setCallback([=] {
		auto ids = QVector<MTPint>();
		for (const auto id : base::take(_toDelete)) {
			ids.push_back(MTP_int(int(id.bare)));
		}
		if (ids.isEmpty()) {
			return;
		}
		_session->api().request(MTPmessages_DeleteScheduledMessages(
			MTP_inputPeerSelf(),
			MTP_vector<MTPint>(ids)
		)).fail([=](const MTP::Error &error) {
			CastLog(u"delete %1 failed: %2"_q
				.arg(ids.size())
				.arg(error.type()));
		}).send();
	});
	_stuckTimer.setCallback([=] {
		if (_mode == Mode::Host && _stateInFlight) {
			// v1.7: no answer in 15 s: failed, the latest state again.
			CastLog(u"stuck send: state again"_q);
			++_stateSendId;
			_stateInFlight = false;
			_stateDirty = false;
			sendState();
		}
	});
	_connectionTimer.setCallback([=] { checkConnection(); });
	Core::App().appDeactivatedValue(
	) | rpl::skip(1) | rpl::on_next([=](bool deactivated) {
		if (!deactivated && _mode != Mode::None) {
			catchUp(u"foreground"_q);
		}
	}, _lifetime);
	_forYouTimer.setCallback([=] {
		if (_mode != Mode::Remote) {
			return;
		} else if (!MusicCastForYouSettled(_session)) {
			// Still being made or swapped in: its final list later.
			_forYouTimer.callOnce(2000);
			return;
		}
		sendForYou();
	});
	watchPlayer();
	MusicCastStartingChanges() | rpl::on_next([=] {
		if (_mode == Mode::Host) {
			scheduleState();
		}
	}, _lifetime);
	MusicCastQueueChanges() | rpl::on_next([=] {
		if (_mode == Mode::Host) {
			scheduleState();
		} else if (_mode == Mode::Remote) {
			// v1.6: the final list only, 2 s after the last change.
			_forYouTimer.callOnce(2000);
		}
	}, _lifetime);
	// v2.0: the repeat of the song is one for both devices of a cast: on
	// the remote its button tells the host, the host tells it in "rp".
	Core::App().settings().playerRepeatModeChanges() | rpl::on_next([=] {
		if (_applyingRepeat) {
			return;
		}
		if (_mode == Mode::Host) {
			scheduleState();
		} else if (_mode == Mode::Remote) {
			const auto one = (Core::App().settings().playerRepeatMode()
				== Media::RepeatMode::One);
			_repeatSeq = sendAcked(QJsonObject{
				{ u"t"_q, u"cmd"_q },
				{ u"to"_q, _linkId },
				{ u"c"_q, u"repeat"_q },
				{ u"val"_q, one ? 1 : 0 },
			});
		}
	}, _lifetime);
	// v2.1: the volume of the songs is the host's: its changes go to the
	// remote in "vol".
	Core::App().settings().songVolumeChanges() | rpl::on_next([=] {
		if (_mode == Mode::Host && !_applyingVolume) {
			scheduleState();
		}
	}, _lifetime);
	_volumeTimer.setCallback([=] {
		if (_volumePending >= 0.) {
			sendVolume();
			_volumeTimer.callOnce(200);
		}
	});
	// A heart changed (here, by the remote, on another app): the remote's
	// heart follows.
	_session->data().savedMusic().changed() | rpl::on_next([=] {
		if (_mode == Mode::Host) {
			scheduleState();
		}
	}, _lifetime);
}

SessionController *Manager::window() const {
	return _session->tryResolveWindow();
}

void Manager::toast(const QString &text) {
	if (const auto controller = window()) {
		controller->showToast(text);
	}
}

void Manager::changed() {
	_updates.fire({});
	ChangesStream().fire({});
}

double Manager::remotePosition() const {
	auto result = _remote.position;
	if (_remote.playing && _remote.received) {
		// On the way: by "atms" to the millisecond, else by "at".
		const auto lag = _remote.atMs
			? (std::clamp(_remote.receivedMs - _remote.atMs, 0LL, kMaxLag)
				/ 1000.)
			: double(std::max(_remote.receivedAt - _remote.at, 0));
		result += (crl::now() - _remote.received) / 1000. + lag;
	}
	if (_remote.duration > 0.) {
		result = std::min(result, _remote.duration);
	}
	return std::max(result, 0.);
}

std::pair<QJsonArray, int> Manager::send(
		QJsonObject command,
		Fn<void(bool, int)> done) {
	command.insert(u"v"_q, kVersion);
	command.insert(u"from"_q, Self().id);
	command.insert(u"at"_q, qint64(base::unixtime::now()));
	// v1.7: a resend keeps its "s" (the receivers drop a copy seen).
	const auto sequence = command.contains(u"s"_q)
		? qint64(command.value(u"s"_q).toDouble())
		: NextSequence();
	command.insert(u"s"_q, sequence);
	const auto what = command.value(u"t"_q).toString()
		+ (command.contains(u"c"_q)
			? (u":"_q + command.value(u"c"_q).toString())
			: QString());
	const auto serialize = [&] {
		return Prefix() + QString::fromUtf8(
			QJsonDocument(command).toJson(QJsonDocument::Compact));
	};
	// v1.5: a state with the queue carries its key (of the queue as it
	// goes, after a cut): the same length now, the real key below.
	const auto keyed = command.contains(u"q"_q)
		&& (command.value(u"t"_q).toString() == u"state"_q);
	if (keyed) {
		command.insert(u"qk"_q, u"00000000"_q);
	}
	auto text = serialize();
	auto queue = command.value(u"q"_q).toArray();
	auto index = command.value(u"i"_q).toInt();
	if (text.size() > kMaxLength && command.contains(u"q"_q)) {
		// Too long: the current song and as many after it as fit.
		auto cut = QJsonArray();
		for (auto i = std::max(index, 0); i < queue.size(); ++i) {
			cut.append(queue.at(i));
		}
		queue = cut;
		index = 0;
		command.insert(u"i"_q, index);
		command.insert(u"q"_q, queue);
		text = serialize();
		while (text.size() > kMaxLength && queue.size() > 1) {
			queue.removeLast();
			command.insert(u"q"_q, queue);
			text = serialize();
		}
	}
	if (keyed) {
		command.insert(u"qk"_q, QueueKey(queue));
		text = serialize();
	}
	{
		// v1.9: frequent messages through our server when the other device
		// polls it too; the rare ones both ways (a device that does not poll
		// still gets them).
		const auto type = command.value(u"t"_q).toString();
		const auto rare = (type == u"who"_q)
			|| (type == u"here"_q)
			|| (type == u"cast"_q)
			|| (type == u"accept"_q)
			|| (type == u"decline"_q)
			|| (type == u"bye"_q);
		// v3: the cast is of the devices (of one subscription), not of an
		// account: only our server, nothing is sent from the account (a sent
		// message shows the account online in Telegram).
		(void)rare;
		if (CastRelayAvailable()) {
			relaySend(
				text.mid(Prefix().size()),
				what,
				sequence,
				std::move(done));
			return { queue, index };
		}
	}
	sendViaTelegram(text, what, sequence, std::move(done));
	return { queue, index };
}

void Manager::sendViaTelegram(
		QString text,
		QString what,
		qint64 sequence,
		Fn<void(bool, int)> done) {
	using Flag = MTPmessages_SendMessage::Flag;
	const auto weak = base::make_weak(this);
	CastLog(u"send %1 s=%2 len=%3"_q
		.arg(what)
		.arg(qint64(sequence))
		.arg(text.size()));
	_session->api().request(MTPmessages_SendMessage(
		MTP_flags(Flag::f_no_webpage
			| Flag::f_silent
			| Flag::f_schedule_date),
		MTP_inputPeerSelf(),
		MTPInputReplyTo(),
		MTP_string(text),
		MTP_long(base::RandomValue<uint64>()),
		MTPReplyMarkup(),
		MTPVector<MTPMessageEntity>(),
		MTP_int(base::unixtime::now() + kScheduleDays * 86400),
		MTPint(),
		MTPInputPeer(),
		MTPInputQuickReplyShortcut(),
		MTPlong(),
		MTPlong(),
		MTPSuggestedPost(),
		MTPInputRichMessage()
	)).done([=](const MTPUpdates &result) {
		// The updates of the result are not applied: the message is
		// never stored here, only deleted a few seconds later.
		if (const auto id = SentId(result)) {
			if (weak) {
				_toDelete.push_back(id);
				if (!_deleteTimer.isActive()) {
					_deleteTimer.callOnce(kDeleteDelay);
				}
			}
		} else {
			CastLog(u"sent %1 s=%2: no id, not deleted"_q
				.arg(what)
				.arg(qint64(sequence)));
		}
		if (done) {
			done(true, 0);
		}
	}).fail([=](const MTP::Error &error) {
		const auto type = error.type();
		CastLog(u"send failed %1 s=%2: %3 %4"_q
			.arg(what)
			.arg(qint64(sequence))
			.arg(error.code())
			.arg(type));
		if (const auto wait = FloodWait(type); wait > 0 && weak) {
			_floodUntil = std::max(
				_floodUntil,
				crl::now() + crl::time(wait) * 1000);
		}
		if (type == u"SCHEDULE_TOO_MUCH"_q && weak) {
			// Leftovers fill the scheduled list: cleaned, then sent again.
			cleanupScheduled();
		}
		if (done) {
			done(false, FloodWait(type));
		}
	}).send();
}

bool Manager::relayUsable() const {
	return _relayBound
		&& _relayOkAt
		&& (crl::now() - _relayOkAt < crl::time(45000));
}

void Manager::relaySend(
		QString json,
		QString what,
		qint64 sequence,
		Fn<void(bool, int)> done) {
	if (_socket && _socket->isOpen()) {
		const auto key = ++_socketKey;
		if (done) {
			_socketAcks.emplace(key, done);
			// no answer in 10 s: failed (the caller sends it again)
			base::call_delayed(crl::time(10000), this, [=] {
				const auto i = _socketAcks.find(key);
				if (i != end(_socketAcks)) {
					const auto callback = i->second;
					_socketAcks.erase(i);
					callback(false, 0);
				}
			});
		}
		_socket->send(QJsonObject{
			{ u"op"_q, u"send"_q },
			{ u"k"_q, key },
			{ u"msg"_q, json },
		});
		CastLog(u"relay socket sent %1 s=%2"_q.arg(what).arg(sequence));
		return;
	}
	const auto weak = base::make_weak(this);
	CastRelayPost(
		u"/v1/cast/send"_q,
		QJsonObject{ { u"msg"_q, json } },
		crl::time(10000),
		[=](QJsonObject answer, int status) {
			if (!weak) {
				return;
			} else if (status == 200) {
				CastLog(u"relay sent %1 s=%2"_q.arg(what).arg(sequence));
				if (done) {
					done(true, 0);
				}
				return;
			}
			CastLog(u"relay failed %1 s=%2 (%3)"_q
				.arg(what)
				.arg(sequence)
				.arg(status));
			_relayOkAt = 0;
			if (done) {
				done(false, 0);
			}
		});
}

void Manager::socketStart() {
	const auto weak = base::make_weak(this);
	CastLog(u"relay socket opening"_q);
	_socket = std::make_unique<CastSocket>(QJsonObject{
		{ u"op"_q, u"hello"_q },
		{ u"code"_q, VpnDeviceCode() },
		{ u"accounts"_q, VpnAccountIds() },
		{ u"id"_q, Self().id },
		{ u"after"_q, double(RelayAfter) },
	}, CastSocket::Callbacks{
		.opened = [=] {
			if (weak) {
				CastLog(u"relay socket on"_q);
			}
		},
		.message = [=](QJsonObject o) {
			if (weak) {
				socketMessage(o);
			}
		},
		.closed = [=](bool wasOpen) {
			if (!weak) {
				return;
			}
			CastLog(wasOpen
				? u"relay socket lost"_q
				: u"relay socket failed: the poll"_q);
			_socket = nullptr;
			_relayOkAt = 0;
			_socketRetryAt = std::max(_socketRetryAt, wasOpen
				? crl::now() + crl::time(1000)
				: crl::now() + crl::time(60000));
			for (const auto &[key, callback] : base::take(_socketAcks)) {
				callback(false, 0);
			}
			_relayTimer.callOnce(crl::time(50));
		},
	});
}

void Manager::socketMessage(const QJsonObject &o) {
	const auto op = o.value(u"op"_q).toString();
	if (op == u"error"_q) {
		// the server closes it next (never destroyed inside its own read)
		_relayBound = false;
		_socketRetryAt = crl::now() + crl::time(60000);
		return;
	}
	_relayBound = true;
	_relayOkAt = crl::now();
	if (o.contains(u"online"_q)) {
		_relayOnline.clear();
		for (const auto &id : o.value(u"online"_q).toArray()) {
			_relayOnline.emplace(id.toString());
		}
	}
	if (op == u"hello"_q) {
		const auto seq = qint64(o.value(u"seq"_q).toDouble());
		if (RelayAfter < 0 || RelayAfter > seq) {
			RelayAfter = seq;
		}
	} else if (op == u"msgs"_q) {
		RelayAfter = qint64(o.value(u"seq"_q).toDouble(double(RelayAfter)));
		const auto weak = base::make_weak(this);
		for (const auto &message : o.value(u"msgs"_q).toArray()) {
			CastLog(u"relay socket got at %1"_q.arg(
				QTime::currentTime().toString(u"hh:mm:ss.zzz"_q)));
			received(message.toString());
			if (!weak) {
				return;
			}
		}
	} else if (op == u"sent"_q || op == u"fail"_q) {
		const auto i = _socketAcks.find(o.value(u"k"_q).toInt());
		if (i != end(_socketAcks)) {
			const auto callback = i->second;
			_socketAcks.erase(i);
			callback(op == u"sent"_q, 0);
		}
	}
}

// v3: one device reads the relay once: the manager with a link, else the
// one of the account in the window.
[[nodiscard]] bool IsRelayOwner(not_null<const Manager*> manager);

void Manager::relayPoll() {
	if (!IsRelayOwner(this)) {
		_socket = nullptr;
		_relayTimer.callOnce(crl::time(3000));
		return;
	}
	if (_socket) {
		// open or opening: it reads by itself; the owner is checked again
		_relayTimer.callOnce(crl::time(3000));
		return;
	} else if (crl::now() >= _socketRetryAt) {
		socketStart();
		_relayTimer.callOnce(crl::time(3000));
		return;
	}
	const auto weak = base::make_weak(this);
	const auto pollStarted = crl::now();
	CastLog(u"poll out %1 after %2"_q
		.arg(QTime::currentTime().toString(u"hh:mm:ss.zzz"_q))
		.arg(RelayAfter));
	CastRelayPost(
		u"/v1/cast/poll"_q,
		QJsonObject{
			{ u"after"_q, double(RelayAfter) },
			{ u"id"_q, Self().id },
		},
		crl::time(35000),
		[=](QJsonObject answer, int status) {
			CastLog(u"poll back %1 status %2 msgs %3 in %4 ms"_q
				.arg(QTime::currentTime().toString(u"hh:mm:ss.zzz"_q))
				.arg(status)
				.arg(answer.value(u"msgs"_q).toArray().size())
				.arg(crl::now() - pollStarted));
			if (!weak) {
				return;
			} else if (status != 200) {
				_relayOkAt = 0;
				if (_relayWasOk) {
					_relayWasOk = false;
					CastLog(u"relay lost (%1)"_q.arg(status));
				}
				if (status == 403) {
					// v3: the device is known to the server by its status
					// request (no start of the bot): asked again soon.
					_relayBound = false;
				}
				_relayTimer.callOnce(status == 403
					? crl::time(15000)
					: _relayBackoff);
				_relayBackoff = std::min(_relayBackoff * 2, crl::time(60000));
				return;
			}
			_relayBound = true;
			_relayOkAt = crl::now();
			_relayBackoff = 2000;
			if (!_relayWasOk) {
				_relayWasOk = true;
				CastLog(u"relay on"_q);
			}
			RelayAfter = qint64(answer.value(u"seq"_q).toDouble(
				double(RelayAfter)));
			_relayOnline.clear();
			for (const auto &id : answer.value(u"online"_q).toArray()) {
				_relayOnline.emplace(id.toString());
			}
			const auto messages = answer.value(u"msgs"_q).toArray();
			_relayTimer.callOnce(crl::time(50));
			for (const auto &message : messages) {
				received(message.toString());
				if (!weak) {
					return;
				}
			}
		});
}

void Manager::deleteSent(MsgId id) {
	_session->api().request(MTPmessages_DeleteScheduledMessages(
		MTP_inputPeerSelf(),
		MTP_vector<MTPint>(1, MTP_int(int(id.bare)))
	)).fail([=](const MTP::Error &error) {
		CastLog(u"delete %1 failed: %2"_q
			.arg(qint64(id.bare))
			.arg(error.type()));
	}).send();
}

// v1.7: a cmd / fy goes again (the same "s", a fresh "at") after 4, 8, 16, 30 s until
// the state of the host acks it, 60 s at most. A newer one of the same kind
// replaces the older (the latest "load" only, the latest "For you").
qint64 Manager::sendAcked(QJsonObject command) {
	const auto sequence = NextSequence();
	command.insert(u"s"_q, sequence);
	const auto kind = [](const QJsonObject &c) {
		const auto type = c.value(u"t"_q).toString();
		if (type != u"cmd"_q) {
			return type;
		}
		const auto what = c.value(u"c"_q).toString();
		if (what == u"next"_q || what == u"prev"_q || what == u"jump"_q) {
			return QString(); // Each one counts.
		} else if (what == u"pause"_q) {
			return u"cmd:play"_q;
		}
		return u"cmd:"_q + what;
	};
	const auto what = command.value(u"t"_q).toString()
		+ (command.contains(u"c"_q)
			? (u":"_q + command.value(u"c"_q).toString())
			: QString());
	const auto mine = kind(command);
	if (!mine.isEmpty()) {
		for (auto i = begin(_outgoing); i != end(_outgoing);) {
			if (kind(i->command) == mine) {
				CastLog(u"pending %1 s=%2 replaced"_q
					.arg(i->what)
					.arg(i->sequence));
				i = _outgoing.erase(i);
			} else {
				++i;
			}
		}
	}
	const auto now = crl::now();
	_outgoing.push_back({
		.command = command,
		.sequence = sequence,
		.what = what,
		.first = now,
		.last = now,
	});
	CastLog(u"pending %1 s=%2"_q.arg(what).arg(sequence));
	send(command);
	if (!_resendTimer.isActive()) {
		_resendTimer.callEach(1000);
	}
	return sequence;
}

void Manager::resendPending() {
	if (_mode != Mode::Remote) {
		_outgoing.clear();
	}
	const auto now = crl::now();
	if (now < _floodUntil) {
		return; // Telegram asked to wait: nothing goes until then.
	}
	for (auto i = begin(_outgoing); i != end(_outgoing);) {
		if (now - i->first > kResendFor) {
			CastLog(u"pending %1 s=%2 given up: no ack in 60 s"_q
				.arg(i->what)
				.arg(i->sequence));
			i = _outgoing.erase(i);
			continue;
		} else if (now - i->last
			>= std::min(kResendDelay << (i->sends - 1), crl::time(30000))) {
			// 4, 8, 16, 30 s: frequent sends make Telegram slow the account.
			i->last = now;
			++i->sends;
			CastLog(u"resend %1 s=%2"_q.arg(i->what).arg(i->sequence));
			send(i->command);
		}
		++i;
	}
	if (_outgoing.empty()) {
		_resendTimer.cancel();
	}
}

// The remote: the state of the host tells what it has applied.
void Manager::acked(const QJsonObject &state) {
	if (_outgoing.empty()) {
		return;
	} else if (!state.contains(u"ack"_q)) {
		// An older host (no acks): nothing goes again.
		CastLog(u"no ack in the state: %1 pending dropped"_q
			.arg(_outgoing.size()));
		_outgoing.clear();
		_resendTimer.cancel();
		return;
	}
	const auto ack = qint64(state.value(u"ack"_q).toDouble());
	for (auto i = begin(_outgoing); i != end(_outgoing);) {
		if (i->sequence <= ack) {
			CastLog(u"acked %1 s=%2"_q.arg(i->what).arg(i->sequence));
			i = _outgoing.erase(i);
		} else {
			++i;
		}
	}
	if (_outgoing.empty()) {
		_resendTimer.cancel();
	}
}

bool Manager::applyAck(const QJsonObject &c) {
	const auto sequence = qint64(c.value(u"s"_q).toDouble());
	if (_ackIn > 0
		&& sequence <= _ackIn
		&& _ackIn - sequence < 100000) {
		// A late copy of an older one: a newer one is applied already.
		CastLog(u"s=%1 not applied: s=%2 applied already"_q
			.arg(sequence)
			.arg(_ackIn));
		scheduleState();
		return false;
	}
	_ackIn = sequence;
	return true;
}

// v1.7: the connection is back (or the window): the commands sent to this
// device meanwhile are still in the scheduled list for a few seconds (the
// sender sends them again until acked); the host tells its state at once.
void Manager::catchUp(const QString &reason) {
	if (_mode == Mode::None) {
		return;
	} else if (_mode == Mode::Host) {
		sendState();
	}
	if (_catchingUp) {
		return;
	}
	_catchingUp = true;
	const auto weak = base::make_weak(this);
	_session->api().request(MTPmessages_GetScheduledHistory(
		MTP_inputPeerSelf(),
		MTP_long(0)
	)).done([=](const MTPmessages_Messages &result) {
		if (!weak) {
			return;
		}
		_catchingUp = false;
		auto found = std::vector<std::pair<MsgId, QString>>();
		const auto scan = [&](const MTPVector<MTPMessage> &list) {
			for (const auto &message : list.v) {
				const auto json = CommandText(_session, message);
				if (!json.isNull()) {
					found.emplace_back(IdFromMessage(message), json);
				}
			}
		};
		result.match([&](const MTPDmessages_messages &data) {
			scan(data.vmessages());
		}, [&](const MTPDmessages_messagesSlice &data) {
			scan(data.vmessages());
		}, [&](const MTPDmessages_channelMessages &data) {
			scan(data.vmessages());
		}, [](const MTPDmessages_messagesNotModified &) {
		});
		CastLog(u"catch-up (%1): %2"_q.arg(reason).arg(found.size()));
		ranges::sort(found, ranges::less(), &std::pair<MsgId, QString>::first);
		for (const auto &[id, json] : found) {
			received(json); // The ones seen already are dropped there.
		}
	}).fail([=](const MTP::Error &error) {
		if (weak) {
			_catchingUp = false;
		}
		CastLog(u"catch-up failed: %1"_q.arg(error.type()));
	}).send();
}

void Manager::checkConnection() {
	if (_mode == Mode::None) {
		_connectionTimer.cancel();
		return;
	}
	const auto connected = (_session->account().mtp().dcstate()
		== MTP::ConnectedState);
	if (connected && !_wasConnected) {
		catchUp(u"connected"_q);
	}
	_wasConnected = connected;
}

// The scheduled messages of Saved Messages: the commands left there (not
// deleted in time) are deleted, they count in the limit of the server.
void Manager::cleanupScheduled() {
	if (_cleaning) {
		return;
	}
	_cleaning = true;
	const auto weak = base::make_weak(this);
	_session->api().request(MTPmessages_GetScheduledHistory(
		MTP_inputPeerSelf(),
		MTP_long(0)
	)).done([=](const MTPmessages_Messages &result) {
		if (!weak) {
			return;
		}
		_cleaning = false;
		auto count = 0;
		const auto scan = [&](const MTPVector<MTPMessage> &list) {
			for (const auto &message : list.v) {
				if (IsCommand(_session, message)) {
					dropLeftover(IdFromMessage(message));
					++count;
				}
			}
		};
		result.match([&](const MTPDmessages_messages &data) {
			scan(data.vmessages());
		}, [&](const MTPDmessages_messagesSlice &data) {
			scan(data.vmessages());
		}, [&](const MTPDmessages_channelMessages &data) {
			scan(data.vmessages());
		}, [](const MTPDmessages_messagesNotModified &) {
		});
		CastLog(u"cleanup: %1 leftovers"_q.arg(count));
	}).fail([=](const MTP::Error &error) {
		if (weak) {
			_cleaning = false;
		}
		CastLog(u"cleanup failed: %1"_q.arg(error.type()));
	}).send();
}

void Manager::dropLeftover(MsgId id) {
	_leftovers.emplace(id);
	if (!_leftoversTimer.isActive()) {
		_leftoversTimer.callOnce(1000);
	}
}

void Manager::received(const QString &json) {
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(json.toUtf8(), &error);
	if (!document.isObject()) {
		CastLog(u"drop: bad JSON (%1), len=%2%3"_q
			.arg(error.errorString())
			.arg(json.size())
			.arg(json.size() + Prefix().size() >= kMaxLength
				? u", cut at 4096"_q
				: QString()));
		return;
	}
	const auto c = document.object();
	const auto self = Self().id;
	const auto from = c.value(u"from"_q).toString();
	const auto to = c.value(u"to"_q).toString();
	const auto type = c.value(u"t"_q).toString();
	const auto sequence = qint64(c.value(u"s"_q).toDouble());
	const auto what = type
		+ (c.contains(u"c"_q)
			? (u":"_q + c.value(u"c"_q).toString())
			: QString());
	if (from == self) {
		return; // Own message: not logged, each one comes back.
	} else if (c.value(u"v"_q).toInt() < kVersion || from.isEmpty()) {
		CastLog(u"drop %1 s=%2: version / no sender"_q.arg(what).arg(sequence));
		return;
	}
	// Any message of the linked device: it is there.
	if (_mode != Mode::None && from == _linkId) {
		_lastHeard = crl::now();
		_pinged = false;
	}
	if (!to.isEmpty() && to != self) {
		return; // For another device: not logged (many).
	}
	const auto at = qint64(c.value(u"at"_q).toDouble());
	if (std::abs(qint64(base::unixtime::now()) - at) > kMaxSkew) {
		CastLog(u"drop %1 s=%2 from %3: at is %4 s off"_q
			.arg(what)
			.arg(sequence)
			.arg(from)
			.arg(qint64(base::unixtime::now()) - at));
		return;
	}
	const auto key = from + ':' + QString::number(sequence);
	if (_seen.contains(key)) {
		CastLog(u"drop %1 s=%2: seen"_q.arg(what).arg(sequence));
		return;
	}
	CastLog(u"got %1 s=%2 from %3"_q.arg(what).arg(sequence).arg(from));
	_seen.emplace(key);
	_seenOrder.push_back(key);
	while (int(_seenOrder.size()) > kSeenLimit) {
		_seen.remove(_seenOrder.front());
		_seenOrder.pop_front();
	}
	if (type == u"who"_q) {
		handleWho(from);
	} else if (type == u"here"_q) {
		handleHere(from, c);
	} else if (type == u"cast"_q) {
		handleCast(from, c);
	} else if (type == u"accept"_q) {
		handleAccept(from, c);
	} else if (type == u"decline"_q) {
		handleDecline(from);
	} else if (type == u"state"_q) {
		handleState(from, c);
	} else if (type == u"cmd"_q) {
		handleCommand(from, c);
	} else if (type == u"bye"_q) {
		handleBye(from, c);
	} else if (type == u"fy"_q) {
		handleForYou(from, c);
	}
}

// v1.4: "For you" of the controlling device, shown here while linked.
void Manager::handleForYou(const QString &from, const QJsonObject &c) {
	if (_mode != Mode::Host || from != _linkId || !applyAck(c)) {
		return;
	}
	_hostForYou = c.value(u"fy"_q).toArray();
	prefetch(_hostForYou);
	MusicCastAdoptForYou(_session, hostForYou());
	changed();
	scheduleState(); // The ack.
}

std::vector<MusicCastSong> Manager::hostForYou() const {
	auto result = std::vector<MusicCastSong>();
	if (_mode == Mode::Host) {
		for (const auto &value : _hostForYou) {
			result.push_back(SongForPlayer(_session, value.toObject()));
		}
	}
	return result;
}

QJsonArray Manager::ownForYou() const {
	auto list = MusicCastForYou(_session);
	if (list.size() > 4) {
		list.resize(4);
	}
	return QueueToJson(_session, list);
}

// The remote: its "For you" changed (it follows what plays on the host).
void Manager::sendForYou(bool force) {
	if (_mode != Mode::Remote) {
		return;
	}
	const auto list = ownForYou();
	if (list == _lastSentForYou && !force) {
		return;
	}
	CastLog(u"fy %1 songs, fyk=%2%3"_q
		.arg(list.size())
		.arg(ForYouKey(list))
		.arg(force ? u" (again)"_q : QString()));
	_lastSentForYou = list;
	sendAcked(QJsonObject{
		{ u"t"_q, u"fy"_q },
		{ u"to"_q, _linkId },
		{ u"fy"_q, list },
	});
}

void Manager::handleWho(const QString &from) {
	const auto now = MusicCastCurrent(_session);
	const auto has = (now.index >= 0 && now.index < int(now.queue.size()));
	send(QJsonObject{
		{ u"t"_q, u"here"_q },
		{ u"to"_q, from },
		{ u"n"_q, Self().name },
		{ u"p"_q, u"pc"_q },
		{ u"now"_q, has
			? QJsonValue(SongToJson(_session, now.queue[now.index]))
			: QJsonValue(QJsonValue::Null) },
		{ u"play"_q, has && now.playing },
	});
}

void Manager::handleHere(const QString &from, const QJsonObject &c) {
	auto device = Device{
		.id = from,
		.name = c.value(u"n"_q).toString(),
		.platform = c.value(u"p"_q).toString(),
		.now = c.value(u"now"_q).toObject(),
		.playing = c.value(u"play"_q).toBool(),
	};
	if (device.name.isEmpty()) {
		device.name = from;
	}
	const auto i = ranges::find(_devices, from, &Device::id);
	if (i != end(_devices)) {
		*i = std::move(device);
	} else {
		_devices.push_back(std::move(device));
	}
	_updates.fire({});
}

void Manager::handleCast(const QString &from, const QJsonObject &c) {
	const auto name = c.value(u"n"_q).toString();
	if (_prompt && _prompt->from != from) {
		// One question at a time: the older one is refused.
		declinePrompt();
	}
	closePrompt();
	_prompt = Prompt{ from, name.isEmpty() ? from : name, c };
	const auto controller = window();
	if (!controller) {
		declinePrompt();
		return;
	}
	const auto q = c.value(u"q"_q).toArray();
	// v1.3: "make me your remote" (no songs) asks too.
	const auto connectOnly = q.isEmpty();
	const auto index = c.value(u"i"_q).toInt();
	const auto song = (index >= 0 && index < q.size())
		? SongLine(q.at(index).toObject())
		: QString();
	const auto title = connectOnly
		? Tr(u"%1 хочет подключиться"_q).arg(_prompt->name)
		: Tr(u"Включить здесь?"_q);
	const auto line = connectOnly
		? Tr(u"Управлять музыкой этого устройства с %1?"_q).arg(
			_prompt->name)
		: (_prompt->name + u": "_q + song);
	const auto acceptText = connectOnly
		? Tr(u"Разрешить"_q)
		: Tr(u"Слушать"_q);
	auto owned = Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(title));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(line),
			st::boxLabel));
		box->addButton(rpl::single(acceptText), crl::guard(this, [=] {
			acceptPrompt();
		}));
		box->addButton(rpl::single(Tr(u"Нет"_q)), crl::guard(this, [=] {
			declinePrompt();
		}));
		box->boxClosing() | rpl::on_next(crl::guard(this, [=] {
			// Closed some other way (Esc, outside): a refusal.
			if (_prompt && _promptBox.data() == box.get()) {
				_promptBox = nullptr;
				declinePrompt();
			}
		}), box->lifetime());
	});
	prefetch(q);
	_promptBox = owned.data();
	controller->show(std::move(owned));
	_promptTimer.callOnce(kPromptTimeout);
	const auto widget = controller->widget();
	if (!widget->isActiveWindow()) {
		// Minimized, in the tray or behind other windows: a notification
		// of the system (a click brings the window with the question),
		// and the taskbar button flashes.
		const auto shown = notify(title, line);
		if (!shown && widget->isHidden()) {
			// No notifications: the question needs an answer, the
			// window comes back as for a call.
			widget->showFromTray();
		}
		QApplication::alert(widget.get(), 0);
	}
}

void Manager::closePrompt() {
	_promptTimer.cancel();
	if (const auto box = base::take(_promptBox)) {
		box->closeBox();
	}
}

void Manager::declinePrompt() {
	const auto prompt = base::take(_prompt);
	closePrompt();
	if (prompt) {
		send(QJsonObject{
			{ u"t"_q, u"decline"_q },
			{ u"to"_q, prompt->from },
		});
	}
}

void Manager::acceptPrompt() {
	const auto prompt = base::take(_prompt);
	closePrompt();
	if (!prompt) {
		return;
	}
	if (_mode != Mode::None) {
		sendBye(false);
		endLink(u"another link"_q);
	}
	send(QJsonObject{
		{ u"t"_q, u"accept"_q },
		{ u"to"_q, prompt->from },
		{ u"n"_q, Self().name },
	});
	startLink(Mode::Host, prompt->from, prompt->name);
	const auto &c = prompt->command;
	_ackIn = qint64(c.value(u"s"_q).toDouble()); // v1.7: the cast applied.
	// v1.4: "For you" of the controlling device, shown here.
	_hostForYou = c.value(u"fy"_q).toArray();
	prefetch(_hostForYou);
	MusicCastAdoptForYou(_session, hostForYou());
	changed();
	const auto q = c.value(u"q"_q).toArray();
	if (q.isEmpty()) {
		// Only the link: the remote gets what plays here (or nothing).
		sendState();
		return;
	}
	playReceived(
		q,
		c.value(u"i"_q).toInt(),
		c.value(u"pos"_q).toDouble(),
		c.value(u"play"_q).toBool(true),
		true);
}

// A queue from the remote ("cast" or "cmd load"): plays here as the own
// queue of the music page (preloaded, then the recommendations).
void Manager::playReceived(
		const QJsonArray &q,
		int index,
		double position,
		bool play,
		bool beforeIsHistory) {
	const auto weak = base::make_weak(this);
	resolve(QueueFromJson(q), [=](std::vector<MusicCastSong> songs) {
		if (!weak || songs.empty()) {
			return;
		}
		MusicCastPlay(
			_session,
			std::move(songs),
			index,
			crl::time(position * 1000),
			play,
			beforeIsHistory);
		scheduleState();
	});
}

bool Manager::notify(const QString &title, const QString &text) {
	const auto weak = base::make_weak(this);
	return Notifications::ShowCustom(_session, title, text, [=] {
		const auto controller = weak ? window() : nullptr;
		if (!controller) {
			return;
		}
		const auto widget = controller->widget();
		widget->showFromTray();
		widget->activate();
	});
}

void Manager::loadStarted(const Media::Player::TrackState &state) {
	auto song = MusicCastSong();
	if (const auto id = state.id.contextId()) {
		if (_session->data().message(id)) {
			song.id = id;
		}
	}
	if (const auto document = state.id.audio()) {
		const auto info = document->song();
		song.title = (info && !info->title.isEmpty())
			? info->title
			: document->filename();
		song.performer = info ? info->performer : QString();
		song.duration = document->hasDuration()
			? int(document->duration() / 1000)
			: 0;
	}
	// Out of the update of the player: stopped here, played there.
	crl::on_main(this, [=] {
		Media::Player::instance()->stop(Type::Song);
	});
	if (song.id || !song.title.isEmpty()) {
		load(QueueToJson(_session, { song }), 0);
	}
}

void Manager::load(QJsonArray queue, int index) {
	if (_mode != Mode::Remote) {
		return;
	}
	lockFor(u"load"_q, 0.);
	// v2.0: the chosen list and song are shown at once, starting there.
	if (index >= 0 && index < queue.size()) {
		_remote.queue = queue;
		_remote.queueKey = QString();
		_remote.queueOk = true;
		showChosen(index);
	}
	const auto seq = sendAcked(QJsonObject{
		{ u"t"_q, u"cmd"_q },
		{ u"to"_q, _linkId },
		{ u"c"_q, u"load"_q },
		{ u"q"_q, queue },
		{ u"i"_q, index },
		{ u"pos"_q, 0 },
	});
	if (_lock) {
		_lock->seq = seq;
	}
	changed();
}

// v2.0: the song chosen here is shown at once (from its start), until the
// host tells what it plays.
void Manager::showChosen(int index) {
	if (!_beforeChosen) {
		_beforeChosen = _remote;
	}
	_remote.index = index;
	_remote.hasNow = false;
	_remote.now = QJsonObject();
	_remote.position = 0.;
	_remote.duration = 0.;
	// Not running here until the host says it plays (its seconds would
	// count from the choice: shown from 0:30 when it never came there).
	_remote.playing = false;
	_remote.buffering = true;
	_remote.at = _remote.receivedAt = base::unixtime::now();
	_remote.atMs = _remote.receivedMs = 0;
	_remote.received = crl::now();
}

void Manager::handleAccept(const QString &from, const QJsonObject &c) {
	if (!_pending || _pending->id != from) {
		return;
	}
	const auto pending = *base::take(_pending);
	_pendingTimer.cancel();
	if (_mode != Mode::None && _linkId != from) {
		sendBye(false);
		endLink(u"another link"_q);
	}
	const auto name = c.value(u"n"_q).toString();
	// Until the first state: what was sent.
	_remote = Remote{
		.queue = pending.queue,
		.index = pending.index,
		.position = pending.position,
		.duration = pending.duration,
		.playing = pending.playing,
		.at = base::unixtime::now(),
		.receivedAt = base::unixtime::now(),
		.received = crl::now(),
	};
	startLink(Mode::Remote, from, name.isEmpty() ? pending.name : name);
	_lastSentForYou = pending.forYou;
	prefetch(_remote.queue);
	_remoteSince = crl::now();
	base::call_delayed(kFirstStateWait + 100, this, [=] { changed(); });
	MusicCastSetPlaying(_session, false);
	// v1.3: the sheet closes, a message says the link is made.
	closeSheet();
	if (const auto controller = window()) {
		const auto text = Tr(u"Подключено к %1"_q).arg(_linkName);
		controller->show(Box([=](not_null<Ui::GenericBox*> box) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(text),
				st::boxLabel));
			box->addButton(rpl::single(Tr(u"ОК"_q)), [=] {
				box->closeBox();
			});
		}));
	}
}

void Manager::handleDecline(const QString &from) {
	if (!_pending || _pending->id != from) {
		return;
	}
	const auto pending = *base::take(_pending);
	_pendingTimer.cancel();
	toast(Tr(u"%1 отказался"_q).arg(pending.name));
	changed();
}

void Manager::handleState(const QString &from, const QJsonObject &c) {
	if (_mode != Mode::Remote || from != _linkId) {
		return;
	}
	acked(c); // v1.7: any state, an older one too (the acks only grow).
	// v1.5: only a newer state (the updates come in any order).
	const auto sequence = qint64(c.value(u"s"_q).toDouble());
	if (sequence <= _remote.lastSequence
		&& _remote.lastSequence - sequence < 100000) {
		CastLog(u"state s=%1 dropped: older than s=%2"_q
			.arg(sequence)
			.arg(_remote.lastSequence));
		return;
	}
	_remote.lastSequence = sequence;
	// v2.0: a state made before the host applied the command of this
	// device does not move back what that command shows here.
	_remote.ack = c.contains(u"ack"_q)
		? qint64(c.value(u"ack"_q).toDouble())
		: std::numeric_limits<qint64>::max(); // An older host: no acks.
	_remote.buffering = c.value(u"buf"_q).toBool();
	const auto older = [&](qint64 seq) {
		return (seq > 0) && (_remote.ack < seq);
	};
	if (_lock && _lock->move && older(_lock->seq)) {
		CastLog(u"state s=%1 before the choice (ack %2 < %3): kept"_q
			.arg(sequence)
			.arg(_remote.ack)
			.arg(_lock->seq));
		_remote.buffering = true;
		_skippedState = c;
		checkLock();
		changed();
		return;
	}
	_beforeChosen = std::nullopt;
	_skippedState = QJsonObject();
	const auto keepSeek = _lock
		&& (_lock->command == u"seek"_q)
		&& older(_lock->seq);
	const auto withQueue = c.contains(u"q"_q);
	const auto queue = withQueue ? c.value(u"q"_q).toArray() : _remote.queue;
	const auto index = c.value(u"i"_q).toInt(-1);
	const auto key = c.value(u"qk"_q).toString();
	const auto nowSent = c.contains(u"now"_q);
	const auto now = c.value(u"now"_q).toObject();
	if (nowSent && !now.isEmpty()) {
		_remote.now = now;
		_remote.hasNow = true;
	} else if (!nowSent || now.isEmpty()) {
		// No "now" (an older host, or nothing plays there).
		const auto valid = (index >= 0 && index < queue.size());
		if (!valid
			&& (_remote.hasNow
				|| (_remote.index >= 0
					&& _remote.index < _remote.queue.size()))) {
			// Between songs there, or a queue not got here: the last
			// song stays shown, its place running on.
			CastLog(u"state s=%1 i=%2 of %3: the last song kept"_q
				.arg(sequence)
				.arg(index)
				.arg(queue.size()));
			checkLock();
			changed();
			return;
		}
		_remote.hasNow = false;
		_remote.now = QJsonObject();
	}
	_remote.queue = queue;
	_remote.index = index;
	if (withQueue) {
		_remote.queueKey = key;
	}
	// The queue here is the host's and q[i] is the song shown.
	const auto inQueue = (index >= 0 && index < queue.size())
		? queue.at(index).toObject()
		: QJsonObject();
	const auto keyOk = withQueue
		|| key.isEmpty()
		|| _remote.queueKey.isEmpty()
		|| (key == _remote.queueKey);
	const auto songOk = !_remote.hasNow
		|| (!inQueue.isEmpty() && SongKey(inQueue) == SongKey(_remote.now));
	_remote.queueOk = keyOk && songOk;
	CastLog(u"state s=%1 i=%2 qk=%3%4 now %5"_q
		.arg(sequence)
		.arg(index)
		.arg(key.isEmpty() ? u"-"_q : key)
		.arg(withQueue ? u" +q"_q : QString())
		.arg(!_remote.hasNow
			? u"absent"_q
			: songOk
			? u"= q[i]"_q
			: u"!= q[i]"_q));
	if (!_remote.queueOk && crl::now() - _remote.syncAt > 3000) {
		// The queue is asked again; meanwhile "now" alone is shown.
		_remote.syncAt = crl::now();
		CastLog(u"sync asked (%1)"_q.arg(keyOk ? u"song"_q : u"qk"_q));
		sendAcked(QJsonObject{
			{ u"t"_q, u"cmd"_q },
			{ u"to"_q, _linkId },
			{ u"c"_q, u"sync"_q },
		});
	}
	_remote.duration = c.value(u"dur"_q).toDouble();
	_remote.playing = c.value(u"play"_q).toBool();
	if (!keepSeek) {
		_remote.position = c.value(u"pos"_q).toDouble();
		_remote.at = TimeId(c.value(u"at"_q).toDouble());
		_remote.atMs = qint64(c.value(u"atms"_q).toDouble());
		_remote.receivedAt = base::unixtime::now();
		_remote.receivedMs = SyncedMs();
		_remote.received = crl::now();
	}
	if (c.contains(u"lk"_q) && !older(_likeSeq)) {
		_remote.liked = c.value(u"lk"_q).toBool();
	}
	if (c.contains(u"vol"_q)
		&& !older(_volumeSeq)
		&& _volumePending < 0.
		&& !_volumeTimer.isActive()) {
		_remote.volume = std::clamp(c.value(u"vol"_q).toDouble(), 0., 1.);
	}
	if (c.contains(u"rp"_q) && !older(_repeatSeq)) {
		const auto mode = c.value(u"rp"_q).toInt()
			? Media::RepeatMode::One
			: Media::RepeatMode::None;
		auto &settings = Core::App().settings();
		if (settings.playerRepeatMode() != mode) {
			_applyingRepeat = true;
			settings.setPlayerRepeatMode(mode);
			_applyingRepeat = false;
		}
	}
	// v1.6: the host shows another "For you" than this one: sent again
	// (once in 5 s, only the final list here).
	if (c.contains(u"fyk"_q)
		&& !_forYouTimer.isActive()
		&& MusicCastForYouSettled(_session)
		&& crl::now() - _forYouResentAt > 5000) {
		const auto own = ownForYou();
		const auto theirs = c.value(u"fyk"_q).toString();
		if (theirs != ForYouKey(own)) {
			_forYouResentAt = crl::now();
			CastLog(u"fyk %1 differs"_q.arg(theirs));
			sendForYou(true);
		}
	}
	// v1.4: the songs the host starts count in the history here (the
	// controlling device), so its own "For you" follows what is played.
	const auto song = currentSong();
	if (_remote.playing && !song.isEmpty()) {
		const auto played = SongKey(song);
		if (!played.isEmpty() && played != _recordedKey) {
			_recordedKey = played;
			MusicCastRecordPlayed(_session, SongForPlayer(_session, song));
		}
	}
	if (withQueue) {
		prefetch(_remote.queue);
	}
	if (_remote.hasNow) {
		prefetch(QJsonArray{ _remote.now });
	}
	checkLock();
	changed();
}

QJsonObject Manager::currentSong() const {
	if (_remote.hasNow) {
		return _remote.now;
	}
	return (_remote.index >= 0 && _remote.index < _remote.queue.size())
		? _remote.queue.at(_remote.index).toObject()
		: QJsonObject();
}

QString Manager::currentKey() const {
	const auto song = currentSong();
	return song.isEmpty() ? QString() : SongKey(song);
}

void Manager::lockFor(const QString &command, double value) {
	const auto move = (command == u"load"_q)
		|| (command == u"jump"_q)
		|| (command == u"next"_q)
		|| (command == u"prev"_q);
	_lock = Lock{
		.command = command,
		.sent = crl::now(),
		.index = _remote.index,
		.key = currentKey(),
		.position = value,
		.playing = (command == u"play"_q),
		.move = move,
	};
	_lockTimer.callOnce(move ? kChoiceAckMax : kLockTimeout);
}

// A state came: is the command of the remote done there?
void Manager::checkLock() {
	if (!_lock) {
		return;
	}
	const auto &lock = *_lock;
	const auto &c = lock.command;
	auto done = false;
	if (c == u"play"_q || c == u"pause"_q) {
		done = (_remote.playing == lock.playing);
		if (!done) {
			// The state was sent before the command got there: the
			// button stays as pressed until the host confirms it.
			_remote.playing = lock.playing;
		}
	} else if (c == u"seek"_q) {
		done = (std::abs(_remote.position - lock.position) < 5.);
	} else if (lock.move) {
		// v2.0: the host got the choice and its song really plays (the
		// one chosen, or the next one when it was not found there).
		done = (lock.seq > 0)
			&& (_remote.ack >= lock.seq)
			&& _remote.playing
			&& !_remote.buffering;
	} else {
		done = (_remote.index != lock.index) || (currentKey() != lock.key);
	}
	// No visible change after a while (the same position twice): any state
	// then ends the wait; a chosen song waits until it plays (or 30 s).
	if (done || (!lock.move && crl::now() - lock.sent > kLockSettle)) {
		unlock();
	}
}

void Manager::unlock() {
	_lockTimer.cancel();
	const auto lock = base::take(_lock);
	if (!lock) {
		return;
	}
	if (lock->move
		&& lock->seq > 0
		&& _remote.ack < lock->seq
		&& _beforeChosen) {
		// v2.0: the host never applied the choice: what it really plays is
		// shown again, not the chosen song as if it played.
		CastLog(u"choice s=%1 not applied there (ack %2): back"_q
			.arg(lock->seq)
			.arg(_remote.ack));
		const auto skipped = base::take(_skippedState);
		const auto ack = _remote.ack;
		_remote = *base::take(_beforeChosen);
		_remote.ack = ack;
		if (!skipped.isEmpty()) {
			_remote.lastSequence = qint64(skipped.value(u"s"_q).toDouble()) - 1;
			handleState(_linkId, skipped);
			return;
		}
	}
	_beforeChosen = std::nullopt;
	_skippedState = QJsonObject();
	changed();
}

// The messages of the songs are fetched once (for the covers and the
// take); a song asked once is not asked again.
void Manager::prefetch(const QJsonArray &queue) {
	auto songs = std::vector<IncomingSong>();
	for (const auto &value : queue) {
		const auto json = value.toObject();
		const auto song = SongFromJson(json);
		if (!song.peer || !song.msg) {
			continue;
		} else if (!_prefetched.emplace(SongKey(json)).second) {
			continue;
		}
		songs.push_back(song);
	}
	if (songs.empty()) {
		return;
	}
	resolve(std::move(songs), crl::guard(this, [=](
			std::vector<MusicCastSong>) {
		changed();
	}));
}

RemoteState Manager::remoteState() const {
	auto result = RemoteState();
	if (_mode != Mode::Remote) {
		return result;
	}
	if (_remote.hasNow && !_remote.queueOk) {
		// v1.5: the queue here is not the host's now: the song alone.
		result.queue.push_back(SongForPlayer(_session, _remote.now));
		result.index = 0;
		result.queueStale = true;
	} else {
		result.queue.reserve(_remote.queue.size());
		for (const auto &value : _remote.queue) {
			result.queue.push_back(
				SongForPlayer(_session, value.toObject()));
		}
		result.index = (_remote.index < int(result.queue.size()))
			? _remote.index
			: -1;
		if (_remote.hasNow && result.valid()) {
			// The song shown is "now" (the same song, its own data).
			result.queue[result.index] = SongForPlayer(
				_session,
				_remote.now);
		}
	}
	const auto duration = (_remote.duration > 0.)
		? _remote.duration
		: result.valid()
		? double(result.queue[result.index].duration)
		: 0.;
	result.duration = crl::time(duration * 1000);
	auto position = remotePosition();
	if (duration > 0.) {
		position = std::min(position, duration);
	}
	result.position = crl::time(position * 1000);
	result.playing = _remote.playing;
	result.liked = _remote.liked;
	result.volume = _remote.volume;
	result.locked = false; // v2.0: the controls never wait
	result.starting = _lock.has_value() && _lock->move;
	result.waiting = !result.valid()
		&& (_remote.lastSequence < 0)
		&& (crl::now() - _remoteSince < kFirstStateWait);
	if (result.starting) {
		// Nothing sounds there yet: every player (the karaoke, the media
		// keys) shows the chosen song at its start, not running.
		result.position = 0;
		result.playing = false;
	}
	return result;
}

void Manager::handleCommand(const QString &from, const QJsonObject &c) {
	if (_mode != Mode::Host || from != _linkId || !applyAck(c)) {
		return;
	}
	const auto what = c.value(u"c"_q).toString();
	if (what == u"play"_q) {
		MusicCastSetPlaying(_session, true);
	} else if (what == u"pause"_q) {
		MusicCastSetPlaying(_session, false);
	} else if (what == u"next"_q) {
		MusicCastNext(_session);
	} else if (what == u"prev"_q) {
		MusicCastPrevious(_session);
	} else if (what == u"seek"_q) {
		MusicCastSeek(
			_session,
			crl::time(CommandValue(c) * 1000));
	} else if (what == u"jump"_q) {
		MusicCastJump(_session, c.value(u"i"_q).toInt() + _sentOffset);
	} else if (what == u"sync"_q) {
		// v1.5: the remote's queue differs: the whole one again.
		CastLog(u"sync: the full state"_q);
		_lastSentQueue = QJsonArray();
	} else if (what == u"vol"_q) {
		// v2.1: the volume line of the remote.
		const auto value = std::clamp(
			c.value(u"val"_q).toDouble(),
			0.,
			1.);
		_applyingVolume = true;
		Core::App().settings().setSongVolume(value);
		Media::Player::mixer()->setSongVolume(value);
		_applyingVolume = false;
		Core::App().saveSettingsDelayed();
	} else if (what == u"repeat"_q) {
		// v2.0: the repeat button of the remote.
		const auto mode = CommandValue(c)
			? Media::RepeatMode::One
			: Media::RepeatMode::None;
		auto &settings = Core::App().settings();
		if (settings.playerRepeatMode() != mode) {
			_applyingRepeat = true;
			settings.setPlayerRepeatMode(mode);
			_applyingRepeat = false;
			Core::App().saveSettingsDelayed();
		}
	} else if (what == u"like"_q) {
		// The heart of the remote: as the own heart of this device.
		const auto state = Media::Player::instance()->getState(Type::Song);
		const auto active = state.id
			&& !Media::Player::IsStoppedOrStopping(state.state);
		if (const auto document = active ? state.id.audio() : nullptr) {
			const auto want = (CommandValue(c) != 0.);
			auto &saved = _session->data().savedMusic();
			if (want && !saved.has(document)) {
				saved.save(document, Data::FileOrigin(state.id.contextId()));
			} else if (!want && saved.has(document)) {
				saved.remove(document);
			}
		}
	} else if (what == u"load"_q) {
		// Chosen on the remote: its list replaces the queue here.
		const auto q = c.value(u"q"_q).toArray();
		if (!q.isEmpty()) {
			playReceived(
				q,
				c.value(u"i"_q).toInt(),
				c.value(u"pos"_q).toDouble(),
				true,
				false);
		}
	}
	scheduleState();
}

void Manager::handleBye(const QString &from, const QJsonObject &c) {
	if (_mode == Mode::None || from != _linkId) {
		return;
	}
	if (_mode == Mode::Host && c.value(u"take"_q).toBool()) {
		// The remote takes the music: here it stops (and a song still
		// being found or loaded does not start later).
		MusicCastStop(_session);
	}
	endLink(c.value(u"take"_q).toBool() ? u"bye, take"_q : u"bye"_q);
}

void Manager::startLink(Mode mode, const QString &id, const QString &name) {
	CastLog(u"link start (%1) with %2"_q
		.arg(mode == Mode::Host ? u"host"_q : u"remote"_q)
		.arg(id));
	_stateRetry.cancel();
	_stateInFlight = _stateDirty = _pinged = false;
	_outgoing.clear();
	_resendTimer.cancel();
	_stuckTimer.cancel();
	_ackIn = 0;
	_wasConnected = true;
	_connectionTimer.callEach(2000);
	_mode = mode;
	_linkId = id;
	_linkName = name;
	_lastHeard = crl::now();
	_lastSentQueue = QJsonArray();
	_lastSentQueueKey = QString();
	_recordedKey = QString();
	_sentOffset = 0;
	if (mode == Mode::Host) {
		_watchdog.cancel();
		_heartbeat.callOnce(kHeartbeat);
	} else {
		_heartbeat.cancel();
		_stateTimer.cancel();
		_watchdog.callEach(5000);
	}
	changed();
}

void Manager::endLink(const QString &reason) {
	const auto was = _mode;
	if (was != Mode::None) {
		CastLog(u"link end (%1) with %2: %3"_q
			.arg(was == Mode::Host ? u"host"_q : u"remote"_q)
			.arg(_linkId)
			.arg(reason.isEmpty() ? u"-"_q : reason));
	}
	_stateRetry.cancel();
	_stateInFlight = _stateDirty = _pinged = false;
	_forYouTimer.cancel();
	if (!_outgoing.empty()) {
		CastLog(u"%1 pending dropped"_q.arg(_outgoing.size()));
	}
	_outgoing.clear();
	_resendTimer.cancel();
	_stuckTimer.cancel();
	_connectionTimer.cancel();
	_ackIn = 0;
	// v1.4: the "For you" of the link is already the own one here: it
	// stays, nothing swaps back.
	_hostForYou = QJsonArray();
	_mode = Mode::None;
	_linkId = QString();
	_linkName = QString();
	_remote = Remote();
	_volumePending = -1.;
	_volumeTimer.cancel();
	_lock = std::nullopt;
	_lockTimer.cancel();
	_heartbeat.cancel();
	_stateTimer.cancel();
	_watchdog.cancel();
	if (_sheet && _sheetMode == was && was != Mode::None) {
		closeSheet();
	}
	changed();
}

void Manager::sendBye(bool take) {
	if (_mode == Mode::None) {
		return;
	}
	send(QJsonObject{
		{ u"t"_q, u"bye"_q },
		{ u"to"_q, _linkId },
		{ u"take"_q, take },
	});
}

void Manager::checkHost() {
	if (_mode != Mode::Remote) {
		_watchdog.cancel();
		return;
	}
	const auto silence = crl::now() - _lastHeard;
	if (silence > kHostLost - kPingBefore && !_pinged) {
		// Quiet for long: asked once ("who", it answers "here") before
		// the link is given up.
		_pinged = true;
		_lastHeard = std::max(
			_lastHeard,
			crl::now() - (kHostLost - kPingBefore));
		CastLog(u"silent %1 s: who"_q.arg(silence / 1000));
		send(QJsonObject{ { u"t"_q, u"who"_q } });
		catchUp(u"silent"_q);
		return;
	}
	if (silence > kHostLost) {
		const auto name = _linkName;
		endLink(u"lost, %1 s silent"_q.arg(silence / 1000));
		const auto text = Tr(u"Связь с %1 потеряна"_q).arg(name);
		toast(text);
		const auto controller = window();
		if (!controller || !controller->widget()->isActiveWindow()) {
			notify(Tr(u"Слушать на устройстве"_q), text);
		}
	}
}

void Manager::scheduleState() {
	if (_mode != Mode::Host) {
		return;
	} else if (_stateInFlight) {
		_stateDirty = true;
	} else if (!_stateTimer.isActive() && !_stateRetry.isActive()) {
		_stateTimer.callOnce(kStateDelay);
	}
}

void Manager::sendState() {
	if (_mode != Mode::Host) {
		return;
	}
	_stateTimer.cancel();
	if (_stateInFlight) {
		// The latest goes when the one on the way is done.
		_stateDirty = true;
		return;
	}
	{
		// Through our server there is no limit of messages: no gap (v1.9).
		const auto viaRelay = relayUsable() && _relayOnline.contains(_linkId);
		const auto allowed = std::max(
			_floodUntil,
			_lastStateAt + (viaRelay ? crl::time(0) : kStateGap));
		const auto left = allowed - crl::now();
		if (left > 0) {
			_stateTimer.callOnce(left);
			return;
		}
	}
	_stateRetry.cancel();
	const auto now = MusicCastCurrent(_session);
	auto command = QJsonObject{
		{ u"t"_q, u"state"_q },
		{ u"to"_q, _linkId },
	};
	const auto queue = QueueToJson(_session, now.queue);
	const auto withQueue = (queue != _lastSentQueue);
	if (withQueue) {
		command.insert(u"q"_q, queue);
	}
	command.insert(u"i"_q, now.index - (withQueue ? 0 : _sentOffset));
	// v1.5: the song itself, always (the remote shows it, not q[i]).
	command.insert(
		u"now"_q,
		(now.index >= 0 && now.index < int(now.queue.size()))
			? QJsonValue(SongToJson(_session, now.queue[now.index]))
			: QJsonValue(QJsonValue::Null));
	// The place at this moment: the last one of the player run on to now
	// (the state may go a little after the player told it).
	auto position = now.position;
	if (now.playing
		&& now.document
		&& now.document == _hostDocument
		&& _hostPositionAt
		&& crl::now() - _hostPositionAt < 5000) {
		position = std::max(
			position,
			_hostPosition + (crl::now() - _hostPositionAt));
	}
	auto duration = now.duration;
	if (duration <= 0 && now.document) {
		duration = now.document->duration();
	}
	if (duration <= 0 && now.index >= 0 && now.index < int(now.queue.size())) {
		duration = crl::time(now.queue[now.index].duration) * 1000;
	}
	if (duration > 0) {
		position = std::min(position, duration);
	}
	command.insert(u"pos"_q, std::round(position / 100.) / 10.);
	command.insert(
		u"dur"_q,
		qint64((std::max(duration, crl::time(0)) + 500) / 1000));
	command.insert(u"play"_q, now.playing);
	if (now.starting) {
		command.insert(u"buf"_q, true);
	}
	command.insert(u"atms"_q, SyncedMs());
	// v1.6: the key of the "For you" shown here (the remote's list).
	command.insert(u"fyk"_q, ForYouKey(_hostForYou));
	command.insert(
		u"lk"_q,
		now.document && _session->data().savedMusic().has(now.document));
	// v1.7: the highest "s" of the remote applied here.
	command.insert(u"ack"_q, _ackIn);
	command.insert(
		u"rp"_q,
		(Core::App().settings().playerRepeatMode() == Media::RepeatMode::One)
			? 1
			: 0);
	command.insert(
		u"vol"_q,
		std::round(Core::App().settings().songVolume() * 100.) / 100.);
	_stateInFlight = true;
	_stateDirty = false;
	_lastStateAt = crl::now();
	const auto sendId = ++_stateSendId;
	_stuckTimer.callOnce(kStuckSend);
	struct Sent {
		QJsonArray queue;
		int offset = 0;
		QString key;
	};
	const auto sentQueue = std::make_shared<std::optional<Sent>>();
	if (!withQueue) {
		command.insert(u"qk"_q, _lastSentQueueKey);
	}
	const auto weak = base::make_weak(this);
	const auto [sent, index] = send(command, [=](bool ok, int wait) {
		if (!weak || sendId != _stateSendId) {
			return; // Counted as failed (stuck), sent again since.
		}
		_stuckTimer.cancel();
		_stateInFlight = false;
		if (_mode != Mode::Host) {
			return;
		} else if (!ok) {
			// Never dropped: the latest state again a bit later.
			_stateRetry.callOnce(wait > 0
				? crl::time(wait) * 1000
				: kRetryDelay);
			return;
		}
		if (*sentQueue) {
			// Only a state that went counts: else the queue goes again.
			_sentOffset = (*sentQueue)->offset;
			_lastSentQueue = (*sentQueue)->queue;
			_lastSentQueueKey = (*sentQueue)->key;
		}
		if (_stateDirty) {
			_stateDirty = false;
			scheduleState();
		}
	});
	if (withQueue) {
		// Cut to fit: the whole queue goes again with the next state, the
		// indices of the remote stay right.
		*sentQueue = Sent{
			.queue = (sent.size() == queue.size()) ? queue : QJsonArray(),
			.offset = now.index - index,
			.key = QueueKey(sent),
		};
	}
	// While it plays, every 15 s: the seconds of the remote stay in step.
	_heartbeat.callOnce(now.playing ? kHeartbeatPlaying : kHeartbeat);
}

void Manager::watchPlayer() {
	const auto player = Media::Player::instance();
	player->updatedNotifier(
	) | rpl::filter([](const Media::Player::TrackState &state) {
		return (state.id.type() == Type::Song);
	}) | rpl::on_next([=](const Media::Player::TrackState &state) {
		const auto active = state.id
			&& !Media::Player::IsStoppedOrStopping(state.state);
		const auto playing = active
			&& Media::Player::ShowPauseIcon(state.state);
		const auto document = active ? state.id.audio() : nullptr;
		const auto position = (active && state.frequency > 0)
			? (state.position * 1000 / state.frequency)
			: crl::time(0);
		const auto now = crl::now();
		if (_mode == Mode::Host) {
			const auto expected = _hostPosition
				+ (_hostPlaying ? (now - _hostPositionAt) : 0);
			if (document != _hostDocument
				|| playing != _hostPlaying
				|| std::abs(position - expected) > 2500) {
				scheduleState();
			}
		} else if (_mode == Mode::Remote && playing) {
			if (!_localPlaying && now - _remoteSince > kLocalPlayGrace) {
				// A song started here some other way (a chat, the
				// profile): it is stopped and plays on the host.
				loadStarted(state);
			} else {
				Media::Player::instance()->pause(Type::Song);
			}
		}
		_hostDocument = document;
		_hostPlaying = playing;
		_hostPosition = position;
		_hostPositionAt = now;
		_localPlaying = playing;
	}, _lifetime);
	player->trackChanged(
	) | rpl::filter(rpl::mappers::_1 == Type::Song) | rpl::on_next([=] {
		if (_mode == Mode::Host) {
			scheduleState();
		}
	}, _lifetime);
}

void Manager::resolve(
		std::vector<IncomingSong> songs,
		Fn<void(std::vector<MusicCastSong>)> done) {
	struct State {
		int waiting = 0;
		bool finished = false;
	};
	const auto state = std::make_shared<State>();
	const auto session = _session;
	const auto finish = [=] {
		if (state->finished) {
			return;
		}
		state->finished = true;
		auto result = std::vector<MusicCastSong>();
		result.reserve(songs.size());
		for (const auto &song : songs) {
			const auto loaded = song.peer
				&& song.msg
				&& session->data().message(song.peer, song.msg);
			result.push_back(MusicCastSong{
				.id = loaded ? FullMsgId(song.peer, song.msg) : FullMsgId(),
				.performer = song.performer,
				.title = song.title,
				.duration = song.duration,
			});
		}
		done(std::move(result));
	};
	auto common = QVector<MTPInputMessage>();
	auto byChannel = base::flat_map<
		not_null<ChannelData*>,
		QVector<MTPInputMessage>>();
	auto &owner = _session->data();
	for (const auto &song : songs) {
		if (!song.peer || !song.msg || owner.message(song.peer, song.msg)) {
			continue;
		}
		const auto id = MTP_inputMessageID(MTP_int(int(song.msg.bare)));
		if (const auto channelId = peerToChannel(song.peer)) {
			const auto channel = owner.channel(channelId);
			if (!channel->accessHash() && song.hash) {
				channel->setAccessHash(song.hash);
			}
			if (channel->accessHash()) {
				byChannel[channel].push_back(id);
			}
		} else {
			if (const auto userId = peerToUser(song.peer)) {
				const auto user = owner.user(userId);
				if (!user->accessHash() && song.hash) {
					user->setAccessHash(song.hash);
				}
			}
			common.push_back(id);
		}
	}
	const auto requestChunks = [&](
			ChannelData *channel,
			const QVector<MTPInputMessage> &ids) {
		for (auto from = 0; from < ids.size(); from += 100) {
			const auto chunk = ids.mid(from, 100);
			++state->waiting;
			const auto received = [=](const MTPmessages_Messages &result) {
				session->data().processExistingMessages(channel, result);
				if (!--state->waiting) {
					finish();
				}
			};
			const auto failed = [=] {
				if (!--state->waiting) {
					finish();
				}
			};
			if (channel) {
				_session->api().request(MTPchannels_GetMessages(
					channel->inputChannel(),
					MTP_vector<MTPInputMessage>(chunk)
				)).done(received).fail(failed).send();
			} else {
				_session->api().request(MTPmessages_GetMessages(
					MTP_vector<MTPInputMessage>(chunk)
				)).done(received).fail(failed).send();
			}
		}
	};
	requestChunks(nullptr, common);
	for (const auto &[channel, ids] : byChannel) {
		requestChunks(channel, ids);
	}
	if (!state->waiting) {
		finish();
	} else {
		base::call_delayed(kResolveTimeout, this, finish);
	}
}

void Manager::openSheet() {
	if (_sheet) {
		return;
	}
	if (_mode == Mode::Remote) {
		showRemoteSheet();
	} else if (_mode == Mode::Host) {
		showHostSheet();
	} else {
		showDevicesSheet();
	}
}

void Manager::closeSheet() {
	_sheetMode = Mode::None;
	if (const auto box = base::take(_sheet)) {
		box->closeBox();
	}
}

void Manager::showDevicesSheet() {
	const auto controller = window();
	if (!controller) {
		return;
	}
	_devices.clear();
	_searchStarted = crl::now();
	send(QJsonObject{
		{ u"t"_q, u"who"_q },
		{ u"n"_q, Self().name },
		{ u"p"_q, u"pc"_q },
	});
	auto owned = Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(Px(420));
		box->setTitle(rpl::single(Tr(u"Слушать на устройстве"_q)));
		box->addRow(
			object_ptr<DevicesList>(box, this),
			style::margins(0, 0, 0, 0));
		box->addButton(rpl::single(Tr(u"Закрыть"_q)), [=] {
			box->closeBox();
		});
	});
	_sheet = owned.data();
	_sheetMode = Mode::None;
	controller->show(std::move(owned));
	_updates.fire({});
}

void Manager::showRemoteSheet() {
	const auto controller = window();
	if (!controller) {
		return;
	}
	auto owned = Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(Px(420));
		box->setTitle(rpl::single(Tr(u"Играет на %1"_q).arg(_linkName)));
		box->addRow(
			object_ptr<RemotePanel>(box, this),
			style::margins(0, 0, 0, 0));
		box->addButton(rpl::single(Tr(u"Забрать сюда"_q)), crl::guard(this, [=] {
			take();
		}));
		box->addButton(rpl::single(Tr(u"Отключиться"_q)), crl::guard(this, [=] {
			disconnect();
		}));
	});
	_sheet = owned.data();
	_sheetMode = Mode::Remote;
	controller->show(std::move(owned));
}

void Manager::showHostSheet() {
	const auto controller = window();
	if (!controller) {
		return;
	}
	auto owned = Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Tr(u"Слушать на устройстве"_q)));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(Tr(u"Управляет %1"_q).arg(_linkName)),
			st::boxLabel));
		box->addButton(rpl::single(Tr(u"Отключить"_q)), crl::guard(this, [=] {
			disconnect();
		}));
		box->addButton(rpl::single(Tr(u"Закрыть"_q)), [=] {
			box->closeBox();
		});
	});
	_sheet = owned.data();
	_sheetMode = Mode::Host;
	controller->show(std::move(owned));
}

void Manager::castTo(const QString &id) {
	if (_pending) {
		return;
	}
	const auto i = ranges::find(_devices, id, &Device::id);
	if (i == end(_devices)) {
		return;
	}
	// v1.4: the queue of this device goes, playing or not (the last one it
	// has), and its "For you".
	const auto now = MusicCastLast(_session);
	const auto name = i->name;
	const auto has = (now.index >= 0 && now.index < int(now.queue.size()));
	const auto forYou = ownForYou();
	auto command = QJsonObject{
		{ u"t"_q, u"cast"_q },
		{ u"to"_q, id },
		{ u"n"_q, Self().name },
	};
	if (has) {
		command.insert(u"q"_q, QueueToJson(_session, now.queue));
		command.insert(u"i"_q, now.index);
		command.insert(u"pos"_q, qint64(now.position / 1000));
		command.insert(u"play"_q, now.playing);
	} else {
		// No queue here at all: "make me your remote".
		command.insert(u"q"_q, QJsonArray());
	}
	command.insert(u"fy"_q, forYou);
	const auto [queue, index] = send(command);
	_pending = Pending{
		.id = id,
		.name = name,
		.queue = queue,
		.index = index,
		.position = double(now.position / 1000),
		.duration = double(now.duration / 1000),
		.playing = now.playing,
		.forYou = forYou,
	};
	_pendingTimer.callOnce(kAnswerTimeout);
	_updates.fire({});
}

void Manager::command(const QString &c, double value) {
	if (_mode != Mode::Remote) {
		// v2.0: a command is never held back by the one before it (the
		// newer one of the same kind replaces it on the way).
		return;
	} else if (c == u"jump"_q && _remote.hasNow && !_remote.queueOk) {
		// The queue here is not the host's: the index would be wrong.
		CastLog(u"jump ignored: the queue is being synced"_q);
		return;
	}
	lockFor(c, value);
	auto command = QJsonObject{
		{ u"t"_q, u"cmd"_q },
		{ u"to"_q, _linkId },
		{ u"c"_q, c },
	};
	if (c == u"seek"_q) {
		command.insert(u"val"_q, qint64(value)); // v2.0: "v" is the version
		_remote.position = value;
		_remote.at = _remote.receivedAt = base::unixtime::now();
		_remote.atMs = _remote.receivedMs = 0;
		_remote.received = crl::now();
	} else if (c == u"jump"_q) {
		command.insert(u"i"_q, int(value));
	}
	if ((c == u"jump"_q || c == u"next"_q || c == u"prev"_q)
		&& _remote.queueOk
		&& !_remote.queue.isEmpty()) {
		// v2.0: the chosen song shows at once (previous after the first
		// seconds starts the same song again, as the players do).
		const auto to = (c == u"jump"_q)
			? int(value)
			: (c == u"next"_q)
			? (_remote.index + 1)
			: (remotePosition() > 3.)
			? _remote.index
			: (_remote.index - 1);
		if (to >= 0 && to < _remote.queue.size()) {
			showChosen(to);
		}
	} else if (c == u"play"_q || c == u"pause"_q) {
		// Shown at once (next / previous / jump wait for the state of the
		// host, the song shown does not run ahead).
		_remote.position = remotePosition();
		_remote.at = _remote.receivedAt = base::unixtime::now();
		_remote.atMs = _remote.receivedMs = 0;
		_remote.received = crl::now();
		_remote.playing = (c == u"play"_q);
	}
	const auto seq = sendAcked(command);
	if (_lock) {
		_lock->seq = seq;
	}
	changed();
}

// The heart: shown at once, the state of the host confirms it.
void Manager::like(bool liked) {
	if (_mode != Mode::Remote || _remote.index < 0) {
		return;
	}
	_likeSeq = sendAcked(QJsonObject{
		{ u"t"_q, u"cmd"_q },
		{ u"to"_q, _linkId },
		{ u"c"_q, u"like"_q },
		{ u"val"_q, liked ? 1 : 0 }, // v2.0: "v" is the version
	});
	_remote.liked = liked;
	changed();
}

void Manager::volume(double value) {
	if (_mode != Mode::Remote) {
		return;
	}
	_remote.volume = std::clamp(value, 0., 1.);
	_volumePending = _remote.volume;
	if (!_volumeTimer.isActive()) {
		sendVolume();
		_volumeTimer.callOnce(200);
	}
	changed();
}

void Manager::sendVolume() {
	if (_mode != Mode::Remote || _volumePending < 0.) {
		_volumePending = -1.;
		return;
	}
	_volumeSeq = sendAcked(QJsonObject{
		{ u"t"_q, u"cmd"_q },
		{ u"to"_q, _linkId },
		{ u"c"_q, u"vol"_q },
		{ u"val"_q, std::round(_volumePending * 100.) / 100. },
	});
	_volumePending = -1.;
}

void Manager::take() {
	if (_mode != Mode::Remote) {
		return;
	}
	const auto remote = _remote;
	auto position = remote.position;
	if (remote.playing) {
		position += std::max(
			qint64(base::unixtime::now()) - qint64(remote.at),
			qint64(0));
	}
	if (remote.duration > 0.) {
		position = std::min(position, remote.duration);
	}
	sendBye(true);
	endLink(u"take here"_q);
	if (remote.index < 0 || remote.index >= remote.queue.size()) {
		return;
	}
	const auto weak = base::make_weak(this);
	resolve(QueueFromJson(remote.queue), [=](
			std::vector<MusicCastSong> songs) {
		if (!weak || songs.empty()) {
			return;
		}
		MusicCastPlay(
			_session,
			std::move(songs),
			remote.index,
			crl::time(position * 1000),
			true,
			true);
	});
}

void Manager::disconnect() {
	sendBye(false);
	endLink(u"disconnect"_q);
}

DevicesList::DevicesList(QWidget *parent, not_null<Manager*> manager)
: RpWidget(parent)
, _manager(manager)
, _spin([=] { refresh(); }) {
	setMouseTracking(true);
	resize(Px(420), Px(64));
	_spin.start();
	manager->updates() | rpl::on_next([=] {
		refresh();
	}, lifetime());
	refresh();
}

void DevicesList::refresh() {
	const auto &devices = _manager->devices();
	const auto elapsed = _manager->searchElapsed();
	const auto spinner = (elapsed < kSearchSpinner)
		|| (devices.empty() && elapsed < kSearchEmpty);
	if (!spinner && _spin.animating()) {
		_spin.stop();
	}
	auto height = Px(8) + int(devices.size()) * Px(56);
	if (spinner) {
		height += Px(44);
	} else if (devices.empty()) {
		height += Px(64);
	}
	if (!_manager->waitingName().isEmpty()) {
		height += Px(36);
	}
	height += Px(8);
	if (height != this->height()) {
		resize(width(), height);
	}
	update();
}

void DevicesList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	_rows.clear();
	const auto &devices = _manager->devices();
	const auto elapsed = _manager->searchElapsed();
	const auto spinner = (elapsed < kSearchSpinner)
		|| (devices.empty() && elapsed < kSearchEmpty);
	const auto waiting = _manager->waitingName();
	const auto pad = st::boxRowPadding.left();
	const auto inner = width() - 2 * pad;
	auto top = Px(8);
	const auto nameFont = FontOf(st::semiboldFont, 14);
	const auto subFont = FontOf(st::normalFont, 12);
	for (const auto &device : devices) {
		const auto row = QRect(Px(8), top, width() - Px(16), Px(56));
		const auto over = row.contains(_mouse) && waiting.isEmpty();
		const auto chosen = (device.name == waiting);
		if (over || chosen) {
			p.setPen(Qt::NoPen);
			p.setBrush(over ? st::windowBgOver : st::windowBgRipple);
			p.drawRoundedRect(QRectF(row).adjusted(0, Px(2), 0, -Px(2)), Px(10), Px(10));
		}
		const auto icon = QRectF(pad, top + Px(14), Px(28), Px(28));
		PaintDeviceIcon(
			p,
			icon,
			(device.platform == u"android"_q),
			device.playing
				? st::windowActiveTextFg->c
				: st::windowSubTextFg->c);
		const auto textLeft = pad + Px(44);
		const auto textWidth = inner - Px(44);
		p.setFont(nameFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(textLeft, top + Px(8), textWidth, Px(20)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(nameFont).elidedText(device.name, Qt::ElideRight, textWidth));
		const auto what = device.now.isEmpty()
			? Tr(u"Ничего не играет"_q)
			: SongLine(device.now);
		p.setFont(subFont);
		p.setPen(device.playing ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(
			QRect(textLeft, top + Px(29), textWidth, Px(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(subFont).elidedText(what, Qt::ElideRight, textWidth));
		_rows.emplace_back(row, device.id);
		top += Px(56);
	}
	if (spinner) {
		const auto center = QPointF(pad + Px(14), top + Px(22));
		auto pen = QPen(st::windowActiveTextFg, Px(2));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const auto turn = int((crl::now() % 1000) * 360 / 1000);
		p.drawArc(
			QRectF(center.x() - Px(9), center.y() - Px(9), Px(18), Px(18)),
			-turn * 16,
			270 * 16);
		p.setFont(subFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(pad + Px(44), top, inner - Px(44), Px(44)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Tr(u"Ищем устройства…"_q));
		top += Px(44);
	} else if (devices.empty()) {
		p.setFont(FontOf(st::normalFont, 13));
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(pad, top, inner, Px(64)),
			Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap,
			Tr(u"Других открытых устройств нет. Откройте TGMusic на телефоне или компьютере с этим же аккаунтом."_q));
		top += Px(64);
	}
	if (!waiting.isEmpty()) {
		p.setFont(subFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(pad, top, inner, Px(36)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Tr(u"Ждём ответа на %1…"_q).arg(waiting));
	}
}

void DevicesList::mouseMoveEvent(QMouseEvent *e) {
	_mouse = e->pos();
	const auto over = _manager->waitingName().isEmpty()
		&& ranges::any_of(_rows, [&](const auto &row) {
			return row.first.contains(_mouse);
		});
	setCursor(over ? style::cur_pointer : style::cur_default);
	update();
}

void DevicesList::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	for (const auto &[rect, id] : _rows) {
		if (rect.contains(e->pos())) {
			_manager->castTo(id);
			return;
		}
	}
}

void DevicesList::leaveEventHook(QEvent *e) {
	_mouse = QPoint(-1, -1);
	update();
}

RemotePanel::RemotePanel(QWidget *parent, not_null<Manager*> manager)
: RpWidget(parent)
, _manager(manager)
, _timer([=] { update(); }) {
	setMouseTracking(true);
	resize(Px(420), Px(200));
	_timer.callEach(500);
	manager->updates() | rpl::on_next([=] {
		refresh();
	}, lifetime());
	MusicCovers::Updates() | rpl::on_next([=] {
		update();
	}, lifetime());
	refresh();
}

void RemotePanel::refresh() {
	// Always the same height: the header, the buttons, and the place of
	// six rows of the queue (a longer queue scrolls in it).
	const auto height = Px(178) + Px(30) + 6 * Px(44) + Px(8);
	if (height != this->height()) {
		resize(width(), height);
	}
	update();
}

void RemotePanel::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	_hits.clear();
	const auto manager = _manager;
	const auto session = manager->session();
	const auto remote = manager->remoteState();
	const auto pad = st::boxRowPadding.left();
	const auto inner = width() - 2 * pad;
	const auto has = remote.valid();
	const auto waiting = remote.waiting;
	const auto song = has ? remote.queue[remote.index] : MusicCastSong();
	const auto locked = remote.locked;
	auto top = Px(6);

	// The cover at the left, the names at its right.
	const auto coverSize = Px(72);
	const auto cover = QRect(pad, top, coverSize, coverSize);
	if (waiting) {
		MusicCovers::PaintSkeleton(p, cover, Px(10), this);
	} else {
		MusicCovers::PaintLoading(
			p,
			cover,
			has ? SongCover(session, song) : QImage(),
			Px(10),
			has ? (song.performer + '|' + song.title) : QString(),
			this);
	}
	const auto textLeft = cover.right() + Px(14);
	const auto textWidth = width() - pad - textLeft;
	const auto titleFont = FontOf(st::semiboldFont, 15);
	const auto subFont = FontOf(st::normalFont, 12);
	const auto title = has ? song.title : Tr(u"Ничего не играет"_q);
	if (waiting) {
		MusicCovers::PaintSkeleton(p, QRect(textLeft, top + Px(18), textWidth * 3 / 5, Px(14)), Px(7), this);
		MusicCovers::PaintSkeleton(p, QRect(textLeft, top + Px(41), textWidth * 2 / 5, Px(11)), Px(5), this);
	} else {
		p.setFont(titleFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(textLeft, top + Px(14), textWidth, Px(22)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(titleFont).elidedText(title, Qt::ElideRight, textWidth));
	}
	if (has) {
		p.setFont(subFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(textLeft, top + Px(38), textWidth, Px(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(subFont).elidedText(
				song.performer,
				Qt::ElideRight,
				textWidth));
	}
	top += coverSize + Px(14);

	// The seek line, running on from the last state.
	const auto position = remote.position / 1000.;
	const auto duration = remote.duration / 1000.;
	const auto progress = (duration > 0.)
		? std::clamp(position / duration, 0., 1.)
		: 0.;
	const auto seek = QRect(pad, top, inner, Px(4));
	p.setOpacity(locked ? 0.4 : 1.);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgRipple);
	p.drawRoundedRect(QRectF(seek), Px(2), Px(2));
	p.setBrush(st::windowActiveTextFg);
	p.drawRoundedRect(
		QRectF(seek.x(), seek.y(), seek.width() * progress, seek.height()),
		Px(2),
		Px(2));
	p.setOpacity(1.);
	if (has && duration > 0.) {
		if (!locked) {
			_hits.push_back({ seek.marginsAdded({ 0, Px(8), 0, Px(8) }), [=] {
				const auto x = std::clamp(
					(_mouse.x() - seek.x()) / double(std::max(seek.width(), 1)),
					0.,
					1.);
				manager->command(u"seek"_q, std::floor(x * duration));
			} });
		}
		p.setFont(FontOf(st::normalFont, 11));
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(pad, top + Px(8), inner, Px(16)), Qt::AlignLeft, TimeText(position));
		p.drawText(QRect(pad, top + Px(8), inner, Px(16)), Qt::AlignRight, TimeText(duration));
	}
	top += Px(30);

	// Previous, play / pause, next: dimmed until the host confirms the
	// last command.
	const auto center = width() / 2;
	const auto play = QRect(center - Px(24), top, Px(48), Px(48));
	const auto prev = QRect(play.x() - Px(56), top + Px(8), Px(32), Px(32));
	const auto next = QRect(play.right() + Px(24), top + Px(8), Px(32), Px(32));
	p.setOpacity(locked ? 0.4 : 1.);
	PaintPlay(p, QRectF(play), remote.playing, !locked && play.contains(_mouse));
	PaintSkip(p, QRectF(prev), false, (!locked && prev.contains(_mouse)) ? st::windowBoldFg->c : st::windowSubTextFg->c);
	PaintSkip(p, QRectF(next), true, (!locked && next.contains(_mouse)) ? st::windowBoldFg->c : st::windowSubTextFg->c);
	p.setOpacity(1.);
	if (!locked) {
		const auto playing = remote.playing;
		_hits.push_back({ play, [=] {
			manager->command(playing ? u"pause"_q : u"play"_q);
		} });
		_hits.push_back({ prev, [=] { manager->command(u"prev"_q); } });
		_hits.push_back({ next, [=] { manager->command(u"next"_q); } });
	}
	top += Px(64);

	// The queue of the host: a tap plays that song there.
	if (remote.queue.empty() && !waiting) {
		return;
	}
	p.setFont(FontOf(st::semiboldFont, 13));
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(pad, top, inner, Px(24)), Qt::AlignLeft | Qt::AlignVCenter, Tr(u"Очередь"_q));
	top += Px(30);
	const auto nameFont = FontOf(st::normalFont, 13);
	const auto dimFont = FontOf(st::normalFont, 11);
	const auto rowHeight = Px(44);
	_listRect = QRect(0, top, width(), std::max(height() - top - Px(4), rowHeight));
	const auto full = int(remote.queue.size()) * rowHeight;
	const auto maxScroll = std::max(full - _listRect.height(), 0);
	if (remote.index != _listIndex) {
		// The playing song is kept in sight when it changes.
		_listIndex = remote.index;
		if (remote.index >= 0) {
			const auto y = remote.index * rowHeight;
			if (y < _listScroll) {
				_listScroll = y;
			} else if (y + rowHeight > _listScroll + _listRect.height()) {
				_listScroll = y + rowHeight - _listRect.height();
			}
		}
	}
	_listScroll = std::clamp(_listScroll, 0, maxScroll);
	p.save();
	p.setClipRect(_listRect);
	top = _listRect.y() - _listScroll;
	if (waiting || remote.queueStale) {
		// The queue is on its way: the shapes of its rows.
		const auto from = int(remote.queue.size());
		for (auto i = from; i != 6; ++i) {
			const auto y = top + i * rowHeight;
			const auto room = width() - 2 * pad - Px(42);
			MusicCovers::PaintSkeleton(p, QRect(pad, y + Px(6), Px(32), Px(32)), Px(6), this);
			MusicCovers::PaintSkeleton(p, QRect(pad + Px(42), y + Px(9), room * (6 - i % 3) / 10, Px(11)), Px(5), this);
			MusicCovers::PaintSkeleton(p, QRect(pad + Px(42), y + Px(26), room * (3 + i % 2) / 10, Px(9)), Px(4), this);
		}
	}
	for (auto i = 0; i < int(remote.queue.size()); ++i) {
		const auto row = QRect(Px(8), top, width() - Px(16), rowHeight);
		top += rowHeight;
		if (!row.intersects(_listRect)) {
			continue;
		}
		const auto &entry = remote.queue[i];
		const auto current = (i == remote.index);
		const auto over = !locked && row.contains(_mouse);
		if (over || current) {
			p.setPen(Qt::NoPen);
			p.setBrush(over ? st::windowBgOver : st::windowBgRipple);
			p.drawRoundedRect(QRectF(row).adjusted(0, Px(1), 0, -Px(1)), Px(8), Px(8));
		}
		const auto mini = QRect(pad, row.y() + Px(6), Px(32), Px(32));
		MusicCovers::PaintLoading(p, mini, SongCover(session, entry), Px(6), entry.performer + '|' + entry.title, this);
		const auto left = mini.right() + Px(10);
		const auto room = width() - pad - left;
		p.setFont(nameFont);
		p.setPen(current ? st::windowActiveTextFg : st::windowBoldFg);
		p.drawText(
			QRect(left, row.y() + Px(4), room, Px(20)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(nameFont).elidedText(entry.title, Qt::ElideRight, room));
		p.setFont(dimFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(left, row.y() + Px(23), room, Px(16)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(dimFont).elidedText(entry.performer, Qt::ElideRight, room));
		if (!current && !locked) {
			_hits.push_back({ row.intersected(_listRect), [=] {
				manager->command(u"jump"_q, i);
			} });
		}
	}
	p.restore();
	if (maxScroll > 0) {
		// A thin scroll bar at the right of the queue.
		const auto barHeight = std::max(
			_listRect.height() * _listRect.height() / full,
			Px(24));
		const auto barTop = _listRect.y()
			+ (_listRect.height() - barHeight) * _listScroll / maxScroll;
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgRipple);
		p.drawRoundedRect(
			QRectF(width() - Px(5), barTop, Px(3), barHeight),
			1.5,
			1.5);
	}
}

void RemotePanel::wheelEvent(QWheelEvent *e) {
	if (!_listRect.contains(e->position().toPoint())) {
		e->ignore();
		return;
	}
	const auto delta = e->pixelDelta().isNull()
		? (e->angleDelta().y() * Px(44) / 120)
		: e->pixelDelta().y();
	_listScroll -= delta;
	e->accept();
	update();
}

void RemotePanel::mouseMoveEvent(QMouseEvent *e) {
	_mouse = e->pos();
	const auto over = ranges::any_of(_hits, [&](const Hit &hit) {
		return hit.rect.contains(_mouse);
	});
	setCursor(over ? style::cur_pointer : style::cur_default);
	update();
}

void RemotePanel::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_mouse = e->pos();
	for (const auto &hit : _hits) {
		if (hit.rect.contains(_mouse)) {
			const auto callback = hit.callback;
			callback();
			return;
		}
	}
}

void RemotePanel::leaveEventHook(QEvent *e) {
	_mouse = QPoint(-1, -1);
	update();
}

[[nodiscard]] base::flat_map<
	not_null<Main::Session*>,
	std::unique_ptr<Manager>> &Managers() {
	static auto result = base::flat_map<
		not_null<Main::Session*>,
		std::unique_ptr<Manager>>();
	return result;
}

bool IsRelayOwner(not_null<const Manager*> manager) {
	auto linked = (const Manager*)nullptr;
	auto active = (const Manager*)nullptr;
	const auto session = Core::App().activeAccount().maybeSession();
	for (const auto &[key, value] : Managers()) {
		if (!linked && value->mode() != Mode::None) {
			linked = value.get();
		}
		if (key == session) {
			active = value.get();
		}
	}
	const auto owner = linked
		? linked
		: active
		? active
		: Managers().empty()
		? nullptr
		: Managers().front().second.get();
	return (owner == manager.get());
}

[[nodiscard]] Manager *Find(not_null<Main::Session*> session) {
	const auto i = Managers().find(session);
	return (i != end(Managers())) ? i->second.get() : nullptr;
}

[[nodiscard]] not_null<Manager*> Get(not_null<Main::Session*> session) {
	if (const auto result = Find(session)) {
		return result;
	}
	const auto result = Managers().emplace(
		session,
		std::make_unique<Manager>(session)).first->second.get();
	session->lifetime().add([=] {
		Managers().remove(session);
		ChangesStream().fire({});
	});
	return result;
}

} // namespace

bool HandleScheduled(
		not_null<Main::Session*> session,
		const MTPMessage &message) {
	const auto json = CommandText(session, message);
	if (json.isNull()) {
		return false;
	}
	// Out of the handling of the updates: the command may show a box.
	crl::on_main(session, [=] {
		Get(session)->received(json);
	});
	return true;
}

bool IsCommand(
		not_null<Main::Session*> session,
		const MTPMessage &message) {
	return !CommandText(session, message).isNull();
}

void DeleteLeftover(not_null<Main::Session*> session, MsgId id) {
	Get(session)->dropLeftover(id);
}

void Start(not_null<Main::Session*> session) {
	if (CastRelayAvailable()) {
		Get(session);
	}
}

// The account shown is not always the one linked to the other device (the
// account was switched during the cast): its players and buttons show and
// control the link of the app, as the music itself is of the app.
[[nodiscard]] Manager *FindShown(not_null<Main::Session*> session) {
	const auto own = Find(session);
	if (own && own->mode() != Mode::None) {
		return own;
	}
	for (const auto &[key, value] : Managers()) {
		if (value->mode() != Mode::None) {
			return value.get();
		}
	}
	return own;
}

Mode CurrentMode(not_null<Main::Session*> session) {
	const auto manager = FindShown(session);
	return manager ? manager->mode() : Mode::None;
}

QString LinkedName(not_null<Main::Session*> session) {
	const auto manager = FindShown(session);
	return manager ? manager->linkedName() : QString();
}

rpl::producer<> Changes() {
	return ChangesStream().events();
}

void OpenSheet(not_null<Main::Session*> session) {
	Get(session)->openSheet();
}

void Disconnect(not_null<Main::Session*> session) {
	if (const auto manager = FindShown(session)) {
		manager->disconnect();
	}
}

RemoteState Remote(not_null<Main::Session*> session) {
	const auto manager = FindShown(session);
	return manager ? manager->remoteState() : RemoteState();
}

Main::Session *RemoteSession() {
	for (const auto &[session, manager] : Managers()) {
		if (manager->mode() == Mode::Remote) {
			return session.get();
		}
	}
	return nullptr;
}

Main::Session *HostSession() {
	for (const auto &[session, manager] : Managers()) {
		if (manager->mode() == Mode::Host) {
			return session.get();
		}
	}
	return nullptr;
}

std::vector<MusicCastSong> HostForYou(not_null<Main::Session*> session) {
	const auto manager = FindShown(session);
	return manager ? manager->hostForYou() : std::vector<MusicCastSong>();
}

QImage RemoteCover(not_null<Main::Session*> session) {
	const auto state = Remote(session);
	return state.valid()
		? SongCover(session, state.queue[state.index])
		: QImage();
}

void RemoteLike(not_null<Main::Session*> session, bool liked) {
	if (const auto manager = FindShown(session)) {
		manager->like(liked);
	}
}

void RemoteVolume(not_null<Main::Session*> session, double value) {
	if (const auto manager = FindShown(session)) {
		manager->volume(value);
	}
}

Beat SyntheticBeat(crl::time now) {
	// By the time alone (the players ask with their own clocks): a beat
	// in each 480 ms, moved a little and of its own strength.
	constexpr auto kPeriod = crl::time(480);
	const auto hash = [](qint64 n) {
		auto x = quint64(n) * 0x9E3779B97F4A7C15ULL;
		x ^= (x >> 31);
		x *= 0xBF58476D1CE4E5B9ULL;
		x ^= (x >> 29);
		return x;
	};
	const auto startOf = [&](qint64 n) {
		return n * kPeriod + crl::time(hash(n) % 140);
	};
	auto n = qint64(std::max(now, crl::time(0)) / kPeriod);
	if (startOf(n) > now) {
		--n;
	}
	const auto strength = 0.6 + (hash(n + 7) % 41) / 100.;
	const auto t = now / 1000.;
	const auto since = std::max(now - startOf(n), crl::time(0)) / 1000.;
	const auto pulse = strength * std::exp(-since * 7.);
	const auto hum = 0.35
		+ 0.12 * std::sin(t * 2.3)
		+ 0.08 * std::sin(t * 5.1 + 1.);
	return {
		.level = std::clamp(hum + 0.45 * pulse, 0., 1.),
		.bass = std::clamp(pulse, 0., 1.),
	};
}

void RemoteTogglePlay(not_null<Main::Session*> session) {
	if (const auto manager = FindShown(session)) {
		manager->command(manager->remote().playing ? u"pause"_q : u"play"_q);
	}
}

void RemoteNext(not_null<Main::Session*> session) {
	if (const auto manager = FindShown(session)) {
		manager->command(u"next"_q);
	}
}

void RemotePrevious(not_null<Main::Session*> session) {
	if (const auto manager = FindShown(session)) {
		manager->command(u"prev"_q);
	}
}

void RemoteSeek(not_null<Main::Session*> session, double progress) {
	if (const auto manager = FindShown(session)) {
		const auto state = manager->remoteState();
		if (state.valid() && state.duration > 0) {
			manager->command(
				u"seek"_q,
				std::floor(std::clamp(progress, 0., 1.) * state.duration / 1000.));
		}
	}
}

void RemoteJump(not_null<Main::Session*> session, int index) {
	if (const auto manager = FindShown(session)) {
		const auto state = manager->remoteState();
		if (index >= 0 && index < int(state.queue.size()) && index != state.index) {
			manager->command(u"jump"_q, index);
		}
	}
}

void RemoteLoad(
		not_null<Main::Session*> session,
		std::vector<MusicCastSong> queue,
		int index) {
	if (const auto manager = FindShown(session); manager && !queue.empty()) {
		manager->load(
			QueueToJson(session, queue),
			std::clamp(index, 0, int(queue.size()) - 1));
	}
}

void PaintIcon(QPainter &p, QRectF rect, QColor color) {
	auto hq = PainterHighQualityEnabler(p);
	const auto s = std::min(rect.width(), rect.height());
	const auto x = rect.x() + (rect.width() - s) / 2.;
	const auto y = rect.y() + (rect.height() - s) / 2.;
	const auto at = [&](double px, double py) {
		return QPointF(x + px * s, y + py * s);
	};
	auto pen = QPen(color, std::max(s * 0.085, 1.2));
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	// The screen, open at its lower left corner for the waves.
	auto screen = QPainterPath();
	screen.moveTo(at(0.06, 0.42));
	screen.lineTo(at(0.06, 0.22));
	screen.quadTo(at(0.06, 0.14), at(0.14, 0.14));
	screen.lineTo(at(0.86, 0.14));
	screen.quadTo(at(0.94, 0.14), at(0.94, 0.22));
	screen.lineTo(at(0.94, 0.78));
	screen.quadTo(at(0.94, 0.86), at(0.86, 0.86));
	screen.lineTo(at(0.52, 0.86));
	p.drawPath(screen);
	// The waves from the corner.
	const auto origin = at(0.06, 0.86);
	for (const auto radius : { 0.22, 0.38 }) {
		const auto r = radius * s;
		p.drawArc(
			QRectF(origin.x() - r, origin.y() - r, 2 * r, 2 * r),
			0,
			90 * 16);
	}
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawEllipse(origin, s * 0.07, s * 0.07);
}

} // namespace Window::Cast
