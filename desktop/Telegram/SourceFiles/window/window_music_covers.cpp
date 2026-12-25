/*
TG Check: song covers, see window_music_covers.h.
*/
#include "window/window_music_covers.h"

#include "base/debug_log.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "ui/image/image.h"
#include "ui/painter.h"
#include "settings.h"
#include "styles/style_basic.h"

#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QCryptographicHash>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Window::MusicCovers {
namespace {

struct State {
	QNetworkAccessManager *network = nullptr;
	// Bounded by the memory they take (each cover of 500x500 was a
	// megabyte kept forever: hundreds of tiles of the music section held
	// hundreds of megabytes); the ones pushed out come back from the disk.
	struct Entry {
		QImage image;
		crl::time used = 0;
	};
	base::flat_map<QString, Entry> byName;
	qint64 byNameBytes = 0;
	base::flat_set<QString> pending;
	base::flat_set<QString> notFound;
	base::flat_set<QString> notOnDisk;
	struct Media {
		std::shared_ptr<Data::DocumentMedia> view;
		crl::time used = 0;
	};
	base::flat_map<not_null<DocumentData*>, Media> media;
	rpl::event_stream<> updates;
};

[[nodiscard]] State &Instance() {
	static auto result = State();
	// The media of the documents live while their session does: kept in
	// this static past the quit they were freed after the session, the
	// heap was broken at the exit (and the restart of Telegram failed).
	static const auto cleared = [] {
		(void)Healing();
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
			auto &state = Instance();
			state.media.clear();
			state.pending.clear();
		});
		return true;
	}();
	(void)cleared;
	return result;
}

constexpr auto kCoversBytes = qint64(48) * 1024 * 1024;
constexpr auto kCoverSide = 400;
constexpr auto kMaxMedia = 300;

[[nodiscard]] qint64 BytesOf(const QImage &image) {
	return qint64(image.sizeInBytes());
}

// Kept no larger than any place shows it, the oldest ones let go past the
// budget (not the ones painted a moment ago: they are on the screen).
void Store(const QString &key, QImage image) {
	auto &state = Instance();
	if (image.width() > kCoverSide || image.height() > kCoverSide) {
		image = image.scaled(
			kCoverSide,
			kCoverSide,
			Qt::KeepAspectRatioByExpanding,
			Qt::SmoothTransformation);
	}
	const auto now = crl::now();
	if (const auto i = state.byName.find(key); i != end(state.byName)) {
		state.byNameBytes -= BytesOf(i->second.image);
		i->second = { std::move(image), now };
		state.byNameBytes += BytesOf(i->second.image);
	} else {
		state.byNameBytes += BytesOf(image);
		state.byName.emplace(key, State::Entry{ std::move(image), now });
	}
	while (state.byNameBytes > kCoversBytes && state.byName.size() > 1) {
		auto oldest = end(state.byName);
		for (auto i = begin(state.byName); i != end(state.byName); ++i) {
			if (oldest == end(state.byName) || i->second.used < oldest->second.used) {
				oldest = i;
			}
		}
		if (now - oldest->second.used < 2000) {
			break;
		}
		state.byNameBytes -= BytesOf(oldest->second.image);
		state.byName.erase(oldest);
	}
}

[[nodiscard]] base::flat_map<QString, crl::time> &NotFoundUntil() {
	static auto result = base::flat_map<QString, crl::time>();
	return result;
}

// True while the key is known to have no cover; forgets it when the time is up.
[[nodiscard]] bool KnownMissing(const QString &key) {
	auto &state = Instance();
	if (!state.notFound.contains(key)) {
		return false;
	}
	auto &until = NotFoundUntil();
	const auto i = until.find(key);
	if (i != end(until) && crl::now() < i->second) {
		return true;
	}
	state.notFound.remove(key);
	if (i != end(until)) {
		until.erase(i);
	}
	return false;
}

[[nodiscard]] QString Normalize(QString text) {
	text = text.toLower();
	// "Song (Remix)", "Song [Official]" are the same song for the cover.
	static const auto brackets = QRegularExpression(u"[\\(\\[].*?[\\)\\]]"_q);
	static const auto noise = QRegularExpression(u"[^\\p{L}\\p{N}]+"_q);
	text.remove(brackets);
	text.replace(noise, u" "_q);
	return text.simplified();
}

