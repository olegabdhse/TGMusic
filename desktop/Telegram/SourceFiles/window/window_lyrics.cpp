/*
TG Check: the words of the songs in time, see window_lyrics.h.
*/
#include "window/window_lyrics.h"

#include "base/call_delayed.h"
#include "base/debug_log.h"
#include "settings.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QUrlQuery>
#include <QtGui/QPainter>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <cmath>

namespace Window::Lyrics {
namespace {

// No lyrics found: asked again after a few days (they are added there).
constexpr auto kRetryNone = 3 * 24 * 3600;

struct State {
	QNetworkAccessManager *network = nullptr;
	base::flat_map<QString, std::shared_ptr<const Track>> loaded;
	base::flat_set<QString> pending;
	base::flat_set<QString> none;
	// The sources asked at once: what each gave, -1 while asked.
	struct Race {
		QString netease;
		bool neteaseWords = false;
		int neteaseDone = 0; // 0: asking, 1: answered, 2: no network.
		QString lrclib;
		int lrclibDone = 0;
		bool shown = false; // A provisional answer is shown already.
	};
	base::flat_map<QString, Race> races;
	// No network for a song: asked again not before this moment (else
	// every paint of a player asked again, many times a second).
	base::flat_map<QString, crl::time> retryAt;
	rpl::event_stream<> updates;
};

[[nodiscard]] State &Instance() {
	static auto result = State();
	return result;
}

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/tgcheck_lyrics/"_q;
}

[[nodiscard]] QString KeyFor(const QString &performer, const QString &title) {
	return performer.trimmed().toLower().simplified()
		+ u" - "_q
		+ title.trimmed().toLower().simplified();
}

[[nodiscard]] QString PathFor(const QString &key, const QString &ext) {
	const auto hash = QCryptographicHash::hash(
		key.toUtf8(),
		QCryptographicHash::Sha1).toHex();
	return Folder() + QString::fromLatin1(hash) + ext;
}

// "[01:23.45]" or "<01:23.45>": milliseconds, -1 when not a time.
[[nodiscard]] crl::time ParseTime(QStringView text) {
	const auto colon = text.indexOf(':');
	if (colon <= 0) {
		return -1;
	}
	auto okM = false;
	auto okS = false;
	const auto minutes = text.left(colon).toInt(&okM);
	const auto seconds = text.mid(colon + 1).toDouble(&okS);
	if (!okM || !okS) {
		return -1;
	}
	return crl::time(minutes) * 60000 + crl::time(std::round(seconds * 1000.));
}

// ---- The words of a line by their syllables.

constexpr auto kSyllableMs = crl::time(300);

[[nodiscard]] int Syllables(QStringView word) {
	static const auto vowels = QString::fromUtf8(
		"aeiouy\u0430\u0435\u0451\u0438\u043e\u0443\u044b\u044d\u044e\u044f"
		"\u0456\u0457\u0454\u00e1\u00e9\u00ed\u00f3\u00fa\u00fd\u00e0\u00e8"
		"\u00ec\u00f2\u00f9\u00e4\u00eb\u00ef\u00f6\u00fc\u00e5\u00e6\u00f8");
	auto count = 0;
	auto letters = 0;
	auto wide = 0;
	auto inVowel = false;
	for (const auto ch : word) {
		if (!ch.isLetter()) {
			inVowel = false;
			continue;
		}
		++letters;
		if (ch.unicode() >= 0x2E80) {
			++wide; // A letter of the East: a syllable each.
		}
		const auto vowel = vowels.contains(ch.toLower());
		if (vowel && !inVowel) {
			++count;
		}
		inVowel = vowel;
	}
	if (wide) {
		return wide + count;
	}
	return count ? count : (letters ? std::max(1, (letters + 2) / 3) : 0);
}

struct Piece {
	int from = 0;
	int till = 0;
	int weight = 0;
};

[[nodiscard]] std::vector<Piece> Pieces(const QString &text) {
	auto result = std::vector<Piece>();
	auto i = 0;
	const auto size = int(text.size());
	while (i < size) {
		while (i < size && text[i].isSpace()) {
			++i;
		}
		const auto from = i;
		while (i < size && !text[i].isSpace()) {
			++i;
		}
		if (i > from) {
			const auto weight = Syllables(QStringView(text).mid(from, i - from));
			if (!weight && !result.empty()) {
				result.back().till = i; // A dash, a comma: with the word.
			} else {
				result.push_back({ from, i, std::max(weight, 1) });
			}
		}
	}
	return result;
}

[[nodiscard]] int Weight(const std::vector<Piece> &pieces) {
	auto result = 0;
	for (const auto &piece : pieces) {
		result += piece.weight;
	}
	return result;
}

// The words over [from, till) by their syllables.
void SpreadWords(Line &line, crl::time from, crl::time till) {
	const auto pieces = Pieces(line.text);
	const auto total = Weight(pieces);
	line.words.clear();
	if (!total || till <= from) {
		return;
	}
	auto before = 0;
	for (const auto &piece : pieces) {
		line.words.push_back({
			.start = from + (till - from) * before / total,
			.from = piece.from,
			.till = piece.till,
		});
		before += piece.weight;
	}
	line.sung = till;
}

// Without the voice: a syllable takes about a third of a second, a pause
// after the line is not sung.
[[nodiscard]] crl::time GuessSung(const Line &line, crl::time next) {
	const auto total = Weight(Pieces(line.text));
	return std::min(next, line.start + total * kSyllableMs + 400);
}

[[nodiscard]] std::shared_ptr<const Track> Parse(const QString &lrc) {
	auto result = std::make_shared<Track>();
	for (const auto &raw : lrc.split('\n')) {
		auto rest = QStringView(raw).trimmed();
		auto times = std::vector<crl::time>();
		while (rest.startsWith('[')) {
			const auto close = rest.indexOf(']');
			if (close < 0) {
				break;
			}
			const auto time = ParseTime(rest.mid(1, close - 1));
			if (time >= 0) {
				times.push_back(time);
			}
			rest = rest.mid(close + 1);
		}
		if (times.empty()) {
			continue; // The tags of the file ([ar:], [ti:]) or a plain line.
		}
		// The times of the words: "<01:23.45>word <01:24.00>word".
		auto line = Line();
		auto i = 0;
		while (i < rest.size()) {
			if (rest[i] == '<') {
				const auto close = rest.indexOf('>', i);
				const auto time = (close > i)
					? ParseTime(rest.mid(i + 1, close - i - 1))
					: crl::time(-1);
				if (time >= 0) {
					if (!line.words.empty()) {
						line.words.back().till = line.text.size();
					}
					line.words.push_back({ .start = time, .from = int(line.text.size()) });
					i = close + 1;
					continue;
				}
			}
			line.text.append(rest[i]);
			++i;
		}
		if (!line.words.empty()) {
			line.words.back().till = line.text.size();
		}
		// Spaces at the ends are not lit (the words keep their places).
		while (!line.text.isEmpty() && line.text.back().isSpace()) {
			line.text.chop(1);
		}
		for (auto &word : line.words) {
			word.till = std::min(word.till, int(line.text.size()));
			word.from = std::min(word.from, word.till);
		}
		for (const auto time : times) {
			auto copy = line;
			copy.start = time;
			result->lines.push_back(std::move(copy));
		}
	}
	ranges::sort(result->lines, ranges::less(), &Line::start);
	for (auto i = 0; i < int(result->lines.size()); ++i) {
		auto &line = result->lines[i];
		line.end = (i + 1 < int(result->lines.size()))
			? result->lines[i + 1].start
			: (line.start + 6000);
	}
	if (result->lines.empty()) {
		return nullptr;
	}
	result->byWords = ranges::any_of(result->lines, [](const Line &line) {
		return !line.words.empty();
	});
	if (!result->byWords) {
		for (auto &line : result->lines) {
			SpreadWords(line, line.start, GuessSung(line, line.end));
		}
	}
	return result;
}


void Finish(const QString &key, const QString &lrc) {
	auto &state = Instance();
	state.pending.remove(key);
	state.none.remove(key);
	QDir().mkpath(Folder());
	if (lrc.trimmed().isEmpty()) {
		state.none.emplace(key);
		auto file = QFile(PathFor(key, u".none2"_q));
		if (file.open(QIODevice::WriteOnly)) {
			file.write(QByteArray::number(QDateTime::currentSecsSinceEpoch()));
		}
		LOG(("TG Check lyrics: none for a song."));
	} else {
		auto file = QFile(PathFor(key, u".lrc2"_q));
		if (file.open(QIODevice::WriteOnly)) {
			file.write(lrc.toUtf8());
		}
		if (const auto parsed = Parse(lrc)) {
			state.loaded[key] = parsed;
		} else {
			state.none.emplace(key);
		}
	}
	state.updates.fire({});
}

// What the sources gave so far decides: NetEase's words at once; else,
// when both answered, NetEase's lines, then LRCLIB's; LRCLIB's lines are
// shown in a moment if NetEase is slow (its words replace them later).
void Decide(const QString &key) {
	auto &state = Instance();
	const auto i = state.races.find(key);
	if (i == end(state.races)) {
		return;
	}
	auto &race = i->second;
	if (race.neteaseWords) {
		const auto text = race.netease;
		state.races.erase(i);
		Finish(key, text);
		return;
	}
	if (race.neteaseDone && race.lrclibDone) {
		const auto offline = (race.neteaseDone == 2)
			&& (race.lrclibDone == 2);
		const auto text = !race.netease.isEmpty()
			? race.netease
			: race.lrclib;
		const auto shown = race.shown;
		state.races.erase(i);
		if (shown && text.isEmpty()) {
			return;
		} else if (offline && text.isEmpty()) {
			// No network: not "none", asked again in a minute.
			state.pending.remove(key);
			state.retryAt[key] = crl::now() + 60000;
		} else if (!shown || !text.isEmpty()) {
			Finish(key, text);
		}
		return;
	}
	if (race.lrclibDone && !race.lrclib.isEmpty() && !race.shown) {
		base::call_delayed(2500, [=] {
			auto &state = Instance();
			const auto i = state.races.find(key);
			if (i == end(state.races) || i->second.shown) {
				return;
			}
			i->second.shown = true;
			LOG(("TG Check lyrics: LRCLIB first, NetEase is slow."));
			const auto text = i->second.lrclib;
			Finish(key, text);
			// Still asked: NetEase's words replace these lines.
			state.pending.emplace(key);
		});
	}
}

void NeteaseDone(
		const QString &key,
		const QString &text,
		bool words,
		bool offline) {
	auto &state = Instance();
	auto &race = state.races[key];
	race.netease = text;
	race.neteaseWords = words && !text.isEmpty();
	race.neteaseDone = offline ? 2 : 1;
	Decide(key);
}

void LrclibDone(const QString &key, const QString &text, bool offline) {
	auto &state = Instance();
	auto &race = state.races[key];
	race.lrclib = text;
	race.lrclibDone = offline ? 2 : 1;
	Decide(key);
}

[[nodiscard]] QNetworkRequest Request(const QUrl &url) {
	auto request = QNetworkRequest(url);
	const auto netease = url.host().endsWith(u"163.com"_q);
	request.setHeader(
		QNetworkRequest::UserAgentHeader,
		netease ? u"Mozilla/5.0"_q : u"TGMusic"_q);
	if (netease) {
		request.setRawHeader("Referer", "https://music.163.com/");
	}
	request.setTransferTimeout(8000);
	return request;
}

void GetJson(const QUrl &url, Fn<void(QJsonDocument, int)> done) {
	auto &state = Instance();
	if (!state.network) {
		state.network = new QNetworkAccessManager();
	}
	const auto reply = state.network->get(Request(url));
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto code = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		done(QJsonDocument::fromJson(reply->readAll()), code);
	});
}

