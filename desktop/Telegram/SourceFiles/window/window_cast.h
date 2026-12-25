/*
TG Check: "Слушать на устройстве" - the music cast to another TGMusic of the
same account (as Spotify Connect), see notes/cast-protocol.md. One device
plays (the host), the other one is its remote. No server: the commands go
as hidden scheduled messages of Saved Messages ("TGMCAST1 " + JSON), sent
raw and deleted by the sender a few seconds later; they never reach the
lists of the app.
*/
#pragma once

#include "window/window_music.h"

namespace Main {
class Session;
} // namespace Main

namespace Window::Cast {

enum class Mode {
	None,
	Remote, // This device controls the other one, which plays.
	Host, // This device plays, the other one controls it.
};

// From the updates (updateNewScheduledMessage): a command of the cast is
// handled here and must not be stored. True when it was one.
bool HandleScheduled(
	not_null<Main::Session*> session,
	const MTPMessage &message);

// A command found among the loaded scheduled messages (a leftover): it is
// not shown and is deleted.
[[nodiscard]] bool IsCommand(
	not_null<Main::Session*> session,
	const MTPMessage &message);
void DeleteLeftover(not_null<Main::Session*> session, MsgId id);

[[nodiscard]] Mode CurrentMode(not_null<Main::Session*> session);
// v3.1: the cast of the account in the window listens to our server from
// the start (no message in Telegram wakes it any more).
void Start(not_null<Main::Session*> session);
// The name of the linked device ("ПК · HOME", "Samsung SM-S918B").
[[nodiscard]] QString LinkedName(not_null<Main::Session*> session);
// The link or the state of the remote changed: the players repaint.
[[nodiscard]] rpl::producer<> Changes();

// The cast button: the devices, or the remote / host sheet when linked.
void OpenSheet(not_null<Main::Session*> session);
// Ends the link, the music goes on where it plays.
void Disconnect(not_null<Main::Session*> session);

// The remote mode in the players of the app: what plays on the host (its
// song, queue, place) and its controls. Empty (index -1) when this device
// is not a remote. The songs have an id once their message is loaded here
// (fetched when the queue arrives), for the covers.
struct RemoteState {
	std::vector<MusicCastSong> queue;
	int index = -1;
	crl::time position = 0; // Milliseconds, running on from the state.
	crl::time duration = 0;
	bool playing = false;
	// The song is in the saved music of the account (the heart).
	bool liked = false;
	// v1.5: the queue here does not match the song shown (asked again):
	// the queue holds only that song, nothing to jump to.
	bool queueStale = false;
	// A command went to the host and its state did not confirm it yet.
	// v2.0: the controls stay as they are (never dimmed, never deaf).
	bool locked = false;
	// v2.0: the chosen song is shown at once and starts there: the players
	// show their loading mark until it really plays on the host.
	bool starting = false;
	// v2.1: the volume of the songs on the host (0..1), -1 while unknown.
	double volume = -1.;
	// Just linked, the first state of the host is on its way: the players
	// show the shapes of what comes, not an empty place.
	bool waiting = false;

	[[nodiscard]] bool valid() const {
		return (index >= 0) && (index < int(queue.size()));
	}
};
[[nodiscard]] RemoteState Remote(not_null<Main::Session*> session);
// The session in which this device is a remote now (the players that have
// no session of their own: the media keys, the player bar, the karaoke).
[[nodiscard]] Main::Session *RemoteSession();
// The cover of the song playing on the host (empty while not known).
[[nodiscard]] QImage RemoteCover(not_null<Main::Session*> session);

// v1.4: "For you" belongs to the controlling device (the remote). The
// host shows the list it sent while linked (empty when none / not host).
[[nodiscard]] Main::Session *HostSession();
[[nodiscard]] std::vector<MusicCastSong> HostForYou(
	not_null<Main::Session*> session);
void RemoteTogglePlay(not_null<Main::Session*> session);
void RemoteNext(not_null<Main::Session*> session);
void RemotePrevious(not_null<Main::Session*> session);
void RemoteSeek(not_null<Main::Session*> session, double progress);
void RemoteJump(not_null<Main::Session*> session, int index);
// The heart of the host's song ("cmd like").
void RemoteLike(not_null<Main::Session*> session, bool liked);
// v2.1: the volume of the host ("cmd vol"), shown here at once.
void RemoteVolume(not_null<Main::Session*> session, double value);
// A list chosen on this device while it is a remote: it plays on the host
// ("cmd load"), never here.
void RemoteLoad(
	not_null<Main::Session*> session,
	std::vector<MusicCastSong> queue,
	int index);

// The players with a music picture animate on the remote too, where
// nothing plays: a soft made-up beat (about two a second, uneven).
struct Beat {
	double level = 0.; // 0..1, all of the sound.
	double bass = 0.; // 0..1, the kick.
};
[[nodiscard]] Beat SyntheticBeat(crl::time now);

// A screen with waves, in the rect.
void PaintIcon(QPainter &p, QRectF rect, QColor color);

} // namespace Window::Cast
