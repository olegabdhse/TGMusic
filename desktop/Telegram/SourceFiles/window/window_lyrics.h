/*
TG Check: the words of the songs in time (karaoke) for the players.

The synced lyrics come from NetEase (open search, the words in time for
many songs), else from LRCLIB (lrclib.net, open, no keys), by the performer,
the title and the length; kept on the disk next to the covers.
A line is lit letter by letter: by the times of its words when the lyrics
have them, else the time of the line spread over its letters.
*/
#pragma once

#include "ui/style/style_core.h"

class QPainter;

namespace Window::Lyrics {

struct Word {
	crl::time start = 0;
	int from = 0; // The letters of the line: [from, till).
	int till = 0;
};

struct Line {
	crl::time start = 0;
	crl::time end = 0;
	crl::time sung = 0; // When its voice ends (0: not known).
	QString text;
	std::vector<Word> words;
};

struct Track {
	std::vector<Line> lines;
	bool byWords = false; // The source gave the times of the words.
};

// The synced lyrics of a song: nullptr while they are looked for and when
// the song has none. The search starts on the first call.
[[nodiscard]] std::shared_ptr<const Track> Get(
	const QString &performer,
	const QString &title,
	crl::time duration);

// Fired when lyrics came (or were not found).
[[nodiscard]] rpl::producer<> Updates();

// Fires the updates again: the players paint the words they have now.
void Refresh();

struct At {
	int line = -1; // -1: before the first line.
	float64 lit = 0.; // The letters of the line lit, with a fraction.
};
[[nodiscard]] At Find(const Track &track, crl::time position);

// One line, lit up to `lit` letters with a soft edge; a line longer than
// the place slides so the lit part stays seen.
void PaintLine(
	QPainter &p,
	QRect rect,
	const QString &text,
	float64 lit,
	const QFont &font,
	QColor dim,
	QColor bright,
	bool center);

} // namespace Window::Lyrics
