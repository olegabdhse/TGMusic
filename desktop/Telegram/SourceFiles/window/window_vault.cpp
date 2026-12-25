/*
TG Check: the vault of the deleted and edited messages (see the header).
*/
#include "window/window_vault.h"
#include "window/window_lang.h"
#include "window/window_drafts.h"

#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "ui/chat/chat_style.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "base/debug_log.h"
#include "lang/lang_keys.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "base/unixtime.h"
#include "base/timer.h"
#include "settings.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/abstract_button.h"
#include "ui/painter.h"
#include "ui/vertical_list.h"
#include "styles/style_layers.h"
#include "styles/style_boxes.h"
#include "styles/style_basic.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>
#include <QtCore/QSettings>

#include <QtCore/QDataStream>

#include <crl/crl_queue.h>
#include <map>

#include <windows.h>
#include <dpapi.h>

#pragma comment(lib, "crypt32.lib")

namespace Window::Vault {
namespace {

constexpr auto kMaxEditsPerMessage = 20;
constexpr auto kSeenBytesMax = 1024 * 1024; // Of one message.
constexpr auto kSeenInPiece = 200;

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/tgcheck_vault"_q;
}

[[nodiscard]] QString FileFor(PeerId peer) {
	return Folder() + u"/%1.dat"_q.arg(peer.value);
}

// Encrypted for this Windows user, as the cache of the TG Check app.
[[nodiscard]] QByteArray Protect(const QByteArray &data, bool encrypt) {
	auto in = DATA_BLOB{ DWORD(data.size()), (BYTE*)data.data() };
	auto out = DATA_BLOB{ 0, nullptr };
	static auto entropyBytes = QByteArray("TgCheck.Vault.v1");
	auto entropy = DATA_BLOB{
		DWORD(entropyBytes.size()),
		(BYTE*)entropyBytes.data() };
	const auto ok = encrypt
		? CryptProtectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)
		: CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
	if (!ok) {
		return QByteArray();
	}
	const auto result = QByteArray((const char*)out.pbData, int(out.cbData));
	LocalFree(out.pbData);
	return result;
}

struct Chat {
	std::vector<Deleted> deleted;
	base::flat_map<MsgId, std::vector<Edit>> edits;
	bool loaded = false;
	bool dirty = false;
};

// A message that came, see Arrived().
struct Seen {
	uint64 user = 0;
	PeerId peer = 0;
	MsgId id = 0;
	TimeId date = 0;
	QByteArray tl;
};

using SeenKey = std::tuple<uint64, uint64, int64>; // user, channel or 0, id.

[[nodiscard]] SeenKey KeyOf(uint64 user, PeerId peer, MsgId id) {
	return { user, peerIsChannel(peer) ? uint64(peer.value) : 0, id.bare };
}

// Nothing is thrown away by the time or the count, so only the place of a
// message in the file is in the memory.
struct SeenStore {
	std::map<SeenKey, int64> places; // The start of its piece in the file.
	std::map<SeenKey, Seen> fresh; // Not on the disk yet.
	std::vector<Fn<void()>> waiting; // Until the file is read.
	int64 lastFrom = -1; // The piece read last.
	std::vector<Seen> lastList;
	bool started = false;
	bool ready = false;
	base::Timer *timer = nullptr;
	crl::queue *files = nullptr; // Lives till the end of the process.
};

struct State {
	base::flat_map<PeerId, Chat> chats;
	// The deleted ones still shown in the feed (this run of the app).
	base::flat_set<FullMsgId> shownDeleted;
	// Not a static QObject: those die after the application at the exit.
	base::Timer *saveTimer = nullptr;
	std::optional<bool> enabled;
	SeenStore seen;
};

[[nodiscard]] State &Current() {
	static auto result = State();
	return result;
}

void StartSeen();

