/*
TG Check: the speed of the scrolling by the wheel, for every scroll of the
app at once (Settings > Управление).
*/
#pragma once

namespace Window::ScrollSpeed {

// In percents of the usual step of Telegram: kMin..kMax, 100 by default.
inline constexpr auto kMin = 20;
inline constexpr auto kMax = 150;

[[nodiscard]] int Value();
void SetValue(int percent);

// The smoothness of the mouse wheel: 0 (off, steps at once, as Telegram)
// .. 100 (the step fades out longest).
[[nodiscard]] int Smoothness();
void SetSmoothness(int percent);

// Once at the start: the wheel events of the app are scaled from here on.
void Install();

} // namespace Window::ScrollSpeed
