/*
TG Check: the "Music" section, see window_music.h.
Laid out as the music page of the TG Check app: the home with "For you",
playlists, chats with music, mixes and favorites on the left, and on the
right "You listened" on top with the album player below.
*/
#include "window/window_sections_rail.h"
#include "window/window_music.h"
#include "window/window_cast.h"
#include "window/window_system_music.h"
#include "window/window_audio_levels.h"
#include "window/window_lang.h"

#include "window/window_music_covers.h"
#include "window/window_lyrics.h"
#include "window/window_music_visual.h"
#include "window/window_vsync.h"
#include "boxes/abstract_box.h"
#include "styles/style_layers.h"
#include "styles/style_overview.h"
#include "styles/style_boxes.h"
#include "ui/widgets/labels.h"
#include "ui/layers/generic_box.h"
#include "window/window_music_import.h"
#include "window/window_session_controller.h"
#include "window/window_controller.h"
#include "mainwidget.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "main/main_session.h"
#include "mtproto/facade.h"
#include "mtproto/mtp_instance.h"
#include "data/data_session.h"
#include "data/components/recent_inline_bots.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_media_types.h"
#include "data/data_file_origin.h"
#include "data/data_saved_music.h"
#include "data/data_search_controller.h"
#include "data/data_folder.h"
#include "dialogs/dialogs_main_list.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "history/history_item.h"
#include "media/media_common.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "storage/storage_shared_media.h"
#include "apiwrap.h"
#include "base/timer.h"
#include "base/event_filter.h"
#include "base/call_delayed.h"
#include "inline_bots/inline_bot_result.h"
#include "mainwindow.h"
#include "base/unixtime.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/gl/gl_surface.h"
#include "ui/widgets/popup_menu.h"
#include <QtGui/QWindow>
#include <QtGui/QScreen>
#include "ui/widgets/rp_window.h"
#include "ui/platform/ui_platform_window_title.h"
#include "ui/userpic_view.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/fields/input_field.h"
#include "settings.h"
#include "styles/style_basic.h"
#include "styles/style_widgets.h"
#include "styles/style_dialogs.h"
#include "styles/style_media_player.h"
#include "styles/style_menu_icons.h"

#include <QtCore/QDateTime>
#include <QtWidgets/QApplication>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSettings>
#include <QtGui/QCursor>
#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#include <QtGui/QClipboard>

#include <random>

namespace Window {
namespace {

using Type = AudioMsgId::Type;

constexpr auto kHistoryLimit = 100;
constexpr auto kSearchDelay = crl::time(900); // As in C#: typed, then search.
constexpr auto kChatsPerPage = 4;

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

// A look at the page of a new user: started with TGMUSIC_EMPTY set, the page
// reads, loads and saves nothing, the lists of the user stay as they are.
[[nodiscard]] bool EmptyLook() {
	static const auto result = qEnvironmentVariableIsSet("TGMUSIC_EMPTY");
	return result;
}

[[nodiscard]] QString HistoryFile() {
	return cWorkingDir() + u"tdata/tgcheck_music_history.json"_q;
}

[[nodiscard]] QFont FontOf(const style::font &base, int px) {
	auto result = base->f;
	result.setPixelSize(Px(px));
	return result;
}

[[nodiscard]] QString Elided(const QFont &font, const QString &text, int width) {
	return QFontMetrics(font).elidedText(text, Qt::ElideRight, std::max(width, 0));
}

[[nodiscard]] QString DurationText(crl::time ms) {
	const auto seconds = int(ms / 1000);
	return u"%1:%2"_q.arg(seconds / 60).arg(seconds % 60, 2, 10, QChar('0'));
}

[[nodiscard]] QString SongsCount(int count) {
	const auto mod10 = count % 10;
	const auto mod100 = count % 100;
	const auto word = (mod10 == 1 && mod100 != 11)
		? Window::Tr(u"песня"_q)
		: (mod10 >= 2 && mod10 <= 4 && (mod100 < 10 || mod100 >= 20))
		? Window::Tr(u"песни"_q)
		: Window::Tr(u"песен"_q);
	return QString::number(count) + ' ' + word;
}

[[nodiscard]] QString ShortDate(TimeId date) {
	if (!date) {
		return QString();
	}
	static const auto months = std::array<QString, 12>{
		Window::Tr(u"янв."_q), Window::Tr(u"февр."_q), Window::Tr(u"мар."_q), Window::Tr(u"апр."_q), Window::Tr(u"мая"_q), Window::Tr(u"июн."_q),
		Window::Tr(u"июл."_q), Window::Tr(u"авг."_q), Window::Tr(u"сент."_q), Window::Tr(u"окт."_q), Window::Tr(u"нояб."_q), Window::Tr(u"дек."_q),
	};
	const auto d = base::unixtime::parse(date).date();
	return u"%1 %2 %3"_q.arg(d.day()).arg(months[d.month() - 1]).arg(d.year());
}

// A song of the page: from Telegram (id, document) or from Deezer
// (title, performer and cover only, the file is found in Telegram on play).
struct Track {
	FullMsgId id;
	DocumentData *document = nullptr;
	QString title;
	QString performer;
	QString coverUrl;
	QString source;
	crl::time duration = 0;
	TimeId playedAt = 0;
};

// The chart and the picked playlists are of the app, not of an account:
// the page of the account switched to shows them as they were, a new page
// (made on every switch) used to start with no chart and pick again.
struct SharedShelves {
	std::vector<Track> chart;
	crl::time chartLoaded = 0;
	bool playlistsKnown = false;
};

[[nodiscard]] SharedShelves &Shelves() {
	static auto result = SharedShelves();
	return result;
}


[[nodiscard]] std::optional<Track> TrackFromItem(not_null<HistoryItem*> item) {
	const auto media = item->media();
	const auto document = media ? media->document() : nullptr;
	if (!document || !(document->isSong() || document->isAudioFile())) {
		return std::nullopt;
	}
	auto result = Track();
	result.id = item->fullId();
	result.document = document;
	const auto song = document->song();
	result.title = (song && !song->title.isEmpty())
		? song->title
		: document->filename();
	result.performer = song ? song->performer : QString();
	result.duration = document->hasDuration() ? document->duration() : 0;
	if (const auto bot = item->viaBot()) {
		result.source = '@' + bot->username();
	}
	return result;
}

struct ChatsMusicPage {
	std::vector<Data::MessagePosition> messageIds;
};

[[nodiscard]] bool IsBotPeer(not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	return user && user->isBot();
}

// Songs from all the chats, as GetMusicChatsAsync of the TG Check app:
// 1. the global music search with the archive (no folder filter) and full
//    pages of 100, the first page of the old request was nearly empty;
// 2. the music of the recent private chats (the global search gives mostly
//    channels, the personal chats were missed) and of the chats with most
//    songs, up to 100 songs each, one request at a time with a pause.
// The done callback is called after each stage with all found so far.
void LoadChatsMusic(
		not_null<Main::Session*> session,
		not_null<QObject*> owner,
		Fn<void(std::vector<Data::MessagePosition>, bool)> done) {
	constexpr auto kPages = 4;
	constexpr auto kPageLimit = 100;
	constexpr auto kPrivateLimit = 40;
	constexpr auto kPrivateChats = 20;
	constexpr auto kDeepChats = 8;
	// The background asks go slowly: the chats, the messages and the media
	// of the app itself must not wait behind them (or get FLOOD_WAIT).
	constexpr auto kPause = crl::time(600);
	constexpr auto kDeepDelay = crl::time(4000);
	struct State {
		std::vector<Data::MessagePosition> positions;
		base::flat_set<FullMsgId> seen;
		std::vector<not_null<PeerData*>> peers;
		int deep = 0;
		int pages = 0;
		Fn<void(int32, Data::MessagePosition)> next;
		Fn<void()> nextPeer;
	};
	const auto state = std::make_shared<State>();
	const auto guard = QPointer<QObject>(owner.get());
	const auto add = [=](Data::MessagePosition position) {
		if (state->seen.emplace(position.fullId).second) {
			state->positions.push_back(position);
		}
	};
	const auto report = [=](bool last) {
		// Newest first, the personal chats' songs among the others.
		auto sorted = state->positions;
		const auto date = [&](const Data::MessagePosition &position) {
			const auto item = session->data().message(position.fullId);
			return item ? item->date() : TimeId(0);
		};
		ranges::stable_sort(sorted, std::greater<>(), date);
		done(std::move(sorted), last);
	};
	const auto finish = [=] {
		report(true);
		state->next = nullptr; // Breaks the cycles.
		state->nextPeer = nullptr;
	};
	state->nextPeer = [=] {
		if (!guard) {
			finish();
			return;
		} else if (state->peers.empty()) {
			finish();
			return;
		}
		const auto peer = state->peers.front();
		state->peers.erase(begin(state->peers));
		const auto limit = (state->deep > 0) ? kPageLimit : kPrivateLimit;
		if (state->deep > 0) {
			--state->deep;
		}
		using Flag = MTPmessages_Search::Flag;
		session->api().request(MTPmessages_Search(
			MTP_flags(Flag(0)),
			peer->input(),
			MTP_string(QString()),
			MTP_inputPeerEmpty(),
			MTPInputPeer(),
			MTPVector<MTPReaction>(),
			MTP_int(0), // top_msg_id
			Api::PrepareSearchFilter(Storage::SharedMediaType::MusicFile),
			MTP_int(0), // min_date
			MTP_int(0), // max_date
			MTP_int(0), // offset_id
			MTP_int(0), // add_offset
			MTP_int(limit),
			MTP_int(0), // max_id
			MTP_int(0), // min_id
			MTP_long(0)
		)).done([=](const MTPmessages_Messages &result) {
			const auto parsed = Api::ParseSearchResult(
				peer,
				Storage::SharedMediaType::MusicFile,
				MsgId(0),
				Data::LoadDirection::Before,
				result);
			auto any = false;
			for (const auto id : parsed.messageIds) {
				const auto fullId = FullMsgId(peer->id, id);
				if (session->data().message(fullId)) {
					add(Data::MessagePosition{ .fullId = fullId });
					any = true;
				}
			}
			if (any && (state->peers.size() % 8 == 0)) {
				report(false);
			}
			if (guard) {
				base::call_delayed(kPause, guard.data(), [=] {
					if (const auto next = state->nextPeer) {
						next();
					}
				});
			} else {
				finish();
			}
		}).fail([=] {
			if (guard) {
				base::call_delayed(kPause, guard.data(), [=] {
					if (const auto next = state->nextPeer) {
						next();
					}
				});
			} else {
				finish();
			}
		}).send();
	};
	const auto deepen = [=] {
		report(false);
		// The chats with most songs in the global search: all their songs.
		auto counts = base::flat_map<not_null<PeerData*>, int>();
		for (const auto &position : state->positions) {
			if (const auto item = session->data().message(position.fullId)) {
				const auto peer = item->history()->peer;
				if (!IsBotPeer(peer)) {
					++counts[peer];
				}
			}
		}
		auto top = std::vector<std::pair<int, not_null<PeerData*>>>();
		for (const auto &[peer, count] : counts) {
			top.emplace_back(count, peer);
		}
		ranges::stable_sort(top, std::greater<>(), [](const auto &pair) {
			return pair.first;
		});
		auto peers = std::vector<not_null<PeerData*>>();
		for (const auto &[count, peer] : top) {
			if (int(peers.size()) >= kDeepChats) {
				break;
			}
			peers.push_back(peer);
		}
		const auto deepCount = int(peers.size());
		// The recent personal chats, the main list and the archive.
		auto privates = 0;
		const auto addList = [&](not_null<Dialogs::IndexedList*> list) {
			for (const auto &row : list->all()) {
				if (privates >= kPrivateChats) {
					break;
				}
				const auto history = row->history();
				if (!history) {
					continue;
				}
				const auto peer = history->peer;
				const auto user = peer->asUser();
				if (!user
					|| user->isBot()
					|| user->isServiceUser()
					|| ranges::contains(peers, peer)) {
					continue;
				}
				peers.push_back(peer);
				++privates;
			}
		};
		addList(session->data().chatsList()->indexed());
		if (const auto folder = session->data().folderLoaded(Data::Folder::kId)) {
			addList(folder->chatsList()->indexed());
		}
		state->deep = deepCount;
		state->peers = std::move(peers);
		// The songs found so far are on the screen already: the rest a bit
		// later, when the app has loaded what it needs.
		if (guard) {
			base::call_delayed(kDeepDelay, guard.data(), [=] {
				if (const auto next = state->nextPeer) {
					next();
				}
			});
		}
	};
	state->next = [=](int32 rate, Data::MessagePosition offset) {
		session->api().request(MTPmessages_SearchGlobal(
			MTP_flags(0), // All the chats, the archive too.
			MTP_int(0),
			MTPInputChannel(),
			MTP_string(QString()),
			Api::PrepareSearchFilter(Storage::SharedMediaType::MusicFile),
			MTP_int(0),
			MTP_int(0),
			MTP_int(rate),
			(offset.fullId.peer
				? session->data().peer(PeerId(offset.fullId.peer))->input()
				: MTP_inputPeerEmpty()),
			MTP_int(offset.fullId.msg),
			MTP_int(kPageLimit)
		)).done([=](const MTPmessages_Messages &result) {
			const auto parsed = Api::ParseGlobalMediaResult(session, result, false);
			for (const auto &position : parsed.messageIds) {
				add(position);
			}
			if (++state->pages < kPages
				&& !parsed.messageIds.empty()
				&& int(state->positions.size()) < parsed.fullCount
				&& guard) {
				const auto next = state->next;
				next(parsed.offsetRate, parsed.offsetPosition);
			} else {
				state->next = nullptr;
				deepen();
			}
		}).fail([=] {
			state->next = nullptr;
			deepen();
		}).send();
	};
	const auto first = state->next;
	first(0, Data::MessagePosition());
}

// Music bots, as in the TG Check app: their inline results give full songs
// that are found nowhere in your chats. The order is the quality order.
const auto kMusicBots = std::array<QString, 8>{
	u"lybot"_q, u"KDMusic_Bot"_q, u"fmusbot"_q, u"vkm_bot"_q,
	u"Buddy_music_bot"_q, u"vkmusic_bot"_q, u"melobot"_q, u"MusicsHuntersbot"_q,
};

void ResolveBot(
		not_null<Main::Session*> session,
		const QString &name,
		Fn<void(UserData*)> done) {
	if (const auto peer = session->data().peerByUsername(name)) {
		done(peer->asUser());
		return;
	}
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(name),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		auto user = (UserData*)nullptr;
		result.match([&](const MTPDcontacts_resolvedPeer &data) {
			session->data().processUsers(data.vusers());
			session->data().processChats(data.vchats());
			if (const auto peerId = peerFromMTP(data.vpeer())) {
				user = session->data().peer(peerId)->asUser();
			}
		});
		done(user);
	}).fail([=] {
		done(nullptr);
	}).send();
}

// Full songs (a minute and longer) from one bot's inline results.
void AskBot(
		not_null<Main::Session*> session,
		UserData *bot,
		const QString &query,
		Fn<void(std::vector<Track>)> done) {
	if (!bot || !bot->isBot()) {
		done({});
		return;
	}
	session->api().request(MTPmessages_GetInlineBotResults(
		MTP_flags(0),
		bot->inputUser(),
		session->user()->input(),
		MTPInputGeoPoint(),
		MTP_string(query),
		MTP_string()
	)).done([=](const MTPmessages_BotResults &result) {
		auto tracks = std::vector<Track>();
		result.match([&](const MTPDmessages_botResults &data) {
			session->data().processUsers(data.vusers());
			for (const auto &item : data.vresults().v) {
				const auto parsed = InlineBots::Result::Create(
					session,
					data.vquery_id().v,
					item);
				const auto document = parsed ? parsed->document() : nullptr;
				if (!document || !(document->isSong() || document->isAudioFile())) {
					continue;
				}
				if (document->hasDuration() && document->duration() < 60 * 1000) {
					continue;
				}
				auto track = Track();
				track.document = document;
				const auto song = document->song();
				track.title = (song && !song->title.isEmpty())
					? song->title
					: document->filename();
				track.performer = song ? song->performer : QString();
				track.duration = document->hasDuration() ? document->duration() : 0;
				track.source = '@' + bot->username();
				tracks.push_back(std::move(track));
			}
		});
		done(std::move(tracks));
	}).fail([=] {
		done({});
	}).send();
}

// Which bots gave songs in this start: a recent inline bot that gave no
// song is not asked again (the known music bots are always asked).
[[nodiscard]] base::flat_map<QString, bool> &BotWorks() {
	static auto result = base::flat_map<QString, bool>();
	return result;
}

[[nodiscard]] bool KnownMusicBot(const QString &name) {
	return ranges::any_of(kMusicBots, [&](const QString &known) {
		return !known.compare(name, Qt::CaseInsensitive);
	});
}

// As MusicBotCandidatesAsync of the TG Check app: the known music bots in
// their quality order, then your recent inline bots.
[[nodiscard]] std::vector<QString> MusicBotCandidates(
		not_null<Main::Session*> session,
		int maxBots) {
	auto result = std::vector<QString>();
	const auto works = [&](const QString &name) {
		const auto i = BotWorks().find(name.toLower());
		return (i == end(BotWorks())) || i->second;
	};
	for (const auto &name : kMusicBots) {
		if (int(result.size()) < maxBots && works(name)) {
			result.push_back(name);
		}
	}
	for (const auto &bot : session->recentInlineBots().list()) {
		const auto name = bot->username();
		if (int(result.size()) >= maxBots) {
			break;
		} else if (!name.isEmpty() && !KnownMusicBot(name) && works(name)) {
			result.push_back(name);
		}
	}
	return result;
}

// Asks the bots one by one (350 ms apart: all at once gave FLOOD_WAIT),
// each answer goes to onBot as it comes; its result tells to go on or not.
void SearchBots(
		not_null<Main::Session*> session,
		QPointer<QObject> guard,
		const QString &query,
		int maxBots,
		Fn<bool(std::vector<Track>)> onBot,
		Fn<void()> finished) {
	struct State {
		int index = 0;
		std::vector<QString> bots;
		Fn<void()> next;
	};
	const auto state = std::make_shared<State>();
	state->bots = MusicBotCandidates(session, maxBots);
	state->next = [=] {
		if (!guard || state->index >= int(state->bots.size())) {
			state->next = nullptr;
			if (finished && guard) {
				finished();
			}
			return;
		}
		const auto name = state->bots[state->index++];
		ResolveBot(session, name, [=](UserData *bot) {
			AskBot(session, bot, query, [=](std::vector<Track> tracks) {
				if (!guard) {
					state->next = nullptr;
					return;
				}
				if (!tracks.empty()) {
					BotWorks()[name.toLower()] = true;
				} else if (!KnownMusicBot(name)
					&& !BotWorks().contains(name.toLower())) {
					BotWorks()[name.toLower()] = false;
				}
				const auto goOn = tracks.empty() || !onBot || onBot(std::move(tracks));
				if (!goOn) {
					state->next = nullptr;
					if (finished) {
						finished();
					}
					return;
				}
				base::call_delayed(350, guard.data(), [=] {
					if (const auto next = state->next) {
						next();
					}
				});
			});
		});
	};
	const auto first = state->next;
	first();
}

[[nodiscard]] std::vector<Track> TracksFromDeezer(const QJsonObject &root) {
	auto result = std::vector<Track>();
	for (const auto &value : root.value(u"data"_q).toArray()) {
		const auto object = value.toObject();
		auto track = Track();
		track.title = object.value(u"title"_q).toString();
		track.performer = object.value(u"artist"_q).toObject().value(
			u"name"_q).toString();
		track.coverUrl = object.value(u"album"_q).toObject().value(
			u"cover_big"_q).toString();
		track.duration = crl::time(object.value(u"duration"_q).toInt()) * 1000;
		if (!track.title.isEmpty()) {
			result.push_back(std::move(track));
		}
	}
	return result;
}

// The artist in Deezer by the name: its id or 0.
void FindDeezerArtist(const QString &name, Fn<void(qint64)> done) {
	if (name.trimmed().isEmpty()) {
		done(0);
		return;
	}
	MusicCovers::Deezer(u"search/artist"_q, { { u"q"_q, name }, { u"limit"_q, u"1"_q } }, [=](QJsonObject root) {
		const auto found = root.value(u"data"_q).toArray();
		done(found.isEmpty()
			? qint64(0)
			: qint64(found.first().toObject().value(u"id"_q).toDouble()));
	});
}

[[nodiscard]] QString GenresFile() {
	return cWorkingDir() + u"tdata/tgcheck_genres.json"_q;
}

[[nodiscard]] base::flat_map<QString, QString> &Genres() {
	static auto result = [] {
		auto map = base::flat_map<QString, QString>();
		auto file = QFile(GenresFile());
		if (file.open(QIODevice::ReadOnly)) {
			const auto object = QJsonDocument::fromJson(file.readAll()).object();
			for (auto i = object.begin(); i != object.end(); ++i) {
				map[i.key()] = i.value().toString();
			}
		}
		return map;
	}();
	return result;
}

void RememberGenre(const QString &key, const QString &genre) {
	Genres()[key] = genre;
	auto object = QJsonObject();
	for (const auto &[k, v] : Genres()) {
		object.insert(k, v);
	}
	auto file = QFile(GenresFile());
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		file.write(QJsonDocument(object).toJson(QJsonDocument::Compact));
	}
}

// The genre of an artist, as ArtistGenreAsync of the TG Check app: the
// genre of the album of its top song in Deezer ("Rap/Hip Hop"), kept on the
// disk; an empty string when unknown.
void ArtistGenre(const QString &artist, Fn<void(QString)> done) {
	const auto key = MusicCovers::Normalized(artist);
	if (key.isEmpty()) {
		done(QString());
		return;
	} else if (const auto i = Genres().find(key); i != end(Genres())) {
		done(i->second);
		return;
	}
	FindDeezerArtist(artist, [=](qint64 id) {
		if (!id) {
			RememberGenre(key, QString());
			done(QString());
			return;
		}
		MusicCovers::Deezer(u"artist/%1/top"_q.arg(id), { { u"limit"_q, u"2"_q } }, [=](QJsonObject top) {
			auto albums = std::vector<qint64>();
			for (const auto &value : top.value(u"data"_q).toArray()) {
				const auto album = qint64(value.toObject().value(u"album"_q).toObject().value(u"id"_q).toDouble());
				if (album > 0) {
					albums.push_back(album);
				}
			}
			const auto tryAlbum = std::make_shared<Fn<void(int)>>();
			*tryAlbum = [=](int index) {
				if (index >= int(albums.size())) {
					RememberGenre(key, QString());
					done(QString());
					*tryAlbum = nullptr;
					return;
				}
				MusicCovers::Deezer(u"album/%1"_q.arg(albums[index]), {}, [=](QJsonObject album) {
					const auto genres = album.value(u"genres"_q).toObject().value(u"data"_q).toArray();
					const auto name = genres.isEmpty()
						? QString()
						: genres.first().toObject().value(u"name"_q).toString();
					if (!name.isEmpty()) {
						RememberGenre(key, name);
						done(name);
						*tryAlbum = nullptr;
					} else if (const auto next = *tryAlbum) {
						next(index + 1);
					}
				});
			};
			(*tryAlbum)(0);
		});
	});
}

// The places by the shares (the largest remainder method): [5/7, 2/7] for
// 4 places is [3, 1]; the sum is always total.
[[nodiscard]] std::vector<int> Apportion(const std::vector<double> &shares, int total) {
	auto seats = std::vector<int>(shares.size(), 0);
	auto rest = std::vector<std::pair<double, int>>();
	auto used = 0;
	for (auto i = 0; i != int(shares.size()); ++i) {
		const auto exact = shares[i] * total;
		seats[i] = int(std::floor(exact));
		used += seats[i];
		rest.emplace_back(exact - seats[i], i);
	}
	ranges::stable_sort(rest, std::greater<>(), &std::pair<double, int>::first);
	for (auto i = 0; i < total - used && i < int(rest.size()); ++i) {
		++seats[rest[i].second];
	}
	return seats;
}

// One cover for one song wherever it is shown: what was already found for
// it (in the player, in "Вы слушали", last time) comes from the cache.
[[nodiscard]] QImage CoverOf(const Track &track) {
	if (track.document) {
		return MusicCovers::Get(track.document, track.id);
	}
	if (const auto cached = MusicCovers::Cached(track.performer, track.title)
		; !cached.isNull()) {
		return cached;
	}
	if (!track.coverUrl.isEmpty()) {
		const auto image = MusicCovers::GetByUrl(track.coverUrl);
		MusicCovers::Remember(track.performer, track.title, image);
		return image;
	}
	return MusicCovers::GetByName(track.performer, track.title);
}

// A song of the cast as a track of the page: from its message when it is
// loaded here (its own cover), else by performer and title.
[[nodiscard]] Track TrackFromCast(
		not_null<Main::Session*> session,
		const MusicCastSong &song) {
	if (song.id) {
		if (const auto item = session->data().message(song.id)) {
			if (auto track = TrackFromItem(item)) {
				return std::move(*track);
			}
		}
	}
	auto result = Track();
	result.title = song.title;
	result.performer = song.performer;
	result.duration = song.duration * crl::time(1000);
	return result;
}

// A song chosen but not playing yet: it is first found in the chats or the
// music bots, which takes a while. It is shown at once (the player shows
// its name with a loading mark, the lists mark it) until it starts.
struct PendingSong {
	QString title;
	QString performer;
	QImage cover;
	FullMsgId id;
	DocumentData *document = nullptr; // Known once found.
	crl::time since = 0;
};

[[nodiscard]] std::optional<PendingSong> &PendingData() {
	static auto result = std::optional<PendingSong>();
	return result;
}

[[nodiscard]] rpl::event_stream<> &PendingChanges() {
	static auto result = rpl::event_stream<>();
	return result;
}

// The queue of the music page changed: the device it is cast to gets it.
[[nodiscard]] rpl::event_stream<> &CastQueueChanged() {
	static auto result = rpl::event_stream<>();
	return result;
}

void SetPending(std::optional<PendingSong> song) {
	if (song && !song->since) {
		song->since = crl::now();
	}
	PendingData() = std::move(song);
	PendingChanges().fire({});
}

// The chosen song is found: it stays "loading" until the player really
// plays it (the file is fetched and the sound goes).
void SetPendingFound(not_null<DocumentData*> document) {
	auto &pending = PendingData();
	if (!pending) {
		pending = PendingSong{ .since = crl::now() };
	}
	pending->document = document;
	PendingChanges().fire({});
}

// Called on each update of the player: the loading mark goes away when the
// found song plays (or after a long while, so it never hangs).
void CheckPendingPlays(const Media::Player::TrackState &state) {
	const auto &pending = PendingData();
	if (!pending) {
		return;
	}
	const auto expired = (crl::now() - pending->since > crl::time(25000));
	const auto plays = pending->document
		&& (state.id.audio() == pending->document)
		&& (state.state == Media::Player::State::Playing)
		&& !state.waitingForData
		&& (state.position > 0);
	if (plays || expired) {
		SetPending(std::nullopt);
	}
}

[[nodiscard]] bool IsPending(const Track &track) {
	const auto &pending = PendingData();
	if (!pending) {
		return false;
	} else if (track.id && pending->id) {
		return (track.id == pending->id);
	}
	return !pending->title.isEmpty()
		&& (MusicCovers::Normalized(track.title)
			== MusicCovers::Normalized(pending->title));
}

struct Playlist {
	QString title;
	QString subtitle;
	QString label; // "ПОДБОРКА ДНЯ", "МИКС", "ЧАТ", "ПЛЕЙЛИСТ"
	QString coverUrl;
	qint64 deezerId = 0;
	std::vector<Track> tracks;
	QColor from;
	QColor to;
	PeerData *peer = nullptr; // A chat opened as a playlist.
	QString link; // Added by the user: the link or the text it came from.
	bool imported = false;
};

[[nodiscard]] std::vector<Playlist> PlaylistsFromDeezer(const QJsonObject &root) {
	auto result = std::vector<Playlist>();
	for (const auto &value : root.value(u"data"_q).toArray()) {
		const auto object = value.toObject();
		auto playlist = Playlist();
		playlist.title = object.value(u"title"_q).toString();
		playlist.deezerId = qint64(object.value(u"id"_q).toDouble());
		playlist.coverUrl = object.value(u"picture_big"_q).toString();
		const auto count = object.value(u"nb_tracks"_q).toInt();
		playlist.subtitle = count ? SongsCount(count) : QString();
		if (playlist.deezerId > 0 && !playlist.title.isEmpty()) {
			result.push_back(std::move(playlist));
		}
	}
	return result;
}


[[nodiscard]] QString ChatName(not_null<PeerData*> peer) {
	if (peer->isSelf()) {
		return Window::Tr(u"Избранное"_q);
	}
	const auto name = peer->name().trimmed();
	if (!name.isEmpty()) {
		return name;
	}
	const auto username = peer->username();
	return username.isEmpty() ? Window::Tr(u"Чат"_q) : ('@' + username);
}

struct ChatMusic {
	not_null<PeerData*> peer;
	std::vector<Track> tracks;
};

// The songs kept on the disk: the message (when from a chat), the name,
// the artist, the cover address and the length.
[[nodiscard]] QJsonObject TrackToJson(const Track &track) {
	auto result = QJsonObject{
		{ u"t"_q, track.title },
		{ u"a"_q, track.performer },
	};
	if (track.id) {
		result.insert(u"p"_q, QString::number(track.id.peer.value));
		result.insert(u"m"_q, QString::number(track.id.msg.bare));
	}
	if (!track.coverUrl.isEmpty()) {
		result.insert(u"c"_q, track.coverUrl);
	}
	if (!track.source.isEmpty()) {
		result.insert(u"s"_q, track.source);
	}
	if (track.duration > 0) {
		result.insert(u"d"_q, double(track.duration));
	}
	return result;
}

[[nodiscard]] Track TrackFromJson(const QJsonObject &object) {
	auto result = Track();
	result.title = object.value(u"t"_q).toString();
	result.performer = object.value(u"a"_q).toString();
	// Saved before the fix of covers of other songs: not trusted once.
	if (!MusicCovers::Healing()) {
		result.coverUrl = object.value(u"c"_q).toString();
	}
	result.source = object.value(u"s"_q).toString();
	result.duration = crl::time(object.value(u"d"_q).toDouble());
	const auto peer = object.value(u"p"_q).toString().toULongLong();
	if (peer) {
		result.id = FullMsgId(
			PeerId(PeerIdHelper(peer)),
			MsgId(object.value(u"m"_q).toString().toLongLong()));
	}
	return result;
}

[[nodiscard]] QJsonArray TracksToJson(const std::vector<Track> &tracks) {
	auto result = QJsonArray();
	for (const auto &track : tracks) {
		result.append(TrackToJson(track));
	}
	return result;
}

[[nodiscard]] std::vector<Track> TracksFromJson(const QJsonValue &value) {
	auto result = std::vector<Track>();
	for (const auto &item : value.toArray()) {
		auto track = TrackFromJson(item.toObject());
		if (!track.title.isEmpty()) {
			result.push_back(std::move(track));
		}
	}
	return result;
}

[[nodiscard]] QString MainArtistOf(const Track &track) {
	return track.performer.section(',', 0, 0).section('&', 0, 0)
		.section(u" feat"_q, 0, 0).section(u" ft."_q, 0, 0).trimmed();
}

// Shuffled as the TG Check app shuffles a shelf: no two songs of the same
// artist one after another while it can be helped.
[[nodiscard]] std::vector<Track> ShuffledLimitingRuns(std::vector<Track> tracks) {
	std::shuffle(begin(tracks), end(tracks), *QRandomGenerator::global());
	for (auto i = 1; i < int(tracks.size()); ++i) {
		const auto artist = MusicCovers::Normalized(MainArtistOf(tracks[i - 1]));
		if (artist.isEmpty()
			|| MusicCovers::Normalized(MainArtistOf(tracks[i])) != artist) {
			continue;
		}
		for (auto j = i + 1; j < int(tracks.size()); ++j) {
			if (MusicCovers::Normalized(MainArtistOf(tracks[j])) != artist) {
				std::swap(tracks[i], tracks[j]);
				break;
			}
		}
	}
	return tracks;
}

// Clickable areas collected while painting.
[[nodiscard]] base::flat_map<QString, DocumentData*> &OutsideLikes() {
	static auto result = base::flat_map<QString, DocumentData*>();
	return result;
}

[[nodiscard]] bool OutsideLiked(not_null<Main::Session*> session) {
	const auto &now = SystemMusic::Current();
	if (!now.valid()) {
		return false;
	}
	const auto i = OutsideLikes().find(now.key);
	return (i != end(OutsideLikes()))
		&& session->data().savedMusic().has(i->second);
}

struct Hit {
	QRect rect;
	Fn<void()> callback;
};

// The music of the computer plays (not a song of Telegram): the volume
// controls change that app's volume, kept by Windows for each app.
[[nodiscard]] bool OutsideVolume() {
	const auto state = Media::Player::instance()->getState(
		AudioMsgId::Type::Song);
	const auto ours = state.id
		&& !Media::Player::IsStoppedOrStopping(state.state);
	return !ours
		&& SystemMusic::Current().valid()
		&& (SystemMusic::SourceVolume() >= 0.);
}

// v2.1: a remote of a cast: the volume line is the host's.
[[nodiscard]] Main::Session *CastVolumeSession() {
	const auto session = Cast::RemoteSession();
	return (session && Cast::Remote(session).volume >= 0.)
		? session
		: nullptr;
}

[[nodiscard]] float64 CurrentVolume() {
	if (const auto session = CastVolumeSession()) {
		return Cast::Remote(session).volume;
	}
	if (OutsideVolume()) {
		return SystemMusic::SourceVolume();
	}
	return Core::App().settings().songVolume();
}

void SetSongVolumeValue(float64 value) {
	value = std::clamp(value, 0., 1.);
	if (const auto session = CastVolumeSession()) {
		Cast::RemoteVolume(session, value);
		return;
	}
	if (OutsideVolume()) {
		SystemMusic::SetSourceVolume(value);
		return;
	}
	Core::App().settings().setSongVolume(value);
	Media::Player::mixer()->setSongVolume(value);
	Core::App().saveSettingsDelayed();
}

// The volume before the mute, for each app (and Telegram).
[[nodiscard]] float64 &MutedVolume() {
	static auto map = base::flat_map<QString, float64>();
	const auto key = CastVolumeSession()
		? u"cast"_q
		: OutsideVolume()
		? SystemMusic::Current().appId
		: QString();
	const auto i = map.find(key);
	return (i != end(map)) ? i->second : map.emplace(key, 0.5).first->second;
}

// The volume lines on the screen by their widgets: a press on one and the
// mouse held move the volume (a click only set it before).
void TrackVolumeLine(not_null<QWidget*> owner, QRect line) {
	struct Lines {
		base::flat_map<QWidget*, QRect> rects;
		QWidget *dragging = nullptr;
	};
	static auto lines = Lines();
	const auto raw = owner.get();
	const auto known = lines.rects.contains(raw);
	lines.rects[raw] = line;
	if (known) {
		return;
	}
	QObject::connect(raw, &QObject::destroyed, [=] {
		lines.rects.remove(raw);
		if (lines.dragging == raw) {
			lines.dragging = nullptr;
		}
	});
	const auto valueAt = [=](QPoint point) {
		const auto i = lines.rects.find(raw);
		if (i == end(lines.rects)) {
			return -1.;
		}
		const auto &rect = i->second;
		return std::clamp(
			(point.x() - rect.x()) / double(std::max(1, rect.width())),
			0.,
			1.);
	};
	base::install_event_filter(raw, [=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::MouseButtonPress) {
			const auto event = static_cast<QMouseEvent*>(e.get());
			const auto i = lines.rects.find(raw);
			if (event->button() == Qt::LeftButton
				&& i != end(lines.rects)
				&& i->second.marginsAdded({ 4, 8, 4, 8 }).contains(event->pos())) {
				lines.dragging = raw;
				SetSongVolumeValue(valueAt(event->pos()));
				raw->update();
			}
		} else if (type == QEvent::MouseMove && lines.dragging == raw) {
			// The widget sees the move too (it keeps the mouse place: its
			// click on the release set the volume back to the press).
			const auto event = static_cast<QMouseEvent*>(e.get());
			SetSongVolumeValue(valueAt(event->pos()));
			raw->update();
		} else if (type == QEvent::MouseButtonRelease && lines.dragging == raw) {
			// The drag ends here: the release is not a click of the line.
			const auto event = static_cast<QMouseEvent*>(e.get());
			lines.dragging = nullptr;
			SetSongVolumeValue(valueAt(event->pos()));
			raw->update();
			return base::EventFilterResult::Cancel;
		}
		return base::EventFilterResult::Continue;
	});
}

// The volume of the songs, as in the top bar: the speaker mutes (and brings
// the volume back), the line sets it (a click or the drag).
void PaintVolume(
		not_null<QWidget*> owner,
		QPainter &p,
		QRect speaker,
		int lineWidth,
		QPoint over,
		QColor fg,
		QColor dim,
		QColor track,
		std::vector<Hit> &hits,
		Fn<QPoint()> mouse,
		Fn<void()> repaint) {
	const auto volume = CurrentVolume();
	{
		auto pen = QPen(speaker.contains(over) ? fg : dim, 1.5);
		pen.setJoinStyle(Qt::RoundJoin);
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const auto c = QPointF(speaker.center()) + QPointF(0.5, 0.5);
		const auto u = std::max(speaker.height() / 24., 1.);
		auto body = QPainterPath(c + QPointF(-7 * u, -2.5 * u));
		body.lineTo(c + QPointF(-4 * u, -2.5 * u));
		body.lineTo(c + QPointF(0, -6 * u));
		body.lineTo(c + QPointF(0, 6 * u));
		body.lineTo(c + QPointF(-4 * u, 2.5 * u));
		body.lineTo(c + QPointF(-7 * u, 2.5 * u));
		body.closeSubpath();
		p.drawPath(body);
		if (volume <= 0.001) {
			p.drawLine(c + QPointF(3 * u, -3 * u), c + QPointF(8 * u, 3 * u));
			p.drawLine(c + QPointF(3 * u, 3 * u), c + QPointF(8 * u, -3 * u));
		} else {
			p.drawArc(QRectF(c.x() - 3 * u, c.y() - 4 * u, 8 * u, 8 * u), -50 * 16, 100 * 16);
			if (volume > 0.5) {
				p.drawArc(QRectF(c.x() - 5 * u, c.y() - 7 * u, 14 * u, 14 * u), -50 * 16, 100 * 16);
			}
		}
	}
	const auto set = [=](float64 value) {
		SetSongVolumeValue(value);
		if (repaint) {
			repaint();
		}
	};
	hits.push_back({ speaker, [=] {
		const auto now = CurrentVolume();
		auto &muted = MutedVolume();
		if (now > 0.001) {
			muted = now;
		}
		set((now > 0.001) ? 0. : std::max(muted, 0.1));
	} });
	const auto line = QRect(
		speaker.right() + 6,
		speaker.center().y() - 1,
		lineWidth,
		3);
	TrackVolumeLine(owner, line);
	p.setPen(Qt::NoPen);
	p.setBrush(track);
	p.drawRoundedRect(QRectF(line), 1.5, 1.5);
	p.setBrush(dim);
	p.drawRoundedRect(QRectF(line.x(), line.y(), line.width() * volume, line.height()), 1.5, 1.5);
	const auto lineHit = line.marginsAdded({ 4, 8, 4, 8 });
	if (lineHit.contains(over)) {
		p.setBrush(fg);
		p.drawEllipse(QPointF(line.x() + line.width() * volume, line.center().y() + 0.5), 5, 5);
	}
	hits.push_back({ lineHit, [=] {
		set(std::clamp(
			(mouse().x() - line.x()) / double(std::max(1, line.width())),
			0.,
			1.));
	} });
}

void PaintPill(
		QPainter &p,
		QRect rect,
		const QString &text,
		bool over,
		bool accent = false) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(accent
		? (over ? st::activeButtonBgOver : st::activeButtonBg)
		: (over ? st::windowBgRipple : st::windowBgOver));
	p.drawRoundedRect(QRectF(rect), rect.height() / 2., rect.height() / 2.);
	const auto fg = accent ? st::activeButtonFg->c : st::windowBoldFg->c;
	const auto font = FontOf(st::semiboldFont, 12);
	p.setFont(font);
	// A text starting with "▷" gets a drawn play triangle: the font glyph
	// sits too low and looks different on each system.
	if (text.startsWith(QChar(0x25B7))) {
		const auto label = text.mid(1).trimmed();
		const auto textWidth = QFontMetrics(font).horizontalAdvance(label);
		const auto icon = Px(8);
		const auto gap = Px(7);
		const auto left = rect.x() + (rect.width() - icon - gap - textWidth) / 2;
		const auto cy = rect.y() + rect.height() / 2.;
		auto path = QPainterPath();
		path.moveTo(left, cy - icon / 2.);
		path.lineTo(left + icon * 0.85, cy);
		path.lineTo(left, cy + icon / 2.);
		path.closeSubpath();
		auto pen = QPen(fg, Px(1) * 1.4);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.drawPath(path);
		p.setPen(fg);
		p.drawText(
			QRect(left + icon + gap, rect.y(), textWidth + Px(2), rect.height()),
			Qt::AlignLeft | Qt::AlignVCenter,
			label);
		return;
	}
	p.setPen(fg);
	p.drawText(rect, Qt::AlignCenter, text);
}

// The cast button (a screen with waves): lit while this player is linked
// to another device, opens the sheet of the devices.
void PaintCastButton(
		QPainter &p,
		QRect rect,
		not_null<Main::Session*> session,
		QPoint mouse,
		QColor normal,
		QColor over,
		std::vector<Hit> &hits) {
	auto hq = PainterHighQualityEnabler(p);
	const auto linked = (Cast::CurrentMode(session) != Cast::Mode::None);
	const auto color = linked
		? st::windowActiveTextFg->c
		: rect.contains(mouse)
		? over
		: normal;
	const auto side = std::min(rect.width(), rect.height()) * 0.72;
	const auto icon = QRectF(
		rect.x() + (rect.width() - side) / 2.,
		rect.y() + (rect.height() - side) / 2.,
		side,
		side);
	Cast::PaintIcon(p, icon, color);
	if (linked) {
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowActiveTextFg);
		p.drawEllipse(
			QPointF(rect.center().x() + 0.5, rect.bottom() + Px(2)),
			Px(2),
			Px(2));
	}
	hits.push_back({ rect, [=] { Cast::OpenSheet(session); } });
}

// The line of the cast in the player: "Играет на <device>" (opens the
// remote sheet) or "Управляет <device> · Отключить". False: not linked.
bool PaintCastLine(
		QPainter &p,
		QRect rect,
		not_null<Main::Session*> session,
		QPoint mouse,
		std::vector<Hit> &hits,
		style::align align,
		int fontSize = 12) {
	const auto mode = Cast::CurrentMode(session);
	if (mode == Cast::Mode::None || rect.width() <= 0) {
		return false;
	}
	const auto font = FontOf(st::semiboldFont, fontSize);
	const auto metrics = QFontMetrics(font);
	const auto name = Cast::LinkedName(session);
	const auto host = (mode == Cast::Mode::Host);
	const auto main = host
		? Window::Tr(u"Управляет %1"_q).arg(name)
		: Window::Tr(u"Играет на %1"_q).arg(name);
	const auto action = host
		? (u" · "_q + Window::Tr(u"Отключить"_q))
		: QString();
	const auto actionWidth = metrics.horizontalAdvance(action);
	const auto mainText = metrics.elidedText(
		main,
		Qt::ElideRight,
		std::max(rect.width() - actionWidth, 0));
	const auto total = metrics.horizontalAdvance(mainText) + actionWidth;
	const auto left = (align == style::al_center)
		? (rect.x() + (rect.width() - total) / 2)
		: (align == style::al_right)
		? (rect.x() + rect.width() - total)
		: rect.x();
	const auto mainRect = QRect(
		left,
		rect.y(),
		metrics.horizontalAdvance(mainText),
		rect.height());
	p.setFont(font);
	p.setPen(st::windowActiveTextFg);
	p.drawText(mainRect, Qt::AlignLeft | Qt::AlignVCenter, mainText);
	if (host) {
		const auto actionRect = QRect(
			mainRect.right() + 1,
			rect.y(),
			actionWidth,
			rect.height());
		auto color = st::windowActiveTextFg->c;
		if (!actionRect.contains(mouse)) {
			color.setAlphaF(0.75);
		}
		p.setPen(color);
		p.drawText(actionRect, Qt::AlignLeft | Qt::AlignVCenter, action);
		hits.push_back({ actionRect, [=] { Cast::Disconnect(session); } });
	} else {
		hits.push_back({ mainRect, [=] { Cast::OpenSheet(session); } });
	}
	return true;
}

void PaintArrow(QPainter &p, QRect rect, bool right, bool enabled) {
	auto hq = PainterHighQualityEnabler(p);
	auto pen = QPen(
		enabled ? st::windowSubTextFg->c : st::windowBgRipple->c,
		Px(2));
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
	const auto u = Px(4);
	const auto dir = right ? 1. : -1.;
	p.drawLine(c + QPointF(-u * 0.5 * dir, -u), c + QPointF(u * 0.5 * dir, 0));
	p.drawLine(c + QPointF(u * 0.5 * dir, 0), c + QPointF(-u * 0.5 * dir, u));
}

// The left part: everything except the right column.
// The karaoke on the whole screen: the drops of the cover all over, three
// lines of the song in the middle (the sung one lit by its words), the
// player at the bottom (it hides with the mouse when the song plays).
// Esc or the cross close it, the window comes back as it was.
void PaintFullscreenIcon(QPainter &p, QRect rect, QColor color);

// The heart of the players: filled red when the song is liked.
void PaintHeartIcon(QPainter &p, QRect rect, bool liked, bool over) {
	const auto hc = QPointF(rect.center()) + QPointF(0.5, 1.);
	const auto s = rect.height() / 36. * 1.25;
	auto heart = QPainterPath();
	heart.moveTo(hc + QPointF(0, 7 * s));
	heart.cubicTo(hc + QPointF(-10 * s, 0), hc + QPointF(-8 * s, -10 * s), hc + QPointF(0, -5 * s));
	heart.cubicTo(hc + QPointF(8 * s, -10 * s), hc + QPointF(10 * s, 0), hc + QPointF(0, 7 * s));
	const auto red = QColor(0xFF, 0x4D, 0x6A);
	auto pen = QPen(
		liked ? red : QColor(255, 255, 255, over ? 0xFF : 0xC0),
		1.8 * s);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(liked ? QBrush(red) : QBrush(Qt::NoBrush));
	p.drawPath(heart);
}

// The second look of the karaoke stands the cover above the words in a
// narrow (or a tall) window.
[[nodiscard]] bool KaraokeNarrow(int w, int h) {
	return (w < 760) || (w < h * 1.15);
}

class KaraokeScreen final : public Ui::RpWidget {
public:
	explicit KaraokeScreen(not_null<QWidget*> window)
	: RpWidget(nullptr)
	, _window(window.get())
	, _visual(std::make_unique<Window::MusicVisual>(this, [=] {
		return _cover;
	}))
	, _front(std::make_unique<Ui::RpWidget>(this))
	, _frames([=] { frame(); }) {
		_focusWas = QApplication::focusWidget();
		// A window of its own over the whole screen of the app's window:
		// that window stays as it was (nothing to put back at the exit, it
		// can't be dragged out of the full screen under the karaoke).
		// A usual window with the frame of the system: on the whole screen
		// the frame is not seen; dragged out of it, a usual window.
		setWindowFlags(Qt::Window);
		setAttribute(Qt::WA_OpaquePaintEvent);
		// The live drops need the video card in this window too (the main
		// window is prepared so; without it the loops of frames were used).
		Ui::GL::EnsureWindowRhi(this);
		setWindowTitle(u"TGMusic"_q);
		setWindowIcon(window->windowIcon());
		_visual->setFullscreen(true);
		_front->setMouseTracking(true);
		_front->setFocusPolicy(Qt::StrongFocus);
		_front->paintRequest() | rpl::on_next([=] {
			paintFront();
		}, _front->lifetime());
		base::install_event_filter(_front.get(), [=](not_null<QEvent*> e) {
			return handle(e)
				? base::EventFilterResult::Cancel
				: base::EventFilterResult::Continue;
		});
		base::install_event_filter(this, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::WindowStateChange
				&& !_closing
				&& (crl::now() - _openedAt > 600)) {
				if (!_windowed && !isFullScreen()) {
					// Out of the full screen another way (Win+Down): a
					// usual window.
					_windowed = true;
					crl::on_main(this, [=] {
						if (!isMaximized()) {
							setGeometry(windowedGeometry());
						}
					});
				} else if (_windowed && isMaximized()) {
					// Maximized by its frame: the whole screen again.
					crl::on_main(this, [=] { toggleWindowed(); });
				}
			}
			return base::EventFilterResult::Continue;
		});
		// The app's window goes: the karaoke too.
		QObject::connect(window.get(), &QObject::destroyed, this, [=] {
			close();
		});
		_mouseAt = _openedAt = crl::now();
		setMinimumSize(420, 300);
		if (const auto screen = window->screen()) {
			createWinId();
			if (const auto handle = windowHandle()) {
				handle->setScreen(screen);
			}
			setGeometry(screen->geometry());
		}
		place();
		if (_windowed) {
			setGeometry(windowedGeometry());
			show();
		} else {
			showFullScreen();
		}
		raise();
		activateWindow();
		_front->show();
		_front->raise();
		_front->setFocus();
		_frames.start();
	}

	~KaraokeScreen() {
		_frames.stop();
		_visual = nullptr;
	}

	void setController(not_null<SessionController*> controller) {
		_controller = base::make_weak(controller);
	}

	void close() {
		if (_closing) {
			return;
		}
		_closing = true;
		_frames.stop();
		if (_windowed) {
			saveWindowed();
		}
		hide();
		// The players paint the words they have now.
		Lyrics::Refresh();
		// The keys back where they were (not the search of the chats):
		// again once the window is active (on its activation the window
		// put the keys into the search itself, after the first try).
		if (_window) {
			_window->activateWindow();
			const auto window = _window;
			const auto focusWas = _focusWas;
			const auto restore = [=] {
				if (focusWas && focusWas->isVisible()) {
					focusWas->setFocus();
				} else if (window) {
					window->setFocus();
				}
			};
			restore();
			base::call_delayed(60, window.data(), restore);
			base::call_delayed(250, window.data(), restore);
		}
		deleteLater();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		// Under the drops, while they start: dark.
		QPainter(this).fillRect(e->rect(), QColor(8, 8, 12));
	}

	void resizeEvent(QResizeEvent *e) override {
		place();
	}

	void closeEvent(QCloseEvent *e) override {
		// Alt+F4 and the like: closed in the same way.
		e->ignore();
		crl::on_main(this, [=] { close(); });
	}

private:
	// The karaoke in a window of its own size (moved by any empty place,
	// sized by its edges), or on the whole screen.
	[[nodiscard]] QRect windowedGeometry() const {
		const auto screen = _window ? _window->screen() : this->screen();
		const auto area = screen
			? screen->availableGeometry()
			: QRect(0, 0, 1280, 800);
		const auto saved = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat).value(u"karaoke_geometry"_q).toRect();
		if (saved.width() >= 420
			&& saved.height() >= 300
			&& area.intersects(saved)) {
			return saved;
		}
		const auto size = QSize(area.width() * 6 / 10, area.height() * 6 / 10);
		return QRect(
			area.x() + (area.width() - size.width()) / 2,
			area.y() + (area.height() - size.height()) / 2,
			size.width(),
			size.height());
	}

	void saveWindowed() {
		auto settings = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat);
		settings.setValue(u"karaoke_windowed"_q, _windowed);
		if (_windowed && !isFullScreen() && isVisible()) {
			settings.setValue(u"karaoke_geometry"_q, geometry());
		}
	}

	void toggleWindowed() {
		if (_windowed) {
			saveWindowed();
		}
		_windowed = !_windowed;
		_openedAt = crl::now();
		if (_windowed) {
			showNormal();
			setGeometry(windowedGeometry());
		} else {
			showFullScreen();
		}
		saveWindowed();
		activateWindow();
		_front->setFocus();
		_front->update();
	}

	// The edges of the window under the mouse (to size it), none on the
	// whole screen.
	[[nodiscard]] Qt::Edges edgesAt(QPoint point) const {
		auto result = Qt::Edges();
		if (true) {
			// The frame of the system sizes the window.
			return result;
		}
		constexpr auto kEdge = 8;
		if (point.x() < kEdge) result |= Qt::LeftEdge;
		if (point.x() >= width() - kEdge) result |= Qt::RightEdge;
		if (point.y() < kEdge) result |= Qt::TopEdge;
		if (point.y() >= height() - kEdge) result |= Qt::BottomEdge;
		return result;
	}

	[[nodiscard]] static Qt::CursorShape EdgeCursor(Qt::Edges edges) {
		const auto left = (edges & Qt::LeftEdge);
		const auto right = (edges & Qt::RightEdge);
		const auto top = (edges & Qt::TopEdge);
		const auto bottom = (edges & Qt::BottomEdge);
		if ((left && top) || (right && bottom)) {
			return Qt::SizeFDiagCursor;
		} else if ((right && top) || (left && bottom)) {
			return Qt::SizeBDiagCursor;
		} else if (left || right) {
			return Qt::SizeHorCursor;
		}
		return Qt::SizeVerCursor;
	}

	void place() {
		_front->setGeometry(rect());
		_visual->setGeometry(rect());
		_visual->setShown(_layout == 0);
		_front->raise();
	}

	// What plays now: a song of Telegram, else the music of the computer.
	void refresh() {
		using Type = AudioMsgId::Type;
		const auto state = Media::Player::instance()->getState(Type::Song);
		const auto active = state.id
			&& !Media::Player::IsStoppedOrStopping(state.state);
		const auto document = active ? state.id.audio() : nullptr;
		_document = document;
		_documentContext = active ? state.id.contextId() : FullMsgId();
		_outside = false;
		_remote = nullptr;
		if (const auto session = Cast::RemoteSession()) {
			// A remote of another device: its song, nothing plays here.
			const auto remote = Cast::Remote(session);
			_remote = session;
			_document = nullptr;
			_documentContext = FullMsgId();
			if (remote.valid()) {
				const auto &song = remote.queue[remote.index];
				_title = song.title;
				_performer = song.performer;
				_playing = remote.playing;
				_position = remote.position;
				_length = remote.duration
					? remote.duration
					: crl::time(song.duration) * 1000;
				// The frames ask often: the cover only for a new song or
				// while it is not known yet.
				const auto key = song.performer + QChar(0x0A) + song.title;
				if (_cover.isNull() || key != _remoteCoverKey) {
					_remoteCoverKey = key;
					_cover = Cast::RemoteCover(session);
				}
			} else {
				_title = _performer = QString();
				_playing = false;
				_position = _length = 0;
				_cover = QImage();
			}
		} else if (document) {
			const auto song = document->song();
			_title = (song && !song->title.isEmpty())
				? song->title
				: document->filename();
			_performer = song ? song->performer : QString();
			_playing = Media::Player::ShowPauseIcon(state.state);
			_position = (state.frequency > 0)
				? (state.position * 1000 / state.frequency)
				: 0;
			_length = (state.frequency > 0)
				? (state.length * 1000 / state.frequency)
				: 0;
			_cover = MusicCovers::Get(document, state.id.contextId());
		} else if (const auto &outside = SystemMusic::Current(); outside.valid()) {
			_outside = true;
			_title = outside.title;
			_performer = outside.performer.isEmpty()
				? outside.source
				: outside.performer;
			_playing = outside.playing;
			_position = outside.position;
			_length = outside.duration;
			_cover = outside.cover;
		} else {
			_title = _performer = QString();
			_playing = false;
			_position = _length = 0;
		}
		// The big cover for the second look (the thumbnails of Telegram
		// and the covers kept for the lists are 400px at most: blurred).
		const auto largeKey = _performer + u"\n"_q + _title;
		if (largeKey != _coverLargeKey) {
			_coverLargeKey = largeKey;
			_coverLarge = QImage();
			if (!_title.isEmpty()) {
				MusicCovers::GetLarge(_performer, _title, crl::guard(this, [=](
						QImage image) {
					if (_coverLargeKey == largeKey) {
						_coverLarge = std::move(image);
						_front->update();
					}
				}));
			}
		}
	}

	// The position between the updates of the player, running on smoothly.
	[[nodiscard]] crl::time smoothPosition(crl::time now) {
		if (_position != _seen) {
			_seen = _position;
			_seenAt = now;
		}
		auto wanted = double(_position);
		if (_playing) {
			wanted += std::min(now - _seenAt, crl::time(1500));
		}
		const auto dt = std::clamp((now - _stepAt) / 1000., 0., 0.1);
		if (std::abs(wanted - _shown) > 400.) {
			_shown = wanted;
		} else {
			_shown += (wanted - _shown) * std::min(1., dt * 10.);
		}
		return crl::time(std::round(_shown));
	}

	void frame() {
		const auto now = crl::now();
		const auto dt = std::clamp((now - _stepAt) / 1000., 0., 0.1);
		refresh();
		_now = smoothPosition(now);
		_stepAt = now;
		// The player hides when the mouse rests and the song plays.
		const auto idle = _playing
			&& !_pressedSeek
			&& (now - _mouseAt > 2500)
			&& !_barRect.contains(_mouse);
		const auto wanted = idle ? 0. : 1.;
		_bar += (wanted - _bar) * std::min(1., dt * (idle ? 3. : 10.));
		if (const auto edges = edgesAt(_mouse)) {
			_front->setCursor(EdgeCursor(edges));
		} else {
			_front->setCursor(_bar < 0.05 ? Qt::BlankCursor : Qt::ArrowCursor);
		}
		// The cover of the second look: its buttons over it on the mouse.
		const auto overCover = _coverRect.contains(_mouse) && _bar > 0.3;
		_coverOver += ((overCover ? 1. : 0.) - _coverOver) * std::min(1., dt * 12.);
		// The lines go to the sung one by the time, softly at the end (each
		// frame a part of the way left stepped unevenly).
		_lyrics = _title.isEmpty()
			? nullptr
			: Lyrics::Get(_performer, _title, _length);
		if (_lyrics) {
			const auto at = Lyrics::Find(*_lyrics, _now);
			const auto target = double(at.line);
			const auto frame = Window::Vsync::FrameTime();
			const auto key = _title + _performer;
			if (_lyricsKey != key || std::abs(target - _scroll) > 3.) {
				_lyricsKey = key;
				_scroll = _scrollFrom = _scrollTo = target;
				_scrollStart = frame;
			} else if (target != _scrollTo) {
				_scrollFrom = _scroll;
				_scrollTo = target;
				_scrollStart = frame;
			}
			const auto t = std::clamp((frame - _scrollStart) / 520., 0., 1.);
			const auto eased = 1. - std::pow(1. - t, 3.);
			_scroll = _scrollFrom + (_scrollTo - _scrollFrom) * eased;
			_lit = at.lit;
			_line = at.line;
		}
		if (_layout == 1) {
			_front->update();
			return;
		}
		_visual->ensureRunning();
		// Only what changes is painted again (the whole screen over the
		// drops each frame took the video card from them).
		const auto h = height();
		auto region = QRegion(QRect(0, int(h * 0.04), width(), int(h * 0.78)));
		if (_bar > 0.01 || _barWas > 0.01) {
			region += _barRect.marginsAdded({ 2, 2, 2, 50 });
			region += QRect(width() - 178, 18, 160, 52);
		}
		_barWas = _bar;
		_front->update(region);
	}

	[[nodiscard]] QFont karaokeFont(int px, bool bold) const {
		auto result = (bold ? st::semiboldFont : st::normalFont)->f;
		result.setPixelSize(std::max(px, 8));
		return result;
	}

	void paintFront() {
		auto p = QPainter(_front.get());
		auto hq = PainterHighQualityEnabler(p);
		const auto w = width();
		const auto h = height();
		_hits.clear();
		_coverRect = QRect();

		if (_layout == 1) {
			// The second look: no drops, the blurred cover darkened under
			// all, the cover at the left, the words at the right.
			p.drawPixmap(0, 0, backdrop());
			paintCoverPlayer(p);
			if (!_lyrics || _lyrics->lines.empty()) {
				// No words: the cover player alone, in the middle.
			} else if (KaraokeNarrow(w, h)) {
				// Narrow: the words under the cover player.
				const auto top = _barRect.bottom() + 24;
				const auto area = QRect(24, top, w - 48, std::max(h - top - 12, 60));
				paintLyrics(
					p,
					area,
					std::clamp(h / 24, 18, 34),
					area.y() + area.height() * 0.5,
					0.5);
			} else {
				const auto big = std::clamp(h / 18, 22, 48);
				paintLyrics(
					p,
					QRect(w / 2 + 20, 0, w / 2 - 80, h),
					big,
					h * 0.5,
					0.48);
			}
		} else {
			// Quieter drops under the words, darker at the bottom.
			p.fillRect(rect(), QColor(0, 0, 0, 60));
			{
				auto gradient = QLinearGradient(0, h * 0.55, 0, h);
				gradient.setColorAt(0., QColor(0, 0, 0, 0));
				gradient.setColorAt(1., QColor(0, 0, 0, 130));
				p.fillRect(QRect(0, int(h * 0.55), w, h - int(h * 0.55)), gradient);
			}
			const auto room = std::min(int(w * 0.8), 1300);
			const auto big = std::clamp(h / 15, 28, 64);
			paintLyrics(
				p,
				QRect((w - room) / 2, 0, room, h),
				big,
				h * 0.42,
				0.36);
			paintBar(p);
		}
		paintTopButtons(p);
	}

	[[nodiscard]] bool liked() const {
		const auto controller = _controller.get();
		if (!controller) {
			return false;
		} else if (_remote) {
			return Cast::Remote(_remote).liked;
		} else if (_outside) {
			return MusicOutsideLiked(controller);
		}
		return _document
			&& controller->session().data().savedMusic().has(_document);
	}

	[[nodiscard]] bool canLike() const {
		return _controller.get() && (_outside || _document || _remote);
	}

	void toggleLike() {
		const auto controller = _controller.get();
		if (!controller) {
			return;
		} else if (_remote) {
			Cast::RemoteLike(_remote, !Cast::Remote(_remote).liked);
		} else if (_outside) {
			MusicToggleOutsideLike(controller);
		} else if (_document) {
			auto &saved = controller->session().data().savedMusic();
			if (saved.has(_document)) {
				saved.remove(_document);
			} else {
				saved.save(_document, Data::FileOrigin(_documentContext));
			}
		}
		_front->update();
	}

	// The cross (back to the window) and the switch of the two looks.
	void paintTopButtons(QPainter &p) {
		const auto w = width();
		const auto shown = (_layout == 1) ? std::max(_bar, 0.) : std::max(_bar, 0.);
		const auto cross = QRect(w - 64, 24, 40, 40);
		const auto look = QRect(w - 112, 24, 40, 40);
		p.setOpacity(shown);
		p.setPen(Qt::NoPen);
		for (const auto &button : { cross, look }) {
			p.setBrush(QColor(255, 255, 255, button.contains(_mouse) ? 0x40 : 0x22));
			p.drawEllipse(button);
		}
		auto pen = QPen(Qt::white, 2.);
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		{
			const auto c = QPointF(cross.center()) + QPointF(0.5, 0.5);
			p.drawLine(c + QPointF(-7, -7), c + QPointF(7, 7));
			p.drawLine(c + QPointF(-7, 7), c + QPointF(7, -7));
		}
		{
			// Two panes: the look with the cover at the left, or one.
			const auto c = QPointF(look.center()) + QPointF(0.5, 0.5);
			p.drawRoundedRect(QRectF(c.x() - 9, c.y() - 7, 18, 14), 3, 3);
			if (_layout == 0) {
				p.drawLine(c + QPointF(-1, -7), c + QPointF(-1, 7));
			} else {
				p.drawLine(c + QPointF(-9, 2), c + QPointF(9, 2));
			}
		}
		p.setOpacity(1.);
		if (shown > 0.3) {
			_hits.push_back({ cross, [=] { close(); } });
			_hits.push_back({ look, [=] { switchLayout(); } });
		}
	}

	// The background of the second look: the cover blurred over the whole
	// screen and darkened (made once for a cover and a size).
	[[nodiscard]] const QPixmap &backdrop() {
		const auto ratio = devicePixelRatioF();
		const auto key = _cover.isNull() ? qint64(0) : _cover.cacheKey();
		if (_backdrop.isNull()
			|| _backdropKey != key
			|| _backdropSize != size()) {
			_backdropKey = key;
			_backdropSize = size();
			auto result = QImage(
				size() * ratio,
				QImage::Format_ARGB32_Premultiplied);
			result.setDevicePixelRatio(ratio);
			result.fill(QColor(12, 12, 16));
			auto q = QPainter(&result);
			if (!_cover.isNull()) {
				// Tiny, then large and smooth: a soft blur of the colors.
				const auto tiny = _cover.scaled(
					12,
					12,
					Qt::IgnoreAspectRatio,
					Qt::SmoothTransformation).scaled(
						48,
						48,
						Qt::IgnoreAspectRatio,
						Qt::SmoothTransformation);
				q.setRenderHint(QPainter::SmoothPixmapTransform);
				const auto side = std::max(width(), height());
				q.drawImage(
					QRect((width() - side) / 2, (height() - side) / 2, side, side),
					tiny);
			} else {
				auto gradient = QLinearGradient(0, 0, width(), height());
				gradient.setColorAt(0., QColor(0x2a, 0xab, 0xee));
				gradient.setColorAt(1., QColor(0x8e, 0x6b, 0xf5));
				q.fillRect(rect(), gradient);
			}
			q.fillRect(rect(), QColor(0, 0, 0, 0xA8));
			q.end();
			_backdrop = QPixmap::fromImage(std::move(result));
		}
		return _backdrop;
	}

	void switchLayout() {
		_layout = 1 - _layout;
		_visual->setShown(_layout == 0);
		auto settings = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat);
		settings.setValue(u"karaoke_layout"_q, _layout);
		_front->update();
	}

	struct Row {
		int from = 0;
		int till = 0;
		double width = 0.;
	};

	// The rows of a line in the width: broken at the spaces only, a word
	// never cut (a word longer than the width has a row of its own).
	[[nodiscard]] static std::vector<Row> Wrap(
			const QFontMetricsF &m,
			const QString &text,
			double room) {
		auto result = std::vector<Row>();
		const auto size = int(text.size());
		auto rowFrom = -1;
		auto rowTill = 0;
		auto i = 0;
		while (i < size) {
			while (i < size && text[i].isSpace()) {
				++i;
			}
			if (i >= size) {
				break;
			}
			auto end = i;
			while (end < size && !text[end].isSpace()) {
				++end;
			}
			if (rowFrom < 0) {
				rowFrom = i;
				rowTill = end;
			} else if (m.horizontalAdvance(text.mid(rowFrom, end - rowFrom)) <= room) {
				rowTill = end;
			} else {
				result.push_back({
					rowFrom,
					rowTill,
					m.horizontalAdvance(text.mid(rowFrom, rowTill - rowFrom)),
				});
				rowFrom = i;
				rowTill = end;
			}
			i = end;
		}
		if (rowFrom >= 0) {
			result.push_back({
				rowFrom,
				rowTill,
				m.horizontalAdvance(text.mid(rowFrom, rowTill - rowFrom)),
			});
		}
		return result;
	}

	// A line in its rows, centered; lit up to `lit` letters with a soft
	// edge running through the rows.
	void paintWrapped(
			QPainter &p,
			const QRectF &area,
			const std::vector<Row> &rows,
			const QString &text,
			double lit,
			const QFont &font,
			QColor dim,
			QColor bright) {
		const auto m = QFontMetricsF(font);
		const auto lineHeight = m.height() * 1.12;
		const auto soft = m.height() * 0.4;
		p.setFont(font);
		auto y = area.y();
		for (const auto &row : rows) {
			const auto part = text.mid(row.from, row.till - row.from);
			const auto x = area.x() + (area.width() - row.width) / 2.;
			const auto baseline = y + (lineHeight - m.height()) / 2. + m.ascent();
			p.setPen(dim);
			p.drawText(QPointF(x, baseline), part);
			const auto inside = std::clamp(
				lit - row.from,
				0.,
				double(row.till - row.from));
			if (inside > 0.) {
				const auto whole = int(std::floor(inside));
				const auto fraction = inside - whole;
				auto edge = m.horizontalAdvance(text.mid(row.from, whole));
				if (whole < row.till - row.from) {
					edge += fraction * m.horizontalAdvance(text[row.from + whole]);
				}
				if (inside >= row.till - row.from) {
					p.setPen(bright);
				} else {
					auto gradient = QLinearGradient(
						x + edge - soft,
						0,
						x + edge + soft * 0.25,
						0);
					auto clear = bright;
					clear.setAlpha(0);
					gradient.setColorAt(0., bright);
					gradient.setColorAt(1., clear);
					p.setPen(QPen(QBrush(gradient), 1.));
				}
				p.drawText(QPointF(x, baseline), part);
			}
			y += lineHeight;
		}
	}

	// The words of the song in the area: the sung line at `center`, the
	// ones around above and below, quieter further; they move to the next
	// line softly (by `_scroll`).
	void paintLyrics(
			QPainter &p,
			QRect area,
			int big,
			double center,
			double fadeAt) {
		const auto h = height();
		// A soft shade under the words: they are read over any colors of
		// the drops, the drops are seen around.
		{
			const auto rx = area.width() * 0.62;
			const auto ry = h * ((_layout == 1) ? 0.5 : 0.38);
			p.save();
			p.translate(area.center().x(), center);
			p.scale(rx, ry);
			auto gradient = QRadialGradient(QPointF(0., 0.), 1.);
			gradient.setColorAt(0., QColor(0, 0, 0, 165));
			gradient.setColorAt(0.55, QColor(0, 0, 0, 120));
			gradient.setColorAt(1., QColor(0, 0, 0, 0));
			p.setPen(Qt::NoPen);
			p.setBrush(gradient);
			p.drawEllipse(QPointF(0., 0.), 1., 1.);
			p.restore();
		}
		if (!_lyrics) {
			// No words: the song itself, large.
			p.setPen(Qt::white);
			const auto font = karaokeFont(big, true);
			p.setFont(font);
			p.drawText(
				QRect(area.x(), int(center - big), area.width(), big * 2),
				Qt::AlignCenter,
				QFontMetrics(font).elidedText(_title, Qt::ElideRight, area.width()));
			p.setPen(QColor(255, 255, 255, 0xA0));
			p.setFont(karaokeFont(big / 2, false));
			p.drawText(
				QRect(area.x(), int(center + big), area.width(), big),
				Qt::AlignCenter,
				_performer);
			return;
		}
		const auto &lines = _lyrics->lines;
		const auto count = int(lines.size());
		if (!count) {
			return;
		}
		const auto font = karaokeFont(big, true);
		const auto m = QFontMetricsF(font);
		const auto lineHeight = m.height() * 1.12;
		const auto gap = big * 0.75;
		// The lines around the sung one, their rows and places.
		const auto anchor = std::clamp(int(std::round(_scroll)), 0, count - 1);
		const auto from = std::max(anchor - 8, 0);
		const auto till = std::min(anchor + 8, count - 1);
		auto rows = std::vector<std::vector<Row>>(till - from + 1);
		auto heights = std::vector<double>(till - from + 1);
		auto centers = std::vector<double>(till - from + 1);
		for (auto i = from; i <= till; ++i) {
			rows[i - from] = Wrap(m, lines[i].text, area.width());
			heights[i - from] = std::max(int(rows[i - from].size()), 1) * lineHeight;
		}
		centers[0] = 0.;
		for (auto i = from + 1; i <= till; ++i) {
			centers[i - from] = centers[i - from - 1]
				+ heights[i - from - 1] / 2.
				+ gap
				+ heights[i - from] / 2.;
		}
		// Where the view is: between the places of two lines by `_scroll`
		// (before the first line: a line above it).
		const auto placeOf = [&](double index) {
			if (index < from) {
				return centers[0] - (heights[0] / 2. + gap + lineHeight / 2.) * (from - index);
			} else if (index > till) {
				return centers[till - from];
			}
			const auto low = int(std::floor(index));
			const auto high = std::min(low + 1, till);
			const auto part = index - low;
			return centers[low - from] * (1. - part) + centers[high - from] * part;
		};
		const auto view = placeOf(std::max(_scroll, from - 1.));
		for (auto i = from; i <= till; ++i) {
			const auto y = center + (centers[i - from] - view);
			const auto distance = std::abs(y - center);
			const auto alpha = std::clamp(1. - distance / (h * fadeAt), 0., 1.);
			if (alpha <= 0.01) {
				continue;
			}
			const auto sung = (i == _line);
			auto dim = QColor(255, 255, 255, sung ? 0x6C : 0x80);
			auto bright = QColor(255, 255, 255);
			p.setOpacity(sung ? 1. : alpha * 0.85);
			paintWrapped(
				p,
				QRectF(area.x(), y - heights[i - from] / 2., area.width(), heights[i - from]),
				rows[i - from],
				lines[i].text,
				sung ? _lit : 0.,
				font,
				dim,
				bright);
		}
		p.setOpacity(1.);
		paintCountdown(
			p,
			area.center().x(),
			int(center - (_line >= 0 && _line >= from && _line <= till
				? heights[_line - from] / 2.
				: lineHeight / 2.) - big * 0.9));
	}

	// Before the first line and in long pauses: three dots go out before
	// the voice comes.
	void paintCountdown(QPainter &p, int centerX, int y) {
		const auto &lines = _lyrics->lines;
		const auto next = _line + 1;
		if (next >= int(lines.size())) {
			return;
		}
		const auto from = (_line < 0)
			? crl::time(0)
			: std::max(lines[_line].sung, lines[_line].start);
		const auto till = lines[next].start;
		const auto left = till - _now;
		if (till - from < 4000 || left > 3000 || left <= 0 || _now < from + 500) {
			return;
		}
		const auto dots = 3;
		const auto radius = 6.;
		const auto spacing = 26.;
		const auto x = centerX - spacing;
		for (auto k = 0; k != dots; ++k) {
			const auto on = left > (dots - 1 - k) * 1000;
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 255, 255, on ? 0xE0 : 0x40));
			p.drawEllipse(QPointF(x + k * spacing, y), radius, radius);
		}
	}

	// The second look: the cover at the left with the names and the line
	// of the song under it; its buttons over it while the mouse is there.
	void paintCoverPlayer(QPainter &p) {
		const auto w = width();
		const auto h = height();
		const auto words = _lyrics && !_lyrics->lines.empty();
		const auto narrow = KaraokeNarrow(w, h) && words;
		if (!words) {
			const auto size = std::max(std::min(int(h * 0.5), int(w * 0.42)), 120);
			const auto cover = QRect(
				w / 2 - size / 2,
				int(h * 0.44) - size / 2 - 30,
				size,
				size);
			paintCoverPlayerAt(p, cover);
			return;
		}
		const auto size = narrow
			? std::max(std::min(int(h * 0.3), int(w * 0.5)), 90)
			: std::max(std::min(int(h * 0.46), int(w * 0.28)), 120);
		const auto cover = narrow
			? QRect(w / 2 - size / 2, std::max(int(h * 0.06), 56), size, size)
			: QRect(
				w / 4 - size / 2,
				int(h * 0.44) - size / 2 - 30,
				size,
				size);
		paintCoverPlayerAt(p, cover);
	}

	void paintCoverPlayerAt(QPainter &p, QRect cover) {
		const auto size = cover.width();
		_coverRect = cover;
		_barRect = cover.marginsAdded({ 0, 0, 0, 110 });
		// A soft shadow under the cover.
		for (auto k = 3; k > 0; --k) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 22));
			p.drawRoundedRect(QRectF(cover).adjusted(-k * 4, -k * 2, k * 4, k * 6), 18, 18);
		}
		if (!_coverLarge.isNull()) {
			MusicCovers::Paint(p, cover, _coverLarge, 14);
		} else if (!_cover.isNull()) {
			MusicCovers::Paint(p, cover, _cover, 14);
		} else {
			auto gradient = QLinearGradient(cover.topLeft(), cover.bottomRight());
			gradient.setColorAt(0., QColor(0x2a, 0xab, 0xee));
			gradient.setColorAt(1., QColor(0x8e, 0x6b, 0xf5));
			p.setBrush(gradient);
			p.drawRoundedRect(cover, 14, 14);
		}

		// The names and the line of the song.
		auto y = cover.bottom() + 22;
		p.setPen(Qt::white);
		const auto titleFont = karaokeFont(17, true);
		p.setFont(titleFont);
		p.drawText(
			QRect(cover.x() - 60, y, size + 120, 24),
			Qt::AlignCenter,
			QFontMetrics(titleFont).elidedText(_title, Qt::ElideRight, size + 120));
		y += 26;
		p.setPen(QColor(255, 255, 255, 0x90));
		const auto subFont = karaokeFont(14, false);
		p.setFont(subFont);
		p.drawText(
			QRect(cover.x() - 60, y, size + 120, 20),
			Qt::AlignCenter,
			QFontMetrics(subFont).elidedText(_performer, Qt::ElideRight, size + 120));
		y += 36;
		const auto progress = (_length > 0)
			? std::clamp(
				(_pressedSeek ? _seekProgress : (_now / double(_length))),
				0.,
				1.)
			: 0.;
		_seekRect = QRect(cover.x(), y - 8, size, 16);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, 0x30));
		p.drawRoundedRect(QRectF(cover.x(), y - 2, size, 4), 2, 2);
		p.setBrush(Qt::white);
		p.drawRoundedRect(QRectF(cover.x(), y - 2, size * progress, 4), 2, 2);
		if (_seekRect.contains(_mouse) || _pressedSeek) {
			p.drawEllipse(QPointF(cover.x() + size * progress, y), 6, 6);
			p.setPen(QColor(255, 255, 255, 0x90));
			p.setFont(karaokeFont(12, false));
			p.drawText(
				QRect(cover.x(), y + 8, size, 18),
				Qt::AlignLeft | Qt::AlignVCenter,
				DurationText(crl::time(progress * _length)));
			p.drawText(
				QRect(cover.x(), y + 8, size, 18),
				Qt::AlignRight | Qt::AlignVCenter,
				DurationText(_length));
		}

		// The volume under the seek line.
		PaintVolume(
			_front.get(),
			p,
			QRect(cover.center().x() - 75, y + 30, 24, 24),
			120,
			_mouse,
			QColor(255, 255, 255),
			QColor(255, 255, 255, 0xB0),
			QColor(255, 255, 255, 0x30),
			_hits,
			[=] { return _mouse; },
			[=] { _front->update(); });

		// The buttons over the cover.
		if (_coverOver < 0.02) {
			return;
		}
		p.setOpacity(_coverOver);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 0x78));
		p.drawRoundedRect(cover, 14, 14);
		const auto c = cover.center();
		const auto play = QRect(c.x() - 30, c.y() - 30, 60, 60);
		const auto previous = QRect(c.x() - 96, c.y() - 21, 42, 42);
		const auto following = QRect(c.x() + 54, c.y() - 21, 42, 42);
		// The repeat in the corner of the cover: the row of the three
		// stays in the middle.
		const auto repeat = QRect(cover.x() + 16, cover.bottom() - 16 - 44, 44, 44);
		const auto heart = QRect(cover.right() - 16 - 44, cover.bottom() - 16 - 44, 44, 44);
		if (canLike()) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, heart.contains(_mouse) ? 0x98 : 0x70));
			p.drawEllipse(heart);
			PaintHeartIcon(p, heart.marginsRemoved({ 6, 6, 6, 6 }), liked(), heart.contains(_mouse));
			p.setPen(Qt::NoPen);
		}
		p.setBrush(QColor(0, 0, 0, 0x70));
		p.drawEllipse(previous);
		p.drawEllipse(following);
		p.setBrush(QColor(0, 0, 0, repeat.contains(_mouse) ? 0x98 : 0x70));
		p.drawEllipse(repeat);
		auto accent = st::windowBgActive->c;
		if (play.contains(_mouse)) {
			accent = accent.lighter(112);
		}
		p.setBrush(accent);
		p.drawEllipse(play);
		const auto pc = QPointF(play.center()) + QPointF(0.5, 0.5);
		p.setBrush(st::windowFgActive->c);
		if (_playing) {
			p.drawRoundedRect(QRectF(pc.x() - 8, pc.y() - 10, 6, 20), 2, 2);
			p.drawRoundedRect(QRectF(pc.x() + 2, pc.y() - 10, 6, 20), 2, 2);
		} else {
			auto path = QPainterPath();
			path.moveTo(pc + QPointF(-6, -11));
			path.lineTo(pc + QPointF(12, 0));
			path.lineTo(pc + QPointF(-6, 11));
			path.closeSubpath();
			p.drawPath(path);
		}
		const auto skip = [&](QRect rect, bool forward) {
			p.setBrush(QColor(255, 255, 255, rect.contains(_mouse) ? 0xFF : 0xD0));
			const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
			const auto d = forward ? 1. : -1.;
			auto path = QPainterPath();
			path.moveTo(c + QPointF(-5 * d, -7));
			path.lineTo(c + QPointF(5 * d, 0));
			path.lineTo(c + QPointF(-5 * d, 7));
			path.closeSubpath();
			p.drawPath(path);
			p.drawRect(QRectF(c.x() + (forward ? 5. : -7.), c.y() - 7, 2, 14));
		};
		skip(previous, false);
		skip(following, true);
		{
			// The repeat of the song: Telegram's own icon, lit when on.
			const auto on = (Core::App().settings().playerRepeatMode()
				== Media::RepeatMode::One);
			const auto &icon = on
				? st::mediaPlayerRepeatOneIcon
				: st::mediaPlayerRepeatDisabledIcon;
			icon.paint(
				p,
				repeat.x() + (repeat.width() - icon.width()) / 2,
				repeat.y() + (repeat.height() - icon.height()) / 2,
				width(),
				on
					? st::windowBgActive->c
					: QColor(255, 255, 255, repeat.contains(_mouse) ? 0xFF : 0xC0));
		}
		p.setOpacity(1.);
		if (_coverOver > 0.5) {
			if (canLike()) {
				_hits.push_back({ heart, [=] { toggleLike(); } });
			}
			_hits.push_back({ play, [=] { togglePlay(); } });
			_hits.push_back({ previous, [=] { skipTrack(false); } });
			_hits.push_back({ following, [=] { skipTrack(true); } });
			_hits.push_back({ repeat, [=] {
				auto &settings = Core::App().settings();
				settings.setPlayerRepeatMode(
					(settings.playerRepeatMode() == Media::RepeatMode::One)
						? Media::RepeatMode::None
						: Media::RepeatMode::One);
				Core::App().saveSettingsDelayed();
			} });
		}
	}

	void paintBar(QPainter &p) {
		const auto w = width();
		const auto h = height();
		const auto barW = std::min(w - 48, 1100);
		const auto barH = 108;
		const auto bar = QRect(
			(w - barW) / 2,
			int(h - barH - 28 + (1. - _bar) * 40),
			barW,
			barH);
		_barRect = bar;
		if (_bar < 0.02) {
			return;
		}
		p.setOpacity(_bar);
		p.setPen(QPen(QColor(255, 255, 255, 0x18), 1.));
		p.setBrush(QColor(10, 10, 14, 0x8C));
		p.drawRoundedRect(QRectF(bar).adjusted(0.5, 0.5, -0.5, -0.5), 22, 22);

		// The cover and the names.
		const auto cover = QRect(bar.x() + 18, bar.y() + 18, 72, 72);
		if (!_cover.isNull()) {
			MusicCovers::Paint(p, cover, _cover, 12);
		} else {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 255, 255, 0x20));
			p.drawRoundedRect(cover, 12, 12);
		}
		const auto namesLeft = cover.right() + 16;
		const auto controls = 200;
		const auto namesWidth = std::max(
			(bar.width() - controls) / 2 - (namesLeft - bar.x()) - 12,
			60);
		p.setPen(Qt::white);
		p.setFont(karaokeFont(17, true));
		p.drawText(
			QRect(namesLeft, cover.y() + 8, namesWidth, 26),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(karaokeFont(17, true)).elidedText(_title, Qt::ElideRight, namesWidth));
		p.setPen(QColor(255, 255, 255, 0xA0));
		p.setFont(karaokeFont(14, false));
		p.drawText(
			QRect(namesLeft, cover.y() + 36, namesWidth, 22),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(karaokeFont(14, false)).elidedText(_performer, Qt::ElideRight, namesWidth));

		// The buttons: previous, play / pause, next.
		const auto mid = bar.center().x();
		const auto buttonsY = bar.y() + 16;
		if (canLike()) {
			const auto heart = (bar.width() > 760)
				? QRect(bar.right() - 24 - 110 - 30 - 52, buttonsY + 6, 36, 36)
				: QRect(bar.right() - 56, buttonsY + 6, 36, 36);
			PaintHeartIcon(p, heart, liked(), heart.contains(_mouse));
			_hits.push_back({ heart, [=] { toggleLike(); } });
		}
		if (bar.width() > 760) {
			PaintVolume(
				_front.get(),
				p,
				QRect(bar.right() - 24 - 110 - 30, buttonsY + 12, 24, 24),
				110,
				_mouse,
				QColor(255, 255, 255),
				QColor(255, 255, 255, 0xB0),
				QColor(255, 255, 255, 0x30),
				_hits,
				[=] { return _mouse; },
				[=] { _front->update(); });
		}
		const auto play = QRect(mid - 24, buttonsY, 48, 48);
		const auto previous = QRect(mid - 84, buttonsY + 6, 36, 36);
		const auto following = QRect(mid + 48, buttonsY + 6, 36, 36);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, play.contains(_mouse) ? 0xFF : 0xEE));
		p.drawEllipse(play);
		p.setBrush(QColor(10, 10, 14));
		const auto c = QPointF(play.center()) + QPointF(0.5, 0.5);
		if (_playing) {
			p.drawRoundedRect(QRectF(c.x() - 7, c.y() - 8, 5, 16), 1.5, 1.5);
			p.drawRoundedRect(QRectF(c.x() + 2, c.y() - 8, 5, 16), 1.5, 1.5);
		} else {
			auto path = QPainterPath();
			path.moveTo(c + QPointF(-5, -9));
			path.lineTo(c + QPointF(10, 0));
			path.lineTo(c + QPointF(-5, 9));
			path.closeSubpath();
			p.drawPath(path);
		}
		const auto skip = [&](QRect rect, bool forward) {
			p.setBrush(QColor(255, 255, 255, rect.contains(_mouse) ? 0xFF : 0xB0));
			const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
			const auto d = forward ? 1. : -1.;
			auto path = QPainterPath();
			path.moveTo(c + QPointF(-6 * d, -7));
			path.lineTo(c + QPointF(5 * d, 0));
			path.lineTo(c + QPointF(-6 * d, 7));
			path.closeSubpath();
			p.drawPath(path);
			p.drawRect(QRectF(
				c.x() + (forward ? 5. : -7.),
				c.y() - 7,
				2,
				14));
		};
		skip(previous, false);
		skip(following, true);
		_hits.push_back({ play, [=] { togglePlay(); } });
		_hits.push_back({ previous, [=] { skipTrack(false); } });
		_hits.push_back({ following, [=] { skipTrack(true); } });

		// The line of the song, with the times.
		const auto timeFont = karaokeFont(12, false);
		const auto lineLeft = mid - std::min(bar.width() / 2 - 120, 320);
		const auto lineRight = mid + std::min(bar.width() / 2 - 120, 320);
		const auto lineY = bar.y() + 82;
		_seekRect = QRect(lineLeft, lineY - 8, lineRight - lineLeft, 16);
		const auto progress = (_length > 0)
			? std::clamp(
				(_pressedSeek ? _seekProgress : (_now / double(_length))),
				0.,
				1.)
			: 0.;
		p.setBrush(QColor(255, 255, 255, 0x30));
		p.drawRoundedRect(QRectF(lineLeft, lineY - 2, lineRight - lineLeft, 4), 2, 2);
		p.setBrush(Qt::white);
		p.drawRoundedRect(
			QRectF(lineLeft, lineY - 2, (lineRight - lineLeft) * progress, 4),
			2,
			2);
		if (_seekRect.contains(_mouse) || _pressedSeek) {
			p.drawEllipse(
				QPointF(lineLeft + (lineRight - lineLeft) * progress, lineY),
				6,
				6);
		}
		p.setPen(QColor(255, 255, 255, 0xA0));
		p.setFont(timeFont);
		p.drawText(
			QRect(lineLeft - 60, lineY - 9, 52, 18),
			Qt::AlignRight | Qt::AlignVCenter,
			DurationText(crl::time(progress * _length)));
		p.drawText(
			QRect(lineRight + 8, lineY - 9, 52, 18),
			Qt::AlignLeft | Qt::AlignVCenter,
			DurationText(_length));
		p.setOpacity(1.);
	}

	void togglePlay() {
		if (_remote) {
			Cast::RemoteTogglePlay(_remote);
		} else if (_outside) {
			SystemMusic::TogglePlayPause();
		} else {
			Media::Player::instance()->playPause(AudioMsgId::Type::Song);
		}
	}

	void skipTrack(bool forward) {
		if (_remote) {
			forward
				? Cast::RemoteNext(_remote)
				: Cast::RemotePrevious(_remote);
		} else if (_outside) {
			forward ? SystemMusic::Next() : SystemMusic::Previous();
		} else if (!MusicSystemSkip(forward)) {
			if (forward) {
				Media::Player::instance()->next(AudioMsgId::Type::Song);
			} else {
				Media::Player::instance()->previous(AudioMsgId::Type::Song);
			}
		}
	}

	void seekTo(double progress) {
		if (_remote) {
			Cast::RemoteSeek(_remote, progress);
			return;
		} else if (_outside) {
			SystemMusic::Seek(progress);
			return;
		}
		Media::Player::instance()->startSeeking(AudioMsgId::Type::Song);
		Media::Player::instance()->finishSeeking(
			AudioMsgId::Type::Song,
			progress);
	}

	[[nodiscard]] double seekProgressAt(QPoint point) const {
		return std::clamp(
			(point.x() - _seekRect.x()) / double(std::max(_seekRect.width(), 1)),
			0.,
			1.);
	}

	bool handle(not_null<QEvent*> e) {
		switch (e->type()) {
		case QEvent::MouseMove: {
			_mouse = static_cast<QMouseEvent*>(e.get())->pos();
			_mouseAt = crl::now();
			if (_moveArmed
				&& (_mouse - _moveFrom).manhattanLength() > 6
				&& windowHandle()) {
				_moveArmed = false;
				if (isFullScreen()) {
					// Dragged out of the whole screen, as a maximized
					// window: a usual one under the mouse, going on.
					const auto global = QCursor::pos();
					const auto ratio = _moveFrom.x() / double(std::max(width(), 1));
					auto geometry = windowedGeometry();
					_windowed = true;
					_openedAt = crl::now();
					showNormal();
					geometry.moveTopLeft(QPoint(
						global.x() - int(geometry.width() * ratio),
						global.y() - 12));
					setGeometry(geometry);
					crl::on_main(this, [=] {
						if (const auto handle = windowHandle()) {
							handle->startSystemMove();
						}
					});
				} else {
					windowHandle()->startSystemMove();
				}
				return true;
			}
			if (_pressedSeek) {
				_seekProgress = seekProgressAt(_mouse);
			}
			return false;
		}
		case QEvent::Leave:
			_mouse = QPoint(-1, -1);
			return false;
		case QEvent::MouseButtonPress: {
			const auto event = static_cast<QMouseEvent*>(e.get());
			_mouseAt = crl::now();
			if (event->button() == Qt::LeftButton
				&& _bar > 0.3
				&& _seekRect.contains(event->pos())
				&& _length > 0) {
				_pressedSeek = true;
				_seekProgress = seekProgressAt(event->pos());
			} else if (event->button() == Qt::LeftButton
				&& windowHandle()) {
				const auto onHit = (_bar > 0.3) && ranges::any_of(
					_hits,
					[&](const Hit &hit) {
						return hit.rect.contains(event->pos());
					});
				if (const auto edges = edgesAt(event->pos())) {
					windowHandle()->startSystemResize(edges);
				} else if (!onHit) {
					// Moved once the mouse goes (a double click stays).
					_moveFrom = event->pos();
					_moveArmed = true;
				}
			}
			return true;
		}
		case QEvent::MouseButtonRelease: {
			const auto event = static_cast<QMouseEvent*>(e.get());
			_moveArmed = false;
			if (event->button() != Qt::LeftButton) {
				return true;
			}
			if (_pressedSeek) {
				_pressedSeek = false;
				seekTo(seekProgressAt(event->pos()));
				return true;
			}
			if (_bar > 0.3) {
				for (const auto &hit : _hits) {
					if (hit.rect.contains(event->pos())) {
						const auto callback = hit.callback;
						callback();
						return true;
					}
				}
			}
			return true;
		}
		case QEvent::MouseButtonDblClick:
			toggleWindowed();
			return true;
		case QEvent::KeyPress: {
			const auto key = static_cast<QKeyEvent*>(e.get())->key();
			_mouseAt = crl::now();
			if (key == Qt::Key_Escape) {
				close();
			} else if (key == Qt::Key_Space) {
				togglePlay();
			} else if (key == Qt::Key_Right || key == Qt::Key_Left) {
				if (_length > 0) {
					const auto step = (key == Qt::Key_Right) ? 5000 : -5000;
					seekTo(std::clamp((_now + step) / double(_length), 0., 1.));
				}
			}
			return true;
		}
		default:
			return false;
		}
	}

	const QPointer<QWidget> _window;
	QPointer<QWidget> _focusWas;
	base::weak_ptr<SessionController> _controller;
	DocumentData *_document = nullptr;
	FullMsgId _documentContext;
	// The session of the cast remote: the host's song is shown.
	Main::Session *_remote = nullptr;
	QString _remoteCoverKey;
	QImage _cover;
	QImage _coverLarge;
	QString _coverLargeKey;
	QPixmap _backdrop;
	qint64 _backdropKey = -1;
	QSize _backdropSize;
	std::unique_ptr<Window::MusicVisual> _visual;
	std::unique_ptr<Ui::RpWidget> _front;
	Window::Vsync::Animation _frames;
	std::vector<Hit> _hits;

	QString _title;
	QString _performer;
	bool _outside = false;
	bool _playing = false;
	crl::time _position = 0;
	crl::time _length = 0;
	crl::time _now = 0;
	crl::time _seen = -1;
	crl::time _seenAt = 0;
	crl::time _stepAt = 0;
	double _shown = 0.;

	std::shared_ptr<const Lyrics::Track> _lyrics;
	QString _lyricsKey;
	double _scroll = -1.;
	double _scrollFrom = -1.;
	double _scrollTo = -1.;
	double _scrollStart = 0.;
	int _layout = std::clamp(QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat).value(u"karaoke_layout"_q, 0).toInt(), 0, 1);
	QPoint _moveFrom;
	bool _moveArmed = false;
	bool _windowed = false;
	QRect _coverRect;
	double _coverOver = 0.;
	double _lit = 0.;
	int _line = -1;

	QPoint _mouse = QPoint(-1, -1);
	crl::time _mouseAt = 0;
	crl::time _openedAt = 0;
	double _bar = 1.;
	double _barWas = 1.;
	QRect _barRect;
	QRect _seekRect;
	bool _pressedSeek = false;
	double _seekProgress = 0.;
	bool _closing = false;

};

// Opens the karaoke over the window of the widget (one at a time).
void OpenKaraoke(not_null<QWidget*> from) {
	static auto current = QPointer<KaraokeScreen>();
	if (current) {
		current->raise();
		current->activateWindow();
		return;
	}
	current = new KaraokeScreen(from->window());
	if (const auto window = Core::App().activePrimaryWindow()) {
		if (const auto controller = window->sessionController()) {
			current->setController(controller);
		}
	}
}

// The button of the karaoke: four corners of a frame.
void PaintFullscreenIcon(QPainter &p, QRect rect, QColor color) {
	auto pen = QPen(color, Px(1) * 1.8);
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	const auto m = double(Px(7));
	const auto r = QRectF(rect).marginsRemoved(QMarginsF(m, m, m, m));
	const auto d = Px(4);
	p.drawPolyline(QPolygonF({ r.topLeft() + QPointF(0, d), r.topLeft(), r.topLeft() + QPointF(d, 0) }));
	p.drawPolyline(QPolygonF({ r.topRight() + QPointF(-d, 0), r.topRight(), r.topRight() + QPointF(0, d) }));
	p.drawPolyline(QPolygonF({ r.bottomLeft() + QPointF(0, -d), r.bottomLeft(), r.bottomLeft() + QPointF(d, 0) }));
	p.drawPolyline(QPolygonF({ r.bottomRight() + QPointF(-d, 0), r.bottomRight(), r.bottomRight() + QPointF(0, -d) }));
}

class MusicHome final : public Ui::RpWidget {
public:
	struct Data {
		std::vector<Track> forYou;
		bool forYouLoading = false;
		std::vector<Playlist> playlists;
		std::vector<ChatMusic> chats;
		std::vector<Playlist> mixes;
		std::vector<Track> chatSongs;
		std::vector<Track> favorites;
		// The chart of Deezer, under the playlists.
		std::vector<Track> chart;
		// The first entry: what has not answered yet shows its shape, not
		// an empty place.
		bool chartLoading = true;
		bool playlistsLoading = true;
		bool chatsLoading = true;
		bool favoritesLoading = true;
		bool mixesLoading = true;
		bool mixesStarter = false; // By genres, before the own ones.
		// Search.
		QString query;
		std::vector<Track> foundHistory;
		std::vector<Track> foundTelegram;
		std::vector<Track> foundDeezer;
		std::vector<Track> foundBots;
		bool searching = false;
		// An opened playlist.
		std::optional<Playlist> opened;
	};

	MusicHome(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
		MusicCovers::Updates() | rpl::on_next([=] {
			update();
		}, lifetime());
		// The wave card of "For you": the colors of what plays, else of
		// the first song picked.
		_visual = std::make_unique<Window::MusicVisual>(this, [=] {
			const auto &shown = forYouShown();
			return shown.empty() ? QImage() : CoverOf(shown.front());
		});
	}

	// "For you" before the first picks: the songs of the chats, else the
	// chart, so the place is never empty (the picks come with listening).
	[[nodiscard]] const std::vector<Track> &forYouShown() const {
		return !_data.forYou.empty()
			? _data.forYou
			: !_data.chatSongs.empty()
			? _data.chatSongs
			: _data.chart;
	}

	void setData(Data data) {
		_data = std::move(data);
		// v2.0: the live wave card (drawn by the video card over the
		// window) goes before the repaint of a playlist or the search, not
		// during it: hidden in the middle of the painting, its place showed
		// the chats under the page for a frame.
		if (_data.opened || !_data.query.isEmpty()) {
			_visual->setShown(false);
		}
		_chatsPage = std::clamp(_chatsPage, 0, chatsPages() - 1);
		resizeToWidth(width());
		update();
	}
	[[nodiscard]] const Data &data() const {
		return _data;
	}
	void setPlaying(FullMsgId id, const QString &title) {
		_playingId = id;
		_playingTitle = MusicCovers::Normalized(title);
		update();
	}

	// Set by the page.
	Fn<void(int)> scrollBy;
	Fn<void(std::vector<Track>, int)> play;
	Fn<void(Track)> playAlone;
	Fn<void(Playlist)> openPlaylist;
	Fn<void(Playlist)> removePlaylist;
	Fn<void(Playlist)> addToPlaylist;
	Fn<void(Track)> removeTrack;
	Fn<void()> closePlaylist;
	Fn<void(not_null<PeerData*>)> openChat;

protected:
	int resizeGetHeight(int newWidth) override {
		return layout(newWidth, nullptr);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		layout(width(), &p);
		_visual->ensureRunning();
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto now = hitAt(e->pos());
		if (now != _over) {
			_over = now;
			setCursor((now >= 0) ? style::cur_pointer : style::cur_default);
			update();
		}
		_mouse = e->pos();
	}

	// The touchpad sideways (or Shift + wheel) over a shelf moves the shelf;
	// the list scrolls at half of the usual speed, it was too fast.
	void wheelEvent(QWheelEvent *e) override {
		const auto position = e->position().toPoint();
		const auto pixel = e->pixelDelta();
		auto dx = pixel.isNull() ? e->angleDelta().x() : pixel.x() * 3;
		auto dy = pixel.isNull() ? e->angleDelta().y() : pixel.y();
		if (!dx && (e->modifiers() & Qt::ShiftModifier)) {
			dx = dy;
			dy = 0;
		}
		if (dx && std::abs(dx) >= std::abs(dy)) {
			for (const auto &[key, rect] : _shelfRects) {
				if (rect.contains(position)) {
					_wheelX += dx;
					while (std::abs(_wheelX) >= 120) {
						_shelfOffsets[key] += (_wheelX < 0) ? 1 : -1;
						_wheelX += (_wheelX < 0) ? 120 : -120;
					}
					_shelfOffsets[key] = std::max(0, _shelfOffsets[key]);
					update();
					e->accept();
					return;
				}
			}
		}
		if (dy && scrollBy) {
			scrollBy(pixel.isNull() ? (-dy / 2) : -dy);
			e->accept();
			return;
		}
		e->ignore();
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		_mouse = QPoint(-1, -1);
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		const auto index = hitAt(e->pos());
		if (index >= 0 && index < int(_hits.size())) {
			if (const auto callback = _hits[index].callback) {
				callback();
			}
		}
	}

private:
	[[nodiscard]] int hitAt(QPoint point) const {
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(point)) {
				return i;
			}
		}
		return -1;
	}

	[[nodiscard]] bool hovered(QRect rect) const {
		return rect.translated(0, _hitShift).contains(_mouse);
	}

	void addHit(QPainter *p, QRect rect, Fn<void()> callback) {
		if (p) {
			_hits.push_back({ rect.translated(0, _hitShift), std::move(callback) });
		}
	}

public:
	// The playlist header stays at the top while its songs scroll: the
	// page tells how far the list is scrolled.
	void setScrollTop(int top) {
		if (_visibleTop != top) {
			_visibleTop = top;
			if (_data.opened) {
				update();
			}
		}
	}

private:

	[[nodiscard]] int chatsPages() const {
		return std::max(
			1,
			(int(_data.chats.size()) + kChatsPerPage - 1) / kChatsPerPage);
	}

	int paintHeader(
			QPainter *p,
			int left,
			int top,
			int width,
			const QString &title,
			const QString &subtitle) {
		if (p) {
			p->setPen(st::windowBoldFg);
			p->setFont(FontOf(st::semiboldFont, 19));
			p->drawText(
				QRect(left, top, width, Px(26)),
				Qt::AlignLeft | Qt::AlignVCenter,
				title);
			if (!subtitle.isEmpty()) {
				p->setPen(st::windowSubTextFg);
				p->setFont(FontOf(st::normalFont, 12));
				p->drawText(
					QRect(left, top + Px(26), width, Px(18)),
					Qt::AlignLeft | Qt::AlignVCenter,
					Elided(FontOf(st::normalFont, 12), subtitle, width));
			}
		}
		return Px(26) + (subtitle.isEmpty() ? 0 : Px(18)) + Px(14);
	}

	// "Слушать" pill at the right of a section header.
	void listenPill(QPainter *p, int right, int top, Fn<void()> callback) {
		const auto rect = QRect(right - Px(90), top, Px(90), Px(28));
		if (p) {
			PaintPill(*p, rect, QString(QChar(0x25B7)) + Window::Tr(u"  Слушать"_q), hovered(rect));
		}
		addHit(p, rect, std::move(callback));
	}

	void paintTile(
			QPainter *p,
			QRect cover,
			const QImage &image,
			const QString &title,
			const QString &subtitle,
			bool playing,
			Fn<void()> callback) {
		if (!p) {
			return;
		}
		const auto over = hovered(cover);
		MusicCovers::PaintLoading(*p, cover, image, Px(12), subtitle + '|' + title, this);
		if (over || playing) {
			// "Play" on the cover on hover, the playing one is marked.
			p->setPen(Qt::NoPen);
			p->setBrush(QColor(0, 0, 0, 0x55));
			p->drawRoundedRect(QRectF(cover), Px(12), Px(12));
			const auto circle = QRect(
				cover.center().x() - Px(22),
				cover.center().y() - Px(22),
				Px(44),
				Px(44));
			p->setBrush(st::activeButtonBg);
			p->drawEllipse(circle);
			p->setBrush(st::activeButtonFg);
			const auto c = QPointF(circle.center()) + QPointF(0.5, 0.5);
			const auto u = Px(8);
			auto play = QPainterPath();
			play.moveTo(c + QPointF(-u * 0.5, -u));
			play.lineTo(c + QPointF(u, 0));
			play.lineTo(c + QPointF(-u * 0.5, u));
			play.closeSubpath();
			p->drawPath(play);
		}
		const auto nameFont = FontOf(st::semiboldFont, 13);
		const auto dimFont = FontOf(st::normalFont, 12);
		p->setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
		p->setFont(nameFont);
		p->drawText(
			QRect(cover.x() + Px(2), cover.bottom() + Px(10), cover.width(), Px(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Elided(nameFont, title, cover.width() - Px(4)));
		p->setPen(st::windowSubTextFg);
		p->setFont(dimFont);
		p->drawText(
			QRect(cover.x() + Px(2), cover.bottom() + Px(28), cover.width(), Px(16)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Elided(dimFont, subtitle, cover.width() - Px(4)));
		_hits.push_back({
			QRect(cover.x(), cover.y(), cover.width(), cover.height() + Px(48)),
			std::move(callback) });
	}

	[[nodiscard]] bool isPlaying(const Track &track) const {
		if (IsPending(track)) {
			return true;
		} else if (PendingData()) {
			return false;
		} else if (track.id) {
			return (track.id == _playingId);
		}
		return !_playingTitle.isEmpty()
			&& (MusicCovers::Normalized(track.title) == _playingTitle);
	}

	// Lays out (and paints when p is set) the whole left part.
	int layout(int width, QPainter *p) {
		auto top = Px(4);
		if (p && (_data.opened || !_data.query.isEmpty())) {
			_visual->setShown(false);
		}
		if (_data.opened) {
			return layoutPlaylist(width, p);
		}
		if (!_data.query.isEmpty()) {
			return layoutSearch(width, p);
		}

		// Row 1: "For you" and the playlists.
		const auto wide = (width >= Px(900));
		const auto forYouWidth = wide ? (width * 3 / 5 - Px(15)) : width;
		{
			auto y = top;
			const auto &shown = forYouShown();
			const auto starter = _data.forYou.empty() && !_data.chatSongs.empty();
			const auto popular = _data.forYou.empty()
				&& _data.chatSongs.empty()
				&& !_data.forYouLoading;
			y += paintHeader(
				p,
				0,
				y,
				forYouWidth - Px(100),
				Window::Tr(u"Для вас"_q),
				starter
					? Window::Tr(u"Пока из ваших чатов — подбор подстроится, когда начнёте слушать"_q)
					: (shown.empty()
						&& !_data.forYouLoading
						&& !_data.chartLoading
						&& !_data.chatsLoading)
					? QString()
					: popular
					? Window::Tr(u"Самое популярное сейчас"_q)
					: Window::Tr(u"По последним песням"_q));
			if (!shown.empty()) {
				listenPill(p, forYouWidth, top, [=] {
					const auto &shown = forYouShown();
					if (play && !shown.empty()) {
						play(shown, 0);
					}
				});
			}
			const auto gap = Px(14);
			const auto size = (forYouWidth - gap * 3) / 4;
			const auto picking = shown.empty()
				&& (_data.forYouLoading || _data.chartLoading || _data.chatsLoading);
			if (picking && p) {
				// The shapes of the card and of the four songs.
				const auto rowHeight = size + Px(52);
				MusicCovers::PaintSkeleton(*p, QRect(0, y, size * 2 + gap, rowHeight * 2 - Px(10)), Px(16), this);
				for (auto i = 0; i != 4; ++i) {
					const auto x = (size + gap) * (2 + i % 2);
					const auto yy = y + (i / 2) * rowHeight;
					MusicCovers::PaintSkeleton(*p, QRect(x, yy, size, size), Px(14), this);
					MusicCovers::PaintSkeleton(*p, QRect(x, yy + size + Px(10), size * 7 / 10, Px(11)), Px(5), this);
					MusicCovers::PaintSkeleton(*p, QRect(x, yy + size + Px(28), size / 2, Px(9)), Px(4), this);
				}
			} else if (shown.empty() && p) {
				p->setPen(st::windowSubTextFg);
				p->setFont(FontOf(st::normalFont, 13));
				p->drawText(
					QRect(0, y, forYouWidth, Px(40)),
					Qt::AlignLeft | Qt::AlignVCenter,
					Window::Tr(u"Начните слушать музыку, чтобы мы могли подобрать треки для вас"_q));
			}
			// The grid: the wave card takes two columns and two rows at the
			// left, the four picked songs stand 2x2 at its right.
			const auto rowHeight = size + Px(52);
			const auto withVisual = !shown.empty();
			if (withVisual) {
				// The whole height of the two rows: the drops have no caption.
				const auto card = QRect(0, y, size * 2 + gap, rowHeight * 2 - Px(10));
				if (p) {
					_visual->setGeometry(card);
					_visual->setShown(true);
					if (!_visual->ready()) {
						MusicCovers::PaintSkeleton(*p, card, Px(16), this);
					}
				}
			} else if (p) {
				_visual->setShown(false);
			}
			const auto tilesLeft = withVisual ? (size + gap) * 2 : 0;
			for (auto i = 0; i != std::min(4, int(shown.size())); ++i) {
				const auto &track = shown[i];
				const auto col = withVisual ? (i % 2) : i;
				const auto row = withVisual ? (i / 2) : 0;
				paintTile(
					p,
					QRect(tilesLeft + col * (size + gap), y + row * rowHeight, size, size),
					p ? CoverOf(track) : QImage(),
					track.title,
					track.performer,
					isPlaying(track),
					[=] { if (play) play(forYouShown(), i); });
			}
			const auto forYouBottom = y
				+ ((withVisual || picking) ? (rowHeight * 2) : Px(40));

			auto playlistsBottom = top;
			if (wide && _data.playlists.empty() && _data.playlistsLoading) {
				// The shapes of the playlists and of the chart.
				const auto left = forYouWidth + Px(30);
				const auto w = width - left;
				const auto py = top + paintHeader(p, left, top, w, Window::Tr(u"Плейлисты"_q), QString()) + Px(18);
				const auto colWidth = (w - Px(14)) / 2;
				const auto coverSize = Px(112);
				for (auto i = 0; p && i != 4; ++i) {
					const auto x = left + (i % 2) * (colWidth + Px(14));
					const auto yy = py + (i / 2) * (coverSize + Px(16));
					const auto textLeft = x + coverSize + Px(12);
					const auto textWidth = std::max(colWidth - coverSize - Px(12), Px(20));
					MusicCovers::PaintSkeleton(*p, QRect(x, yy, coverSize, coverSize), Px(12), this);
					MusicCovers::PaintSkeleton(*p, QRect(textLeft, yy + Px(34), textWidth * 9 / 10, Px(12)), Px(5), this);
					MusicCovers::PaintSkeleton(*p, QRect(textLeft, yy + Px(72), textWidth / 2, Px(10)), Px(4), this);
				}
				playlistsBottom = py + 2 * (coverSize + Px(16));
				auto cy = playlistsBottom + Px(8);
				cy += paintHeader(p, left, cy, w, Window::Tr(u"Чарт"_q), Window::Tr(u"Самое популярное сейчас"_q)) + Px(6);
				for (auto i = 0; p && i != 10; ++i) {
					const auto x = left + (i / 5) * (colWidth + Px(14)) + Px(26);
					const auto yy = cy + (i % 5) * Px(54);
					MusicCovers::PaintSkeleton(*p, QRect(x, yy + Px(3), Px(42), Px(42)), Px(8), this);
					MusicCovers::PaintSkeleton(*p, QRect(x + Px(52), yy + Px(10), std::max(colWidth - Px(100), Px(20)), Px(11)), Px(5), this);
					MusicCovers::PaintSkeleton(*p, QRect(x + Px(52), yy + Px(29), std::max((colWidth - Px(100)) / 2, Px(20)), Px(9)), Px(4), this);
				}
				playlistsBottom = cy + 5 * Px(54);
			} else if (wide && !_data.playlists.empty()) {
				const auto left = forYouWidth + Px(30);
				const auto w = width - left;
				auto py = top + paintHeader(p, left, top, w, Window::Tr(u"Плейлисты"_q), QString()) + Px(18);
				const auto colWidth = (w - Px(14)) / 2;
				const auto coverSize = Px(112);
				for (auto i = 0; i != std::min(4, int(_data.playlists.size())); ++i) {
					const auto &playlist = _data.playlists[i];
					const auto x = left + (i % 2) * (colWidth + Px(14));
					const auto yy = py + (i / 2) * (coverSize + Px(16));
					const auto cover = QRect(x, yy, coverSize, coverSize);
					const auto row = QRect(x, yy, colWidth, coverSize);
					if (p) {
						if (hovered(row)) {
							p->setPen(Qt::NoPen);
							p->setBrush(st::windowBgOver);
							p->drawRoundedRect(QRectF(row).adjusted(-Px(6), -Px(6), Px(6), Px(6)), Px(14), Px(14));
						}
						MusicCovers::Paint(*p, cover, MusicCovers::GetByUrl(playlist.coverUrl), Px(12));
						const auto textLeft = cover.right() + Px(12);
						const auto textWidth = row.right() - textLeft;
						const auto nameFont = FontOf(st::normalFont, 14);
						p->setPen(st::windowBoldFg);
						p->setFont(nameFont);
						const auto lines = QFontMetrics(nameFont).elidedText(
							playlist.title,
							Qt::ElideRight,
							textWidth * 2);
						p->drawText(
							QRect(textLeft, yy + Px(28), textWidth, Px(40)),
							Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
							lines);
						p->setPen(st::windowSubTextFg);
						p->setFont(FontOf(st::normalFont, 12));
						p->drawText(
							QRect(textLeft, yy + Px(70), textWidth, Px(18)),
							Qt::AlignLeft | Qt::AlignVCenter,
							playlist.subtitle);
					}
					addHit(p, row, [=] { if (openPlaylist) openPlaylist(_data.playlists[i]); });
				}
				playlistsBottom = py + 2 * (coverSize + Px(16));

				// The chart fills the place under the playlists, down to
				// the bottom of "For you": two columns of numbered songs.
				if (!_data.chart.empty()) {
					auto cy = playlistsBottom + Px(8);
					const auto headerHeight = paintHeader(p, left, cy, w, Window::Tr(u"Чарт"_q), Window::Tr(u"Самое популярное сейчас"_q));
					cy += headerHeight + Px(6);
					const auto chartRow = Px(54);
					// At least five rows: "For you" may be short (empty).
					const auto perColumn = std::max(5, (forYouBottom - cy) / chartRow);
					const auto count = std::min(int(_data.chart.size()), perColumn * 2);
					for (auto i = 0; i != count; ++i) {
						const auto &track = _data.chart[i];
						const auto x = left + (i / perColumn) * (colWidth + Px(14));
						const auto yy = cy + (i % perColumn) * chartRow;
						const auto row = QRect(x, yy, colWidth, chartRow - Px(6));
						if (p) {
							const auto playing = isPlaying(track);
							if (hovered(row)) {
								p->setPen(Qt::NoPen);
								p->setBrush(st::windowBgOver);
								p->drawRoundedRect(QRectF(row).adjusted(-Px(6), -Px(2), Px(6), Px(2)), Px(12), Px(12));
							}
							const auto numberWidth = Px(26);
							p->setPen(playing ? st::windowActiveTextFg : st::windowSubTextFg);
							p->setFont(FontOf(st::semiboldFont, 14));
							p->drawText(
								QRect(x, yy, numberWidth, row.height()),
								Qt::AlignLeft | Qt::AlignVCenter,
								QString::number(i + 1));
							const auto cover = QRect(x + numberWidth, yy + (row.height() - Px(42)) / 2, Px(42), Px(42));
							MusicCovers::PaintLoading(*p, cover, CoverOf(track), Px(8), track.performer + '|' + track.title, this);
							const auto textLeft = cover.right() + Px(10);
							const auto textWidth = row.right() - textLeft;
							const auto titleFont = FontOf(st::semiboldFont, 13);
							p->setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
							p->setFont(titleFont);
							p->drawText(
								QRect(textLeft, yy + Px(5), textWidth, Px(20)),
								Qt::AlignLeft | Qt::AlignVCenter,
								Elided(titleFont, track.title, textWidth));
							const auto metaFont = FontOf(st::normalFont, 12);
							p->setPen(st::windowSubTextFg);
							p->setFont(metaFont);
							p->drawText(
								QRect(textLeft, yy + Px(25), textWidth, Px(18)),
								Qt::AlignLeft | Qt::AlignVCenter,
								Elided(metaFont, track.performer, textWidth));
						}
						addHit(p, row, [=] {
							if (play) {
								play(_data.chart, i);
							}
						});
					}
					if (count > 0) {
						playlistsBottom = cy + perColumn * chartRow;
					}
				}
			}
			top = std::max(forYouBottom, playlistsBottom) + Px(26);
		}

		// Row 2: chats with music and the mixes.
		{
			const auto chatsWidth = wide ? Px(340) : width;
			auto y = top;
			y += paintHeader(p, 0, y, chatsWidth - Px(80), Window::Tr(u"Слушают в чатах"_q), Window::Tr(u"Что присылают в ваши чаты и каналы"_q));
			if (chatsPages() > 1) {
				const auto pager = QRect(chatsWidth - Px(78), top, Px(78), Px(26));
				const auto prev = QRect(pager.x(), pager.y(), Px(22), pager.height());
				const auto next = QRect(pager.right() - Px(22), pager.y(), Px(22), pager.height());
				if (p) {
					PaintArrow(*p, prev, false, _chatsPage > 0);
					PaintArrow(*p, next, true, _chatsPage + 1 < chatsPages());
					p->setPen(st::windowSubTextFg);
					p->setFont(FontOf(st::normalFont, 12));
					p->drawText(pager, Qt::AlignCenter, u"%1 / %2"_q.arg(_chatsPage + 1).arg(chatsPages()));
				}
				addHit(p, prev, [=] { if (_chatsPage > 0) { --_chatsPage; update(); } });
				addHit(p, next, [=] { if (_chatsPage + 1 < chatsPages()) { ++_chatsPage; update(); } });
			}
			const auto rowHeight = Px(50);
			const auto from = _chatsPage * kChatsPerPage;
			for (auto i = from; i < std::min(from + kChatsPerPage, int(_data.chats.size())); ++i) {
				const auto &chat = _data.chats[i];
				const auto row = QRect(0, y + (i - from) * rowHeight, chatsWidth, rowHeight);
				if (p) {
					if (hovered(row)) {
						p->setPen(Qt::NoPen);
						p->setBrush(st::windowBgOver);
						p->drawRoundedRect(QRectF(row).adjusted(0, Px(2), 0, -Px(2)), Px(12), Px(12));
					}
					const auto size = Px(40);
					chat.peer->paintUserpic(
						*p,
						_userpics[chat.peer],
						row.x() + Px(6),
						row.y() + (rowHeight - size) / 2,
						size,
						true);
					const auto textLeft = row.x() + Px(6) + size + Px(12);
					const auto textWidth = row.right() - textLeft - Px(6);
					const auto nameFont = FontOf(st::normalFont, 14);
					p->setPen(st::windowBoldFg);
					p->setFont(nameFont);
					p->drawText(
						QRect(textLeft, row.y() + Px(7), textWidth, Px(20)),
						Qt::AlignLeft | Qt::AlignVCenter,
						Elided(nameFont, ChatName(chat.peer), textWidth));
					p->setPen(st::windowSubTextFg);
					p->setFont(FontOf(st::normalFont, 12));
					p->drawText(
						QRect(textLeft, row.y() + Px(27), textWidth, Px(16)),
						Qt::AlignLeft | Qt::AlignVCenter,
						(chat.peer->isBroadcast() ? Window::Tr(u"Канал · "_q) : Window::Tr(u"Чат · "_q))
							+ SongsCount(int(chat.tracks.size())));
				}
				addHit(p, row, [=] {
					// A chat opens as a playlist of its songs.
					if (openPlaylist) {
						const auto &chat = _data.chats[i];
						openPlaylist(Playlist{
							.title = ChatName(chat.peer),
							.subtitle = chat.peer->isBroadcast()
								? Window::Tr(u"Канал"_q)
								: Window::Tr(u"Чат"_q),
							.label = chat.peer->isBroadcast()
								? Window::Tr(u"КАНАЛ"_q)
								: Window::Tr(u"ЧАТ"_q),
							.tracks = chat.tracks,
							.from = QColor(0x2A, 0x5D, 0x8A),
							.to = QColor(0x24, 0x2F, 0x5C),
							.peer = chat.peer,
						});
					}
				});
			}
			const auto waitChats = _data.chats.empty() && _data.chatsLoading;
			if (waitChats && p) {
				for (auto i = 0; i != 4; ++i) {
					const auto yy = y + i * rowHeight;
					MusicCovers::PaintSkeleton(*p, QRect(Px(6), yy + Px(5), Px(40), Px(40)), Px(20), this);
					MusicCovers::PaintSkeleton(*p, QRect(Px(58), yy + Px(11), chatsWidth / 2, Px(11)), Px(5), this);
					MusicCovers::PaintSkeleton(*p, QRect(Px(58), yy + Px(30), chatsWidth / 4, Px(9)), Px(4), this);
				}
			} else if (_data.chats.empty() && p) {
				p->setPen(st::windowSubTextFg);
				p->setFont(FontOf(st::normalFont, 13));
				p->drawText(QRect(0, y, chatsWidth, Px(40)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"В ваших чатах пока нет музыки"_q));
			}
			const auto chatsBottom = y + std::max(waitChats ? 4 : 1, std::min(kChatsPerPage, int(_data.chats.size()))) * rowHeight;

			auto mixesBottom = top;
			const auto waitMixes = _data.mixes.empty() && _data.mixesLoading;
			if (!_data.mixes.empty() || waitMixes) {
				const auto left = wide ? (chatsWidth + Px(30)) : 0;
				const auto mixesTop = wide ? top : (chatsBottom + Px(26));
				const auto w = width - left;
				auto my = mixesTop + paintHeader(
					p,
					left,
					mixesTop,
					w,
					Window::Tr(u"Миксы"_q),
					_data.mixesStarter ? Window::Tr(u"Самое популярное сейчас"_q) : Window::Tr(u"Каждый день новые из вашей музыки и добавленные плейлисты"_q));
				const auto gap = Px(14);
				const auto size = std::min(Px(156), (w - gap * 4) / 5);
				for (auto i = 0; p && waitMixes && i != 5; ++i) {
					const auto x = left + i * (size + gap);
					MusicCovers::PaintSkeleton(*p, QRect(x, my, size, size), Px(14), this);
					MusicCovers::PaintSkeleton(*p, QRect(x + Px(2), my + size + Px(13), size * 7 / 10, Px(11)), Px(5), this);
					MusicCovers::PaintSkeleton(*p, QRect(x + Px(2), my + size + Px(31), size / 2, Px(9)), Px(4), this);
				}
				for (auto i = 0; i != std::min(5, int(_data.mixes.size())); ++i) {
					const auto &mix = _data.mixes[i];
					const auto cover = QRect(left + i * (size + gap), my, size, size);
					if (p) {
						paintMixCover(*p, cover, mix);
					}
					if (p) {
						const auto nameFont = FontOf(st::semiboldFont, 13);
						p->setPen(st::windowBoldFg);
						p->setFont(nameFont);
						p->drawText(
							QRect(cover.x() + Px(2), cover.bottom() + Px(10), size, Px(18)),
							Qt::AlignLeft | Qt::AlignVCenter,
							Elided(nameFont, mix.title, size - Px(4)));
						p->setPen(st::windowSubTextFg);
						p->setFont(FontOf(st::normalFont, 12));
						p->drawText(
							QRect(cover.x() + Px(2), cover.bottom() + Px(28), size, Px(16)),
							Qt::AlignLeft | Qt::AlignVCenter,
							Elided(FontOf(st::normalFont, 12), mix.subtitle, size - Px(4)));
					}
					addHit(p, QRect(cover.x(), cover.y(), size, size + Px(48)), [=] {
						if (openPlaylist) openPlaylist(_data.mixes[i]);
					});
				}
				mixesBottom = my + size + Px(52);
				if (!wide) {
					top = mixesBottom + Px(26);
				}
			}
			top = (wide ? std::max(chatsBottom, mixesBottom) : std::max(top, chatsBottom)) + Px(26);
		}

		// Shelves in one row, scrolled with the arrows: the favorites
		// first, then the songs from the chats.
		top = layoutShelf(
			p,
			top,
			width,
			1,
			Window::Tr(u"Любимые"_q),
			Window::Tr(u"Музыка вашего профиля — сердечко в плеере добавляет сюда"_q),
			_data.favorites,
			Window::Tr(u"Нажмите сердечко в плеере — песня появится здесь и в профиле"_q),
			_data.favoritesLoading);
		if (_data.chatSongs.empty() && !_data.chatsLoading) {
			_shelfRects[0] = QRect();
			return top; // No music in the chats: said above already.
		}
		top = layoutShelf(
			p,
			top,
			width,
			0,
			Window::Tr(u"Песни из ваших чатов"_q),
			Window::Tr(u"Последнее, что присылали в чаты и каналы"_q),
			_data.chatSongs,
			QString(),
			_data.chatsLoading);
		return top;
	}

	int layoutShelf(
			QPainter *p,
			int top,
			int width,
			int key,
			const QString &title,
			const QString &subtitle,
			const std::vector<Track> &tracks,
			const QString &empty,
			bool loading) {
		auto y = top;
		y += paintHeader(p, 0, y, width - Px(200), title, subtitle);
		const auto gap = Px(14);
		const auto size = Px(156);
		const auto visible = std::max(1, (width + gap) / (size + gap));
		const auto count = int(tracks.size());
		auto &offset = _shelfOffsets[key];
		offset = std::clamp(offset, 0, std::max(0, count - visible));
		if (p) {
			_shelfRects[key] = QRect(0, y, width, size + Px(52));
		}
		const auto arrows = QRect(width - Px(56), top, Px(56), Px(26));
		const auto prev = QRect(arrows.x(), arrows.y(), Px(26), Px(26));
		const auto next = QRect(arrows.right() - Px(26), arrows.y(), Px(26), Px(26));
		if (count > visible) {
			if (p) {
				PaintArrow(*p, prev, false, offset > 0);
				PaintArrow(*p, next, true, offset + visible < count);
			}
			addHit(p, prev, [=] {
				_shelfOffsets[key] = std::max(0, _shelfOffsets[key] - visible);
				update();
			});
			addHit(p, next, [=] {
				_shelfOffsets[key] += visible;
				update();
			});
		}
		if (count > 0) {
			listenPill(p, (count > visible) ? (arrows.x() - Px(10)) : width, top, [=] {
				if (play && !tracks.empty()) {
					play(tracks, 0);
				}
			});
		}
		if (!count && loading && p) {
			for (auto i = 0; i != visible; ++i) {
				const auto x = i * (size + gap);
				MusicCovers::PaintSkeleton(*p, QRect(x, y, size, size), Px(14), this);
				MusicCovers::PaintSkeleton(*p, QRect(x, y + size + Px(10), size * 7 / 10, Px(11)), Px(5), this);
				MusicCovers::PaintSkeleton(*p, QRect(x, y + size + Px(28), size / 2, Px(9)), Px(4), this);
			}
		} else if (!count && p) {
			p->setPen(st::windowSubTextFg);
			p->setFont(FontOf(st::normalFont, 13));
			p->drawText(
				QRect(0, y, width, Px(40)),
				Qt::AlignLeft | Qt::AlignVCenter,
				empty);
		}
		for (auto i = offset; i < std::min(count, offset + visible); ++i) {
			const auto &track = tracks[i];
			paintTile(
				p,
				QRect((i - offset) * (size + gap), y, size, size),
				p ? CoverOf(track) : QImage(),
				track.title,
				track.performer,
				isPlaying(track),
				[=] { if (play) play(tracks, i); });
		}
		return y + (count ? (size + Px(52)) : Px(40)) + Px(26);
	}

	void paintMixCover(QPainter &p, QRect cover, const Playlist &mix) {
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		// Covers of the songs behind, the mix color over them; everything
		// through rounded antialiased paths, no clipping.
		const auto image = mix.coverUrl.isEmpty()
			? (mix.tracks.empty() ? QImage() : CoverOf(mix.tracks.front()))
			: MusicCovers::GetByUrl(mix.coverUrl);
		if (!image.isNull()) {
			MusicCovers::Paint(p, cover, image, Px(12));
		}
		auto gradient = QLinearGradient(cover.topLeft(), cover.bottomRight());
		auto from = mix.from;
		auto to = mix.to;
		from.setAlpha(image.isNull() ? 255 : 0xC8);
		to.setAlpha(image.isNull() ? 255 : 0xC8);
		gradient.setColorAt(0., from);
		gradient.setColorAt(1., to);
		p.setPen(Qt::NoPen);
		p.setBrush(gradient);
		p.drawRoundedRect(QRectF(cover), Px(12), Px(12));
		p.setPen(Qt::white);
		p.setFont(FontOf(st::semiboldFont, 22));
		p.drawText(
			cover.marginsRemoved(QMargins(Px(10), Px(10), Px(10), Px(12))),
			Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap,
			mix.title);
		p.restore();
		if (hovered(cover)) {
			p.setPen(QPen(st::activeButtonBg, Px(2)));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(cover).adjusted(1, 1, -1, -1), Px(12), Px(12));
		}
	}

	int layoutRows(
			QPainter *p,
			int top,
			int width,
			const std::vector<Track> &tracks) {
		const auto rowHeight = Px(58);
		const auto nameFont = FontOf(st::semiboldFont, 14);
		const auto dimFont = FontOf(st::normalFont, 13);
		for (auto i = 0; i != int(tracks.size()); ++i) {
			const auto &track = tracks[i];
			const auto row = QRect(0, top + i * rowHeight, width, rowHeight);
			if (p) {
				const auto playing = isPlaying(track);
				if (hovered(row) || playing) {
					p->setPen(Qt::NoPen);
					p->setBrush(hovered(row) ? st::windowBgOver : st::dialogsBgOver);
					p->drawRoundedRect(QRectF(row).adjusted(0, Px(2), 0, -Px(2)), Px(12), Px(12));
				}
				const auto cover = QRect(row.x() + Px(8), row.y() + Px(7), Px(44), Px(44));
				MusicCovers::Paint(*p, cover, CoverOf(track), Px(10));
				const auto textLeft = cover.right() + Px(14);
				const auto textWidth = row.right() - textLeft - Px(70);
				p->setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
				p->setFont(nameFont);
				p->drawText(
					QRect(textLeft, row.y() + Px(9), textWidth, Px(20)),
					Qt::AlignLeft | Qt::AlignVCenter,
					Elided(nameFont, track.title, textWidth));
				p->setPen(st::windowSubTextFg);
				p->setFont(dimFont);
				p->drawText(
					QRect(textLeft, row.y() + Px(30), textWidth, Px(18)),
					Qt::AlignLeft | Qt::AlignVCenter,
					Elided(dimFont, track.performer, textWidth));
				if (track.duration > 0) {
					p->drawText(
						QRect(row.right() - Px(60), row.y(), Px(52), row.height()),
						Qt::AlignRight | Qt::AlignVCenter,
						DurationText(track.duration));
				}
			}
			// A found song plays alone, then "For you" goes on (as in C#).
			addHit(p, row, [=, track = tracks[i]] {
				if (playAlone) {
					playAlone(track);
				} else if (play) {
					play(tracks, i);
				}
			});
		}
		return top + int(tracks.size()) * rowHeight;
	}

	// As the search of the TG Check app: what you listened to (at once),
	// the music bots (round by round, up to five of each), then Telegram.
	int layoutSearch(int width, QPainter *p) {
		auto top = Px(4);
		if (!_data.foundHistory.empty()) {
			top += paintHeader(p, 0, top, width, Window::Tr(u"Вы слушали"_q), Window::Tr(u"Те самые песни, что уже играли"_q));
			top = layoutRows(p, top, width, _data.foundHistory) + Px(24);
		}
		top += paintHeader(p, 0, top, width, Window::Tr(u"Музыкальные боты"_q), Window::Tr(u"Полные песни через ботов Telegram — до пяти от каждого"_q));
		if (_data.foundBots.empty()) {
			if (p) {
				p->setPen(st::windowSubTextFg);
				p->setFont(FontOf(st::normalFont, 13));
				p->drawText(QRect(0, top, width, Px(40)), Qt::AlignLeft | Qt::AlignVCenter,
					_data.searching ? Window::Tr(u"Ищем…"_q) : Window::Tr(u"Ничего не нашлось"_q));
			}
			top += Px(40);
		} else {
			top = layoutRows(p, top, width, _data.foundBots);
		}
		top += Px(24);
		if (!_data.foundTelegram.empty()) {
			top += paintHeader(p, 0, top, width, Window::Tr(u"В Telegram"_q), Window::Tr(u"Полные песни из ваших чатов и каналов"_q));
			top = layoutRows(p, top, width, _data.foundTelegram) + Px(24);
		}
		return top;
	}

	int layoutPlaylist(int width, QPainter *p) {
		// As the playlist page of the TG Check app: a colored header with
		// the cover, the title and the buttons, the songs as cards in two
		// columns below.
		const auto &playlist = *_data.opened;
		const auto headerHeight = Px(220);
		const auto shift = std::max(_visibleTop, 0);
		// The songs first, under the header.
		if (p) {
			p->save();
			p->setClipRect(QRect(0, shift + headerHeight, width, 1 << 20));
		}
		// Songs: cards in two columns.
		auto top = headerHeight + Px(8);
		const auto pad = Px(20);
		const auto gap = Px(12);
		const auto columns = (width >= Px(760)) ? 2 : 1;
		const auto cardWidth = (width - pad * 2 - gap * (columns - 1)) / columns;
		const auto cardHeight = Px(74);
		const auto nameFont = FontOf(st::normalFont, 14);
		const auto dimFont = FontOf(st::normalFont, 12);
		const auto &tracks = playlist.tracks;
		// Only the cards on the screen are painted: a long list asked for
		// all its covers at once.
		const auto seenTop = shift + headerHeight;
		const auto seenBottom = shift
			+ (parentWidget() ? parentWidget()->height() : height());
		if (tracks.empty() && playlist.deezerId && p) {
			for (auto i = 0; i != 6 * columns; ++i) {
				const auto x = pad + (i % columns) * (cardWidth + gap);
				const auto y = top + (i / columns) * (cardHeight + Px(10));
				MusicCovers::PaintSkeleton(*p, QRect(x + Px(9), y + Px(9), Px(56), Px(56)), Px(8), this);
				MusicCovers::PaintSkeleton(*p, QRect(x + Px(79), y + Px(20), cardWidth / 2, Px(12)), Px(5), this);
				MusicCovers::PaintSkeleton(*p, QRect(x + Px(79), y + Px(43), cardWidth / 4, Px(10)), Px(4), this);
			}
		}
		for (auto i = 0; i != int(tracks.size()); ++i) {
			const auto &track = tracks[i];
			const auto card = QRect(
				pad + (i % columns) * (cardWidth + gap),
				top + (i / columns) * (cardHeight + Px(10)),
				cardWidth,
				cardHeight);
			if (p && card.bottom() >= seenTop && card.y() <= seenBottom) {
				const auto playing = isPlaying(track);
				p->setPen(QPen(st::windowBgRipple, Px(1)));
				p->setBrush(hovered(card) ? st::windowBgRipple : st::windowBgOver);
				p->drawRoundedRect(QRectF(card).adjusted(0.5, 0.5, -0.5, -0.5), Px(10), Px(10));
				const auto coverRect = QRect(card.x() + Px(9), card.y() + Px(9), Px(56), Px(56));
				MusicCovers::PaintLoading(*p, coverRect, CoverOf(track), Px(8), track.performer + '|' + track.title, this);
				const auto textLeft = coverRect.right() + Px(14);
				const auto textWidth = card.right() - textLeft - Px(64);
				p->setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
				p->setFont(nameFont);
				p->drawText(QRect(textLeft, card.y() + Px(16), textWidth, Px(20)), Qt::AlignLeft | Qt::AlignVCenter,
					Elided(nameFont, track.title, textWidth));
				p->setPen(st::windowSubTextFg);
				p->setFont(dimFont);
				p->drawText(QRect(textLeft, card.y() + Px(38), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter,
					Elided(dimFont, track.performer, textWidth));
				if (track.duration > 0 && !hovered(card)) {
					p->drawText(QRect(card.right() - Px(60), card.y(), Px(46), card.height()), Qt::AlignRight | Qt::AlignVCenter,
						DurationText(track.duration));
				}
			}
			addHit(p, card, [=] { if (play) play(_data.opened->tracks, i); });
			// On the hovered card: a cross takes the song out of the list.
			if (hovered(card) && removeTrack) {
				const auto size = Px(30);
				const auto cross = QRect(
					card.right() - Px(12) - size,
					card.y() + (card.height() - size) / 2,
					size,
					size);
				if (p) {
					auto hq = PainterHighQualityEnabler(*p);
					p->setPen(Qt::NoPen);
					p->setBrush(hovered(cross)
						? st::windowBgRipple
						: st::windowBg);
					p->drawEllipse(QRectF(cross));
					auto pen = QPen(
						hovered(cross) ? st::windowBoldFg : st::windowSubTextFg,
						Px(2));
					pen.setCapStyle(Qt::RoundCap);
					p->setPen(pen);
					const auto c = QPointF(cross.center()) + QPointF(0.5, 0.5);
					const auto d = Px(5);
					p->drawLine(c + QPointF(-d, -d), c + QPointF(d, d));
					p->drawLine(c + QPointF(-d, d), c + QPointF(d, -d));
				}
				addHit(p, cross, [=] {
					if (removeTrack && _data.opened
						&& i < int(_data.opened->tracks.size())) {
						removeTrack(_data.opened->tracks[i]);
					}
				});
			}
		}
		const auto rows = (tracks.empty() && playlist.deezerId)
			? 6
			: ((int(tracks.size()) + columns - 1) / columns);
		const auto result = top + rows * (cardHeight + Px(10)) + Px(20);
		if (p) {
			p->restore();
		}
		// The header over them, fixed at the top while the songs scroll:
		// its empty parts do not click the songs below.
		addHit(p, QRect(0, shift, width, headerHeight), [] {});
		if (p) {
			p->save();
			p->translate(0, shift);
		}
		_hitShift = shift;
		if (p) {
			// The header on the blurred cover of the playlist, as in TG Check.
			const auto image = playlist.coverUrl.isEmpty()
				? (playlist.tracks.empty() ? QImage() : CoverOf(playlist.tracks.front()))
				: MusicCovers::GetByUrl(playlist.coverUrl);
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(0, 0, width, headerHeight + Px(20)), Px(14), Px(14));
			p->save();
			p->setClipRect(QRect(0, 0, width, headerHeight));
			if (!image.isNull()) {
				const auto tiny = image.scaled(6, 3, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
					.scaled(QSize(width, headerHeight), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
				auto brush = QBrush(tiny);
				p->fillPath(path, brush);
				p->fillPath(path, QColor(0, 0, 0, 0x78));
			} else {
				auto from = playlist.from.isValid() ? playlist.from : QColor(0x3A, 0x2F, 0x6E);
				auto to = playlist.to.isValid() ? playlist.to : QColor(0x1F, 0x2A, 0x4A);
				auto gradient = QLinearGradient(0, 0, width, headerHeight);
				gradient.setColorAt(0., from.darker(170));
				gradient.setColorAt(1., to.darker(200));
				p->fillPath(path, gradient);
			}
			p->restore();
		}
		const auto back = QRect(Px(14), Px(16), Px(32), Px(32));
		if (p) {
			auto pen = QPen(hovered(back) ? QColor(255, 255, 255) : QColor(255, 255, 255, 0xB0), Px(2));
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p->setPen(pen);
			const auto c = QPointF(back.center()) + QPointF(0.5, 0.5);
			p->drawLine(c + QPointF(-Px(7), 0), c + QPointF(Px(7), 0));
			p->drawLine(c + QPointF(-Px(7), 0), c + QPointF(-Px(2), -Px(5)));
			p->drawLine(c + QPointF(-Px(7), 0), c + QPointF(-Px(2), Px(5)));
		}
		addHit(p, back, [=] { if (closePlaylist) closePlaylist(); });

		const auto coverSize = Px(164);
		const auto cover = QRect(Px(66), (headerHeight - coverSize) / 2, coverSize, coverSize);
		auto minutes = crl::time(0);
		auto artists = QStringList();
		for (const auto &track : playlist.tracks) {
			minutes += track.duration;
			const auto name = track.performer.section(',', 0, 0).trimmed();
			if (!name.isEmpty() && !artists.contains(name) && artists.size() < 2) {
				artists.push_back(name);
			}
		}
		minutes /= 60000;
		if (p) {
			if (playlist.peer) {
				// A chat: its userpic instead of a cover.
				playlist.peer->paintUserpic(
					*p,
					_userpics[not_null(playlist.peer)],
					cover.x(),
					cover.y(),
					cover.width(),
					true);
			} else if (playlist.from.isValid()) {
				paintMixCover(*p, cover, playlist);
			} else {
				MusicCovers::Paint(
					*p,
					cover,
					playlist.coverUrl.isEmpty()
						? (playlist.tracks.empty() ? QImage() : CoverOf(playlist.tracks.front()))
						: MusicCovers::GetByUrl(playlist.coverUrl),
					Px(14));
			}
			const auto left = cover.right() + Px(24);
			const auto textWidth = width - left - Px(20);
			p->setPen(QColor(255, 255, 255, 0xE0));
			p->setFont(FontOf(st::semiboldFont, 11));
			p->drawText(QRect(left, cover.y() + Px(6), textWidth, Px(16)), Qt::AlignLeft | Qt::AlignVCenter,
				playlist.label.isEmpty() ? Window::Tr(u"ПЛЕЙЛИСТ"_q) : playlist.label);
			p->setPen(Qt::white);
			const auto titleFont = FontOf(st::semiboldFont, 32);
			p->setFont(titleFont);
			p->drawText(QRect(left, cover.y() + Px(24), textWidth, Px(44)), Qt::AlignLeft | Qt::AlignVCenter,
				Elided(titleFont, playlist.title, textWidth));
			p->setPen(QColor(255, 255, 255, 0xD0));
			p->setFont(FontOf(st::normalFont, 13));
			const auto who = playlist.subtitle.isEmpty()
				? artists.join(u", "_q)
				: playlist.subtitle;
			p->drawText(QRect(left, cover.y() + Px(72), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter,
				Elided(FontOf(st::normalFont, 13), who, textWidth));
			p->setPen(QColor(255, 255, 255, 0x99));
			p->setFont(FontOf(st::normalFont, 12));
			const auto length = (minutes >= 60)
				? Window::Tr(u"%1 ч %2 мин"_q).arg(minutes / 60).arg(minutes % 60)
				: Window::Tr(u"%1 мин"_q).arg(minutes);
			p->drawText(QRect(left, cover.y() + Px(90), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter,
				playlist.tracks.empty()
					? Window::Tr(u"Загрузка…"_q)
					: (SongsCount(int(playlist.tracks.size())) + u" · "_q + length));
		}
		const auto left = cover.right() + Px(24);
		const auto listen = QRect(left, cover.bottom() - Px(38), Px(126), Px(38));
		const auto shuffle = QRect(listen.right() + Px(10), listen.y(), Px(138), Px(38));
		if (p) {
			p->setPen(Qt::NoPen);
			p->setBrush(hovered(listen) ? st::activeButtonBgOver : st::activeButtonBg);
			p->drawRoundedRect(QRectF(listen), Px(8), Px(8));
			p->setBrush(QColor(0, 0, 0, hovered(shuffle) ? 0x70 : 0x50));
			p->drawRoundedRect(QRectF(shuffle), Px(8), Px(8));
			PaintPill(*p, listen, QString(QChar(0x25B7)) + Window::Tr(u" Слушать"_q), hovered(listen), true);
			p->setFont(FontOf(st::semiboldFont, 13));
			p->setPen(Qt::white);
			// Telegram's own shuffle icon.
			const auto &icon = st::mediaPlayerOrderIconShuffle;
			const auto font = FontOf(st::semiboldFont, 13);
			const auto label = Window::Tr(u"Перемешать"_q);
			const auto full = icon.width() + Px(8) + QFontMetrics(font).horizontalAdvance(label);
			const auto x = shuffle.x() + (shuffle.width() - full) / 2;
			icon.paint(*p, x, shuffle.y() + (shuffle.height() - icon.height()) / 2, width, QColor(255, 255, 255));
			p->setFont(font);
			p->drawText(
				QRect(x + icon.width() + Px(8), shuffle.y(), full, shuffle.height()),
				Qt::AlignLeft | Qt::AlignVCenter,
				label);
		}
		addHit(p, listen, [=] {
			if (play && !_data.opened->tracks.empty()) {
				play(_data.opened->tracks, 0);
			}
		});
		addHit(p, shuffle, [=] {
			if (play && !_data.opened->tracks.empty()) {
				auto tracks = _data.opened->tracks;
				std::shuffle(begin(tracks), end(tracks), *QRandomGenerator::global());
				play(std::move(tracks), 0);
			}
		});
		auto removeLeft = shuffle.right() + Px(10);
		if (playlist.imported && !playlist.link.startsWith(u"heard:"_q)) {
			// The user's own playlist: more songs by the name or a link.
			const auto font = FontOf(st::semiboldFont, 13);
			const auto label = Window::Tr(u"+ Добавить трек"_q);
			const auto add = QRect(
				removeLeft,
				listen.y(),
				QFontMetrics(font).horizontalAdvance(label) + Px(32),
				Px(38));
			removeLeft = add.right() + Px(10);
			if (p) {
				p->setPen(Qt::NoPen);
				p->setBrush(QColor(0, 0, 0, hovered(add) ? 0x70 : 0x50));
				p->drawRoundedRect(QRectF(add), Px(8), Px(8));
				p->setPen(Qt::white);
				p->setFont(font);
				p->drawText(add, Qt::AlignCenter, label);
			}
			addHit(p, add, [=] {
				if (addToPlaylist) {
					addToPlaylist(*_data.opened);
				}
			});
		}
		if (playlist.imported) {
			// An added playlist can be taken away, as in TG Check.
			const auto remove = QRect(removeLeft, listen.y(), Px(110), Px(38));
			if (p) {
				p->setPen(Qt::NoPen);
				p->setBrush(QColor(0, 0, 0, hovered(remove) ? 0x70 : 0x50));
				p->drawRoundedRect(QRectF(remove), Px(8), Px(8));
				p->setPen(Qt::white);
				p->setFont(FontOf(st::semiboldFont, 13));
				p->drawText(remove, Qt::AlignCenter, Window::Tr(u"Убрать"_q));
			}
			addHit(p, remove, [=] {
				if (removePlaylist) {
					removePlaylist(*_data.opened);
				}
			});
		}

		_hitShift = 0;
		if (p) {
			p->restore();
		}
		return result;
	}

	Data _data;
	std::vector<Hit> _hits;
	int _over = -1;
	QPoint _mouse = QPoint(-1, -1);
	int _chatsPage = 0;
	base::flat_map<int, int> _shelfOffsets;
	base::flat_map<int, QRect> _shelfRects;
	int _wheelX = 0;
	int _visibleTop = 0;
	int _hitShift = 0;
	FullMsgId _playingId;
	std::unique_ptr<Window::MusicVisual> _visual;
	QString _playingTitle;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpics;

};

// The right column: "You listened" on top, the album player below.
// The words of the song over a cover, as on the music page: the sung line
// and the next one at the bottom, all of them over the cover when opened
// by the arrow; the karaoke button next to it. Returns whether it moves
// still (the frames go on).
bool PaintCoverLyrics(
	QPainter &p,
	QRect cover,
	const Lyrics::Track &lyrics,
	crl::time position,
	bool &open,
	float64 &openShown,
	crl::time &openAt,
	float64 &scroll,
	QPoint mouse,
	std::vector<Hit> &hits,
	Fn<void()> openKaraoke,
	Fn<void()> repaint) {
	const auto now = crl::now();
	const auto dt = std::clamp((now - openAt) / 1000., 0., 0.1);
	openAt = now;
	const auto target = open ? 1. : 0.;
	if (openShown < 0.) {
		openShown = target;
	}
	openShown += (target - openShown) * std::min(1., dt * 9.);
	if (std::abs(target - openShown) < 0.005) {
		openShown = target;
	}
	const auto shown = openShown * openShown * (3. - 2. * openShown);
	const auto at = Lyrics::Find(lyrics, position);
	const auto current = std::max(at.line, 0);
	const auto lines = int(lyrics.lines.size());

	p.save();
	auto clip = QPainterPath();
	clip.addRoundedRect(QRectF(cover), Px(18), Px(18));
	p.setClipPath(clip);
	// The shade: at the bottom when folded, over the whole when open.
	// Strong enough for the words on a white cover too.
	const auto shadeTop = cover.bottom() - Px(116) - (cover.height() - Px(116)) * shown;
	auto shade = QLinearGradient(0, shadeTop, 0, cover.bottom());
	shade.setColorAt(0., QColor(0, 0, 0, int(0xB0 * shown)));
	shade.setColorAt(std::max(0.01, 0.35 * (1. - shown)), QColor(0, 0, 0, 0xD0));
	shade.setColorAt(1., QColor(0, 0, 0, 0xEC));
	p.fillRect(QRect(cover.x(), int(shadeTop), cover.width(), cover.bottom() - int(shadeTop) + 1), shade);

	const auto side = Px(16);
	const auto bigFont = FontOf(st::semiboldFont, 15);
	const auto smallFont = FontOf(st::semiboldFont, 13);
	const auto step = Px(28);
	// The sung line slides to its place: folded near the bottom, open
	// a bit above the middle.
	const auto foldedY = cover.bottom() - Px(56);
	const auto openY = cover.y() + cover.height() * 0.42;
	const auto currentY = foldedY + (openY - foldedY) * shown;
	if (std::abs(scroll - current) > 3.) {
		scroll = current;
	} else {
		scroll += (current - scroll) * std::min(1., dt * 8.);
	}
	const auto dim = QColor(255, 255, 255, 0x70);
	const auto from = std::max(0, current - int(std::ceil(4 * shown)) - 1);
	const auto till = std::min(lines, current + 2 + int(std::ceil(5 * shown)));
	for (auto i = from; i < till; ++i) {
		const auto y = currentY + (i - scroll) * step;
		const auto distance = std::abs(i - scroll);
		// Folded: only the sung line and the next one.
		auto alpha = (i == current || i == current + 1)
			? 1.
			: shown;
		alpha *= std::clamp(1. - (distance - 1.) * 0.22, 0.25, 1.);
		// Open, the top stays for the fold button: no line under it.
		const auto topLimit = cover.y() + Px(8) + Px(40) * shown;
		if (y < topLimit || y > cover.bottom() - Px(14)) {
			continue;
		}
		p.setOpacity(alpha);
		const auto sung = (i == current) && (at.line >= 0);
		Lyrics::PaintLine(
			p,
			QRect(cover.x() + side, int(y) - step / 2, cover.width() - side * 2 - (i == current ? 0 : 0), step),
			lyrics.lines[i].text,
			sung ? at.lit : 0.,
			(i == current) ? bigFont : smallFont,
			(i < current) ? QColor(255, 255, 255, 0x90) : dim,
			Qt::white,
			true);
	}
	p.setOpacity(1.);

	// Open / fold: a small arrow at the top right of the words.
	// Folded: over the words at the right; open: in the top right
	// corner, above all the lines.
	const auto foldedButtonY = double(std::min(
		int(foldedY) - Px(44),
		cover.bottom() - Px(98)));
	const auto openButtonY = double(cover.y() + Px(12));
	const auto button = QRect(
		cover.right() - Px(38),
		int(foldedButtonY + (openButtonY - foldedButtonY) * shown),
		Px(26),
		Px(26));
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(255, 255, 255, button.contains(mouse) ? 0x40 : 0x26));
	p.drawEllipse(button);
	auto pen = QPen(Qt::white, Px(2));
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	const auto c = QPointF(button.center()) + QPointF(0.5, 0.5);
	const auto d = Px(4);
	const auto up = (open ? 1. : -1.);
	p.drawLine(c + QPointF(-d, -up * d * 0.5), c + QPointF(0, up * d * 0.5));
	p.drawLine(c + QPointF(0, up * d * 0.5), c + QPointF(d, -up * d * 0.5));
	// The karaoke on the whole screen.
	const auto karaoke = button.translated(-Px(32), 0);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(255, 255, 255, karaoke.contains(mouse) ? 0x40 : 0x26));
	p.drawEllipse(karaoke);
	PaintFullscreenIcon(p, karaoke, Qt::white);
	p.restore();
	hits.push_back({ karaoke, openKaraoke });
	const auto openPtr = &open;
	hits.push_back({ button, [=] {
		*openPtr = !*openPtr;
		auto settings = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat);
		settings.setValue(u"lyrics_open"_q, *openPtr);
		if (repaint) {
			repaint();
		}
	} });

	const auto current2 = std::max(Lyrics::Find(lyrics, position).line, 0);
	return (openShown != (open ? 1. : 0.))
		|| (std::abs(scroll - current2) > 0.01);
}

class MusicSide final : public Ui::RpWidget {
public:
	MusicSide(QWidget *parent, not_null<Main::Session*> session)
	: RpWidget(parent)
	, _session(session) {
		setMouseTracking(true);
		MusicCovers::Updates() | rpl::on_next([=] {
			update();
		}, lifetime());
		Lyrics::Updates() | rpl::on_next([=] {
			update();
		}, lifetime());
		session->data().savedMusic().changed() | rpl::on_next([=] {
			update();
		}, lifetime());
		Core::App().settings().playerRepeatModeValue(
		) | rpl::on_next([=] {
			update();
		}, lifetime());
		Cast::Changes() | rpl::on_next([=] {
			update();
		}, lifetime());
	}

	struct Now {
		FullMsgId id;
		DocumentData *document = nullptr;
		QString title;
		QString performer;
		bool playing = false;
		double progress = 0.;
		crl::time position = 0;
		crl::time length = 0;
		bool outside = false; // The music of the computer.
		bool pending = false; // Chosen, being found and loaded.
		bool remote = false; // The song of the device this one controls.
		bool locked = false; // A command to it is not confirmed yet.
		bool loading = false; // Linked, its first state is on its way.
		QImage cover;
	};

	void setHistory(std::vector<Track> history) {
		_history = std::move(history);
		update();
	}
	void setNow(Now now) {
		// The position comes many times a second: the panel is repainted
		// when the line moves by a pixel or the shown second changes, not
		// each time (that took the frames of the waves).
		const auto same = (now.id == _now.id)
			&& (now.document == _now.document)
			&& (now.title == _now.title)
			&& (now.performer == _now.performer)
			&& (now.playing == _now.playing)
			&& (now.outside == _now.outside)
			&& (now.pending == _now.pending)
			&& (now.remote == _now.remote)
			&& (now.locked == _now.locked)
			&& (now.loading == _now.loading)
			&& (now.length == _now.length)
			&& (now.cover.cacheKey() == _now.cover.cacheKey());
		if (now.pending != _now.pending) {
			if (now.pending) {
				_spin.start();
			} else {
				_spin.stop();
			}
		}
		const auto moved = (now.position / 1000 != _shownPosition / 1000)
			|| (std::abs(now.progress - _shownProgress) * width() >= 1.);
		_now = std::move(now);
		if (!same || moved) {
			_shownPosition = _now.position;
			_shownProgress = _now.progress;
			update();
		}
	}
	crl::time _shownPosition = -1000;
	double _shownProgress = -1.;
	// The loading mark turning while the chosen song is being found.
	Ui::Animations::Basic _spin = Ui::Animations::Basic([this] { update(); });

	Fn<void(std::vector<Track>, int)> play;
	Fn<void()> previous;
	Fn<void()> next;
	Fn<void()> close;
	Fn<void(int)> remove;
	Fn<void()> likeOutside;

protected:
	void seekTo(double progress) {
		if (_now.remote) {
			Cast::RemoteSeek(_session, progress);
			return;
		} else if (_now.outside) {
			SystemMusic::Seek(progress);
			return;
		}
		Media::Player::instance()->startSeeking(Type::Song);
		Media::Player::instance()->finishSeeking(Type::Song, progress);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(rect()), Px(14), Px(14));
		if (height() < Px(140)) {
			paintCompact(p);
			return;
		}

		const auto pad = Px(18);
		const auto inner = width() - pad * 2;
		// The height goes to the player first (its cover big), the list of
		// what was heard takes the rest; a low window shows the player only.
		const auto playerFull = inner + Px(190) + Px(32);
		const auto listMin = Px(56) + Px(56) * 2 + Px(10);
		auto playerHeight = std::min(
			playerFull,
			std::max(height() / 2, height() - listMin));
		const auto hideList = (playerHeight - Px(190) < Px(140));
		if (hideList) {
			playerHeight = std::min(playerFull, height() - Px(12));
		}
		const auto playerTop = height() - playerHeight;

		if (!hideList) {
			// "You listened".
			auto top = Px(16);
			p.setPen(st::windowBoldFg);
			p.setFont(FontOf(st::semiboldFont, 16));
			p.drawText(QRect(pad, top, inner, Px(28)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Вы слушали"_q));
			const auto listen = QRect(width() - pad - Px(86), top, Px(86), Px(28));
			if (!_history.empty()) {
				PaintPill(p, listen, QString(QChar(0x25B7)) + Window::Tr(u"  Слушать"_q), listen.contains(_mouse));
				_hits.push_back({ listen, [=] { if (play && !_history.empty()) play(_history, 0); } });
				p.setPen(st::windowSubTextFg);
				p.setFont(FontOf(st::normalFont, 12));
				p.drawText(
					QRect(pad, top, listen.x() - pad - Px(8), Px(28)),
					Qt::AlignRight | Qt::AlignVCenter,
					QString::number(_history.size()));
			}
			top += Px(40);
			const auto rowHeight = Px(56);
			// The whole list scrolls (the wheel, the touchpad) above the player.
			_listRect = QRect(0, top, width(), std::max(0, playerTop - Px(10) - top));
			_listScroll = std::clamp(
				_listScroll,
				0,
				std::max(0, int(_history.size()) * rowHeight - _listRect.height()));
			p.save();
			p.setClipRect(_listRect);
			top -= _listScroll;
			const auto nameFont = FontOf(st::semiboldFont, 13);
			const auto dimFont = FontOf(st::normalFont, 12);
			if (_history.empty()) {
				p.setPen(st::windowSubTextFg);
				p.setFont(FontOf(st::normalFont, 13));
				p.drawText(QRect(pad, top, inner, Px(40)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Здесь появятся песни, которые вы слушали"_q));
			}
			for (auto i = 0; i < int(_history.size()); ++i) {
				const auto &track = _history[i];
				const auto row = QRect(Px(8), top + i * rowHeight, width() - Px(16), rowHeight);
				if (row.bottom() < _listRect.y() || row.y() > _listRect.bottom()) {
					continue;
				}
				const auto playing = track.id && (track.id == _now.id);
				if (row.contains(_mouse) || playing) {
					p.setPen(Qt::NoPen);
					p.setBrush(row.contains(_mouse) ? st::windowBgOver : st::dialogsBgOver);
					p.drawRoundedRect(QRectF(row).adjusted(0, Px(2), 0, -Px(2)), Px(12), Px(12));
				}
				const auto cover = QRect(row.x() + Px(8), row.y() + Px(6), Px(44), Px(44));
				MusicCovers::Paint(p, cover, CoverOf(track), Px(10));
				const auto right = row.right() - Px(8);
				auto textRight = right - Px(38);
				p.setFont(dimFont);
				p.setPen(st::windowSubTextFg);
				if (track.duration > 0) {
					p.drawText(QRect(right - Px(36), row.y(), Px(36), row.height()), Qt::AlignRight | Qt::AlignVCenter, DurationText(track.duration));
				}
				if (!track.source.isEmpty()) {
					const auto tagWidth = QFontMetrics(FontOf(st::normalFont, 10)).horizontalAdvance(track.source) + Px(12);
					const auto tag = QRect(textRight - tagWidth, row.y() + (rowHeight - Px(18)) / 2, tagWidth, Px(18));
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowBgOver);
					p.drawRoundedRect(QRectF(tag), Px(9), Px(9));
					p.setPen(st::windowSubTextFg);
					p.setFont(FontOf(st::normalFont, 10));
					p.drawText(tag, Qt::AlignCenter, track.source);
					textRight = tag.x() - Px(6);
				}
				const auto textLeft = cover.right() + Px(12);
				const auto textWidth = textRight - textLeft;
				p.setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
				p.setFont(nameFont);
				p.drawText(QRect(textLeft, row.y() + Px(9), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(nameFont, track.title, textWidth));
				p.setPen(st::windowSubTextFg);
				p.setFont(dimFont);
				const auto meta = track.performer
					+ (track.playedAt ? (u" · "_q + ShortDate(track.playedAt)) : QString());
				p.drawText(QRect(textLeft, row.y() + Px(29), textWidth, Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Elided(dimFont, meta, textWidth));
				_hits.push_back({ row.intersected(_listRect), [=] { if (play) play(_history, i); } });
				if (row.contains(_mouse)) {
					// Remove from "You listened": a cross over the duration.
					const auto cross = QRect(right - Px(30), row.y() + (rowHeight - Px(28)) / 2, Px(28), Px(28));
					p.setPen(Qt::NoPen);
					p.setBrush(cross.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
					p.drawEllipse(cross);
					auto pen = QPen(st::windowBoldFg, Px(2));
					pen.setCapStyle(Qt::RoundCap);
					p.setPen(pen);
					const auto c = QPointF(cross.center()) + QPointF(0.5, 0.5);
					const auto d = Px(4);
					p.drawLine(c + QPointF(-d, -d), c + QPointF(d, d));
					p.drawLine(c + QPointF(-d, d), c + QPointF(d, -d));
					_hits.push_back({ cross, [=] { if (remove) remove(i); } });
				}
			}
			p.restore();
		} else {
			_listRect = QRect();
		}

		// The album player.
		const auto coverSize = std::min(inner, playerHeight - Px(190) - Px(32));
		const auto cover = QRect((width() - coverSize) / 2, playerTop, coverSize, coverSize);
		if (_now.loading) {
			MusicCovers::PaintSkeleton(p, cover, Px(18), this);
		} else if (_now.remote) {
			MusicCovers::PaintLoading(p, cover, _now.cover, Px(18), _now.performer + '|' + _now.title, this);
		} else if (_now.document || _now.outside || _now.pending) {
			MusicCovers::Paint(p, cover, (_now.outside || _now.pending || _now.remote) ? _now.cover : MusicCovers::Get(_now.document, _now.id), Px(18));
		} else {
			// Nothing plays: a plain card with a note, as in the TG Check app.
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(QRectF(cover), Px(18), Px(18));
			auto pen = QPen(st::windowSubTextFg, Px(3));
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto c = QPointF(cover.center());
			const auto u = cover.width() / 18.;
			p.drawEllipse(c + QPointF(-1.6 * u, 2.6 * u), 1.4 * u, 1.4 * u);
			p.drawLine(c + QPointF(-0.2 * u, 2.6 * u), c + QPointF(-0.2 * u, -3.4 * u));
			p.drawLine(c + QPointF(-0.2 * u, -3.4 * u), c + QPointF(2.2 * u, -2.4 * u));
			p.drawLine(c + QPointF(2.2 * u, -2.4 * u), c + QPointF(2.2 * u, -0.8 * u));
			p.drawLine(c + QPointF(2.2 * u, -0.8 * u), c + QPointF(-0.2 * u, -1.6 * u));
		}
		paintLyrics(p, cover);
		if (_lyricsRect.isEmpty()
			&& (_now.document || _now.outside || _now.remote)) {
			// No words: the karaoke button in the corner of the cover.
			const auto karaoke = QRect(
				cover.right() - Px(38),
				cover.y() + Px(12),
				Px(26),
				Px(26));
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, karaoke.contains(_mouse) ? 0x80 : 0x55));
			p.drawEllipse(karaoke);
			PaintFullscreenIcon(p, karaoke, Qt::white);
			_hits.push_back({ karaoke, [=] { OpenKaraoke(this); } });
		}
		auto y = cover.bottom() + Px(16);
		const auto titleFont = FontOf(st::semiboldFont, 16);
		p.setPen(st::windowBoldFg);
		p.setFont(titleFont);
		if (_now.loading) {
			MusicCovers::PaintSkeleton(p, QRect((width() - Px(180)) / 2, y + Px(5), Px(180), Px(14)), Px(7), this);
			MusicCovers::PaintSkeleton(p, QRect((width() - Px(110)) / 2, y + Px(29), Px(110), Px(11)), Px(5), this);
		}
		p.drawText(QRect(pad, y, inner, Px(24)), Qt::AlignCenter, Elided(titleFont, (_now.document || _now.outside || _now.pending || _now.remote) ? _now.title : Window::Tr(u"Ничего не играет"_q), inner));
		y += Px(24);
		if (_now.document || _now.outside || _now.pending || _now.remote) {
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 13));
			p.drawText(QRect(pad, y, inner, Px(20)), Qt::AlignCenter, Elided(FontOf(st::normalFont, 13), _now.performer, inner));
		}
		y += Px(30);
		_seek = QRect(pad, y, inner, Px(4));
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgRipple);
		p.drawRoundedRect(QRectF(_seek), Px(2), Px(2));
		p.setBrush(st::windowActiveTextFg);
		p.drawRoundedRect(QRectF(_seek.x(), _seek.y(), _seek.width() * _now.progress, _seek.height()), Px(2), Px(2));
		if (_now.length > 0) {
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 11));
			p.drawText(QRect(pad, y + Px(8), inner, Px(16)), Qt::AlignLeft, DurationText(_now.position));
			p.drawText(QRect(pad, y + Px(8), inner, Px(16)), Qt::AlignRight, DurationText(_now.length));
		}
		// Linked to another device: the line between the times.
		PaintCastLine(
			p,
			QRect(pad + Px(44), y + Px(7), inner - Px(88), Px(18)),
			_session,
			_mouse,
			_hits,
			style::al_center);
		_hits.push_back({ _seek.marginsAdded({ 0, Px(8), 0, Px(8) }), [=] {
			if (!_now.document && !_now.outside && !_now.remote) return;
			const auto progress = std::clamp((_mouse.x() - _seek.x()) / double(std::max(1, _seek.width())), 0., 1.);
			seekTo(progress);
		} });
		y += Px(36);

		// Repeat, previous, play, next, close - as in the TG Check app.
		const auto center = width() / 2;
		const auto playRect = QRect(center - Px(29), y, Px(58), Px(58));
		const auto prevRect = QRect(playRect.x() - Px(56), y + Px(9), Px(40), Px(40));
		const auto nextRect = QRect(playRect.right() + Px(16), y + Px(9), Px(40), Px(40));
		const auto loopRect = QRect(prevRect.x() - Px(48), y + Px(11), Px(36), Px(36));
		const auto likeRect = QRect(nextRect.right() + Px(12), y + Px(11), Px(36), Px(36));

		// The volume under the buttons: small, in the middle.
		PaintVolume(
			this,
			p,
			QRect(width() / 2 - (Px(20) + Px(6) + Px(96)) / 2, y + Px(68), Px(20), Px(20)),
			Px(96),
			_mouse,
			st::windowBoldFg->c,
			st::windowSubTextFg->c,
			st::windowBgRipple->c,
			_hits,
			[=] { return _mouse; },
			[=] { update(); });
		// Listen on another device: at the right of the volume row.
		PaintCastButton(
			p,
			QRect(width() - pad - Px(30), y + Px(63), Px(30), Px(30)),
			_session,
			_mouse,
			st::windowSubTextFg->c,
			st::windowBoldFg->c,
			_hits);

		// Waiting for the device it is cast to: the buttons dimmed.
		p.setOpacity(_now.locked ? 0.4 : 1.);
		p.setPen(Qt::NoPen);
		p.setBrush(playRect.contains(_mouse) ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawEllipse(playRect);
		p.setBrush(st::activeButtonFg);
		const auto c = QPointF(playRect.center()) + QPointF(0.5, 0.5);
		const auto u = Px(10);
		if (_now.pending) {
			// Loading: a turning arc until the song really plays.
			auto pen = QPen(st::activeButtonFg, Px(3));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto turn = int((crl::now() % 1000) * 360 / 1000);
			const auto arc = QRectF(c.x() - u, c.y() - u, 2 * u, 2 * u);
			p.drawArc(arc, -turn * 16, 270 * 16);
			p.setPen(Qt::NoPen);
		} else if (_now.playing) {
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
		_hits.push_back({ playRect, [=] {
			if (_now.remote) {
				Cast::RemoteTogglePlay(_session);
			} else if (_now.outside) {
				SystemMusic::TogglePlayPause();
			} else {
				Media::Player::instance()->playPause(Type::Song);
			}
		} });
		const auto skip = [&](QRect rect, bool forward) {
			p.setBrush(rect.contains(_mouse) ? st::windowBoldFg : st::windowSubTextFg);
			const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
			const auto u = Px(7);
			const auto dir = forward ? 1. : -1.;
			auto path = QPainterPath();
			path.moveTo(c + QPointF(-u * 0.8 * dir, -u));
			path.lineTo(c + QPointF(u * 0.6 * dir, 0));
			path.lineTo(c + QPointF(-u * 0.8 * dir, u));
			path.closeSubpath();
			p.drawPath(path);
			p.drawRect(QRectF(c.x() + (forward ? u * 0.6 : -u * 0.9), c.y() - u, u * 0.3, 2 * u));
		};
		skip(prevRect, false);
		skip(nextRect, true);
		_hits.push_back({ prevRect, [=] { if (_now.remote) Cast::RemotePrevious(_session); else if (_now.outside) SystemMusic::Previous(); else if (previous) previous(); } });
		_hits.push_back({ nextRect, [=] { if (_now.remote) Cast::RemoteNext(_session); else if (_now.outside) SystemMusic::Next(); else if (next) next(); } });
		p.setOpacity(1.);

		const auto looping = (Core::App().settings().playerRepeatMode() == Media::RepeatMode::One);
		const auto &loopIcon = looping
			? st::mediaPlayerRepeatOneIcon
			: (loopRect.contains(_mouse) ? st::mediaPlayerRepeatDisabledIconOver : st::mediaPlayerRepeatDisabledIcon);
		loopIcon.paint(p, loopRect.x() + (loopRect.width() - loopIcon.width()) / 2, loopRect.y() + (loopRect.height() - loopIcon.height()) / 2, width());
		_hits.push_back({ loopRect, [=] {
			auto &settings = Core::App().settings();
			settings.setPlayerRepeatMode((settings.playerRepeatMode() == Media::RepeatMode::One) ? Media::RepeatMode::None : Media::RepeatMode::One);
			Core::App().saveSettingsDelayed();
		} });

		// The heart: the song goes to the profile music ("Любимые").
		if (_now.document || _now.outside || _now.remote) {
			const auto liked = _now.remote
				? Cast::Remote(_session).liked
				: _now.outside
				? OutsideLiked(_session)
				: _session->data().savedMusic().has(_now.document);
			const auto hc = QPointF(likeRect.center()) + QPointF(0.5, 1.);
			const auto s = Px(1) * 1.0;
			auto heart = QPainterPath();
			heart.moveTo(hc + QPointF(0, 7 * s));
			heart.cubicTo(hc + QPointF(-10 * s, 0), hc + QPointF(-8 * s, -10 * s), hc + QPointF(0, -5 * s));
			heart.cubicTo(hc + QPointF(8 * s, -10 * s), hc + QPointF(10 * s, 0), hc + QPointF(0, 7 * s));
			const auto red = QColor(0xFF, 0x4D, 0x6A);
			auto pen = QPen(liked ? red : (likeRect.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c), 1.8 * s);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(liked ? QBrush(red) : QBrush(Qt::NoBrush));
			p.drawPath(heart);
			_hits.push_back({ likeRect, [=] {
				if (_now.remote) {
					Cast::RemoteLike(
						_session,
						!Cast::Remote(_session).liked);
					return;
				} else if (_now.outside) {
					if (likeOutside) {
						likeOutside();
					}
					return;
				}
				auto &saved = _session->data().savedMusic();
				if (saved.has(_now.document)) {
					saved.remove(_now.document);
				} else {
					saved.save(_now.document, Data::FileOrigin(_now.id));
				}
			} });
		}
	}

	// A narrow page: the player as a bar under the songs (the column at the
	// right has no place), the same buttons in a row.
	void paintCompact(QPainter &p) {
		const auto has = _now.document || _now.outside || _now.pending || _now.remote;
		const auto pad = Px(14);
		const auto coverSize = height() - pad * 2;
		const auto cover = QRect(pad, pad, coverSize, coverSize);
		if (_now.loading) {
			MusicCovers::PaintSkeleton(p, cover, Px(10), this);
		} else if (has) {
			MusicCovers::Paint(p, cover, (_now.outside || _now.pending || _now.remote) ? _now.cover : MusicCovers::Get(_now.document, _now.id), Px(10));
		} else {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(QRectF(cover), Px(10), Px(10));
		}

		// The buttons at the right: repeat, previous, play, next, heart.
		const auto cy = height() / 2;
		const auto right = width() - pad;
		const auto likeRect = QRect(right - Px(36), cy - Px(18), Px(36), Px(36));
		const auto nextRect = QRect(likeRect.x() - Px(44), cy - Px(20), Px(40), Px(40));
		const auto playRect = QRect(nextRect.x() - Px(56), cy - Px(26), Px(52), Px(52));
		const auto prevRect = QRect(playRect.x() - Px(44), cy - Px(20), Px(40), Px(40));
		const auto loopRect = QRect(prevRect.x() - Px(40), cy - Px(18), Px(36), Px(36));
		const auto castRect = QRect(loopRect.x() - Px(36), cy - Px(16), Px(32), Px(32));
		PaintCastButton(
			p,
			castRect,
			_session,
			_mouse,
			st::windowSubTextFg->c,
			st::windowBoldFg->c,
			_hits);

		// The name and the seek line between the cover and the buttons.
		const auto textLeft = cover.right() + Px(14);
		const auto textWidth = std::max(castRect.x() - Px(12) - textLeft, Px(40));
		const auto titleFont = FontOf(st::semiboldFont, 14);
		p.setPen(st::windowBoldFg);
		p.setFont(titleFont);
		p.drawText(QRect(textLeft, pad, textWidth, Px(20)), Qt::AlignLeft | Qt::AlignVCenter, Elided(titleFont, has ? _now.title : Window::Tr(u"Ничего не играет"_q), textWidth));
		if (PaintCastLine(
				p,
				QRect(textLeft, pad + Px(20), textWidth, Px(18)),
				_session,
				_mouse,
				_hits,
				style::al_left)) {
		} else if (has) {
			const auto subFont = FontOf(st::normalFont, 12);
			p.setPen(st::windowSubTextFg);
			p.setFont(subFont);
			p.drawText(QRect(textLeft, pad + Px(20), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(subFont, _now.performer, textWidth));
		}
		_seek = QRect(textLeft, height() - pad - Px(8), textWidth, Px(4));
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgRipple);
		p.drawRoundedRect(QRectF(_seek), Px(2), Px(2));
		p.setBrush(st::windowActiveTextFg);
		p.drawRoundedRect(QRectF(_seek.x(), _seek.y(), _seek.width() * _now.progress, _seek.height()), Px(2), Px(2));
		_hits.push_back({ _seek.marginsAdded({ 0, Px(8), 0, Px(8) }), [=] {
			if (!_now.document && !_now.outside && !_now.remote) return;
			const auto progress = std::clamp((_mouse.x() - _seek.x()) / double(std::max(1, _seek.width())), 0., 1.);
			seekTo(progress);
		} });

		// Waiting for the device it is cast to: the buttons dimmed.
		p.setOpacity(_now.locked ? 0.4 : 1.);
		p.setPen(Qt::NoPen);
		p.setBrush(playRect.contains(_mouse) ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawEllipse(playRect);
		p.setBrush(st::activeButtonFg);
		{
			const auto c = QPointF(playRect.center()) + QPointF(0.5, 0.5);
			const auto u = Px(9);
			if (_now.playing) {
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
		_hits.push_back({ playRect, [=] {
			if (_now.remote) {
				Cast::RemoteTogglePlay(_session);
			} else if (_now.outside) {
				SystemMusic::TogglePlayPause();
			} else {
				Media::Player::instance()->playPause(Type::Song);
			}
		} });
		const auto skip = [&](QRect rect, bool forward) {
			p.setBrush(rect.contains(_mouse) ? st::windowBoldFg : st::windowSubTextFg);
			const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
			const auto u = Px(7);
			const auto dir = forward ? 1. : -1.;
			auto path = QPainterPath();
			path.moveTo(c + QPointF(-u * 0.8 * dir, -u));
			path.lineTo(c + QPointF(u * 0.6 * dir, 0));
			path.lineTo(c + QPointF(-u * 0.8 * dir, u));
			path.closeSubpath();
			p.drawPath(path);
			p.drawRect(QRectF(c.x() + (forward ? u * 0.6 : -u * 0.9), c.y() - u, u * 0.3, 2 * u));
		};
		skip(prevRect, false);
		skip(nextRect, true);
		_hits.push_back({ prevRect, [=] { if (_now.remote) Cast::RemotePrevious(_session); else if (_now.outside) SystemMusic::Previous(); else if (previous) previous(); } });
		_hits.push_back({ nextRect, [=] { if (_now.remote) Cast::RemoteNext(_session); else if (_now.outside) SystemMusic::Next(); else if (next) next(); } });
		p.setOpacity(1.);

		const auto looping = (Core::App().settings().playerRepeatMode() == Media::RepeatMode::One);
		const auto &loopIcon = looping
			? st::mediaPlayerRepeatOneIcon
			: (loopRect.contains(_mouse) ? st::mediaPlayerRepeatDisabledIconOver : st::mediaPlayerRepeatDisabledIcon);
		loopIcon.paint(p, loopRect.x() + (loopRect.width() - loopIcon.width()) / 2, loopRect.y() + (loopRect.height() - loopIcon.height()) / 2, width());
		_hits.push_back({ loopRect, [=] {
			auto &settings = Core::App().settings();
			settings.setPlayerRepeatMode((settings.playerRepeatMode() == Media::RepeatMode::One) ? Media::RepeatMode::None : Media::RepeatMode::One);
			Core::App().saveSettingsDelayed();
		} });

		if (_now.document || _now.outside || _now.remote) {
			const auto liked = _now.remote
				? Cast::Remote(_session).liked
				: _now.outside
				? OutsideLiked(_session)
				: _session->data().savedMusic().has(_now.document);
			const auto hc = QPointF(likeRect.center()) + QPointF(0.5, 1.);
			const auto s = Px(1) * 1.0;
			auto heart = QPainterPath();
			heart.moveTo(hc + QPointF(0, 7 * s));
			heart.cubicTo(hc + QPointF(-10 * s, 0), hc + QPointF(-8 * s, -10 * s), hc + QPointF(0, -5 * s));
			heart.cubicTo(hc + QPointF(8 * s, -10 * s), hc + QPointF(10 * s, 0), hc + QPointF(0, 7 * s));
			const auto red = QColor(0xFF, 0x4D, 0x6A);
			auto pen = QPen(liked ? red : (likeRect.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c), 1.8 * s);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(liked ? QBrush(red) : QBrush(Qt::NoBrush));
			p.drawPath(heart);
			_hits.push_back({ likeRect, [=] {
				if (_now.remote) {
					Cast::RemoteLike(
						_session,
						!Cast::Remote(_session).liked);
					return;
				} else if (_now.outside) {
					if (likeOutside) {
						likeOutside();
					}
					return;
				}
				auto &saved = _session->data().savedMusic();
				if (saved.has(_now.document)) {
					saved.remove(_now.document);
				} else {
					saved.save(_now.document, Data::FileOrigin(_now.id));
				}
			} });
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		auto over = false;
		for (const auto &hit : _hits) {
			if (hit.rect.contains(_mouse)) {
				over = true;
				break;
			}
		}
		setCursor(over ? style::cur_pointer : style::cur_default);
		update();
	}

	void wheelEvent(QWheelEvent *e) override {
		if (!_listRect.contains(e->position().toPoint())) {
			return;
		}
		const auto pixel = e->pixelDelta();
		const auto dy = pixel.isNull() ? (e->angleDelta().y() / 3) : pixel.y();
		_listScroll = std::max(0, _listScroll - dy);
		update();
	}

	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(e->pos())) {
				if (const auto callback = _hits[i].callback) {
					callback();
				}
				break;
			}
		}
	}

private:
	// The position for the lyrics, running on smoothly between the updates
	// of the player.
	[[nodiscard]] crl::time lyricsPosition() {
		const auto now = crl::now();
		if (_now.position != _lyricsSeen) {
			_lyricsSeen = _now.position;
			_lyricsSeenAt = now;
		}
		auto wanted = double(_now.position);
		if (_now.playing) {
			wanted += std::min(now - _lyricsSeenAt, crl::time(1500));
		}
		const auto dt = std::clamp((now - _lyricsStepAt) / 1000., 0., 0.1);
		_lyricsStepAt = now;
		if (std::abs(wanted - _lyricsShown) > 400.) {
			_lyricsShown = wanted;
		} else {
			_lyricsShown += (wanted - _lyricsShown) * std::min(1., dt * 10.);
		}
		return crl::time(std::round(_lyricsShown));
	}

	// The words of the song on the lower part of the cover: the sung line
	// lit letter by letter and the next one; opened, over the whole cover
	// the lines around, scrolling on.
	void paintLyrics(QPainter &p, QRect cover) {
		_lyricsRect = QRect();
		const auto lyrics = (_now.pending || _now.title.isEmpty())
			? nullptr
			: Lyrics::Get(_now.performer, _now.title, _now.length);
		if (!lyrics || cover.height() < Px(120)) {
			_lyricsFrames.stop();
			return;
		}
		const auto settling = PaintCoverLyrics(
			p,
			cover,
			*lyrics,
			lyricsPosition(),
			_lyricsOpen,
			_lyricsOpenShown,
			_lyricsOpenAt,
			_lyricsScroll,
			_mouse,
			_hits,
			[=] { OpenKaraoke(this); },
			[=] { update(); });
		_lyricsRect = cover;
		if (_now.playing || settling) {
			if (!_lyricsFrames.animating()) {
				_lyricsFrames.start();
			}
		} else {
			_lyricsFrames.stop();
		}
	}

	const not_null<Main::Session*> _session;
	QRect _listRect;
	int _listScroll = 0;
	std::vector<Track> _history;
	Now _now;
	QRect _lyricsRect;
	bool _lyricsOpen = QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat).value(u"lyrics_open"_q, false).toBool();
	double _lyricsOpenShown = -1.;
	crl::time _lyricsOpenAt = 0;
	double _lyricsScroll = 0.;
	crl::time _lyricsSeen = -1;
	crl::time _lyricsSeenAt = 0;
	crl::time _lyricsStepAt = 0;
	double _lyricsShown = 0.;
	Ui::Animations::Basic _lyricsFrames = Ui::Animations::Basic([this] {
		if (!_lyricsRect.isEmpty()) {
			update(_lyricsRect);
		}
	});
	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);
	QRect _seek;

};

class MusicPage final : public Ui::RpWidget {
public:
	[[nodiscard]] uint64 sessionUserId() const {
		return _session->userId().bare;
	}
	// The page goes with its account on a switch: "For you" and what it
	// was made from are saved now, not 2 s later (the page of the next
	// account read the old ones and built "For you" again).
	~MusicPage() {
		if (_cacheLoaded && _saveCacheTimer.isActive()) {
			saveCache();
		}
	}
	MusicPage(QWidget *parent, not_null<SessionController*> controller)
	: RpWidget(parent)
	, _controller(controller)
	, _session(&controller->session())
	, _search(
		this,
		st::dialogsFilter,
		rpl::single(Window::Tr(u"Исполнитель, песня…"_q)))
	, _scroll(this)
	, _home(_scroll->setOwnedWidget(object_ptr<MusicHome>(_scroll.data())))
	, _side(this, _session)
	, _searchTimer([=] { runSearch(); }) {
		setObjectName(MusicPageObjectName());
		setMouseTracking(true);
		loadHistory();
		loadChart();
		// Nothing waits forever: no answer in this time is said in words.
		base::call_delayed(EmptyLook() ? 10 : 25000, this, [=] {
			updateHome([](MusicHome::Data &data) {
				data.chartLoading = false;
				data.playlistsLoading = false;
				data.chatsLoading = false;
				data.favoritesLoading = false;
				data.mixesLoading = false;
			});
		});
		_search->changes() | rpl::on_next([=] {
			_searchTimer.callOnce(kSearchDelay);
		}, lifetime());
		_home->play = [=](std::vector<Track> tracks, int index) {
			playList(std::move(tracks), index);
		};
		_home->playAlone = [=](Track track) {
			playSearchResult(std::move(track));
		};
		PendingChanges().events() | rpl::on_next([=] {
			_home->update();
		}, lifetime());
		_home->openPlaylist = [=](Playlist playlist) {
			openPlaylist(std::move(playlist));
		};
		_home->removePlaylist = [=](Playlist playlist) {
			if (playlist.link.startsWith(HeardPrefix())) {
				SystemMusic::RemoveHeard(playlist.link.mid(HeardPrefix().size()));
			}
			_imported.erase(ranges::remove_if(_imported, [&](const Playlist &p) {
				return (p.link == playlist.link) && (p.title == playlist.title);
			}), end(_imported));
			saveImported();
			publishMixes();
			_home->closePlaylist();
		};
		_home->removeTrack = [=](Track track) {
			removeFromOpened(track);
		};
		_home->addToPlaylist = [=](Playlist playlist) {
			showAddTrackBox(std::move(playlist));
		};
		_home->closePlaylist = [=] {
			switchSection(-1, [&] {
				updateHome([](MusicHome::Data &data) {
					data.opened = std::nullopt;
				});
				setPlaylistMode(false);
			});
		};
		_side->play = _home->play;
		_side->previous = [=] { playPrevious(); };
		_side->likeOutside = [=] { toggleOutsideLike(); };
		_side->next = [=] { playNext(); };
		_side->remove = [=](int index) {
			if (index >= 0 && index < int(_history.size())) {
				_history.erase(begin(_history) + index);
				saveHistory();
				_side->setHistory(_history);
			}
		};
		_home->scrollBy = [=](int delta) {
			_scroll->scrollToY(_scroll->scrollTop() + delta);
		};
		_scroll->scrollTopValue() | rpl::on_next([=](int top) {
			_home->setScrollTop(top);
		}, lifetime());
		loadImported();
		loadHeard();
		SystemMusic::HeardChanges() | rpl::on_next([=] {
			loadHeard();
			publishMixes();
		}, lifetime());
		loadCache();
		setupPlayer();
		setupFavorites();
		requestChatsMusic();
		if (Shelves().playlistsKnown) {
			// Picked while another account was shown: kept as they are,
			// new songs listened pick them again.
			loadPickedPlaylists();
		} else {
			Shelves().playlistsKnown = true;
			requestPlaylists();
		}
		requestForYou();
		rebuildMixes();
		_side->setHistory(_history);
		base::call_delayed(1500, this, [=] {
			warmUp();
			prefetchPlaylists();
		});
	}

	// For the side player in chats: the same "For you", mixes and favorites.
	[[nodiscard]] const MusicHome::Data &homeData() const {
		return _home->data();
	}
	// The data as it is about to be shown (a change may wait for its
	// covers): the logic reads this one.
	[[nodiscard]] const MusicHome::Data &currentHome() const {
		return _homePending ? *_homePending : _home->data();
	}
	// v1.6: no "For you" being made or swapped in now (the list is final).
	// A build stuck for 30 s (no step since) counts as done; the time
	// runs from its last step, not its start: a quiet rebuild starts 10 s
	// late and swaps tile by tile, it took over 30 s (three "fy" in 8 s).
	[[nodiscard]] bool castForYouSettled() const {
		return !_castSwapping
			&& ((_forYouBuilt == _forYouGeneration)
				|| (crl::now() - _forYouStarted > 30000));
	}
	[[nodiscard]] rpl::producer<> homeUpdates() const {
		return _homeUpdates.events();
	}
	// For the attach box: what was listened to, the same search.
	[[nodiscard]] const std::vector<Track> &heardTracks() const {
		return _history;
	}
	[[nodiscard]] static bool Matches(
			const Track &track,
			const QString &query) {
		return MatchesQuery(track, query);
	}
	[[nodiscard]] static std::vector<Track> Mixed(
			const std::vector<std::pair<int, std::vector<Track>>> &answers,
			const std::vector<Track> &history) {
		return Interleave(answers, history);
	}
	void findTrack(
			const Track &track,
			Fn<void(std::optional<Track>)> done) {
		resolveTrack(track, std::move(done), 12);
	}
	void playTracks(std::vector<Track> tracks, int index) {
		playList(std::move(tracks), index);
	}
	void toggleOutsideLike() {
		const auto now = SystemMusic::Current();
		if (!now.valid()) {
			return;
		}
		const auto key = now.key;
		auto &saved = _session->data().savedMusic();
		const auto i = OutsideLikes().find(key);
		if (i != end(OutsideLikes()) && saved.has(i->second)) {
			saved.remove(i->second);
			return;
		}
		auto track = Track();
		track.title = now.title;
		track.performer = now.performer;
		track.duration = now.duration;
		_controller->showToast(Window::Tr(u"Ищем песню в Telegram…"_q));
		resolveTrack(track, crl::guard(this, [=](std::optional<Track> found) {
			if (!found || !found->document) {
				_controller->showToast(Window::Tr(u"«%1» не нашлась в Telegram"_q).arg(now.title));
				return;
			}
			OutsideLikes()[key] = found->document;
			_session->data().savedMusic().save(
				found->document,
				Data::FileOrigin(found->id));
			_controller->showToast(Window::Tr(u"«%1» добавлена в вашу музыку"_q).arg(now.title));
		}));
	}

	void playNextTrack() {
		playNext();
	}

	// The songs after the playing one (the queue of the wide top bar).
	[[nodiscard]] std::vector<Track> queuedAhead(int count) const {
		auto result = std::vector<Track>();
		if (!_queueActive || _queueIndex < 0) {
			return result;
		}
		for (auto i = _queueIndex + 1;
			i < int(_queue.size()) && int(result.size()) < count;
			++i) {
			result.push_back(_queue[i]);
		}
		return result;
	}
	void playAhead(int skip) {
		const auto index = _queueIndex + skip;
		if (_queueActive && index > _queueIndex && index < int(_queue.size())) {
			playQueue(index);
		}
	}

	// The song after the playing one in our queue ("Далее" of the player).
	[[nodiscard]] std::optional<Track> nextQueued() const {
		if (_queueActive
			&& _queueIndex >= 0
			&& _queueIndex + 1 < int(_queue.size())) {
			return _queue[_queueIndex + 1];
		}
		return std::nullopt;
	}

	// Shuffle: the songs after the playing one go in a random order (and
	// Telegram's own playlists too); off, the order of the list is back.
	[[nodiscard]] static bool Shuffled() {
		return Core::App().settings().playerOrderMode()
			== Media::OrderMode::Shuffle;
	}
	void setShuffled(bool value) {
		Core::App().settings().setPlayerOrderMode(value
			? Media::OrderMode::Shuffle
			: Media::OrderMode::Default);
		Core::App().saveSettingsDelayed();
		if (_queueIndex < 0 || _queueIndex >= int(_queue.size())) {
			return;
		}
		if (value) {
			_unshuffled = _queue;
			std::shuffle(
				begin(_queue) + _queueIndex + 1,
				end(_queue),
				*QRandomGenerator::global());
		} else if (!_unshuffled.empty()) {
			const auto &now = _queue[_queueIndex];
			const auto i = ranges::find_if(_unshuffled, [&](const Track &t) {
				return (t.id == now.id)
					&& (t.title == now.title)
					&& (t.performer == now.performer);
			});
			if (i != end(_unshuffled)) {
				_queueIndex = int(i - begin(_unshuffled));
				_queue = base::take(_unshuffled);
			}
		}
		CastQueueChanged().fire({});
	}
	void reshuffleChatSongs() {
		updateHome([&](MusicHome::Data &data) {
			data.chatSongs = ShuffledLimitingRuns(std::move(data.chatSongs));
		});
	}
	// A found song plays alone, then the recommendations ("For you") go
	// on, not the other found songs.
	void playSearchResult(Track track) {
		// The search closes once a song is chosen from it.
		if (!_search->getLastText().isEmpty()) {
			_search->clear();
		}
		runSearchFor(QString());
		auto queue = std::vector<Track>{ track };
		for (const auto &next : currentHome().forYou) {
			if (!SameEntry(next, track)) {
				queue.push_back(next);
			}
		}
		playList(std::move(queue), 0);
	}

	// The same search as the page's, for the side player.
	void searchFor(const QString &query) {
		runSearchFor(query);
	}
	void playPreviousTrack() {
		playPrevious();
	}

	// The cast to another device: the queue as plain songs.
	[[nodiscard]] std::vector<MusicCastSong> castForYou() const {
		auto result = std::vector<MusicCastSong>();
		// The list as it will be (not a half-done swap on the screen).
		const auto &data = currentHome();
		const auto &list = !data.forYou.empty()
			? data.forYou
			: !data.chatSongs.empty()
			? data.chatSongs
			: data.chart;
		for (const auto &track : list) {
			if (result.size() == 4) {
				break;
			}
			result.push_back(MusicCastSong{
				.id = track.id,
				.performer = track.performer,
				.title = track.title,
				.duration = int(track.duration / 1000),
			});
		}
		return result;
	}
	// The last queue even when it is not playing now (cast from here).
	bool castLastQueue(std::vector<MusicCastSong> *queue, int *index) const {
		if (_queue.empty()) {
			return false;
		}
		for (const auto &track : _queue) {
			queue->push_back(MusicCastSong{
				.id = track.id,
				.performer = track.performer,
				.title = track.title,
				.duration = int(track.duration / 1000),
			});
		}
		*index = std::clamp(_queueIndex, 0, int(_queue.size()) - 1);
		return true;
	}
	void castRecord(Track track) {
		recordHistory(std::move(track));
	}
	// v1.4: "For you" of the controlling device, swapped in as the own
	// picks are: tile by tile, each once its cover is ready (3 s at most),
	// only the tiles that differ. It stays after the link.
	void castAdoptForYou(std::vector<Track> tracks) {
		const auto generation = ++_forYouGeneration;
		_forYouBuilt = generation; // Not made here: nothing being built.
		_castSwapping = true;
		castSwapForYou(generation, std::move(tracks), 0, crl::now());
	}
	void castSwapForYou(
			int generation,
			std::vector<Track> tracks,
			int slot,
			crl::time since) {
		if (generation != _forYouGeneration) {
			return;
		}
		const auto &current = currentHome().forYou;
		while (slot < int(tracks.size())
			&& slot < int(current.size())
			&& SameEntry(current[slot], tracks[slot])) {
			++slot;
		}
		if (slot >= int(tracks.size())) {
			if (int(current.size()) > int(tracks.size())) {
				updateHome([&](MusicHome::Data &data) {
					data.forYou.resize(tracks.size());
				});
			}
			_castSwapping = false;
			return;
		}
		const auto &track = tracks[slot];
		if (CoverOf(track).isNull() && crl::now() - since < 3000) {
			// The cover is being loaded (not on the paint of the tiles).
			base::call_delayed(200, this, [=] {
				castSwapForYou(generation, tracks, slot, since);
			});
			return;
		}
		updateHome([&](MusicHome::Data &data) {
			auto &items = data.forYou;
			if (slot < int(items.size())) {
				items[slot] = track;
			} else {
				items.push_back(track);
			}
			data.forYouLoading = false;
		});
		base::call_delayed(250, this, [=] {
			castSwapForYou(generation, tracks, slot + 1, crl::now());
		});
	}
	bool castQueue(std::vector<MusicCastSong> *queue, int *index) const {
		if (!_queueActive
			|| _queueIndex < 0
			|| _queueIndex >= int(_queue.size())) {
			return false;
		}
		for (const auto &track : _queue) {
			queue->push_back(MusicCastSong{
				.id = track.id,
				.performer = track.performer,
				.title = track.title,
				.duration = int(track.duration / 1000),
			});
		}
		*index = _queueIndex;
		return true;
	}
	// A queue from another device: played as it is (no shuffle), from the
	// position, paused when it was paused there.
	void castPlay(
			std::vector<Track> tracks,
			int index,
			crl::time position,
			bool play,
			bool beforeIsHistory) {
		if (tracks.empty()) {
			return;
		}
		index = std::clamp(index, 0, int(tracks.size()) - 1);
		if (!beforeIsHistory) {
			orderWithHistory(tracks, index);
		}
		_unshuffled.clear();
		_queue = std::move(tracks);
		_retriedIndex = -1;
		_resumeProgress = 0.;
		_castIndex = index;
		_castSeek = std::max(position, crl::time(0));
		_castPause = !play;
		CastQueueChanged().fire({});
		playQueue(index);
	}
	void castJump(int index) {
		if (index >= 0 && index < int(_queue.size())) {
			_castSeek = 0;
			_castPause = false;
			playQueue(index);
		}
	}
	// The music went to the remote ("Забрать сюда"): here it stops, and a
	// song still being found or loaded does not start later.
	void castStop() {
		++_startGeneration;
		_queueActive = false;
		_songWaitsVoice = false;
		_nextAfterVoice = std::nullopt;
		_resumeProgress = 0.;
		_castSeek = 0;
		_castPause = false;
		_castIndex = -1;
		_afterOnline = nullptr;
		_onlineTimer.cancel();
		_stallPosition = -1;
		_stallSince = 0;
		if (PendingData()) {
			SetPending(std::nullopt);
		}
		Media::Player::instance()->pause(Type::Song);
	}

	// Play from the remote: the paused song goes on, a stopped queue
	// starts again from its song.
	void castResume() {
		const auto player = Media::Player::instance();
		const auto state = player->getState(Type::Song);
		if (state.id && !Media::Player::IsStoppedOrStopping(state.state)) {
			if (state.id.audio() == _expectedDocument
				&& _queueIndex >= 0
				&& _queueIndex < int(_queue.size())) {
				// Our song after a stop: the queue goes on after it.
				_queueActive = true;
			}
			player->play(Type::Song);
		} else if (_queueIndex >= 0 && _queueIndex < int(_queue.size())) {
			playQueue(_queueIndex);
		} else if (state.id) {
			player->play(state.id);
		}
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		const auto sideWidth = (width() >= Px(1000)) ? Px(350) : 0;
		const auto gap = Px(14);
		const auto mainWidth = width() - (sideWidth ? (sideWidth + gap) : 0);
		// Narrow: the player is a bar under the songs, not a column.
		const auto barHeight = sideWidth ? 0 : Px(84);
		const auto mainHeight = height() - (barHeight ? (barHeight + gap) : 0);
		_mainRect = QRect(0, 0, mainWidth, mainHeight);
		_side->setVisible(true);
		if (sideWidth) {
			_side->setGeometry(mainWidth + gap, 0, sideWidth, height());
		} else {
			_side->setGeometry(0, height() - barHeight, width(), barHeight);
		}
		if (_playlistMode) {
			// The opened playlist takes the whole card.
			_search->hide();
			_scroll->setGeometry(0, 0, mainWidth, mainHeight);
			_home->resizeToWidth(mainWidth);
			_addRect = _refreshRect = QRect();
			return;
		}
		_search->show();
		const auto pad = Px(30);
		const auto contentWidth = mainWidth - pad * 2;
		const auto addWidth = Px(184);
		_addRect = QRect(mainWidth - pad - addWidth, Px(84), addWidth, Px(44));
		_refreshRect = QRect(mainWidth - pad - Px(28), Px(26), Px(28), Px(28));
		// The same rounded search field as above the chats list.
		_search->resizeToWidth(std::min(Px(600), contentWidth - addWidth - Px(20)));
		_search->moveToLeft(pad, Px(84) + (Px(44) - _search->height()) / 2);
		const auto top = Px(84) + Px(44) + Px(24);
		// The scroll bar in the right margin of the card, not over the
		// right column of the songs.
		_scroll->setGeometry(
			pad,
			top,
			contentWidth + pad - Px(8),
			mainHeight - top - Px(12));
		_home->resizeToWidth(contentWidth);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		// Cards on the darker background: the main part and the right column.
		p.fillRect(e->rect(), CardsOuterColor());
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(_mainRect), Px(14), Px(14));
		if (_playlistMode) {
			return;
		}

		const auto pad = Px(30);
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 28));
		p.drawText(QRect(pad, Px(18), width(), Px(38)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Музыка"_q));
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 12));
		p.drawText(QRect(pad, Px(56), width(), Px(18)), Qt::AlignLeft | Qt::AlignVCenter,
			Window::Tr(u"Песни из Telegram — подбор по тому, что вы слушаете"_q));

		// The refresh icon: a circle arrow.
		{
			auto pen = QPen(_over == 2 ? st::windowBoldFg->c : st::windowSubTextFg->c, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto r = QRectF(_refreshRect).marginsRemoved(QMarginsF(Px(6), Px(6), Px(6), Px(6)));
			p.drawArc(r, 60 * 16, 300 * 16);
			const auto tip = QPointF(r.center().x() + r.width() / 4., r.top() + Px(1));
			p.drawLine(tip, tip + QPointF(-Px(4), -Px(3)));
			p.drawLine(tip, tip + QPointF(-Px(3), Px(4)));
		}

		// "+ Добавить плейлист".
		p.setPen(Qt::NoPen);
		p.setBrush(_over == 1 ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawRoundedRect(QRectF(_addRect), Px(10), Px(10));
		p.setPen(st::activeButtonFg);
		p.setFont(FontOf(st::semiboldFont, 13));
		p.drawText(_addRect, Qt::AlignCenter, Window::Tr(u"+  Добавить плейлист"_q));
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = _addRect.contains(e->pos())
			? 1
			: _refreshRect.contains(e->pos())
			? 2
			: 0;
		if (over != _over) {
			_over = over;
			setCursor(over ? style::cur_pointer : style::cur_default);
			update(_addRect);
			update(_refreshRect);
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (_addRect.contains(e->pos())) {
			showImportBox();
		} else if (_refreshRect.contains(e->pos())) {
			requestForYou(true, true);
			requestPlaylists(true);
			requestChatsMusic();
			rebuildMixes();
		}
	}

private:
	// The songs taken out of the playlists and the mixes by the user: not
	// shown there again (the lists come again from Deezer and the chats).
	[[nodiscard]] static QString RemovedFile() {
		return cWorkingDir() + u"tdata/tgcheck_removed_tracks.json"_q;
	}

	[[nodiscard]] static QString PlaylistKey(const Playlist &playlist) {
		if (playlist.imported) {
			return u"i:"_q + playlist.link + '|' + playlist.title;
		} else if (playlist.deezerId) {
			return u"d:"_q + QString::number(playlist.deezerId);
		} else if (playlist.peer) {
			return u"c:"_q + QString::number(playlist.peer->id.value);
		}
		return u"m:"_q + playlist.label + '|' + playlist.title;
	}

	[[nodiscard]] static QString TrackKey(const Track &track) {
		return MusicCovers::Normalized(track.performer)
			+ '|'
			+ MusicCovers::Normalized(track.title);
	}

	void loadRemoved() {
		if (_removedLoaded) {
			return;
		}
		_removedLoaded = true;
		auto file = QFile(RemovedFile());
		if (!file.open(QIODevice::ReadOnly)) {
			return;
		}
		const auto root = QJsonDocument::fromJson(file.readAll()).object();
		for (auto i = root.begin(); i != root.end(); ++i) {
			auto &set = _removed[i.key()];
			for (const auto &value : i.value().toArray()) {
				set.emplace(value.toString());
			}
		}
	}

	void saveRemoved() {
		if (EmptyLook()) {
			return;
		}
		auto root = QJsonObject();
		for (const auto &[key, set] : _removed) {
			auto list = QJsonArray();
			for (const auto &track : set) {
				list.append(track);
			}
			root.insert(key, list);
		}
		auto file = QFile(RemovedFile());
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
		}
	}

	void filterRemoved(MusicHome::Data &data) {
		if (!data.opened) {
			return;
		}
		loadRemoved();
		const auto i = _removed.find(PlaylistKey(*data.opened));
		if (i == end(_removed) || i->second.empty()) {
			return;
		}
		const auto &set = i->second;
		auto &tracks = data.opened->tracks;
		tracks.erase(ranges::remove_if(tracks, [&](const Track &track) {
			return set.contains(TrackKey(track));
		}), end(tracks));
	}

	void removeFromOpened(const Track &track) {
		const auto opened = currentHome().opened;
		if (!opened) {
			return;
		} else if (opened->link.startsWith(HeardPrefix())) {
			// The songs of an app: out of what is kept itself (played
			// there again, the song comes back).
			updateHome([&](MusicHome::Data &data) {
				if (data.opened) {
					auto &tracks = data.opened->tracks;
					tracks.erase(ranges::remove_if(tracks, [&](const Track &t) {
						return TrackKey(t) == TrackKey(track);
					}), end(tracks));
				}
			});
			SystemMusic::RemoveHeardSong(track.title, track.performer);
			return;
		}
		loadRemoved();
		_removed[PlaylistKey(*opened)].emplace(TrackKey(track));
		saveRemoved();
		if (opened->imported) {
			for (auto &playlist : _imported) {
				if (playlist.link == opened->link
					&& playlist.title == opened->title) {
					auto &tracks = playlist.tracks;
					tracks.erase(ranges::remove_if(tracks, [&](const Track &t) {
						return TrackKey(t) == TrackKey(track);
					}), end(tracks));
				}
			}
			saveImported();
		}
		updateHome([](MusicHome::Data &) {});
	}

	// The chart under the playlists: the top songs of the moment (Deezer),
	// each found in Telegram when played, as the other songs.
	void loadChart() {
		if (EmptyLook()) {
			return;
		}
		auto &shelves = Shelves();
		if (!shelves.chart.empty()) {
			updateHome([&](MusicHome::Data &data) {
				data.chart = shelves.chart;
				data.chartLoading = false;
			});
			if (crl::now() - shelves.chartLoaded < 3600 * crl::time(1000)) {
				return;
			}
		}
		MusicCovers::Deezer(u"chart/0/tracks"_q, { { u"limit"_q, u"20"_q } }, crl::guard(this, [=](QJsonObject root) {
			auto tracks = TracksFromDeezer(root);
			if (tracks.empty()) {
				// No connection yet (the first start): asked again.
				if (currentHome().chart.empty() && ++_chartTries < 20) {
					base::call_delayed(5000, this, [=] {
						loadChart();
					});
				}
				return;
			}
			Shelves().chart = tracks;
			Shelves().chartLoaded = crl::now();
			updateHome([&](MusicHome::Data &data) {
				data.chart = std::move(tracks);
				data.chartLoading = false;
			});
			if (_chartTries > 0) {
				// The connection came: the others missed it too.
				_chartTries = 0;
				if (currentHome().playlists.empty()) {
					requestPlaylists(true);
				}
				if (_builtMixes.empty()) {
					rebuildMixes();
				}
			}
		}));
	}

	void updateHome(Fn<void(MusicHome::Data&)> change) {
		auto data = currentHome();
		const auto forYouKey = [](const MusicHome::Data &data) {
			auto result = QString();
			for (const auto &track : data.forYou) {
				result += track.performer + QChar(1) + track.title + QChar(2);
			}
			return result;
		};
		const auto wasForYou = forYouKey(data);
		change(data);
		if (forYouKey(data) != wasForYou) {
			// The remote linked to this device shows this "For you".
			CastQueueChanged().fire({});
		}
		filterRemoved(data);
		if (_cacheLoaded) {
			_saveCacheTimer.callOnce(2000);
		}
		// New songs on the shelves are shown once their covers are ready
		// (3 s at most), as the swap of "For you" does: never a tile that
		// gets its cover a moment later.
		// v2.0: a playlist opened or closed shows at once: the wait for the
		// covers of the shelves left the old page (the chats shelves) on
		// the screen of the playlist for up to 3 s.
		const auto openedKey = [](const MusicHome::Data &data) {
			return data.opened
				? (data.opened->title
					+ QChar(1)
					+ QString::number(data.opened->deezerId)
					+ QChar(1)
					+ QString::number(data.opened->tracks.size()))
				: QString();
		};
		const auto pageChanged = (openedKey(_home->data()) != openedKey(data))
			|| (_homePending && openedKey(*_homePending) != openedKey(data));
		if (_cacheLoaded && !pageChanged && !coversReady(_home->data(), data)) {
			if (!_homePending) {
				_homePendingSince = crl::now();
			}
			_homePending = std::move(data);
			waitHomeCovers();
			return;
		}
		_homePending = std::nullopt;
		_home->setData(std::move(data));
		_homeUpdates.fire({});
	}

	// The songs shown first on each shelf that are new there have covers
	// (asked here: they load meanwhile, off the painting).
	[[nodiscard]] bool coversReady(
			const MusicHome::Data &was,
			const MusicHome::Data &now) const {
		auto ready = true;
		const auto check = [&](
				const std::vector<Track> &before,
				const std::vector<Track> &after,
				int limit) {
			if (before.empty()) {
				return; // Nothing to keep there: shown at once.
			}
			for (auto i = 0; i != std::min(limit, int(after.size())); ++i) {
				const auto &track = after[i];
				const auto known = ranges::any_of(before, [&](const Track &t) {
					return SameEntry(t, track);
				});
				if (!known && CoverOf(track).isNull()) {
					ready = false; // All are asked, not only the first.
				}
			}
		};
		check(was.forYou, now.forYou, 4);
		check(was.chart, now.chart, 12);
		check(was.chatSongs, now.chatSongs, 12);
		check(was.favorites, now.favorites, 12);
		return ready;
	}

	void waitHomeCovers() {
		if (_homeWaiting) {
			return;
		}
		_homeWaiting = true;
		base::call_delayed(150, this, [=] {
			_homeWaiting = false;
			if (!_homePending) {
				return;
			}
			const auto late = (crl::now() - _homePendingSince >= 3000);
			if (!late && !coversReady(_home->data(), *_homePending)) {
				waitHomeCovers();
				return;
			}
			auto data = *base::take(_homePending);
			_home->setData(std::move(data));
			_homeUpdates.fire({});
		});
	}

	// Every shelf is kept on the disk, as in the TG Check app: the page
	// shows the last ones at once and replaces them quietly.
	[[nodiscard]] static QString CacheFile() {
		return cWorkingDir() + u"tdata/tgcheck_music_cache.json"_q;
	}

	void loadCache() {
		if (EmptyLook()) {
			return;
		}
		auto file = QFile(CacheFile());
		if (file.open(QIODevice::ReadOnly)) {
			const auto root = QJsonDocument::fromJson(file.readAll()).object();
			_nextSeeds = root.value(u"nextSeeds"_q).toString();
			auto mixes = std::vector<Playlist>();
			for (const auto &value : root.value(u"mixes"_q).toArray()) {
				const auto object = value.toObject();
				auto mix = Playlist();
				mix.title = object.value(u"title"_q).toString();
				mix.subtitle = object.value(u"subtitle"_q).toString();
				mix.label = object.value(u"label"_q).toString();
				mix.from = QColor(object.value(u"from"_q).toString());
				mix.to = QColor(object.value(u"to"_q).toString());
				mix.tracks = TracksFromJson(object.value(u"tracks"_q));
				if (!mix.tracks.empty()) {
					mixes.push_back(std::move(mix));
				}
			}
			_builtMixes = mixes;
			auto chats = std::vector<ChatMusic>();
			for (const auto &value : root.value(u"chats"_q).toArray()) {
				const auto object = value.toObject();
				const auto id = PeerId(PeerIdHelper(object.value(u"peer"_q).toString().toULongLong()));
				// Only the chats this start knows already (with a name).
				if (const auto peer = _session->data().peerLoaded(id)) {
					chats.push_back({ .peer = peer, .tracks = TracksFromJson(object.value(u"tracks"_q)) });
				}
			}
			auto forYou = TracksFromJson(root.value(u"forYou"_q));
			auto chatSongs = ShuffledLimitingRuns(TracksFromJson(root.value(u"chatSongs"_q)));
			_chatsFromCache = !chatSongs.empty();
			updateHome([&](MusicHome::Data &data) {
				data.forYou = std::move(forYou);
				data.chatSongs = std::move(chatSongs);
				data.chats = std::move(chats);
			});
			publishMixes();
		}
		_cacheLoaded = true;
		if (MusicCovers::Healing()) {
			// The cover links dropped once: saved so.
			_saveCacheTimer.callOnce(2000);
		}
	}

	void saveCache() {
		if (EmptyLook()) {
			return;
		}
		const auto &data = currentHome();
		auto mixes = QJsonArray();
		for (const auto &mix : _builtMixes) {
			mixes.append(QJsonObject{
				{ u"title"_q, mix.title },
				{ u"subtitle"_q, mix.subtitle },
				{ u"label"_q, mix.label },
				{ u"from"_q, mix.from.name() },
				{ u"to"_q, mix.to.name() },
				{ u"tracks"_q, TracksToJson(mix.tracks) },
			});
		}
		auto chats = QJsonArray();
		for (const auto &chat : data.chats) {
			if (chats.size() >= 24) {
				break;
			}
			auto tracks = chat.tracks;
			if (tracks.size() > 100) {
				tracks.resize(100);
			}
			chats.append(QJsonObject{
				{ u"peer"_q, QString::number(chat.peer->id.value) },
				{ u"tracks"_q, TracksToJson(tracks) },
			});
		}
		auto chatSongs = data.chatSongs;
		if (chatSongs.size() > 200) {
			chatSongs.resize(200);
		}
		const auto root = QJsonObject{
			{ u"nextSeeds"_q, _nextSeeds },
			{ u"forYou"_q, TracksToJson(data.forYou) },
			{ u"mixes"_q, mixes },
			{ u"chatSongs"_q, TracksToJson(chatSongs) },
			{ u"chats"_q, chats },
		};
		auto file = QFile(CacheFile());
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
		}
	}

	void setupPlayer() {
		const auto player = Media::Player::instance();
		const auto refresh = [=] {
			// The remote of another device: the player shows what plays
			// there, its buttons control it.
			if (Cast::CurrentMode(_session) == Cast::Mode::Remote) {
				const auto remote = Cast::Remote(_session);
				if (remote.waiting) {
					_castTimer.cancel();
					auto now = MusicSide::Now();
					now.remote = now.pending = now.loading = true;
					_side->setNow(std::move(now));
					return;
				} else if (!remote.valid()) {
					// Nothing plays there.
					_castTimer.cancel();
					_side->setNow(MusicSide::Now());
					return;
				} else {
					const auto track = TrackFromCast(
						_session,
						remote.queue[remote.index]);
					auto now = MusicSide::Now();
					now.remote = true;
					now.locked = remote.locked;
					// v2.0: chosen on this device, starting on the host.
					now.pending = remote.starting;
					now.title = track.title;
					now.performer = track.performer;
					now.cover = CoverOf(track);
					now.playing = remote.playing;
					now.position = remote.position;
					now.length = remote.duration;
					now.progress = (remote.duration > 0)
						? std::clamp(remote.position / double(remote.duration), 0., 1.)
						: 0.;
					_side->setNow(std::move(now));
					if (!remote.playing) {
						_castTimer.cancel();
					} else if (!_castTimer.isActive()) {
						_castTimer.callEach(500);
					}
					return;
				}
			}
			_castTimer.cancel();
			const auto state = player->getState(Type::Song);
			// The loading mark goes once the song plays, from the page of
			// the session that plays it too: the chats shown may be of
			// another account (a cast to it), whose side player alone kept
			// the mark here, and the remote, forever.
			CheckPendingPlays(state);
			const auto active = state.id
				&& !Media::Player::IsStoppedOrStopping(state.state);
			auto now = MusicSide::Now();
			now.id = active ? state.id.contextId() : FullMsgId();
			now.document = active ? state.id.audio() : nullptr;
			now.playing = active && Media::Player::ShowPauseIcon(state.state);
			now.position = (state.frequency > 0) ? state.position * 1000 / state.frequency : 0;
			now.length = (state.frequency > 0) ? state.length * 1000 / state.frequency : 0;
			now.progress = (state.length > 0) ? std::clamp(state.position / double(state.length), 0., 1.) : 0.;
			if (now.document) {
				const auto song = now.document->song();
				now.title = (song && !song->title.isEmpty()) ? song->title : now.document->filename();
				now.performer = song ? song->performer : QString();
			}
			if (!active) {
				const auto &outside = SystemMusic::Current();
				if (outside.valid()) {
					now.outside = true;
					now.title = outside.title;
					now.performer = outside.performer.isEmpty()
						? outside.source
						: outside.performer;
					now.cover = outside.cover;
					now.playing = outside.playing;
					now.position = outside.position;
					now.length = outside.duration;
					now.progress = (outside.duration > 0)
						? std::clamp(outside.position / double(outside.duration), 0., 1.)
						: 0.;
				}
			}
			if (now.document != _currentDocument) {
				const auto was = _currentDocument;
				_currentDocument = now.document;
				_current = now.id;
				if (active) {
					// Repeat is for the one song: the next one plays without
					// it, as in the TG Check app.
					// On a remote of a cast the host decides (its own song
					// change turns it off there, and "rp" brings it here).
					auto &settings = Core::App().settings();
					if (was
						&& Cast::CurrentMode(_session) != Cast::Mode::Remote
						&& settings.playerRepeatMode() == Media::RepeatMode::One) {
						settings.setPlayerRepeatMode(Media::RepeatMode::None);
						Core::App().saveSettingsDelayed();
					}
					// Something else started (a song in a chat): our list
					// does not go on after it.
					if (now.document != _expectedDocument) {
						_queueActive = false;
					}
					auto track = std::optional<Track>();
					if (now.id) {
						if (const auto item = _session->data().message(now.id)) {
							track = TrackFromItem(item);
						}
					}
					if (!track) {
						// A song of a music bot: no message, the file only.
						track = Track();
						track->document = now.document;
						track->title = now.title;
						track->performer = now.performer;
						track->duration = now.document->hasDuration() ? now.document->duration() : 0;
					}
					// The entry of the queue gives its cover and source only
					// when it is this very song (a stale index after a load
					// or a swap gave another song's cover, kept for good).
					if (_queueActive
						&& _queueIndex >= 0
						&& _queueIndex < int(_queue.size())
						&& SameSongName(*track, _queue[_queueIndex])) {
						const auto &queued = _queue[_queueIndex];
						if (track->coverUrl.isEmpty()) {
							track->coverUrl = queued.coverUrl;
						}
						if (track->source.isEmpty()) {
							track->source = queued.source;
						}
					}
					recordHistory(*track);
				}
				_home->setPlaying(now.id, now.title);
			}
			// The chosen song is shown at once, with a loading mark, until it
			// really plays.
			if (const auto &pending = PendingData()) {
				now.pending = true;
				now.title = pending->title;
				now.performer = pending->performer;
				now.cover = pending->cover;
				now.playing = false;
				now.position = 0;
				now.progress = 0.;
			}
			_side->setNow(std::move(now));
		};
		PendingChanges().events() | rpl::on_next(refresh, lifetime());
		// Linked to another device or not, its state, its covers.
		_castTimer.setCallback(refresh);
		Cast::Changes() | rpl::on_next(refresh, lifetime());
		MusicCovers::Updates() | rpl::filter([=] {
			return (Cast::CurrentMode(_session) == Cast::Mode::Remote);
		}) | rpl::on_next(refresh, lifetime());
		player->updatedNotifier(
		) | rpl::filter([](const Media::Player::TrackState &state) {
			return (state.id.type() == Type::Song);
		}) | rpl::on_next(refresh, lifetime());
		player->trackChanged(
		) | rpl::filter(rpl::mappers::_1 == Type::Song) | rpl::on_next(refresh, lifetime());
		SystemMusic::Changes() | rpl::on_next(refresh, lifetime());
		// A voice message has the priority over the songs, as in Telegram:
		// a song started while it plays (our list going on) waits paused,
		// and goes on when the voice message is over.
		const auto voicePlaying = [=] {
			// Only a voice message really playing (not one stuck starting
			// or loading, not one at its end): else every song waited.
			const auto voice = player->getState(Type::Voice);
			return voice.id
				&& (voice.state == Media::Player::State::Playing)
				&& (voice.length <= 0 || voice.position < voice.length);
		};
		player->updatedNotifier(
		) | rpl::filter([](const Media::Player::TrackState &state) {
			return (state.id.type() == Type::Song)
				&& !Media::Player::IsStoppedOrStopping(state.state)
				&& !Media::Player::IsPausedOrPausing(state.state);
		}) | rpl::on_next([=] {
			if (voicePlaying()) {
				const auto voice = player->getState(Type::Voice);
				LOG(("TG Check music: the song waits a voice message, "
					"%1 of %2.").arg(voice.position).arg(voice.length));
				_songWaitsVoice = true;
				player->pause(Type::Song);
			}
		}, lifetime());
		rpl::merge(
			player->tracksFinished(
			) | rpl::filter(rpl::mappers::_1 == Type::Voice) | rpl::to_empty,
			player->stops(Type::Voice) | rpl::to_empty
		) | rpl::on_next([=] {
			if (base::take(_songWaitsVoice)) {
				const auto song = player->getState(Type::Song);
				if (song.id && Media::Player::IsPaused(song.state)) {
					player->play(Type::Song);
				}
			}
			if (const auto waiting = base::take(_nextAfterVoice)) {
				playQueue(*waiting);
			}
		}, lifetime());
		player->updatedNotifier(
		) | rpl::filter([](const Media::Player::TrackState &state) {
			return (state.id.type() == Type::Song)
				&& (state.state == Media::Player::State::StoppedAtError);
		}) | rpl::on_next([=](const Media::Player::TrackState &state) {
			if (!_queueActive || state.id.audio() != _expectedDocument) {
				return;
			}
			// The connection was lost, or the file of a music bot is old
			// (it can not be renewed): the same song again, from the same
			// place, once the network is back. Never skipped while offline.
			const auto index = _queueIndex;
			if (!online() || _retriedIndex != index) {
				const auto progress = (state.length > 0)
					? (float64(state.position) / state.length)
					: 0.;
				LOG(("TG Check music: the song broke (%1), played again"
					).arg(online() ? u"online"_q : u"offline"_q));
				retrySong(index, progress);
				return;
			}
			if (_queueIndex + 1 < int(_queue.size())) {
				const auto next = _queueIndex + 1;
				base::call_delayed(300, this, [=] {
					if (_queueIndex + 1 == next) {
						playQueue(next);
					}
				});
			}
		}, lifetime());
		// A song played again after the network: on from where it broke.
		player->updatedNotifier(
		) | rpl::filter([=](const Media::Player::TrackState &state) {
			return (state.id.type() == Type::Song)
				&& (state.state == Media::Player::State::Playing)
				&& (state.id.audio() == _expectedDocument)
				&& (state.length > 0)
				&& (_resumeProgress > 0.);
		}) | rpl::on_next([=] {
			const auto progress = base::take(_resumeProgress);
			player->startSeeking(Type::Song);
			player->finishSeeking(Type::Song, progress);
		}, lifetime());
		// A queue cast from another device: its song goes on from the
		// place it was at there (and stays paused if it was paused).
		player->updatedNotifier(
		) | rpl::filter([=](const Media::Player::TrackState &state) {
			return (state.id.type() == Type::Song)
				&& (state.state == Media::Player::State::Playing)
				&& (state.id.audio() == _expectedDocument)
				&& (state.length > 0)
				&& (_queueIndex == _castIndex)
				&& (_castSeek > 0 || _castPause);
		}) | rpl::on_next([=](const Media::Player::TrackState &state) {
			const auto seek = base::take(_castSeek);
			const auto pause = base::take(_castPause);
			_castIndex = -1;
			if (seek > 0 && state.frequency > 0) {
				const auto progress = std::clamp(
					seek * state.frequency / 1000. / state.length,
					0.,
					0.99);
				player->startSeeking(Type::Song);
				player->finishSeeking(Type::Song, progress);
			}
			if (pause) {
				player->pause(Type::Song);
			}
		}, lifetime());
		// A finished song of our list does not move on in the playlist of
		// its chat or profile (that song then stopped our list): the next
		// one of the list goes.
		{
			const auto weak = QPointer<QWidget>(this);
			Media::Player::SetExternalSongQueue([=] {
				return weak && _queueActive;
			});
			lifetime().add([] {
				Media::Player::SetExternalSongQueue(nullptr);
			});
		}
		player->tracksFinished(
		) | rpl::filter(rpl::mappers::_1 == Type::Song) | rpl::on_next([=] {
			// The next song of our list waits for the voice message.
			if (voicePlaying()
				&& _queueActive
				&& _queueIndex + 1 < int(_queue.size())) {
				_nextAfterVoice = _queueIndex + 1;
				return;
			}
			// Only our own list goes on: a song from a chat ends as usual.
			if (_queueActive
				&& Core::App().settings().playerRepeatMode() != Media::RepeatMode::One) {
				if (_queueIndex + 1 < int(_queue.size())) {
					playQueue(_queueIndex + 1);
				} else if (!voicePlaying()) {
					playRecommendations();
				}
			}
		}, lifetime());
		refresh();
		_stallTimer.callEach(2000);
	}

	// A song that hangs without an error (an old file of a music bot: the
	// loader waits for a renewal that never comes) is found and played
	// again from the same place; hung twice, the next one goes.
	void checkStall() {
		const auto reset = [&] {
			_stallPosition = -1;
			_stallSince = 0;
		};
		if (!_queueActive || !_expectedDocument || _songWaitsVoice) {
			reset();
			return;
		}
		const auto player = Media::Player::instance();
		const auto state = player->getState(Type::Song);
		const auto now = crl::now();
		const auto ours = (state.id.audio() == _expectedDocument);
		if (ours
			&& !Media::Player::IsStoppedOrStopping(state.state)
			&& !Media::Player::IsPausedOrPausing(state.state)) {
			_expectedPlayed = true;
		}
		if (ours
			&& (Media::Player::IsPausedOrPausing(state.state)
				|| Media::Player::IsStoppedOrStopping(state.state))) {
			reset();
			return;
		}
		if (!ours) {
			// Another song plays (from a chat): our list is over, it never
			// takes the place of that song.
			if (state.id
				&& !Media::Player::IsStoppedOrStopping(state.state)) {
				stopQueue();
				return;
			}
			// Nothing plays and nothing is being found after our song
			// played (the player was closed): nothing is started again by
			// itself. A song that never started (its file failed) is a
			// hang: the list goes on past it.
			if (!PendingData() && _expectedPlayed) {
				reset();
				return;
			}
		}
		// Not started yet (being found or loaded): waits longer.
		const auto position = ours ? state.position : int64(-2);
		const auto limit = ours
			? crl::time(10000)
			: PendingData()
			? crl::time(40000) // Being found in Telegram.
			: crl::time(12000); // Found, its file did not start.
		if (position != _stallPosition || !_stallSince) {
			_stallPosition = position;
			_stallSince = now;
			return;
		} else if (now - _stallSince < limit || !online()) {
			return;
		}
		reset();
		const auto index = _queueIndex;
		const auto progress = (ours && state.length > 0)
			? (float64(state.position) / state.length)
			: 0.;
		LOG(("TG Check music: the song hangs (%1), %2"
			).arg(ours ? u"playing"_q : u"not started"_q
			).arg(_retriedIndex == index ? u"the next one"_q : u"played again"_q));
		if (_retriedIndex != index) {
			retrySong(index, progress);
		} else if (index + 1 < int(_queue.size())) {
			playQueue(index + 1);
		}
	}

public:
	// The player closed (the cross): our list does not go on by itself.
	void stopQueue() {
		_queueActive = false;
		_expectedDocument = nullptr;
		_songWaitsVoice = false;
		_nextAfterVoice = std::nullopt;
		_resumeProgress = 0.;
		_stallPosition = -1;
		_stallSince = 0;
	}

private:
	void startDocument(not_null<DocumentData*> document, FullMsgId id) {
		SetPendingFound(document);
		_expectedDocument = document;
		_expectedPlayed = false;
		_queueActive = true;
		_songWaitsVoice = false;
		_nextAfterVoice = std::nullopt;
		// Nothing unfinished goes on in the background: a song of a bot can
		// be a "voice" file for Telegram and played by the other player.
		const auto audio = AudioMsgId(document, id);
		const auto player = Media::Player::instance();
		for (const auto type : { Type::Song, Type::Voice }) {
			if (type == audio.type()) {
				continue;
			}
			const auto state = player->getState(type);
			if (state.id && !Media::Player::IsStoppedOrStopping(state.state)) {
				player->stop(type);
			}
		}
		player->play(audio);
	}

	// The same song, as FindFullSongAsync of the TG Check app: a full song
	// (a minute and longer), the same title (or one starts with the other)
	// and the same artist when it is known. Another song is never played
	// instead of the one that was clicked.
	[[nodiscard]] static bool SameSong(const Track &want, const Track &found) {
		if (found.duration > 0 && found.duration < 60 * crl::time(1000)) {
			return false;
		}
		const auto t = MusicCovers::Normalized(found.title);
		const auto w = MusicCovers::Normalized(want.title);
		if (t.isEmpty() || w.isEmpty()) {
			return false;
		} else if (t != w && !t.startsWith(w) && !w.startsWith(t)) {
			return false;
		}
		const auto wantArtist = MusicCovers::Normalized(MainArtist(want));
		if (wantArtist.isEmpty()) {
			return true;
		}
		const auto artist = MusicCovers::Normalized(found.performer);
		return artist.contains(wantArtist)
			|| (!artist.isEmpty() && wantArtist.contains(artist))
			|| MusicCovers::Normalized(found.title + ' ' + found.performer).contains(wantArtist);
	}

	void setupFavorites() {
		if (EmptyLook()) {
			return;
		}
		const auto self = _session->user()->id;
		auto &saved = _session->data().savedMusic();
		const auto refresh = [=] {
			auto favorites = std::vector<Track>();
			for (const auto &item : _session->data().savedMusic().list(self)) {
				if (const auto track = TrackFromItem(item)) {
					favorites.push_back(*track);
				}
			}
			updateHome([&](MusicHome::Data &data) {
				data.favorites = std::move(favorites);
			});
		};
		saved.changed() | rpl::filter(rpl::mappers::_1 == self) | rpl::on_next([=] {
			refresh();
			updateHome([](MusicHome::Data &data) {
				data.favoritesLoading = false;
			});
		}, lifetime());
		base::call_delayed(5000, this, [=] {
			updateHome([](MusicHome::Data &data) {
				data.favoritesLoading = false;
			});
		});
		saved.loadMore(self);
		refresh();
	}

	[[nodiscard]] static QString SongKey(const Track &track) {
		return MusicCovers::Normalized(track.performer)
			+ '|'
			+ MusicCovers::Normalized(track.title);
	}

	// A song known by its name (Deezer, an added playlist, a gone message)
	// found in Telegram: the chats first, then the music bots, the same
	// song only. Found once, it is remembered for this start.
	void resolveTrack(
			const Track &track,
			Fn<void(std::optional<Track>)> done,
			int maxBots = 6) {
		const auto key = SongKey(track);
		if (const auto i = _resolved.find(key); i != end(_resolved)) {
			done(i->second);
			return;
		}
		const auto query = (track.performer + ' ' + track.title).trimmed();
		const auto request = Api::PrepareGlobalMediaRequest(
			_session,
			0,
			Data::MessagePosition(),
			Storage::SharedMediaType::MusicFile,
			query);
		if (!request) {
			done(std::nullopt);
			return;
		}
		const auto found = [=](Track result) {
			_resolved[key] = result;
			done(result);
		};
		_session->api().request(
			std::move(*request)
		).done(crl::guard(this, [=](const MTPmessages_Messages &result) {
			const auto parsed = Api::ParseGlobalMediaResult(_session, result, false);
			for (const auto &position : parsed.messageIds) {
				if (const auto item = _session->data().message(position.fullId)) {
					if (const auto candidate = TrackFromItem(item)) {
						if (SameSong(track, *candidate)) {
							found(*candidate);
							return;
						}
					}
				}
			}
			const auto got = std::make_shared<bool>(false);
			SearchBots(_session, QPointer<QObject>(this), query, maxBots, [=](std::vector<Track> tracks) {
				for (const auto &candidate : tracks) {
					if (SameSong(track, candidate)) {
						*got = true;
						found(candidate);
						return false;
					}
				}
				return true;
			}, [=] {
				if (!*got) {
					done(std::nullopt);
				}
			});
		})).fail(crl::guard(this, [=] { done(std::nullopt); })).send();
	}

	// A song of Deezer is played from Telegram: found by performer and title.
	void playDeezer(const Track &track, Fn<void()> notFound) {
		const auto wanted = _queueIndex;
		const auto generation = _startGeneration;
		resolveTrack(track, crl::guard(this, [=](std::optional<Track> found) {
			if (generation != _startGeneration) {
				// Stopped meanwhile (the music went to another device).
				return;
			} else if (!found) {
				notFound();
			} else if (_queueIndex == wanted) {
				startDocument(found->document, found->id);
			}
		}));
	}

	// As PrefetchNext of the TG Check app: the next two songs of the list
	// are found in Telegram and start loading while this one plays, the
	// next one then starts at once.
	void prefetchAfter(int index) {
		for (auto i = index + 1; i <= index + 2 && i < int(_queue.size()); ++i) {
			prefetch(_queue[i]);
		}
	}

	void prefetch(const Track &track) {
		// The words of the song looked for while the one before plays.
		if (!track.title.isEmpty()) {
			[[maybe_unused]] const auto words = Lyrics::Get(
				track.performer,
				track.title,
				track.duration);
		}
		if (track.document) {
			preloadDocument(track.document, track.id);
		} else if (track.id) {
			const auto load = [=] {
				const auto item = _session->data().message(track.id);
				const auto media = item ? item->media() : nullptr;
				if (const auto document = media ? media->document() : nullptr) {
					preloadDocument(document, track.id);
				}
			};
			if (_session->data().message(track.id)) {
				load();
			} else {
				_session->api().requestMessageData(
					_session->data().peer(track.id.peer),
					track.id.msg,
					crl::guard(this, load));
			}
		} else if (!track.title.isEmpty()) {
			const auto key = SongKey(track);
			if (_resolving.contains(key)) {
				return;
			}
			_resolving.emplace(key);
			resolveTrack(track, crl::guard(this, [=](std::optional<Track> found) {
				_resolving.remove(key);
				if (found && found->document) {
					preloadDocument(found->document, found->id);
				}
			}));
		}
	}

	// The file itself is not loaded ahead: a loader of the cache together
	// with the streaming player gave broken data ("Invalid data found")
	// and the song did not start. Only finding the song (the long part,
	// the chats and the music bots) is done ahead.
	void preloadDocument(not_null<DocumentData*>, FullMsgId) {
	}

	// v2.0: one queue for "back" and "forward", the same in the app of the
	// phone and the same for a cast (it only moves the sound): what really
	// played before (the last 30 songs), then the chosen song and the list
	// after it, then the songs of the list above it (the whole list still
	// plays). "Back" goes to the song heard before, "forward" from there
	// returns to the one left.
	void orderWithHistory(std::vector<Track> &tracks, int &index) const {
		if (index >= 0 && index < int(tracks.size())) {
			const auto chosen = tracks[index];
			auto ordered = std::vector<Track>();
			if (_queueActive
				&& _queueIndex >= 0
				&& _queueIndex < int(_queue.size())) {
				const auto from = std::max(0, _queueIndex - 29);
				for (auto i = from; i <= _queueIndex; ++i) {
					if (!SameEntry(_queue[i], chosen)) {
						ordered.push_back(_queue[i]);
					}
				}
			}
			const auto start = int(ordered.size());
			for (auto i = index; i != int(tracks.size()); ++i) {
				ordered.push_back(tracks[i]);
			}
			for (auto i = 0; i != index; ++i) {
				ordered.push_back(tracks[i]);
			}
			tracks = std::move(ordered);
			index = start;
		}
	}

	void playList(std::vector<Track> tracks, int index) {
		// The remote of another device: nothing plays here, the list goes
		// to that device and plays there.
		if (Cast::CurrentMode(_session) == Cast::Mode::Remote) {
			auto songs = std::vector<MusicCastSong>();
			songs.reserve(tracks.size());
			for (const auto &track : tracks) {
				songs.push_back(MusicCastSong{
					.id = track.id,
					.performer = track.performer,
					.title = track.title,
					.duration = int(track.duration / 1000),
				});
			}
			Cast::RemoteLoad(_session, std::move(songs), index);
			return;
		}
		orderWithHistory(tracks, index);
		_unshuffled.clear();
		if (Shuffled() && index >= 0 && index + 1 < int(tracks.size())) {
			_unshuffled = tracks;
			std::shuffle(
				begin(tracks) + index + 1,
				end(tracks),
				*QRandomGenerator::global());
		}
		_queue = std::move(tracks);
		_retriedIndex = -1;
		_resumeProgress = 0.;
		_castIndex = -1;
		_castSeek = 0;
		_castPause = false;
		CastQueueChanged().fire({});
		playQueue(index);
	}

	[[nodiscard]] bool online() const {
		return (_session->mtp().dcstate() == MTP::ConnectedState);
	}

	// Called at once when connected, else when the connection is back (the
	// last wish only).
	void whenOnline(Fn<void()> callback) {
		if (online()) {
			callback();
			return;
		}
		_afterOnline = std::move(callback);
		if (!_onlineTimer.isActive()) {
			_onlineTimer.callEach(1000);
		}
	}

	void checkOnline() {
		if (!online()) {
			return;
		}
		_onlineTimer.cancel();
		if (const auto callback = base::take(_afterOnline)) {
			callback();
		}
	}

	void retrySong(int index, float64 progress) {
		if (index < 0 || index >= int(_queue.size())) {
			return;
		}
		_retriedIndex = index;
		_resumeProgress = (progress > 0.01 && progress < 0.99) ? progress : 0.;
		// The hung loader goes away while the song is found anew.
		const auto player = Media::Player::instance();
		const auto state = player->getState(Type::Song);
		if (state.id && !Media::Player::IsStoppedOrStopping(state.state)) {
			player->stop(Type::Song);
		}
		auto &track = _queue[index];
		_resolved.remove(SongKey(track));
		if (!track.id && track.document && !track.title.isEmpty()) {
			// The result of a music bot: found anew, with a fresh file.
			track.document = nullptr;
		}
		whenOnline(crl::guard(this, [=] {
			if (_queueIndex == index) {
				playQueue(index);
			}
		}));
	}

	void playQueue(int index) {
		if (index < 0 || index >= int(_queue.size())) {
			return;
		}
		_queueIndex = index;
		_queueActive = true;
		const auto generation = ++_startGeneration;
		const auto track = _queue[index];
		prefetchAfter(index);
		{
			// Shown as chosen right away, until it really plays.
			SetPending(PendingSong{
				.title = track.title,
				.performer = track.performer,
				.cover = CoverOf(track),
				.id = track.id,
			});
		}
		if (!track.id && track.document) {
			// A song from a music bot: plays right from its result.
			startDocument(track.document, FullMsgId());
			return;
		} else if (!track.id) {
			playDeezer(track, crl::guard(this, [=] {
				if (!online()) {
					// Not "not found": there is no network, looked for again
					// when it is back.
					whenOnline(crl::guard(this, [=] {
						if (_queueIndex == index) {
							playQueue(index);
						}
					}));
					return;
				}
				SetPending(std::nullopt);
				_controller->showToast(Window::Tr(u"«%1» не нашлась в Telegram"_q).arg(track.title));
				// A song heard on the computer that Telegram does not have
				// can never play: it leaves its playlist and the queue.
				SystemMusic::RemoveHeardSong(track.title, track.performer);
				const auto same = [&](const Track &t) {
					return !t.id
						&& !t.document
						&& !t.title.compare(track.title, Qt::CaseInsensitive)
						&& !t.performer.compare(track.performer, Qt::CaseInsensitive);
				};
				if (_queueIndex == index
					&& index < int(_queue.size())
					&& same(_queue[index])) {
					_queue.erase(begin(_queue) + index);
					CastQueueChanged().fire({});
					if (index < int(_queue.size())) {
						playQueue(index);
					}
				} else if (_queueIndex == index && index + 1 < int(_queue.size())) {
					playQueue(index + 1);
				}
			}));
			return;
		}
		const auto play = [=] {
			if (generation != _startGeneration) {
				return;
			}
			const auto item = _session->data().message(track.id);
			const auto media = item ? item->media() : nullptr;
			if (const auto document = media ? media->document() : nullptr) {
				startDocument(document, track.id);
			} else if (!track.title.isEmpty()) {
				// The message is gone: the same song by its name.
				auto copy = track;
				copy.id = FullMsgId();
				copy.document = nullptr;
				playDeezer(copy, [] { SetPending(std::nullopt); });
			}
		};
		if (_session->data().message(track.id)) {
			play();
		} else {
			_session->api().requestMessageData(
				_session->data().peer(track.id.peer),
				track.id.msg,
				crl::guard(this, play));
		}
	}

	// The list is over: the picks go on, as in the TG Check app. What did
	// not play in this run first; when everything did, a repeat is better
	// than silence.
	void playRecommendations() {
		const auto current = (_queueIndex >= 0 && _queueIndex < int(_queue.size()))
			? std::make_optional(_queue[_queueIndex])
			: std::nullopt;
		const auto &data = currentHome();
		auto mix = data.forYou;
		for (const auto &playlist : data.mixes) {
			// Not the music heard on the computer from other sources (the
			// playlists added by a link go on as before).
			if (playlist.link.startsWith(HeardPrefix())) {
				continue;
			}
			mix.insert(end(mix), begin(playlist.tracks), end(playlist.tracks));
		}
		if (mix.empty()) {
			mix = data.chatSongs;
		}
		const auto pick = [&](bool repeat) {
			auto result = std::vector<Track>();
			for (const auto &track : mix) {
				if ((current && SameEntry(track, *current))
					|| (!repeat && _playedNow.contains(SongKey(track)))
					|| ranges::any_of(result, [&](const Track &added) {
						return SameEntry(added, track);
					})) {
					continue;
				}
				result.push_back(track);
			}
			return result;
		};
		auto tracks = pick(false);
		if (tracks.empty()) {
			tracks = pick(true);
		}
		if (tracks.empty()) {
			_controller->showToast(Window::Tr(u"Подбор пока пуст — послушайте что-нибудь"_q));
			return;
		}
		playList(std::move(tracks), 0);
	}

	void playNext() {
		if (_queueActive && _queueIndex >= 0 && _queueIndex + 1 < int(_queue.size())) {
			playQueue(_queueIndex + 1);
		} else if (_queueActive && _queueIndex >= 0) {
			playRecommendations();
		} else {
			Media::Player::instance()->next(Type::Song);
		}
	}

	void playPrevious() {
		if (_queueActive && _queueIndex >= 0) {
			// As any player: after the first seconds "back" starts the song
			// again; at the start, the song that played before it.
			const auto state = Media::Player::instance()->getState(Type::Song);
			const auto seconds = (state.frequency > 0)
				? (state.position / double(state.frequency))
				: 0.;
			if (seconds > 3. || _queueIndex == 0) {
				Media::Player::instance()->finishSeeking(Type::Song, 0.);
			} else {
				playQueue(_queueIndex - 1);
			}
		} else {
			Media::Player::instance()->previous(Type::Song);
		}
	}

	void requestChatsMusic() {
		if (EmptyLook()) {
			return;
		}
		LoadChatsMusic(_session, this, crl::guard(this, [=](std::vector<Data::MessagePosition> positions, bool last) {
			if (!last && _chatsFromCache) {
				return;
			}
			_chatsFromCache = false;
			const auto parsed = ChatsMusicPage{ std::move(positions) };
			auto byPeer = std::vector<ChatMusic>();
			for (const auto &position : parsed.messageIds) {
				const auto item = _session->data().message(position.fullId);
				const auto track = item ? TrackFromItem(item) : std::nullopt;
				if (!track) {
					continue;
				}
				const auto peer = item->history()->peer;
				if (IsBotPeer(peer)) {
					continue;
				}
				auto i = ranges::find(byPeer, peer, &ChatMusic::peer);
				if (i == end(byPeer)) {
					byPeer.push_back({ .peer = peer });
					i = end(byPeer) - 1;
				}
				i->tracks.push_back(*track);
			}
			ranges::stable_sort(byPeer, std::greater<>(), [](const ChatMusic &chat) {
				return chat.tracks.size();
			});
			auto songs = std::vector<Track>();
			for (const auto &position : parsed.messageIds) {
				if (const auto item = _session->data().message(position.fullId)) {
					if (const auto track = TrackFromItem(item)) {
						const auto full = (track->duration <= 0)
							|| (track->duration >= 60 * crl::time(1000));
						const auto twice = ranges::any_of(songs, [&](const Track &t) {
							return SameEntry(t, *track);
						});
						if (full && !twice && !IsBotPeer(item->history()->peer)) {
							songs.push_back(*track);
						}
					}
				}
			}
			songs = ShuffledLimitingRuns(std::move(songs));
			// The first ones are on the screen already: they stay where they
			// are, the shelf does not jump while more songs come.
			const auto &shown = currentHome().chatSongs;
			auto kept = std::vector<Track>();
			for (auto i = 0; i != std::min(8, int(shown.size())); ++i) {
				if (ranges::any_of(songs, [&](const Track &t) { return SameEntry(t, shown[i]); })) {
					kept.push_back(shown[i]);
				}
			}
			if (!kept.empty()) {
				auto rest = std::vector<Track>();
				for (const auto &t : songs) {
					if (!ranges::any_of(kept, [&](const Track &k) { return SameEntry(k, t); })) {
						rest.push_back(t);
					}
				}
				kept.insert(end(kept), rest.begin(), rest.end());
				songs = std::move(kept);
			}
			updateHome([&](MusicHome::Data &data) {
				data.chats = std::move(byPeer);
				data.chatSongs = std::move(songs);
				if (last) {
					data.chatsLoading = false;
				}
			});
		}));
	}

	void setPlaylistMode(bool enabled) {
		if (_playlistMode != enabled) {
			_playlistMode = enabled;
			resizeEvent(nullptr);
			update();
		}
		_scroll->scrollToY(0);
	}

	void openPlaylist(Playlist playlist) {
		switchSection(1, [&] {
			openPlaylistNow(std::move(playlist));
		});
	}

	// The sections change at once (a passage over the list drew a black
	// square over the island on some systems).
	void switchSection(int dir, Fn<void()> change) {
		Q_UNUSED(dir);
		_switching = true;
		change();
		_switching = false;
	}

	void openPlaylistNow(Playlist playlist) {
		const auto id = playlist.deezerId;
		if (playlist.label.isEmpty()) {
			playlist.label = Window::Tr(u"ПЛЕЙЛИСТ"_q);
		}
		if (id && playlist.tracks.empty()) {
			// The songs may have come since the tile was painted.
			for (const auto &known : currentHome().playlists) {
				if (known.deezerId == id) {
					playlist.tracks = known.tracks;
				}
			}
		}
		updateHome([&](MusicHome::Data &data) {
			data.opened = playlist;
		});
		setPlaylistMode(true);
		if (!id || !playlist.tracks.empty()) {
			return;
		}
		MusicCovers::Deezer(u"playlist/%1/tracks"_q.arg(id), { { u"limit"_q, u"100"_q } }, crl::guard(this, [=](QJsonObject root) {
			auto tracks = TracksFromDeezer(root);
			updateHome([&](MusicHome::Data &data) {
				for (auto &known : data.playlists) {
					if (known.deezerId == id) {
						known.tracks = tracks;
					}
				}
				if (data.opened && data.opened->deezerId == id) {
					data.opened->tracks = std::move(tracks);
				}
			});
		}));
	}

	// The songs of the playlists on the page are asked ahead and kept on
	// the disk: a playlist opens with its songs, not with a wait for them.
	void prefetchPlaylists() {
		for (const auto &playlist : currentHome().playlists) {
			const auto id = playlist.deezerId;
			if (!id || !playlist.tracks.empty()) {
				continue;
			}
			MusicCovers::Deezer(u"playlist/%1/tracks"_q.arg(id), { { u"limit"_q, u"100"_q } }, crl::guard(this, [=](QJsonObject root) {
				const auto tracks = TracksFromDeezer(root);
				if (tracks.empty()) {
					return;
				}
				updateHome([&](MusicHome::Data &data) {
					for (auto &known : data.playlists) {
						if (known.deezerId == id && known.tracks.empty()) {
							known.tracks = tracks;
						}
					}
				});
				savePickedPlaylists(currentHome().playlists);
				// The covers of the first cards, for the disk.
				for (auto i = 0; i != std::min(8, int(tracks.size())); ++i) {
					(void)CoverOf(tracks[i]);
				}
			}));
		}
	}

	// Before the first show: the covers of the first screen come to the
	// memory while the page is still hidden.
	void warmUp() {
		const auto &data = currentHome();
		const auto ask = [](const std::vector<Track> &tracks, int limit) {
			for (auto i = 0; i != std::min(limit, int(tracks.size())); ++i) {
				(void)CoverOf(tracks[i]);
			}
		};
		ask(data.forYou, 4);
		ask(data.chart, 10);
		ask(data.chatSongs, 8);
		ask(data.favorites, 8);
		for (auto i = 0; i != std::min(5, int(data.mixes.size())); ++i) {
			ask(data.mixes[i].tracks, 1);
		}
		for (const auto &playlist : data.playlists) {
			(void)MusicCovers::GetByUrl(playlist.coverUrl);
		}
	}

	[[nodiscard]] QString HistorySeeds() const {
		auto result = QString();
		for (auto i = 0; i != std::min(7, int(_history.size())); ++i) {
			result += MusicCovers::Normalized(MainArtist(_history[i])) + '|';
		}
		return result;
	}

	// "For you", as BuildNextAsync of the TG Check app. The seven last songs
	// are split by genre (the genre of the artist from Deezer), and the 4
	// places are shared in the same proportion: 5 of 7 rap, 2 of 7 rock is
	// 3 rap and 1 rock. The songs of a genre come from the "radio" of its
	// artists in Deezer, not of the artists just listened to. Each song is
	// found in full in Telegram (the chats or the music bots) before it is
	// shown; a song listened to before is taken as it played. When the shelf
	// is on the screen it is not cleared: in ten seconds (the song may be
	// switched at once) the tiles are replaced one by one as they are found.
	struct NextBuild {
		struct Group {
			QString genre;
			std::vector<QString> artists;
			double share = 0.;
			int slots = 0;
			std::vector<Track> pool;
			int next = 0;
			int taken = 0;
			int tries = 0;
		};
		int generation = 0;
		bool replace = false;
		std::vector<Track> recent;
		std::vector<QString> genres;
		int left = 0;
		std::vector<Group> groups;
		base::flat_set<QString> recentArtists;
		std::vector<Track> found;
		base::flat_set<int> replaced;
		int cursor = 0;
	};

	void requestForYou(bool soon = true, bool force = false) {
		if (EmptyLook()) {
			return;
		}
		if (Cast::CurrentMode(_session) == Cast::Mode::Host) {
			// v1.4: linked, "For you" is the controlling device's; the own
			// one is made again after the link, with the next new songs.
			return;
		}
		const auto seeds = HistorySeeds();
		if (seeds == _nextSeeds && !force && !currentHome().forYou.empty()) {
			return;
		}
		_nextSeeds = seeds;
		const auto state = std::make_shared<NextBuild>();
		state->generation = ++_forYouGeneration;
		_forYouStarted = crl::now();
		for (auto i = 0; i != std::min(7, int(_history.size())); ++i) {
			state->recent.push_back(_history[i]);
		}
		if (state->recent.empty()) {
			updateHome([](MusicHome::Data &data) {
				data.forYou.clear();
				data.forYouLoading = false;
			});
			return;
		}
		state->replace = !currentHome().forYou.empty();
		if (!state->replace) {
			updateHome([](MusicHome::Data &data) {
				data.forYouLoading = true;
			});
		}
		for (const auto &track : state->recent) {
			const auto artist = MusicCovers::Normalized(MainArtist(track));
			if (!artist.isEmpty()) {
				state->recentArtists.emplace(artist);
			}
		}
		base::call_delayed((state->replace && !soon) ? 10000 : 0, this, [=] {
			if (state->generation == _forYouGeneration) {
				collectGenres(state);
			}
		});
	}

	void collectGenres(std::shared_ptr<NextBuild> state) {
		_forYouStarted = crl::now(); // A step of the build.
		state->genres.resize(state->recent.size());
		state->left = int(state->recent.size());
		for (auto i = 0; i != int(state->recent.size()); ++i) {
			const auto artist = MainArtist(state->recent[i]);
			ArtistGenre(artist, crl::guard(this, [=](QString genre) {
				// An unknown genre is the artist itself: its radio is the
				// same sound.
				state->genres[i] = !genre.isEmpty()
					? genre
					: (u"artist:"_q + MusicCovers::Normalized(artist));
				if (--state->left == 0 && state->generation == _forYouGeneration) {
					buildGroups(state);
				}
			}));
		}
	}

	void buildGroups(std::shared_ptr<NextBuild> state) {
		auto &groups = state->groups;
		for (auto i = 0; i != int(state->recent.size()); ++i) {
			const auto &genre = state->genres[i];
			auto g = ranges::find(groups, genre, &NextBuild::Group::genre);
			if (g == end(groups)) {
				groups.push_back({ .genre = genre });
				g = end(groups) - 1;
			}
			g->share += 1. / state->recent.size();
			const auto artist = MainArtist(state->recent[i]);
			const auto key = MusicCovers::Normalized(artist);
			if (!key.isEmpty()
				&& g->artists.size() < 3
				&& !ranges::any_of(g->artists, [&](const QString &a) {
					return MusicCovers::Normalized(a) == key;
				})) {
				g->artists.push_back(artist);
			}
		}
		ranges::stable_sort(groups, std::greater<>(), &NextBuild::Group::share);
		auto shares = std::vector<double>();
		for (const auto &g : groups) {
			shares.push_back(g.share);
		}
		const auto slots = Apportion(shares, 4);
		auto requests = 0;
		for (auto i = 0; i != int(groups.size()); ++i) {
			groups[i].slots = slots[i];
			if (slots[i] > 0) {
				requests += std::min(2, int(groups[i].artists.size()));
			}
		}
		if (!requests) {
			finishForYou(state);
			return;
		}
		state->left = requests;
		const auto done = crl::guard(this, [=] {
			if (--state->left > 0 || state->generation != _forYouGeneration) {
				return;
			}
			for (auto &g : state->groups) {
				// Shuffled and without repeats.
				std::shuffle(begin(g.pool), end(g.pool), *QRandomGenerator::global());
				auto unique = std::vector<Track>();
				for (const auto &t : g.pool) {
					if (!ranges::any_of(unique, [&](const Track &u) { return SameEntry(u, t); })) {
						unique.push_back(t);
					}
				}
				g.pool = std::move(unique);
			}
			pickNext(state);
		});
		for (auto i = 0; i != int(groups.size()); ++i) {
			if (!groups[i].slots) {
				continue;
			}
			for (auto j = 0; j != std::min(2, int(groups[i].artists.size())); ++j) {
				FindDeezerArtist(groups[i].artists[j], [=](qint64 id) {
					if (!id) {
						done();
						return;
					}
					MusicCovers::Deezer(u"artist/%1/radio"_q.arg(id), { { u"limit"_q, u"25"_q } }, [=](QJsonObject radio) {
						for (auto &track : TracksFromDeezer(radio)) {
							const auto artist = MusicCovers::Normalized(MainArtist(track));
							if (!state->recentArtists.contains(artist)) {
								state->groups[i].pool.push_back(std::move(track));
							}
						}
						done();
					});
				});
			}
		}
	}

	// One more song: in turn between the genres (the larger first), until
	// each has its places; a genre that did not fill its places (no full
	// version found) gives them to the others.
	void pickNext(std::shared_ptr<NextBuild> state) {
		if (state->generation != _forYouGeneration) {
			return;
		}
		_forYouStarted = crl::now(); // A step of the build.
		if (state->found.size() >= 4) {
			finishForYou(state);
			return;
		}
		auto &groups = state->groups;
		auto chosen = -1;
		for (auto k = 0; k != int(groups.size()); ++k) {
			const auto s = (state->cursor + k) % int(groups.size());
			const auto &g = groups[s];
			if (g.taken < g.slots
				&& g.next < int(g.pool.size())
				&& g.tries < 3 + g.slots * 3) {
				chosen = s;
				break;
			}
		}
		if (chosen < 0) {
			auto any = false;
			for (auto &g : groups) {
				if (g.next < int(g.pool.size()) && g.tries < 12) {
					g.slots = 4;
					any = true;
				}
			}
			if (any) {
				base::call_delayed(0, this, [=] { pickNext(state); });
			} else {
				finishForYou(state);
			}
			return;
		}
		state->cursor = chosen + 1;
		auto &group = groups[chosen];
		const auto candidate = group.pool[group.next++];
		const auto same = [&](const Track &t) { return SameEntry(t, candidate); };
		if (ranges::any_of(state->found, same)
			|| (!state->replace && ranges::any_of(currentHome().forYou, same))
			|| _playedNow.contains(SongKey(candidate))) {
			base::call_delayed(0, this, [=] { pickNext(state); });
			return;
		}
		++group.tries;
		const auto accept = [=](Track full) {
			if (state->generation != _forYouGeneration) {
				return;
			}
			// The cover of Deezer (large and sharp) when the found one has
			// none of its own, only when the found song is this one (the
			// search in Telegram may give another song).
			if (full.coverUrl.isEmpty() && SameSongName(full, candidate)) {
				full.coverUrl = candidate.coverUrl;
			}
			++state->groups[chosen].taken;
			state->found.push_back(full);
			if (state->replace) {
				replaceForYouSlot(state, full, crl::now());
			} else {
				updateHome([&](MusicHome::Data &data) {
					data.forYou.push_back(full);
					data.forYouLoading = false;
				});
				pickNext(state);
			}
		};
		// Listened to before: exactly the one that played.
		const auto before = ranges::find_if(_history, same);
		if (before != end(_history)) {
			accept(*before);
			return;
		}
		resolveTrack(candidate, crl::guard(this, [=](std::optional<Track> full) {
			if (full) {
				accept(*full);
			} else {
				pickNext(state);
			}
		}), 2);
	}

	// One tile replaced quietly: when its cover is loaded (3 s at most). The
	// played ones go first, then from the left; the playing one and the
	// ones replaced in this pass stay.
	void replaceForYouSlot(std::shared_ptr<NextBuild> state, Track track, crl::time since) {
		if (state->generation != _forYouGeneration) {
			return;
		}
		if (CoverOf(track).isNull() && crl::now() - since < 3000) {
			base::call_delayed(200, this, [=] {
				replaceForYouSlot(state, track, since);
			});
			return;
		}
		updateHome([&](MusicHome::Data &data) {
			auto &items = data.forYou;
			if (ranges::any_of(items, [&](const Track &t) { return SameEntry(t, track); })) {
				return;
			}
			if (items.size() < 4) {
				items.push_back(track);
				state->replaced.emplace(int(items.size()) - 1);
				return;
			}
			auto free = std::vector<int>();
			for (auto i = 0; i != int(items.size()); ++i) {
				const auto playing = items[i].document
					&& (items[i].document == _currentDocument);
				if (!playing && !state->replaced.contains(i)) {
					free.push_back(i);
				}
			}
			if (free.empty()) {
				return;
			}
			auto slot = free.front();
			for (const auto i : free) {
				if (_playedNow.contains(SongKey(items[i]))) {
					slot = i;
					break;
				}
			}
			items[slot] = track;
			state->replaced.emplace(slot);
		});
		base::call_delayed(250, this, [=] { pickNext(state); });
	}

	void finishForYou(std::shared_ptr<NextBuild> state) {
		if (state->generation != _forYouGeneration) {
			return;
		}
		_forYouBuilt = state->generation;
		updateHome([](MusicHome::Data &data) {
			data.forYouLoading = false;
		});
	}

	// "Плейлисты", as RefreshPlaylistsAsync of the TG Check app: the
	// playlists that really have the artists of the last songs (and the
	// favorite ones), one of each artist starting with the freshest; not
	// enough - the chart of the main genre, then the general one. The last
	// pick is seen at once, a new artist moves out the oldest one, every 6
	// hours the shelf rotates.
	static constexpr auto kPlaylistsShown = 4;
	static constexpr auto kPlaylistMaxSongs = 300;
	static constexpr auto kPlaylistsRotate = 6 * 3600;

	[[nodiscard]] static QString PlaylistsFile() {
		return cWorkingDir() + u"tdata/tgcheck_playlists_pick.json"_q;
	}

	void loadPickedPlaylists() {
		if (EmptyLook()) {
			return;
		}
		auto file = QFile(PlaylistsFile());
		if (!file.open(QIODevice::ReadOnly)) {
			return;
		}
		const auto root = QJsonDocument::fromJson(file.readAll()).object();
		_playlistSeeds = root.value(u"seeds"_q).toString();
		_playlistsPickedAt = TimeId(root.value(u"picked"_q).toDouble());
		auto playlists = std::vector<Playlist>();
		for (const auto &value : root.value(u"list"_q).toArray()) {
			const auto object = value.toObject();
			auto playlist = Playlist();
			playlist.title = object.value(u"title"_q).toString();
			playlist.deezerId = qint64(object.value(u"id"_q).toDouble());
			playlist.coverUrl = object.value(u"cover"_q).toString();
			playlist.subtitle = object.value(u"subtitle"_q).toString();
			playlist.tracks = TracksFromJson(object.value(u"tracks"_q));
			if (playlist.deezerId) {
				playlists.push_back(std::move(playlist));
			}
		}
		updateHome([&](MusicHome::Data &data) {
			data.playlists = std::move(playlists);
		});
	}

	void savePickedPlaylists(const std::vector<Playlist> &playlists) {
		if (EmptyLook()) {
			return;
		}
		auto list = QJsonArray();
		for (const auto &playlist : playlists) {
			list.append(QJsonObject{
				{ u"title"_q, playlist.title },
				{ u"id"_q, double(playlist.deezerId) },
				{ u"cover"_q, playlist.coverUrl },
				{ u"subtitle"_q, playlist.subtitle },
				{ u"tracks"_q, TracksToJson(playlist.tracks) },
			});
		}
		auto file = QFile(PlaylistsFile());
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(QJsonDocument(QJsonObject{
				{ u"seeds"_q, _playlistSeeds },
				{ u"picked"_q, double(_playlistsPickedAt) },
				{ u"list"_q, list },
			}).toJson(QJsonDocument::Compact));
		}
	}

	void requestPlaylists(bool force = false) {
		if (EmptyLook()) {
			return;
		}
		if (currentHome().playlists.empty()) {
			loadPickedPlaylists();
		}
		auto artists = std::vector<QString>();
		const auto addArtist = [&](const QString &name) {
			const auto key = MusicCovers::Normalized(name);
			if (!key.isEmpty()
				&& artists.size() < 8
				&& !ranges::any_of(artists, [&](const QString &a) {
					return MusicCovers::Normalized(a) == key;
				})) {
				artists.push_back(name);
			}
		};
		for (auto i = 0; i != std::min(7, int(_history.size())); ++i) {
			addArtist(MainArtist(_history[i]));
		}
		for (const auto &name : TopArtists(_history, 4)) {
			addArtist(name);
		}
		auto seeds = QString();
		for (const auto &a : artists) {
			seeds += MusicCovers::Normalized(a) + '|';
		}
		const auto rotate = (base::unixtime::now() - _playlistsPickedAt > kPlaylistsRotate);
		if (!force
			&& seeds == _playlistSeeds
			&& !rotate
			&& !currentHome().playlists.empty()) {
			return;
		}
		const auto generation = ++_playlistsGeneration;
		const auto per = std::make_shared<std::vector<std::vector<Playlist>>>(artists.size());
		const auto left = std::make_shared<int>(int(artists.size()));
		const auto chosen = crl::guard(this, [=] {
			if (--*left > 0 || generation != _playlistsGeneration) {
				return;
			}
			choosePlaylists(generation, artists, *per, seeds, rotate);
		});
		if (artists.empty()) {
			++*left;
			chosen();
			return;
		}
		for (auto i = 0; i != int(artists.size()); ++i) {
			FindDeezerArtist(artists[i], [=](qint64 id) {
				if (!id) {
					chosen();
					return;
				}
				MusicCovers::Deezer(u"artist/%1/playlists"_q.arg(id), { { u"limit"_q, u"25"_q } }, [=](QJsonObject root) {
					for (auto &playlist : PlaylistsFromDeezer(root)) {
						if (!playlist.title.startsWith(u"Top "_q, Qt::CaseInsensitive)) {
							(*per)[i].push_back(std::move(playlist));
						}
					}
					chosen();
				});
			});
		}
	}

	void choosePlaylists(
			int generation,
			std::vector<QString> artists,
			std::vector<std::vector<Playlist>> per,
			QString seeds,
			bool rotate) {
		// The more of your artists a playlist has, the higher it is.
		auto hits = base::flat_map<qint64, int>();
		for (const auto &list : per) {
			for (const auto &playlist : list) {
				++hits[playlist.deezerId];
			}
		}
		// Deezer did not answer: the shelf stays as it is.
		if (hits.empty() && !currentHome().playlists.empty() && !artists.empty()) {
			return;
		}
		auto shown = base::flat_set<qint64>();
		for (const auto &playlist : currentHome().playlists) {
			shown.emplace(playlist.deezerId);
		}
		// The shown ones first (or, when it is time to rotate, the not shown
		// ones), then the ones with the artist's name in the title, then by
		// the number of your artists.
		for (auto i = 0; i != int(per.size()); ++i) {
			const auto artist = MusicCovers::Normalized(artists[i]);
			ranges::stable_sort(per[i], [&](const Playlist &a, const Playlist &b) {
				const auto ka = (shown.contains(a.deezerId) == rotate);
				const auto kb = (shown.contains(b.deezerId) == rotate);
				if (ka != kb) {
					return !ka;
				}
				const auto na = MusicCovers::Normalized(a.title).contains(artist);
				const auto nb = MusicCovers::Normalized(b.title).contains(artist);
				if (na != nb) {
					return na;
				}
				return hits[a.deezerId] > hits[b.deezerId];
			});
		}
		// One of each artist in turn, at most 4 tries of each in a round.
		auto queue = std::vector<Playlist>();
		for (auto round = 0; round != 4; ++round) {
			for (const auto &list : per) {
				if (round < int(list.size())) {
					queue.push_back(list[round]);
				}
			}
		}
		const auto picked = std::make_shared<std::vector<Playlist>>();
		const auto tryNext = std::make_shared<Fn<void(std::vector<Playlist>, int, Fn<void()>)>>();
		// Huge collections (1000+ songs) are not about the artist: the
		// number of songs is asked for the ones taken.
		*tryNext = [=](std::vector<Playlist> list, int index, Fn<void()> then) {
			if (generation != _playlistsGeneration) {
				*tryNext = nullptr;
				return;
			}
			if (int(picked->size()) >= kPlaylistsShown || index >= int(list.size())) {
				then();
				return;
			}
			const auto playlist = list[index];
			if (ranges::contains(*picked, playlist.deezerId, &Playlist::deezerId)) {
				(*tryNext)(list, index + 1, then);
				return;
			}
			const auto add = [=](int count) {
				if (count <= 0 || count <= kPlaylistMaxSongs) {
					auto copy = playlist;
					if (count > 0) {
						copy.subtitle = SongsCount(count);
					}
					picked->push_back(copy);
				}
				if (const auto next = *tryNext) {
					next(list, index + 1, then);
				}
			};
			if (!playlist.subtitle.isEmpty()) {
				add(0);
				return;
			}
			MusicCovers::Deezer(u"playlist/%1"_q.arg(playlist.deezerId), { { u"limit"_q, u"1"_q } }, crl::guard(this, [=](QJsonObject full) {
				add(full.value(u"nb_tracks"_q).toInt());
			}));
		};
		const auto publish = crl::guard(this, [=] {
			*tryNext = nullptr;
			if (generation != _playlistsGeneration || picked->empty()) {
				return;
			}
			// Only the chart (Deezer said nothing about the artists): not
			// remembered, the next try picks by them.
			_playlistSeeds = hits.empty() ? QString() : seeds;
			_playlistsPickedAt = base::unixtime::now();
			for (auto &playlist : *picked) {
				for (const auto &known : currentHome().playlists) {
					if (known.deezerId == playlist.deezerId) {
						playlist.tracks = known.tracks;
					}
				}
			}
			savePickedPlaylists(*picked);
			auto now = base::flat_set<qint64>();
			for (const auto &playlist : *picked) {
				now.emplace(playlist.deezerId);
			}
			// The same playlists in another order: the shelf is not redrawn.
			if (now != shown) {
				updateHome([&](MusicHome::Data &data) {
					data.playlists = *picked;
				});
			}
			prefetchPlaylists();
		});
		const auto chart = crl::guard(this, [=] {
			if (int(picked->size()) >= kPlaylistsShown) {
				publish();
				return;
			}
			MusicCovers::Deezer(u"chart/0/playlists"_q, { { u"limit"_q, u"8"_q } }, crl::guard(this, [=](QJsonObject root) {
				if (const auto next = *tryNext) {
					next(PlaylistsFromDeezer(root), 0, publish);
				}
			}));
		});
		const auto genre = crl::guard(this, [=] {
			if (int(picked->size()) >= kPlaylistsShown) {
				publish();
				return;
			}
			// The main genre of the last artists (known ones only).
			auto counts = base::flat_map<QString, int>();
			for (const auto &artist : artists) {
				const auto i = Genres().find(MusicCovers::Normalized(artist));
				if (i != end(Genres()) && !i->second.isEmpty()) {
					++counts[i->second];
				}
			}
			auto main = QString();
			auto best = 0;
			for (const auto &[name, count] : counts) {
				if (count > best) {
					best = count;
					main = name;
				}
			}
			if (main.isEmpty()) {
				chart();
				return;
			}
			MusicCovers::Deezer(u"genre"_q, {}, crl::guard(this, [=](QJsonObject root) {
				auto id = qint64(-1);
				for (const auto &value : root.value(u"data"_q).toArray()) {
					const auto object = value.toObject();
					if (!object.value(u"name"_q).toString().compare(main, Qt::CaseInsensitive)) {
						id = qint64(object.value(u"id"_q).toDouble());
						break;
					}
				}
				if (id < 0) {
					chart();
					return;
				}
				MusicCovers::Deezer(u"chart/%1/playlists"_q.arg(id), { { u"limit"_q, u"8"_q } }, crl::guard(this, [=](QJsonObject list) {
					if (const auto next = *tryNext) {
						next(PlaylistsFromDeezer(list), 0, chart);
					}
				}));
			}));
		});
		(*tryNext)(queue, 0, genre);
	}

	// Mixes, as MusicMixes of the TG Check app: "Настроение дня" from what was
	// played during the last day (its own for the part of the day) and
	// "Микс 1..3" from the favorite artists. New songs of the artists' Deezer
	// radio mixed with known ones (every third), no repeated titles, at most
	// 30 songs; less than 10 songs is not a mix.
	static constexpr auto kMixSize = 30;
	static constexpr auto kMixMin = 10;

	[[nodiscard]] static QString MainArtist(const Track &track) {
		return track.performer.section(',', 0, 0).section('&', 0, 0)
			.section(u" feat"_q, 0, 0).section(u" ft."_q, 0, 0).trimmed();
	}

	[[nodiscard]] std::vector<QString> TopArtists(
			const std::vector<Track> &tracks,
			int count) const {
		auto plays = std::vector<std::pair<QString, int>>();
		for (const auto &track : tracks) {
			const auto name = MainArtist(track);
			if (name.isEmpty()) {
				continue;
			}
			const auto key = MusicCovers::Normalized(name);
			const auto i = ranges::find_if(plays, [&](const auto &pair) {
				return MusicCovers::Normalized(pair.first) == key;
			});
			if (i == end(plays)) {
				plays.emplace_back(name, 1);
			} else {
				++i->second;
			}
		}
		ranges::stable_sort(plays, std::greater<>(), &std::pair<QString, int>::second);
		auto result = std::vector<QString>();
		for (const auto &[name, count_] : plays) {
			if (int(result.size()) == count) {
				break;
			}
			result.push_back(name);
		}
		return result;
	}

	// Songs of the artists' radio mixed with the known songs.
	void pickMix(
			std::vector<QString> seeds,
			std::vector<Track> known,
			int knownCount,
			uint seed,
			Fn<void(std::vector<Track>)> done) {
		if (seeds.empty()) {
			done({});
			return;
		}
		const auto pools = std::make_shared<std::vector<Track>>();
		const auto left = std::make_shared<int>(int(seeds.size()));
		const auto finish = crl::guard(this, [=] {
			if (--*left > 0) {
				return;
			}
			auto generator = std::mt19937(seed);
			auto fresh = *pools;
			std::shuffle(begin(fresh), end(fresh), generator);
			auto old = known;
			std::shuffle(begin(old), end(old), generator);
			if (int(old.size()) > knownCount) {
				old.resize(knownCount);
			}
			auto list = std::vector<Track>();
			auto freshIndex = 0;
			auto oldIndex = 0;
			while (freshIndex < int(fresh.size()) || oldIndex < int(old.size())) {
				const auto takeOld = ((list.size() % 3 == 2) && oldIndex < int(old.size()))
					|| freshIndex >= int(fresh.size());
				const auto next = takeOld ? old[oldIndex++] : fresh[freshIndex++];
				const auto title = MusicCovers::Normalized(next.title);
				if (title.isEmpty() || _mixTitles.contains(title)) {
					continue;
				}
				_mixTitles.emplace(title);
				list.push_back(next);
				if (int(list.size()) == kMixSize) {
					break;
				}
			}
			done(std::move(list));
		});
		for (const auto &name : seeds) {
			MusicCovers::Deezer(u"search/artist"_q, { { u"q"_q, name }, { u"limit"_q, u"1"_q } }, [=](QJsonObject root) {
				const auto found = root.value(u"data"_q).toArray();
				const auto id = found.isEmpty()
					? qint64(0)
					: qint64(found.first().toObject().value(u"id"_q).toDouble());
				if (!id) {
					finish();
					return;
				}
				MusicCovers::Deezer(u"artist/%1/radio"_q.arg(id), { { u"limit"_q, u"25"_q } }, [=](QJsonObject radio) {
					auto tracks = TracksFromDeezer(radio);
					pools->insert(end(*pools), tracks.begin(), tracks.end());
					finish();
				});
			});
		}
	}

	// Nothing listened yet: the popular songs of the genres, so the first
	// entry has what to play; the own mixes come after three songs.
	void loadStarterMixes() {
		if (EmptyLook()) {
			return;
		}
		const auto generation = ++_mixGeneration;
		_starterMixes = true;
		publishMixes();
		struct Genre {
			int id = 0;
			QString title;
			QColor from;
			QColor to;
		};
		const auto genres = std::vector<Genre>{
			{ 132, Window::Tr(u"Поп"_q), QColor(0xC0, 0x56, 0x8A), QColor(0x8E, 0x6B, 0xF5) },
			{ 116, Window::Tr(u"Хип-хоп"_q), QColor(0xE0, 0x6C, 0x4A), QColor(0xC2, 0x3B, 0x5B) },
			{ 152, Window::Tr(u"Рок"_q), QColor(0x2A, 0x8B, 0xC9), QColor(0x2F, 0xA8, 0x8E) },
			{ 113, Window::Tr(u"Танцевальная"_q), QColor(0x5B, 0x5F, 0xD6), QColor(0x8E, 0x4B, 0xC9) },
			{ 106, Window::Tr(u"Электронная"_q), QColor(0x1F, 0x9A, 0xA8), QColor(0x3A, 0x55, 0xC8) },
		};
		const auto all = std::make_shared<std::vector<Playlist>>(genres.size());
		const auto left = std::make_shared<int>(int(genres.size()));
		for (auto i = 0; i != int(genres.size()); ++i) {
			const auto genre = genres[i];
			MusicCovers::Deezer(u"chart/%1/tracks"_q.arg(genre.id), { { u"limit"_q, u"30"_q } }, crl::guard(this, [=](QJsonObject root) {
				if (generation != _mixGeneration) {
					return;
				}
				(*all)[i] = Playlist{
					.title = genre.title,
					.label = Window::Tr(u"МИКС"_q),
					.tracks = TracksFromDeezer(root),
					.from = genre.from,
					.to = genre.to,
				};
				if (--*left > 0) {
					return;
				}
				auto built = std::vector<Playlist>();
				auto covers = base::flat_set<QString>();
				for (auto &mix : *all) {
					auto &tracks = mix.tracks;
					if (int(tracks.size()) < kMixMin) {
						continue;
					}
					// The charts share songs: each cover is another one.
					const auto first = ranges::find_if(tracks, [&](const Track &t) {
						return !covers.contains(SongKey(t));
					});
					if (first != end(tracks)) {
						std::rotate(begin(tracks), first, first + 1);
					}
					covers.emplace(SongKey(tracks.front()));
					mix.subtitle = MainArtist(tracks[0]) + u", "_q + MainArtist(tracks[1]);
					built.push_back(std::move(mix));
				}
				if (!built.empty()) {
					_builtMixes = std::move(built);
					publishMixes();
				}
			}));
		}
	}

	void rebuildMixes() {
		if (EmptyLook()) {
			return;
		}
		if (_history.size() < 3) {
			loadStarterMixes();
			return;
		}
		_starterMixes = false;
		const auto generation = ++_mixGeneration;
		_mixTitles.clear();
		_builtMixes.clear();
		const auto now = QDateTime::currentDateTime();
		const auto hour = now.time().hour();
		const auto part = (hour >= 5 && hour < 12)
			? Window::Tr(u"Утро"_q)
			: (hour >= 12 && hour < 18)
			? Window::Tr(u"День"_q)
			: (hour >= 18 && hour < 23)
			? Window::Tr(u"Вечер"_q)
			: Window::Tr(u"Ночь"_q);
		const auto day = uint(now.date().toJulianDay());

		// The mood of the day.
		auto today = std::vector<Track>();
		const auto since = base::unixtime::now() - 24 * 3600;
		for (const auto &track : _history) {
			if (track.playedAt >= since) {
				today.push_back(track);
			}
		}
		if (today.size() < 5) {
			today = std::vector<Track>(
				_history.begin(),
				_history.begin() + std::min(size_t(10), _history.size()));
		}
		const auto moodSeeds = TopArtists(today, 4);
		const auto top = TopArtists(_history, 9);
		const auto publish = crl::guard(this, [=] {
			if (generation != _mixGeneration) {
				return;
			}
			publishMixes();
		});
		pickMix(moodSeeds, today, 6, day * 7 + uint(hour / 6), [=](std::vector<Track> tracks) {
			if (generation != _mixGeneration) {
				return;
			}
			if (int(tracks.size()) >= kMixMin) {
				auto who = QStringList();
				for (auto i = 0; i != std::min(2, int(moodSeeds.size())); ++i) {
					who.push_back(moodSeeds[i]);
				}
				_builtMixes.push_back(Playlist{
					.title = Window::Tr(u"Настроение дня"_q),
					.subtitle = part + u" · "_q + who.join(u", "_q),
					.label = Window::Tr(u"ПОДБОРКА ДНЯ"_q),
					.tracks = std::move(tracks),
					.from = QColor(0xC0, 0x56, 0x8A),
					.to = QColor(0x8E, 0x6B, 0xF5),
				});
				publish();
			}
			// Three mixes by groups of the favorite artists.
			const auto colors = std::array<std::pair<QColor, QColor>, 3>{ {
				{ QColor(0xE0, 0x6C, 0x4A), QColor(0xC2, 0x3B, 0x5B) },
				{ QColor(0x2A, 0x8B, 0xC9), QColor(0x2F, 0xA8, 0x8E) },
				{ QColor(0x5B, 0x5F, 0xD6), QColor(0x8E, 0x4B, 0xC9) },
			} };
			const auto groups = std::min(3, int(top.size() + 2) / 3);
			for (auto g = 0; g != groups; ++g) {
				auto seeds = std::vector<QString>(
					top.begin() + g * 3,
					top.begin() + std::min(int(top.size()), g * 3 + 3));
				auto known = std::vector<Track>();
				for (const auto &track : _history) {
					if (ranges::any_of(seeds, [&](const QString &s) {
						return MusicCovers::Normalized(MainArtist(track)) == MusicCovers::Normalized(s);
					})) {
						known.push_back(track);
					}
				}
				pickMix(seeds, known, kMixSize / 3, day * 31 + uint(g), [=](std::vector<Track> tracks) {
					if (generation != _mixGeneration || int(tracks.size()) < kMixMin) {
						return;
					}
					auto who = QStringList();
					for (auto i = 0; i != std::min(2, int(seeds.size())); ++i) {
						who.push_back(seeds[i]);
					}
					_builtMixes.push_back(Playlist{
						.title = Window::Tr(u"Микс %1"_q).arg(g + 1),
						.subtitle = who.join(u", "_q),
						.label = Window::Tr(u"МИКС"_q),
						.tracks = std::move(tracks),
						.from = colors[g].first,
						.to = colors[g].second,
					});
					publish();
				});
			}
		});
	}

	// Every word of the query is in the artist or the title.
	[[nodiscard]] static bool MatchesQuery(const Track &track, const QString &query) {
		const auto text = (track.performer + ' ' + track.title).toLower().replace(QChar(0x0451), QChar(0x0435));
		static const auto words = QRegularExpression(u"[\\p{L}\\p{N}]+"_q);
		auto i = words.globalMatch(query.toLower().replace(QChar(0x0451), QChar(0x0435)));
		auto any = false;
		while (i.hasNext()) {
			any = true;
			if (!text.contains(i.next().captured())) {
				return false;
			}
		}
		return any;
	}

	[[nodiscard]] static bool ExactSame(const Track &a, const Track &b) {
		if (a.document && a.document == b.document) {
			return true;
		}
		return MusicCovers::Normalized(a.title) == MusicCovers::Normalized(b.title)
			&& MusicCovers::Normalized(a.performer) == MusicCovers::Normalized(b.performer)
			&& std::abs(a.duration - b.duration) <= 1000;
	}

	// The bots' songs round by round: one of each bot (better bots first),
	// up to five of each, no exact copies.
	[[nodiscard]] static std::vector<Track> Interleave(
			const std::vector<std::pair<int, std::vector<Track>>> &answers,
			const std::vector<Track> &history) {
		auto sorted = answers;
		ranges::stable_sort(sorted, ranges::less(), [](const auto &pair) {
			return pair.first;
		});
		auto next = std::vector<int>(sorted.size(), 0);
		auto taken = std::vector<int>(sorted.size(), 0);
		auto result = std::vector<Track>();
		const auto dup = [&](const Track &t) {
			return ranges::any_of(result, [&](const Track &r) { return ExactSame(r, t); })
				|| ranges::any_of(history, [&](const Track &h) { return ExactSame(h, t); });
		};
		for (auto progress = true; progress && result.size() < 40;) {
			progress = false;
			for (auto b = 0; b != int(sorted.size()); ++b) {
				const auto &songs = sorted[b].second;
				if (taken[b] >= 5 || result.size() >= 40) {
					continue;
				}
				while (next[b] < int(songs.size()) && dup(songs[next[b]])) {
					++next[b];
				}
				if (next[b] >= int(songs.size())) {
					continue;
				}
				result.push_back(songs[next[b]++]);
				++taken[b];
				progress = true;
			}
		}
		// With a cover first.
		ranges::stable_sort(result, ranges::less(), [](const Track &t) {
			return (t.document && t.document->hasThumbnail()) ? 0 : 1;
		});
		return result;
	}

	void runSearch() {
		runSearchFor(_search->getLastText().trimmed());
	}

	void runSearchFor(const QString &query) {
		// v2.0: into the search and back out of it: the light passage.
		if (!_switching
			&& (currentHome().query.isEmpty() != query.isEmpty())) {
			switchSection(0, [&] {
				runSearchFor(query);
			});
			return;
		}
		auto history = std::vector<Track>();
		if (query.size() >= 2) {
			for (const auto &track : _history) {
				if (MatchesQuery(track, query)) {
					history.push_back(track);
					if (history.size() == 6) {
						break;
					}
				}
			}
		}
		updateHome([&](MusicHome::Data &data) {
			data.query = query;
			data.foundHistory = history;
			data.foundTelegram.clear();
			data.foundDeezer.clear();
			data.foundBots.clear();
			data.searching = (query.size() >= 2);
			data.opened = std::nullopt;
		});
		if (query.size() < 2) {
			return;
		}
		// The bots one after another, their answers shown as they come.
		const auto answers = std::make_shared<std::vector<std::pair<int, std::vector<Track>>>>();
		const auto index = std::make_shared<int>(0);
		SearchBots(_session, QPointer<QObject>(this), query, 12, [=](std::vector<Track> tracks) {
			if (currentHome().query != query) {
				return false;
			}
			auto songs = std::vector<Track>();
			for (auto &track : tracks) {
				if (track.duration <= 0 || track.duration >= 60 * crl::time(1000)) {
					songs.push_back(std::move(track));
				}
			}
			answers->emplace_back((*index)++, std::move(songs));
			auto interleaved = Interleave(*answers, history);
			updateHome([&](MusicHome::Data &data) {
				data.foundBots = std::move(interleaved);
			});
			return true;
		}, crl::guard(this, [=] {
			if (currentHome().query != query) {
				return;
			}
			// Then Telegram: the songs of the chats and channels that are
			// not shown above yet, with a cover first.
			const auto request = Api::PrepareGlobalMediaRequest(
				_session,
				0,
				Data::MessagePosition(),
				Storage::SharedMediaType::MusicFile,
				query);
			if (!request) {
				updateHome([](MusicHome::Data &data) { data.searching = false; });
				return;
			}
			_session->api().request(
				std::move(*request)
			).done(crl::guard(this, [=](const MTPmessages_Messages &result) {
				if (currentHome().query != query) {
					return;
				}
				const auto &shown = currentHome();
				auto found = std::vector<Track>();
				const auto parsed = Api::ParseGlobalMediaResult(_session, result, false);
				for (const auto &position : parsed.messageIds) {
					const auto item = _session->data().message(position.fullId);
					const auto track = item ? TrackFromItem(item) : std::nullopt;
					if (!track
						|| (track->duration > 0 && track->duration < 60 * crl::time(1000))) {
						continue;
					}
					const auto same = [&](const Track &t) {
						return SameEntry(t, *track) || ExactSame(t, *track);
					};
					if (ranges::any_of(found, same)
						|| ranges::any_of(shown.foundHistory, same)
						|| ranges::any_of(shown.foundBots, same)) {
						continue;
					}
					found.push_back(*track);
					if (found.size() == 20) {
						break;
					}
				}
				ranges::stable_sort(found, ranges::less(), [](const Track &t) {
					return (t.document && t.document->hasThumbnail()) ? 0 : 1;
				});
				updateHome([&](MusicHome::Data &data) {
					data.foundTelegram = std::move(found);
					data.searching = false;
				});
			})).fail(crl::guard(this, [=] {
				updateHome([](MusicHome::Data &data) { data.searching = false; });
			})).send();
		}));
	}

	// The mixes and, first, the playlists the user added.
	void publishMixes() {
		auto mixes = _builtMixes;
		ranges::stable_sort(mixes, std::less<>(), [](const Playlist &mix) {
			return mix.label == Window::Tr(u"ПОДБОРКА ДНЯ"_q) ? 0 : 1;
		});
		auto all = _imported;
		all.insert(end(all), mixes.begin(), mixes.end());
		const auto starter = _starterMixes && _imported.empty();
		const auto built = !_builtMixes.empty();
		updateHome([&](MusicHome::Data &data) {
			data.mixes = std::move(all);
			data.mixesStarter = starter;
			if (built) {
				data.mixesLoading = false;
			}
		});
	}

	[[nodiscard]] static QString ImportedFile() {
		return cWorkingDir() + u"tdata/tgcheck_playlists.json"_q;
	}

	void loadImported() {
		if (EmptyLook()) {
			return;
		}
		auto file = QFile(ImportedFile());
		if (!file.open(QIODevice::ReadOnly)) {
			return;
		}
		for (const auto &value : QJsonDocument::fromJson(file.readAll()).array()) {
			const auto object = value.toObject();
			auto playlist = Playlist();
			playlist.title = object.value(u"title"_q).toString();
			playlist.subtitle = object.value(u"subtitle"_q).toString();
			playlist.label = Window::Tr(u"ПЛЕЙЛИСТ"_q);
			playlist.coverUrl = object.value(u"cover"_q).toString();
			playlist.link = object.value(u"link"_q).toString();
			playlist.imported = true;
			playlist.from = QColor(object.value(u"from"_q).toString());
			playlist.to = QColor(object.value(u"to"_q).toString());
			for (const auto &song : object.value(u"songs"_q).toArray()) {
				const auto t = song.toObject();
				auto track = Track();
				track.title = t.value(u"t"_q).toString();
				track.performer = t.value(u"a"_q).toString();
				track.coverUrl = t.value(u"c"_q).toString();
				track.duration = crl::time(t.value(u"d"_q).toDouble());
				playlist.tracks.push_back(track);
			}
			if (!playlist.tracks.empty()) {
				_imported.push_back(std::move(playlist));
			}
		}
	}

	void saveImported() {
		if (EmptyLook()) {
			return;
		}
		auto list = QJsonArray();
		for (const auto &playlist : _imported) {
			if (playlist.link.startsWith(HeardPrefix())) {
				continue;
			}
			auto songs = QJsonArray();
			for (const auto &track : playlist.tracks) {
				songs.append(QJsonObject{
					{ u"t"_q, track.title },
					{ u"a"_q, track.performer },
					{ u"c"_q, track.coverUrl },
					{ u"d"_q, double(track.duration) },
				});
			}
			list.append(QJsonObject{
				{ u"title"_q, playlist.title },
				{ u"subtitle"_q, playlist.subtitle },
				{ u"cover"_q, playlist.coverUrl },
				{ u"link"_q, playlist.link },
				{ u"from"_q, playlist.from.name() },
				{ u"to"_q, playlist.to.name() },
				{ u"songs"_q, songs },
			});
		}
		auto file = QFile(ImportedFile());
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(QJsonDocument(list).toJson(QJsonDocument::Compact));
		}
	}

	[[nodiscard]] static QString HeardPrefix() {
		return u"heard:"_q;
	}

	// One playlist for each source of the music of the computer, apart
	// from the playlists added from the same service.
	void loadHeard() {
		if (EmptyLook()) {
			return;
		}
		_imported.erase(ranges::remove_if(_imported, [](const Playlist &p) {
			return p.link.startsWith(HeardPrefix());
		}), end(_imported));
		auto at = 0;
		for (const auto &list : SystemMusic::Heard()) {
			auto playlist = Playlist();
			playlist.title = Window::Tr(u"%1 · на компьютере"_q).arg(list.source);
			playlist.subtitle = SongsCount(int(list.songs.size()));
			playlist.label = Window::Tr(u"ПЛЕЙЛИСТ"_q);
			playlist.link = HeardPrefix() + list.source;
			playlist.imported = true;
			const auto hue = int(qHash(list.source) % 360);
			playlist.from = QColor::fromHsv(hue, 150, 200);
			playlist.to = QColor::fromHsv((hue + 40) % 360, 170, 150);
			for (const auto &song : list.songs) {
				auto track = Track();
				track.title = song.title;
				track.performer = song.performer;
				track.coverUrl = song.cover;
				track.duration = song.duration;
				playlist.tracks.push_back(track);
				if (playlist.coverUrl.isEmpty()) {
					playlist.coverUrl = song.cover;
				}
			}
			_imported.insert(begin(_imported) + (at++), std::move(playlist));
		}
	}

	void addImported(MusicImport::Result result) {
		auto playlist = Playlist();
		playlist.title = result.title;
		playlist.subtitle = result.source + u" · "_q + SongsCount(int(result.songs.size()));
		playlist.label = Window::Tr(u"ПЛЕЙЛИСТ"_q);
		playlist.coverUrl = result.cover;
		playlist.link = result.link;
		playlist.imported = true;
		// The colors of the tile: from the title, the same every time.
		const auto hue = int(qHash(result.title) % 360);
		playlist.from = QColor::fromHsv(hue, 150, 200);
		playlist.to = QColor::fromHsv((hue + 40) % 360, 170, 150);
		for (const auto &song : result.songs) {
			auto track = Track();
			track.title = song.title;
			track.performer = song.performer;
			track.coverUrl = song.cover.isEmpty() ? result.cover : song.cover;
			track.duration = song.duration;
			playlist.tracks.push_back(track);
		}
		// Added already: the songs are updated.
		const auto known = playlist.link.isEmpty()
			? end(_imported)
			: ranges::find(_imported, playlist.link, &Playlist::link);
		if (known != end(_imported)) {
			*known = playlist;
		} else {
			_imported.insert(begin(_imported), playlist);
		}
		saveImported();
		publishMixes();
		_controller->showToast(Window::Tr(u"«%1» добавлен"_q).arg(playlist.title));
		openPlaylist(playlist);
	}

	void showImportBox() {
		// A copied link to music is put in by itself.
		const auto copied = QGuiApplication::clipboard()->text().trimmed();
		const auto initial = MusicImport::IsMusicLink(copied) ? copied : QString();
		const auto weak = QPointer<MusicPage>(this);
		_controller->show(Box([=](not_null<Ui::GenericBox*> box) {
			box->setTitle(rpl::single(Window::Tr(u"Добавить плейлист"_q)));
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(Window::Tr(u"Ссылка на открытый плейлист Spotify, Яндекс Музыки, Deezer или YouTube — или список песен: «Исполнитель — Название», по одной в строке."_q)),
				st::boxLabel));
			const auto field = box->addRow(object_ptr<Ui::InputField>(
				box,
				st::newGroupDescription,
				Ui::InputField::Mode::MultiLine,
				rpl::single(Window::Tr(u"Ссылка или список песен"_q)),
				initial));
			const auto status = box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				QString(),
				st::boxLabel));
			const auto busy = std::make_shared<bool>(false);
			const auto weakBox = QPointer<Ui::GenericBox>(box.get());
			const auto submit = [=] {
				if (*busy) {
					return;
				}
				*busy = true;
				status->setTextColorOverride(st::windowSubTextFg->c);
				status->setText(Window::Tr(u"Загружаем плейлист…"_q));
				MusicImport::Import(field->getLastText(), [=](MusicImport::Result result) {
					if (const auto strong = weak.data()) {
						strong->addImported(std::move(result));
					}
					if (const auto strong = weakBox.data()) {
						strong->closeBox();
					}
				}, crl::guard(box, [=](QString error) {
					*busy = false;
					status->setTextColorOverride(st::attentionButtonFg->c);
					status->setText(error);
				}));
			};
			field->submits(
			) | rpl::on_next([=](Qt::KeyboardModifiers) {
				submit();
			}, field->lifetime());
			box->setFocusCallback([=] { field->setFocusFast(); });
			box->addButton(rpl::single(Window::Tr(u"Добавить"_q)), submit);
			box->addButton(rpl::single(Window::Tr(u"Отмена"_q)), [=] { box->closeBox(); });
		}));
	}

	// Songs put into the user's own playlist: the name (the first song
	// found in Deezer), a link to a song, an album or a playlist, or a list.
	void appendToPlaylist(const Playlist &target, std::vector<Track> songs) {
		const auto i = ranges::find_if(_imported, [&](const Playlist &p) {
			return (p.link == target.link) && (p.title == target.title);
		});
		if (i == end(_imported) || songs.empty()) {
			return;
		}
		loadRemoved();
		auto &removed = _removed[PlaylistKey(*i)];
		auto added = 0;
		auto last = QString();
		for (auto &song : songs) {
			const auto key = TrackKey(song);
			removed.remove(key);
			const auto known = ranges::any_of(i->tracks, [&](const Track &t) {
				return TrackKey(t) == key;
			});
			if (known) {
				continue;
			}
			last = song.performer.isEmpty()
				? song.title
				: (song.performer + u" — "_q + song.title);
			i->tracks.push_back(std::move(song));
			++added;
		}
		saveRemoved();
		if (!added) {
			_controller->showToast(Window::Tr(u"Эти песни уже есть в плейлисте"_q));
			return;
		}
		const auto source = i->subtitle.section(u" · "_q, 0, 0);
		i->subtitle = (i->subtitle.contains(u" · "_q) ? (source + u" · "_q) : QString())
			+ SongsCount(int(i->tracks.size()));
		saveImported();
		publishMixes();
		const auto updated = *i;
		updateHome([&](MusicHome::Data &data) {
			if (data.opened
				&& data.opened->link == updated.link
				&& data.opened->title == updated.title) {
				data.opened = updated;
			}
		});
		_controller->showToast((added == 1)
			? Window::Tr(u"Добавлено: %1"_q).arg(last)
			: Window::Tr(u"Добавлено песен: %1"_q).arg(added));
	}

	void showAddTrackBox(Playlist target) {
		const auto copied = QGuiApplication::clipboard()->text().trimmed();
		const auto initial = MusicImport::IsMusicLink(copied) ? copied : QString();
		const auto weak = QPointer<MusicPage>(this);
		_controller->show(Box([=](not_null<Ui::GenericBox*> box) {
			box->setTitle(rpl::single(Window::Tr(u"Добавить трек"_q)));
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(Window::Tr(u"Название песни («Исполнитель — Название») или ссылка на трек Spotify, Яндекс Музыки, Deezer или YouTube."_q)),
				st::boxLabel));
			const auto field = box->addRow(object_ptr<Ui::InputField>(
				box,
				st::newGroupDescription,
				Ui::InputField::Mode::MultiLine,
				rpl::single(Window::Tr(u"Название или ссылка"_q)),
				initial));
			const auto status = box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				QString(),
				st::boxLabel));
			const auto busy = std::make_shared<bool>(false);
			const auto weakBox = QPointer<Ui::GenericBox>(box.get());
			const auto failed = crl::guard(box, [=](QString error) {
				*busy = false;
				status->setTextColorOverride(st::attentionButtonFg->c);
				status->setText(error);
			});
			const auto finish = [=](std::vector<Track> songs) {
				if (const auto strong = weak.data()) {
					strong->appendToPlaylist(target, std::move(songs));
				}
				if (const auto strong = weakBox.data()) {
					strong->closeBox();
				}
			};
			const auto submit = [=] {
				if (*busy) {
					return;
				}
				const auto text = field->getLastText().trimmed();
				if (text.isEmpty()) {
					failed(Window::Tr(u"Введите название песни или вставьте ссылку."_q));
					return;
				}
				*busy = true;
				status->setTextColorOverride(st::windowSubTextFg->c);
				status->setText(Window::Tr(u"Ищем песню…"_q));
				const auto isLink = text.contains(u"://"_q)
					|| MusicImport::IsMusicLink(text);
				if (!isLink && !text.contains('\n')) {
					// One name: the song as Deezer knows it (the cover,
					// the length), else just the name as written.
					MusicCovers::Deezer(u"search"_q, { { u"q"_q, text }, { u"limit"_q, u"1"_q } }, crl::guard(box, [=](QJsonObject root) {
						auto found = TracksFromDeezer(root);
						if (found.empty()) {
							auto parsed = std::vector<Track>();
							const auto parts = text.split(QRegularExpression(u"\\s+[-–—]\\s+"_q));
							auto track = Track();
							if (parts.size() >= 2) {
								track.performer = parts[0].trimmed();
								track.title = parts.mid(1).join(u" - "_q).trimmed();
							} else {
								track.title = text;
							}
							parsed.push_back(track);
							finish(std::move(parsed));
						} else {
							found.resize(1);
							finish(std::move(found));
						}
					}));
					return;
				}
				MusicImport::Import(text, [=](MusicImport::Result result) {
					auto songs = std::vector<Track>();
					for (const auto &song : result.songs) {
						auto track = Track();
						track.title = song.title;
						track.performer = song.performer;
						track.coverUrl = song.cover.isEmpty() ? result.cover : song.cover;
						track.duration = song.duration;
						songs.push_back(track);
					}
					finish(std::move(songs));
				}, failed);
			};
			field->submits(
			) | rpl::on_next([=](Qt::KeyboardModifiers) {
				submit();
			}, field->lifetime());
			box->setFocusCallback([=] { field->setFocusFast(); });
			box->addButton(rpl::single(Window::Tr(u"Добавить"_q)), submit);
			box->addButton(rpl::single(Window::Tr(u"Отмена"_q)), [=] { box->closeBox(); });
		}));
	}

	void loadHistory() {
		if (EmptyLook()) {
			return;
		}
		auto file = QFile(HistoryFile());
		if (!file.open(QIODevice::ReadOnly)) {
			return;
		}
		for (const auto &value : QJsonDocument::fromJson(file.readAll()).array()) {
			const auto object = value.toObject();
			auto track = Track();
			track.id = FullMsgId(
				PeerId(PeerIdHelper(object.value(u"peer"_q).toString().toULongLong())),
				MsgId(object.value(u"msg"_q).toString().toLongLong()));
			track.title = object.value(u"title"_q).toString();
			track.performer = object.value(u"performer"_q).toString();
			track.source = object.value(u"source"_q).toString();
			track.duration = crl::time(object.value(u"duration"_q).toDouble());
			track.playedAt = TimeId(object.value(u"played"_q).toDouble());
			if (!MusicCovers::Healing()) {
				track.coverUrl = object.value(u"cover"_q).toString();
			}
			if (track.id || !track.title.isEmpty()) {
				_history.push_back(track);
			}
		}
		if (MusicCovers::Healing()) {
			// The cover links dropped once (some were of other songs).
			saveHistory();
		}
	}

	// The same song by its names (not the message): artist and title.
	[[nodiscard]] static bool SameSongName(const Track &a, const Track &b) {
		return MusicCovers::SameTitle(a.title, b.title)
			&& MusicCovers::SameArtist(a.performer, b.performer);
	}

	[[nodiscard]] static bool SameEntry(const Track &a, const Track &b) {
		if (a.id && b.id) {
			return a.id == b.id;
		}
		return MusicCovers::Normalized(a.title) == MusicCovers::Normalized(b.title)
			&& MusicCovers::Normalized(MainArtist(a)) == MusicCovers::Normalized(MainArtist(b));
	}

	void recordHistory(Track track) {
		track.playedAt = base::unixtime::now();
		const auto seeds = HistorySeeds();
		_history.erase(ranges::remove_if(_history, [&](const Track &entry) {
			return SameEntry(entry, track);
		}), end(_history));
		_history.insert(begin(_history), track);
		_playedNow.emplace(SongKey(track));
		if (HistorySeeds() != seeds) {
			// New songs listened: "For you" and the playlists follow,
			// quietly, as in C#.
			requestForYou(false);
			requestPlaylists();
			if (_starterMixes && _history.size() >= 3) {
				rebuildMixes();
			}
		}
		if (_history.size() > kHistoryLimit) {
			_history.resize(kHistoryLimit);
		}
		saveHistory();
		_side->setHistory(_history);
	}

	void saveHistory() {
		if (EmptyLook()) {
			return;
		}
		auto list = QJsonArray();
		for (const auto &entry : _history) {
			list.append(QJsonObject{
				{ u"peer"_q, QString::number(entry.id.peer.value) },
				{ u"msg"_q, QString::number(entry.id.msg.bare) },
				{ u"title"_q, entry.title },
				{ u"performer"_q, entry.performer },
				{ u"source"_q, entry.source },
				{ u"duration"_q, double(entry.duration) },
				{ u"played"_q, double(entry.playedAt) },
				{ u"cover"_q, entry.coverUrl },
			});
		}
		auto file = QFile(HistoryFile());
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(QJsonDocument(list).toJson(QJsonDocument::Compact));
		}
	}

	const not_null<SessionController*> _controller;
	const not_null<Main::Session*> _session;
	object_ptr<Ui::InputField> _search;
	object_ptr<Ui::ScrollArea> _scroll;
	const not_null<MusicHome*> _home;
	bool _switching = false;
	object_ptr<MusicSide> _side;
	base::Timer _searchTimer;

	std::vector<Track> _history;
	std::vector<Track> _queue;
	std::vector<Track> _unshuffled; // The order before the shuffle.
	int _queueIndex = -1;
	bool _queueActive = false;
	bool _songWaitsVoice = false;
	std::optional<int> _nextAfterVoice;
	DocumentData *_expectedDocument = nullptr;
	bool _expectedPlayed = false;
	DocumentData *_currentDocument = nullptr;
	FullMsgId _current;
	int _forYouGeneration = 0;
	int _forYouBuilt = 0;
	crl::time _forYouStarted = 0;
	bool _castSwapping = false;
	std::optional<MusicHome::Data> _homePending;
	crl::time _homePendingSince = 0;
	bool _homeWaiting = false;
	bool _cacheLoaded = false;
	bool _chatsFromCache = false;
	bool _starterMixes = false;
	int _chartTries = 0;
	base::Timer _saveCacheTimer{ [=] { saveCache(); } };
	QString _nextSeeds;
	base::flat_set<QString> _playedNow;
	int _playlistsGeneration = 0;
	QString _playlistSeeds;
	TimeId _playlistsPickedAt = 0;

	QRect _mainRect;
	QRect _addRect;
	QRect _refreshRect;
	int _over = 0;
	bool _playlistMode = false;
	rpl::event_stream<> _homeUpdates;
	int _mixGeneration = 0;
	base::flat_set<QString> _mixTitles;
	std::vector<Playlist> _builtMixes;
	std::vector<Playlist> _imported;
	base::flat_map<QString, base::flat_set<QString>> _removed;
	bool _removedLoaded = false;
	base::flat_map<QString, Track> _resolved;
	base::flat_set<QString> _resolving;
	std::vector<std::shared_ptr<Data::DocumentMedia>> _prefetched;

	// The network: a song broken by a lost connection waits for it.
	base::Timer _onlineTimer{ [=] { checkOnline(); } };
	Fn<void()> _afterOnline;
	int _retriedIndex = -1;
	float64 _resumeProgress = 0.;
	// A queue cast from another device: where its first song starts.
	int _castIndex = -1;
	crl::time _castSeek = 0;
	bool _castPause = false;
	// Remote of another device: the position of its song runs on.
	base::Timer _castTimer;
	// Each start of a song of the queue; a stop makes the pending starts
	// (a song being found or its message loaded) do nothing.
	int _startGeneration = 0;
	base::Timer _stallTimer{ [=] { checkStall(); } };
	int64 _stallPosition = -1;
	crl::time _stallSince = 0;

};

void RelayoutMainPublic(not_null<SessionController*> controller) {
	const auto main = controller->content();
	main->resize(main->width() + 1, main->height());
	main->resize(main->width() - 1, main->height());
}

// The side player, as MusicSidePanel of the TG Check app: while a song plays
// and the music page is closed, a card at the right of the chat with search,
// songs, the player and "Слушают в чатах"; it folds into a narrow strip.
class MusicSidePanel final : public Ui::RpWidget {
public:
	MusicSidePanel(QWidget *parent, not_null<SessionController*> controller)
	: RpWidget(parent)
	, _controller(controller)
	, _session(&controller->session())
	, _search(this, st::dialogsFilter, rpl::single(Window::Tr(u"Найти песню…"_q)))
	, _searchTimer([=] { runSearch(); })
	, _peekTimer([=] { peekTimeout(); })
	, _hideTimer([=] { applyVisibility(); }) {
		setObjectName(u"tgcheck_music_side"_q);
		setMouseTracking(true);
		auto settings = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat);
		_collapsed = settings.value(u"side_collapsed"_q, false).toBool();
		_widthUnits = std::clamp(
			settings.value(u"side_width"_q, kWidthDefault).toInt(),
			kWidthMin,
			kWidthMax);
		_playerExtraUnits = std::clamp(
			settings.value(u"side_player_extra"_q, 0).toInt(),
			0,
			420);
		for (auto &[key, shown] : _sections) {
			shown = settings.value(u"side_show_"_q + key, true).toBool();
		}
		// The main widget reads it to make room at the right of the chat.
		setProperty("panelWidth", panelWidth());
		_search->changes() | rpl::on_next([=] {
			_searchTimer.callOnce(kSearchDelay);
		}, lifetime());
		MusicCovers::Updates() | rpl::on_next([=] { update(); }, lifetime());
		_session->downloaderTaskFinished() | rpl::on_next([=] { update(); }, lifetime());
		_session->data().savedMusic().changed() | rpl::on_next([=] { update(); }, lifetime());
		Core::App().settings().playerRepeatModeValue() | rpl::on_next([=] { update(); }, lifetime());
		Cast::Changes() | rpl::on_next([=] { update(); }, lifetime());
		// The strip repaints only its track line on each frame of the wave:
		// the whole player every frame made the wave stutter.
		_spin.init([=] { update(); });
		_waves.init([=] {
			// Every frame (only the line is repainted, it is cheap): a
			// 40 fps cut made the steps between frames uneven, a stutter.
			// The line of the lyrics fills on these frames too.
			if (waveArea()) {
				update(_wavesRect);
				for (const auto &rect : { _lyricsRect, _badgeRect, _stripRect }) {
					if (!rect.isEmpty()) {
						update(rect);
					}
				}
			} else if (!_lyricsRect.isEmpty()) {
				update(_lyricsRect);
			} else {
				update();
			}
		});
		Lyrics::Updates() | rpl::on_next([=] { update(); }, lifetime());
		setupPlayer();
		hide();
	}

	[[nodiscard]] int targetWidth() const {
		return strip() ? Px(62) : fullWidth();
	}
	[[nodiscard]] int panelWidth() const {
		if (_appearTo == 0. && !_appear.animating()) {
			return 0;
		}
		// Not zero while it moves: a card without a width is not placed.
		return std::max(int(std::round(
			_width.value(targetWidth()) * _appear.value(_appearTo))), 1);
	}

	void refreshVisibility() {
		const auto shown = _active && !MusicPageShown(_controller);
		if (shown) {
			_hideTimer.cancel();
			if (isHidden()) {
				if (base::take(_coveredByPage)) {
					// The page above is gone: the player was there all along.
					_appear.stop();
					_appearTo = 1.;
				}
				show();
				applyAppear();
			}
			animateAppear(true);
		} else if (!isHidden()) {
			// Between two songs the player is stopped for a moment: the
			// panel stays, it used to hide and open again on every song.
			_coveredByPage = _active && MusicPageShown(_controller);
			_hideTimer.callOnce(MusicPageShown(_controller) ? 0 : 1500);
		}
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		_search->setVisible(!strip()
			&& width() > Px(200)
			&& !property("boardTop").toBool());
		if (!strip()) {
			// Room for the fold arrow (and the pin while peeking) at the
			// right: the field covered the arrow before.
			const auto buttons = Px(34) + Px(32) + (_peek ? Px(32) : 0);
			_search->resizeToWidth(fullWidth() - Px(28) - buttons);
			_search->moveToLeft(
				Px(14) + (onLeft() ? buttons : 0) + contentShift(),
				Px(14));
		}
	}

	// Moved to the other side of the chat (the board): the buttons too.
	void moveEvent(QMoveEvent *e) override {
		const auto left = onLeft();
		if (left != _wasLeft) {
			_wasLeft = left;
			resizeEvent(nullptr);
			update();
		}
	}

	void enterEventHook(QEnterEvent *e) override {
		_peekTimer.cancel();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		_lyricsRect = _badgeRect = _stripRect = QRect();
		p.fillRect(e->rect(), CardsOuterColor());
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(rect()), Px(14), Px(14));
		if (_appear.animating()) {
			const auto k = _appear.value(_appearTo);
			p.setOpacity(k * k);
			if (boardTop()) {
				p.translate(0, height() - Px(76));
			}
		} else if (!boardTop() && _width.animating() && _widthTo != _widthFrom) {
			const auto k = std::clamp(
				(_width.value(_widthTo) - _widthFrom)
					/ double(_widthTo - _widthFrom),
				0.,
				1.);
			p.setOpacity(0.15 + 0.85 * k * k * (3. - 2. * k));
		}
		if (property("boardTop").toBool()) {
			// Taken to the top of the window (the board mode).
			_search->hide();
			paintTopBar(p);
		} else if (strip()) {
			paintStrip(p);
		} else {
			// Glued to the outer edge while it opens: the panel opens
			// towards the chat from either side.
			const auto shift = contentShift();
			const auto first = _hits.size();
			p.translate(shift, 0);
			paintFull(p);
			p.translate(-shift, 0);
			for (auto i = first; i != _hits.size(); ++i) {
				_hits[i].rect.translate(shift, 0);
			}
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton
			&& !strip()
			&& !boardTop()
			&& _playerEdge.contains(e->pos())) {
			_resizingPlayer = true;
			_resizeFromY = e->globalPosition().toPoint().y();
			_resizeFromExtra = std::min(Px(_playerExtraUnits), _playerExtraMax);
			return;
		}
		if (e->button() == Qt::LeftButton && overResizeEdge(e->pos())) {
			_resizing = true;
			_resizeFromX = e->globalPosition().toPoint().x();
			_resizeFromWidth = fullWidth();
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		if (_resizingPlayer) {
			const auto dy = _resizeFromY - e->globalPosition().toPoint().y();
			const auto pixels = std::clamp(
				_resizeFromExtra + dy,
				0,
				std::max(_playerExtraMax, 0));
			_playerExtraUnits = int(std::round(pixels * 100. / Px(100)));
			update();
			return;
		}
		if (!strip() && !boardTop() && _playerEdge.contains(_mouse)) {
			setCursor(Qt::SizeVerCursor);
			update();
			return;
		}
		if (_resizing) {
			const auto dx = e->globalPosition().toPoint().x() - _resizeFromX;
			const auto wanted = _resizeFromWidth + (onLeft() ? dx : -dx);
			const auto parent = parentWidget();
			const auto limit = parent ? (parent->width() / 2) : wanted;
			const auto pixels = std::min(wanted, std::max(limit, Px(kWidthMin)));
			setWidthUnits(int(std::round(pixels * 100. / Px(100))), false);
			return;
		}
		if (overResizeEdge(_mouse)) {
			setCursor(Qt::SizeHorCursor);
			return;
		}
		// (Not in the top bar: there the "peek" of the folded strip ran the
		// width animation, the bar blinked half transparent on hover.)
		if (strip() && !boardTop() && _wavesRect.contains(_mouse)) {
			// The waves open the full player while the mouse is over it.
			startPeek();
			return;
		}
		auto over = false;
		for (const auto &hit : _hits) {
			over = over || hit.rect.contains(_mouse);
		}
		setCursor(over ? style::cur_pointer : style::cur_default);
		update();
	}

	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		if (_peek) {
			_peekTimer.callOnce(kPeekHide);
		}
		update();
	}

	void wheelEvent(QWheelEvent *e) override {
		const auto position = e->position().toPoint();
		if (const auto dx = e->angleDelta().x()) {
			for (const auto &[key, rect] : _shelfRects) {
				if (rect.contains(position)) {
					_shelfFirst[key] += (dx < 0) ? 1 : -1;
					update();
					return;
				}
			}
		}
		if (_listRect.contains(position)) {
			const auto pixel = e->pixelDelta();
			const auto dy = pixel.isNull() ? (e->angleDelta().y() / 3) : pixel.y();
			_listScroll = std::clamp(
				_listScroll - dy,
				0,
				std::max(0, _listHeight - _listRect.height()));
			update();
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (base::take(_resizing)) {
			setWidthUnits(_widthUnits, true);
			return;
		}
		if (base::take(_resizingPlayer)) {
			auto settings = QSettings(
				cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
				QSettings::IniFormat);
			settings.setValue(u"side_player_extra"_q, _playerExtraUnits);
			update();
			return;
		}
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(e->pos())) {
				if (const auto callback = _hits[i].callback) {
					callback();
				}
				break;
			}
		}
	}

private:
	// Folds back at once when the mouse leaves (a moment only: going over
	// the search field inside sends "leave" too).
	static constexpr auto kPeekHide = crl::time(120);

	// The narrow strip is drawn when folded and not opened by the hover.
	[[nodiscard]] bool strip() const {
		return _collapsed && !_peek;
	}

	// The width of the open panel: dragged by its inner edge, kept.
	static constexpr auto kWidthDefault = 358;
	static constexpr auto kWidthMin = 300;
	static constexpr auto kWidthMax = 560;
	[[nodiscard]] int fullWidth() const {
		return Px(_widthUnits);
	}

	// The parts of the open panel the user can hide (the gear).
	[[nodiscard]] bool sectionShown(const QString &key) const {
		for (const auto &[k, shown] : _sections) {
			if (k == key) {
				return shown;
			}
		}
		return true;
	}

	void toggleSection(const QString &key) {
		for (auto &[k, shown] : _sections) {
			if (k == key) {
				shown = !shown;
				auto settings = QSettings(
					cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
					QSettings::IniFormat);
				settings.setValue(u"side_show_"_q + key, shown);
			}
		}
		_listScroll = 0;
		update();
	}

	void showSettingsMenu(QPoint global) {
		// With the place for the icons: the checks stand before the text
		// (they covered its first letters in the plain menu).
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto add = [&](const QString &key, const QString &text) {
			const auto shown = sectionShown(key);
			_menu->addAction(
				text,
				[=] { toggleSection(key); },
				shown ? &st::mediaPlayerMenuCheck : nullptr,
				shown ? &st::mediaPlayerMenuCheck : nullptr);
		};
		add(u"lyrics"_q, Window::Tr(u"Текст песни"_q));
		add(u"foryou"_q, Window::Tr(u"Для вас"_q));
		add(u"mixes"_q, Window::Tr(u"Миксы"_q));
		add(u"favorites"_q, Window::Tr(u"Любимые"_q));
		add(u"chatsongs"_q, Window::Tr(u"Песни из ваших чатов"_q));
		add(u"chats"_q, Window::Tr(u"Слушают в чатах"_q));
		_menu->addSeparator();
		_menu->addAction(Window::Tr(u"Обычная ширина"_q), [=] {
			setWidthUnits(kWidthDefault, true);
		}, &st::menuIconRestore);
		_menu->popup(global);
	}

	void setWidthUnits(int units, bool save) {
		_widthUnits = std::clamp(units, kWidthMin, kWidthMax);
		if (save) {
			auto settings = QSettings(
				cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
				QSettings::IniFormat);
			settings.setValue(u"side_width"_q, _widthUnits);
		}
		_width.stop();
		setProperty("panelWidth", panelWidth());
		resizeEvent(nullptr);
		RelayoutMainPublic(_controller);
		update();
	}

	// The inner edge of the open panel (towards the chat) drags its width.
	[[nodiscard]] bool overResizeEdge(QPoint point) const {
		if (strip() || boardTop() || _peek) {
			return false;
		}
		const auto edge = Px(6);
		return onLeft()
			? (point.x() >= width() - edge)
			: (point.x() < edge);
	}

	[[nodiscard]] bool boardTop() const {
		return property("boardTop").toBool();
	}

	// At the left of the chat (the board order): the panel opens to the
	// right and its buttons look the other way, as the island does.
	[[nodiscard]] bool onLeft() const {
		const auto parent = parentWidget();
		return !boardTop()
			&& parent
			&& (x() + width() / 2 < parent->width() / 2);
	}

	// The full player while the panel is narrower (opening or folding):
	// at the right of the chat it is drawn from the right edge.
	[[nodiscard]] int contentShift() const {
		return (strip() || boardTop() || onLeft())
			? 0
			: std::min(0, width() - fullWidth());
	}

	// The running wave repaints only its line: in the strip and the bar.
	[[nodiscard]] bool waveArea() const {
		return (strip() || boardTop()) && !_wavesRect.isEmpty();
	}

	// One step of the wave by the frame of the screen: its swing by the
	// loudness and the heard part running on smoothly between the updates
	// of the player. Gives the time of the frame, in seconds.
	float64 stepWave() {
		const auto frameTime = Window::Vsync::FrameTime();
		const auto now = crl::time(std::floor(frameTime));
		const auto dt = std::clamp((now - _waveLast) / 1000., 0., 0.1);
		_waveLast = now;
		const auto level = !_playing
			? 0.f
			: _outside
			? SystemMusic::Level()
			: AudioLevels::RawLevel();
		if (level > 0.002f) {
			_waveHeard = now;
		}
		const auto audible = _playing && (now - _waveHeard < 1200);
		// The swing follows the loudness slowly, so the wave stays a calm
		// even sine and only breathes with the music.
		const auto target = !_playing
			? 0.
			: audible
			? std::clamp(0.45 + double(level) * 3., 0.45, 1.)
			: 0.35;
		const auto speed = (target > _waveAmp) ? 4. : 2.;
		_waveAmp += (target - _waveAmp) * std::min(1., dt * speed);

		if (_progress != _progressSeen) {
			_progressSeen = _progress;
			_progressAt = now;
		}
		auto wanted = _progress;
		if (_playing && _length > 0) {
			wanted += std::min(now - _progressAt, crl::time(1500))
				/ double(_length);
		}
		wanted = std::clamp(wanted, 0., 1.);
		if (std::abs(wanted - _progressShown) > 0.02) {
			_progressShown = wanted; // A seek: jump there.
		} else {
			_progressShown += (wanted - _progressShown)
				* std::min(1., dt * 12.);
		}
		return frameTime / 1000.;
	}

	// The frames of the wave go on while it plays or still settles.
	void keepWaves() {
		const auto settling = (_waveAmp > 0.01);
		if ((_playing || settling) && !_waves.animating()) {
			_waves.start();
		} else if (!_playing && !settling) {
			_waves.stop();
		}
	}

	// The panel opens and folds smoothly, the chat follows its width.
	void animateWidth(int from) {
		const auto to = targetWidth();
		_width.stop();
		_widthFrom = from;
		_widthTo = to;
		if (from != to && !isHidden()) {
			// Soft at both ends, the content fades in (it snapped before).
			_width.start([=] {
				setProperty("panelWidth", panelWidth());
				RelayoutMainPublic(_controller);
				update();
			}, from, to, 340, anim::sineInOut);
		}
		setProperty("panelWidth", panelWidth());
		resizeEvent(nullptr);
		RelayoutMainPublic(_controller);
		update();
	}

	// The player comes out from its edge and goes back there: the chat
	// follows its width (the bar at the top: its height).
	void animateAppear(bool shown) {
		const auto to = shown ? 1. : 0.;
		if (_appearTo == to) {
			return;
		}
		const auto from = _appear.value(_appearTo);
		_appearTo = to;
		_appear.start([=] {
			applyAppear();
			if (!_appear.animating() && _appearTo == 0.) {
				finishHide();
			}
		}, from, to, shown ? 280 : 220, shown
			? anim::easeOutCubic
			: anim::sineInOut);
		applyAppear();
	}

	void applyAppear() {
		setProperty("tgcheckAppear", _appear.value(_appearTo));
		setProperty("panelWidth", panelWidth());
		RelayoutMainPublic(_controller);
		update();
	}

	void finishHide() {
		_appear.stop();
		_appearTo = 0.;
		setProperty("tgcheckAppear", 0.);
		setProperty("panelWidth", panelWidth());
		hide();
		// The next time the songs from the chats come in another order.
		_chatsSource = 0;
		RelayoutMainPublic(_controller);
	}

	// The cover of the song playing: the shape of it while it is on its
	// way, and a soft change from the one before.
	void paintNowCover(QPainter &p, QRect rect, const QImage &image, int radius) {
		if (_loading) {
			MusicCovers::PaintSkeleton(p, rect, radius, this);
			return;
		}
		if (image.cacheKey() != _coverNow.cacheKey()) {
			_coverWas = std::exchange(_coverNow, image);
			_coverFade.stop();
			if (!_coverWas.isNull() && !image.isNull()) {
				_coverFade.start([=] { update(); }, 0., 1., 240, anim::sineInOut);
			}
		}
		const auto shown = _coverFade.value(1.);
		if (shown < 1. && !_coverWas.isNull()) {
			const auto was = p.opacity();
			MusicCovers::Paint(p, rect, _coverWas, radius);
			p.setOpacity(was * shown);
			MusicCovers::Paint(p, rect, image, radius);
			p.setOpacity(was);
		} else if (_remote) {
			MusicCovers::PaintLoading(p, rect, image, radius, _performer + '|' + _title, this);
		} else {
			MusicCovers::Paint(p, rect, image, radius);
		}
	}

	// The names of a song that is not known yet.
	void paintNamesLoading(QPainter &p, QRect title, QRect performer, std::optional<QColor> color = {}) {
		const auto line = [&](QRect rect, int height) {
			const auto shape = QRect(rect.x(), rect.y() + (rect.height() - height) / 2, rect.width(), height);
			MusicCovers::PaintSkeleton(p, shape, height / 2, this, color);
		};
		line(title, Px(13));
		line(performer, Px(10));
	}

	void applyVisibility() {
		const auto shown = _active && !MusicPageShown(_controller);
		if (!shown && !isHidden()) {
			if (MusicPageShown(_controller) || window()->isMinimized()) {
				finishHide(); // Covered by the page: nothing to be seen.
			} else {
				animateAppear(false);
			}
		}
	}

	// The songs from the chats of the music page, shuffled.
	[[nodiscard]] const std::vector<Track> &chatSongs() {
		const auto &songs = page()->homeData().chatSongs;
		if (_chatsSource != int(songs.size())) {
			_chatsSource = int(songs.size());
			_chatShuffled = songs;
			std::shuffle(
				begin(_chatShuffled),
				end(_chatShuffled),
				*QRandomGenerator::global());
		}
		return _chatShuffled;
	}

	void startPeek() {
		if (_peek || !_collapsed) {
			return;
		}
		const auto from = panelWidth();
		_peek = true;
		_peekTimer.cancel();
		_listScroll = 0;
		animateWidth(from);
	}

	void endPeek() {
		if (!_peek) {
			return;
		}
		const auto from = panelWidth();
		_peek = false;
		_peekTimer.cancel();
		if (_search->hasFocus()) {
			_controller->widget()->setFocus();
		}
		animateWidth(from);
	}

	// Right after the mouse left: fold back, unless the mouse came
	// back (over the search field the panel gets "leave" too) or the user
	// types a search.
	// The mouse past the outer edge of the panel, up to the edge of the
	// screen (the frame of the window, a fast mouse stopped by the screen
	// edge): still "over the panel", it does not fold.
	[[nodiscard]] bool cursorAtOuterEdge() const {
		const auto cursor = QCursor::pos();
		const auto global = QRect(mapToGlobal(QPoint()), size());
		if (cursor.y() < global.top() || cursor.y() > global.bottom()) {
			return false;
		}
		const auto screen = QGuiApplication::screenAt(cursor);
		const auto area = screen ? screen->geometry() : global;
		return onLeft()
			? (cursor.x() < global.left() && cursor.x() >= area.left())
			: (cursor.x() > global.right() && cursor.x() <= area.right());
	}

	void peekTimeout() {
		const auto inside = rect().contains(mapFromGlobal(QCursor::pos()))
			|| cursorAtOuterEdge();
		if (_peek && (inside || _search->hasFocus())) {
			_peekTimer.callOnce(kPeekHide);
			return;
		}
		endPeek();
	}

	void setCollapsed(bool collapsed) {
		const auto from = panelWidth();
		_peek = false;
		_peekTimer.cancel();
		_collapsed = collapsed;
		auto settings = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat);
		settings.setValue(u"side_collapsed"_q, collapsed);
		animateWidth(from);
	}

	void paintPlayButton(QPainter &p, QRect rect) {
		// Waiting for the device it is cast to: dimmed.
		const auto wasOpacity = p.opacity();
		p.setOpacity(wasOpacity * (_remoteLocked ? 0.4 : 1.));
		const auto restore = gsl::finally([&] { p.setOpacity(wasOpacity); });
		p.setPen(Qt::NoPen);
		p.setBrush(rect.contains(_mouse) ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawEllipse(rect);
		if (_pendingNow) {
			// Being found: a turning arc instead of play/pause.
			auto pen = QPen(st::activeButtonFg, std::max(2., rect.width() / 14.));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto m = rect.width() * 0.28;
			const auto arc = QRectF(rect).marginsRemoved(QMarginsF(m, m, m, m));
			const auto turn = int((crl::now() % 1100) * 360 * 16 / 1100);
			p.drawArc(arc, -turn, 260 * 16);
			return;
		}
		p.setBrush(st::activeButtonFg);
		const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
		const auto u = rect.width() / 5.;
		if (_playing) {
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
		_hits.push_back({ rect, [=] { togglePlay(); } });
	}

	// The music page holds "For you", the mixes and the favorites; it is
	// made hidden when needed, the side player shows the same.
	[[nodiscard]] MusicPage *page() {
		const auto main = _controller->content();
		auto result = static_cast<MusicPage*>(main->findChild<QWidget*>(
			u"tgcheck_music_page"_q,
			Qt::FindDirectChildrenOnly));
		if (!result) {
			result = Ui::CreateChild<MusicPage>(main.get(), _controller);
			result->hide();
		}
		if (!_pageSubscribed) {
			_pageSubscribed = true;
			result->homeUpdates() | rpl::on_next([=] { update(); }, lifetime());
		}
		return result;
	}

	void playFromPage(std::vector<Track> tracks, int index) {
		page()->playTracks(std::move(tracks), index);
	}

	void paintHeart(QPainter &p, QRect rect) {
		if (!hasHeart()) {
			return;
		}
		const auto liked = nowLiked();
		const auto hc = QPointF(rect.center()) + QPointF(0.5, 1.);
		const auto s = Px(1) * 0.9;
		auto heart = QPainterPath();
		heart.moveTo(hc + QPointF(0, 7 * s));
		heart.cubicTo(hc + QPointF(-10 * s, 0), hc + QPointF(-8 * s, -10 * s), hc + QPointF(0, -5 * s));
		heart.cubicTo(hc + QPointF(8 * s, -10 * s), hc + QPointF(10 * s, 0), hc + QPointF(0, 7 * s));
		const auto red = QColor(0xFF, 0x4D, 0x6A);
		auto pen = QPen(liked ? red : (rect.contains(_mouse) ? QColor(255, 255, 255) : QColor(255, 255, 255, 0xB0)), 1.8 * s);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		p.setBrush(liked ? QBrush(red) : QBrush(Qt::NoBrush));
		p.drawPath(heart);
		_hits.push_back({ rect, [=] {
			toggleLike();
		} });
	}

	void paintSkip(QPainter &p, QRect rect, bool forward, QColor color) {
		const auto wasOpacity = p.opacity();
		p.setOpacity(wasOpacity * (_remoteLocked ? 0.4 : 1.));
		const auto restore = gsl::finally([&] { p.setOpacity(wasOpacity); });
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
		const auto u = rect.width() / 5.;
		const auto dir = forward ? 1. : -1.;
		auto path = QPainterPath();
		path.moveTo(c + QPointF(-u * 0.8 * dir, -u));
		path.lineTo(c + QPointF(u * 0.6 * dir, 0));
		path.lineTo(c + QPointF(-u * 0.8 * dir, u));
		path.closeSubpath();
		p.drawPath(path);
		p.drawRect(QRectF(c.x() + (forward ? u * 0.6 : -u * 0.9), c.y() - u, u * 0.3, 2 * u));
		_hits.push_back({ rect, [=] { if (forward) playNext(); else playPrevious(); } });
	}

	void paintArrowButton(QPainter &p, QRect rect, bool right) {
		p.setPen(Qt::NoPen);
		p.setBrush(rect.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
		p.drawRoundedRect(QRectF(rect), Px(8), Px(8));
		auto pen = QPen(st::windowSubTextFg, Px(2));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
		const auto d = right ? 1. : -1.;
		p.drawLine(c + QPointF(-Px(2) * d, -Px(5)), c + QPointF(Px(3) * d, 0));
		p.drawLine(c + QPointF(Px(3) * d, 0), c + QPointF(-Px(2) * d, Px(5)));
	}

	// The narrow strip: expand, cover, play, previous / next, the title
	// along the strip, the waves and the heart.
	// The player as a wide bar at the top of the window, as the bar of
	// Spotify: the cover, the name and the heart at the left; the buttons
	// in the middle with the seek bar under them; the close at the right.
	// The synced lyrics of what plays now, if any.
	[[nodiscard]] std::shared_ptr<const Lyrics::Track> nowLyrics() const {
		if (!_active || _pendingNow || _title.isEmpty()) {
			return nullptr;
		}
		return Lyrics::Get(_performer, _title, _length);
	}

	// The position for the lyrics, running on smoothly between the updates
	// of the player (they come a few times a second).
	[[nodiscard]] crl::time lyricsPosition() {
		const auto now = crl::now();
		if (_position != _lyricsSeen) {
			_lyricsSeen = _position;
			_lyricsSeenAt = now;
		}
		auto wanted = double(_position);
		if (_playing) {
			wanted += std::min(now - _lyricsSeenAt, crl::time(1500));
		}
		const auto dt = std::clamp((now - _lyricsStepAt) / 1000., 0., 0.1);
		_lyricsStepAt = now;
		if (std::abs(wanted - _lyricsShown) > 400.) {
			_lyricsShown = wanted; // A seek or a new song.
		} else {
			_lyricsShown += (wanted - _lyricsShown) * std::min(1., dt * 10.);
		}
		return crl::time(std::round(_lyricsShown));
	}

	// One line of the lyrics in the place: the sung one, lit letter by
	// letter (the coming first line before the song starts, dim).
	void paintLyricsLine(
			QPainter &p,
			QRect rect,
			const Lyrics::Track &lyrics,
			const QFont &font,
			QColor dim,
			QColor bright,
			bool center,
			QPoint shift = QPoint()) {
		const auto at = Lyrics::Find(lyrics, lyricsPosition());
		const auto index = std::max(at.line, 0);
		if (index >= int(lyrics.lines.size())) {
			return;
		}
		Lyrics::PaintLine(
			p,
			rect,
			lyrics.lines[index].text,
			(at.line < 0) ? 0. : at.lit,
			font,
			dim,
			bright,
			center);
		_lyricsRect = rect.translated(shift).marginsAdded({ Px(2), Px(2), Px(2), Px(2) });
	}

	// The waves sharp on any screen: their line of a whole number of the
	// screen's pixels, its middle on the pixel grid (at a half pixel the
	// line of two was smeared over three); the soft light around them only
	// where the pixels are dense (on the usual screens it looked blurry).
	struct WaveLine {
		double width = 2.;
		bool glow = false;
	};
	[[nodiscard]] WaveLine waveLine() const {
		const auto ratio = devicePixelRatioF();
		const auto device = std::max(1., std::round(Px(2) * ratio));
		return { device / ratio, ratio >= 1.5 };
	}
	[[nodiscard]] double snapWave(double value) const {
		const auto ratio = devicePixelRatioF();
		const auto device = std::max(1., std::round(Px(2) * ratio));
		const auto scaled = value * ratio;
		return ((int(device) % 2) ? (std::floor(scaled) + 0.5) : std::round(scaled))
			/ ratio;
	}

	// The color of the cover, bright enough to be seen on the dark.
	void updateTint(const QImage &cover) {
		if (cover.cacheKey() == _tintKey && _tint.isValid()) {
			return;
		}
		_tintKey = cover.cacheKey();
		const auto one = cover.isNull()
			? QImage()
			: cover.scaled(1, 1, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		const auto color = one.isNull()
			? st::windowActiveTextFg->c
			: one.pixelColor(0, 0);
		const auto hsl = color.toHsl();
		_tint = QColor::fromHslF(
			std::max(hsl.hslHueF(), 0.f),
			std::clamp(hsl.hslSaturationF() * 1.3f, 0.35f, 1.f),
			std::clamp(hsl.lightnessF(), 0.5f, 0.68f));
	}

	void paintTopBar(QPainter &p) {
		const auto h = Px(76); // Its height while it slides out too.
		const auto pad = Px(12);
		const auto coverSize = std::min(h - pad * 2, Px(56));
		// By the width: 0 narrow (the main buttons only), 1 small (with the
		// seek line), 2 middle (the words, the volume, the next), 3 wide
		// (the queue at the left, the words wider).
		auto mode = (width() < Px(1000))
			? 0
			: (width() < Px(1400))
			? 1
			: (width() < Px(1900))
			? 2
			: 3;
		// Narrower in the small mode: room for the name at its left.
		auto seekWidth = (mode == 1)
			? std::clamp(width() * 3 / 10, Px(200), Px(380))
			: std::clamp(width() * 2 / 5, Px(200), (mode == 3) ? Px(680) : Px(560));
		{
			// The seek line with its time never goes under the cover and
			// the name: narrower, and with no room at all, the narrow mode.
			const auto leftMost = pad + coverSize + Px(14) + Px(110) + Px(64);
			const auto half = width() / 2 - leftMost;
			if (mode > 0 && seekWidth / 2 > half) {
				seekWidth = 2 * half;
				if (seekWidth < Px(140)) {
					mode = 0;
				}
			}
		}
		// The name ends before the buttons and before the time at the left
		// of the seek line, with room (the time was under the performer).
		const auto nameLimit = std::min(
			width() / 2 - Px(17) - Px(92) - Px(36),
			width() / 2 - seekWidth / 2 - Px(72));
		const auto queueWidth = (mode == 3) ? Px(330) : 0;
		// The cover and the name stand right by the buttons (one group in
		// the middle), not far away at the left edge.
		const auto shuffleLeft = width() / 2 - Px(17) - Px(46) - Px(46);
		const auto nameWidth = std::min(
			std::max(
				QFontMetrics(FontOf(st::semiboldFont, 14)).horizontalAdvance(_title) + Px(38),
				QFontMetrics(FontOf(st::normalFont, 12)).horizontalAdvance(_performer)),
			Px(240));
		const auto blockWidth = coverSize + Px(14) + nameWidth;
		const auto blockLeft = (mode <= 1)
			? pad
			: std::max(pad + queueWidth, nameLimit - blockWidth);
		const auto cover = QRect(blockLeft, (h - coverSize) / 2, coverSize, coverSize);
		const auto coverImage = nowCover();
		updateTint(coverImage);
		{
			// A soft light of the cover's color from the left: the bar
			// takes the mood of the song.
			// Around the cover, fading to both sides.
			const auto from = double(blockLeft - Px(160));
			const auto till = std::max(width() * 0.62, from + Px(400));
			auto glow = QLinearGradient(from, 0, till, 0);
			auto strong = _tint;
			strong.setAlphaF(0.16);
			auto none = _tint;
			none.setAlphaF(0.);
			glow.setColorAt(0., none);
			glow.setColorAt(std::clamp(Px(200) / (till - from), 0.05, 0.6), strong);
			glow.setColorAt(1., none);
			p.setPen(Qt::NoPen);
			p.setBrush(glow);
			p.drawRoundedRect(QRectF(rect()), Px(14), Px(14));
		}
		if (mode == 3) {
			const auto ahead = queuedAhead(3);
			if (!ahead.empty()) {
				p.setPen(st::windowSubTextFg);
				p.setFont(FontOf(st::normalFont, 11));
				p.drawText(QRect(pad + Px(4), h / 2 - Px(30), Px(200), Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Очередь"_q));
				auto x = pad + Px(4);
				const auto item = (queueWidth - Px(24)) / 3;
				for (auto i = 0; i != int(ahead.size()); ++i) {
					const auto row = QRect(x, h / 2 - Px(10), item - Px(6), Px(32));
					const auto hover = row.contains(_mouse);
					if (hover) {
						p.setPen(Qt::NoPen);
						p.setBrush(st::windowBgOver);
						p.drawRoundedRect(QRectF(row.marginsAdded({ Px(3), Px(2), Px(3), Px(2) })), Px(6), Px(6));
					}
					const auto mini = QRect(row.x(), row.y() + Px(2), Px(28), Px(28));
					MusicCovers::PaintLoading(p, mini, CoverOf(ahead[i]), Px(5), ahead[i].performer + '|' + ahead[i].title, this);
					const auto font = FontOf(st::normalFont, 11);
					p.setFont(font);
					p.setPen(hover ? st::windowBoldFg : st::windowSubTextFg);
					const auto textRect = QRect(mini.right() + Px(6), row.y(), row.right() - mini.right() - Px(6), row.height());
					p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, Elided(font, ahead[i].title, textRect.width()));
					const auto skip = i + 1;
					_hits.push_back({ row, [=] { playAhead(skip); } });
					x += item;
				}
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgRipple);
				p.drawRect(QRect(pad + queueWidth - Px(12), h / 2 - Px(22), Px(1), Px(44)));
			}
		}
		paintNowCover(p, cover, coverImage, Px(8));
		const auto frameT = stepWave();
		if (_playing) {
			// A small equalizer at the corner of the cover while it plays.
			const auto badge = QRect(cover.right() - Px(13), cover.bottom() - Px(13), Px(20), Px(20));
			p.setPen(QPen(st::windowBg->c, Px(2)));
			p.setBrush(st::windowBgOver);
			p.drawEllipse(badge);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			const auto bw = Px(2);
			for (auto i = 0; i != 3; ++i) {
				const auto phase = frameT * (5.1 + i * 1.7) + i * 1.3;
				const auto k = 0.35 + 0.65 * _waveAmp * (0.5 + 0.5 * std::sin(phase));
				const auto bh = std::max(Px(3) * 1., Px(10) * k);
				const auto x = badge.center().x() - Px(5) + i * Px(4);
				p.drawRoundedRect(QRectF(x, badge.y() + Px(15) - bh, bw, bh), 1., 1.);
			}
			_badgeRect = badge.marginsAdded({ Px(2), Px(2), Px(2), Px(2) });
		}

		// The buttons in the middle, the seek bar under them.
		const auto center = (mode == 0)
			? (width() - pad - Px(28) - Px(20) - Px(46) - Px(17))
			: (width() / 2);
		const auto play = QRect(
			center - Px(17),
			(mode == 0) ? ((h - Px(34)) / 2) : Px(8),
			Px(34),
			Px(34));
		const auto prev = QRect(play.x() - Px(46), play.y() + Px(5), Px(24), Px(24));
		const auto next = QRect(play.right() + Px(22), play.y() + Px(5), Px(24), Px(24));
		const auto loop = QRect(next.right() + Px(22), play.y() + Px(5), Px(24), Px(24));
		const auto shuffle = QRect(prev.x() - Px(46), play.y() + Px(5), Px(24), Px(24));
		{
			// The white round button with a dark sign.
			const auto wasOpacity = p.opacity();
			p.setOpacity(wasOpacity * (_remoteLocked ? 0.4 : 1.));
			const auto restore = gsl::finally([&] { p.setOpacity(wasOpacity); });
			p.setPen(Qt::NoPen);
			auto back = st::windowBoldFg->c;
			if (!play.contains(_mouse)) {
				back.setAlphaF(0.92);
			}
			p.setBrush(back);
			const auto grow = play.contains(_mouse) ? Px(1) : 0;
			p.drawEllipse(play.marginsAdded({ grow, grow, grow, grow }));
			p.setBrush(st::windowBg);
			const auto c = QPointF(play.center()) + QPointF(0.5, 0.5);
			const auto u = play.width() / 6.;
			if (_playing) {
				p.drawRoundedRect(QRectF(c.x() - u * 0.95, c.y() - u, u * 0.62, 2 * u), 1.5, 1.5);
				p.drawRoundedRect(QRectF(c.x() + u * 0.33, c.y() - u, u * 0.62, 2 * u), 1.5, 1.5);
			} else {
				auto path = QPainterPath();
				path.moveTo(c + QPointF(-u * 0.6, -u * 1.05));
				path.lineTo(c + QPointF(u * 1.1, 0));
				path.lineTo(c + QPointF(-u * 0.6, u * 1.05));
				path.closeSubpath();
				p.drawPath(path);
			}
			_hits.push_back({ play, [=] { togglePlay(); } });
		}
		paintSkip(p, prev, false, prev.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
		paintSkip(p, next, true, next.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
		if (mode > 0) {
			const auto looping = (Core::App().settings().playerRepeatMode() == Media::RepeatMode::One);
			const auto &icon = looping ? st::mediaPlayerRepeatOneIcon : st::mediaPlayerRepeatDisabledIcon;
			icon.paint(p, loop.x() + (loop.width() - icon.width()) / 2, loop.y() + (loop.height() - icon.height()) / 2, width(),
				looping ? st::windowActiveTextFg->c : (loop.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c));
			if (looping) {
				// The dot under the active repeat, as in Spotify.
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowActiveTextFg);
				p.drawEllipse(QPointF(loop.center().x() + 0.5, loop.bottom() + Px(3)), Px(2), Px(2));
			}
			_hits.push_back({ loop, [=] {
				auto &settings = Core::App().settings();
				settings.setPlayerRepeatMode((settings.playerRepeatMode() == Media::RepeatMode::One) ? Media::RepeatMode::None : Media::RepeatMode::One);
				Core::App().saveSettingsDelayed();
			} });
		}
		if (mode > 0) {
			// Shuffle: two crossing arrows.
			const auto on = MusicPage::Shuffled();
			const auto color = on
				? st::windowActiveTextFg->c
				: (shuffle.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
			auto pen = QPen(color, Px(1) * 1.6);
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto c = QPointF(shuffle.center()) + QPointF(0.5, 0.5);
			const auto u = Px(1) * 1.;
			auto a = QPainterPath(c + QPointF(-8 * u, -5 * u));
			a.cubicTo(c + QPointF(-2 * u, -5 * u), c + QPointF(1 * u, 5 * u), c + QPointF(8 * u, 5 * u));
			auto b = QPainterPath(c + QPointF(-8 * u, 5 * u));
			b.cubicTo(c + QPointF(-2 * u, 5 * u), c + QPointF(1 * u, -5 * u), c + QPointF(8 * u, -5 * u));
			p.drawPath(a);
			p.drawPath(b);
			for (const auto y : { -5., 5. }) {
				p.drawLine(c + QPointF(8 * u, y * u), c + QPointF(5 * u, (y - 3) * u));
				p.drawLine(c + QPointF(8 * u, y * u), c + QPointF(5 * u, (y + 3) * u));
			}
			if (on) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowActiveTextFg);
				p.drawEllipse(QPointF(shuffle.center().x() + 0.5, shuffle.bottom() + Px(3)), Px(2), Px(2));
			}
			_hits.push_back({ shuffle, [=] {
				page()->setShuffled(!MusicPage::Shuffled());
				update();
			} });
		}
		if (mode == 0) {
			// No seek line: the frames repaint only the line at the bottom.
			_wavesRect = QRect(0, h - Px(6), width(), Px(6));
		}
		if (mode > 0) {
			const auto seek = QRect(center - seekWidth / 2, h - Px(18), seekWidth, Px(4));
			const auto hovered = seek.marginsAdded({ 0, Px(8), 0, Px(8) }).contains(_mouse);
			// Only the line and the times repaint on each frame of the wave.
			_wavesRect = seek.marginsAdded({ Px(56), Px(12), Px(56), Px(10) });
			const auto t = frameT;
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgRipple);
			p.drawRoundedRect(QRectF(seek), Px(2), Px(2));
			if (hovered) {
				// Seeking: the plain bar and the knob.
				p.setBrush(st::windowActiveTextFg);
				const auto filled = seek.width() * _progress;
				p.drawRoundedRect(QRectF(seek.x(), seek.y(), filled, seek.height()), Px(2), Px(2));
				p.setBrush(st::windowBoldFg);
				p.drawEllipse(QPointF(seek.x() + filled, seek.center().y() + 0.5), Px(6), Px(6));
			} else {
				// The heard part: the running sine of the strip, along.
				const auto dark = (st::windowBg->c.lightness() < 128);
				const auto white = dark ? QColor(255, 255, 255) : st::windowBoldFg->c;
				const auto cy = snapWave(seek.center().y() + 0.5);
				const auto from = double(seek.x());
				const auto head = from + seek.width() * _progressShown;
				if (head > from + 1.) {
					constexpr auto kTwoPi = 6.283185307179586;
					const auto amplitude = Px(4) * _waveAmp;
					const auto wave = double(Px(40));
					const auto fade = double(Px(22));
					auto path = QPainterPath(QPointF(from, cy));
					for (auto x = from; x < head; x += 0.5) {
						auto edge = std::clamp(
							std::min(x - from, head - x) / fade,
							0.,
							1.);
						edge = edge * edge * (3. - 2. * edge);
						const auto swing = std::sin((x - from) / wave * kTwoPi - t * kTwoPi * 0.75);
						path.lineTo(QPointF(x, cy + amplitude * edge * swing));
					}
					path.lineTo(QPointF(head, cy));
						p.setBrush(Qt::NoBrush);
					const auto line = waveLine();
					if (line.glow) {
						auto glow = white;
						glow.setAlphaF(0.18);
						auto glowPen = QPen(glow, Px(5));
						glowPen.setCapStyle(Qt::RoundCap);
						glowPen.setJoinStyle(Qt::RoundJoin);
						p.setPen(glowPen);
						p.drawPath(path);
					}
					auto pen = QPen(white, line.width);
					pen.setCapStyle(Qt::RoundCap);
					pen.setJoinStyle(Qt::RoundJoin);
					p.setPen(pen);
					p.drawPath(path);
				}
				p.setPen(Qt::NoPen);
				p.setBrush(white);
				p.drawEllipse(QPointF(head, cy), Px(4), Px(4));
			}
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 11));
			p.drawText(QRect(seek.x() - Px(52), seek.y() - Px(6), Px(44), Px(16)), Qt::AlignRight | Qt::AlignVCenter, DurationText(_position));
			p.drawText(QRect(seek.right() + Px(8), seek.y() - Px(6), Px(44), Px(16)), Qt::AlignLeft | Qt::AlignVCenter, DurationText(_length));
			_hits.push_back({ seek.marginsAdded({ 0, Px(8), 0, Px(8) }), [=] {
				const auto progress = std::clamp((_mouse.x() - seek.x()) / double(std::max(1, seek.width())), 0., 1.);
				seekTo(progress);
			} });
		}

		// The name and the heart at the left, up to the buttons.
		const auto textLeft = cover.right() + Px(14);
		const auto heartSize = Px(28);
		const auto textRoom = std::max(
			((mode == 0) ? (prev.x() - Px(20)) : nameLimit)
				- textLeft
				- heartSize * 2
				- Px(12),
			Px(40));
		const auto titleFont = FontOf(st::semiboldFont, 14);
		const auto subFont = FontOf(st::normalFont, 12);
		const auto titleWidth = _loading
			? std::min(textRoom, Px(130))
			: std::min(QFontMetrics(titleFont).horizontalAdvance(_title), textRoom);
		if (_loading) {
			paintNamesLoading(
				p,
				QRect(textLeft, h / 2 - Px(20), std::min(textRoom, Px(130)), Px(18)),
				QRect(textLeft, h / 2 + Px(1), 0, Px(18)));
		}
		p.setPen(st::windowBoldFg);
		p.setFont(titleFont);
		p.drawText(QRect(textLeft, h / 2 - Px(20), textRoom, Px(20)), Qt::AlignLeft | Qt::AlignVCenter, Elided(titleFont, _title, textRoom));
		if (!PaintCastLine(
				p,
				QRect(textLeft, h / 2 + Px(1), textRoom, Px(18)),
				_session,
				_mouse,
				_hits,
				style::al_left)) {
			p.setPen(st::windowSubTextFg);
			p.setFont(subFont);
			p.drawText(QRect(textLeft, h / 2 + Px(1), textRoom, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(subFont, _performer, textRoom));
		}
		if (hasHeart()) {
			const auto heart = QRect(textLeft + titleWidth + Px(10), h / 2 - Px(24), heartSize, heartSize);
			const auto liked = nowLiked();
			const auto hc = QPointF(heart.center()) + QPointF(0.5, 1.);
			const auto sc = Px(1) * 0.85;
			auto path = QPainterPath();
			path.moveTo(hc + QPointF(0, 7 * sc));
			path.cubicTo(hc + QPointF(-10 * sc, 0), hc + QPointF(-8 * sc, -10 * sc), hc + QPointF(0, -5 * sc));
			path.cubicTo(hc + QPointF(8 * sc, -10 * sc), hc + QPointF(10 * sc, 0), hc + QPointF(0, 7 * sc));
			const auto green = st::windowActiveTextFg->c;
			auto pen = QPen(liked ? green : (heart.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c), 1.6 * sc);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(liked ? QBrush(green) : QBrush(Qt::NoBrush));
			p.drawPath(path);
			_hits.push_back({ heart, [=] {
				toggleLike();
			} });
		}
		// The karaoke on the whole screen: after the heart, only with
		// the words of the song.
		{
			const auto karaoke = QRect(
				textLeft + titleWidth + Px(10) + (hasHeart() ? (heartSize + Px(4)) : 0),
				h / 2 - Px(24),
				heartSize,
				heartSize);
			PaintFullscreenIcon(
				p,
				karaoke.marginsAdded({ Px(2), Px(2), Px(2), Px(2) }),
				karaoke.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
			_hits.push_back({ karaoke, [=] { OpenKaraoke(this); } });
			// Listen on another device: after the karaoke.
			PaintCastButton(
				p,
				karaoke.translated(heartSize + Px(6), 0).marginsAdded({ Px(3), Px(3), Px(3), Px(3) }),
				_session,
				_mouse,
				st::windowSubTextFg->c,
				st::windowBoldFg->c,
				_hits);
		}

		// At the right: the words of the song in a column of their own, then
		// the volume and the next song; the close at the very right. With
		// less room the next song and the volume go first, then the words.
		if (mode >= 2) {
			const auto from = center + seekWidth / 2 + Px(64);
			const auto till = width() - pad - Px(28) - Px(16);
			const auto sideWidth = Px(170);
			const auto lyrics = nowLyrics();
			const auto lyricsMin = Px(170);
			const auto lyricsFont = (mode == 3) ? 14 : 13;
			const auto withSide = (till - from)
				>= (sideWidth + Px(16) + (lyrics ? lyricsMin : 0));
			const auto sideLeft = till - sideWidth;
			const auto lyricsTill = withSide ? (sideLeft - Px(16)) : till;
			if (lyrics && lyricsTill - from >= lyricsMin) {
				const auto left = from + Px(14);
				// The thin line before the column.
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgRipple);
				p.drawRect(QRect(from, h / 2 - Px(22), Px(1), Px(44)));
				const auto room = lyricsTill - left;
				const auto label = QRect(left, h / 2 - Px(28), room, Px(14));
				p.setFont(FontOf(st::normalFont, 11));
				p.setPen(_barLyrics
					? st::windowSubTextFg->c
					: st::windowActiveTextFg->c);
				p.drawText(
					label,
					Qt::AlignLeft | Qt::AlignVCenter,
					Window::Tr(u"Текст"_q) + (_barLyrics ? QString() : u" ▸"_q));
				_hits.push_back({ label.marginsAdded({ Px(4), Px(4), Px(4), Px(4) }), [=] {
					_barLyrics = !_barLyrics;
					auto settings = QSettings(
						cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
						QSettings::IniFormat);
					settings.setValue(u"bar_lyrics"_q, _barLyrics);
					update();
				} });
				if (_barLyrics) {
					paintLyricsLine(
						p,
						QRect(left, h / 2 - Px(12), room, Px(20)),
						*lyrics,
						FontOf(st::semiboldFont, lyricsFont),
						st::windowSubTextFg->c,
						st::windowBoldFg->c,
						false);
					// The next line, quiet.
					const auto at = Lyrics::Find(*lyrics, lyricsPosition());
					const auto following = std::max(at.line, -1) + 1;
					if (following < int(lyrics->lines.size())) {
						auto quiet = st::windowSubTextFg->c;
						quiet.setAlphaF(0.6);
						Lyrics::PaintLine(
							p,
							QRect(left, h / 2 + Px(8), room, Px(18)),
							lyrics->lines[following].text,
							0.,
							FontOf(st::normalFont, 12),
							quiet,
							quiet,
							false);
					}
					_lyricsRect = QRect(left, h / 2 - Px(14), room, Px(42));
					_hits.push_back({ _lyricsRect, [=] { OpenKaraoke(this); } });
				}
			}
			if (withSide) {
				// The volume: the speaker mutes, the line sets it.
				const auto volume = CurrentVolume();
				const auto speaker = QRect(sideLeft, h / 2 - Px(26), Px(24), Px(24));
				{
					const auto color = speaker.contains(_mouse)
						? st::windowBoldFg->c
						: st::windowSubTextFg->c;
					auto pen = QPen(color, Px(1) * 1.5);
					pen.setJoinStyle(Qt::RoundJoin);
					pen.setCapStyle(Qt::RoundCap);
					p.setPen(pen);
					p.setBrush(Qt::NoBrush);
					const auto c = QPointF(speaker.center()) + QPointF(0.5, 0.5);
					const auto u = Px(1) * 1.;
					auto body = QPainterPath(c + QPointF(-7 * u, -2.5 * u));
					body.lineTo(c + QPointF(-4 * u, -2.5 * u));
					body.lineTo(c + QPointF(0, -6 * u));
					body.lineTo(c + QPointF(0, 6 * u));
					body.lineTo(c + QPointF(-4 * u, 2.5 * u));
					body.lineTo(c + QPointF(-7 * u, 2.5 * u));
					body.closeSubpath();
					p.drawPath(body);
					if (volume <= 0.001) {
						p.drawLine(c + QPointF(3 * u, -3 * u), c + QPointF(8 * u, 3 * u));
						p.drawLine(c + QPointF(3 * u, 3 * u), c + QPointF(8 * u, -3 * u));
					} else {
						p.drawArc(QRectF(c.x() - 3 * u, c.y() - 4 * u, 8 * u, 8 * u), -50 * 16, 100 * 16);
						if (volume > 0.5) {
							p.drawArc(QRectF(c.x() - 5 * u, c.y() - 7 * u, 14 * u, 14 * u), -50 * 16, 100 * 16);
						}
					}
					_hits.push_back({ speaker, [=] {
						const auto now = CurrentVolume();
						auto &muted = MutedVolume();
						if (now > 0.001) {
							muted = now;
						}
						SetSongVolumeValue((now > 0.001) ? 0. : std::max(muted, 0.1));
						update();
					} });
				}
				const auto line = QRect(speaker.right() + Px(6), speaker.center().y() - Px(1), Px(72), Px(3));
				TrackVolumeLine(this, line);
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgRipple);
				p.drawRoundedRect(QRectF(line), 1.5, 1.5);
				p.setBrush(st::windowSubTextFg);
				p.drawRoundedRect(QRectF(line.x(), line.y(), line.width() * volume, line.height()), 1.5, 1.5);
				const auto lineHit = line.marginsAdded({ Px(4), Px(8), Px(4), Px(8) });
				if (lineHit.contains(_mouse)) {
					p.setBrush(st::windowBoldFg);
					p.drawEllipse(QPointF(line.x() + line.width() * volume, line.center().y() + 0.5), Px(5), Px(5));
				}
				_hits.push_back({ lineHit, [=] {
					SetSongVolumeValue(std::clamp(
						(_mouse.x() - line.x()) / double(std::max(1, line.width())),
						0.,
						1.));
					update();
				} });

				// The next song of the queue.
				if (const auto following = nextQueued()) {
					const auto row = QRect(sideLeft, h / 2 + Px(6), sideWidth, Px(18));
					const auto text = Window::Tr(u"Далее"_q)
						+ u": "_q
						+ following->title;
					const auto font = FontOf(st::normalFont, 11);
					p.setFont(font);
					p.setPen(row.contains(_mouse)
						? st::windowBoldFg->c
						: st::windowSubTextFg->c);
					p.drawText(
						row,
						Qt::AlignLeft | Qt::AlignVCenter,
						Elided(font, text, row.width()));
					_hits.push_back({ row, [=] { playNext(); } });
				}
			}
		}

		// The close at the right.
		{
			const auto close = QRect(width() - pad - Px(28), (h - Px(28)) / 2, Px(28), Px(28));
			auto pen = QPen(close.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			const auto c = QPointF(close.center()) + QPointF(0.5, 0.5);
			const auto d = Px(5);
			p.drawLine(c + QPointF(-d, -d), c + QPointF(d, d));
			p.drawLine(c + QPointF(-d, d), c + QPointF(d, -d));
			_hits.push_back({ close, [=] { stopNow(); } });
		}

		// A thin line of the cover's color along the bottom: the heard part.
		{
			const auto strip = QRect(0, h - Px(2), width(), Px(2));
			auto back = _tint;
			back.setAlphaF(0.15);
			p.setPen(Qt::NoPen);
			p.fillRect(strip, back);
			p.fillRect(
				QRect(0, strip.y(), int(width() * _progressShown), strip.height()),
				_tint);
			_stripRect = strip;
		}
		keepWaves();
	}

	void paintStrip(QPainter &p) {
		const auto expand = QRect((width() - Px(30)) / 2, Px(10), Px(30), Px(26));
		const auto atLeft = onLeft();
		paintArrowButton(p, expand, atLeft);
		_hits.push_back({ expand, [=] { setCollapsed(false); } });
		const auto cover = QRect((width() - Px(44)) / 2, expand.bottom() + Px(10), Px(44), Px(44));
		paintNowCover(p, cover, nowCover(), Px(10));
		_hits.push_back({ cover, [=] { setCollapsed(false); } });
		paintPlayButton(p, QRect((width() - Px(40)) / 2, cover.bottom() + Px(12), Px(40), Px(40)));
		const auto skipTop = cover.bottom() + Px(60);
		paintSkip(p, QRect(width() / 2 - Px(26), skipTop, Px(24), Px(24)), false, st::windowActiveTextFg->c);
		paintSkip(p, QRect(width() / 2 + Px(2), skipTop, Px(24), Px(24)), true, st::windowActiveTextFg->c);

		// The title along the strip, top to bottom.
		const auto textTop = skipTop + Px(34);
		const auto textLength = std::clamp(
			std::max(
				QFontMetrics(FontOf(st::semiboldFont, 13)).horizontalAdvance(_title),
				QFontMetrics(FontOf(st::normalFont, 11)).horizontalAdvance(_performer)) + Px(4),
			Px(_loading ? 120 : 40),
			Px(220));
		p.save();
		if (atLeft) {
			// Read from the bottom up, the name next to the chat.
			p.translate(width() / 2. - Px(10), textTop + textLength);
			p.rotate(-90);
		} else {
			p.translate(width() / 2. + Px(10), textTop);
			p.rotate(90);
		}
		if (_loading) {
			paintNamesLoading(p, QRect(0, 0, textLength, Px(18)), QRect(0, Px(18), textLength * 2 / 3, Px(16)));
		}
		const auto font = FontOf(st::semiboldFont, 13);
		p.setPen(st::windowBoldFg);
		p.setFont(font);
		p.drawText(QRect(0, 0, textLength, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(font, _title, textLength));
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 11));
		p.drawText(QRect(0, Px(18), textLength, Px(16)), Qt::AlignLeft | Qt::AlignVCenter,
			Elided(FontOf(st::normalFont, 11), _performer, textLength));
		p.restore();

		// The track along the strip: the time heard on top, the length
		// below, the line between them; the heard part is a white wave that
		// runs down while the song plays and grows with the loudness.
		const auto heart = QRect((width() - Px(28)) / 2, height() - Px(40), Px(28), Px(28));
		const auto wavesTop = textTop + textLength + Px(20);
		const auto wavesBottom = heart.y() - Px(16);
		_wavesRect = QRect(0, wavesTop - Px(6), width(), std::max(0, wavesBottom - wavesTop + Px(12)));
		const auto timeFont = FontOf(st::normalFont, 10);
		const auto timeHeight = Px(14);
		const auto lineTop = wavesTop + timeHeight + Px(8);
		const auto lineBottom = wavesBottom - timeHeight - Px(8);
		if (lineBottom - lineTop > Px(24)) {
			const auto t = stepWave();

			const auto dark = (st::windowBg->c.lightness() < 128);
			const auto white = dark ? QColor(255, 255, 255) : st::windowBoldFg->c;
			auto dim = st::windowSubTextFg->c;
			dim.setAlphaF(0.35);
			const auto cx = snapWave(width() / 2.); // On the pixel grid: sharp.

			p.setFont(timeFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(QRect(0, wavesTop, width(), timeHeight), Qt::AlignHCenter | Qt::AlignVCenter, DurationText(_position));
			p.drawText(QRect(0, wavesBottom - timeHeight, width(), timeHeight), Qt::AlignHCenter | Qt::AlignVCenter, DurationText(_length));

			const auto length = double(lineBottom - lineTop);
			const auto head = lineTop + length * _progressShown;

			// The rest of the track: a thin calm line.
			auto restPen = QPen(dim, Px(2));
			restPen.setCapStyle(Qt::RoundCap);
			p.setPen(restPen);
			p.drawLine(QPointF(cx, head), QPointF(cx, lineBottom));

			// The heard part: a sine that runs downwards, its swing fades to
			// nothing at the start and at the head.
			if (head > lineTop + 1.) {
				constexpr auto kTwoPi = 6.283185307179586;
				// One pure sine, long and low, finely sampled: smooth, no
				// corners. The ends ease in with a smooth step.
				// High and long enough for round crests, not a jagged line.
				const auto amplitude = Px(8) * _waveAmp;
				const auto wave = double(Px(46)); // The length of one wave.
				const auto fade = double(Px(26));
				auto path = QPainterPath(QPointF(cx, lineTop));
				for (auto y = double(lineTop); y < head; y += 0.5) {
					auto edge = std::clamp(
						std::min(y - lineTop, head - y) / fade,
						0.,
						1.);
					edge = edge * edge * (3. - 2. * edge);
					const auto swing = std::sin((y - lineTop) / wave * kTwoPi - t * kTwoPi * 0.75);
					path.lineTo(QPointF(cx + amplitude * edge * swing, y));
				}
				path.lineTo(QPointF(cx, head));
				p.setBrush(Qt::NoBrush);
				const auto line = waveLine();
				if (line.glow) {
					auto glow = white;
					glow.setAlphaF(0.18);
					auto glowPen = QPen(glow, Px(5));
					glowPen.setCapStyle(Qt::RoundCap);
					glowPen.setJoinStyle(Qt::RoundJoin);
					p.setPen(glowPen);
					p.drawPath(path);
				}
				auto pen = QPen(white, line.width);
				pen.setCapStyle(Qt::RoundCap);
				pen.setJoinStyle(Qt::RoundJoin);
				p.setPen(pen);
				p.drawPath(path);
			}

			// The head: a dot at the moment heard now.
			p.setPen(Qt::NoPen);
			p.setBrush(white);
			p.drawEllipse(QPointF(cx, head), Px(4), Px(4));
			keepWaves();
		}
		paintHeart(p, heart);
	}

	void paintFull(QPainter &p) {
		const auto words = nowLyrics();
		const auto lyrics = sectionShown(u"lyrics"_q) ? words : nullptr;
		// A line for the words of the song over the seek line.
		// The words of the song are in the column of the names now (under
		// the performer): no line of their own over the seek line.
		const auto pad = Px(14);
		const auto inner = fullWidth() - pad * 2;
		const auto shelfHeight = sectionShown(u"chats"_q) ? Px(116) : Px(8);
		// The player taller by the drag of its top edge: the words of the
		// song as a block of lines in it, more lines the taller it is (the
		// list above keeps some place).
		const auto basePlayer = Px(232) + Px(22);
		// Up to the player of the music page: the cover across the card,
		// no more (a taller card only stood empty under the names).
		const auto extraMax = std::max(0, inner - Px(28) - Px(112) + Px(52));
		const auto lyricsExtra = std::clamp(
			Px(_playerExtraUnits),
			0,
			std::min(
				extraMax,
				std::max(0, height() - shelfHeight - basePlayer - Px(150))));
		_playerExtraMax = extraMax;
		const auto playerHeight = basePlayer + lyricsExtra;
		const auto shelfTop = height() - shelfHeight;
		const auto playerTop = shelfTop - playerHeight;

		// Fold into the strip, at the right of the search.
		_wavesRect = QRect();
		const auto atLeft = onLeft();
		const auto fold = QRect(atLeft ? pad : (fullWidth() - pad - Px(26)), Px(14) + (_search->height() - Px(26)) / 2, Px(26), Px(26));
		paintArrowButton(p, fold, !atLeft);
		_hits.push_back({ fold, [=] {
			if (_peek) endPeek(); else setCollapsed(true);
		} });
		{
			// The gear: which parts are shown, the width back.
			const auto gear = fold.translated(
				(atLeft ? 1 : -1) * Px(_peek ? 64 : 32),
				0);
			p.setPen(Qt::NoPen);
			p.setBrush(gear.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
			p.drawRoundedRect(QRectF(gear), Px(8), Px(8));
			const auto &icon = st::menuIconSettings;
			p.save();
			p.translate(QPointF(gear.center()) + QPointF(0.5, 0.5));
			p.scale(0.75, 0.75);
			icon.paint(p, -icon.width() / 2, -icon.height() / 2, fullWidth(), st::windowSubTextFg->c);
			p.restore();
			_hits.push_back({ gear, [=] {
				showSettingsMenu(mapToGlobal(QPoint(gear.x(), gear.bottom() + Px(4))));
			} });
		}
		if (_peek) {
			// Opened by the hover: the pin keeps it open.
			const auto pin = fold.translated(atLeft ? Px(32) : -Px(32), 0);
			p.setPen(Qt::NoPen);
			p.setBrush(pin.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
			p.drawRoundedRect(QRectF(pin), Px(8), Px(8));
			const auto &icon = st::menuIconPin;
			p.save();
			p.translate(QPointF(pin.center()) + QPointF(0.5, 0.5));
			p.scale(0.75, 0.75);
			icon.paint(p, -icon.width() / 2, -icon.height() / 2, fullWidth(), st::windowSubTextFg->c);
			p.restore();
			_hits.push_back({ pin, [=] { setCollapsed(false); } });
		}
		_shelfRects.clear();

		// The middle: found songs, an opened list or the music home.
		const auto listTop = Px(14) + _search->height() + Px(12);
		_listRect = QRect(0, listTop, fullWidth(), std::max(0, playerTop - listTop - Px(6)));
		p.save();
		p.setClipRect(_listRect);
		auto y = _listRect.y() - _listScroll;
		const auto nameFont = FontOf(st::semiboldFont, 13);
		const auto dimFont = FontOf(st::normalFont, 12);
		const auto header = [&](const QString &text) {
			p.setPen(st::windowBoldFg);
			p.setFont(FontOf(st::semiboldFont, 15));
			p.drawText(QRect(pad, y, inner - Px(80), Px(24)), Qt::AlignLeft | Qt::AlignVCenter, text);
			y += Px(32);
		};
		const auto rows = [&](const std::vector<Track> &tracks, bool viaPage, bool alone = false) {
			const auto rowHeight = Px(52);
			for (auto i = 0; i != int(tracks.size()); ++i) {
				const auto &track = tracks[i];
				const auto row = QRect(Px(6), y + i * rowHeight, fullWidth() - Px(12), rowHeight);
				if (row.bottom() < _listRect.y() || row.y() > _listRect.bottom()) {
					continue;
				}
				const auto playing = IsPending(track)
					|| (!PendingData() && track.id && track.id == _id);
				const auto over = row.contains(_mouse) && _listRect.contains(_mouse);
				if (over || playing) {
					p.setPen(Qt::NoPen);
					p.setBrush(over ? st::windowBgOver : st::dialogsBgOver);
					p.drawRoundedRect(QRectF(row).adjusted(0, Px(2), 0, -Px(2)), Px(10), Px(10));
				}
				const auto cover = QRect(row.x() + Px(8), row.y() + Px(7), Px(38), Px(38));
				MusicCovers::PaintLoading(p, cover, CoverOf(track), Px(8), track.performer + '|' + track.title, this);
				const auto textLeft = cover.right() + Px(10);
				const auto textWidth = row.right() - textLeft - Px(48);
				p.setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
				p.setFont(nameFont);
				p.drawText(QRect(textLeft, row.y() + Px(8), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(nameFont, track.title, textWidth));
				p.setPen(st::windowSubTextFg);
				p.setFont(dimFont);
				p.drawText(QRect(textLeft, row.y() + Px(27), textWidth, Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Elided(dimFont, track.performer, textWidth));
				if (track.duration > 0) {
					p.drawText(QRect(row.right() - Px(46), row.y(), Px(38), row.height()), Qt::AlignRight | Qt::AlignVCenter, DurationText(track.duration));
				}
				if (_listRect.contains(row.center())) {
					_hits.push_back({ row.intersected(_listRect), [=, list = tracks] {
						if (alone) {
							// The search closes once a song is chosen.
							_search->clear();
							_query = QString();
							_listScroll = 0;
							page()->playSearchResult(list[i]);
						} else if (viaPage) {
							playFromPage(list, i);
						} else {
							playList(list, i);
						}
					} });
				}
			}
			y += int(tracks.size()) * rowHeight;
		};
		// A tile: the cover with the title over the bottom, as in TG Check.
		const auto tile = [&](QRect rect, const QImage &image, const QString &title, const QString &subtitle, Fn<void()> callback) {
			if (rect.bottom() < _listRect.y() || rect.y() > _listRect.bottom()) {
				return;
			}
			MusicCovers::PaintLoading(p, rect, image, Px(12), subtitle + '|' + title, this);
			auto shade = QLinearGradient(rect.topLeft(), rect.bottomLeft());
			shade.setColorAt(0.45, QColor(0, 0, 0, 0));
			shade.setColorAt(1., QColor(0, 0, 0, 0xB0));
			p.setPen(Qt::NoPen);
			p.setBrush(shade);
			p.drawRoundedRect(QRectF(rect), Px(12), Px(12));
			if (rect.contains(_mouse) && _listRect.contains(_mouse)) {
				const auto circle = QRect(rect.center().x() - Px(18), rect.center().y() - Px(18), Px(36), Px(36));
				p.setBrush(st::activeButtonBg);
				p.drawEllipse(circle);
				p.setBrush(st::activeButtonFg);
				const auto c = QPointF(circle.center()) + QPointF(0.5, 0.5);
				const auto u = Px(6);
				auto play = QPainterPath();
				play.moveTo(c + QPointF(-u * 0.5, -u));
				play.lineTo(c + QPointF(u, 0));
				play.lineTo(c + QPointF(-u * 0.5, u));
				play.closeSubpath();
				p.drawPath(play);
			}
			const auto textWidth = rect.width() - Px(16);
			p.setPen(Qt::white);
			p.setFont(nameFont);
			p.drawText(QRect(rect.x() + Px(8), rect.bottom() - Px(38), textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(nameFont, title, textWidth));
			p.setPen(QColor(255, 255, 255, 0xC0));
			p.setFont(dimFont);
			p.drawText(QRect(rect.x() + Px(8), rect.bottom() - Px(20), textWidth, Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Elided(dimFont, subtitle, textWidth));
			if (_listRect.contains(rect.center())) {
				_hits.push_back({ rect.intersected(_listRect), callback });
			}
		};

		if (!_query.isEmpty()) {
			// As the search of the TG Check app: what you listened to, the
			// music bots, then Telegram.
			const auto &found = page()->homeData();
			const auto searching = (found.query == _query) && found.searching;
			const auto mine = (found.query == _query);
			if (mine && !found.foundHistory.empty()) {
				header(Window::Tr(u"Вы слушали"_q));
				rows(found.foundHistory, true, true);
				y += Px(10);
			}
			header(Window::Tr(u"Музыкальные боты"_q));
			if (!mine || found.foundBots.empty()) {
				p.setPen(st::windowSubTextFg);
				p.setFont(dimFont);
				p.drawText(QRect(pad, y, inner, Px(24)), Qt::AlignLeft | Qt::AlignVCenter, (searching || !mine) ? Window::Tr(u"Ищем…"_q) : Window::Tr(u"Ничего не нашлось"_q));
				y += Px(34);
			} else {
				rows(found.foundBots, true, true);
				y += Px(10);
			}
			if (mine && !found.foundTelegram.empty()) {
				header(Window::Tr(u"В Telegram"_q));
				rows(found.foundTelegram, true, true);
			}
		} else if (!_openedTitle.isEmpty()) {
			const auto back = QRect(fullWidth() - pad - Px(70), y, Px(70), Px(24));
			header(_openedTitle);
			PaintPill(p, back, QString(QChar(0x2039)) + Window::Tr(u" Назад"_q), back.contains(_mouse));
			_hits.push_back({ back, [=] { _openedTitle = QString(); _openedTracks.clear(); _listScroll = 0; update(); } });
			rows(_openedTracks, _openedViaPage);
		} else {
			const auto &data = page()->homeData();
			// "For you": a big tile, two small ones and a wide one.
			if (!data.forYou.empty() && sectionShown(u"foryou"_q)) {
				header(Window::Tr(u"Для вас"_q));
				const auto gap = Px(8);
				const auto list = data.forYou;
				const auto at = [&](int i, QRect rect) {
					if (i < int(list.size())) {
						tile(rect, CoverOf(list[i]), list[i].title, list[i].performer, [=] { playFromPage(list, i); });
					}
				};
				// The grid follows the width: the big tile keeps its size,
				// the place at its right takes more columns of small ones.
				// Columns: as many as the width holds with small tiles of
				// about 98px and as the songs fill (no empty places); the
				// tiles then fit the width exactly (the big one is two
				// small ones high: inner = (columns + 2) small + (columns
				// + 1) gaps).
				const auto byWidth = (inner - gap) / (Px(98) + gap) - 2;
				const auto bySongs = (int(list.size()) - 1) / 2;
				const auto columns = std::min(byWidth, bySongs);
				const auto small = (columns >= 2)
					? (inner - (columns + 1) * gap) / (columns + 2)
					: 0;
				if (columns >= 2) {
					const auto big = small * 2 + gap;
					at(0, QRect(pad, y, big, big));
					for (auto k = 0; k != columns * 2; ++k) {
						const auto col = k / 2;
						const auto row = k % 2;
						at(1 + k, QRect(
							pad + big + gap + col * (small + gap),
							y + row * (small + gap),
							small,
							small));
					}
					y += big + gap;
				} else {
					const auto big = (inner - gap) * 62 / 100;
					const auto small = (big - gap) / 2;
					const auto right = pad + big + gap;
					const auto smallWidth = inner - big - gap;
					at(0, QRect(pad, y, big, big));
					at(1, QRect(right, y, smallWidth, small));
					at(2, QRect(right, y + small + gap, smallWidth, small));
					y += big + gap;
					if (list.size() > 3) {
						at(3, QRect(pad, y, inner, small));
						y += small + gap;
					}
				}
				y += Px(10);
			}
			if (data.forYou.empty()
				&& (data.forYouLoading
					|| (data.chart.empty() && data.chartLoading))
				&& sectionShown(u"foryou"_q)) {
				header(Window::Tr(u"Для вас"_q));
				const auto gap = Px(8);
				const auto big = (inner - gap) * 62 / 100;
				const auto small = (big - gap) / 2;
				const auto right = pad + big + gap;
				MusicCovers::PaintSkeleton(p, QRect(pad, y, big, big), Px(12), this);
				MusicCovers::PaintSkeleton(p, QRect(right, y, inner - big - gap, small), Px(12), this);
				MusicCovers::PaintSkeleton(p, QRect(right, y + small + gap, inner - big - gap, small), Px(12), this);
				y += big + gap + Px(10);
			}
			// Mixes.
			if (!data.mixes.empty() && sectionShown(u"mixes"_q)) {
				// A shelf of two, with the arrows and the touchpad, as the
				// other shelves.
				const auto headerTop = y;
				header(Window::Tr(u"Миксы"_q));
				const auto perMix = std::max(2, (inner + Px(8)) / (Px(150) + Px(8)));
				const auto size = (inner - Px(8) * (perMix - 1)) / perMix;
				const auto total = int(data.mixes.size());
				auto &firstMix = _shelfFirst[2];
				firstMix = std::clamp(firstMix, 0, std::max(0, total - perMix));
				const auto shownFirst = firstMix;
				if (total > perMix) {
					const auto right = QRect(fullWidth() - pad - Px(26), headerTop, Px(26), Px(24));
					const auto left = right.translated(-Px(30), 0);
					paintArrowButton(p, left, false);
					paintArrowButton(p, right, true);
					if (_listRect.contains(left.center())) {
						_hits.push_back({ left, [=] {
							_shelfFirst[2] = std::max(0, shownFirst - perMix);
							update();
						} });
						_hits.push_back({ right, [=] {
							_shelfFirst[2] = std::min(total - perMix, shownFirst + perMix);
							update();
						} });
					}
				}
				_shelfRects.emplace_back(2, QRect(pad, y, inner, size + Px(44)));
				const auto count = std::min(perMix, total - firstMix);
				for (auto k = 0; k != count; ++k) {
					const auto i = firstMix + k;
					const auto &mix = data.mixes[i];
					const auto rect = QRect(pad + k * (size + Px(8)), y, size, size);
					if (rect.bottom() >= _listRect.y() && rect.y() <= _listRect.bottom()) {
						const auto image = mix.tracks.empty() ? QImage() : CoverOf(mix.tracks.front());
						MusicCovers::Paint(p, rect, image, Px(12));
						auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
						auto from = mix.from;
						auto to = mix.to;
						from.setAlpha(image.isNull() ? 255 : 0xC8);
						to.setAlpha(image.isNull() ? 255 : 0xC8);
						gradient.setColorAt(0., from);
						gradient.setColorAt(1., to);
						p.setPen(Qt::NoPen);
						p.setBrush(gradient);
						p.drawRoundedRect(QRectF(rect), Px(12), Px(12));
						p.setPen(Qt::white);
						p.setFont(FontOf(st::semiboldFont, 17));
						p.drawText(rect.marginsRemoved(QMargins(Px(8), Px(8), Px(8), Px(10))), Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap, mix.title);
						p.setPen(st::windowBoldFg);
						p.setFont(nameFont);
						p.drawText(QRect(rect.x() + Px(2), rect.bottom() + Px(6), size, Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(nameFont, mix.title, size - Px(4)));
						p.setPen(st::windowSubTextFg);
						p.setFont(dimFont);
						p.drawText(QRect(rect.x() + Px(2), rect.bottom() + Px(22), size, Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Elided(dimFont, mix.subtitle, size - Px(4)));
						if (_listRect.contains(rect.center())) {
							const auto tracks = mix.tracks;
							const auto title = mix.title;
							_hits.push_back({ rect.intersected(_listRect), [=] {
								_openedTitle = title;
								_openedTracks = tracks;
								_openedViaPage = true;
								_listScroll = 0;
								update();
							} });
						}
					}
				}
				y += size + Px(44) + Px(6);
			}
			// Shelves in one row with arrows, as on the music page:
			// favorites, then the songs from the chats.
			const auto shelf = [&](int key, const QString &title, const std::vector<Track> &tracks, bool viaPage, const QString &empty) {
				const auto headerTop = y;
				header(title);
				if (tracks.empty()) {
					p.setPen(st::windowSubTextFg);
					p.setFont(dimFont);
					p.drawText(QRect(pad, y, inner, Px(24)), Qt::AlignLeft | Qt::AlignVCenter, empty);
					y += Px(34);
					return;
				}
				const auto gap = Px(10);
				const auto kPerPage = std::max(3, (inner + gap) / (Px(100) + gap));
				const auto size = (inner - gap * (kPerPage - 1)) / kPerPage;
				const auto count = int(tracks.size());
				auto &first = _shelfFirst[key];
				first = std::clamp(first, 0, std::max(0, count - kPerPage));
				const auto shownFirst = first;
				const auto right = QRect(fullWidth() - pad - Px(26), headerTop, Px(26), Px(24));
				const auto left = right.translated(-Px(30), 0);
				if (count > kPerPage) {
					paintArrowButton(p, left, false);
					paintArrowButton(p, right, true);
					if (_listRect.contains(left.center())) {
						_hits.push_back({ left, [=] {
							_shelfFirst[key] = std::max(0, shownFirst - kPerPage);
							update();
						} });
						_hits.push_back({ right, [=] {
							_shelfFirst[key] = std::min(count - kPerPage, shownFirst + kPerPage);
							update();
						} });
					}
				}
				_shelfRects.emplace_back(key, QRect(pad, y, inner, size + Px(44)));
				for (auto i = first; i != std::min(count, first + kPerPage); ++i) {
					const auto &track = tracks[i];
					const auto rect = QRect(pad + (i - first) * (size + gap), y, size, size);
					if (rect.bottom() + Px(44) < _listRect.y() || rect.y() > _listRect.bottom()) {
						continue;
					}
					MusicCovers::PaintLoading(p, rect, CoverOf(track), Px(12), track.performer + '|' + track.title, this);
					const auto playing = (track.id && track.id == _id);
					if ((rect.contains(_mouse) && _listRect.contains(_mouse)) || playing) {
						p.setPen(Qt::NoPen);
						p.setBrush(QColor(0, 0, 0, 0x50));
						p.drawRoundedRect(QRectF(rect), Px(12), Px(12));
						const auto circle = QRect(rect.center().x() - Px(17), rect.center().y() - Px(17), Px(34), Px(34));
						p.setBrush(st::activeButtonBg);
						p.drawEllipse(circle);
						p.setBrush(st::activeButtonFg);
						const auto c = QPointF(circle.center()) + QPointF(0.5, 0.5);
						const auto u = Px(6);
						if (playing && _playing) {
							p.drawRoundedRect(QRectF(c.x() - u * 0.8, c.y() - u, u * 0.55, 2 * u), 1.5, 1.5);
							p.drawRoundedRect(QRectF(c.x() + u * 0.25, c.y() - u, u * 0.55, 2 * u), 1.5, 1.5);
						} else {
							auto play = QPainterPath();
							play.moveTo(c + QPointF(-u * 0.5, -u));
							play.lineTo(c + QPointF(u, 0));
							play.lineTo(c + QPointF(-u * 0.5, u));
							play.closeSubpath();
							p.drawPath(play);
						}
					}
					p.setPen(playing ? st::windowActiveTextFg : st::windowBoldFg);
					p.setFont(nameFont);
					p.drawText(QRect(rect.x() + Px(2), rect.bottom() + Px(6), size - Px(4), Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(nameFont, track.title, size - Px(4)));
					p.setPen(st::windowSubTextFg);
					p.setFont(dimFont);
					p.drawText(QRect(rect.x() + Px(2), rect.bottom() + Px(23), size - Px(4), Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Elided(dimFont, track.performer, size - Px(4)));
					const auto hit = QRect(rect.x(), rect.y(), size, size + Px(40)).intersected(_listRect);
					if (!hit.isEmpty()) {
						_hits.push_back({ hit, [=, list = tracks] {
							if (playing) {
								Media::Player::instance()->playPause(Type::Song);
							} else if (viaPage) {
								playFromPage(list, i);
							} else {
								playList(list, i);
							}
						} });
					}
				}
				y += size + Px(54);
			};
			if (!data.favorites.empty() && sectionShown(u"favorites"_q)) {
				shelf(0, Window::Tr(u"Любимые"_q), data.favorites, true, QString());
			}
			if (sectionShown(u"chatsongs"_q)) {
				shelf(1, Window::Tr(u"Песни из ваших чатов"_q), chatSongs(), false, Window::Tr(u"Ищем песни в ваших чатах…"_q));
			}
		}
		_listHeight = (y + _listScroll) - _listRect.y();
		p.restore();
		{
			// Soft edges: a tile cut by the player card fades out.
			const auto fade = Px(18);
			const auto bg = st::windowBg->c;
			auto transparent = bg;
			transparent.setAlpha(0);
			auto bottom = QLinearGradient(0, _listRect.bottom() - fade, 0, _listRect.bottom() + 1);
			bottom.setColorAt(0., transparent);
			bottom.setColorAt(1., bg);
			p.fillRect(QRect(0, _listRect.bottom() - fade, fullWidth(), fade + 1), bottom);
			if (_listScroll > 0) {
				auto top = QLinearGradient(0, _listRect.y(), 0, _listRect.y() + fade);
				top.setColorAt(0., bg);
				top.setColorAt(1., transparent);
				p.fillRect(QRect(0, _listRect.y(), fullWidth(), fade), top);
			}
		}

		// The player card on the blurred cover.
		const auto card = QRect(pad, playerTop, inner, playerHeight - Px(10));
		const auto image = nowCover();
		auto cardPath = QPainterPath();
		cardPath.addRoundedRect(QRectF(card), Px(16), Px(16));
		if (!image.isNull()) {
			const auto tiny = image.scaled(4, 4, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
				.scaled(card.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
			auto brush = QBrush(tiny);
			brush.setTransform(QTransform::fromTranslate(card.x(), card.y()));
			p.fillPath(cardPath, brush);
			p.fillPath(cardPath, QColor(0, 0, 0, 0x80));
		} else {
			// No cover: the colors of the placeholder cover (the plane of
			// Telegram), darkened as a cover is; the white names are read
			// on it in the light theme too (the light card hid them).
			auto gradient = QLinearGradient(card.topLeft(), card.bottomRight());
			gradient.setColorAt(0., QColor(0x2a, 0xab, 0xee));
			gradient.setColorAt(1., QColor(0x8e, 0x6b, 0xf5));
			p.fillPath(cardPath, gradient);
			p.fillPath(cardPath, QColor(0, 0, 0, 0x80));
		}
		_playerEdge = QRect(card.x(), card.y() - Px(6), card.width(), Px(12));
		{
			// The grip of the height at the top of the card.
			const auto grip = QRect(card.center().x() - Px(18), card.y() + Px(5), Px(36), Px(4));
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 255, 255, _playerEdge.contains(_mouse) || _resizingPlayer ? 0x90 : 0x38));
			p.drawRoundedRect(QRectF(grip), Px(2), Px(2));
		}
		// A taller card without the words of the song: the place goes to a
		// big cover in the middle, the names under it (it stood empty).
		const auto headBottom = card.y() + Px(14) + Px(112);
		// Tall: the player as on the music page (the big cover, the names
		// and the sung line under it), with the words or without.
		const auto rawSize = std::min(
			Px(112) + lyricsExtra - Px(52),
			card.width() - Px(28));
		// The words over the cover only on a big one (on a small one the
		// lines were cut and the buttons sat on them): else the sung line
		// under the names, with its own place (it sat on the seek line).
		const auto overlay = lyrics && (rawSize >= Px(200));
		const auto bigSize = (lyrics && !overlay)
			? (rawSize - Px(34))
			: rawSize;
		const auto bigCover = (lyricsExtra >= Px(60)) && (bigSize >= Px(112));
		const auto cover = bigCover
			? QRect(card.center().x() - bigSize / 2, card.y() + Px(18), bigSize, bigSize)
			: QRect(card.x() + Px(14), card.y() + Px(14), Px(112), Px(112));
		paintNowCover(p, cover, image, Px(12));
		const auto textLeft = cover.right() + Px(14);
		// The small cover: the heart and the karaoke button stand at the
		// top right, the lines end before them (the title ran under them).
		const auto textWidth = std::max(
			card.right() - textLeft - (bigCover ? Px(36) : Px(76)),
			Px(40));
		const auto titleFont = FontOf(st::semiboldFont, 16);
		if (_loading) {
			const auto light = QColor(255, 255, 255, 0x30);
			if (bigCover) {
				const auto middle = card.center().x();
				const auto y = cover.bottom() + Px(8);
				paintNamesLoading(p, QRect(middle - Px(80), y, Px(160), Px(22)), QRect(middle - Px(50), y + Px(22), Px(100), Px(22)), light);
			} else {
				paintNamesLoading(p, QRect(textLeft, cover.y() + Px(28), textWidth * 9 / 10, Px(22)), QRect(textLeft, cover.y() + Px(54), textWidth * 3 / 5, Px(18)), light);
			}
		}
		p.setPen(Qt::white);
		p.setFont(titleFont);
		if (bigCover) {
			const auto names = QRect(card.x() + Px(14), cover.bottom() + Px(8), card.width() - Px(28), Px(22));
			p.drawText(names, Qt::AlignHCenter | Qt::AlignVCenter,
				Elided(titleFont, _title, names.width()));
			p.setPen(QColor(255, 255, 255, 0xB0));
			p.setFont(FontOf(st::normalFont, 13));
			p.drawText(names.translated(0, Px(22)), Qt::AlignHCenter | Qt::AlignVCenter,
				Elided(FontOf(st::normalFont, 13), _performer, names.width()));
			if (lyrics && !overlay) {
				const auto line = names.translated(0, Px(48));
				p.save();
				p.setClipRect(line.marginsAdded({ 0, Px(4), 0, Px(4) }));
				paintLyricsLine(
					p,
					line,
					*lyrics,
					FontOf(st::semiboldFont, 14),
					QColor(255, 255, 255, 0x70),
					Qt::white,
					true,
					QPoint(contentShift(), 0));
				p.restore();
				_hits.push_back({ line, [=] { OpenKaraoke(this); } });
			} else if (overlay) {
				_coverLyricsSettling = PaintCoverLyrics(
					p,
					cover,
					*lyrics,
					lyricsPosition(),
					_coverLyricsOpen,
					_coverLyricsShown,
					_coverLyricsAt,
					_coverLyricsScroll,
					_mouse,
					_hits,
					[=] { OpenKaraoke(this); },
					[=] { update(); });
				_lyricsRect = cover.translated(contentShift(), 0);
			}
		} else {
		// With the words of the song the names go up: the sung line under
		// the performer.
		const auto up = lyrics ? Px(14) : 0;
		p.drawText(QRect(textLeft, cover.y() + Px(28) - up, textWidth, Px(44)), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
			QFontMetrics(titleFont).elidedText(_title, Qt::ElideRight, textWidth * 2));
		p.setPen(QColor(255, 255, 255, 0xB0));
		p.setFont(FontOf(st::normalFont, 13));
		p.drawText(QRect(textLeft, cover.y() + Px(74) - up, textWidth, Px(18)), Qt::AlignLeft | Qt::AlignVCenter,
			Elided(FontOf(st::normalFont, 13), _performer, textWidth));
		}
		if (!bigCover) {
			paintHeart(p, QRect(card.right() - Px(36), card.y() + Px(10), Px(28), Px(28)));
			const auto karaoke = QRect(card.right() - Px(68), card.y() + Px(10), Px(28), Px(28));
			PaintFullscreenIcon(
				p,
				karaoke,
				karaoke.contains(_mouse) ? QColor(255, 255, 255) : QColor(255, 255, 255, 0xB0));
			_hits.push_back({ karaoke, [=] { OpenKaraoke(this); } });
		} else if (!overlay) {
			// Tall, as the player of the music page: no words over the
			// cover, the karaoke button in its corner (the words have
			// their own one over the cover).
			const auto karaoke = QRect(
				cover.right() - Px(38),
				cover.y() + Px(12),
				Px(26),
				Px(26));
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, karaoke.contains(_mouse) ? 0x80 : 0x55));
			p.drawEllipse(karaoke);
			PaintFullscreenIcon(p, karaoke, Qt::white);
			_hits.push_back({ karaoke, [=] { OpenKaraoke(this); } });
		}

		const auto lyricsBlock = (lyrics && !bigCover && lyricsExtra >= Px(48))
			? QRect(card.x() + Px(14), cover.bottom() + Px(10), card.width() - Px(28), lyricsExtra - Px(2))
			: QRect();
		if (!lyricsBlock.isEmpty()) {
			// Lines around the sung one, as many as the height holds.
			const auto rowHeight = Px(26);
			const auto rows = std::max(1, lyricsBlock.height() / rowHeight);
			const auto at = Lyrics::Find(*lyrics, lyricsPosition());
			const auto current = std::max(at.line, 0);
			const auto count = int(lyrics->lines.size());
			const auto first = std::clamp(
				current - (rows - 1) / 2,
				0,
				std::max(0, count - rows));
			const auto top = lyricsBlock.y()
				+ (lyricsBlock.height() - rows * rowHeight) / 2;
			for (auto k = 0; k != rows && first + k < count; ++k) {
				const auto i = first + k;
				const auto sung = (i == current && at.line >= 0);
				Lyrics::PaintLine(
					p,
					QRect(lyricsBlock.x(), top + k * rowHeight, lyricsBlock.width(), rowHeight),
					lyrics->lines[i].text,
					sung ? at.lit : 0.,
					(i == current) ? FontOf(st::semiboldFont, 14) : FontOf(st::normalFont, 13),
					(i == current)
						? QColor(255, 255, 255, 0x70)
						: QColor(255, 255, 255, (i < current) ? 0x50 : 0x80),
					Qt::white,
					true);
			}
			_lyricsRect = lyricsBlock.translated(contentShift(), 0);
			_hits.push_back({ lyricsBlock, [=] { OpenKaraoke(this); } });
		} else if (lyrics && !bigCover) {
			const auto line = QRect(
				textLeft,
				cover.y() + Px(84),
				textWidth,
				Px(22));
			paintLyricsLine(
				p,
				line,
				*lyrics,
				FontOf(st::semiboldFont, 13),
				QColor(255, 255, 255, 0x70),
				Qt::white,
				false,
				QPoint(contentShift(), 0));
			_hits.push_back({ line, [=] { OpenKaraoke(this); } });
		}
		// The frames go on only for the filling line of the lyrics here.
		if ((lyrics && _playing) || (bigCover && _coverLyricsSettling)) {
			if (!_waves.animating()) {
				_waves.start();
			}
		} else {
			_waves.stop();
		}
		const auto seek = QRect(card.x() + Px(14), headBottom + Px(16) + lyricsExtra, card.width() - Px(28), Px(4));
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, 0x40));
		p.drawRoundedRect(QRectF(seek), Px(2), Px(2));
		p.setBrush(Qt::white);
		p.drawRoundedRect(QRectF(seek.x(), seek.y(), seek.width() * _progress, seek.height()), Px(2), Px(2));
		p.setPen(QColor(255, 255, 255, 0xB0));
		p.setFont(FontOf(st::normalFont, 11));
		p.drawText(QRect(seek.x(), seek.y() + Px(7), seek.width(), Px(14)), Qt::AlignLeft, DurationText(_position));
		p.drawText(QRect(seek.x(), seek.y() + Px(7), seek.width(), Px(14)), Qt::AlignRight, DurationText(_length));
		_hits.push_back({ seek.marginsAdded({ 0, Px(6), 0, Px(6) }), [=] {
			const auto progress = std::clamp((_mouse.x() - seek.x()) / double(std::max(1, seek.width())), 0., 1.);
			seekTo(progress);
		} });
		// Linked to another device: the line between the times; the cast
		// button at the left, under the time.
		PaintCastLine(
			p,
			QRect(seek.x() + Px(40), seek.y() + Px(7), seek.width() - Px(80), Px(16)),
			_session,
			_mouse,
			_hits,
			style::al_center,
			11);
		PaintCastButton(
			p,
			QRect(card.x() + Px(10), seek.bottom() + Px(17), Px(30), Px(30)),
			_session,
			_mouse,
			QColor(255, 255, 255, 0xB0),
			QColor(255, 255, 255),
			_hits);

		// Repeat, previous, play, next, close.
		// The volume under the times of the seek line: small, at the right.
		PaintVolume(
			this,
			p,
			QRect(card.right() - Px(14) - Px(76) - Px(6) - Px(20), seek.bottom() + Px(22), Px(20), Px(20)),
			Px(76),
			_mouse,
			QColor(255, 255, 255),
			QColor(255, 255, 255, 0xB0),
			QColor(255, 255, 255, 0x30),
			_hits,
			[=] { return _mouse; },
			[=] { update(); });
		const auto rowY = seek.bottom() + Px(26) + Px(22);
		const auto center = card.x() + card.width() / 2;
		const auto play = QRect(center - Px(23), rowY, Px(46), Px(46));
		const auto prev = QRect(play.x() - Px(50), rowY + Px(7), Px(32), Px(32));
		const auto next = QRect(play.right() + Px(18), rowY + Px(7), Px(32), Px(32));
		const auto loop = QRect(card.x() + Px(12), rowY + Px(7), Px(32), Px(32));
		const auto close = QRect(card.right() - Px(44), rowY + Px(7), Px(32), Px(32));
		if (bigCover) {
			// Tall: the heart in the row of the buttons, as on the music
			// page.
			const auto middle = (next.right() + close.x()) / 2;
			paintHeart(p, QRect(middle - Px(14), rowY + Px(9), Px(28), Px(28)));
		}
		paintPlayButton(p, play);
		paintSkip(p, prev, false, prev.contains(_mouse) ? QColor(255, 255, 255) : QColor(255, 255, 255, 0xC0));
		paintSkip(p, next, true, next.contains(_mouse) ? QColor(255, 255, 255) : QColor(255, 255, 255, 0xC0));
		const auto looping = (Core::App().settings().playerRepeatMode() == Media::RepeatMode::One);
		const auto &loopIcon = looping ? st::mediaPlayerRepeatOneIcon : st::mediaPlayerRepeatDisabledIcon;
		loopIcon.paint(p, loop.x() + (loop.width() - loopIcon.width()) / 2, loop.y() + (loop.height() - loopIcon.height()) / 2, fullWidth(),
			looping ? st::windowActiveTextFg->c : QColor(255, 255, 255, 0xB0));
		_hits.push_back({ loop, [=] {
			auto &settings = Core::App().settings();
			settings.setPlayerRepeatMode((settings.playerRepeatMode() == Media::RepeatMode::One) ? Media::RepeatMode::None : Media::RepeatMode::One);
			Core::App().saveSettingsDelayed();
		} });
		{
			auto pen = QPen(close.contains(_mouse) ? QColor(255, 255, 255) : QColor(255, 255, 255, 0xB0), Px(2));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			const auto c = QPointF(close.center()) + QPointF(0.5, 0.5);
			const auto d = Px(5);
			p.drawLine(c + QPointF(-d, -d), c + QPointF(d, d));
			p.drawLine(c + QPointF(-d, d), c + QPointF(d, -d));
			_hits.push_back({ close, [=] { stopNow(); } });
		}

		// "Слушают в чатах": round userpics, a chat opens its songs above.
		if (!sectionShown(u"chats"_q)) {
			return;
		}
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 14));
		p.drawText(QRect(pad, shelfTop + Px(4), inner, Px(20)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Слушают в чатах"_q));
		const auto itemWidth = Px(68);
		const auto perRow = std::max(1, inner / itemWidth);
		const auto &chats = page()->homeData().chats;
		// All the chats, not only the first row: arrows and the touchpad.
		const auto total = int(chats.size());
		auto &firstChat = _shelfFirst[3];
		firstChat = std::clamp(firstChat, 0, std::max(0, total - perRow));
		const auto shownFirst = firstChat;
		if (total > perRow) {
			const auto right = QRect(fullWidth() - pad - Px(26), shelfTop + Px(2), Px(26), Px(24));
			const auto left = right.translated(-Px(30), 0);
			paintArrowButton(p, left, false);
			paintArrowButton(p, right, true);
			_hits.push_back({ left, [=] {
				_shelfFirst[3] = std::max(0, shownFirst - perRow);
				update();
			} });
			_hits.push_back({ right, [=] {
				_shelfFirst[3] = std::min(total - perRow, shownFirst + perRow);
				update();
			} });
		}
		_shelfRects.emplace_back(3, QRect(pad, shelfTop + Px(30), inner, Px(80)));
		for (auto k = 0; k != std::min(perRow, total - firstChat); ++k) {
			const auto i = firstChat + k;
			const auto &chat = chats[i];
			const auto item = QRect(pad + k * itemWidth, shelfTop + Px(30), itemWidth, Px(80));
			const auto avatar = QRect(item.x() + (itemWidth - Px(54)) / 2, item.y(), Px(54), Px(54));
			chat.peer->paintUserpic(p, _userpics[chat.peer], avatar.x(), avatar.y(), avatar.width(), true);
			if (item.contains(_mouse) || _openedTitle == ChatName(chat.peer)) {
				p.setPen(QPen(st::activeButtonBg, Px(2)));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(QRectF(avatar).adjusted(-Px(2), -Px(2), Px(2), Px(2)));
			}
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 11));
			p.drawText(QRect(item.x(), avatar.bottom() + Px(4), itemWidth, Px(16)), Qt::AlignHCenter | Qt::AlignVCenter,
				Elided(FontOf(st::normalFont, 11), ChatName(chat.peer), itemWidth - Px(4)));
			const auto name = ChatName(chat.peer);
			const auto chatTracks = chat.tracks;
			_hits.push_back({ item, [=] {
				_openedTitle = name;
				_openedTracks = chatTracks;
				_openedViaPage = false;
				_listScroll = 0;
				update();
			} });
		}
	}

	void setupPlayer() {
		const auto player = Media::Player::instance();
		const auto refresh = [=] {
			// What the full repaint depends on; when only the position
			// moved, the folded strip repaints just its track line (the
			// whole strip several times a second made the wave stall).
			const auto wasActive = _active;
			const auto wasPlaying = _playing;
			const auto wasId = _id;
			const auto wasOutside = _outside;
			const auto wasTitle = _title;
			const auto wasDocument = _document;
			const auto wasPerformer = _performer;
			const auto wasRemote = _remote;
			const auto wasPosition = _position;
			const auto wasLength = _length;
			const auto wasProgress = _progress;
			const auto state = player->getState(Type::Song);
			CheckPendingPlays(state);
			_active = state.id && !Media::Player::IsStoppedOrStopping(state.state);
			_id = _active ? state.id.contextId() : FullMsgId();
			_document = _active ? state.id.audio() : nullptr;
			_playing = _active && Media::Player::ShowPauseIcon(state.state);
			_position = (state.frequency > 0) ? state.position * 1000 / state.frequency : 0;
			_length = (state.frequency > 0) ? state.length * 1000 / state.frequency : 0;
			_progress = (state.length > 0) ? std::clamp(state.position / double(state.length), 0., 1.) : 0.;
			const auto song = _document ? _document->song() : nullptr;
			_title = (song && !song->title.isEmpty()) ? song->title : _document ? _document->filename() : QString();
			_performer = song ? song->performer : QString();
			_outside = false;
			if (!_active) {
				const auto &outside = SystemMusic::Current();
				if (outside.valid()) {
					_outside = true;
					_active = true;
					_playing = outside.playing;
					_position = outside.position;
					_length = outside.duration;
					_progress = (outside.duration > 0)
						? std::clamp(outside.position / double(outside.duration), 0., 1.)
						: 0.;
					_title = outside.title;
					_performer = outside.performer.isEmpty()
						? outside.source
						: outside.performer;
				}
			}
			// A chosen song still being found: its name and a loading mark.
			_pendingNow = PendingData().has_value();
			if (_pendingNow) {
				_active = true;
				_playing = false;
				_title = PendingData()->title;
				_performer = PendingData()->performer;
				if (!_spin.animating()) {
					_spin.start();
				}
			} else if (_spin.animating()) {
				_spin.stop();
			}
			// The remote of another device: what plays there.
			_remote = _remoteLocked = _loading = false;
			if (Cast::CurrentMode(_session) == Cast::Mode::Remote) {
				const auto remote = Cast::Remote(_session);
				if (remote.waiting) {
					_active = _remote = _loading = _pendingNow = true;
					_remoteTrack = Track();
					_playing = _outside = false;
					_id = FullMsgId();
					_document = nullptr;
					_position = _length = 0;
					_progress = 0.;
					_title = _performer = QString();
					if (!_spin.animating()) {
						_spin.start();
					}
				} else if (!remote.valid()) {
					// Nothing plays on the device this one controls.
					if (_active) {
					}
					_active = false;
				} else {
					_remote = true;
					_remoteLocked = remote.locked;
					_remoteTrack = TrackFromCast(
						_session,
						remote.queue[remote.index]);
					_active = true;
					// v2.0: chosen here, starting on the host: the
					// loading mark, as for a song chosen to play here.
					_pendingNow = remote.starting;
					if (!_pendingNow) {
						if (_spin.animating()) {
							_spin.stop();
						}
					} else if (!_spin.animating()) {
						_spin.start();
					}
					_outside = false;
					_id = FullMsgId();
					_document = nullptr;
					_playing = remote.playing;
					_position = remote.position;
					_length = remote.duration;
					_progress = (remote.duration > 0)
						? std::clamp(remote.position / double(remote.duration), 0., 1.)
						: 0.;
					_title = _remoteTrack.title;
					_performer = _remoteTrack.performer;
				}
			}
			if (!_active && wasActive) {
				_last = LastShown{ wasId, wasDocument, wasTitle, wasPerformer, wasRemote, wasOutside, wasPosition, wasLength, wasProgress };
			}
			if (!_active && _last && !isHidden()) {
				// Stopped, going away: the song stays in it to the end (an
				// empty player was seen before it was hidden).
				_id = _last->id;
				_document = _last->document;
				_title = _last->title;
				_performer = _last->performer;
				_remote = _last->remote;
				_outside = _last->outside;
				_position = _last->position;
				_length = _last->length;
				_progress = _last->progress;
			} else {
				_last = std::nullopt;
			}
			if (!_remote || !_playing) {
				_castTimer.cancel();
			} else if (!_castTimer.isActive()) {
				_castTimer.callEach(500);
			}
			refreshVisibility();
			const auto onlyPosition = (wasActive == _active)
				&& (wasPlaying == _playing)
				&& (wasId == _id)
				&& (wasOutside == _outside)
				&& (wasTitle == _title);
			if (onlyPosition && waveArea()) {
				// The running wave repaints the line anyway.
				if (!_waves.animating()) {
					update(_wavesRect);
				}
			} else {
				update();
			}
		};
		player->updatedNotifier(
		) | rpl::filter([](const Media::Player::TrackState &state) {
			return (state.id.type() == Type::Song);
		}) | rpl::on_next(refresh, lifetime());
		player->trackChanged(
		) | rpl::filter(rpl::mappers::_1 == Type::Song) | rpl::on_next(refresh, lifetime());
		player->stops(Type::Song) | rpl::on_next(refresh, lifetime());
		SystemMusic::Changes() | rpl::on_next(refresh, lifetime());
		PendingChanges().events() | rpl::on_next(refresh, lifetime());
		// The remote of another device: its state and the position running.
		_castTimer.setCallback(refresh);
		Cast::Changes() | rpl::on_next(refresh, lifetime());
		refresh();
	}

	// The queue after the playing song: of the music page, or of the
	// device this one controls.
	[[nodiscard]] std::vector<Track> queuedAhead(int count) {
		if (_remote) {
			auto result = std::vector<Track>();
			const auto remote = Cast::Remote(_session);
			for (auto i = remote.index + 1;
				remote.valid()
					&& i < int(remote.queue.size())
					&& int(result.size()) < count;
				++i) {
				result.push_back(TrackFromCast(_session, remote.queue[i]));
			}
			return result;
		}
		return page()->queuedAhead(count);
	}
	void playAhead(int skip) {
		if (_remote) {
			Cast::RemoteJump(_session, Cast::Remote(_session).index + skip);
			return;
		}
		page()->playAhead(skip);
	}
	[[nodiscard]] std::optional<Track> nextQueued() {
		if (_remote) {
			const auto ahead = queuedAhead(1);
			return ahead.empty()
				? std::nullopt
				: std::make_optional(ahead.front());
		}
		return page()->nextQueued();
	}

	[[nodiscard]] QImage nowCover() {
		if (_remote) {
			return CoverOf(_remoteTrack);
		}
		if (_pendingNow && PendingData() && !PendingData()->cover.isNull()) {
			return PendingData()->cover;
		}
		auto result = _outside
			? SystemMusic::Current().cover
			: _document
			? MusicCovers::Get(_document, _id)
			: QImage();
		// No cover found: the picture of the media controls of Windows,
		// then the album cover by the name.
		if (result.isNull() && !_title.isEmpty()) {
			const auto &outside = SystemMusic::Current();
			if (!_outside
				&& outside.valid()
				&& !outside.cover.isNull()
				&& MusicCovers::Normalized(outside.title)
					== MusicCovers::Normalized(_title)) {
				result = outside.cover;
			} else if (_outside) {
				result = MusicCovers::GetByName(_performer, _title);
			}
		}
		return result;
	}

	void togglePlay() {
		if (_remote) {
			Cast::RemoteTogglePlay(_session);
		} else if (_outside) {
			SystemMusic::TogglePlayPause();
		} else {
			Media::Player::instance()->playPause(Type::Song);
		}
	}

	void seekTo(double progress) {
		if (_remote) {
			Cast::RemoteSeek(_session, progress);
			return;
		} else if (_outside) {
			SystemMusic::Seek(progress);
			return;
		}
		Media::Player::instance()->startSeeking(Type::Song);
		Media::Player::instance()->finishSeeking(Type::Song, progress);
	}

	void stopNow() {
		if (!_outside) {
			if (const auto music = page()) {
				music->stopQueue();
			}
			Media::Player::instance()->stop(Type::Song);
		} else if (_playing) {
			SystemMusic::TogglePlayPause();
		}
	}

	[[nodiscard]] bool hasHeart() const {
		return _document || _outside || _remote;
	}

	[[nodiscard]] bool nowLiked() const {
		return _remote
			? Cast::Remote(_session).liked
			: _outside
			? OutsideLiked(_session)
			: (_document && _session->data().savedMusic().has(_document));
	}

	void toggleLike() {
		if (_remote) {
			// The heart of the song on the host.
			Cast::RemoteLike(_session, !Cast::Remote(_session).liked);
			return;
		} else if (_outside) {
			page()->toggleOutsideLike();
			return;
		} else if (!_document) {
			return;
		}
		// It called itself here (the stack ran out on a heart).
		auto &saved = _session->data().savedMusic();
		if (saved.has(_document)) {
			saved.remove(_document);
		} else {
			saved.save(_document, Data::FileOrigin(_id));
		}
		update();
	}

	void playList(std::vector<Track> tracks, int index) {
		page()->playTracks(std::move(tracks), index);
	}

	void playNext() {
		if (_remote) {
			Cast::RemoteNext(_session);
			return;
		} else if (_outside) {
			SystemMusic::Next();
			return;
		}
		page()->playNextTrack();
	}

	void playPrevious() {
		if (_remote) {
			Cast::RemotePrevious(_session);
			return;
		} else if (_outside) {
			SystemMusic::Previous();
			return;
		}
		page()->playPreviousTrack();
	}

	void runSearch() {
		const auto query = _search->getLastText().trimmed();
		_query = (query.size() >= 2) ? query : QString();
		_listScroll = 0;
		update();
		if (!_query.isEmpty()) {
			page()->searchFor(_query);
		}
	}

	const not_null<SessionController*> _controller;
	const not_null<Main::Session*> _session;
	object_ptr<Ui::InputField> _search;
	base::Timer _searchTimer;
	base::Timer _peekTimer;
	bool _collapsed = false;
	int _widthUnits = kWidthDefault;
	int _playerExtraUnits = 0;
	int _playerExtraMax = 0;
	bool _coverLyricsOpen = QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat).value(u"lyrics_open"_q, false).toBool();
	float64 _coverLyricsShown = -1.;
	crl::time _coverLyricsAt = 0;
	float64 _coverLyricsScroll = 0.;
	bool _coverLyricsSettling = false;
	QRect _playerEdge;
	bool _resizingPlayer = false;
	int _resizeFromY = 0;
	int _resizeFromExtra = 0;
	bool _resizing = false;
	int _resizeFromX = 0;
	int _resizeFromWidth = 0;
	std::vector<std::pair<QString, bool>> _sections = {
		{ u"lyrics"_q, true },
		{ u"foryou"_q, true },
		{ u"mixes"_q, true },
		{ u"favorites"_q, true },
		{ u"chatsongs"_q, true },
		{ u"chats"_q, true },
	};
	base::unique_qptr<Ui::PopupMenu> _menu;
	bool _peek = false;
	QRect _wavesRect;
	std::vector<double> _waveLevels;
	std::vector<double> _waveNoise;
	crl::time _waveLast = 0;
	crl::time _waveNoiseAt = 0;
	crl::time _waveHeard = 0;
	double _waveAmp = 0.;
	crl::time _wavesPaintedAt = 0;
	QRect _lyricsRect;
	QRect _badgeRect;
	QRect _stripRect;
	QColor _tint;
	qint64 _tintKey = -1;
	float64 _mutedVolume = 0.5;
	bool _barLyrics = QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat).value(u"bar_lyrics"_q, true).toBool();
	crl::time _lyricsSeen = -1;
	crl::time _lyricsSeenAt = 0;
	crl::time _lyricsStepAt = 0;
	double _lyricsShown = 0.;
	double _progressSeen = -1.;
	crl::time _progressAt = 0;
	double _progressShown = 0.;
	base::flat_map<int, int> _shelfFirst;
	std::vector<std::pair<int, QRect>> _shelfRects;

	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);
	QRect _listRect;
	int _listScroll = 0;
	int _listHeight = 0;

	QString _query;
	bool _searching = false;
	std::vector<Track> _found;
	std::vector<Track> _chatShuffled;
	int _chatsSource = -1;
	base::Timer _hideTimer;
	Ui::Animations::Simple _width;
	Ui::Animations::Simple _appear;
	float64 _appearTo = 0.;
	bool _coveredByPage = false;
	Ui::Animations::Simple _coverFade;
	QImage _coverNow;
	QImage _coverWas;
	// A remote just linked: what plays there is not known yet.
	bool _loading = false;
	int _widthFrom = 0;
	int _widthTo = 0;
	bool _wasLeft = false;
	QString _openedTitle;
	std::vector<Track> _openedTracks;
	bool _openedViaPage = false;
	bool _pageSubscribed = false;
	// By the frames of the screen: one repaint a frame, evenly spaced.
	Window::Vsync::Animation _waves;
	Ui::Animations::Basic _spin;
	bool _pendingNow = false;
	base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> _userpics;

	bool _active = false;
	bool _playing = false;
	// The remote of another device: its song, its controls waiting.
	bool _remote = false;
	bool _remoteLocked = false;
	Track _remoteTrack;
	base::Timer _castTimer;
	struct LastShown {
		FullMsgId id;
		DocumentData *document = nullptr;
		QString title;
		QString performer;
		bool remote = false;
		bool outside = false;
		crl::time position = 0;
		crl::time length = 0;
		double progress = 0.;
	};
	std::optional<LastShown> _last;
	FullMsgId _id;
	DocumentData *_document = nullptr;
	QString _title;
	QString _performer;
	bool _outside = false;
	crl::time _position = 0;
	crl::time _length = 0;
	double _progress = 0.;

};

[[nodiscard]] QWidget *FindPage(not_null<SessionController*> controller) {
	return controller->content()->findChild<QWidget*>(
		MusicPageObjectName(),
		Qt::FindDirectChildrenOnly);
}

void RelayoutMain(not_null<SessionController*> controller) {
	// The main widget places the page in its layout.
	const auto main = controller->content();
	main->resize(main->width() + 1, main->height());
	main->resize(main->width() - 1, main->height());
}

} // namespace

QString MusicPageObjectName() {
	return u"tgcheck_music_page"_q;
}

namespace {

[[nodiscard]] MusicSidePanel *FindSide(
		not_null<SessionController*> controller) {
	return static_cast<MusicSidePanel*>(
		controller->content()->findChild<QWidget*>(
			u"tgcheck_music_side"_q,
			Qt::FindDirectChildrenOnly));
}

} // namespace

void MusicPlayNext(not_null<SessionController*> controller) {
	if (const auto page = controller->widget()->sessionContent()
			? static_cast<MusicPage*>(FindPage(controller))
			: nullptr) {
		page->playNextTrack();
	} else {
		Media::Player::instance()->next(AudioMsgId::Type::Song);
	}
}

void MusicPlayPrevious(not_null<SessionController*> controller) {
	if (const auto page = controller->widget()->sessionContent()
			? static_cast<MusicPage*>(FindPage(controller))
			: nullptr) {
		page->playPreviousTrack();
	} else {
		Media::Player::instance()->previous(AudioMsgId::Type::Song);
	}
}

namespace {

[[nodiscard]] MusicPage *ActiveMusicPage() {
	const auto window = Core::App().activePrimaryWindow();
	const auto controller = window ? window->sessionController() : nullptr;
	if (!controller || !controller->widget()->sessionContent()) {
		return nullptr;
	}
	return static_cast<MusicPage*>(FindPage(controller));
}

} // namespace

bool MusicSystemSkip(bool next) {
	const auto page = ActiveMusicPage();
	if (!page) {
		return false;
	}
	if (next) {
		page->playNextTrack();
	} else {
		page->playPreviousTrack();
	}
	return true;
}

bool MusicQueueAvailable() {
	return ActiveMusicPage() != nullptr;
}

void MusicToggleOutsideLike(not_null<SessionController*> controller) {
	if (!controller->widget()->sessionContent()) {
		return;
	}
	auto page = static_cast<MusicPage*>(FindPage(controller));
	if (!page) {
		page = Ui::CreateChild<MusicPage>(
			controller->content().get(),
			controller);
		page->hide();
	}
	page->toggleOutsideLike();
}

bool MusicOutsideLiked(not_null<SessionController*> controller) {
	return OutsideLiked(&controller->session());
}

void EnsureMusicSidePanel(not_null<SessionController*> controller) {
	// The rail is made before the main widget exists: wait for it,
	// asking for it earlier crashed the app on start. On a switch of the
	// account the rail of the new account is made while the window still
	// holds the main widget of the old one: the player went there and
	// died with it, the chats of the new account had none.
	const auto window = controller->widget();
	const auto main = window->sessionContent();
	if (!main || main->controller() != controller) {
		base::call_delayed(300, controller, [=] {
			EnsureMusicSidePanel(controller);
		});
		return;
	}
	if (!FindSide(controller)) {
		Ui::CreateChild<MusicSidePanel>(
			controller->content().get(),
			controller);
	}
	// The page is made a moment after the start, hidden: its first opening
	// only shows it.
	base::call_delayed(2500, controller, [=] {
		const auto main = controller->widget()->sessionContent();
		if (main && main->controller() == controller && !FindPage(controller)) {
			Ui::CreateChild<MusicPage>(
				controller->content().get(),
				controller)->hide();
		}
	});
}

void RestoreFocusAfterOverlay(not_null<SessionController*> controller) {
	if (controller->activeChatCurrent()) {
		controller->widget()->setInnerFocus();
	} else {
		controller->widget()->setFocus();
	}
}

void ShowMusicPage(not_null<SessionController*> controller) {
	auto page = FindPage(controller);
	if (!page) {
		page = Ui::CreateChild<MusicPage>(
			controller->content().get(),
			controller);
	}
	page->show();
	page->raise();
	if (const auto side = FindSide(controller)) {
		side->refreshVisibility();
	}
	RelayoutMain(controller);
}

void HideMusicPage(not_null<SessionController*> controller) {
	if (const auto page = FindPage(controller)) {
		if (!page->isHidden()) {
			// The keys off the page first: hidden with the keys in its
			// search, Qt gave them to the next field, the search of the
			// chats (it opened its search there).
			if (const auto focused = QApplication::focusWidget()) {
				if (page->isAncestorOf(focused)) {
					controller->widget()->setFocus();
				}
			}
			page->hide();
			static_cast<MusicPage*>(page)->reshuffleChatSongs();
			if (const auto side = FindSide(controller)) {
				side->refreshVisibility();
			}
			RelayoutMain(controller);
			// The chat is seen again: what is in it is read now; the keys go
			// to its field (no chat: to the window, not to the search).
			crl::on_main(controller, [=] {
				controller->widget()->checkActivation();
				RestoreFocusAfterOverlay(controller);
			});
		}
	}
}

bool MusicPageShown(not_null<SessionController*> controller) {
	if (!controller->widget()->sessionContent()) {
		return false;
	}
	const auto page = FindPage(controller);
	return page && !page->isHidden();
}

std::optional<MusicPendingSong> MusicPending() {
	const auto &pending = PendingData();
	if (!pending) {
		return std::nullopt;
	}
	return MusicPendingSong{
		.title = pending->title,
		.performer = pending->performer,
		.cover = pending->cover,
	};
}

rpl::producer<> MusicPendingChanges() {
	return PendingChanges().events();
}

namespace {

// The music page of a window of the session (made hidden when asked and
// there is none yet, as the side player does).
[[nodiscard]] MusicPage *CastPage(
		not_null<Main::Session*> session,
		bool create) {
	for (const auto &controller : session->windows()) {
		if (!controller->widget()->sessionContent()) {
			continue;
		} else if (const auto page = FindPage(controller)) {
			return static_cast<MusicPage*>(page);
		}
	}
	// The account linked to the remote is not the one shown (switched
	// during the cast): its window is of the other account now, the
	// commands of the remote went nowhere and nothing could be started.
	// The music is of the app: the page of the account shown plays it.
	const auto shown = [&]() -> SessionController* {
		const auto window = Core::App().activePrimaryWindow();
		const auto controller = window ? window->sessionController() : nullptr;
		return (controller && controller->widget()->sessionContent())
			? controller
			: nullptr;
	}();
	if (session->windows().empty() && shown) {
		if (const auto page = FindPage(shown)) {
			return static_cast<MusicPage*>(page);
		}
	}
	if (!create) {
		return nullptr;
	}
	for (const auto &controller : session->windows()) {
		if (!controller->widget()->sessionContent()) {
			continue;
		}
		const auto page = Ui::CreateChild<MusicPage>(
			controller->content().get(),
			controller.get());
		page->hide();
		return page;
	}
	if (shown) {
		const auto page = Ui::CreateChild<MusicPage>(
			shown->content().get(),
			shown);
		page->hide();
		return page;
	}
	return nullptr;
}

// TG Check: the songs of the music page in the attach box.
class AttachSongs final : public MusicAttachList {
public:
	AttachSongs(
		QWidget *parent,
		not_null<SessionController*> controller,
		bool search)
	: MusicAttachList(parent)
	, _controller(controller)
	, _session(&controller->session())
	, _search(search) {
		setMouseTracking(true);
		if (!_search) {
			if (const auto page = CastPage(_session, true)) {
				_heard = page->heardTracks();
			}
			_shown = kFirst;
		}
		MusicCovers::Updates() | rpl::on_next([=] {
			update();
		}, lifetime());
		const auto player = Media::Player::instance();
		rpl::merge(
			player->updatedNotifier() | rpl::to_empty,
			player->trackChanged() | rpl::to_empty
		) | rpl::on_next([=] {
			update();
		}, lifetime());
		rebuild();
	}

	void setQuery(const QString &query) override {
		if (!_search || _query == query) {
			return;
		}
		_query = query;
		_heard.clear();
		_bots.clear();
		_busy = (query.size() >= 2);
		if (_busy) {
			if (const auto page = CastPage(_session, true)) {
				for (const auto &track : page->heardTracks()) {
					if (MusicPage::Matches(track, query)) {
						_heard.push_back(track);
						if (_heard.size() == 6) {
							break;
						}
					}
				}
			}
			const auto answers = std::make_shared<std::vector<
				std::pair<int, std::vector<Track>>>>();
			SearchBots(_session, QPointer<QObject>(this), query, 12, [=](
					std::vector<Track> tracks) {
				if (_query != query) {
					return false;
				}
				tracks.erase(ranges::remove_if(tracks, [](const Track &t) {
					return !t.document
						|| (t.duration > 0
							&& t.duration < 60 * crl::time(1000));
				}), end(tracks));
				answers->emplace_back(int(answers->size()), std::move(tracks));
				_bots = MusicPage::Mixed(*answers, _heard);
				rebuild();
				return true;
			}, crl::guard(this, [=] {
				if (_query == query) {
					_busy = false;
					_changes.fire({});
				}
			}));
		}
		rebuild();
	}

	bool hasRows() const override {
		return !_rows.empty();
	}
	bool busy() const override {
		return _busy;
	}
	rpl::producer<> stateChanged() const override {
		return _changes.events();
	}
	rpl::producer<> selectionChanged() const override {
		return _selectionChanges.events();
	}
	const std::vector<MusicAttachSong> &selected() const override {
		return _selected;
	}
	void setSelectedLimit(int limit) override {
		_limit = limit;
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return _height;
	}

	void paintEvent(QPaintEvent *e) override {
		if (_rows.empty()) {
			return;
		}
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto clip = e->rect();
		const auto pad = st::overviewFileLayout.songPadding.left();
		for (const auto &[top, title] : _titles) {
			p.setPen(st::windowActiveTextFg);
			p.setFont(FontOf(st::semiboldFont, 14));
			p.drawText(
				QRect(pad, top, width() - pad * 2, kTitle()),
				Qt::AlignLeft | Qt::AlignVCenter,
				title);
		}
		const auto state = Media::Player::instance()->getState(
			AudioMsgId::Type::Song);
		auto finding = false;
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			const auto rect = QRect(0, row.top, width(), kRow());
			if (!rect.intersects(clip)) {
				continue;
			}
			finding = paintRow(p, i, rect, state) || finding;
		}
		if (_more.isValid()) {
			if (_more.contains(_mouse)) {
				p.fillRect(_more, st::windowBgOver);
			}
			p.setPen(st::windowActiveTextFg);
			p.setFont(FontOf(st::semiboldFont, 13));
			p.drawText(
				_more.adjusted(pad + Px(42) + Px(12), 0, 0, 0),
				Qt::AlignLeft | Qt::AlignVCenter,
				Window::Tr(u"Показать ещё"_q));
		}
		if (finding != _spin.animating()) {
			if (finding) {
				_spin.start();
			} else {
				_spin.stop();
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		setCursor((rowAt(_mouse) >= 0 || _more.contains(_mouse))
			? style::cur_pointer
			: style::cur_default);
		update();
	}
	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		update();
	}
	void mousePressEvent(QMouseEvent *e) override {
		_pressed = (e->button() == Qt::LeftButton) ? rowAt(e->pos()) : -1;
		_morePressed = (e->button() == Qt::LeftButton)
			&& _more.contains(e->pos());
	}
	void mouseReleaseEvent(QMouseEvent *e) override {
		const auto pressed = std::exchange(_pressed, -1);
		if (std::exchange(_morePressed, false) && _more.contains(e->pos())) {
			_shown += kMore;
			rebuild();
			return;
		}
		const auto index = rowAt(e->pos());
		if (index < 0 || index != pressed) {
			return;
		}
		if (coverRect(_rows[index].top).contains(e->pos())) {
			play(_rows[index].track);
		} else {
			toggle(_rows[index].track);
		}
	}

private:
	static constexpr auto kFirst = 5;
	static constexpr auto kMore = 20;

	struct Row {
		Track track;
		int top = 0;
	};

	[[nodiscard]] static int kRow() {
		return Px(56);
	}
	[[nodiscard]] static int kTitle() {
		return Px(36);
	}
	[[nodiscard]] static QString Key(const Track &track) {
		return track.document
			? QString::number(track.document->id)
			: (MusicCovers::Normalized(track.performer)
				+ '|'
				+ MusicCovers::Normalized(track.title));
	}

	[[nodiscard]] QRect coverRect(int top) const {
		const auto size = Px(42);
		return QRect(
			st::overviewFileLayout.songPadding.left(),
			top + (kRow() - size) / 2,
			size,
			size);
	}
	[[nodiscard]] int rowAt(QPoint point) const {
		for (auto i = 0; i != int(_rows.size()); ++i) {
			if (QRect(0, _rows[i].top, width(), kRow()).contains(point)) {
				return i;
			}
		}
		return -1;
	}
	// The song with its file: found before by its name.
	[[nodiscard]] Track fileOf(const Track &track) const {
		const auto i = track.document
			? end(_files)
			: _files.find(Key(track));
		return (i != end(_files)) ? i->second : track;
	}
	[[nodiscard]] bool isSelected(DocumentData *document) const {
		return document && ranges::contains(
			_selected,
			document,
			&MusicAttachSong::document);
	}

	// Whether its file is being looked for (the circle goes round).
	bool paintRow(
			QPainter &p,
			int index,
			QRect rect,
			const Media::Player::TrackState &state) {
		const auto &track = _rows[index].track;
		const auto key = Key(track);
		const auto document = fileOf(track).document;
		const auto finding = _finding.contains(key);
		const auto chosen = isSelected(document) || _wanted.contains(key);
		const auto over = rect.contains(_mouse);
		const auto on = document
			&& (state.id.audio() == document)
			&& !Media::Player::IsStoppedOrStopping(state.state);
		const auto plays = on && !Media::Player::IsPausedOrPausing(state.state);
		if (over) {
			p.fillRect(rect, st::windowBgOver);
		}
		const auto cover = coverRect(rect.top());
		MusicCovers::Paint(p, cover, CoverOf(track), Px(10));
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, cover.contains(_mouse) ? 120 : 80));
		p.drawRoundedRect(QRectF(cover), Px(10), Px(10));
		const auto center = QPointF(cover.center()) + QPointF(0.5, 0.5);
		if (finding) {
			auto pen = QPen(Qt::white, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto radius = Px(9) * 1.;
			p.drawArc(
				QRectF(center.x() - radius, center.y() - radius, radius * 2, radius * 2),
				-int((crl::now() % 900) * 5760 / 900),
				270 * 16);
		} else {
			const auto unit = Px(10) / 10.;
			p.setBrush(Qt::white);
			if (plays) {
				p.drawRoundedRect(QRectF(center.x() - 5.5 * unit, center.y() - 6.5 * unit, 4 * unit, 13 * unit), unit, unit);
				p.drawRoundedRect(QRectF(center.x() + 1.5 * unit, center.y() - 6.5 * unit, 4 * unit, 13 * unit), unit, unit);
			} else {
				p.drawPolygon(QPolygonF({
					QPointF(center.x() - 4 * unit, center.y() - 7 * unit),
					QPointF(center.x() + 7 * unit, center.y()),
					QPointF(center.x() - 4 * unit, center.y() + 7 * unit),
				}));
			}
		}

		const auto pad = st::overviewFileLayout.songPadding.left();
		const auto check = QRect(
			width() - pad - Px(22),
			rect.top() + (rect.height() - Px(22)) / 2,
			Px(22),
			Px(22));
		if (chosen) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgActive);
			p.drawEllipse(check);
			auto pen = QPen(st::windowFgActive->c, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			const auto at = [&](double x, double y) {
				return QPointF(
					check.x() + check.width() * x,
					check.y() + check.height() * y);
			};
			p.drawPolyline(QPolygonF({
				at(0.29, 0.52),
				at(0.44, 0.67),
				at(0.72, 0.36),
			}));
		} else if (over) {
			p.setPen(QPen(st::windowSubTextFg->c, Px(1) * 1.5));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QRectF(check).adjusted(1, 1, -1, -1));
		}

		const auto left = cover.right() + Px(12);
		const auto textWidth = check.x() - Px(10) - left;
		const auto name = FontOf(st::semiboldFont, 13);
		const auto small = FontOf(st::normalFont, 12);
		p.setPen(on ? st::windowActiveTextFg : st::windowBoldFg);
		p.setFont(name);
		p.drawText(
			QRect(left, rect.top() + Px(9), textWidth, Px(20)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Elided(name, track.title, textWidth));
		auto about = track.performer;
		if (track.duration > 0) {
			about += (about.isEmpty() ? QString() : u" \u2022 "_q)
				+ DurationText(track.duration);
		}
		p.setPen(st::windowSubTextFg);
		p.setFont(small);
		p.drawText(
			QRect(left, rect.top() + Px(29), textWidth, Px(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Elided(small, about, textWidth));
		return finding;
	}

	void rebuild() {
		_rows.clear();
		_titles.clear();
		_more = QRect();
		auto y = 0;
		const auto add = [&](
				const QString &title,
				const std::vector<Track> &tracks,
				int limit) {
			if (tracks.empty()) {
				return;
			}
			_titles.emplace_back(y, title);
			y += kTitle();
			for (auto i = 0; i != std::min(limit, int(tracks.size())); ++i) {
				_rows.push_back({ .track = tracks[i], .top = y });
				y += kRow();
			}
		};
		add(
			Window::Tr(u"Вы слушали"_q),
			_heard,
			_search ? int(_heard.size()) : _shown);
		if (!_search && int(_heard.size()) > _shown) {
			_more = QRect(0, y, std::max(width(), Px(100)), Px(40));
			y += _more.height();
		}
		add(Window::Tr(u"Музыкальные боты"_q), _bots, int(_bots.size()));
		_height = y ? (y + Px(8)) : 0;
		if (width() > 0) {
			resizeToWidth(width());
		}
		update();
		_changes.fire({});
	}

	void resizeEvent(QResizeEvent *e) override {
		if (_more.isValid()) {
			_more.setWidth(width());
		}
	}

	// The file of a song known by its name, as on the music page.
	void find(const Track &track, Fn<void(Track)> done) {
		if (const auto ready = fileOf(track); ready.document) {
			done(ready);
			return;
		}
		const auto page = CastPage(_session, true);
		const auto key = Key(track);
		if (!page || _finding.contains(key)) {
			return;
		}
		_finding.emplace(key);
		update();
		page->findTrack(track, crl::guard(this, [=](std::optional<Track> found) {
			_finding.remove(key);
			if (found && found->document) {
				_files.emplace(key, *found);
				done(*found);
			} else {
				_wanted.remove(key);
				if (_toPlay == key) {
					_toPlay = QString();
				}
				_controller->showToast(Window::Tr(
					u"«%1» не нашлась в Telegram"_q).arg(track.title));
			}
			update();
		}));
	}

	// What was asked while the file was looked for.
	void found(const QString &key, const Track &track) {
		if (_wanted.remove(key)) {
			choose(track);
		}
		if (_toPlay == key) {
			_toPlay = QString();
			Media::Player::instance()->playPause(
				AudioMsgId(track.document, track.id));
		}
	}

	void play(const Track &track) {
		const auto key = Key(track);
		_toPlay = key;
		find(track, [=](Track ready) { found(key, ready); });
	}

	void toggle(const Track &track) {
		const auto key = Key(track);
		if (_wanted.remove(key)) {
			update();
			return;
		}
		if (const auto document = fileOf(track).document
			; document && isSelected(document)) {
			_selected.erase(ranges::find(
				_selected,
				document,
				&MusicAttachSong::document));
			update();
			_selectionChanges.fire({});
			return;
		}
		_wanted.emplace(key);
		update();
		find(track, [=](Track ready) { found(key, ready); });
	}

	void choose(const Track &track) {
		if (isSelected(track.document)
			|| int(_selected.size()) >= _limit) {
			return;
		}
		_selected.push_back({ track.document, track.id });
		update();
		_selectionChanges.fire({});
	}

	const not_null<SessionController*> _controller;
	const not_null<Main::Session*> _session;
	const bool _search = false;
	QString _query;
	std::vector<Track> _heard;
	std::vector<Track> _bots;
	std::vector<Row> _rows;
	std::vector<std::pair<int, QString>> _titles;
	std::vector<MusicAttachSong> _selected;
	base::flat_map<QString, Track> _files;
	base::flat_set<QString> _finding;
	base::flat_set<QString> _wanted; // Chosen, the file is not here yet.
	QString _toPlay;
	QRect _more;
	QPoint _mouse = QPoint(-1, -1);
	int _pressed = -1;
	bool _morePressed = false;
	int _shown = 0;
	int _height = 0;
	int _limit = 100;
	bool _busy = false;
	Ui::Animations::Basic _spin = Ui::Animations::Basic([this] { update(); });
	rpl::event_stream<> _changes;
	rpl::event_stream<> _selectionChanges;

};


[[nodiscard]] Media::Player::TrackState CastPlayerState() {
	return Media::Player::instance()->getState(Type::Song);
}

} // namespace

MusicCastState MusicCastCurrent(not_null<Main::Session*> session) {
	auto result = MusicCastState();
	const auto state = CastPlayerState();
	const auto active = state.id
		&& !Media::Player::IsStoppedOrStopping(state.state);
	if (active) {
		result.document = state.id.audio();
		result.playing = Media::Player::ShowPauseIcon(state.state);
		if (state.frequency > 0) {
			result.position = state.position * 1000 / state.frequency;
			result.duration = state.length * 1000 / state.frequency;
		}
	}
	const auto page = CastPage(session, false);
	if (page && page->castQueue(&result.queue, &result.index)) {
		if (PendingData()) {
			// v2.0: the old song may still sound while the chosen one is
			// looked for: it is not told as the chosen one playing.
			result.starting = true;
			result.playing = false;
			result.position = 0;
			result.duration = 0;
			result.document = nullptr;
		}
		if (!result.duration && result.index >= 0) {
			result.duration = result.queue[result.index].duration
				* crl::time(1000);
		}
		return result;
	} else if (!active || !result.document) {
		return result;
	}
	// A song from a chat: the queue of this one song.
	auto track = std::optional<Track>();
	if (const auto id = state.id.contextId()) {
		if (const auto item = session->data().message(id)) {
			track = TrackFromItem(item);
		}
	}
	if (!track) {
		const auto song = result.document->song();
		track = Track();
		track->title = (song && !song->title.isEmpty())
			? song->title
			: result.document->filename();
		track->performer = song ? song->performer : QString();
		track->duration = result.duration;
	}
	result.queue.push_back(MusicCastSong{
		.id = track->id,
		.performer = track->performer,
		.title = track->title,
		.duration = int(track->duration / 1000),
	});
	result.index = 0;
	return result;
}

void MusicCastPlay(
		not_null<Main::Session*> session,
		std::vector<MusicCastSong> queue,
		int index,
		crl::time position,
		bool play,
		bool beforeIsHistory) {
	const auto page = CastPage(session, true);
	if (!page || queue.empty()) {
		return;
	}
	auto tracks = std::vector<Track>();
	tracks.reserve(queue.size());
	for (const auto &song : queue) {
		auto track = std::optional<Track>();
		if (song.id) {
			if (const auto item = session->data().message(song.id)) {
				track = TrackFromItem(item);
			}
		}
		if (!track) {
			// Not in Telegram here: found by performer and title, as the
			// songs of Deezer.
			track = Track();
			track->title = song.title;
			track->performer = song.performer;
			track->duration = song.duration * crl::time(1000);
		}
		tracks.push_back(std::move(*track));
	}
	page->castPlay(std::move(tracks), index, position, play, beforeIsHistory);
}

void MusicCastSetPlaying(not_null<Main::Session*> session, bool play) {
	if (!play) {
		Media::Player::instance()->pause(Type::Song);
	} else if (const auto page = CastPage(session, false)) {
		page->castResume();
	} else {
		const auto state = CastPlayerState();
		if (state.id) {
			Media::Player::instance()->play(Type::Song);
		}
	}
}

void MusicCastStop(not_null<Main::Session*> session) {
	if (const auto page = CastPage(session, false)) {
		page->castStop();
	} else {
		Media::Player::instance()->pause(Type::Song);
	}
}

void MusicCastNext(not_null<Main::Session*> session) {
	if (const auto page = CastPage(session, false)) {
		page->playNextTrack();
	} else {
		Media::Player::instance()->next(Type::Song);
	}
}

void MusicCastPrevious(not_null<Main::Session*> session) {
	if (const auto page = CastPage(session, false)) {
		page->playPreviousTrack();
	} else {
		Media::Player::instance()->previous(Type::Song);
	}
}

void MusicCastSeek(not_null<Main::Session*> session, crl::time position) {
	const auto state = CastPlayerState();
	if (!state.id
		|| Media::Player::IsStoppedOrStopping(state.state)
		|| state.length <= 0
		|| state.frequency <= 0) {
		return;
	}
	const auto progress = std::clamp(
		position * state.frequency / 1000. / state.length,
		0.,
		0.99);
	const auto player = Media::Player::instance();
	player->startSeeking(Type::Song);
	player->finishSeeking(Type::Song, progress);
}

void MusicCastJump(not_null<Main::Session*> session, int index) {
	if (const auto page = CastPage(session, false)) {
		page->castJump(index);
	}
}

std::vector<MusicCastSong> MusicCastForYou(
		not_null<Main::Session*> session) {
	const auto page = CastPage(session, false);
	return page ? page->castForYou() : std::vector<MusicCastSong>();
}

bool MusicCastForYouSettled(not_null<Main::Session*> session) {
	const auto page = CastPage(session, false);
	return !page || page->castForYouSettled();
}

MusicCastState MusicCastLast(not_null<Main::Session*> session) {
	auto result = MusicCastCurrent(session);
	if (!result.queue.empty()) {
		return result;
	}
	if (const auto page = CastPage(session, false)) {
		if (page->castLastQueue(&result.queue, &result.index)) {
			result.playing = false;
			if (result.index >= 0 && result.index < int(result.queue.size())) {
				result.duration = result.queue[result.index].duration
					* crl::time(1000);
			}
		}
	}
	return result;
}

void MusicCastRecordPlayed(
		not_null<Main::Session*> session,
		const MusicCastSong &song) {
	if (const auto page = CastPage(session, true)) {
		page->castRecord(TrackFromCast(session, song));
	}
}

void MusicCastAdoptForYou(
		not_null<Main::Session*> session,
		std::vector<MusicCastSong> songs) {
	if (songs.empty()) {
		return;
	}
	if (const auto page = CastPage(session, true)) {
		auto tracks = std::vector<Track>();
		for (const auto &song : songs) {
			tracks.push_back(TrackFromCast(session, song));
		}
		page->castAdoptForYou(std::move(tracks));
	}
}

rpl::producer<> MusicCastQueueChanges() {
	return CastQueueChanged().events();
}

rpl::producer<> MusicCastStartingChanges() {
	return PendingChanges().events();
}

object_ptr<MusicAttachList> CreateMusicAttachList(
		QWidget *parent,
		not_null<SessionController*> controller,
		bool search) {
	return object_ptr<AttachSongs>(parent, controller, search);
}

} // namespace Window