[[nodiscard]] QString KeyFor(const QString &performer, const QString &title) {
	return Normalize(performer) + '|' + Normalize(title);
}

// One way of writing for the comparison: Cyrillic in Latin letters, the
// letters spelled differently brought together (kh = h, y = i, w = v...).
[[nodiscard]] QString Fuzzy(const QString &normalized) {
	static const auto map = std::array<std::pair<char16_t, const char*>, 33>{ {
		{ u'а', "a" }, { u'б', "b" }, { u'в', "v" }, { u'г', "g" },
		{ u'д', "d" }, { u'е', "e" }, { u'ё', "e" }, { u'ж', "zh" },
		{ u'з', "z" }, { u'и', "i" }, { u'й', "i" }, { u'к', "k" },
		{ u'л', "l" }, { u'м', "m" }, { u'н', "n" }, { u'о', "o" },
		{ u'п', "p" }, { u'р', "r" }, { u'с', "s" }, { u'т', "t" },
		{ u'у', "u" }, { u'ф', "f" }, { u'х', "h" }, { u'ц', "c" },
		{ u'ч', "ch" }, { u'ш', "sh" }, { u'щ', "sh" }, { u'ъ', "" },
		{ u'ы', "i" }, { u'ь', "" }, { u'э', "e" }, { u'ю', "iu" },
		{ u'я', "ia" },
	} };
	auto latin = QString();
	latin.reserve(normalized.size() * 2);
	for (const auto ch : normalized) {
		const auto i = ranges::find(map, ch.unicode(), [](const auto &p) {
			return p.first;
		});
		if (i != end(map)) {
			latin += QString::fromLatin1(i->second);
		} else if (ch.isLetterOrNumber()) {
			latin += ch;
		}
	}
	const auto pairs = std::array<std::pair<const char*, const char*>, 12>{ {
		{ "shch", "sh" }, { "sch", "sh" }, { "kh", "h" }, { "ts", "c" },
		{ "tz", "c" }, { "ck", "k" }, { "ph", "f" }, { "zh", "j" },
		{ "x", "ks" }, { "q", "k" }, { "w", "v" }, { "y", "i" },
	} };
	for (const auto &[from, to] : pairs) {
		latin.replace(QString::fromLatin1(from), QString::fromLatin1(to));
	}
	latin.replace(u"yo"_q, u"e"_q);
	// Doubled letters as one.
	auto result = QString();
	result.reserve(latin.size());
	for (const auto ch : latin) {
		if (result.isEmpty() || result.back() != ch) {
			result += ch;
		}
	}
	return result;
}

// The artists of "A feat. B, C & D": each one.
[[nodiscard]] std::vector<QString> ArtistParts(const QString &artist) {
	auto text = Normalize(artist);
	for (const auto word : {
			u" feat "_q, u" ft "_q, u" featuring "_q, u" and "_q,
			u" x "_q, u" vs "_q, u" with "_q, u" и "_q }) {
		text.replace(word, u"|"_q);
	}
	auto result = std::vector<QString>();
	for (const auto &part : text.split('|', Qt::SkipEmptyParts)) {
		const auto fuzzy = Fuzzy(part.trimmed());
		if (!fuzzy.isEmpty()) {
			result.push_back(fuzzy);
		}
	}
	// "A, B & C": the commas and ampersands are gone in Normalize, so the
	// whole name as one more variant.
	const auto whole = Fuzzy(text);
	if (!whole.isEmpty()) {
		result.push_back(whole);
	}
	return result;
}

// Soundtracks and compilations: their cover is of a film or a collection,
// never taken for a song unless the artist matches.
[[nodiscard]] bool Compilation(const QString &artist, const QString &album) {
	const auto a = Normalize(artist);
	const auto b = Normalize(album);
	for (const auto word : {
			u"soundtrack"_q, u"original motion picture"_q,
			u"original cast"_q, u"various artists"_q, u"disney"_q,
			u"from the motion picture"_q, u"score"_q }) {
		if (a.contains(word) || b.contains(word)) {
			return true;
		}
	}
	const auto words = (a + ' ' + b).split(' ', Qt::SkipEmptyParts);
	return words.contains(u"ost"_q) || words.contains(u"va"_q);
}

