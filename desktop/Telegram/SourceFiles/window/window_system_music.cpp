/*
TG Check: the music playing on the computer, see window_system_music.h.
*/
#include "window/window_system_music.h"

#include <unknwn.h>

#include "base/platform/win/base_windows_winrt.h"
#include "base/timer.h"
#include "base/call_delayed.h"
#include "window/window_music_covers.h"
#include "settings.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <mutex>

#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audiopolicy.h>
#include <psapi.h>

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QUrl>
#include <QtGui/QImage>

namespace Window::SystemMusic {
namespace {

using Manager = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
using Session = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
using Status = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;

constexpr auto kPoll = crl::time(1500);
constexpr auto kPausedKeep = crl::time(60000);
constexpr auto kHeardAfter = crl::time(30000);
constexpr auto kMinSong = crl::time(45000);
constexpr auto kMaxSong = crl::time(15 * 60000);
constexpr auto kMaxBrowserSong = crl::time(10 * 60000);
constexpr auto kMaxSongs = 500;
constexpr auto kMaxCoverBytes = 8 * 1024 * 1024;
constexpr auto kCoverSide = 320;

struct Read {
	bool any = false;
	QString appId;
	QString title;
	QString performer;
	QImage cover;
	bool playing = false;
	crl::time position = 0;
	crl::time duration = 0;
};

struct State {
	base::Timer timer;
	Now now;
	bool busy = false;
	bool loaded = false;
	crl::time lastPlaying = 0;
	crl::time lastPoll = 0;
	QString heardKey;
	crl::time heardFor = 0;
	bool heardDone = false;
	std::vector<HeardList> heard;
	rpl::event_stream<> changes;
	rpl::event_stream<> heardChanges;
};

[[nodiscard]] State &Instance() {
	static const auto result = new State();
	return *result;
}

[[nodiscard]] QString SettingsFile() {
	return cWorkingDir() + u"tdata/tgcheck_island.ini"_q;
}

[[nodiscard]] QString HeardFile() {
	return cWorkingDir() + u"tdata/tgcheck_heard.json"_q;
}

[[nodiscard]] QString CoversFolder() {
	return cWorkingDir() + u"tdata/tgcheck_heard/"_q;
}

[[nodiscard]] QString Text(const winrt::hstring &value) {
	return QString::fromWCharArray(value.c_str(), int(value.size()));
}

[[nodiscard]] crl::time Ms(winrt::Windows::Foundation::TimeSpan value) {
	return std::chrono::duration_cast<std::chrono::milliseconds>(value).count();
}

// Telegram itself is in the media controls too.
[[nodiscard]] bool IsOurs(const QString &appId) {
	const auto lower = appId.toLower();
	return lower.contains(u"telegram"_q) || lower.contains(u"tgcheck"_q);
}

struct Source {
	QString name;
	bool browser = false;
};

[[nodiscard]] Source SourceOf(const QString &appId) {
	const auto lower = appId.toLower();
	const auto has = [&](QStringView part) {
		return lower.contains(part);
	};
	if (has(u"spotify")) {
		return { u"Spotify"_q };
	} else if (has(u"yandex") && has(u"music")) {
		return { QString::fromUtf8("Яндекс Музыка") };
	} else if (has(u"yandex") || has(u"browser.exe")) {
		return { QString::fromUtf8("Яндекс Браузер"), true };
	} else if (has(u"applemusic") || has(u"itunes")) {
		return { u"Apple Music"_q };
	} else if (has(u"deezer")) {
		return { u"Deezer"_q };
	} else if (has(u"soundcloud")) {
		return { u"SoundCloud"_q };
	} else if (has(u"vkmusic") || has(u"vk.music")) {
		return { QString::fromUtf8("VK Музыка") };
	} else if (has(u"aimp")) {
		return { u"AIMP"_q };
	} else if (has(u"foobar")) {
		return { u"foobar2000"_q };
	} else if (has(u"msedge") || has(u"microsoftedge")) {
		return { u"Edge"_q, true };
	} else if (has(u"opera")) {
		return { u"Opera"_q, true };
	} else if (has(u"brave")) {
		return { u"Brave"_q, true };
	} else if (has(u"vivaldi")) {
		return { u"Vivaldi"_q, true };
	} else if (has(u"firefox") || has(u"308046b0af4a39cb")) {
		return { u"Firefox"_q, true };
	} else if (has(u"chrome")) {
		return { u"Chrome"_q, true };
	}
	auto name = appId;
	if (const auto slash = name.lastIndexOf('\\'); slash >= 0) {
		name = name.mid(slash + 1);
	}
	if (const auto bang = name.indexOf('!'); bang > 0) {
		name = name.left(bang);
	}
	if (name.endsWith(u".exe"_q, Qt::CaseInsensitive)) {
		name.chop(4);
	}
	return { name };
}

// "Artist - Song (Official Video)" of the sites: only the song stays.
void Clean(Read &read, bool browser) {
	static const auto noise = QRegularExpression(
		u"\\s*[\\(\\[][^\\)\\]]*(official|lyric|audio|video|клип|премьера|\\bhd\\b|\\b4k\\b)[^\\)\\]]*[\\)\\]]"_q,
		QRegularExpression::CaseInsensitiveOption);
	static const auto channel = QRegularExpression(
		u"(\\s*-\\s*topic|vevo)\\s*$"_q,
		QRegularExpression::CaseInsensitiveOption);
	read.title.remove(noise);
	read.performer.remove(channel);
	if (browser) {
		static const auto split = QRegularExpression(
			u"^(.+?)\\s+[-–—]\\s+(.+)$"_q);
		const auto match = split.match(read.title);
		if (match.hasMatch()) {
			read.performer = match.captured(1).trimmed();
			read.title = match.captured(2).trimmed();
		}
	}
	read.title = read.title.trimmed();
	read.performer = read.performer.trimmed();
}

[[nodiscard]] Manager TheManager() {
	static auto manager = Manager{ nullptr };
	if (!manager) {
		manager = Manager::RequestAsync().get();
	}
	return manager;
}

// The one playing goes first, a paused one is taken if nothing plays.
[[nodiscard]] Session FindSession(const QString &appId) {
	auto paused = Session{ nullptr };
	const auto sessions = TheManager().GetSessions();
	for (const auto &session : sessions) {
		const auto id = Text(session.SourceAppUserModelId());
		if (IsOurs(id) || (!appId.isEmpty() && id != appId)) {
			continue;
		}
		const auto status = session.GetPlaybackInfo().PlaybackStatus();
		if (status == Status::Playing) {
			return session;
		} else if (status == Status::Paused && !paused) {
			paused = session;
		}
	}
	return paused;
}

[[nodiscard]] QImage ReadCover(
		const winrt::Windows::Storage::Streams::IRandomAccessStreamReference &reference) {
	using namespace winrt::Windows::Storage::Streams;
	if (!reference) {
		return QImage();
	}
	const auto stream = reference.OpenReadAsync().get();
	const auto size = stream.Size();
	if (!size || size > kMaxCoverBytes) {
		return QImage();
	}
	auto buffer = Buffer(uint32_t(size));
	const auto done = stream.ReadAsync(
		buffer,
		uint32_t(size),
		InputStreamOptions::None).get();
	auto image = QImage::fromData(done.data(), int(done.Length()));
	return (image.width() > kCoverSide || image.height() > kCoverSide)
		? image.scaled(
			kCoverSide,
			kCoverSide,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation)
		: image;
}

[[nodiscard]] QString KeyOf(const Read &read) {
	return read.appId + '\n' + read.title.toLower() + '\n' + read.performer.toLower();
}

[[nodiscard]] Read Snapshot(const QString &knownKey) {
	auto result = Read();
	base::WinRT::Try([&] {
		const auto session = FindSession(QString());
		if (!session) {
			return;
		}
		const auto properties = session.TryGetMediaPropertiesAsync().get();
		if (!properties) {
			return;
		}
		result.appId = Text(session.SourceAppUserModelId());
		result.title = Text(properties.Title());
		result.performer = Text(properties.Artist());
		if (result.performer.isEmpty()) {
			result.performer = Text(properties.AlbumArtist());
		}
		Clean(result, SourceOf(result.appId).browser);
		if (result.title.isEmpty()) {
			return;
		}
		result.playing = (session.GetPlaybackInfo().PlaybackStatus()
			== Status::Playing);
		const auto timeline = session.GetTimelineProperties();
		result.duration = Ms(timeline.EndTime() - timeline.StartTime());
		result.position = Ms(timeline.Position() - timeline.StartTime());
		if (result.playing) {
			const auto passed = winrt::clock::now() - timeline.LastUpdatedTime();
			result.position += std::max(crl::time(0), Ms(passed));
		}
		result.position = std::clamp(
			result.position,
			crl::time(0),
			std::max(result.duration, crl::time(0)));
		result.any = true;
		if (KeyOf(result) != knownKey) {
			base::WinRT::Try([&] {
				result.cover = ReadCover(properties.Thumbnail());
			});
		}
	});
	return result;
}

void LoadHeard() {
	auto &state = Instance();
	if (state.loaded) {
		return;
	}
	state.loaded = true;
	auto file = QFile(HeardFile());
	if (!file.open(QIODevice::ReadOnly)) {
		return;
	}
	for (const auto &value : QJsonDocument::fromJson(file.readAll()).array()) {
		const auto object = value.toObject();
		auto list = HeardList{ .source = object.value(u"source"_q).toString() };
		for (const auto &song : object.value(u"songs"_q).toArray()) {
			const auto t = song.toObject();
			list.songs.push_back(HeardSong{
				.title = t.value(u"t"_q).toString(),
				.performer = t.value(u"a"_q).toString(),
				.cover = t.value(u"c"_q).toString(),
				.duration = crl::time(t.value(u"d"_q).toDouble()),
			});
		}
		if (!list.source.isEmpty() && !list.songs.empty()) {
			state.heard.push_back(std::move(list));
		}
	}
}

void SaveHeard() {
	auto lists = QJsonArray();
	for (const auto &list : Instance().heard) {
		auto songs = QJsonArray();
		for (const auto &song : list.songs) {
			songs.append(QJsonObject{
				{ u"t"_q, song.title },
				{ u"a"_q, song.performer },
				{ u"c"_q, song.cover },
				{ u"d"_q, double(song.duration) },
			});
		}
		lists.append(QJsonObject{
			{ u"source"_q, list.source },
			{ u"songs"_q, songs },
		});
	}
	auto file = QFile(HeardFile());
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		file.write(QJsonDocument(lists).toJson(QJsonDocument::Compact));
	}
}

[[nodiscard]] QString SaveCover(const Now &now) {
	if (now.cover.isNull()) {
		return QString();
	}
	QDir().mkpath(CoversFolder());
	const auto name = QCryptographicHash::hash(
		now.key.toUtf8(),
		QCryptographicHash::Md5).toHex();
	const auto path = CoversFolder() + QString::fromLatin1(name) + u".jpg"_q;
	return now.cover.save(path, "JPG", 88)
		? QUrl::fromLocalFile(path).toString()
		: QString();
}

[[nodiscard]] bool WorthKeeping(const Now &now) {
	if (now.title.isEmpty() || now.performer.isEmpty()) {
		return false;
	}
	const auto browser = SourceOf(now.appId).browser;
	if (!now.duration) {
		return !browser;
	}
	return (now.duration >= kMinSong)
		&& (now.duration <= (browser ? kMaxBrowserSong : kMaxSong));
}

// Each source has its playlist: the song goes first, once.
void Remember(const Now &now) {
	LoadHeard();
	auto &state = Instance();
	auto i = ranges::find(state.heard, now.source, &HeardList::source);
	if (i == end(state.heard)) {
		state.heard.push_back(HeardList{ .source = now.source });
		i = end(state.heard) - 1;
	}
	const auto same = [&](const HeardSong &song) {
		return !song.title.compare(now.title, Qt::CaseInsensitive)
			&& !song.performer.compare(now.performer, Qt::CaseInsensitive);
	};
	auto cover = SaveCover(now);
	const auto known = ranges::find_if(i->songs, same);
	if (known != end(i->songs)) {
		if (cover.isEmpty()) {
			cover = known->cover;
		}
		i->songs.erase(known);
	}
	i->songs.insert(begin(i->songs), HeardSong{
		.title = now.title,
		.performer = now.performer,
		.cover = cover,
		.duration = now.duration,
	});
	if (int(i->songs.size()) > kMaxSongs) {
		i->songs.resize(kMaxSongs);
	}
	SaveHeard();
	state.heardChanges.fire({});
}

// A page plays videos too, they have a title and an "artist" as songs do: only
// a song the catalogue of music knows is kept. No answer: asked again.
void RememberReleased(const Now &now, int tries) {
	const auto query = now.performer + ' ' + now.title;
	MusicCovers::Deezer(u"search"_q, {
		{ u"q"_q, query.left(200) },
		{ u"limit"_q, u"10"_q },
	}, [=](QJsonObject root) {
		if (!root.contains(u"data"_q)) {
			if (tries < 3) {
				base::call_delayed(15000, [=] {
					RememberReleased(now, tries + 1);
				});
			}
			return;
		}
		for (const auto &value : root.value(u"data"_q).toArray()) {
			const auto song = value.toObject();
			const auto artist = song.value(u"artist"_q).toObject()
				.value(u"name"_q).toString();
			if (MusicCovers::SameArtist(now.performer, artist)
				&& MusicCovers::SameTitle(
					now.title,
					song.value(u"title"_q).toString())) {
				if (Enabled()) {
					Remember(now);
				}
				return;
			}
		}
	});
}

void Apply(Read read) {
	auto &state = Instance();
	state.busy = false;
	if (!Enabled()) {
		return;
	}
	const auto time = crl::now();
	const auto passed = std::clamp(
		time - state.lastPoll,
		crl::time(0),
		kPoll * 3);
	state.lastPoll = time;
	if (read.any && read.playing) {
		state.lastPlaying = time;
	}
	const auto stale = !read.any
		|| (!read.playing && (time - state.lastPlaying > kPausedKeep));
	if (stale) {
		if (state.now.valid()) {
			state.now = Now();
			state.changes.fire({});
		}
		return;
	}
	const auto key = KeyOf(read);
	auto cover = std::move(read.cover);
	if (cover.isNull() && key == state.now.key) {
		cover = state.now.cover;
	}
	state.now = Now{
		.key = key,
		.appId = read.appId,
		.source = SourceOf(read.appId).name,
		.title = read.title,
		.performer = read.performer,
		.cover = std::move(cover),
		.playing = read.playing,
		.position = read.position,
		.duration = read.duration,
	};
	if (state.heardKey != key) {
		state.heardKey = key;
		state.heardFor = 0;
		state.heardDone = false;
	}
	if (read.playing && !state.heardDone) {
		state.heardFor += passed;
		if (state.heardFor >= kHeardAfter) {
			state.heardDone = true;
			if (WorthKeeping(state.now)) {
				if (SourceOf(state.now.appId).browser) {
					RememberReleased(state.now, 0);
				} else {
					Remember(state.now);
				}
			}
		}
	}
	state.changes.fire({});
}

void Poll() {
	auto &state = Instance();
	if (state.busy) {
		return;
	}
	state.busy = true;
	// The cover is read again while there is none yet.
	const auto known = state.now.cover.isNull() ? QString() : state.now.key;
	crl::async([=] {
		auto read = Snapshot(known);
		crl::on_main([read = std::move(read)]() mutable {
			Apply(std::move(read));
		});
	});
}

void Command(Fn<void(Session)> action) {
	const auto appId = Instance().now.appId;
	if (appId.isEmpty()) {
		return;
	}
	crl::async([=] {
		base::WinRT::Try([&] {
			if (const auto session = FindSession(appId)) {
				action(session);
			}
		});
	});
}

} // namespace

