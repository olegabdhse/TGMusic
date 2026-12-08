/*
TG Check: the real loudness of the playing song for the waves. The audio
loader gives each decoded piece of a song here before it goes to the sound
card: 12 bands from the bass to the highs are counted for every ~23 ms with
the position in the track, the waves take the bands of the moment that is
heard now.
*/
#pragma once

#include <array>

namespace Window::AudioLevels {

constexpr auto kBands = 12;
using Bands = std::array<float, kBands>;

// From the audio loader thread: a piece of PCM (OpenAL 8/16 bit, mono or
// stereo) starting at the sample position of the track.
void Feed(
	int64 position,
	const QByteArray &pcm,
	int alFormat,
	int frequency);

// From the mixer: the position heard now (in the same samples as Feed).
void SetPlaying(int64 position, int frequency, bool playing);

// The bands (0..1, the bass first) of the song at its position now; empty
// (all zero) while nothing is known for it.
[[nodiscard]] Bands Current();

// The loudness 0..1 of the moment now (the bands together).
[[nodiscard]] float CurrentLevel();

// As MusicPlayer.Level and .Bass of the TG Check app: the raw loudness
// (RMS) and the bass of the moment heard now, not normalized - the waves
// normalize them by their own recent peak. Zero while nothing is known.
[[nodiscard]] float RawLevel();
[[nodiscard]] float RawBass();

} // namespace Window::AudioLevels
