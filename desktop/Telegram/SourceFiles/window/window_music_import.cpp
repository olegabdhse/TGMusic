/*
TG Check: playlist import, see window_music_import.h.
*/
#include "window/window_music_import.h"
#include "window/window_lang.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDate>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Window::MusicImport {
namespace {

constexpr auto kMaxSongs = 500;

[[nodiscard]] QNetworkAccessManager *Network() {
	static const auto result = new QNetworkAccessManager(
		QCoreApplication::instance());
	return result;
}

// The services give the data to an ordinary browser.
void Get(const QString &url, Fn<void(QByteArray, QUrl)> done) {
	auto request = QNetworkRequest(QUrl(url));
	request.setHeader(
		QNetworkRequest::UserAgentHeader,
		u"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
		"(KHTML, like Gecko) Chrome/126.0 Safari/537.36"_q);
	request.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	request.setTransferTimeout(20000);
	const auto reply = Network()->get(request);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto ok = (reply->error() == QNetworkReply::NoError);
		done(ok ? reply->readAll() : QByteArray(), reply->url());
	});
}

const auto kSpotify = QRegularExpression(
	u"open\\.spotify\\.com/(?:[a-z-]+/)?(?:embed/)?(playlist|album|track)/([A-Za-z0-9]+)"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kYandexPlaylist = QRegularExpression(
	u"music\\.yandex\\.[a-z]+/users/([^/?#]+)/playlists/(\\d+)"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kYandexUuid = QRegularExpression(
	u"music\\.yandex\\.[a-z]+/playlists?/([0-9a-z.-]{8,})"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kYandexAlbum = QRegularExpression(
	u"music\\.yandex\\.[a-z]+/album/(\\d+)(?:/track/(\\d+))?"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kDeezer = QRegularExpression(
	u"deezer\\.com/(?:[a-z]{2}/)?(playlist|album|track)/(\\d+)"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kDeezerShort = QRegularExpression(
	u"(?:deezer\\.page\\.link|link\\.deezer\\.com)/\\S+"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kYouTube = QRegularExpression(
	u"(?:youtube\\.com|youtu\\.be)/\\S*[?&]list=([A-Za-z0-9_-]+)"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kClosed = QRegularExpression(
	u"(?:vk\\.com|vk\\.ru|soundcloud\\.com|boom\\.ru|tidal\\.com|music\\.amazon)\\S*"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kAnyUrl = QRegularExpression(
	u"https?://\\S+"_q,
	QRegularExpression::CaseInsensitiveOption);
const auto kSeparator = QRegularExpression(u"\\s+[-–—]\\s+"_q);
const auto kNumbering = QRegularExpression(u"^\\s*(?:\\d+[.)]\\s*|[-•*]\\s+)"_q);

[[nodiscard]] Result FromText(const QString &text) {
	auto result = Result();
	for (const auto &raw : text.split('\n')) {
		auto line = raw.trimmed();
		line.remove(kNumbering);
		line = line.trimmed();
		if (line.isEmpty() || kAnyUrl.match(line).hasMatch()) {
			continue;
		}
		const auto parts = line.split(kSeparator);
		auto song = Song();
		if (parts.size() >= 2) {
			song.performer = parts[0].trimmed();
			song.title = parts.mid(1).join(u" - "_q).trimmed();
		} else {
			song.title = line;
		}
		result.songs.push_back(song);
		if (result.songs.size() == kMaxSongs) {
			break;
		}
	}
	static const auto months = std::array<QString, 12>{
		Window::Tr(u"января"_q), Window::Tr(u"февраля"_q), Window::Tr(u"марта"_q), Window::Tr(u"апреля"_q), Window::Tr(u"мая"_q), Window::Tr(u"июня"_q),
		Window::Tr(u"июля"_q), Window::Tr(u"августа"_q), Window::Tr(u"сентября"_q), Window::Tr(u"октября"_q), Window::Tr(u"ноября"_q), Window::Tr(u"декабря"_q),
	};
	const auto today = QDate::currentDate();
	result.title = Window::Tr(u"Мой плейлист · %1 %2"_q).arg(today.day()).arg(months[today.month() - 1]);
	result.source = Window::Tr(u"Из списка"_q);
	return result;
}

void Deezer(const QString &kind, const QString &id, Fn<void(Result)> done, Fn<void(QString)> fail) {
	const auto url = u"https://api.deezer.com/%1/%2"_q.arg(kind, id)
		+ ((kind == u"track"_q) ? QString() : u"?limit=%1"_q.arg(kMaxSongs));
	Get(url, [=](QByteArray bytes, QUrl) {
		const auto root = QJsonDocument::fromJson(bytes).object();
		if (bytes.isEmpty() || root.contains(u"error"_q)) {
			fail(QString());
			return;
		}
		const auto song = [](const QJsonObject &t, const QString &fallback) {
			auto result = Song();
			result.performer = t.value(u"artist"_q).toObject().value(u"name"_q).toString();
			result.title = t.value(u"title_short"_q).toString();
			if (result.title.isEmpty()) {
				result.title = t.value(u"title"_q).toString();
			}
			result.cover = t.value(u"album"_q).toObject().value(u"cover_big"_q).toString();
			if (result.cover.isEmpty()) {
				result.cover = fallback;
			}
			result.duration = crl::time(t.value(u"duration"_q).toDouble() * 1000);
			return result;
		};
		auto result = Result();
		result.source = u"Deezer"_q;
		if (kind == u"track"_q) {
			const auto one = song(root, QString());
			result.title = one.title;
			result.cover = one.cover;
			result.songs.push_back(one);
		} else {
			result.title = root.value(u"title"_q).toString();
			result.cover = root.value(u"picture_big"_q).toString();
			if (result.cover.isEmpty()) {
				result.cover = root.value(u"cover_big"_q).toString();
			}
			const auto list = root.value(u"tracks"_q).toObject().value(u"data"_q).toArray();
			for (const auto &value : list) {
				result.songs.push_back(song(value.toObject(), result.cover));
			}
		}
		done(std::move(result));
	});
}

[[nodiscard]] QString YandexCover(const QJsonObject &object, const QString &name) {
	const auto uri = object.value(name).toString();
	return uri.isEmpty() ? QString() : (u"https://"_q + QString(uri).replace(u"%%"_q, u"400x400"_q));
}

[[nodiscard]] Song YandexSong(const QJsonObject &t) {
	auto result = Song();
	auto artists = QStringList();
	for (const auto &artist : t.value(u"artists"_q).toArray()) {
		const auto name = artist.toObject().value(u"name"_q).toString();
		if (!name.isEmpty()) {
			artists.push_back(name);
		}
	}
	result.performer = artists.join(u", "_q);
	result.title = t.value(u"title"_q).toString();
	const auto version = t.value(u"version"_q).toString();
	if (!version.isEmpty()) {
		result.title += u" (%1)"_q.arg(version);
	}
	result.duration = crl::time(t.value(u"durationMs"_q).toDouble());
	result.cover = YandexCover(t, u"coverUri"_q);
	return result;
}

void Yandex(const QString &path, bool album, Fn<void(Result)> done, Fn<void(QString)> fail) {
	Get(u"https://api.music.yandex.net/"_q + path, [=](QByteArray bytes, QUrl) {
		const auto root = QJsonDocument::fromJson(bytes).object();
		const auto value = root.value(u"result"_q);
		auto result = Result();
		result.source = Window::Tr(u"Яндекс Музыка"_q);
		if (value.isArray()) {
			// One track.
			for (const auto &t : value.toArray()) {
				result.songs.push_back(YandexSong(t.toObject()));
			}
			if (!result.songs.empty()) {
				result.title = result.songs.front().title;
				result.cover = result.songs.front().cover;
			}
		} else if (value.isObject()) {
			const auto r = value.toObject();
			result.title = r.value(u"title"_q).toString();
			if (album) {
				result.cover = YandexCover(r, u"coverUri"_q);
				for (const auto &volume : r.value(u"volumes"_q).toArray()) {
					for (const auto &t : volume.toArray()) {
						result.songs.push_back(YandexSong(t.toObject()));
					}
				}
			} else {
				result.cover = YandexCover(r, u"ogImage"_q);
				for (const auto &item : r.value(u"tracks"_q).toArray()) {
					const auto t = item.toObject().value(u"track"_q).toObject();
					if (!t.isEmpty()) {
						result.songs.push_back(YandexSong(t));
					}
				}
			}
		} else {
			fail(QString());
			return;
		}
		done(std::move(result));
	});
}

void Spotify(const QString &kind, const QString &id, Fn<void(Result)> done, Fn<void(QString)> fail) {
	Get(u"https://open.spotify.com/embed/%1/%2"_q.arg(kind, id), [=](QByteArray bytes, QUrl) {
		static const auto next = QRegularExpression(
			u"<script id=\"__NEXT_DATA__\"[^>]*>(.+?)</script>"_q,
			QRegularExpression::DotMatchesEverythingOption);
		const auto match = next.match(QString::fromUtf8(bytes));
		if (!match.hasMatch()) {
			fail(QString());
			return;
		}
		const auto entity = QJsonDocument::fromJson(match.captured(1).toUtf8()).object()
			.value(u"props"_q).toObject()
			.value(u"pageProps"_q).toObject()
			.value(u"state"_q).toObject()
			.value(u"data"_q).toObject()
			.value(u"entity"_q).toObject();
		if (entity.isEmpty()) {
			fail(QString());
			return;
		}
		auto result = Result();
		result.source = u"Spotify"_q;
		result.title = entity.value(u"title"_q).toString();
		if (result.title.isEmpty()) {
			result.title = entity.value(u"name"_q).toString();
		}
		for (const auto &source : entity.value(u"coverArt"_q).toObject().value(u"sources"_q).toArray()) {
			result.cover = source.toObject().value(u"url"_q).toString();
			if (!result.cover.isEmpty()) {
				break;
			}
		}
		const auto list = entity.value(u"trackList"_q).toArray();
		for (const auto &value : list) {
			const auto t = value.toObject();
			auto song = Song();
			song.performer = t.value(u"subtitle"_q).toString().replace(QChar(0x00A0), ' ');
			song.title = t.value(u"title"_q).toString();
			song.duration = crl::time(t.value(u"duration"_q).toDouble());
			if (kind != u"playlist"_q) {
				song.cover = result.cover;
			}
			result.songs.push_back(song);
		}
		if (list.isEmpty() && kind == u"track"_q) {
			auto song = Song();
			song.performer = entity.value(u"subtitle"_q).toString();
			song.title = result.title;
			song.cover = result.cover;
			result.songs.push_back(song);
		}
		done(std::move(result));
	});
}

void YouTube(const QString &list, Fn<void(Result)> done, Fn<void(QString)> fail) {
	Get(u"https://www.youtube.com/playlist?list=%1&hl=ru"_q.arg(list), [=](QByteArray bytes, QUrl) {
		const auto html = QString::fromUtf8(bytes);
		static const auto title = QRegularExpression(
			u"\"lockupMetadataViewModel\":\\{\"title\":\\{\"content\":\"((?:[^\"\\\\]|\\\\.)*)\""_q);
		static const auto name = QRegularExpression(u"<meta property=\"og:title\" content=\"([^\"]*)"_q);
		static const auto noise = QRegularExpression(
			u"\\s*[\\(\\[][^\\)\\]]*(?:official|video|audio|lyric|клип|hd|4k)[^\\)\\]]*[\\)\\]]"_q,
			QRegularExpression::CaseInsensitiveOption);
		auto result = Result();
		result.source = u"YouTube"_q;
		auto i = title.globalMatch(html);
		while (i.hasNext()) {
			auto text = QJsonDocument::fromJson(
				(u"[\""_q + i.next().captured(1) + u"\"]"_q).toUtf8()).array().at(0).toString();
			text.remove(noise);
			text = text.trimmed();
			const auto parts = text.split(kSeparator);
			auto song = Song();
			if (parts.size() >= 2) {
				song.performer = parts[0].trimmed();
				song.title = parts.mid(1).join(u" - "_q).trimmed();
			} else {
				song.title = text;
			}
			if (!song.title.isEmpty()) {
				result.songs.push_back(song);
			}
		}
		const auto named = name.match(html);
		result.title = named.hasMatch() ? named.captured(1) : u"YouTube"_q;
		if (result.songs.empty()) {
			fail(QString());
			return;
		}
		done(std::move(result));
	});
}

} // namespace

bool IsMusicLink(const QString &text) {
	const auto t = text.trimmed();
	if (t.isEmpty() || t.contains('\n')) {
		return false;
	}
	for (const auto &re : { kSpotify, kYandexPlaylist, kYandexUuid, kYandexAlbum, kDeezer, kDeezerShort, kYouTube, kClosed }) {
		if (re.match(t).hasMatch()) {
			return true;
		}
	}
	return false;
}

void Import(
		const QString &input,
		Fn<void(Result)> done,
		Fn<void(QString)> fail) {
	const auto text = input.trimmed();
	if (text.isEmpty()) {
		fail(Window::Tr(u"Вставьте ссылку или список песен."_q));
		return;
	}
	if (text.contains('\n')
		|| (!kAnyUrl.match(text).hasMatch() && !IsMusicLink(text))) {
		auto result = FromText(text);
		if (result.songs.empty()) {
			fail(Window::Tr(u"Не нашлось ни одной песни: нужна ссылка или строки «Исполнитель — Название»."_q));
		} else {
			done(std::move(result));
		}
		return;
	}
	const auto finish = [=](Result result) {
		if (result.songs.empty()) {
			fail(Window::Tr(u"В плейлисте не нашлось песен. Он должен быть открытым."_q));
			return;
		}
		if (result.songs.size() > kMaxSongs) {
			result.songs.resize(kMaxSongs);
		}
		if (result.title.isEmpty()) {
			result.title = Window::Tr(u"Плейлист"_q);
		}
		result.link = text;
		done(std::move(result));
	};
	const auto noAnswer = [=](QString) {
		fail(Window::Tr(u"Площадка не ответила. Проверьте ссылку: плейлист должен быть открытым."_q));
	};
	if (const auto m = kDeezerShort.match(text); m.hasMatch()) {
		// A short link: follow it to the real one.
		Get(kAnyUrl.match(text).captured(0), [=](QByteArray, QUrl url) {
			const auto full = kDeezer.match(url.toString());
			if (full.hasMatch()) {
				Deezer(full.captured(1).toLower(), full.captured(2), finish, noAnswer);
			} else {
				noAnswer(QString());
			}
		});
	} else if (const auto m = kSpotify.match(text); m.hasMatch()) {
		Spotify(m.captured(1).toLower(), m.captured(2), finish, noAnswer);
	} else if (const auto m = kYandexPlaylist.match(text); m.hasMatch()) {
		Yandex(u"users/%1/playlists/%2"_q.arg(m.captured(1), m.captured(2)), false, finish, noAnswer);
	} else if (const auto m = kYandexAlbum.match(text); m.hasMatch()) {
		if (!m.captured(2).isEmpty()) {
			Yandex(u"tracks/%1"_q.arg(m.captured(2)), false, finish, noAnswer);
		} else {
			Yandex(u"albums/%1/with-tracks"_q.arg(m.captured(1)), true, finish, noAnswer);
		}
	} else if (const auto m = kYandexUuid.match(text); m.hasMatch()) {
		Yandex(u"playlist/%1"_q.arg(m.captured(1)), false, finish, noAnswer);
	} else if (const auto m = kDeezer.match(text); m.hasMatch()) {
		Deezer(m.captured(1).toLower(), m.captured(2), finish, noAnswer);
	} else if (const auto m = kYouTube.match(text); m.hasMatch()) {
		YouTube(m.captured(1), finish, noAnswer);
	} else if (kClosed.match(text).hasMatch()) {
		fail(Window::Tr(u"Эта площадка не показывает плейлисты без входа. Скопируйте песни списком: «Исполнитель — Название», по одной в строке."_q));
	} else {
		fail(Window::Tr(u"Такие ссылки пока не поддерживаются: Spotify, Яндекс Музыка, Deezer и YouTube."_q));
	}
}

} // namespace Window::MusicImport