bool Enabled() {
	return QSettings(SettingsFile(), QSettings::IniFormat).value(
		u"system_music"_q,
		true).toBool();
}

void SetEnabled(bool enabled) {
	QSettings(SettingsFile(), QSettings::IniFormat).setValue(
		u"system_music"_q,
		enabled);
	auto &state = Instance();
	if (enabled) {
		Start();
	} else {
		state.timer.cancel();
		state.now = Now();
		state.changes.fire({});
	}
}

void Start() {
	auto &state = Instance();
	if (!Enabled() || state.timer.isActive()) {
		return;
	}
	state.timer.setCallback([] { Poll(); });
	state.timer.callEach(kPoll);
	Poll();
}

const Now &Current() {
	return Instance().now;
}

rpl::producer<> Changes() {
	return Instance().changes.events();
}

void TogglePlayPause() {
	Command([](Session session) {
		session.TryTogglePlayPauseAsync().get();
	});
}

void Next() {
	Command([](Session session) {
		session.TrySkipNextAsync().get();
	});
}

void Previous() {
	Command([](Session session) {
		session.TrySkipPreviousAsync().get();
	});
}

namespace {

// Of the threads of crl::async: a pause and a resume go one after the other.
std::mutex RecordingMutex;
std::vector<QString> PausedForRecording;

} // namespace