void SaveDirty() {
	StartSeen(); // The files are written on its queue.
	QDir().mkpath(Folder());
	for (auto &[peer, chat] : Current().chats) {
		if (!chat.dirty) {
			continue;
		}
		chat.dirty = false;
		Current().seen.files->async([
			path = FileFor(peer),
			list = chat.deleted,
			changes = chat.edits] {
		auto deleted = QJsonArray();
		for (const auto &d : list) {
			deleted.push_back(QJsonObject{
				{ u"id"_q, double(d.id.bare) },
				{ u"from"_q, d.from },
				{ u"text"_q, d.text },
				{ u"date"_q, double(d.date) },
				{ u"deleted"_q, double(d.deletedAt) },
				{ u"user"_q, QString::number(d.user) },
				{ u"tl"_q, QString::fromLatin1(d.tl.toBase64()) },
			});
		}
		auto edits = QJsonObject();
		for (const auto &[id, texts] : changes) {
			auto versions = QJsonArray();
			for (const auto &e : texts) {
				versions.push_back(QJsonObject{
					{ u"at"_q, double(e.at) },
					{ u"text"_q, e.text },
				});
			}
			edits.insert(QString::number(id.bare), versions);
		}
		const auto json = QJsonDocument(QJsonObject{
			{ u"deleted"_q, deleted },
			{ u"edits"_q, edits },
		}).toJson(QJsonDocument::Compact);
		const auto closed = Protect(json, true);
		auto file = QSaveFile(path); // Whole or not at all.
		if (!closed.isEmpty() && file.open(QIODevice::WriteOnly)) {
			file.write(closed);
			file.commit();
		}
		});
	}
}

void ScheduleSave() {
	auto &state = Current();
	if (!state.saveTimer) {
		state.saveTimer = new base::Timer(SaveDirty);
		// The rest is written before the quit.
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
			SaveDirty();
			Current().seen.files->sync([] {});
		});
	}
	if (!state.saveTimer->isActive()) {
		state.saveTimer->callOnce(1500);
	}
}

[[nodiscard]] Chat &ChatFor(PeerId peer) {
	auto &chat = Current().chats[peer];
	if (chat.loaded) {
		return chat;
	}
	chat.loaded = true;
	auto file = QFile(FileFor(peer));
	if (!file.open(QIODevice::ReadOnly)) {
		return chat;
	}
	const auto json = QJsonDocument::fromJson(Protect(file.readAll(), false)).object();
	for (const auto &value : json.value(u"deleted"_q).toArray()) {
		const auto o = value.toObject();
		chat.deleted.push_back(Deleted{
			.id = MsgId(int64(o.value(u"id"_q).toDouble())),
			.from = o.value(u"from"_q).toString(),
			.text = o.value(u"text"_q).toString(),
			.date = TimeId(o.value(u"date"_q).toDouble()),
			.deletedAt = TimeId(o.value(u"deleted"_q).toDouble()),
			.user = o.value(u"user"_q).toString().toULongLong(),
			.tl = QByteArray::fromBase64(o.value(u"tl"_q).toString().toLatin1()),
		});
	}
	const auto edits = json.value(u"edits"_q).toObject();
	for (auto i = edits.begin(); i != edits.end(); ++i) {
		auto &list = chat.edits[MsgId(i.key().toLongLong())];
		for (const auto &value : i.value().toArray()) {
			const auto o = value.toObject();
			list.push_back(Edit{
				.at = TimeId(o.value(u"at"_q).toDouble()),
				.text = o.value(u"text"_q).toString(),
			});
		}
	}
	return chat;
}

// ---------------------------------------------------- The messages that came.

// Encrypted pieces one after another: a new piece is only appended, the
// whole file is written again rarely (when it is read at the start).
[[nodiscard]] QString SeenFile() {
	return Folder() + u"/seen.bin"_q;
}

[[nodiscard]] QByteArray SeenPiece(const std::vector<Seen> &list) {
	auto raw = QByteArray();
	{
		auto stream = QDataStream(&raw, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_5_15);
		for (const auto &one : list) {
			stream
				<< quint64(one.user)
				<< quint64(one.peer.value)
				<< qint64(one.id.bare)
				<< qint32(one.date)
				<< one.tl;
		}
	}
	const auto closed = Protect(raw, true);
	auto result = QByteArray();
	if (!closed.isEmpty()) {
		auto stream = QDataStream(&result, QIODevice::WriteOnly);
		stream.setVersion(QDataStream::Qt_5_15);
		stream << closed;
	}
	return result;
}

