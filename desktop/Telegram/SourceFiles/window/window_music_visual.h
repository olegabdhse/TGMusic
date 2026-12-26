/*
TG Check: the visual of the music page ("For you"): drops of the colors of
the cover with silky ribbons of light around them, reacting to the song.
Two loops of frames recorded from the shader of liquid-test/loop, tinted
with the colors of the cover and played by the music: the speed by the
loudness, a jelly spring on the bass, a ring on the beat, a glass light, the
depth and the turn by the mouse, sparks on the highs, a pause and a wake-up,
a wave of the new colors and a run to the parting of the drops at a new
song.
*/
#pragma once

#include "window/window_vsync.h"

namespace Ui {
class RpWidget;
class RpWidgetWrap;
} // namespace Ui

namespace Window {

class MusicVisualWorker;
class MusicLiveRenderer;

class MusicVisual final {
public:
	// The cover to take the colors from when nothing plays.
	MusicVisual(not_null<QWidget*> parent, Fn<QImage()> fallbackCover);
	~MusicVisual();

	void setGeometry(QRect rect);
	void setShown(bool shown);
	// The picture is there (it comes a moment after the first show).
	[[nodiscard]] bool ready() const {
		return _live || _worker;
	}
	// Keeps the frames going while the card is seen (called on paint).
	void ensureRunning();
	// On the whole screen (the karaoke): always the live picture, its
	// pixels lowered further when the video card is slow (the loops of
	// frames are half the size: blurred on a large screen).
	void setFullscreen(bool fullscreen) {
		_fullscreen = fullscreen;
	}

private:
	using Rgb = std::array<float64, 3>;
	struct Spark {
		float64 x = 0.;
		float64 y = 0.;
		float64 vx = 0.;
		float64 vy = 0.;
		float64 life = 1.;
		float64 size = 1.;
		QColor color;
	};
	struct Leaving {
		int loop = 0;
		float64 position = 0.;
		int direction = 1;
		float64 t = 0.;
	};

	// At most 25 pictures a second, as the loops have.
	static constexpr auto kFrameInterval = crl::time(40);
	// The picture is made at this part of the card's size and stretched.
	static constexpr auto kPictureScale = 1.;
	// Unpacking a frame of the loops is the costly part: at most about
	// this many new frames a second, the ones between are blended.
	static constexpr auto kFramesPerSecond = 12.;
	// The live picture is made at this part of the card's pixels: the whole
	// scene of the test window at the size of the card took 3/4 of a built
	// in video card at 144 Hz.
	static constexpr auto kLiveScale = 1.; // Lowered by the frames.
	// At most every second frame of a fast screen (72 of 144 Hz, 60 of
	// 60 Hz), evenly: the drops move slowly.
	static constexpr auto kLiveInterval = crl::time(12);

	[[nodiscard]] bool seen() const;
	void chooseMode();
	void useFrames(const QString &reason, bool slow = false);
	void retryLive();
	void placeSurface();
	// The last frame of the last time, with the state it was made of: on
	// the place of the live picture until that one is ready.
	void restoreStill();
	void requestStill();
	void paintStill(QPainter &p, QRect r);
	void tick();
	void tickLive();
	void updateAudio(float64 dt);
	void updateColors(float64 dt, crl::time now);
	void updateMotion(float64 dt);
	void updateSparks(float64 dt);
	void newSong();
	void newPalette(std::array<Rgb, 5> palette, bool songChanged);
	void paint();

	Fn<QImage()> _fallbackCover;
	std::unique_ptr<Ui::RpWidget> _widget;
	std::unique_ptr<MusicVisualWorker> _worker; // The loops, on the processor.
	std::unique_ptr<Ui::RpWidgetWrap> _surface; // The live picture.
	MusicLiveRenderer *_live = nullptr;
	crl::time _liveCheckAt = 0;
	int _liveFrames = 0;
	int _liveSlow = 0;
	int _liveGood = 0; // Good checks in a row (the scale goes up).
	bool _liveLogged = false;
	float64 _liveCalm = 0.;
	float64 _liveMusic = 0.;
	float64 _parting = 0.;
	crl::time _liveFrameAt = 0;
	QImage _frame;
	// By the frames of the screen, as the waves of the player.
	Window::Vsync::Animation _frames;
	crl::time _last = 0;
	crl::time _lastJob = 0;
	bool _shown = false;
	bool _fullscreen = false;
	int _rhiTries = 0;
	bool _starting = false;
	QImage _still;
	crl::time _stillAt = 0;
	// The frames only because the video card was slow (not failed): the
	// live picture is tried again later and on the next show.
	bool _slowFrames = false;

	// The sound: targets, shown values, peaks.
	std::array<float64, 5> _target = { { 0. } }; // bass mid high level kick
	std::array<float64, 5> _value = { { 0. } };
	std::array<float64, 4> _peak = { { 0.05, 0.05, 0.02, 0.05 } };
	float64 _bassAvg = 0.;
	float64 _slowBass = 0.;
	float64 _calmLevel = 0.;
	float64 _beatAge = 10.;
	bool _kickArmed = true;
	bool _hit = false;
	bool _playing = false;
	float64 _time = 0.;

	// The loops: the playing one and the one melting away.
	int _loop = 0;
	float64 _position = 0.;
	int _direction = 1;
	std::optional<Leaving> _leaving;
	int _turns = 0;
	float64 _rush = 0.;
	float64 _rate = 0.; // Frames of the loop a second, smoothed.
	int _step = 2; // Every this frame of the loop is unpacked.

	// The jelly springs, the ring of the beat, the mouse, the pause.
	float64 _jx = 0., _jvx = 0., _jy = 0., _jvy = 0.;
	float64 _ringAge = 10.;
	float64 _ringAmp = 0.;
	float64 _parX = 0., _parY = 0., _rot = 0., _rotV = 0.;
	float64 _pauseK = 0.;
	bool _wasPaused = false;
	float64 _wake = 0.;
	float64 _hiAvg = 0.;
	float64 _sparkWait = 0.;
	std::vector<Spark> _sparks;

	// The colors: of the cover now, shown (going to them), and the old ones
	// the wave of the new colors goes from.
	std::array<Rgb, 5> _palette = {};
	std::array<Rgb, 5> _colors = {};
	std::array<Rgb, 3> _oldColors = {};
	float64 _sweep = 1.;
	qint64 _coverCacheKey = 0;
	crl::time _coverCheckAt = 0;
	QString _songKey;
	crl::time _songChangedAt = 0;

};

} // namespace Window