void PauseOthersForRecording() {
	crl::async([] {
		std::lock_guard lock(RecordingMutex);
		base::WinRT::Try([&] {
			const auto sessions = TheManager().GetSessions();
			for (const auto &session : sessions) {
				const auto id = Text(session.SourceAppUserModelId());
				if (IsOurs(id)
					|| (session.GetPlaybackInfo().PlaybackStatus()
						!= Status::Playing)) {
					continue;
				}
				base::WinRT::Try([&] {
					if (session.TryPauseAsync().get()
						&& !ranges::contains(PausedForRecording, id)) {
						PausedForRecording.push_back(id);
					}
				});
			}
		});
	});
}

void ResumeOthersAfterRecording() {
	crl::async([] {
		std::lock_guard lock(RecordingMutex);
		const auto paused = base::take(PausedForRecording);
		if (paused.empty()) {
			return;
		}
		base::WinRT::Try([&] {
			const auto sessions = TheManager().GetSessions();
			for (const auto &session : sessions) {
				const auto id = Text(session.SourceAppUserModelId());
				// Only what was paused by the recording and is still paused
				// (not started or stopped by hand meanwhile).
				if (!ranges::contains(paused, id)
					|| (session.GetPlaybackInfo().PlaybackStatus()
						!= Status::Paused)) {
					continue;
				}
				base::WinRT::Try([&] {
					session.TryPlayAsync().get();
				});
			}
		});
	});
}