// A hit of a search is taken only when it is this song: the artist and
// the title match (never the first hit as it is).
[[nodiscard]] bool HitMatches(
		const QJsonObject &track,
		const QString &performer,
		const QString &title) {
	const auto artist = track.value(u"artist"_q).toObject().value(
		u"name"_q).toString();
	const auto album = track.value(u"album"_q).toObject().value(
		u"title"_q).toString();
	const auto got = track.value(u"title"_q).toString();
	if (performer.trimmed().isEmpty()
		|| !SameArtist(performer, artist)
		|| !SameTitle(title, got)) {
		return false;
	}
	// An artist of a soundtrack matched by the name only partly: not.
	return !Compilation(artist, album) || SameArtist(artist, performer);
}

[[nodiscard]] QString CacheFolder() {
	return cWorkingDir() + u"tdata/tgcheck_covers/"_q;
}

[[nodiscard]] QString CachePath(const QString &key) {
	const auto hash = QCryptographicHash::hash(
		key.toUtf8(),
		QCryptographicHash::Md5).toHex();
	return CacheFolder() + QString::fromLatin1(hash) + u".jpg"_q;
}

[[nodiscard]] QNetworkAccessManager *Network() {
	auto &state = Instance();
	if (!state.network) {
		state.network = new QNetworkAccessManager(QCoreApplication::instance());
	}
	return state.network;
}

[[nodiscard]] QNetworkRequest MakeRequest(const QUrl &url) {
	auto request = QNetworkRequest(url);
	request.setHeader(QNetworkRequest::UserAgentHeader, u"TGMusic/1.0"_q);
	request.setTransferTimeout(15000);
	return request;
}

void Finish(const QString &key, QImage image, crl::time missing = 600000) {
	auto &state = Instance();
	state.pending.remove(key);
	if (image.isNull()) {
		// Not found now is not "never": Deezer answers differently later
		// and the tags get fixed, try again in ten minutes.
		state.notFound.emplace(key);
		NotFoundUntil()[key] = crl::now() + missing;
		return;
	}
	Store(key, std::move(image));
	state.updates.fire({});
}

// Deezer limits the API request rate: at most a few at once, the rest wait.
// The app's data (mixes, "For you", playlists) goes first, the cover
// searches after it, the newest first (they are on the screen now). The
// pictures come from the CDN, they don't count in the API limit.
enum class Kind {
	Data,
	Search,
	Image,
};
struct Queued {
	QUrl url;
	Fn<void(QByteArray, bool)> done;
};
std::deque<Queued> DataQueue;
std::deque<Queued> SearchQueue;
std::deque<Queued> ImageQueue;
int ApiInFlight = 0;
int ImagesInFlight = 0;
constexpr auto kMaxApiInFlight = 4;
constexpr auto kMaxImagesInFlight = 6;
constexpr auto kMaxSearchesWaiting = 60;
base::flat_map<QString, crl::time> RetryAfter;

void Pump();

void Send(Queued next, bool api) {
	(api ? ApiInFlight : ImagesInFlight)++;
	const auto reply = Network()->get(MakeRequest(next.url));
	const auto done = next.done;
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		(api ? ApiInFlight : ImagesInFlight)--;
		const auto ok = (reply->error() == QNetworkReply::NoError);
		const auto bytes = ok ? reply->readAll() : QByteArray();
		if (done) {
			done(bytes, ok);
		}
		Pump();
	});
}

void Pump() {
	while (ApiInFlight < kMaxApiInFlight
		&& (!DataQueue.empty() || !SearchQueue.empty())) {
		if (!DataQueue.empty()) {
			auto next = std::move(DataQueue.front());
			DataQueue.pop_front();
			Send(std::move(next), true);
		} else {
			auto next = std::move(SearchQueue.back());
			SearchQueue.pop_back();
			Send(std::move(next), true);
		}
	}
	while (ImagesInFlight < kMaxImagesInFlight && !ImageQueue.empty()) {
		auto next = std::move(ImageQueue.back());
		ImageQueue.pop_back();
		Send(std::move(next), false);
	}
}