// "Song (feat. X) [Remix]" is searched as "Song" too.
[[nodiscard]] QString Cleaned(const QString &title) {
	static const auto brackets = QRegularExpression(
		uR"(\s*[\(\[][^\)\]]*[\)\]])"_q);
	return QString(title).remove(brackets).trimmed();
}

void Search(
		const QString &key,
		const QString &performer,
		const QString &title,
		crl::time duration) {
	auto url = QUrl(u"https://lrclib.net/api/search"_q);
	auto query = QUrlQuery();
	query.addQueryItem(u"track_name"_q, Cleaned(title));
	if (!performer.trimmed().isEmpty()) {
		query.addQueryItem(u"artist_name"_q, performer);
	}
	url.setQuery(query);
	GetJson(url, [=](QJsonDocument document, int code) {
		if (code == 0) {
			// No network: not "none", asked again on the next song.
			LrclibDone(key, QString(), true);
			return;
		}
		const auto seconds = duration / 1000.;
		auto best = QString();
		auto bestDelta = 1e9;
		for (const auto &value : document.array()) {
			const auto object = value.toObject();
			const auto synced = object.value(u"syncedLyrics"_q).toString();
			if (synced.isEmpty()) {
				continue;
			}
			const auto delta = (duration > 0)
				? std::abs(object.value(u"duration"_q).toDouble() - seconds)
				: 0.;
			if (duration > 0 && delta > 4.) {
				continue; // Another version of the song: the times differ.
			}
			if (delta < bestDelta) {
				bestDelta = delta;
				best = synced;
			}
		}
		LrclibDone(key, best, false);
	});
}

