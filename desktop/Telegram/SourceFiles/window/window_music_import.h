/*
TG Check: playlists from other services, as PlaylistImport of the TG Check
app: by a shared link (no sign in) or as a list of songs in text. Only the
titles, the artists and the covers are taken: the songs themselves are found
in Telegram when they are played.
*/
#pragma once

namespace Window::MusicImport {

struct Song {
	QString title;
	QString performer;
	QString cover;
	crl::time duration = 0;
};

struct Result {
	QString title;
	QString source; // "Spotify", "Яндекс Музыка", "Deezer", ...
	QString cover;
	QString link;
	std::vector<Song> songs;
};

// Looks like a link to music (the copied link is put in the box itself).
[[nodiscard]] bool IsMusicLink(const QString &text);

// The error is a text to show.
void Import(
	const QString &input,
	Fn<void(Result)> done,
	Fn<void(QString)> fail);

} // namespace Window::MusicImport