void Seek(double progress) {
	const auto duration = Instance().now.duration;
	if (duration <= 0) {
		return;
	}
	const auto ticks = int64(progress * duration) * 10000;
	Command([=](Session session) {
		session.TryChangePlaybackPositionAsync(ticks).get();
	});
}

namespace {

// The sessions of an app in the mixer of Windows, found again now and then
// (a browser opens new ones for its tabs).
struct AppVolumes {
	QString appId;
	crl::time found = 0;
	std::vector<ISimpleAudioVolume*> volumes;

	void clear() {
		for (const auto volume : volumes) {
			volume->Release();
		}
		volumes.clear();
	}
};

[[nodiscard]] AppVolumes &Volumes() {
	static auto result = AppVolumes();
	return result;
}

[[nodiscard]] QString ProcessName(DWORD pid) {
	const auto handle = OpenProcess(
		PROCESS_QUERY_LIMITED_INFORMATION,
		FALSE,
		pid);
	if (!handle) {
		return QString();
	}
	auto buffer = std::array<wchar_t, MAX_PATH>();
	auto size = DWORD(buffer.size());
	auto result = QString();
	if (QueryFullProcessImageNameW(handle, 0, buffer.data(), &size)) {
		result = QFileInfo(
			QString::fromWCharArray(buffer.data(), int(size))
		).completeBaseName().toLower();
	}
	CloseHandle(handle);
	return result;
}

// "chrome.exe", "Spotify.exe", "Microsoft.ZuneMusic_8wekyb3d8bbwe!App":
// by the name of the process, or by the package in the session's id.
[[nodiscard]] bool SessionOf(
		const QString &appId,
		const QString &process,
		const QString &identifier) {
	auto id = appId.toLower();
	if (id.endsWith(u".exe"_q)) {
		id.chop(4);
	}
	const auto bang = id.indexOf('!');
	const auto package = (bang > 0) ? id.left(bang) : id;
	if (!process.isEmpty() && process.size() >= 3) {
		if (id == process
			|| id.endsWith('\\' + process)
			|| id.section('.', -1) == process
			|| id.section('.', 0, 0) == process) {
			return true;
		}
	}
	return (package.size() >= 6)
		&& identifier.toLower().contains(package);
}

void FindVolumes(const QString &appId) {
	auto &state = Volumes();
	const auto now = crl::now();
	if (state.appId == appId && now - state.found < 3000) {
		return;
	}
	state.clear();
	state.appId = appId;
	state.found = now;
	if (appId.isEmpty()) {
		return;
	}
	auto enumerator = (IMMDeviceEnumerator*)nullptr;
	if (FAILED(CoCreateInstance(
			__uuidof(MMDeviceEnumerator),
			nullptr,
			CLSCTX_ALL,
			IID_PPV_ARGS(&enumerator)))) {
		return;
	}
	auto device = (IMMDevice*)nullptr;
	auto manager = (IAudioSessionManager2*)nullptr;
	auto sessions = (IAudioSessionEnumerator*)nullptr;
	if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(
			eRender,
			eMultimedia,
			&device))
		&& SUCCEEDED(device->Activate(
			__uuidof(IAudioSessionManager2),
			CLSCTX_ALL,
			nullptr,
			reinterpret_cast<void**>(&manager)))
		&& SUCCEEDED(manager->GetSessionEnumerator(&sessions))) {
		auto count = 0;
		sessions->GetCount(&count);
		for (auto i = 0; i != count; ++i) {
			auto control = (IAudioSessionControl*)nullptr;
			if (FAILED(sessions->GetSession(i, &control))) {
				continue;
			}
			auto control2 = (IAudioSessionControl2*)nullptr;
			if (SUCCEEDED(control->QueryInterface(IID_PPV_ARGS(&control2)))) {
				auto pid = DWORD(0);
				control2->GetProcessId(&pid);
				auto raw = (LPWSTR)nullptr;
				auto identifier = QString();
				if (SUCCEEDED(control2->GetSessionInstanceIdentifier(&raw)) && raw) {
					identifier = QString::fromWCharArray(raw);
					CoTaskMemFree(raw);
				}
				if (pid && SessionOf(appId, ProcessName(pid), identifier)) {
					auto volume = (ISimpleAudioVolume*)nullptr;
					if (SUCCEEDED(control->QueryInterface(IID_PPV_ARGS(&volume)))) {
						state.volumes.push_back(volume);
					}
				}
				control2->Release();
			}
			control->Release();
		}
	}
	if (sessions) {
		sessions->Release();
	}
	if (manager) {
		manager->Release();
	}
	if (device) {
		device->Release();
	}
	enumerator->Release();
}

} // namespace