void Get(QUrl url, Fn<void(QByteArray, bool)> done, Kind kind) {
	auto &queue = (kind == Kind::Data)
		? DataQueue
		: (kind == Kind::Search)
		? SearchQueue
		: ImageQueue;
	queue.push_back({ std::move(url), std::move(done) });
	if (kind != Kind::Data && int(queue.size()) > kMaxSearchesWaiting) {
		// Scrolled far away: the oldest asks are dropped, they are asked
		// again when painted.
		auto dropped = std::move(queue.front());
		queue.pop_front();
		if (dropped.done) {
			dropped.done(QByteArray(), false);
		}
	}
	Pump();
}

// A network error, a rate limit or a dropped ask: try again a bit later.
void FailForNow(const QString &key) {
	auto &state = Instance();
	state.pending.remove(key);
	RetryAfter[key] = crl::now() + crl::time(20000);
}

void DownloadImage(const QString &key, const QString &url) {
	Get(QUrl(url), [=](QByteArray bytes, bool ok) {
		if (!ok) {
			FailForNow(key);
			return;
		}
		auto image = QImage();
		image.loadFromData(bytes);
		if (!image.isNull()) {
			QDir().mkpath(CacheFolder());
			auto file = QFile(CachePath(key));
			if (file.open(QIODevice::WriteOnly)) {
				file.write(bytes);
			}
			Instance().notOnDisk.remove(key);
		}
		Finish(key, std::move(image));
	}, Kind::Image);
}

void Search(
		const QString &key,
		const QString &performer,
		const QString &title,
		bool exact) {
	const auto query = (exact && !performer.trimmed().isEmpty())
		? u"artist:\"%1\" track:\"%2\""_q.arg(performer, title)
		: (performer + ' ' + title).trimmed();
	auto url = QUrl(u"https://api.deezer.com/search"_q);
	auto params = QUrlQuery();
	params.addQueryItem(u"q"_q, query);
	params.addQueryItem(u"limit"_q, u"5"_q);
	url.setQuery(params);
	Get(url, [=](QByteArray bytes, bool ok) {
		const auto root = QJsonDocument::fromJson(bytes).object();
		if (!ok || root.contains(u"error"_q)) {
			// No network or "too many requests": later, not never.
			FailForNow(key);
			return;
		}
		auto found = QString();
		for (const auto &value : root.value(u"data"_q).toArray()) {
			const auto track = value.toObject();
			const auto cover = track.value(u"album"_q).toObject().value(
				u"cover_big"_q).toString();
			if (!cover.isEmpty() && HitMatches(track, performer, title)) {
				found = cover;
				break;
			}
		}
		if (!found.isEmpty()) {
			DownloadImage(key, found);
		} else if (exact && !performer.trimmed().isEmpty()) {
			// The tags are written differently: the free search.
			Search(key, performer, title, false);
		} else {
			// No hit of this song: no cover (the thumbnail of Telegram, if
			// any), not asked again for hours.
			Finish(key, QImage(), crl::time(6 * 60 * 60 * 1000));
		}
	}, Kind::Search);
}

// "Artist - Title" of a file without tags: split, as the key of the song.
[[nodiscard]] std::pair<QString, QString> SongName(
		const QString &performerTag,
		const QString &titleTag) {
	auto performer = performerTag;
	auto title = titleTag;
	if (performer.trimmed().isEmpty()) {
		for (const auto separator : { u" - "_q, u" – "_q, u" — "_q }) {
			const auto index = title.indexOf(separator);
			if (index > 0) {
				performer = title.left(index).trimmed();
				title = title.mid(index + separator.size()).trimmed();
				break;
			}
		}
	}
	return { performer, title };
}