// On the queue of the files. Returns where the piece starts, -1: failed.
[[nodiscard]] int64 AppendSeen(const std::vector<Seen> &list) {
	const auto piece = SeenPiece(list);
	QDir().mkpath(Folder());
	auto file = QFile(SeenFile());
	if (piece.isEmpty()
		|| !file.open(QIODevice::WriteOnly | QIODevice::Append)) {
		return -1;
	}
	const auto from = int64(file.size());
	if (file.write(piece) != piece.size() || !file.flush()) {
		file.resize(from); // The pieces after a broken one are not read.
		return -1;
	}
	return from;
}

// The next piece of the file; false at its end.
[[nodiscard]] bool ReadPiece(QFile &file, std::vector<Seen> &result) {
	result.clear();
	auto closed = QByteArray();
	{
		auto stream = QDataStream(&file);
		stream.setVersion(QDataStream::Qt_5_15);
		stream >> closed;
		if (stream.status() != QDataStream::Ok) {
			return false; // The end, or cut by a power loss.
		}
	}
	const auto raw = Protect(closed, false);
	auto inner = QDataStream(raw);
	inner.setVersion(QDataStream::Qt_5_15);
	while (!inner.atEnd()) {
		auto user = quint64();
		auto peer = quint64();
		auto id = qint64();
		auto date = qint32();
		auto tl = QByteArray();
		inner >> user >> peer >> id >> date >> tl;
		if (inner.status() != QDataStream::Ok) {
			break;
		}
		result.push_back({
			.user = user,
			.peer = PeerId(PeerIdHelper{ peer }),
			.id = MsgId(id),
			.date = date,
			.tl = tl,
		});
	}
	return true;
}

[[nodiscard]] std::map<SeenKey, int64> ReadPlaces() {
	auto result = std::map<SeenKey, int64>();
	auto file = QFile(SeenFile());
	if (!file.open(QIODevice::ReadWrite)) {
		return result;
	}
	auto list = std::vector<Seen>();
	auto from = int64(0);
	while (from < file.size() && ReadPiece(file, list)) {
		for (const auto &one : list) {
			// A changed message is there twice, the last one counts.
			result[KeyOf(one.user, one.peer, one.id)] = from;
		}
		from = file.pos();
	}
	if (from < file.size()) {
		file.resize(from); // The cut tail: new pieces go after whole ones.
	}
	return result;
}

void FlushSeen() {
	auto &seen = Current().seen;
	if (seen.fresh.empty() || !seen.files) {
		return;
	}
	auto list = std::vector<Seen>();
	const auto send = [&] {
		seen.files->async([list = base::take(list)] {
			const auto from = AppendSeen(list);
			crl::on_main([=] {
				auto &seen = Current().seen;
				for (const auto &one : list) {
					const auto key = KeyOf(one.user, one.peer, one.id);
					const auto i = seen.fresh.find(key);
					if (i == end(seen.fresh)) {
						continue; // Everything was removed meanwhile.
					}
					if (from >= 0) {
						seen.places[key] = from;
					}
					if (i->second.tl == one.tl) {
						seen.fresh.erase(i); // Else changed again.
					}
				}
			});
		});
	};
	for (const auto &[key, one] : seen.fresh) {
		list.push_back(one);
		if (list.size() == kSeenInPiece) {
			send();
		}
	}
	if (!list.empty()) {
		send();
	}
}

