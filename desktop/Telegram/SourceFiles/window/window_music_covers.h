/*
TG Check: song covers for the music page, the player and the island.
A song's own thumbnail when it has one, otherwise the album cover found in
Deezer by performer and title (as in the TG Check app), cached on disk.
*/
#pragma once

class DocumentData;

#include <QtCore/QJsonObject>

namespace Window::MusicCovers {

// Empty until the cover is ready, then Updates() fires.
[[nodiscard]] QImage Get(not_null<DocumentData*> document, FullMsgId context);
[[nodiscard]] QImage GetByName(const QString &performer, const QString &title);
[[nodiscard]] rpl::producer<> Updates();

// The cover a song already has (memory or disk), never from the network.
[[nodiscard]] QImage Cached(const QString &performer, const QString &title);
// Keeps a cover found any way (a thumbnail, a picture by its address) as the
// cover of this song: other places ask it by the name and get it at once.
void Remember(
	const QString &performer,
	const QString &title,
	const QImage &image);

// A picture by its address (covers of Deezer playlists and songs).
[[nodiscard]] QImage GetByUrl(const QString &url);

// GET https://api.deezer.com/<path>?<query>, the JSON object to done
// (an empty object when the request failed).
void Deezer(
	const QString &path,
	std::vector<std::pair<QString, QString>> query,
	Fn<void(QJsonObject)> done);

[[nodiscard]] QString Normalized(const QString &text);

// The same artist / song name, written either way: case, punctuation,
// brackets, "feat." parts, Latin or Cyrillic letters (FOGEL = ФОГЕЛЬ).
[[nodiscard]] bool SameArtist(const QString &a, const QString &b);
[[nodiscard]] bool SameTitle(const QString &a, const QString &b);

// Once after the fix of covers found for other songs: the covers kept by
// the names are dropped, the saved cover links are not trusted (true only
// during that one start).
[[nodiscard]] bool Healing();

// A big cover (1000px, Deezer's "cover_xl") for a place shown large, as the
// karaoke: not kept with the others, the last few only.
void GetLarge(
	const QString &performer,
	const QString &title,
	Fn<void(QImage)> done);

// Draws a cover cropped to a square into a rounded rect (radius < 0: circle),
// or the music note on a gradient when there is no cover yet.
void Paint(QPainter &p, QRect rect, const QImage &cover, int radius);

// A place of what is still loading: a quiet shape with a soft light running
// over it. It repaints only itself, and only while it is painted.
void PaintSkeleton(
	QPainter &p,
	QRect rect,
	int radius,
	not_null<QWidget*> widget,
	std::optional<QColor> color = std::nullopt);

// A cover that is still looked for shows the running light for its first
// seconds (key: the song), then the usual picture of no cover.
void PaintLoading(
	QPainter &p,
	QRect rect,
	const QImage &cover,
	int radius,
	const QString &key,
	not_null<QWidget*> widget);

} // namespace Window::MusicCovers
