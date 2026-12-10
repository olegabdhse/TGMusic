/*
TG Check: the "island" shown while the main window is minimized or in tray.
A capsule at a screen edge with the app button, the 4 chats you wrote to
last and the playing song. Click on a chat: quick reply, double click: the
chat in a separate small window. Long press: drag, it snaps to the nearest
edge of the monitor under the cursor (vertical at the left and right edges)
and remembers the edge, the place along it and the monitor.
*/
#pragma once

#include "base/timer.h"
#include "ui/effects/animations.h"
#include "window/window_vsync.h"
#include "ui/rp_widget.h"
#include "ui/userpic_view.h"

class History;
class DocumentData;

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Data {
class DocumentMedia;
} // namespace Data

namespace Window {

class SessionController;
class IslandQuickReply;

// The island settings ("TG Check" block of the chat settings).
[[nodiscard]] bool IslandEnabled();
void SetIslandEnabled(bool enabled);
[[nodiscard]] bool IslandMusicEnabled();
void SetIslandMusicEnabled(bool enabled);
[[nodiscard]] rpl::producer<> IslandSettingsChanges();

class Island final : public Ui::RpWidget {
public:
	explicit Island(not_null<SessionController*> controller);
	~Island();

	enum class Edge {
		Top,
		Bottom,
		Left,
		Right,
	};

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;

private:
	enum class Part {
		None,
		App,
		Chat,
		Music,
		Prev,
		PlayPause,
		Next,
		Seek,
		Close,
		Like,
		Loop,
	};
	struct Hit {
		Part part = Part::None;
		int index = -1;
	};
	struct Chat {
		not_null<History*> history;
		Ui::PeerUserpicView view;
		Ui::Animations::Simple hover;
		bool over = false;
	};

	void setupMainWindowTracking();
	void setupMusic();
	void updateVisibility();
	void showIsland();
	void hideIsland();
	void refreshChats();
	void scheduleRefresh();
	void askSentDates();
	[[nodiscard]] std::vector<not_null<History*>> collectChats() const;

	[[nodiscard]] int scaled(int value) const;
	[[nodiscard]] int playerAlong() const;
	[[nodiscard]] bool vertical() const;
	[[nodiscard]] bool musicShown() const;
	void updateGeometryForContent();
	void placeAtEdge();
	void snapToNearestEdge();
	void loadPlace();
	void savePlace() const;
	[[nodiscard]] QScreen *placeScreen() const;
	[[nodiscard]] QRect pillRect() const;
	[[nodiscard]] QSize pillSize() const;
	void layoutParts();
	[[nodiscard]] Hit hitTest(QPoint point) const;
	void setOver(Hit hit);

	void clickApp();
	void clickChat(int index);
	void openQuickReply(not_null<History*> history, QRect anchor);
	void openSeparate(not_null<History*> history);
	// With a local passcode set and the app locked: the main window asks
	// for it, the chat opens after it (it crashed the app before).
	[[nodiscard]] bool askPasscodeFirst(Fn<void()> then);
	[[nodiscard]] bool miniVisible() const;
	void placeMini(not_null<QWidget*> widget) const;
	void toggleMusic();
	void seekMusic(QPoint point);
	[[nodiscard]] double seekProgressAt(QPoint point) const;

	void paintPill(QPainter &p, QRect pill);
	void paintChats(QPainter &p);
	void paintMusic(QPainter &p);
	void paintPlayer(QPainter &p);
	[[nodiscard]] QImage coverImage(int size);

	const not_null<SessionController*> _controller;
	std::vector<std::unique_ptr<Chat>> _chats;
	bool _refreshScheduled = false;
	base::Timer _refreshTimer;

	Edge _edge = Edge::Top;
	double _along = 0.5;
	QString _screenName;

	// Parts, in the widget coordinates.
	QRect _appRect;
	std::vector<QRect> _chatRects;
	QRect _musicRect;
	QRect _playerRect;
	QRect _prevRect;
	QRect _playRect;
	QRect _nextRect;
	QRect _seekRect;
	QRect _closeRect;
	QRect _titleRect;
	QRect _likeRect;
	QRect _loopRect;
	FullMsgId _musicContext;
	Hit _over;
	Hit _pressed;

	// Show / hide.
	Ui::Animations::Simple _shownAnimation;
	bool _shown = false;
	bool _hiding = false;

	// Long press drag.
	base::Timer _pressTimer;
	bool _dragging = false;
	bool _dragged = false;
	bool _seeking = false;
	double _seekProgress = 0.;
	QPoint _grab;
	Ui::Animations::Simple _liftAnimation;

	// Click / double click on a chat.
	base::Timer _clickTimer;
	int _visibilityCheck = 0;
	int _pendingChat = -1;
	bool _toggleOff = false;
	QRect _pendingAnchor;
	base::unique_qptr<IslandQuickReply> _quick;
	base::unique_qptr<Ui::PopupMenu> _menu;
	History *_quickHistory = nullptr;
	History *_miniHistory = nullptr;
	Fn<void()> _afterUnlock;
	bool _unlockWatched = false;
	base::unique_qptr<Ui::RpWidget> _unlock;
	crl::time _quickClosedAt = 0;

	// The playing song.
	bool _minimal = false;
	bool _external = false;
	QString _coverExternal;
	bool _musicActive = false;
	bool _musicPlaying = false;
	// A song chosen on the music page, being found and loaded: shown at
	// once with a turning ring instead of the progress.
	bool _musicLoading = false;
	QImage _pendingCover;
	Ui::Animations::Basic _loadingAnimation;
	bool _musicOpen = false;
	double _musicProgress = 0.;
	QString _musicTitle;
	QString _musicPerformer;
	DocumentData *_musicDocument = nullptr;
	// The remote of another device (the cast): its song is shown, the
	// buttons control it; dimmed while a command waits for its state.
	bool _musicRemote = false;
	bool _remoteLocked = false;
	base::Timer _castTimer;
	std::shared_ptr<Data::DocumentMedia> _musicMedia;
	QImage _coverCache;
	DocumentData *_coverFor = nullptr;
	crl::time _coverMissAt = 0;
	crl::time _wavesPaintedAt = 0;
	// By the frames of the screen: one repaint a frame, evenly spaced.
	Window::Vsync::Animation _wavesAnimation;
	Ui::Animations::Simple _musicOpenAnimation;

};

} // namespace Window