void StartSeen() {
	auto &seen = Current().seen;
	if (seen.started) {
		return;
	}
	seen.started = true;
	seen.files = new crl::queue();
	seen.timer = new base::Timer(FlushSeen);
	QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
		FlushSeen();
		Current().seen.files->sync([] {});
	});
	seen.files->async([] {
		crl::on_main([places = ReadPlaces()]() mutable {
			auto &seen = Current().seen;
			for (const auto &[key, from] : seen.places) {
				places[key] = from; // Written after the file was read.
			}
			seen.places = std::move(places);
			seen.ready = true;
			LOG(("TG Check vault: %1 messages remembered").arg(seen.places.size()));
			for (const auto &callback : base::take(seen.waiting)) {
				callback();
			}
		});
	});
}

[[nodiscard]] bool KnownSeen(uint64 user, PeerId peer, MsgId id) {
	const auto &seen = Current().seen;
	const auto key = KeyOf(user, peer, id);
	return seen.fresh.contains(key) || seen.places.contains(key);
}

// Reads from the disk: only for a message that is deleted right now.
[[nodiscard]] std::optional<Seen> FindSeen(uint64 user, PeerId peer, MsgId id) {
	auto &seen = Current().seen;
	const auto key = KeyOf(user, peer, id);
	if (const auto i = seen.fresh.find(key); i != end(seen.fresh)) {
		return i->second;
	}
	const auto i = seen.places.find(key);
	if (i == end(seen.places)) {
		return std::nullopt;
	}
	// Many messages deleted at once are often from one piece.
	if (seen.lastFrom != i->second) {
		seen.lastFrom = -1;
		auto file = QFile(SeenFile());
		if (!file.open(QIODevice::ReadOnly)
			|| !file.seek(i->second)
			|| !ReadPiece(file, seen.lastList)) {
			return std::nullopt;
		}
		seen.lastFrom = i->second;
	}
	for (auto j = seen.lastList.rbegin(); j != seen.lastList.rend(); ++j) {
		if (KeyOf(j->user, j->peer, j->id) == key) {
			return *j;
		}
	}
	return std::nullopt;
}

[[nodiscard]] uint64 UserOf(not_null<Main::Session*> session) {
	return session->userId().bare;
}

void AddDeleted(PeerId peer, Deleted &&one) {
	auto &chat = ChatFor(peer);
	const auto same = [&](const Deleted &other) {
		return (other.id == one.id) && (!other.user || other.user == one.user);
	};
	if (ranges::any_of(chat.deleted, same)) {
		return;
	}
	chat.deleted.push_back(std::move(one));
	chat.dirty = true;
	ScheduleSave();
}

[[nodiscard]] QString TextOf(not_null<HistoryItem*> item) {
	const auto text = item->originalText().text;
	if (!text.isEmpty()) {
		return text;
	}
	// A media without a caption: what it is.
	return item->notificationText().text;
}

[[nodiscard]] QString When(TimeId time) {
	return base::unixtime::parse(time).toString(u"d MMM, HH:mm"_q);
}

// A row of the list of the deleted: who, when, the text; a click opens.
class DeletedRow final : public Ui::AbstractButton {
public:
	DeletedRow(QWidget *parent, Deleted data)
	: AbstractButton(parent)
	, _data(std::move(data)) {
		setCursor(style::cur_pointer);
		_text.setText(st::defaultTextStyle, _data.text);
	}

	int resizeGetHeight(int newWidth) override {
		const auto inner = newWidth - Px(24);
		return Px(10) + st::normalFont->height + Px(4)
			+ std::min(_text.countHeight(inner), st::normalFont->height * 4)
			+ Px(10);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(isOver() ? st::windowBgOver : st::windowBgRipple);
		p.drawRoundedRect(QRectF(rect()).adjusted(0, Px(2), 0, -Px(2)), Px(10), Px(10));
		const auto inner = width() - Px(24);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(Px(12), Px(10), inner, st::normalFont->height),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(_data.from, inner / 2));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(Px(12), Px(10), inner, st::normalFont->height),
			Qt::AlignRight | Qt::AlignVCenter,
			Window::Tr(u"удалено "_q) + When(_data.deletedAt));
		p.setPen(st::windowFg);
		_text.drawElided(p, Px(12), Px(10) + st::normalFont->height + Px(4), inner, 4);
	}

	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	const Deleted _data;
	Ui::Text::String _text;

};

} // namespace