// From the memory or the disk, never from the network.
// v2.0: a cover on the disk is read and decoded off the main thread (a new
// list read dozens of them one after another while painting: it hung);
// meanwhile the key is pending (no search in the network), then Updates().
[[nodiscard]] QImage CachedByKey(const QString &key) {
	auto &state = Instance();
	if (const auto i = state.byName.find(key); i != end(state.byName)) {
		i->second.used = crl::now();
		return i->second.image;
	}
	if (!state.notOnDisk.contains(key) && !state.pending.contains(key)) {
		const auto path = CachePath(key);
		// A few at once (a frame's worth, ~10 ms in each 100 ms): the
		// first look of a list has its covers, without the blink of empty
		// tiles; the rest come from the other thread.
		static auto windowStart = crl::time(0);
		static auto spent = crl::time(0);
		const auto now = crl::now();
		if (now - windowStart > 100) {
			windowStart = now;
			spent = 0;
		}
		if (spent < 10) {
			const auto started = crl::now();
			auto image = QFile::exists(path) ? QImage(path) : QImage();
			spent += crl::now() - started;
			if (image.isNull()) {
				state.notOnDisk.emplace(key);
				return QImage();
			}
			Store(key, std::move(image));
			return state.byName[key].image;
		}
		state.pending.emplace(key);
		crl::async([=] {
			auto image = QFile::exists(path) ? QImage(path) : QImage();
			if (!image.isNull()
				&& (image.width() > kCoverSide
					|| image.height() > kCoverSide)) {
				image = image.scaled(
					kCoverSide,
					kCoverSide,
					Qt::KeepAspectRatioByExpanding,
					Qt::SmoothTransformation);
			}
			crl::on_main([=, image = std::move(image)]() mutable {
				auto &state = Instance();
				state.pending.remove(key);
				if (image.isNull()) {
					// Checked once, the disk is not asked again.
					state.notOnDisk.emplace(key);
				} else if (!state.byName.contains(key)) {
					Store(key, std::move(image));
				}
				state.updates.fire({});
			});
		});
	}
	return QImage();
}

// v2.0: the key of a song's name is made once (two regular expressions on
// each name of each tile on each paint were a part of the lags).
[[nodiscard]] const QString &KeyOfTags(
		const QString &performerTag,
		const QString &titleTag) {
	static auto keys = base::flat_map<QString, QString>();
	const auto tags = performerTag + QChar(1) + titleTag;
	if (const auto i = keys.find(tags); i != end(keys)) {
		return i->second;
	}
	if (keys.size() > 20000) {
		keys.clear();
	}
	const auto [performer, title] = SongName(performerTag, titleTag);
	return keys.emplace(
		tags,
		title.trimmed().isEmpty() ? QString() : KeyFor(performer, title)
	).first->second;
}

} // namespace

QImage Cached(const QString &performerTag, const QString &titleTag) {
	const auto key = KeyOfTags(performerTag, titleTag);
	return key.isEmpty() ? QImage() : CachedByKey(key);
}

void Remember(
		const QString &performerTag,
		const QString &titleTag,
		const QImage &image) {
	const auto [performer, title] = SongName(performerTag, titleTag);
	if (image.isNull() || title.trimmed().isEmpty()) {
		return;
	}
	auto &state = Instance();
	const auto key = KeyFor(performer, title);
	if (state.byName.contains(key)) {
		return;
	}
	Store(key, image);
	state.notOnDisk.remove(key);
	// On the disk too: the next start shows it at once.
	// Off the main thread: a new list saved dozens while it was painted.
	crl::async([=, path = CachePath(key)] {
		if (!QFile::exists(path)) {
			QDir().mkpath(CacheFolder());
			image.save(path, "JPG", 90);
		}
	});
}

QImage GetByName(const QString &performerTag, const QString &titleTag) {
	// No tags, only a file name like "Artist - Title": split it, else
	// the search looked for "artist title" as a title and found nothing.
	const auto key = KeyOfTags(performerTag, titleTag);
	if (key.isEmpty()) {
		return QImage();
	}
	auto &state = Instance();
	if (const auto cached = CachedByKey(key); !cached.isNull()) {
		return cached;
	}
	const auto [performer, title] = SongName(performerTag, titleTag);
	if (state.pending.contains(key) || KnownMissing(key)) {
		return QImage();
	}
	if (const auto i = RetryAfter.find(key); i != end(RetryAfter)) {
		if (crl::now() < i->second) {
			return QImage();
		}
		RetryAfter.erase(i);
	}
	state.pending.emplace(key);
	Search(key, performer, title, true);
	return QImage();
}

