/*
TG Check: the "Music" section, shown in the chat card when the "Music" button
of the side rail is pressed: search, what you listened to, music from your
chats and the album player. Songs are played by the Telegram player.
*/
#pragma once

#include "ui/rp_widget.h"
#include "base/object_ptr.h"

class DocumentData;

namespace Main {
class Session;
} // namespace Main

namespace Window {

class SessionController;

// The page widget is a child of the main widget with this object name,
// the main widget places it over the chat card.
[[nodiscard]] QString MusicPageObjectName();

// The songs of the music page in the box of attaching music.
struct MusicAttachSong {
	DocumentData *document = nullptr;
	FullMsgId id;
};
class MusicAttachList : public Ui::RpWidget {
public:
	using RpWidget::RpWidget;

	virtual void setQuery(const QString &query) = 0;
	[[nodiscard]] virtual bool hasRows() const = 0;
	[[nodiscard]] virtual bool busy() const = 0;
	[[nodiscard]] virtual rpl::producer<> stateChanged() const = 0;
	[[nodiscard]] virtual rpl::producer<> selectionChanged() const = 0;
	[[nodiscard]] virtual auto selected() const
		-> const std::vector<MusicAttachSong> & = 0;
	virtual void setSelectedLimit(int limit) = 0;
};
// search: what a query finds, else what was listened to.
[[nodiscard]] object_ptr<MusicAttachList> CreateMusicAttachList(
	QWidget *parent,
	not_null<SessionController*> controller,
	bool search);

void ShowMusicPage(not_null<SessionController*> controller);
void HideMusicPage(not_null<SessionController*> controller);
[[nodiscard]] bool MusicPageShown(not_null<SessionController*> controller);

// Next / previous song in the queue of the music page ("For you", the
// mixes, the found song and the picks after it), as everywhere in TG Check.
void MusicPlayNext(not_null<SessionController*> controller);
void MusicPlayPrevious(not_null<SessionController*> controller);

// The media keys of the keyboard (the media controls of the system): the
// next / previous song of the music queue, false when there is no queue.
bool MusicSystemSkip(bool next);
// After the music page or the profile page goes: the keys to the field of
// the chat, or to the window when no chat is open (not to the search).
void RestoreFocusAfterOverlay(not_null<SessionController*> controller);
[[nodiscard]] bool MusicQueueAvailable();

// The heart for the music of the computer: the song is found in Telegram
// and goes to the profile music, as any other.
void MusicToggleOutsideLike(not_null<SessionController*> controller);
[[nodiscard]] bool MusicOutsideLiked(not_null<SessionController*> controller);

// The side player at the right of the chat while a song plays.
void EnsureMusicSidePanel(not_null<SessionController*> controller);

// A song chosen on the music page but not playing yet (it is being found
// and loaded): every player shows it at once with a loading mark.
struct MusicPendingSong {
	QString title;
	QString performer;
	QImage cover;
};
[[nodiscard]] std::optional<MusicPendingSong> MusicPending();
[[nodiscard]] rpl::producer<> MusicPendingChanges();

// For the cast to another device (window_cast): the queue of the music
// page as plain songs, and the control of the player from outside.
struct MusicCastSong {
	FullMsgId id; // Empty: found by performer and title.
	QString performer;
	QString title;
	int duration = 0; // Seconds.
	QString cover; // The address of the cover the host shows (may be empty).
};
struct MusicCastState {
	std::vector<MusicCastSong> queue;
	int index = -1;
	crl::time position = 0; // Milliseconds.
	crl::time duration = 0;
	bool playing = false;
	// v2.0: q[index] is chosen but does not play yet (found, fetched):
	// the remote keeps its starting mark until it really plays.
	bool starting = false;
	DocumentData *document = nullptr;
};
[[nodiscard]] MusicCastState MusicCastCurrent(
	not_null<Main::Session*> session);
// Plays the queue as it is (no shuffle) from the position.
void MusicCastPlay(
	not_null<Main::Session*> session,
	std::vector<MusicCastSong> queue,
	int index,
	crl::time position,
	bool play,
	// The queue is the play order of the other device (the start of a
	// cast, "Забрать сюда"): what stands before the song played there
	// before it and goes "back" here, not after the rest.
	bool beforeIsHistory = false);
void MusicCastSetPlaying(not_null<Main::Session*> session, bool play);
// The music went to the other device: paused here, nothing pending starts.
void MusicCastStop(not_null<Main::Session*> session);
void MusicCastNext(not_null<Main::Session*> session);
void MusicCastPrevious(not_null<Main::Session*> session);
void MusicCastSeek(not_null<Main::Session*> session, crl::time position);
void MusicCastJump(not_null<Main::Session*> session, int index);
// The songs of "For you" of the music page here (the remote sends them).
[[nodiscard]] std::vector<MusicCastSong> MusicCastForYou(
	not_null<Main::Session*> session);
// v1.6: "For you" here is final (not being made or swapped in).
[[nodiscard]] bool MusicCastForYouSettled(not_null<Main::Session*> session);
// The queue to cast: what plays, else the last queue of the music page
// (paused, at its place).
[[nodiscard]] MusicCastState MusicCastLast(not_null<Main::Session*> session);
// The remote: a song started on the host counts in the history here.
void MusicCastRecordPlayed(
	not_null<Main::Session*> session,
	const MusicCastSong &song);
// The host: the remote's "For you" is swapped in smoothly as the own one
// (and stays after the link).
void MusicCastAdoptForYou(
	not_null<Main::Session*> session,
	std::vector<MusicCastSong> songs);
// The queue of the music page changed (a new list, shuffle, a song gone).
[[nodiscard]] rpl::producer<> MusicCastQueueChanges();
// The chosen song started to play (or gave up): the state goes again.
[[nodiscard]] rpl::producer<> MusicCastStartingChanges();

} // namespace Window