void Load(
		const QString &key,
		const QString &performer,
		const QString &title,
		crl::time duration) {
	auto url = QUrl(u"https://lrclib.net/api/get"_q);
	auto query = QUrlQuery();
	query.addQueryItem(u"artist_name"_q, performer);
	query.addQueryItem(u"track_name"_q, title);
	if (duration > 0) {
		query.addQueryItem(
			u"duration"_q,
			QString::number(int(std::round(duration / 1000.))));
	}
	url.setQuery(query);
	GetJson(url, [=](QJsonDocument document, int code) {
		const auto synced = document.object().value(
			u"syncedLyrics"_q).toString();
		if (!synced.isEmpty()) {
			LrclibDone(key, synced, false);
		} else if (code == 0) {
			LrclibDone(key, QString(), true);
		} else {
			Search(key, performer, title, duration);
		}
	});
}

// "[mm:ss.xx]" / "<mm:ss.xx>" of the enhanced LRC.
[[nodiscard]] QString LrcTime(crl::time ms) {
	ms = std::max(ms, crl::time(0));
	return u"%1:%2.%3"_q
		.arg(ms / 60000, 2, 10, QChar('0'))
		.arg((ms / 1000) % 60, 2, 10, QChar('0'))
		.arg((ms % 1000) / 10, 2, 10, QChar('0'));
}

