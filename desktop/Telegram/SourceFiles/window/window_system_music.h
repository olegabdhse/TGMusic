/*
TG Check: the music playing on the computer (Spotify, Yandex Music, the
browsers: everything that shows up in the media controls of Windows). It is
shown in the island while Telegram plays nothing, and the songs heard are
kept in a playlist of their own for each source. The songs themselves are
found in Telegram when they are played.
*/
#pragma once

namespace Window::SystemMusic {

struct Now {
	QString key;
	QString appId;
	QString source;
	QString title;
	QString performer;
	QImage cover;
	bool playing = false;
	crl::time position = 0;
	crl::time duration = 0;

	[[nodiscard]] bool valid() const {
		return !key.isEmpty();
	}
};

struct HeardSong {
	QString title;
	QString performer;
	QString cover;
	crl::time duration = 0;
};

struct HeardList {
	QString source;
	std::vector<HeardSong> songs;
};

void Start();
[[nodiscard]] bool Enabled();
void SetEnabled(bool enabled);

[[nodiscard]] const Now &Current();
[[nodiscard]] rpl::producer<> Changes();

void TogglePlayPause();
void Next();
void Previous();
void Seek(double progress);

// A voice message is recorded: what plays on the computer (the browser,
// Spotify, ...) is paused, and plays on once the recording is over.
void PauseOthersForRecording();
void ResumeOthersAfterRecording();

// The loudness of the computer now, 0..1.
[[nodiscard]] float Level();

// The volume of the app that plays now (its sessions in the mixer of
// Windows, kept there for each app): -1 when it has none.
[[nodiscard]] float64 SourceVolume();
void SetSourceVolume(float64 value);

[[nodiscard]] const std::vector<HeardList> &Heard();
[[nodiscard]] rpl::producer<> HeardChanges();
void RemoveHeard(const QString &source);
// A heard song that is not in Telegram: out of the playlists of the computer.
void RemoveHeardSong(const QString &title, const QString &performer);

} // namespace Window::SystemMusic