QImage Get(not_null<DocumentData*> document, FullMsgId context) {
	auto &state = Instance();
	const auto now = crl::now();
	auto i = state.media.find(document);
	if (i == end(state.media)) {
		// The media views keep the thumbnails of the songs in memory: only
		// of the songs shown lately, not of all ever seen.
		if (int(state.media.size()) >= kMaxMedia) {
			auto list = std::vector<std::pair<crl::time, DocumentData*>>();
			list.reserve(state.media.size());
			for (const auto &[key, value] : state.media) {
				list.emplace_back(value.used, key.get());
			}
			ranges::sort(list);
			const auto drop = int(list.size()) - kMaxMedia * 3 / 4;
			for (auto k = 0; k < drop; ++k) {
				state.media.remove(list[k].second);
			}
		}
		auto view = document->createMediaView();
		// Songs of the music bots have no message: the thumbnail was never
		// asked for and the cover stayed empty forever.
		view->thumbnailWanted(context
			? Data::FileOrigin(context)
			: Data::FileOrigin());
		i = state.media.emplace(document, State::Media{ std::move(view), now }).first;
	}
	i->second.used = now;
	const auto media = i->second.view;
	const auto song = document->song();
	const auto performer = song ? song->performer : QString();
	const auto title = (song && !song->title.isEmpty())
		? song->title
		: document->filename().section('.', 0, -2);
	// The cover this song already has (from the player, "Вы слушали", the
	// last start) is used as is, nothing is asked again.
	// The own thumbnail of the file first: a cover found by the name (maybe
	// of another song) never stands over it.
	if (const auto thumbnail = media->thumbnail()) {
		const auto image = thumbnail->original();
		Remember(performer, title, image);
		return image;
	}
	if (const auto cached = Cached(performer, title); !cached.isNull()) {
		return cached;
	}
	// A thumbnail is coming from Telegram: wait for it, no search for the
	// cover meanwhile (that flooded the queue and slowed all the rest).
	if (document->hasThumbnail()) {
		return QImage();
	}
	return GetByName(performer, title);
}

rpl::producer<> Updates() {
	return Instance().updates.events();
}

QString Normalized(const QString &text) {
	return Normalize(text);
}

bool SameArtist(const QString &a, const QString &b) {
	const auto left = ArtistParts(a);
	const auto right = ArtistParts(b);
	for (const auto &x : left) {
		for (const auto &y : right) {
			if (x == y) {
				return true;
			}
		}
	}
	return false;
}

bool SameTitle(const QString &a, const QString &b) {
	const auto x = Fuzzy(Normalize(a));
	const auto y = Fuzzy(Normalize(b));
	if (x.isEmpty() || y.isEmpty()) {
		return false;
	} else if (x == y) {
		return true;
	}
	// "Song" and "Song Live Version": the shorter one starts the longer.
	const auto &shorter = (x.size() < y.size()) ? x : y;
	const auto &longer = (x.size() < y.size()) ? y : x;
	return (shorter.size() >= 4) && longer.startsWith(shorter);
}

bool Healing() {
	static const auto result = [] {
		const auto folder = CacheFolder();
		const auto mark = folder + u"healed-1"_q;
		if (QFile::exists(mark)) {
			return false;
		}
		auto dir = QDir(folder);
		if (dir.exists()) {
			for (const auto &name : dir.entryList(
					QStringList{ u"*.jpg"_q },
					QDir::Files)) {
				dir.remove(name);
			}
		}
		QDir().mkpath(folder);
		auto file = QFile(mark);
		if (file.open(QIODevice::WriteOnly)) {
			file.write("1");
		}
		LOG(("TG Check covers: the covers kept by the names are dropped "
			"once (some were of other songs)."));
		return true;
	}();
	return result;
}

QImage GetByUrl(const QString &url) {
	if (url.isEmpty()) {
		return QImage();
	}
	auto &state = Instance();
	const auto key = u"url:"_q + url;
	if (const auto cached = CachedByKey(key); !cached.isNull()) {
		return cached;
	}
	if (state.pending.contains(key) || KnownMissing(key)) {
		return QImage();
	}
	if (const auto i = RetryAfter.find(key); i != end(RetryAfter)) {
		if (crl::now() < i->second) {
			return QImage();
		}
		RetryAfter.erase(i);
	}
	state.pending.emplace(key);
	DownloadImage(key, url);
	return QImage();
}