// The credits NetEase puts as lines ("作词 : ...", "作曲: ...").
[[nodiscard]] bool IsCredits(const QString &text) {
	static const auto credits = QRegularExpression(
		uR"(^\s*(作词|作曲|编曲|制作人|混音|母带|和声|吉他|贝斯|鼓|录音|监制|出品|OP|SP)\s*[:：])"_q);
	return credits.match(text).hasMatch();
}

// NetEase's words in time: "[start,length](start,length,0)word(...)word"
// as an enhanced LRC ("[mm:ss.xx]<mm:ss.xx>word<mm:ss.xx>word").
[[nodiscard]] QString FromYrc(const QString &yrc) {
	static const auto head = QRegularExpression(uR"(^\[(\d+),(\d+)\])"_q);
	static const auto word = QRegularExpression(
		uR"(\((\d+),(\d+),[-\d]+\)([^(]*))"_q);
	auto result = QString();
	for (const auto &raw : yrc.split('\n')) {
		const auto line = raw.trimmed();
		const auto match = head.match(line);
		if (!match.hasMatch()) {
			continue; // {"t":..} credits.
		}
		auto text = QString();
		auto plain = QString();
		auto words = word.globalMatch(line, match.capturedEnd());
		while (words.hasNext()) {
			const auto w = words.next();
			text += u"<"_q + LrcTime(w.captured(1).toLongLong()) + u">"_q
				+ w.captured(3);
			plain += w.captured(3);
		}
		if (plain.trimmed().isEmpty() || IsCredits(plain)) {
			continue;
		}
		result += u"["_q + LrcTime(match.captured(1).toLongLong()) + u"]"_q
			+ text + u"\n"_q;
	}
	return result;
}

// NetEase's LRC without its credits lines.
[[nodiscard]] QString CleanNeteaseLrc(const QString &lrc) {
	auto result = QString();
	for (const auto &raw : lrc.split('\n')) {
		const auto line = raw.trimmed();
		if (!line.startsWith('[')) {
			continue;
		}
		const auto close = line.indexOf(']');
		if (close > 0 && IsCredits(line.mid(close + 1))) {
			continue;
		}
		result += line + u"\n"_q;
	}
	return result;
}

[[nodiscard]] QString Simple(const QString &text) {
	auto result = Cleaned(text).toLower();
	result.remove(QRegularExpression(uR"([^\p{L}\p{N}]+)"_q));
	return result;
}

