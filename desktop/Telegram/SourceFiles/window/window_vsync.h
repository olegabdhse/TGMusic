/*
TG Check: the frames of the screen. The animations of tdesktop go by a timer
of 8 ms, not by the screen: now and then two repaints fell into one frame of
the screen and none into the next, and the waves stood still for a frame.
This clock waits for each frame of the screen (DwmFlush on a thread of its
own) and gives the time of that frame: one repaint a frame, evenly spaced.
*/
#pragma once

namespace Window::Vsync {

// The time of the frame being painted now (ms), evenly spaced by the frames
// of the screen while anything is subscribed; crl::now() otherwise.
[[nodiscard]] float64 FrameTime();

// Ticks on the main thread once a frame of the screen, while subscribed.
class Animation final {
public:
	Animation() = default;
	explicit Animation(Fn<void()> callback);
	~Animation();

	void init(Fn<void()> callback);
	void start();
	void stop();
	[[nodiscard]] bool animating() const;

	// Called by the clock on each frame of the screen.
	void tick();

private:
	Fn<void()> _callback;
	bool _animating = false;

};

} // namespace Window::Vsync