void GetLarge(
		const QString &performerTag,
		const QString &titleTag,
		Fn<void(QImage)> done) {
	const auto [performer, title] = SongName(performerTag, titleTag);
	if (title.trimmed().isEmpty()) {
		done(QImage());
		return;
	}
	static auto cache = std::vector<std::pair<QString, QImage>>();
	const auto key = KeyFor(performer, title);
	for (const auto &[k, image] : cache) {
		if (k == key) {
			done(image);
			return;
		}
	}
	const auto remember = [=](QImage image) {
		if (!image.isNull()) {
			cache.emplace_back(key, image);
			if (cache.size() > 4) {
				cache.erase(begin(cache));
			}
		}
		done(std::move(image));
	};
	Deezer(u"search"_q, {
		{ u"q"_q, (performer + u" "_q + title).trimmed() },
		{ u"limit"_q, u"10"_q },
	}, [=](QJsonObject root) {
		auto found = QString();
		for (const auto &value : root.value(u"data"_q).toArray()) {
			const auto track = value.toObject();
			const auto cover = track.value(u"album"_q).toObject().value(
				u"cover_xl"_q).toString();
			if (!cover.isEmpty() && HitMatches(track, performer, title)) {
				found = cover;
				break;
			}
		}
		if (found.isEmpty()) {
			remember(QImage());
			return;
		}
		Get(QUrl(found), [=](QByteArray bytes, bool ok) {
			remember(ok ? QImage::fromData(bytes) : QImage());
		}, Kind::Image);
	});
}

void Deezer(
		const QString &path,
		std::vector<std::pair<QString, QString>> query,
		Fn<void(QJsonObject)> done) {
	auto url = QUrl(u"https://api.deezer.com/"_q + path);
	auto params = QUrlQuery();
	for (const auto &[key, value] : query) {
		params.addQueryItem(key, value);
	}
	url.setQuery(params);
	Get(url, [=](QByteArray bytes, bool ok) {
		const auto result = ok
			? QJsonDocument::fromJson(bytes).object()
			: QJsonObject();
		if (done) {
			done(result);
		}
	}, Kind::Data);
}

namespace {

qint64 ScaledBytes = 0;
int ScaledCount = 0;

// What the covers take, in the log once a minute (to see the memory).
void LogMemory() {
	static auto last = crl::time(0);
	const auto now = crl::now();
	if (last && now - last < 60000) {
		return;
	}
	last = now;
	const auto &state = Instance();
	LOG(("TG Check memory: covers %1 (%2 MB), scaled %3 (%4 MB), media %5"
		).arg(state.byName.size()
		).arg(state.byNameBytes / (1024 * 1024)
		).arg(ScaledCount
		).arg(ScaledBytes / (1024 * 1024)
		).arg(state.media.size()));
}

} // namespace

void Paint(QPainter &p, QRect rect, const QImage &cover, int radius) {
	auto hq = PainterHighQualityEnabler(p);
	auto path = QPainterPath();
	if (radius < 0) {
		path.addEllipse(QRectF(rect));
	} else {
		path.addRoundedRect(QRectF(rect), radius, radius);
	}
	// Filled through a brush, not clipped: a clip path has no antialiasing
	// and left a jagged square frame around the rounded covers.
	p.save();
	p.setPen(Qt::NoPen);
	if (!cover.isNull()) {
		// The covers made to the size of their places, bounded by memory:
		// four hundred of them (the side player's big ones too) could take
		// a hundred megabytes. The oldest go first.
		struct Scaled {
			QImage image;
			crl::time used = 0;
		};
		static auto cache = base::flat_map<std::pair<qint64, int>, Scaled>();
		static auto cacheBytes = qint64(0);
		constexpr auto kScaledBytes = qint64(24) * 1024 * 1024;
		const auto ratio = style::DevicePixelRatio();
		const auto key = std::make_pair(cover.cacheKey(), rect.width() * 4096 + rect.height());
		const auto now = crl::now();
		auto i = cache.find(key);
		if (i == end(cache)) {
			const auto side = std::min(cover.width(), cover.height());
			auto scaled = cover.copy(
				(cover.width() - side) / 2,
				(cover.height() - side) / 2,
				side,
				side
			).scaled(
				rect.size() * ratio,
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation);
			scaled.setDevicePixelRatio(ratio);
			cacheBytes += scaled.sizeInBytes();
			while (cacheBytes > kScaledBytes && !cache.empty()) {
				auto oldest = begin(cache);
				for (auto j = begin(cache); j != end(cache); ++j) {
					if (j->second.used < oldest->second.used) {
						oldest = j;
					}
				}
				if (now - oldest->second.used < 2000) {
					break;
				}
				cacheBytes -= oldest->second.image.sizeInBytes();
				cache.erase(oldest);
			}
			i = cache.emplace(key, Scaled{ std::move(scaled), now }).first;
		}
		i->second.used = now;
		ScaledBytes = cacheBytes;
		ScaledCount = int(cache.size());
		LogMemory();
		auto brush = QBrush(i->second.image);
		brush.setTransform(QTransform::fromTranslate(rect.x(), rect.y()));
		p.setBrush(brush);
		p.drawPath(path);
	} else {
		auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
		gradient.setColorAt(0., QColor(0x2a, 0xab, 0xee));
		gradient.setColorAt(1., QColor(0x8e, 0x6b, 0xf5));
		p.setBrush(gradient);
		p.drawPath(path);
		// No cover: the white paper plane of Telegram, as in TG Check.
		const auto s = rect.width() / 100.;
		const auto o = QPointF(rect.x(), rect.y());
		const auto at = [&](double x, double y) {
			return o + QPointF(x * s, y * s);
		};
		auto plane = QPainterPath();
		plane.moveTo(at(26, 50));
		plane.lineTo(at(74, 30));
		plane.lineTo(at(66, 72));
		plane.lineTo(at(52, 61));
		plane.lineTo(at(45, 69));
		plane.lineTo(at(44, 57));
		plane.lineTo(at(65, 38));
		plane.lineTo(at(40, 54));
		plane.closeSubpath();
		p.setPen(Qt::NoPen);
		p.setBrush(Qt::white);
		p.drawPath(plane);
	}
	p.restore();
}