// NetEase (the words in time for many songs), else LRCLIB.
void LoadNetease(
		const QString &key,
		const QString &performer,
		const QString &title,
		crl::time duration) {
	const auto fallback = [=] { NeteaseDone(key, QString(), false, false); };
	auto url = QUrl(u"https://music.163.com/api/cloudsearch/pc"_q);
	auto query = QUrlQuery();
	query.addQueryItem(
		u"s"_q,
		(performer.trimmed() + u" "_q + Cleaned(title)).trimmed());
	query.addQueryItem(u"type"_q, u"1"_q);
	query.addQueryItem(u"limit"_q, u"10"_q);
	url.setQuery(query);
	GetJson(url, [=](QJsonDocument document, int code) {
		if (code == 0) {
			NeteaseDone(key, QString(), false, true);
			return;
		}
		const auto songs = document.object().value(u"result"_q).toObject()
			.value(u"songs"_q).toArray();
		const auto wantedTitle = Simple(title);
		const auto wantedArtist = Simple(performer);
		auto bestId = qint64(0);
		auto bestDelta = 1e9;
		for (const auto &value : songs) {
			const auto song = value.toObject();
			const auto name = Simple(song.value(u"name"_q).toString());
			if (name.isEmpty()
				|| wantedTitle.isEmpty()
				|| (!name.contains(wantedTitle) && !wantedTitle.contains(name))) {
				continue;
			}
			auto artistOk = wantedArtist.isEmpty();
			for (const auto &artist : song.value(u"ar"_q).toArray()) {
				const auto a = Simple(artist.toObject().value(u"name"_q).toString());
				if (!a.isEmpty()
					&& (wantedArtist.contains(a) || a.contains(wantedArtist))) {
					artistOk = true;
				}
			}
			if (!artistOk) {
				continue;
			}
			const auto length = song.value(u"dt"_q).toDouble();
			const auto delta = (duration > 0)
				? std::abs(length - double(duration)) / 1000.
				: 0.;
			if (duration > 0 && delta > 4.) {
				continue; // Another version: the times differ.
			}
			if (delta < bestDelta) {
				bestDelta = delta;
				bestId = qint64(song.value(u"id"_q).toDouble());
			}
		}
		if (!bestId) {
			fallback();
			return;
		}
		auto url = QUrl(u"https://music.163.com/api/song/lyric/v1"_q);
		auto query = QUrlQuery();
		query.addQueryItem(u"id"_q, QString::number(bestId));
		for (const auto &name : { u"lv"_q, u"yv"_q }) {
			query.addQueryItem(name, u"1"_q);
		}
		for (const auto &name : { u"tv"_q, u"rv"_q, u"kv"_q }) {
			query.addQueryItem(name, u"0"_q);
		}
		url.setQuery(query);
		GetJson(url, [=](QJsonDocument document, int code) {
			if (code == 0) {
				NeteaseDone(key, QString(), false, true);
				return;
			}
			const auto object = document.object();
			const auto yrc = FromYrc(object.value(u"yrc"_q).toObject()
				.value(u"lyric"_q).toString());
			if (Parse(yrc)) {
				LOG(("TG Check lyrics: NetEase, by words."));
				NeteaseDone(key, yrc, true, false);
				return;
			}
			const auto lrc = CleanNeteaseLrc(object.value(u"lrc"_q)
				.toObject().value(u"lyric"_q).toString());
			if (Parse(lrc)) {
				LOG(("TG Check lyrics: NetEase, by lines."));
				NeteaseDone(key, lrc, false, false);
				return;
			}
			fallback();
		});
	});
}

} // namespace

std::shared_ptr<const Track> Get(
		const QString &performer,
		const QString &title,
		crl::time duration) {
	if (title.trimmed().isEmpty()) {
		return nullptr;
	}
	auto &state = Instance();
	const auto key = KeyFor(performer, title);
	if (const auto i = state.loaded.find(key); i != end(state.loaded)) {
		return i->second;
	}
	if (state.pending.contains(key) || state.none.contains(key)) {
		return nullptr;
	}
	if (const auto i = state.retryAt.find(key); i != end(state.retryAt)) {
		if (crl::now() < i->second) {
			return nullptr;
		}
		state.retryAt.erase(i);
	}
	// From the disk first.
	{
		auto file = QFile(PathFor(key, u".lrc2"_q));
		if (file.open(QIODevice::ReadOnly)) {
			if (const auto parsed = Parse(QString::fromUtf8(file.readAll()))) {
				state.loaded.emplace(key, parsed);
					return parsed;
			}
		}
		auto none = QFile(PathFor(key, u".none2"_q));
		if (none.open(QIODevice::ReadOnly)) {
			const auto when = none.readAll().toLongLong();
			if (QDateTime::currentSecsSinceEpoch() - when < kRetryNone) {
				state.none.emplace(key);
				return nullptr;
			}
		}
	}
	state.pending.emplace(key);
	state.races[key] = State::Race();
	LoadNetease(key, performer, title, duration);
	Load(key, performer, title, duration);
	return nullptr;
}