bool Enabled() {
	auto &state = Current();
	if (!state.enabled) {
		state.enabled = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat).value(u"vault_enabled"_q, true).toBool();
	}
	return *state.enabled;
}

void SetEnabled(bool enabled) {
	Current().enabled = enabled;
	QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat).setValue(u"vault_enabled"_q, enabled);
}

bool KeepDeleted(not_null<HistoryItem*> item) {
	if (!Enabled()
		|| item->isService()
		|| item->isLocal()
		|| !item->isRegular()) {
		return false;
	}
	const auto peer = item->history()->peer->id;
	const auto user = UserOf(&item->history()->session());
	const auto seen = FindSeen(user, peer, item->id);
	const auto from = item->displayFrom()
		? item->displayFrom()->name()
		: item->from()->name();
	AddDeleted(peer, Deleted{
		.id = item->id,
		.from = item->out() ? Window::Tr(u"Вы"_q) : from,
		.text = TextOf(item),
		.date = item->date(),
		.deletedAt = base::unixtime::now(),
		.user = user,
		.tl = seen ? seen->tl : QByteArray(),
	});
	Current().shownDeleted.emplace(item->fullId());
	return true;
}

bool IsDeleted(not_null<const HistoryItem*> item) {
	return Current().shownDeleted.contains(item->fullId());
}

void Arrived(
		not_null<Main::Session*> session,
		const MTPMessage &message,
		bool edited) {
	if (!Enabled() || message.type() != mtpc_message) {
		return;
	}
	StartSeen();
	const auto &data = message.c_message();
	const auto peer = peerFromMTP(data.vpeer_id());
	const auto date = TimeId(data.vdate().v);
	const auto id = MsgId(data.vid().v);
	if (peer == session->userPeerId()) {
		return;
	}
	if (peerIsChannel(peer)) {
		const auto channel = session->data().peerLoaded(peer);
		if (!channel || !channel->isMegagroup()) {
			return; // The posts of the channels: too many, rarely needed.
		}
	}
	auto &seen = Current().seen;
	const auto user = UserOf(session);
	if (!edited && KnownSeen(user, peer, id)) {
		return;
	}
	auto one = Seen{
		.user = user,
		.peer = peer,
		.id = id,
		.date = date,
		.tl = Drafts::SerializeTL(message),
	};
	if (one.tl.size() > kSeenBytesMax) {
		return;
	}
	const auto key = KeyOf(user, peer, id);
	seen.fresh[key] = std::move(one);
	if (!seen.timer->isActive()) {
		seen.timer->callOnce(3000);
	}
}

void DeletedUnloaded(
		not_null<Main::Session*> session,
		PeerId channel,
		const std::vector<MsgId> &ids) {
	if (!Enabled() || ids.empty()) {
		return;
	}
	StartSeen();
	auto &seen = Current().seen;
	if (!seen.ready) {
		seen.waiting.push_back([=, weak = base::make_weak(session)] {
			if (const auto strong = weak.get()) {
				DeletedUnloaded(strong, channel, ids);
			}
		});
		return;
	}
	const auto user = UserOf(session);
	auto kept = 0;
	for (const auto id : ids) {
		const auto one = FindSeen(user, channel, id);
		if (!one) {
			continue;
		}
		const auto message = Drafts::DeserializeTL<MTPMessage>(one->tl);
		if (!message || message->type() != mtpc_message) {
			continue;
		}
		const auto &data = message->c_message();
		const auto fromId = data.vfrom_id()
			? peerFromMTP(*data.vfrom_id())
			: one->peer;
		const auto from = session->data().peerLoaded(fromId);
		auto text = qs(data.vmessage());
		if (const auto media = data.vmedia(); media && text.isEmpty()) {
			text = (media->type() == mtpc_messageMediaPhoto)
				? tr::lng_in_dlg_photo(tr::now)
				: tr::lng_in_dlg_file(tr::now);
		}
		AddDeleted(one->peer, Deleted{
			.id = id,
			.from = data.is_out()
				? Window::Tr(u"Вы"_q)
				: from
				? from->name()
				: QString(),
			.text = text,
			.date = one->date,
			.deletedAt = base::unixtime::now(),
			.user = user,
			.tl = one->tl,
		});
		++kept;
	}
	if (kept) {
		LOG(("TG Check vault: %1 deleted messages kept, not loaded").arg(kept));
	}
}