void PaintSkeleton(
		QPainter &p,
		QRect rect,
		int radius,
		not_null<QWidget*> widget,
		std::optional<QColor> color) {
	if (rect.isEmpty()) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);
	const auto base = color.value_or(st::windowBgOver->c);
	// One light for all the shapes of the widget: it runs over them
	// together, slowly and evenly.
	constexpr auto kPeriod = crl::time(1500);
	const auto place = p.transform().mapRect(rect);
	const auto wide = std::max(widget->width(), 1);
	const auto phase = (crl::now() % kPeriod) / double(kPeriod);
	const auto center = (phase * 1.8 - 0.4) * wide - (place.x() - rect.x());
	const auto half = wide * 0.28;
	auto light = (base.lightness() < 128)
		? QColor(255, 255, 255, 0x1c)
		: QColor(255, 255, 255, 0x90);
	auto none = light;
	none.setAlpha(0);
	auto gradient = QLinearGradient(center - half, 0, center + half, 0);
	gradient.setColorAt(0., none);
	gradient.setColorAt(0.5, light);
	gradient.setColorAt(1., none);
	p.save();
	p.setPen(Qt::NoPen);
	p.setBrush(base);
	p.drawRoundedRect(QRectF(rect), radius, radius);
	p.setBrush(gradient);
	p.drawRoundedRect(QRectF(rect), radius, radius);
	p.restore();

	// The next frame: one timer for a widget, only the shapes painted.
	static auto waiting = base::flat_map<QWidget*, QRegion>();
	const auto raw = widget.get();
	const auto i = waiting.find(raw);
	if (i != end(waiting)) {
		i->second += place;
		return;
	}
	waiting.emplace(raw, QRegion(place));
	const auto weak = QPointer<QWidget>(raw);
	QTimer::singleShot(33, [=] {
		const auto j = waiting.find(raw);
		if (j == end(waiting)) {
			return;
		}
		const auto region = j->second;
		waiting.erase(j);
		if (weak && weak->isVisible()) {
			weak->update(region);
		}
	});
}

void PaintLoading(
		QPainter &p,
		QRect rect,
		const QImage &cover,
		int radius,
		const QString &key,
		not_null<QWidget*> widget) {
	if (cover.isNull() && !key.isEmpty()) {
		constexpr auto kLookedFor = crl::time(5000);
		static auto asked = base::flat_map<QString, crl::time>();
		const auto now = crl::now();
		if (asked.size() > 600) {
			asked.clear();
		}
		const auto i = asked.emplace(key, now).first;
		if (now - i->second < kLookedFor) {
			PaintSkeleton(p, rect, radius, widget);
			return;
		}
	}
	Paint(p, rect, cover, radius);
}

} // namespace Window::MusicCovers