rpl::producer<> Updates() {
	return Instance().updates.events();
}

void Refresh() {
	Instance().updates.fire({});
}

At Find(const Track &track, crl::time position) {
	const auto &lines = track.lines;
	const auto i = ranges::upper_bound(
		lines,
		position,
		ranges::less(),
		&Line::start);
	if (i == begin(lines)) {
		return {};
	}
	const auto index = int(i - begin(lines)) - 1;
	const auto &line = lines[index];
	const auto letters = int(line.text.size());
	auto result = At{ .line = index };
	if (!letters) {
		return result;
	}
	if (!line.words.empty()) {
		// By the words: the letters of the sung word fill in its time.
		auto lit = 0.;
		for (auto k = 0; k != int(line.words.size()); ++k) {
			const auto &word = line.words[k];
			if (word.start > position) {
				break;
			}
			const auto till = (k + 1 < int(line.words.size()))
				? line.words[k + 1].start
				: (line.sung > word.start)
				? std::min(line.end, line.sung)
				: std::min(line.end, word.start + 1500);
			const auto part = std::clamp(
				(position - word.start) / double(std::max(till - word.start, crl::time(1))),
				0.,
				1.);
			lit = word.from + (word.till - word.from) * part;
		}
		result.lit = lit;
		return result;
	}
	// By the line: its time over the letters (a pause after a line is not
	// sung: the letters take at most about a fifth of a second each).
	const auto sung = std::min(
		line.end - line.start,
		crl::time(letters) * 220 + 600);
	result.lit = letters * std::clamp(
		(position - line.start) / double(std::max(sung, crl::time(1))),
		0.,
		1.);
	return result;
}

void PaintLine(
		QPainter &p,
		QRect rect,
		const QString &text,
		float64 lit,
		const QFont &font,
		QColor dim,
		QColor bright,
		bool center) {
	if (text.isEmpty() || rect.isEmpty()) {
		return;
	}
	const auto metrics = QFontMetricsF(font);
	const auto width = metrics.horizontalAdvance(text);
	const auto whole = std::clamp(int(std::floor(lit)), 0, int(text.size()));
	const auto part = std::clamp(lit - whole, 0., 1.);
	const auto xLit = metrics.horizontalAdvance(text.left(whole))
		+ ((whole < text.size())
			? (part * metrics.horizontalAdvance(text.mid(whole, 1)))
			: 0.);
	auto x0 = double(rect.x());
	if (width <= rect.width()) {
		if (center) {
			x0 += (rect.width() - width) / 2.;
		}
	} else {
		// Longer than the place: slides along with the lit part.
		const auto shift = std::clamp(
			xLit - rect.width() * 0.55,
			0.,
			width - rect.width());
		x0 -= shift;
	}
	p.save();
	p.setClipRect(rect, Qt::IntersectClip);
	p.setFont(font);
	if (lit <= 0.) {
		p.setPen(dim);
	} else if (whole >= text.size()) {
		p.setPen(bright);
	} else {
		// A soft edge about a letter wide runs along the letters.
		const auto soft = std::max(metrics.height() * 0.5, 4.);
		auto gradient = QLinearGradient(
			x0 + xLit - soft * 0.5,
			0.,
			x0 + xLit + soft * 0.5,
			0.);
		gradient.setColorAt(0., bright);
		gradient.setColorAt(1., dim);
		p.setPen(QPen(QBrush(gradient), 1.));
	}
	const auto baseline = rect.y()
		+ (rect.height() - metrics.height()) / 2.
		+ metrics.ascent();
	p.drawText(QPointF(x0, baseline), text);
	p.restore();
}

} // namespace Window::Lyrics