float64 SourceVolume() {
	const auto &now = Current();
	if (!now.valid()) {
		return -1.;
	}
	FindVolumes(now.appId);
	auto &state = Volumes();
	if (state.volumes.empty()) {
		return -1.;
	}
	auto value = 0.f;
	if (FAILED(state.volumes.front()->GetMasterVolume(&value))) {
		state.found = 0;
		return -1.;
	}
	return std::clamp(float64(value), 0., 1.);
}

void SetSourceVolume(float64 value) {
	const auto &now = Current();
	if (!now.valid()) {
		return;
	}
	FindVolumes(now.appId);
	for (const auto volume : Volumes().volumes) {
		volume->SetMasterVolume(float(std::clamp(value, 0., 1.)), nullptr);
	}
}

float Level() {
	static auto meter = (IAudioMeterInformation*)nullptr;
	static auto refreshed = crl::time(0);
	const auto time = crl::now();
	// Made again now and then for a new default device: rarely, it takes
	// the main thread a moment.
	if (!meter || (time - refreshed > 60000)) {
		refreshed = time;
		if (meter) {
			meter->Release();
			meter = nullptr;
		}
		auto enumerator = (IMMDeviceEnumerator*)nullptr;
		if (SUCCEEDED(CoCreateInstance(
				__uuidof(MMDeviceEnumerator),
				nullptr,
				CLSCTX_ALL,
				IID_PPV_ARGS(&enumerator)))) {
			auto device = (IMMDevice*)nullptr;
			if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(
					eRender,
					eMultimedia,
					&device))) {
				device->Activate(
					__uuidof(IAudioMeterInformation),
					CLSCTX_ALL,
					nullptr,
					reinterpret_cast<void**>(&meter));
				device->Release();
			}
			enumerator->Release();
		}
	}
	auto result = 0.f;
	return (meter && SUCCEEDED(meter->GetPeakValue(&result))) ? result : 0.f;
}

const std::vector<HeardList> &Heard() {
	LoadHeard();
	return Instance().heard;
}

void RemoveHeardSong(const QString &title, const QString &performer) {
	LoadHeard();
	auto &state = Instance();
	auto removed = false;
	for (auto &list : state.heard) {
		const auto was = list.songs.size();
		list.songs.erase(ranges::remove_if(list.songs, [&](const HeardSong &song) {
			return !song.title.compare(title, Qt::CaseInsensitive)
				&& !song.performer.compare(performer, Qt::CaseInsensitive);
		}), end(list.songs));
		removed = removed || (list.songs.size() != was);
	}
	if (removed) {
		state.heard.erase(ranges::remove_if(state.heard, [](const HeardList &list) {
			return list.songs.empty();
		}), end(state.heard));
		SaveHeard();
		state.heardChanges.fire({});
	}
}

rpl::producer<> HeardChanges() {
	return Instance().heardChanges.events();
}

void RemoveHeard(const QString &source) {
	LoadHeard();
	auto &state = Instance();
	const auto i = ranges::find(state.heard, source, &HeardList::source);
	if (i != end(state.heard)) {
		state.heard.erase(i);
		SaveHeard();
		state.heardChanges.fire({});
	}
}

} // namespace Window::SystemMusic
