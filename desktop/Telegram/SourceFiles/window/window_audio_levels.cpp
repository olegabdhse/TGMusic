/*
TG Check: the real loudness of the playing song (see the header).
*/
#include "window/window_audio_levels.h"

#include "media/player/media_player_instance.h"
#include "media/audio/media_audio.h"

#include <QtCore/QMutex>
#include <al.h>

#include <cmath>
#include <deque>
#include <numbers>
#include <optional>

namespace Window::AudioLevels {
namespace {

constexpr auto kChunk = 1024; // ~23 ms at 44.1 kHz.
constexpr auto kKeepChunks = 2000; // ~45 s around the position.

// Log spaced from the bass to the highs.
constexpr auto kFrequencies = std::array<double, kBands>{
	55., 90., 150., 240., 380., 600., 950., 1500., 2400., 3800., 6000., 9500.,
};

struct Piece {
	int64 position = 0;
	int length = 0;
	Bands bands = {};
	float rms = 0.f;
	float bass = 0.f;
};

struct State {
	QMutex mutex;
	std::deque<Piece> pieces;
	int64 lastEnd = -1;
	int frequency = 44100;
	// The loudest of each band lately: the automatic gain.
	Bands peaks = {};
	// The position heard now, from the mixer, and when it was told.
	int64 playingPosition = -1;
	crl::time playingAt = 0;
	bool playing = false;
};

[[nodiscard]] State &Current_() {
	static auto result = State();
	return result;
}

// The mono samples -1..1 of the piece.
[[nodiscard]] std::vector<float> Mono(const QByteArray &pcm, int alFormat) {
	auto result = std::vector<float>();
	const auto data = reinterpret_cast<const uchar*>(pcm.constData());
	const auto size = int(pcm.size());
	switch (alFormat) {
	case AL_FORMAT_MONO8:
		result.reserve(size);
		for (auto i = 0; i != size; ++i) {
			result.push_back((data[i] - 128) / 128.f);
		}
		break;
	case AL_FORMAT_STEREO8:
		result.reserve(size / 2);
		for (auto i = 0; i + 1 < size; i += 2) {
			result.push_back(((data[i] - 128) + (data[i + 1] - 128)) / 256.f);
		}
		break;
	case AL_FORMAT_MONO16: {
		const auto s = reinterpret_cast<const qint16*>(data);
		const auto count = size / 2;
		result.reserve(count);
		for (auto i = 0; i != count; ++i) {
			result.push_back(s[i] / 32768.f);
		}
	} break;
	case AL_FORMAT_STEREO16: {
		const auto s = reinterpret_cast<const qint16*>(data);
		const auto count = size / 4;
		result.reserve(count);
		for (auto i = 0; i != count; ++i) {
			result.push_back((s[2 * i] + s[2 * i + 1]) / 65536.f);
		}
	} break;
	}
	return result;
}

// The strength of one frequency in the piece (Goertzel).
[[nodiscard]] float Goertzel(
		const float *samples,
		int count,
		double frequency,
		int rate) {
	const auto k = 2. * std::cos(2. * std::numbers::pi * frequency / rate);
	auto s1 = 0.;
	auto s2 = 0.;
	for (auto i = 0; i != count; ++i) {
		// A Hann window: no leaking of the loud bass into the highs.
		const auto w = 0.5 - 0.5 * std::cos(2. * std::numbers::pi * i / (count - 1));
		const auto s = samples[i] * w + k * s1 - s2;
		s2 = s1;
		s1 = s;
	}
	const auto power = s1 * s1 + s2 * s2 - k * s1 * s2;
	return float(std::sqrt(std::max(power, 0.)) / (count / 2.));
}

} // namespace

void Feed(
		int64 position,
		const QByteArray &pcm,
		int alFormat,
		int frequency) {
	const auto mono = Mono(pcm, alFormat);
	if (mono.empty() || frequency <= 0) {
		return;
	}
	auto pieces = std::vector<Piece>();
	for (auto from = 0; from + kChunk / 4 <= int(mono.size()); from += kChunk) {
		const auto count = std::min(kChunk, int(mono.size()) - from);
		auto piece = Piece{ .position = position + from, .length = count };
		auto sum = 0.;
		for (auto i = 0; i != count; ++i) {
			sum += double(mono[from + i]) * mono[from + i];
		}
		piece.rms = float(std::sqrt(sum / std::max(count, 1)));
		for (auto b = 0; b != kBands; ++b) {
			if (kFrequencies[b] * 2. < frequency) {
				piece.bands[b] = Goertzel(mono.data() + from, count, kFrequencies[b], frequency);
			}
		}
		piece.bass = (piece.bands[0] + piece.bands[1] + piece.bands[2]) / 3.f;
		pieces.push_back(piece);
	}
	auto &state = Current_();
	QMutexLocker lock(&state.mutex);
	// A seek or a new song: the pieces of before are of no use.
	if (state.lastEnd >= 0
		&& (position < state.lastEnd - frequency
			|| position > state.lastEnd + frequency * 2)) {
		state.pieces.clear();
	}
	state.frequency = frequency;
	for (auto &piece : pieces) {
		state.pieces.push_back(piece);
	}
	state.lastEnd = position + int64(mono.size());
	while (state.pieces.size() > kKeepChunks) {
		state.pieces.pop_front();
	}
}

namespace {

[[nodiscard]] std::optional<Piece> PieceNow() {
	auto &state = Current_();
	QMutexLocker lock(&state.mutex);
	if (!state.playing
		|| state.playingPosition < 0
		|| crl::now() - state.playingAt > 1000) {
		return std::nullopt;
	}
	// Between the ticks of the mixer: on by the time passed.
	const auto position = state.playingPosition
		+ (crl::now() - state.playingAt) * state.frequency / 1000;
	const auto i = std::upper_bound(
		state.pieces.begin(),
		state.pieces.end(),
		position,
		[](int64 value, const Piece &piece) {
			return value < piece.position;
		});
	if (i == state.pieces.begin()) {
		return std::nullopt;
	}
	const auto &piece = *(i - 1);
	if (position > piece.position + piece.length + state.frequency / 4) {
		return std::nullopt;
	}
	return piece;
}

} // namespace

float RawLevel() {
	const auto piece = PieceNow();
	return piece ? piece->rms : 0.f;
}

float RawBass() {
	const auto piece = PieceNow();
	return piece ? piece->bass : 0.f;
}

Bands Current() {
	const auto piece = PieceNow();
	if (!piece) {
		return {};
	}
	auto &state = Current_();
	const auto raw = piece->bands;
	// The automatic gain: each band against its loudest lately, the
	// loudest slowly forgotten; a soft curve for the quiet parts.
	auto result = Bands();
	for (auto b = 0; b != kBands; ++b) {
		auto &peak = state.peaks[b];
		peak = std::max(peak * 0.995f, raw[b]);
		const auto value = (peak > 1e-5f) ? (raw[b] / peak) : 0.f;
		result[b] = std::clamp(std::pow(value, 0.7f), 0.f, 1.f);
	}
	return result;
}

void SetPlaying(int64 position, int frequency, bool playing) {
	auto &state = Current_();
	QMutexLocker lock(&state.mutex);
	state.playingPosition = position;
	state.playingAt = crl::now();
	state.playing = playing;
	if (frequency > 0) {
		state.frequency = frequency;
	}
}

float CurrentLevel() {
	const auto bands = Current();
	auto sum = 0.f;
	for (const auto value : bands) {
		sum += value;
	}
	return sum / kBands;
}

} // namespace Window::AudioLevels