QVector<MTPMessage> WithDeleted(
		not_null<History*> history,
		const QVector<MTPMessage> &slice,
		MsgId after,
		MsgId before) {
	if (!Enabled()) {
		return slice;
	}
	const auto session = &history->session();
	for (const auto &message : slice) {
		Arrived(session, message);
	}
	const auto user = UserOf(session);
	const auto peer = history->peer->id;
	auto result = slice;
	for (const auto &deleted : ChatFor(peer).deleted) {
		if (deleted.tl.isEmpty()
			|| deleted.user != user
			|| deleted.id <= after
			|| deleted.id >= before
			|| ranges::contains(slice, deleted.id, IdFromMessage)) {
			continue;
		}
		const auto message = Drafts::DeserializeTL<MTPMessage>(deleted.tl);
		if (!message || message->type() != mtpc_message) {
			continue;
		}
		const auto from = message->c_message().vfrom_id();
		if (from && !session->data().peerLoaded(peerFromMTP(*from))) {
			continue; // Nobody to show as its author, it is in the list.
		}
		result.push_back(*message);
		Current().shownDeleted.emplace(FullMsgId(peer, deleted.id));
	}
	if (result.size() > slice.size()) {
		ranges::sort(result, std::greater<>(), IdFromMessage);
	}
	return result;
}

void Forget(not_null<HistoryItem*> item) {
	if (!Enabled() || !item->isRegular()) {
		return;
	}
	const auto peer = item->history()->peer->id;
	const auto user = UserOf(&item->history()->session());
	auto &chat = ChatFor(peer);
	const auto was = chat.deleted.size();
	chat.deleted.erase(ranges::remove_if(chat.deleted, [&](const Deleted &one) {
		return (one.id == item->id) && (!one.user || one.user == user);
	}), end(chat.deleted));
	if (chat.deleted.size() != was) {
		chat.dirty = true;
		ScheduleSave();
	}
}

void ForgetFeed(not_null<History*> history) {
	const auto user = UserOf(&history->session());
	auto &chat = ChatFor(history->peer->id);
	for (auto &one : chat.deleted) {
		if (one.user == user && !one.tl.isEmpty()) {
			one.tl = QByteArray(); // Only in the list of the deleted now.
			chat.dirty = true;
		}
	}
	if (chat.dirty) {
		ScheduleSave();
	}
}

void PaintElement(
		QPainter &p,
		not_null<HistoryView::Element*> view,
		const Ui::ChatPaintContext &context) {
	if (!IsDeleted(view->data())) {
		view->draw(p, context);
		return;
	}
	// Into an image first: the parts of a message set their own opacity,
	// the painter's one would not hold for all of them.
	const auto clip = context.clip.intersected(
		QRect(0, 0, view->width(), view->height()));
	if (clip.isEmpty()) {
		return;
	}
	const auto ratio = style::DevicePixelRatio();
	auto image = QImage(
		clip.size() * ratio,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	image.fill(Qt::transparent);
	{
		auto q = QPainter(&image);
		q.translate(-clip.topLeft());
		view->draw(q, context);
	}
	const auto opacity = p.opacity();
	p.setOpacity(opacity * 0.55);
	p.drawImage(clip.topLeft(), image);
	p.setOpacity(opacity);
}

void RememberEdit(not_null<HistoryItem*> item, const QString &oldText) {
	if (!Enabled() || oldText.isEmpty() || item->isService()) {
		return;
	}
	auto &chat = ChatFor(item->history()->peer->id);
	auto &list = chat.edits[item->id];
	if (!list.empty() && list.back().text == oldText) {
		return;
	}
	list.push_back(Edit{
		.at = base::unixtime::now(),
		.text = oldText,
	});
	if (list.size() > kMaxEditsPerMessage) {
		list.erase(list.begin());
	}
	chat.dirty = true;
	ScheduleSave();
}

std::vector<Edit> Edits(not_null<const HistoryItem*> item) {
	auto &chat = ChatFor(item->history()->peer->id);
	const auto i = chat.edits.find(item->id);
	return (i != end(chat.edits)) ? i->second : std::vector<Edit>();
}

std::vector<Deleted> DeletedIn(not_null<PeerData*> peer) {
	auto result = ChatFor(peer->id).deleted;
	ranges::reverse(result);
	return result;
}

void ShowDeletedBox(
		not_null<PeerData*> peer,
		Fn<void(MsgId)> open,
		Fn<void(object_ptr<Ui::BoxContent>)> show) {
	const auto list = DeletedIn(peer);
	show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"Удалённые сообщения"_q)));
		box->setWidth(Px(440));
		if (list.empty()) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(Window::Tr(u"В этом чате удалённых сообщений нет. TGMusic сохраняет сообщения, которые удалили при открытом приложении."_q)),
				st::boxLabel));
		}
		// All of them are kept, the rows are made by a hundred.
		const auto rows = box->verticalLayout()->add(
			object_ptr<Ui::VerticalLayout>(box->verticalLayout()));
		const auto shown = box->lifetime().make_state<int>(0);
		const auto more = [=] {
			const auto till = std::min(*shown + 100, int(list.size()));
			for (; *shown < till; ++*shown) {
				const auto &deleted = list[*shown];
				const auto row = rows->add(
					object_ptr<DeletedRow>(rows, deleted),
					style::margins(
						st::boxRowPadding.left(),
						0,
						st::boxRowPadding.right(),
						Px(4)));
				const auto id = deleted.id;
				row->setClickedCallback([=] {
					box->closeBox();
					open(id);
				});
			}
			rows->resizeToWidth(box->width());
		};
		more();
		if (*shown < int(list.size())) {
			const auto link = box->addRow(object_ptr<Ui::LinkButton>(
				box,
				tr::lng_stories_show_more(tr::now)));
			link->setClickedCallback([=] {
				more();
				if (*shown == int(list.size())) {
					link->hide();
				}
			});
		}
		box->addButton(rpl::single(Window::Tr(u"Закрыть"_q)), [=] { box->closeBox(); });
	}));
}

object_ptr<Ui::BoxContent> EditsBox(not_null<HistoryItem*> item) {
	auto versions = std::vector<std::pair<QString, QString>>();
	versions.emplace_back(Window::Tr(u"Сейчас"_q), item->originalText().text);
	auto edits = Edits(item);
	ranges::reverse(edits);
	for (const auto &edit : edits) {
		versions.emplace_back(Window::Tr(u"До правки "_q) + When(edit.at), edit.text);
	}
	return Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"История правок"_q)));
		box->setWidth(Px(440));
		for (const auto &[when, text] : versions) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(when),
				st::boxDividerLabel));
			box->addRow(
				object_ptr<Ui::FlatLabel>(box, rpl::single(text), st::boxLabel),
				style::margins(
					st::boxRowPadding.left(),
					Px(2),
					st::boxRowPadding.right(),
					Px(12)));
		}
		box->addButton(rpl::single(Window::Tr(u"Закрыть"_q)), [=] { box->closeBox(); });
	});
}

void Clear() {
	auto &state = Current();
	state.chats.clear();
	state.shownDeleted.clear();
	state.seen.fresh.clear();
	state.seen.places.clear();
	state.seen.lastFrom = -1;
	state.seen.lastList.clear();
	if (state.seen.files) {
		state.seen.files->sync([] {}); // Nothing is being written now.
	}
	QDir(Folder()).removeRecursively();
}

} // namespace Window::Vault
