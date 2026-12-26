/*
TG Check: the visual of the music page (see the header).
*/
#include "window/window_music_visual.h"

#include "window/window_audio_levels.h"
#include "window/window_cast.h"
#include "window/window_music_covers.h"
#include "window/window_system_music.h"
#include "data/data_document.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "ui/rp_widget.h"
#include "ui/gl/gl_surface.h"
#include "ui/rhi/rhi_renderer.h"
#include "ui/rhi/rhi_shader.h"
#include "base/random.h"
#include "base/call_delayed.h"
#include "base/event_filter.h"
#include "base/debug_log.h"
#include "settings.h"
#include "styles/style_basic.h"

#include <QtCore/QFile>
#include <QtCore/QSaveFile>
#include <QtCore/QtEndian>

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#define TGC_MUSIC_LIVE
#include <QRhiWidget>
#include <rhi/qrhi.h>
#endif // Qt >= 6.7 && !DESKTOP_APP_DISABLE_PRIVATE_QT_API

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace Window {
namespace {

constexpr auto kCoverCheck = crl::time(700);
constexpr auto kStillFirst = crl::time(2000);
constexpr auto kStillEvery = crl::time(30000);

[[nodiscard]] QString StillPath() {
	return cWorkingDir() + u"tdata/tgcheck_music_still.png"_q;
}

[[nodiscard]] float64 Distance(const QColor &a, const QColor &b) {
	const auto dr = a.red() - b.red();
	const auto dg = a.green() - b.green();
	const auto db = a.blue() - b.blue();
	return std::sqrt(double(dr * dr + dg * dg + db * db));
}

// Bright enough to glow on the dark, as the test window does.
[[nodiscard]] QColor Lift(const QColor &c) {
	const auto h = float64(c.hslHueF());
	const auto s = std::min(1., float64(c.hslSaturationF()) * 1.25 + 0.1);
	const auto l = std::clamp(float64(c.lightnessF()), 0.45, 0.68);
	return QColor::fromHslF(std::max(h, 0.), s, l);
}

// Five bright, different colors of the picture, the most present first: a
// small k-means over the pixels, weighted by saturation. A grey picture
// gives a bright set of its own.
[[nodiscard]] std::array<QColor, 5> Dominant(const QImage &source) {
	auto result = std::array<QColor, 5>();
	const auto fallback = std::array<QColor, 5>{ {
		QColor::fromHslF(320. / 360., 0.85, 0.58),
		QColor::fromHslF(20. / 360., 0.9, 0.58),
		QColor::fromHslF(85. / 360., 0.75, 0.55),
		QColor::fromHslF(175. / 360., 0.75, 0.55),
		QColor::fromHslF(265. / 360., 0.8, 0.62),
	} };
	if (source.isNull()) {
		return fallback;
	}
	constexpr auto S = 40;
	const auto small = source.scaled(
		S,
		S,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
	auto pixels = std::vector<std::array<float64, 3>>();
	pixels.reserve(S * S);
	for (auto y = 0; y != S; ++y) {
		const auto line = reinterpret_cast<const QRgb*>(small.constScanLine(y));
		for (auto x = 0; x != S; ++x) {
			pixels.push_back({ {
				float64(qRed(line[x])),
				float64(qGreen(line[x])),
				float64(qBlue(line[x])) } });
		}
	}
	constexpr auto K = 9;
	auto centers = std::array<std::array<float64, 3>, K>();
	for (auto k = 0; k != K; ++k) {
		centers[k] = pixels[(k * 7919 + 13) % pixels.size()];
	}
	auto owner = std::vector<int>(pixels.size());
	const auto dist2 = [](
			const std::array<float64, 3> &a,
			const std::array<float64, 3> &b) {
		return (a[0] - b[0]) * (a[0] - b[0])
			+ (a[1] - b[1]) * (a[1] - b[1])
			+ (a[2] - b[2]) * (a[2] - b[2]);
	};
	for (auto iter = 0; iter != 10; ++iter) {
		for (auto i = 0; i != int(pixels.size()); ++i) {
			auto best = 0;
			auto bestD = dist2(pixels[i], centers[0]);
			for (auto k = 1; k != K; ++k) {
				const auto d = dist2(pixels[i], centers[k]);
				if (d < bestD) {
					bestD = d;
					best = k;
				}
			}
			owner[i] = best;
		}
		auto sums = std::array<std::array<float64, 4>, K>();
		for (auto i = 0; i != int(pixels.size()); ++i) {
			auto &sum = sums[owner[i]];
			sum[0] += pixels[i][0];
			sum[1] += pixels[i][1];
			sum[2] += pixels[i][2];
			sum[3] += 1.;
		}
		for (auto k = 0; k != K; ++k) {
			if (sums[k][3] > 0.) {
				centers[k] = { {
					sums[k][0] / sums[k][3],
					sums[k][1] / sums[k][3],
					sums[k][2] / sums[k][3] } };
			}
		}
	}
	struct Scored {
		QColor color;
		float64 score = 0.;
	};
	auto scored = std::vector<Scored>();
	for (auto k = 0; k != K; ++k) {
		const auto count = std::count(owner.begin(), owner.end(), k);
		const auto color = QColor(
			int(centers[k][0]),
			int(centers[k][1]),
			int(centers[k][2]));
		const auto sat = float64(color.hslSaturationF());
		const auto light = float64(color.lightnessF());
		const auto vivid = (light < 0.08 || light > 0.95) ? 0.15 : (0.35 + sat);
		scored.push_back({ color, count * vivid });
	}
	ranges::sort(scored, ranges::greater(), &Scored::score);
	auto picked = std::vector<QColor>();
	for (const auto &item : scored) {
		const auto distinct = ranges::all_of(picked, [&](const QColor &c) {
			return Distance(c, item.color) > 55.;
		});
		if (distinct) {
			picked.push_back(Lift(item.color));
		}
		if (picked.size() == 5) {
			break;
		}
	}
	// The colors stay those of the cover, no hues of our own: a grey spot
	// takes the hue of the nearest colored one, softly; a black and white
	// cover gives silver.
	if (picked.empty()) {
		return fallback;
	}
	auto colored = std::vector<QColor>();
	for (const auto &c : picked) {
		if (float64(c.hslSaturationF()) > 0.2) {
			colored.push_back(c);
		}
	}
	const auto hueOf = [](const QColor &c) {
		return std::max(float64(c.hslHueF()), 0.);
	};
	for (auto i = 0; i != int(picked.size()); ++i) {
		if (float64(picked[i].hslSaturationF()) <= 0.2) {
			picked[i] = colored.empty()
				? QColor::fromHslF(hueOf(picked[i]), 0.08, 0.62 + 0.08 * (i % 3))
				: QColor::fromHslF(
					hueOf(colored[i % colored.size()]),
					0.4,
					0.5 + 0.08 * (i % 3));
		}
	}
	// A plain cover: lighter and deeper shades of its main colors.
	const auto shades = int(picked.size());
	while (picked.size() < 5) {
		const auto base = picked[picked.size() % shades];
		const auto deeper = (picked.size() % 2) == 1;
		picked.push_back(QColor::fromHslF(
			std::fmod(hueOf(base) + (deeper ? -10. : 10.) / 360. + 1., 1.),
			std::min(1., float64(base.hslSaturationF()) * (deeper ? 1.1 : 0.85)),
			std::clamp(float64(base.lightnessF()) + (deeper ? -0.1 : 0.12), 0.4, 0.75)));
	}
	for (auto i = 0; i != 5; ++i) {
		result[i] = picked[i];
	}
	return result;
}

} // namespace

namespace {

using Rgb = std::array<float64, 3>;

constexpr auto kMid = 300.; // The parting of the spots in a loop.

[[nodiscard]] float Smooth(float e0, float e1, float x) {
	const auto t = std::clamp((x - e0) / (e1 - e0), 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

[[nodiscard]] float64 Smooth01(float64 x) {
	x = std::clamp(x, 0., 1.);
	return x * x * (3. - 2. * x);
}

[[nodiscard]] float Screen(float x, float y) {
	return 1.f - (1.f - x) * (1.f - y);
}

[[nodiscard]] std::array<float64, 3> ToHsl(const Rgb &c) {
	const auto mx = std::max({ c[0], c[1], c[2] });
	const auto mn = std::min({ c[0], c[1], c[2] });
	const auto l = (mx + mn) / 2.;
	const auto d = mx - mn;
	if (d < 1e-4) {
		return { 0., 0., l };
	}
	const auto s = d / (1. - std::abs(2. * l - 1.));
	auto h = (mx == c[0])
		? std::fmod((c[1] - c[2]) / d + 6., 6.)
		: (mx == c[1])
		? ((c[2] - c[0]) / d + 2.)
		: ((c[0] - c[1]) / d + 4.);
	return { h / 6., std::min(s, 1.), l };
}

[[nodiscard]] Rgb FromHsl(float64 h, float64 s, float64 l) {
	const auto q = (l < 0.5) ? (l * (1. + s)) : (l + s - l * s);
	const auto p = 2. * l - q;
	const auto channel = [&](float64 t) {
		t = std::fmod(t + 1., 1.);
		return (t < 1. / 6.)
			? (p + (q - p) * 6. * t)
			: (t < 0.5)
			? q
			: (t < 2. / 3.)
			? (p + (q - p) * (2. / 3. - t) * 6.)
			: p;
	};
	return { channel(h + 1. / 3.), channel(h), channel(h - 1. / 3.) };
}

// The colors of the cover made pure and bright, as the masks look; a grey
// stays silver.
[[nodiscard]] Rgb Vivid(const Rgb &c) {
	const auto [h, s, l] = ToHsl(c);
	if (std::max({ c[0], c[1], c[2] }) - std::min({ c[0], c[1], c[2] }) < 0.06) {
		const auto v = std::clamp(l + 0.15, 0.6, 0.85);
		return { v, v, v };
	}
	return FromHsl(h, std::clamp(s * 1.4, 0.85, 1.), 0.5);
}

// The three colors shown must differ: close colors of the cover, made
// bright, came out as one. Too close a hue is turned aside a little, still
// in the cover's family; silver gets a lighter and a deeper shade.
[[nodiscard]] std::array<Rgb, 5> Distinct(std::array<Rgb, 5> list) {
	const auto hueDistance = [](float64 a, float64 b) {
		const auto d = std::fmod(std::abs(a - b), 1.);
		return std::min(d, 1. - d);
	};
	for (auto i = 1; i != 3; ++i) {
		auto [h, s, l] = ToHsl(list[i]);
		if (s < 0.15) {
			list[i] = FromHsl(h, s, (i == 1) ? 0.78 : 0.48);
			continue;
		}
		for (auto k = 0; k != 6; ++k) {
			auto close = false;
			for (auto j = 0; j != i; ++j) {
				const auto o = ToHsl(list[j]);
				if (o[1] >= 0.15 && hueDistance(o[0], h) < 0.09) {
					close = true;
				}
			}
			if (!close) {
				break;
			}
			h = std::fmod(h + ((i == 1) ? 0.11 : -0.11) + 1., 1.);
		}
		list[i] = FromHsl(h, s, l);
	}
	return list;
}

} // namespace

// The loops of frames, played by threads of their own: they unpack the
// frames (WebP) and make the picture with all the effects; the page only
// draws the last picture. A frame has three panels: the spots (R, G, B =
// the 1st, 2nd, 3rd color of the cover), the ribbons (R the line, G a soft
// halo) and the spots' height (R the height, G and B the slope for the
// glass light).
class MusicVisualWorker final {
public:
	struct Layer {
		int loop = 0;
		float64 position = 0.;
		float alpha = 1.f;
		int direction = 1;
		int step = 1;
	};
	struct Job {
		std::array<Layer, 2> layers;
		int count = 1;
		QSize size;
		float sx = 1.f, sy = 1.f;
		float parDx = 0.f, parDy = 0.f, parRx = 0.f, parRy = 0.f;
		float rot = 0.f;
		float cr = 1.f, sr = 0.f; // Of the turn, once a picture.
		float lightX = 0.f, lightY = 0.f;
		float ringAge = 10.f, ringAmp = 0.f;
		float sweep = 1.f;
		float gain = 1.f, glow = 0.f, ribbons = 1.f, spec = 0.f, sat = 1.f;
		std::array<std::array<float, 3>, 3> colors = {};
		std::array<std::array<float, 3>, 3> old = {};
		std::array<float, 3> bg = {};
	};

	MusicVisualWorker()
	: _thread([=] { run(); })
	, _decoder([=] { runDecoder(); }) {
	}
	~MusicVisualWorker() {
		{
			std::lock_guard lock(_mutex);
			_stop = true;
		}
		{
			std::lock_guard lock(_cacheMutex);
			_decoderStop = true;
		}
		_wake.notify_all();
		_decoderWake.notify_all();
		_thread.join();
		_decoder.join();
	}

	// Asks for a picture unless one is being made: never waits.
	void request(const Job &job) {
		{
			std::lock_guard lock(_mutex);
			if (_busy || _failed) {
				return;
			}
			_busy = true;
			_job = job;
		}
		_wake.notify_all();
	}

	// The last made picture, once.
	[[nodiscard]] QImage take() {
		std::lock_guard lock(_mutex);
		return base::take(_ready);
	}

	[[nodiscard]] bool failed() {
		std::lock_guard lock(_mutex);
		return _failed;
	}
	[[nodiscard]] bool loaded() const {
		return _loaded.load();
	}
	[[nodiscard]] int count(int loop) const {
		return _count[loop].load();
	}
	[[nodiscard]] float64 fps() const {
		return 25.;
	}

private:
	struct Loop {
		QByteArray data;
		std::vector<int> offsets;
	};
	struct Cached {
		int loop = 0;
		int number = 0;
		QImage image;
	};

	void run() {
		if (!load(0, u":/gui/art/music_wave_a.tglv"_q)) {
			std::lock_guard lock(_mutex);
			_failed = true;
			return;
		}
		_loaded = true;
		load(1, u":/gui/art/music_wave_b.tglv"_q);
		while (true) {
			auto job = Job();
			{
				std::unique_lock lock(_mutex);
				_wake.wait(lock, [&] { return _stop || _busy; });
				if (_stop) {
					break;
				}
				job = _job;
			}
			auto image = make(job);
			std::lock_guard lock(_mutex);
			if (!image.isNull()) {
				_ready = std::move(image);
			}
			_busy = false;
		}
	}

	bool load(int index, const QString &path) {
		auto file = QFile(path);
		if (!file.open(QIODevice::ReadOnly)) {
			LOG(("TG Check music visual: no loop file %1.").arg(path));
			return false;
		}
		auto &loop = _loops[index];
		loop.data = file.readAll();
		constexpr auto kHeader = 24;
		const auto &data = loop.data;
		if (data.size() < kHeader || !data.startsWith("TGLV")) {
			LOG(("TG Check music visual: bad loop file."));
			return false;
		}
		const auto u32 = [&](int at) {
			return qFromLittleEndian<quint32>(data.constData() + at);
		};
		const auto count = int(u32(8));
		const auto width = int(u32(16));
		const auto height = int(u32(20));
		if (count < 2
			|| width <= 0
			|| height <= 0
			|| (_width && (width != _width || height != _height))
			|| data.size() < kHeader + 4 * (count + 1)) {
			LOG(("TG Check music visual: bad loop header."));
			return false;
		}
		loop.offsets.resize(count + 1);
		for (auto i = 0; i != count + 1; ++i) {
			loop.offsets[i] = int(u32(kHeader + 4 * i));
			if (loop.offsets[i] > data.size()
				|| (i > 0 && loop.offsets[i] < loop.offsets[i - 1])) {
				LOG(("TG Check music visual: bad loop offsets."));
				return false;
			}
		}
		_width = width;
		_height = height;
		_count[index] = count;
		return true;
	}

	// A decoded frame, kept while it is near. Given by value (shared, no
	// copy of the pixels): a reference into the cache was left hanging when
	// the next frame pushed the old ones out, and the client crashed. The
	// next frames are unpacked ahead by a thread of their own, so making a
	// picture does not wait for the unpacking (the drops stuttered).
	QImage cached(int loop, int number) {
		std::lock_guard lock(_cacheMutex);
		for (const auto &entry : _cache) {
			if (entry.loop == loop && entry.number == number) {
				return entry.image;
			}
		}
		return QImage();
	}
	void store(int loop, int number, QImage image) {
		std::lock_guard lock(_cacheMutex);
		for (const auto &entry : _cache) {
			if (entry.loop == loop && entry.number == number) {
				return;
			}
		}
		if (_cache.size() >= 10) {
			_cache.erase(_cache.begin());
		}
		_cache.push_back({ loop, number, std::move(image) });
	}
	QImage decode(int index, int number) const {
		const auto &loop = _loops[index];
		const auto from = loop.offsets[number];
		auto image = QImage::fromData(
			QByteArray::fromRawData(
				loop.data.constData() + from,
				loop.offsets[number + 1] - from),
			"WEBP").convertToFormat(QImage::Format_RGB32);
		if (image.width() != _width * 3 || image.height() != _height) {
			image = QImage(_width * 3, _height, QImage::Format_RGB32);
			image.fill(Qt::black);
		}
		return image;
	}
	QImage frame(int index, int number) {
		if (auto image = cached(index, number); !image.isNull()) {
			return image;
		}
		auto image = decode(index, number);
		store(index, number, image);
		return image;
	}
	void prefetch(int loop, int index, int next, int step, int direction) {
		const auto count = _count[loop].load();
		auto wanted = std::vector<std::pair<int, int>>();
		for (const auto ahead : { 1, 2 }) {
			const auto number = std::clamp((direction > 0)
				? (next + ahead * step)
				: (index - ahead * step), 0, count - 1);
			if (number != index && number != next) {
				wanted.emplace_back(loop, number);
			}
		}
		{
			std::lock_guard lock(_cacheMutex);
			_wanted = std::move(wanted);
		}
		_decoderWake.notify_all();
	}
	void runDecoder() {
		while (true) {
			auto wanted = std::vector<std::pair<int, int>>();
			{
				std::unique_lock lock(_cacheMutex);
				_decoderWake.wait(lock, [&] {
					return _decoderStop || !_wanted.empty();
				});
				if (_decoderStop) {
					return;
				}
				wanted = base::take(_wanted);
			}
			for (const auto &[loop, number] : wanted) {
				if (cached(loop, number).isNull()) {
					store(loop, number, decode(loop, number));
				}
			}
		}
	}

	// Bilinear: the channels of a panel at (u, v) of 0..1, zero outside.
	struct Sample {
		float r = 0.f, g = 0.f, b = 0.f;
	};
	struct Frames {
		const uchar *a = nullptr;
		const uchar *b = nullptr;
		int stride = 0;
		float f = 0.f;
	};
	Sample sample(const Frames &frames, int panel, float u, float v) const {
		if (u < 0.f || u > 1.f || v < 0.f || v > 1.f) {
			return {};
		}
		const auto x = std::clamp(u * _width - 0.5f, 0.f, _width - 1.001f);
		const auto y = std::clamp(v * _height - 0.5f, 0.f, _height - 1.001f);
		const auto x0 = int(x), y0 = int(y);
		const auto fx = x - x0, fy = y - y0;
		const auto w00 = (1.f - fx) * (1.f - fy), w10 = fx * (1.f - fy);
		const auto w01 = (1.f - fx) * fy, w11 = fx * fy;
		const auto column = (panel * _width + x0) * 4;
		const auto fa = (1.f - frames.f) / 255.f;
		const auto fb = frames.f / 255.f;
		auto result = Sample();
		const auto add = [&](const uchar *bits, float k) {
			const auto p0 = bits + y0 * frames.stride + column;
			const auto p1 = p0 + frames.stride;
			// QRgb in memory: B, G, R, A.
			result.b += k * (p0[0] * w00 + p0[4] * w10 + p1[0] * w01 + p1[4] * w11);
			result.g += k * (p0[1] * w00 + p0[5] * w10 + p1[1] * w01 + p1[5] * w11);
			result.r += k * (p0[2] * w00 + p0[6] * w10 + p1[2] * w01 + p1[6] * w11);
		};
		add(frames.a, fa);
		if (frames.f > 0.f) {
			add(frames.b, fb);
		}
		return result;
	}

	QImage make(const Job &job) {
		const auto w = job.size.width();
		const auto h = job.size.height();
		if (w <= 0 || h <= 0) {
			return QImage();
		}
		struct Prepared {
			QImage a, b;
			Frames frames;
			float alpha = 1.f;
		};
		auto layers = std::vector<Prepared>();
		for (auto i = 0; i != job.count; ++i) {
			const auto &layer = job.layers[i];
			const auto count = _count[layer.loop].load();
			if (count < 2) {
				continue;
			}
			// Only every step frame is unpacked (on a grid, so the same
			// ones are used while the position goes between them).
			const auto last = count - 1;
			const auto step = std::clamp(layer.step, 1, last);
			const auto position = std::clamp(layer.position, 0., float64(last));
			auto index = int(position) / step * step;
			auto next = std::min(index + step, last);
			if (next <= index) {
				next = last;
				index = std::max(last - step, 0);
			}
			auto prepared = Prepared();
			prepared.a = frame(layer.loop, index);
			prepared.b = frame(layer.loop, next);
			prepared.frames.a = prepared.a.constBits();
			prepared.frames.b = prepared.b.constBits();
			prepared.frames.stride = prepared.a.bytesPerLine();
			prepared.frames.f = float(std::clamp(
				(position - index) / float64(next - index),
				0.,
				1.));
			prepared.alpha = layer.alpha;
			layers.push_back(std::move(prepared));
			if (i + 1 == job.count) {
				prefetch(layer.loop, index, next, step, layer.direction);
			}
		}
		if (layers.empty()) {
			return QImage();
		}
		auto result = QImage(w, h, QImage::Format_RGB32);
		const auto rows = [&](int from, int till) {
			for (auto y = from; y != till; ++y) {
				auto out = reinterpret_cast<QRgb*>(result.scanLine(y));
				for (auto x = 0; x != w; ++x) {
					auto color = std::array<float, 3>();
					auto first = true;
					for (const auto &layer : layers) {
						const auto c = pixel(job, layer.frames, x, y, w, h);
						if (first) {
							color = c;
							first = false;
						} else {
							for (auto j = 0; j != 3; ++j) {
								color[j] += (c[j] - color[j]) * layer.alpha;
							}
						}
					}
					out[x] = qRgb(
						int(std::clamp(color[0], 0.f, 1.f) * 255.f + 0.5f),
						int(std::clamp(color[1], 0.f, 1.f) * 255.f + 0.5f),
						int(std::clamp(color[2], 0.f, 1.f) * 255.f + 0.5f));
				}
			}
		};
		// Four threads: a band of rows each.
		constexpr auto kBands = 4;
		auto helpers = std::vector<std::thread>();
		for (auto band = 1; band != kBands; ++band) {
			helpers.emplace_back([&, band] {
				rows(h * band / kBands, h * (band + 1) / kBands);
			});
		}
		rows(0, h / kBands);
		for (auto &helper : helpers) {
			helper.join();
		}
		return result;
	}

	std::array<float, 3> pixel(
			const Job &job,
			const Frames &frames,
			int x,
			int y,
			int w,
			int h) const {
		const auto vx = (x + 0.5f) / w * 2.f - 1.f;
		const auto vy = (y + 0.5f) / h * 2.f - 1.f;
		auto u = vx * 0.5f / job.sx + 0.5f;
		auto v = vy * 0.5f / job.sy + 0.5f;
		// The ring of the beat, as on water.
		const auto dvx = u - 0.5f, dvy = (v - 0.5f) * 1.1f;
		const auto r = std::sqrt(dvx * dvx + dvy * dvy);
		if (job.ringAmp > 0.f) {
			const auto t = (r - job.ringAge * 0.55f) / 0.045f;
			if (t > -3.f && t < 3.f) {
				const auto ring = std::exp(-t * t) * std::exp(-job.ringAge * 2.2f);
				const auto k = job.ringAmp * ring / std::max(r, 1e-4f);
				u += dvx * k;
				v += dvy * k;
			}
		}
		// The spots turn towards the mouse and lean to it; the ribbons the
		// other way (the depth).
		const auto qx = u - 0.5f, qy = v - 0.5f;
		const auto cr = job.cr, sr = job.sr;
		const auto du = cr * qx - sr * qy + 0.5f + job.parDx;
		const auto dv = sr * qx + cr * qy + 0.5f + job.parDy;
		const auto ru = u + job.parRx;
		const auto rv0 = v + job.parRy;

		auto m = sample(frames, 0, du, dv);
		const auto rib = sample(frames, 1, ru, rv0);
		const auto height = sample(frames, 2, du, dv);
		const auto hgt = height.r;

		// The light around the spots, stronger (where they have no height).
		const auto body = Smooth(0.02f, 0.2f, hgt);
		const auto boost = 1.75f + (1.f - 1.75f) * body;
		m.r *= boost;
		m.g *= boost;
		m.b *= boost;

		// The new colors flow in as a wave from the top left.
		const auto coord = u * 0.6f + v * 0.4f;
		const auto front = job.sweep * 1.7f - 0.35f;
		const auto k = 1.f - Smooth(front - 0.18f, front + 0.18f, coord);
		auto c = std::array<std::array<float, 3>, 3>();
		for (auto i = 0; i != 3; ++i) {
			for (auto j = 0; j != 3; ++j) {
				c[i][j] = job.old[i][j] + (job.colors[i][j] - job.old[i][j]) * k;
			}
		}
		auto rgb = std::array<float, 3>();
		for (auto j = 0; j != 3; ++j) {
			rgb[j] = std::clamp(
				(m.r * c[0][j] + m.g * c[1][j] + m.b * c[2][j]) * job.gain,
				0.f,
				1.f);
		}
		if (job.sat < 1.f) {
			const auto l = rgb[0] * 0.299f + rgb[1] * 0.587f + rgb[2] * 0.114f;
			for (auto &value : rgb) {
				value = l + (value - l) * job.sat;
			}
		}
		const auto cov = std::clamp(std::max({ m.r, m.g, m.b }) * 1.1f, 0.f, 1.f);

		// Glass: the spots are domes; a soft shade by the light, a glint.
		const auto cover = Smooth(0.02f, 0.25f, hgt);
		if (cover > 0.f) {
			const auto nx = height.g * 2.f - 1.f;
			const auto ny = height.b * 2.f - 1.f;
			const auto nz = std::sqrt(std::max(0.f, 1.f - nx * nx - ny * ny));
			const auto ll = std::sqrt(job.lightX * job.lightX + job.lightY * job.lightY + 0.81f);
			const auto lx = job.lightX / ll, ly = job.lightY / ll, lz = 0.9f / ll;
			const auto nl = nx * lx + ny * ly + nz * lz;
			const auto shade = 0.9f + 0.14f * std::max(nl, 0.f);
			const auto rz = 2.f * nl * nz - lz;
			auto glint = 0.f;
			if (rz > 0.f && job.spec > 0.f) {
				auto p = rz * rz; // rz^18
				p *= p; // ^4
				p *= p; // ^8
				p *= p; // ^16
				glint = p * rz * rz * job.spec * cover;
			}
			for (auto &value : rgb) {
				value *= 1.f + (shade - 1.f) * cover;
				value = Screen(value, glint);
			}
		}
		auto page = std::array<float, 3>();
		for (auto j = 0; j != 3; ++j) {
			page[j] = job.bg[j] * (1.f - cov) + rgb[j];
		}

		// The ribbons: of the cover colors along them, white in the
		// brightest; a soft halo around.
		const auto rv = std::clamp(
			(rib.r * 1.f + rib.g * 0.12f) * job.ribbons,
			0.f,
			1.4f);
		if (rv > 0.f) {
			const auto along = Smooth(0.1f, 0.9f, u);
			const auto white = std::clamp(rv * rv * 0.5f, 0.f, 0.8f);
			for (auto j = 0; j != 3; ++j) {
				const auto tint = (c[1][j] + (c[2][j] - c[1][j]) * along) * 1.2f;
				const auto ribbon = std::clamp(
					rv * (tint + (1.f - tint) * white),
					0.f,
					1.f);
				page[j] = Screen(page[j], ribbon * job.sat);
			}
		}
		// The beat: a soft light of the first color behind.
		if (job.glow > 0.f) {
			const auto glow = job.glow * Smooth(0.5f, 0.f, r) * 0.3f;
			for (auto j = 0; j != 3; ++j) {
				page[j] = Screen(page[j], c[0][j] * glow);
			}
		}
		// No frame whatever moved: the card fades out at its own edges.
		const auto edge = Smooth(1.f, 0.8f, std::abs(vx))
			* Smooth(1.f, 0.8f, std::abs(vy));
		for (auto j = 0; j != 3; ++j) {
			page[j] = job.bg[j] + (page[j] - job.bg[j]) * edge;
		}
		return page;
	}

	std::mutex _mutex;
	std::condition_variable _wake;
	Job _job;
	QImage _ready;
	bool _busy = false;
	bool _stop = false;
	bool _failed = false;
	std::atomic<bool> _loaded = false;
	std::array<std::atomic<int>, 2> _count = {};

	// Of the thread only.
	std::array<Loop, 2> _loops;
	int _width = 0;
	int _height = 0;

	// The frames unpacked, and the ones to unpack ahead.
	std::mutex _cacheMutex;
	std::condition_variable _decoderWake;
	std::vector<Cached> _cache;
	std::vector<std::pair<int, int>> _wanted;
	bool _decoderStop = false;

	std::thread _thread; // Started when all the rest is ready.
	std::thread _decoder;

};

namespace {

// The live picture failed once (no video card, a software one): the loops
// of frames on the processor till the client restarts. Too slow only (the
// computer was busy) is not for good: tried again in a few minutes.
bool LiveFailed = false;
constexpr auto kLiveRetry = crl::time(3 * 60 * 1000);

// The 3D simplex noise of the live shader (Ashima Arts / Stefan Gustavson,
// MIT license), for the places that are the same for the whole frame: made
// once here, not for each pixel there.
[[nodiscard]] float Mod289(float x) {
	return x - std::floor(x * (1.f / 289.f)) * 289.f;
}

[[nodiscard]] float Permute(float x) {
	return Mod289(((x * 34.f) + 1.f) * x);
}

[[nodiscard]] float Snoise(float vx, float vy, float vz) {
	constexpr auto Cx = 1.f / 6.f;
	constexpr auto Cy = 1.f / 3.f;
	const auto s = (vx + vy + vz) * Cy;
	auto ix = std::floor(vx + s);
	auto iy = std::floor(vy + s);
	auto iz = std::floor(vz + s);
	const auto t = (ix + iy + iz) * Cx;
	const auto x0x = vx - ix + t;
	const auto x0y = vy - iy + t;
	const auto x0z = vz - iz + t;
	const auto gx = (x0x >= x0y) ? 1.f : 0.f;
	const auto gy = (x0y >= x0z) ? 1.f : 0.f;
	const auto gz = (x0z >= x0x) ? 1.f : 0.f;
	const auto lx = 1.f - gx, ly = 1.f - gy, lz = 1.f - gz;
	const auto i1x = std::min(gx, lz), i1y = std::min(gy, lx), i1z = std::min(gz, ly);
	const auto i2x = std::max(gx, lz), i2y = std::max(gy, lx), i2z = std::max(gz, ly);
	const float xs[4][3] = {
		{ x0x, x0y, x0z },
		{ x0x - i1x + Cx, x0y - i1y + Cx, x0z - i1z + Cx },
		{ x0x - i2x + Cy, x0y - i2y + Cy, x0z - i2z + Cy },
		{ x0x - 0.5f, x0y - 0.5f, x0z - 0.5f },
	};
	ix = Mod289(ix);
	iy = Mod289(iy);
	iz = Mod289(iz);
	const float ox[4] = { 0.f, i1x, i2x, 1.f };
	const float oy[4] = { 0.f, i1y, i2y, 1.f };
	const float oz[4] = { 0.f, i1z, i2z, 1.f };
	constexpr auto n = 0.142857142857f;
	const auto nsx = n * 2.f;
	const auto nsy = n * 0.5f - 1.f;
	const auto nsz = n;
	auto result = 0.f;
	for (auto k = 0; k != 4; ++k) {
		const auto p = Permute(Permute(Permute(iz + oz[k]) + iy + oy[k]) + ix + ox[k]);
		const auto j = p - 49.f * std::floor(p * nsz * nsz);
		const auto x_ = std::floor(j * nsz);
		const auto y_ = std::floor(j - 7.f * x_);
		const auto x = x_ * nsx + nsy;
		const auto y = y_ * nsx + nsy;
		const auto h = 1.f - std::abs(x) - std::abs(y);
		const auto sh = (h <= 0.f) ? -1.f : 0.f;
		auto gx3 = x + (std::floor(x) * 2.f + 1.f) * sh;
		auto gy3 = y + (std::floor(y) * 2.f + 1.f) * sh;
		auto gz3 = h;
		const auto norm = 1.79284291400159f
			- 0.85373472095314f * (gx3 * gx3 + gy3 * gy3 + gz3 * gz3);
		gx3 *= norm;
		gy3 *= norm;
		gz3 *= norm;
		const auto &q = xs[k];
		auto m = std::max(0.6f - (q[0] * q[0] + q[1] * q[1] + q[2] * q[2]), 0.f);
		m *= m;
		result += m * m * (gx3 * q[0] + gy3 * q[1] + gz3 * q[2]);
	}
	return 42.f * result;
}

} // namespace


// The live scene on the video card: one quad, the whole scene in the
// shader (shaders/music_live.frag), the frames of the loops are not needed.
struct alignas(16) MusicLiveUniforms {
	float resT[4] = {}; // width, height, the time of the music, calm time
	float audio[4] = {}; // bass, mid, high, level
	float audio2[4] = {}; // kick, slow bass, since the beat, calm level
	float theme[4] = {}; // background, dark
	float misc[4] = {}; // corner radius, y up, opacity, -
	float cols[5][4] = {};
	float extra[4] = {}; // layer, parting of the spots
	float motion[4] = { 1.f, 0.f, 1.f, 1.f }; // turn cos, sin, jelly x, y
	float motion2[4] = {}; // lean x, y (of the card size), ring age, strength
	float spots[3][4] = {}; // the light spots 1-4, the big and small drop
	float light[4] = {}; // the glass light: x, y, the glint, the shade
	float look[4] = { 1.f, 0.f, 1.f, 1.f }; // gain, glow, saturation, ribbons
};
static_assert(sizeof(MusicLiveUniforms) == 18 * 16);

#ifdef TGC_MUSIC_LIVE

// Two passes: the scene into a smaller picture, then the picture stretched
// smoothly over the card.
class MusicLiveRenderer final
	: public Ui::GL::Renderer
	, public Ui::Rhi::Renderer {
public:
	explicit MusicLiveRenderer(float64 scale) : _scale(scale) {
	}

	// The part of the pixels the scene is made at (the small picture is
	// made again at the next frame).
	void setScale(float64 scale) {
		_scale = std::clamp(scale, 0.3, 1.);
	}
	[[nodiscard]] float64 scale() const {
		return _scale;
	}
	~MusicLiveRenderer() {
		releaseResources();
	}

	void setState(const MusicLiveUniforms &state) {
		_state = state;
	}
	// The next frame is read back from the video card, once.
	void grab(Fn<void(QImage)> done) {
		_grab = std::move(done);
	}
	[[nodiscard]] bool failed() const {
		return _failed;
	}
	[[nodiscard]] QString device() const {
		return _device;
	}

	void initialize(
			QRhi *rhi,
			QRhiRenderTarget *rt,
			QRhiCommandBuffer *cb) override {
		if (_initialized && _rhi == rhi) {
			return;
		}
		releaseResources();
		if (_failed) {
			return;
		}
		_rhi = rhi;
		_device = QString::fromLatin1(rhi->backendName())
			+ u" / "_q
			+ QString::fromUtf8(rhi->driverInfo().deviceName);
		// A video card made by the processor is no video card.
		const auto lower = _device.toLower();
		if (lower.contains(u"basic render"_q)
			|| lower.contains(u"llvmpipe"_q)
			|| lower.contains(u"swiftshader"_q)
			|| rhi->driverInfo().deviceType == QRhiDriverInfo::CpuDevice) {
			LOG(("TG Check music visual: software video card %1."
				).arg(_device));
			fail();
			return;
		}
		static const float quad[] = {
			-1.f, -1.f, 0.f, 1.f,
			1.f, -1.f, 1.f, 1.f,
			-1.f, 1.f, 0.f, 0.f,
			1.f, 1.f, 1.f, 0.f,
		};
		_vertices = rhi->newBuffer(
			QRhiBuffer::Immutable,
			QRhiBuffer::VertexBuffer,
			sizeof(quad));
		_uniforms = rhi->newBuffer(
			QRhiBuffer::Dynamic,
			QRhiBuffer::UniformBuffer,
			sizeof(MusicLiveUniforms));
		_upUniforms = rhi->newBuffer(
			QRhiBuffer::Dynamic,
			QRhiBuffer::UniformBuffer,
			16);
		_sampler = rhi->newSampler(
			QRhiSampler::Linear,
			QRhiSampler::Linear,
			QRhiSampler::None,
			QRhiSampler::ClampToEdge,
			QRhiSampler::ClampToEdge);
		if (!_vertices->create()
			|| !_uniforms->create()
			|| !_upUniforms->create()
			|| !_sampler->create()
			|| !ensureLow(lowSize(rt->pixelSize()))
			|| !createPipelines(rt)) {
			LOG(("TG Check music visual: live picture not created on %1."
				).arg(_device));
			fail();
			return;
		}
		auto batch = rhi->nextResourceUpdateBatch();
		batch->uploadStaticBuffer(_vertices, quad);
		cb->resourceUpdate(batch);
		_initialized = true;
		LOG(("TG Check music visual: live picture on %1.").arg(_device));
	}

	void render(
			QRhi *rhi,
			QRhiRenderTarget *rt,
			QRhiCommandBuffer *cb) override {
		if (rhi->isDeviceLost()) {
			releaseResources();
			return;
		}
		const auto full = rt->pixelSize();
		if (!_initialized
			|| full.isEmpty()
			|| !ensureLow(lowSize(full))) {
			cb->beginPass(rt, QColor(0, 0, 0), { 1.f, 0 });
			cb->endPass();
			return;
		}
		const auto low = _lowSize;
		auto state = _state;
		state.resT[0] = float(low.width());
		state.resT[1] = float(low.height());
		state.misc[0] = 0.08f * std::min(low.width(), low.height());
		state.misc[1] = rhi->isYUpInFramebuffer() ? 1.f : -1.f;
		state.misc[2] = 1.f;
		state.motion2[0] *= float(low.width());
		state.motion2[1] *= float(low.height());
		const QRhiCommandBuffer::VertexInput input[] = { { _vertices, 0 } };

		auto batch = rhi->nextResourceUpdateBatch();
		batch->updateDynamicBuffer(_uniforms, 0, sizeof(state), &state);
		cb->beginPass(_lowTarget, QColor(0, 0, 0), { 1.f, 0 }, batch);
		cb->setGraphicsPipeline(_pipeline);
		cb->setViewport({
			0.f,
			0.f,
			float(low.width()),
			float(low.height()) });
		cb->setShaderResources(_srb);
		cb->setVertexInput(0, 1, input);
		cb->draw(4);
		cb->endPass();
		if (const auto done = base::take(_grab)) {
			// Deleted by its own callback, some frames later.
			const auto read = new QRhiReadbackResult();
			const auto mirror = rhi->isYUpInFramebuffer();
			read->completed = [=] {
				const auto size = read->pixelSize;
				if (!size.isEmpty()
					&& read->data.size() >= size.width() * size.height() * 4) {
					const auto image = QImage(
						reinterpret_cast<const uchar*>(read->data.constData()),
						size.width(),
						size.height(),
						size.width() * 4,
						QImage::Format_RGBX8888);
					done(mirror ? image.mirrored() : image.copy());
				}
				delete read;
			};
			auto after = rhi->nextResourceUpdateBatch();
			after->readBackTexture({ _lowTexture }, read);
			cb->resourceUpdate(after);
		}

		// The picture made in a texture lies bottom up where the frame
		// buffer counts from the bottom.
		// And the size of the small picture, for the bicubic stretching.
		const float flip[4] = {
			rhi->isYUpInFramebuffer() ? 1.f : 0.f,
			float(std::max(_lowSize.width(), 1)),
			float(std::max(_lowSize.height(), 1)),
			0.f,
		};
		auto up = rhi->nextResourceUpdateBatch();
		up->updateDynamicBuffer(_upUniforms, 0, sizeof(flip), flip);
		cb->beginPass(rt, QColor(0, 0, 0), { 1.f, 0 }, up);
		cb->setGraphicsPipeline(_upPipeline);
		cb->setViewport({
			0.f,
			0.f,
			float(full.width()),
			float(full.height()) });
		cb->setShaderResources(_upSrb);
		cb->setVertexInput(0, 1, input);
		cb->draw(4);
		cb->endPass();
	}

	void releaseResources() override {
		delete base::take(_upPipeline);
		delete base::take(_upSrb);
		delete base::take(_pipeline);
		delete base::take(_srb);
		delete base::take(_lowTarget);
		delete base::take(_lowPass);
		delete base::take(_lowTexture);
		delete base::take(_sampler);
		delete base::take(_upUniforms);
		delete base::take(_uniforms);
		delete base::take(_vertices);
		_lowSize = QSize();
		_initialized = false;
		_rhi = nullptr;
	}

	QColor rhiClearColor() override {
		return QColor(0, 0, 0);
	}
	std::optional<QColor> clearColor() override {
		return QColor(0, 0, 0);
	}

private:
	void fail() {
		_failed = true;
		releaseResources();
	}

	[[nodiscard]] QSize lowSize(QSize full) const {
		return QSize(
			std::max(int(full.width() * _scale), 1),
			std::max(int(full.height() * _scale), 1));
	}

	// The smaller picture, made again when the card changes its size.
	bool ensureLow(QSize size) {
		if (_lowTexture && _lowSize == size) {
			return true;
		}
		delete base::take(_lowTarget);
		delete base::take(_lowTexture);
		_lowTexture = _rhi->newTexture(
			QRhiTexture::RGBA8,
			size,
			1,
			QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource);
		if (!_lowTexture->create()) {
			return false;
		}
		_lowTarget = _rhi->newTextureRenderTarget({ _lowTexture });
		if (!_lowPass) {
			_lowPass = _lowTarget->newCompatibleRenderPassDescriptor();
		}
		_lowTarget->setRenderPassDescriptor(_lowPass);
		if (!_lowTarget->create()) {
			return false;
		}
		_lowSize = size;
		if (_upSrb) {
			_upSrb->setBindings({
				QRhiShaderResourceBinding::uniformBuffer(
					0,
					QRhiShaderResourceBinding::FragmentStage,
					_upUniforms),
				QRhiShaderResourceBinding::sampledTexture(
					1,
					QRhiShaderResourceBinding::FragmentStage,
					_lowTexture,
					_sampler),
			});
			return _upSrb->create();
		}
		return true;
	}

	[[nodiscard]] QRhiGraphicsPipeline *makePipeline(
			const QShader &vertex,
			const QShader &fragment,
			QRhiShaderResourceBindings *srb,
			QRhiRenderPassDescriptor *pass,
			int samples) {
		const auto result = _rhi->newGraphicsPipeline();
		result->setShaderStages({
			{ QRhiShaderStage::Vertex, vertex },
			{ QRhiShaderStage::Fragment, fragment },
		});
		auto layout = QRhiVertexInputLayout();
		layout.setBindings({ { quint32(4 * sizeof(float)) } });
		layout.setAttributes({
			{ 0, 0, QRhiVertexInputAttribute::Float2, 0 },
			{ 0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float) },
		});
		result->setVertexInputLayout(layout);
		result->setTopology(QRhiGraphicsPipeline::TriangleStrip);
		result->setCullMode(QRhiGraphicsPipeline::None);
		result->setSampleCount(samples);
		result->setShaderResourceBindings(srb);
		result->setRenderPassDescriptor(pass);
		if (!result->create()) {
			delete result;
			return nullptr;
		}
		return result;
	}

	bool createPipelines(QRhiRenderTarget *rt) {
		const auto vertex = Ui::Rhi::ShaderFromFile(
			u":/shaders/music_live.vert.qsb"_q);
		const auto fragment = Ui::Rhi::ShaderFromFile(
			u":/shaders/music_live.frag.qsb"_q);
		const auto stretch = Ui::Rhi::ShaderFromFile(
			u":/shaders/music_live_up.frag.qsb"_q);
		if (!vertex.isValid() || !fragment.isValid() || !stretch.isValid()) {
			return false;
		}
		_srb = _rhi->newShaderResourceBindings();
		_srb->setBindings({
			QRhiShaderResourceBinding::uniformBuffer(
				0,
				QRhiShaderResourceBinding::FragmentStage,
				_uniforms),
		});
		_upSrb = _rhi->newShaderResourceBindings();
		_upSrb->setBindings({
			QRhiShaderResourceBinding::uniformBuffer(
				0,
				QRhiShaderResourceBinding::FragmentStage,
				_upUniforms),
			QRhiShaderResourceBinding::sampledTexture(
				1,
				QRhiShaderResourceBinding::FragmentStage,
				_lowTexture,
				_sampler),
		});
		if (!_srb->create() || !_upSrb->create()) {
			return false;
		}
		_pipeline = makePipeline(vertex, fragment, _srb, _lowPass, 1);
		_upPipeline = makePipeline(
			vertex,
			stretch,
			_upSrb,
			rt->renderPassDescriptor(),
			rt->sampleCount());
		return _pipeline && _upPipeline;
	}

	float64 _scale = 1.;
	QRhi *_rhi = nullptr;
	QRhiBuffer *_vertices = nullptr;
	QRhiBuffer *_uniforms = nullptr;
	QRhiBuffer *_upUniforms = nullptr;
	QRhiSampler *_sampler = nullptr;
	QRhiTexture *_lowTexture = nullptr;
	QRhiTextureRenderTarget *_lowTarget = nullptr;
	QRhiRenderPassDescriptor *_lowPass = nullptr;
	QRhiShaderResourceBindings *_srb = nullptr;
	QRhiShaderResourceBindings *_upSrb = nullptr;
	QRhiGraphicsPipeline *_pipeline = nullptr;
	QRhiGraphicsPipeline *_upPipeline = nullptr;
	QSize _lowSize;
	MusicLiveUniforms _state;
	Fn<void(QImage)> _grab;
	QString _device;
	bool _initialized = false;
	bool _failed = false;

};

#else // TGC_MUSIC_LIVE

class MusicLiveRenderer final {
public:
	[[nodiscard]] bool failed() const {
		return true;
	}
	[[nodiscard]] QString device() const {
		return QString();
	}
	void setState(const MusicLiveUniforms &state) {
	}
};

#endif // TGC_MUSIC_LIVE

MusicVisual::MusicVisual(
	not_null<QWidget*> parent,
	Fn<QImage()> fallbackCover)
: _fallbackCover(std::move(fallbackCover))
, _widget(std::make_unique<Ui::RpWidget>(parent))
, _frames([=] { tick(); }) {
	// The card is clicked through to the page under it.
	_widget->setAttribute(Qt::WA_TransparentForMouseEvents);
	_widget->setAttribute(Qt::WA_OpaquePaintEvent);
	_widget->hide();
	_widget->paintRequest() | rpl::on_next([=] {
		paint();
	}, _widget->lifetime());
	// The window shown again or made active: the frames go on.
	if (const auto window = parent->window()) {
		base::install_event_filter(_widget.get(), window, [=](
				not_null<QEvent*> e) {
			const auto type = e->type();
			if (type == QEvent::WindowActivate
				|| type == QEvent::WindowStateChange
				|| type == QEvent::Show) {
				crl::on_main(_widget.get(), [=] { ensureRunning(); });
			}
			return base::EventFilterResult::Continue;
		});
	}
	const auto fallback = Dominant(QImage());
	auto palette = std::array<Rgb, 5>();
	for (auto i = 0; i != 5; ++i) {
		palette[i] = Vivid({
			float64(fallback[i].redF()),
			float64(fallback[i].greenF()),
			float64(fallback[i].blueF()) });
	}
	_palette = Distinct(palette);
	_colors = _palette;
	for (auto i = 0; i != 3; ++i) {
		_oldColors[i] = _colors[i];
	}
	restoreStill();
}

void MusicVisual::restoreStill() {
	auto image = QImage(StillPath());
	if (image.isNull()) {
		return;
	}
	const auto parts = image.text(u"state"_q).split(' ');
	if (parts.size() != 3 + 15
		|| parts[0] != st::windowBg->c.name()) { // Of another theme.
		return;
	}
	auto numbers = std::vector<float64>();
	for (auto i = 1; i != int(parts.size()); ++i) {
		auto ok = false;
		const auto value = parts[i].toDouble(&ok);
		if (!ok || !std::isfinite(value)) {
			return;
		}
		numbers.push_back(value);
	}
	// The live picture goes on from this very frame.
	// (Not for ever: the shader counts the time in small floats.)
	if (numbers[0] < 7200. && numbers[1] < 7200.) {
		_liveMusic = std::max(numbers[0], 0.);
		_liveCalm = std::max(numbers[1], 0.);
	}
	for (auto i = 0; i != 5; ++i) {
		for (auto j = 0; j != 3; ++j) {
			_colors[i][j] = std::clamp(numbers[2 + i * 3 + j], 0., 1.);
		}
	}
	_palette = _colors;
	for (auto i = 0; i != 3; ++i) {
		_oldColors[i] = _colors[i];
	}
	_still = std::move(image);
}

void MusicVisual::requestStill() {
#ifdef TGC_MUSIC_LIVE
	auto state = QStringList{
		st::windowBg->c.name(),
		QString::number(_liveMusic, 'f', 4),
		QString::number(_liveCalm, 'f', 4),
	};
	for (const auto &color : _colors) {
		for (const auto part : color) {
			state.push_back(QString::number(part, 'f', 4));
		}
	}
	const auto text = state.join(' ');
	_live->grab(crl::guard(_widget.get(), [=](QImage image) {
		image.setText(u"state"_q, text);
		_still = image;
		crl::async([image = std::move(image)] {
			auto file = QSaveFile(StillPath());
			if (file.open(QIODevice::WriteOnly)
				&& image.save(&file, "PNG")) {
				file.commit();
			}
		});
	}));
#endif // TGC_MUSIC_LIVE
}

// The very first start has no frame kept yet: soft drops of the colors.
void MusicVisual::paintStill(QPainter &p, QRect r) {
	if (!_still.isNull()) {
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(QRectF(r), _still);
		return;
	}
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	const auto side = float64(std::min(r.width(), r.height()));
	const auto center = QRectF(r).center();
	for (auto i = 0; i != 4; ++i) {
		const auto angle = i * M_PI / 2. + 0.25;
		const auto at = center
			+ QPointF(std::cos(angle), std::sin(angle)) * side * 0.18;
		const auto radius = side * 0.3;
		auto color = QColor::fromRgbF(
			float(std::clamp(_colors[i][0], 0., 1.)),
			float(std::clamp(_colors[i][1], 0., 1.)),
			float(std::clamp(_colors[i][2], 0., 1.)));
		auto gradient = QRadialGradient(at, radius);
		color.setAlphaF(0.75);
		gradient.setColorAt(0., color);
		color.setAlphaF(0.);
		gradient.setColorAt(1., color);
		p.setBrush(gradient);
		p.drawEllipse(at, radius, radius);
	}
}

MusicVisual::~MusicVisual() {
	_frames.stop();
	_live = nullptr;
	_surface = nullptr;
	_worker = nullptr;
	_widget = nullptr;
}

void MusicVisual::paint() {
	auto p = QPainter(_widget.get());
	const auto r = _widget->rect();
	p.fillRect(r, st::windowBg);
	if (_live) {
		return;
	} else if (_frame.isNull()) {
		if (!_fullscreen) {
			paintStill(p, r);
		}
		return;
	}
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(QRectF(r), _frame);

	// The sparks off the ribbons.
	if (_sparks.empty()) {
		return;
	}
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setCompositionMode(QPainter::CompositionMode_Plus);
	const auto unit = r.width() / 480.;
	for (const auto &spark : _sparks) {
		const auto center = QPointF(spark.x * r.width(), spark.y * r.height());
		const auto radius = spark.size * unit * (1.5 + 2. * spark.life) * 3.;
		auto gradient = QRadialGradient(center, radius);
		auto core = QColor(255, 255, 255);
		core.setAlphaF(0.9 * spark.life);
		auto tint = spark.color;
		tint.setAlphaF(0.6 * spark.life);
		gradient.setColorAt(0., core);
		gradient.setColorAt(0.3, tint);
		gradient.setColorAt(1., QColor(0, 0, 0, 0));
		p.setBrush(gradient);
		p.drawEllipse(center, radius, radius);
	}
}

void MusicVisual::setGeometry(QRect rect) {
	if (_widget->geometry() != rect) {
		_widget->setGeometry(rect);
		placeSurface();
	}
}

void MusicVisual::placeSurface() {
#ifdef TGC_MUSIC_LIVE
	if (!_surface) {
		return;
	}
	// The renderer makes the scene at kLiveScale of the pixels and
	// stretches it smoothly itself.
	_surface->rpWidget()->setGeometry(_widget->rect());
#endif // TGC_MUSIC_LIVE
}

// The live picture on the video card when there is one, else the loops
// of frames on the processor.
void MusicVisual::chooseMode() {
	if (_live || _worker) {
		return;
	}
#ifdef TGC_MUSIC_LIVE
	// TGC_MUSIC_FRAMES=1: the frames on a computer whose video card copes,
	// to see them as the others do.
	static const auto forceFrames = qEnvironmentVariableIsSet(
		"TGC_MUSIC_FRAMES");
	if (!forceFrames
		&& (!LiveFailed || _fullscreen)
		&& Ui::GL::WidgetsRhiSupported()
		&& Ui::GL::WindowUsesRhi(_widget.get())) {
		auto renderer = std::make_unique<MusicLiveRenderer>(kLiveScale);
		const auto raw = renderer.get();
		_surface = Ui::GL::CreateSurfaceRhi(
			_widget.get(),
			std::move(renderer));
		if (_surface) {
			_live = raw;
			const auto widget = _surface->rpWidget();
			widget->setAttribute(Qt::WA_TransparentForMouseEvents);
			placeSurface();
			_liveCheckAt = 0;
			_stillAt = crl::now() + kStillFirst;
			// The first frame already has its state: no black one.
			_last = crl::now();
			_liveFrameAt = 0;
			tickLive();
			if (_surface) {
				_surface->rpWidget()->show();
			}
			return;
		}
	}
	// The karaoke window: its video card comes once it is on the screen,
	// a moment after; asked again for two seconds before the frames.
	if (_fullscreen
		&& Ui::GL::WidgetsRhiSupported()
		&& !Ui::GL::WindowUsesRhi(_widget.get())
		&& _rhiTries < 40) {
		++_rhiTries;
		base::call_delayed(50, _widget.get(), [=] {
			if (_shown && !_live && !_worker) {
				chooseMode();
				ensureRunning();
			}
		});
		return;
	}
#endif // TGC_MUSIC_LIVE
	useFrames(u"no video card"_q);
}

void MusicVisual::useFrames(const QString &reason, bool slow) {
	LOG(("TG Check music visual: the loops of frames (%1).").arg(reason));
	if (_live && !slow) {
		LiveFailed = true;
	}
	if (_live && slow) {
		_slowFrames = true;
		base::call_delayed(kLiveRetry, _widget.get(), [=] {
			retryLive();
		});
	}
	_live = nullptr;
	_surface = nullptr;
	if (!_worker) {
		_worker = std::make_unique<MusicVisualWorker>();
	}
	_widget->update();
}

// The frames came because the video card was slow once: the live picture
// again (it is measured again, and goes back to the frames if still slow).
void MusicVisual::retryLive() {
	if (!_slowFrames || _live || LiveFailed) {
		return;
	}
	_slowFrames = false;
	LOG(("TG Check music visual: the live picture again."));
	_worker = nullptr;
	_liveSlow = 0;
	_liveGood = 0;
	_liveCheckAt = 0;
	chooseMode();
	ensureRunning();
	_widget->update();
}

// Each frame of the screen: the live picture costs the processor only
// these few numbers.
void MusicVisual::tickLive() {
	if (!seen()) {
		_frames.stop();
		return;
	}
	if (_live->failed()) {
		useFrames(u"the video card failed"_q);
		ensureRunning();
		return;
	}
	const auto now = crl::now();
	if (now - _liveFrameAt < kLiveInterval) {
		return;
	}
	_liveFrameAt = now;
	const auto gap = now - _last;
	const auto dt = std::clamp(gap / 1000., 0., 0.1);
	_last = now;
	// Too slow a video card: the frames come rarely, the whole window
	// lags. Measured over a few seconds; twice in a row too slow, the
	// loops go on. Not measured while nothing moves (a pause, the remote
	// with the host paused) or after a stop of the frames (hidden).
	if (!_playing || gap > 500) {
		_liveCheckAt = 0;
		_liveFrames = 0;
	}
	if (!_liveCheckAt) {
		_liveCheckAt = now;
		_liveFrames = 0;
	} else {
		++_liveFrames;
		if (now - _liveCheckAt >= 3000) {
			const auto fps = _liveFrames * 1000. / (now - _liveCheckAt);
			if (!_liveLogged) {
				_liveLogged = true;
				LOG(("TG Check music visual: live %1 fps on %2."
					).arg(fps, 0, 'f', 1
					).arg(_live->device()));
			}
			_liveSlow = (fps < 20.) ? (_liveSlow + 1) : 0;
			// The sharpness by the video card: full pixels while it keeps
			// up, a step down when the frames get rare, back up when good.
			{
				constexpr auto kSteps = std::array{ 1., 0.85, 0.7, 0.6, 0.5, 0.42 };
				// The full screen keeps it sharp: down to 0.85 only, and only
				// when the frames really get rare.
				const auto steps = _fullscreen ? 2 : 4;
				const auto slow = _fullscreen ? 25. : 40.;
				auto step = 0;
				for (auto i = 0; i != steps; ++i) {
					if (std::abs(_live->scale() - kSteps[i]) < 0.01) {
						step = i;
					}
				}
				if (fps < slow && step + 1 < steps) {
					_liveGood = 0;
					_live->setScale(kSteps[step + 1]);
					LOG(("TG Check music visual: %1 fps, the scale %2"
						).arg(fps, 0, 'f', 1
						).arg(kSteps[step + 1]));
				} else if (fps >= 55. && step > 0) {
					if (++_liveGood >= 2) {
						_liveGood = 0;
						_live->setScale(kSteps[step - 1]);
						LOG(("TG Check music visual: %1 fps, the scale %2"
							).arg(fps, 0, 'f', 1
							).arg(kSteps[step - 1]));
					}
				} else {
					_liveGood = 0;
				}
			}
			_liveCheckAt = now;
			_liveFrames = 0;
			if (_liveSlow >= 2 && !_fullscreen) {
				useFrames(u"the video card is slow: %1 fps"_q.arg(
					fps,
					0,
					'f',
					1), true);
				ensureRunning();
				return;
			}
		}
	}
	updateAudio(dt);
	updateColors(dt, now);
	updateMotion(dt);

	const auto beat = std::max(std::exp(-_beatAge * 4.), _wake);
	// The pace of the drops: calm, livelier with the music, a run on a
	// new song, almost still on a pause.
	_rush = std::max(0., _rush - dt * 0.35);
	// The music moves the ribbons only a tenth: they shook.
	constexpr auto react = 0.1;
	_liveCalm += dt * (0.9
		+ 1.2 * _calmLevel
		+ 0.4 * beat
		+ 1.2 * _wake
		+ 1.5 * Smooth01(_rush)) * (1. - 0.9 * _pauseK);
	_liveMusic += dt * (0.3 + react * (1.3 * _value[3] + 0.6 * _value[4]))
		* (1. - 0.9 * _pauseK);
	// A new song: the spots part and come together again.
	_parting += ((_rush > 0.35 ? 1. : 0.) - _parting)
		* std::min(1., dt * 1.4);

	auto u = MusicLiveUniforms();
	u.resT[2] = float(_liveMusic);
	u.resT[3] = float(_liveCalm);
	u.audio[0] = float(_value[0]);
	u.audio[1] = float(_value[1]);
	u.audio[2] = float(_value[2]);
	u.audio[3] = float(_value[3]);
	u.audio2[0] = float(_value[4]);
	u.audio2[1] = float(_slowBass);
	u.audio2[2] = float(_beatAge);
	u.audio2[3] = float(_calmLevel);
	const auto bg = st::windowBg->c;
	u.theme[0] = float(bg.redF());
	u.theme[1] = float(bg.greenF());
	u.theme[2] = float(bg.blueF());
	u.theme[3] = (bg.lightnessF() < 0.5) ? 1.f : 0.f;
	for (auto i = 0; i != 5; ++i) {
		for (auto j = 0; j != 3; ++j) {
			u.cols[i][j] = float(_colors[i][j]);
		}
		u.cols[i][3] = 1.f;
	}
	u.extra[1] = float(Smooth01(_parting));
	u.extra[2] = float(react);
	u.motion[0] = float(std::cos(_rot));
	u.motion[1] = float(-std::sin(_rot));
	u.motion[2] = float(1. + _jx + 0.03 * beat);
	u.motion[3] = float(1. + _jy + 0.03 * beat);
	u.motion2[0] = float(-_parX * 0.03);
	u.motion2[1] = float(_parY * 0.03);
	u.motion2[2] = float(_ringAge);
	u.motion2[3] = float(_ringAmp);
	// The places of the spots, as the shader made them for each pixel.
	const auto t0 = float(_liveCalm);
	for (auto i = 1; i != 5; ++i) {
		const auto fi = float(i);
		const auto a = fi * 1.5708f + 0.25f + 0.7f * Snoise(fi, 3.f, t0 * 0.035f);
		const auto dist = 0.2f + 0.06f * Snoise(fi * 2.f, 1.f, t0 * 0.05f);
		auto &to = u.spots[(i - 1) / 2];
		const auto at = ((i - 1) % 2) * 2;
		to[at] = std::cos(a) * dist;
		to[at + 1] = std::sin(a) * dist;
	}
	{
		const auto part = u.extra[1];
		auto ax = Snoise(7.f, 1.f, t0 * 0.05f) * 0.03f;
		auto ay = Snoise(1.f, 7.f, t0 * 0.05f) * 0.03f;
		const auto bvx = Snoise(9.f, 2.f, t0 * 0.055f);
		const auto bvy = Snoise(2.f, 9.f, t0 * 0.055f);
		const auto nx0 = bvx + 0.31f;
		const auto ny0 = bvy + 0.17f;
		const auto nl = std::max(std::sqrt(nx0 * nx0 + ny0 * ny0), 1e-6f);
		const auto nx = nx0 / nl;
		const auto ny = ny0 / nl;
		const auto bx = ax + bvx * 0.25f + nx * 0.2f * part;
		const auto by = ay + bvy * 0.25f + ny * 0.2f * part;
		ax -= nx * 0.1f * part;
		ay -= ny * 0.1f * part;
		u.spots[2][0] = ax;
		u.spots[2][1] = ay;
		u.spots[2][2] = bx;
		u.spots[2][3] = by;
	}
	// The glass light of the spots as the loops have it: the light goes
	// slowly round and follows the mouse, the glint flashes on the beat.
	{
		const auto la = _time * 0.25;
		u.light[0] = float(0.45 * std::cos(la) + _parX * 0.6);
		u.light[1] = float(0.55 + 0.25 * std::sin(la) - _parY * 0.6);
		u.light[2] = float(0.15 + 0.5 * beat + 0.15 * _value[2]);
		u.light[3] = 0.f; // The glass light is off: the drops stay matte.
		// The same as the loops on the processor.
		u.look[0] = float((0.85 + 0.3 * _calmLevel + 0.25 * beat)
			* (1. - 0.15 * _pauseK));
		u.look[1] = float(beat);
		u.look[2] = float(1. - 0.3 * _pauseK);
		u.look[3] = float((0.7 + 0.8 * _value[2] + 0.6 * beat + 0.25 * _value[3])
			* (1. - 0.4 * _pauseK));
	}
	_live->setState(u);
	if (!_fullscreen && now >= _stillAt) {
		_stillAt = now + kStillEvery;
		requestStill();
	}
#ifdef TGC_MUSIC_LIVE
	if (_surface) {
		_surface->rpWidget()->update();
	}
#endif // TGC_MUSIC_LIVE
}


void MusicVisual::setShown(bool shown) {
	const auto was = _shown;
	_shown = shown;
	_widget->setVisible(shown);
	if (shown && !was && _slowFrames) {
		// Shown again: the live picture is tried again.
		retryLive();
	}
	if (shown && !_fullscreen && !ready()) {
		// The first start of the video card takes a quarter of a second:
		// the page is on the screen before it, not after.
		if (!_starting) {
			_starting = true;
			base::call_delayed(100, _widget.get(), [=] {
				_starting = false;
				if (_shown) {
					chooseMode();
					ensureRunning();
				}
			});
		}
	} else if (shown) {
		chooseMode();
		ensureRunning();
	} else {
		_frames.stop();
	}
}

void MusicVisual::ensureRunning() {
	if (_shown
		&& seen()
		&& !_frames.animating()
		&& (_live || (_worker && !_worker->failed()))) {
		_last = crl::now();
		_liveCheckAt = 0;
		_frames.start();
	}
}

void MusicVisual::newSong() {
	// 1. A new song: no cut. The same loop speeds up softly towards the
	// part where the spots part, while the new colors flow in.
	_direction = (_position < kMid) ? 1 : -1;
	_rush = 1.;
	_wake = std::max(_wake, 0.5);
	_songChangedAt = crl::now();
}

void MusicVisual::newPalette(std::array<Rgb, 5> palette, bool songChanged) {
	for (auto &color : palette) {
		color = Vivid(color);
	}
	palette = Distinct(palette);
	// Every new song changes the colors: when its cover gives almost the
	// same ones, they swap places on the spots.
	auto diff = 0.;
	for (auto i = 0; i != 3; ++i) {
		diff += std::hypot(
			palette[i][0] - _palette[i][0],
			palette[i][1] - _palette[i][1],
			palette[i][2] - _palette[i][2]);
	}
	if (songChanged && diff < 0.45) {
		palette = { palette[1], palette[2], palette[0], palette[3], palette[4] };
	}
	if (palette == _palette) {
		return;
	}
	_palette = palette;
	// The wave starts from where the colors are. A second palette while
	// it runs does not start it over (the old colors are kept, the wave
	// brings the latest ones).
	if (_sweep >= 1.) {
		for (auto i = 0; i != 3; ++i) {
			_oldColors[i] = _colors[i];
		}
		_sweep = 0.;
	}
}

bool MusicVisual::seen() const {
	if (!_widget->isVisible()) {
		return false;
	}
	const auto window = _widget->window();
	return window
		&& !window->isMinimized()
		&& !_widget->visibleRegion().isEmpty();
}

void MusicVisual::tick() {
	if (_live) {
		tickLive();
		return;
	} else if (!_worker) {
		_frames.stop();
		return;
	}
	if (!seen() || _worker->failed()) {
		// The page is not seen (hidden, covered, the window is minimized):
		// no frames until it is seen again.
		_frames.stop();
		return;
	}
	if (auto frame = _worker->take(); !frame.isNull()) {
		_frame = std::move(frame);
		_widget->update();
	}
	if (!_worker->loaded()) {
		return; // Still loading.
	}
	const auto now = crl::now();
	// The loops are of 25 frames a second: more than 30 pictures a second
	// only load the processor (a screen of 175 Hz asked for 175).
	if (now - _lastJob < kFrameInterval) {
		return;
	}
	_lastJob = now;
	const auto dt = std::clamp((now - _last) / 1000., 0., 0.1);
	_last = now;
	updateAudio(dt);
	updateColors(dt, now);
	const auto wasLoop = _loop;
	const auto wasPosition = _position;
	updateMotion(dt);
	// How fast the loop goes decides how many of its frames are skipped:
	// faster music unpacks no more frames a second than slow music.
	if (_loop == wasLoop && dt > 0.) {
		const auto rate = std::abs(_position - wasPosition) / dt;
		_rate += (rate - _rate) * std::min(1., dt * 4.);
	}
	const auto wanted = std::max(_rate / kFramesPerSecond, 1.);
	if (wanted > _step * 1.3 || wanted < _step * 0.6) {
		_step = std::clamp(int(std::ceil(wanted)), 2, 8);
	}
	updateSparks(dt);
	if (!_sparks.empty()) {
		_widget->update();
	}

	const auto beat = std::max(std::exp(-_beatAge * 4.), _wake);
	auto job = MusicVisualWorker::Job();
	if (_leaving) {
		const auto t = Smooth01(_leaving->t);
		job.layers[0] = { _leaving->loop, _leaving->position, 1.f, _leaving->direction, _step };
		job.layers[1] = { _loop, _position, float(t), _direction, _step };
		job.count = 2;
	} else {
		job.layers[0] = { _loop, _position, 1.f, _direction, _step };
		job.count = 1;
	}
	// The picture in the pixels of the screen, as the live one: the edges
	// of the spots, the glints and the ribbons are made per pixel, so they
	// stay sharp (made at half and stretched, it was blurred). The frames
	// are soft masks, read between their pixels; the size is limited to
	// one and a half times theirs for the processor.
	const auto ratio = style::DevicePixelRatio() * kPictureScale;
	auto size = _widget->size() * ratio;
	const auto fit = std::min({ 1., 720. / std::max(size.width(), 1), 792. / std::max(size.height(), 1) });
	size = QSize(
		std::max(int(size.width() * fit), 1),
		std::max(int(size.height() * fit), 1));
	job.size = size;
	job.sx = float(1. + _jx + 0.03 * beat);
	job.sy = float(1. + _jy + 0.03 * beat);
	job.parDx = float(-_parX * 0.03);
	job.parDy = float(-_parY * 0.03);
	job.parRx = float(_parX * 0.024);
	job.parRy = float(_parY * 0.024);
	job.rot = float(_rot);
	job.cr = float(std::cos(_rot));
	job.sr = float(std::sin(_rot));
	const auto la = _time * 0.25;
	job.lightX = float(0.45 * std::cos(la) + _parX * 0.6);
	job.lightY = float(0.55 + 0.25 * std::sin(la) - _parY * 0.6);
	job.ringAge = float(_ringAge);
	job.ringAmp = float(_ringAmp);
	job.sweep = float(Smooth01(_sweep));
	job.gain = float((0.85 + 0.3 * _calmLevel + 0.25 * beat) * (1. - 0.15 * _pauseK));
	job.glow = float(beat);
	job.ribbons = float((0.7 + 0.8 * _value[2] + 0.6 * beat + 0.25 * _value[3])
		* (1. - 0.4 * _pauseK));
	job.spec = float(0.15 + 0.5 * beat + 0.15 * _value[2]);
	job.sat = float(1. - 0.3 * _pauseK);
	for (auto i = 0; i != 3; ++i) {
		for (auto j = 0; j != 3; ++j) {
			job.colors[i][j] = float(_colors[i][j]);
			job.old[i][j] = float(_oldColors[i][j]);
		}
	}
	const auto bg = st::windowBg->c;
	job.bg = { float(bg.redF()), float(bg.greenF()), float(bg.blueF()) };
	_worker->request(job);
}

void MusicVisual::updateMotion(float64 dt) {
	const auto beat = std::max(std::exp(-_beatAge * 4.), _wake);

	// 2. The jelly: wider and lower on the beat, back with a spring.
	if (_hit) {
		_jvx += 0.55 + 0.4 * _value[0];
		_jvy -= 0.4 + 0.3 * _value[0];
	}
	const auto want = 0.03 * _slowBass;
	_jvx += (-140. * (_jx - want) - 9. * _jvx) * dt;
	_jx += _jvx * dt;
	_jvy += (-140. * (_jy - want * 0.6) - 9. * _jvy) * dt;
	_jy += _jvy * dt;

	// 3. The ring of the beat.
	if (_hit) {
		_ringAge = 0.;
		_ringAmp = 0.01 + 0.012 * _value[3] + 0.008 * _wake;
	}
	_ringAge += dt;

	// 4. The depth and the turn by the mouse over the card (softly).
	auto mx = 0., my = 0.;
	if (_widget->window()->isActiveWindow()) {
		const auto local = _widget->mapFromGlobal(QCursor::pos());
		const auto w = std::max(_widget->width(), 1);
		const auto h = std::max(_widget->height(), 1);
		const auto rx = (local.x() - w / 2.) / (w * 0.75);
		const auto ry = (local.y() - h / 2.) / (h * 0.75);
		if (std::abs(rx) < 2. && std::abs(ry) < 2.) {
			mx = std::clamp(rx, -1., 1.);
			my = std::clamp(ry, -1., 1.);
		}
	}
	_parX += (mx - _parX) * std::min(1., dt * 3.);
	_parY += (my - _parY) * std::min(1., dt * 3.);
	const auto wantRot = -_parX * 0.45;
	_rotV += ((wantRot - _rot) * 10. - _rotV * 4.5) * dt;
	_rot += _rotV * dt;

	// 1, 9. The loops: back and forth, slowing down to turn at the ends;
	// faster with the music, at most about 3 times on a new song.
	if (!_worker) {
		return; // The live picture has no loops.
	}
	const auto count = _worker->count(_loop);
	if (count < 2) {
		return;
	}
	const auto speed = (0.45 + 1.1 * _calmLevel + 0.5 * beat + 1.5 * _wake)
		* (1. - 0.93 * _pauseK);
	const auto closeToMid = std::abs(_position - kMid) < 25.;
	_rush = std::max(0., _rush - dt * (closeToMid ? 1.2 : 0.25));
	const auto advance = [&](float64 &position, int &direction, int count, float64 k) {
		const auto last = count - 1.;
		const auto edge = std::min(position, last - position) / (count * 0.07);
		const auto ease = 0.12 + 0.88 * Smooth01(edge);
		position += direction * dt * _worker->fps() * k * ease;
		if (position >= last) {
			position = last;
			direction = -1;
		} else if (position <= 0.) {
			position = 0.;
			direction = 1;
		}
	};
	const auto wasDirection = _direction;
	advance(_position, _direction, count, speed * (1. + 2. * Smooth01(_rush)));
	// The other loop comes in at every second turn of this one, where the
	// motion is almost still, melting in over three seconds: no cut.
	if (_direction != wasDirection
		&& !_leaving
		&& _worker->count(1 - _loop) >= 2
		&& (++_turns % 2) == 0) {
		_leaving = Leaving{ _loop, _position, _direction, 0. };
		_loop = 1 - _loop;
		const auto other = _worker->count(_loop);
		_position = (_position < kMid) ? 0. : (other - 1.);
	}
	if (_leaving) {
		_leaving->t += dt / 3.;
		const auto leavingCount = _worker->count(_leaving->loop);
		advance(_leaving->position, _leaving->direction, leavingCount, speed);
		if (_leaving->t >= 1.) {
			_leaving = std::nullopt;
		}
	}
}

void MusicVisual::updateSparks(float64 dt) {
	// 6. Sparks off the ribbons, rare: only clear hits of the highs.
	const auto paused = (_pauseK > 0.5);
	_hiAvg += (_target[2] - _hiAvg) * std::min(1., dt * 3.);
	_sparkWait -= dt;
	if (!paused
		&& _sparkWait <= 0.
		&& _sparks.size() < 8
		&& _target[2] > 0.62
		&& _target[2] > _hiAvg * 1.6) {
		_sparkWait = 0.45;
		const auto count = 1 + ((base::RandomIndex(100) < 35) ? 1 : 0);
		for (auto i = 0; i != count; ++i) {
			const auto a = base::RandomIndex(1000) / 1000. * 2. * 3.14159265358979;
			const auto rr = 0.24 + base::RandomIndex(1000) / 1000. * 0.16;
			const auto &c = _colors[1 + base::RandomIndex(2)];
			_sparks.push_back(Spark{
				.x = 0.5 + std::cos(a) * rr,
				.y = 0.5 + std::sin(a) * rr * 1.1,
				.vx = std::cos(a) * (0.03 + base::RandomIndex(1000) / 1000. * 0.05),
				.vy = std::sin(a) * 0.04 - 0.05,
				.life = 1.,
				.size = 0.8 + base::RandomIndex(1000) / 1000. * 1.2,
				.color = QColor::fromRgbF(
					float(std::min(1., c[0] * 0.5 + 0.5)),
					float(std::min(1., c[1] * 0.5 + 0.5)),
					float(std::min(1., c[2] * 0.5 + 0.5))),
			});
		}
	}
	for (auto &spark : _sparks) {
		spark.life -= dt / 0.7;
		spark.x += spark.vx * dt;
		spark.y += spark.vy * dt;
	}
	_sparks.erase(
		ranges::remove_if(_sparks, [](const Spark &s) { return s.life <= 0.; }),
		end(_sparks));
}

void MusicVisual::updateAudio(float64 dt) {
	using namespace Media::Player;
	const auto state = instance()->getState(AudioMsgId::Type::Song);
	// The remote of another device: nothing plays here, the made-up beat
	// while the host plays.
	const auto castSession = Cast::RemoteSession();
	const auto cast = castSession
		? Cast::Remote(castSession)
		: Cast::RemoteState();
	const auto telegram = !castSession
		&& state.id
		&& !Media::Player::IsStoppedOrStopping(state.state);
	const auto playing = castSession
		? (cast.valid() && cast.playing)
		: telegram
		? Media::Player::ShowPauseIcon(state.state)
		: SystemMusic::Current().playing;

	// A new song: by the file of Telegram or the music of the computer.
	const auto songKey = castSession
		? (cast.valid()
			? (u"cast:"_q
				+ cast.queue[cast.index].performer
				+ QChar('|')
				+ cast.queue[cast.index].title)
			: QString())
		: telegram
		? QString::number(quintptr(state.id.audio()))
		: SystemMusic::Current().valid()
		? SystemMusic::Current().key
		: QString();
	if (songKey != _songKey) {
		if (!_songKey.isEmpty() && !songKey.isEmpty()) {
			newSong();
		}
		_songKey = songKey;
	}

	auto bass = 0., mid = 0., high = 0., level = 0.;
	if (playing && castSession) {
		const auto beat = Cast::SyntheticBeat(crl::now());
		const auto t = _time;
		bass = beat.bass;
		mid = 0.4 + 0.25 * std::sin(t * 1.7) + 0.2 * beat.bass;
		high = 0.3 + 0.2 * std::sin(t * 3.1 + 2.);
		level = beat.level;
	} else if (playing && telegram) {
		const auto bands = AudioLevels::Current();
		for (auto i = 0; i != 3; ++i) bass += bands[i] / 3.;
		for (auto i = 3; i != 8; ++i) mid += bands[i] / 5.;
		for (auto i = 8; i != AudioLevels::kBands; ++i) {
			high += bands[i] / float64(AudioLevels::kBands - 8);
		}
		level = AudioLevels::RawLevel();
	} else if (playing) {
		level = SystemMusic::Level();
		bass = mid = high = level;
	}
	// Normalized by their own recent peak.
	const auto decay = std::pow(0.996, dt * 60.);
	const auto raw = std::array<float64, 4>{ { bass, mid, high, level } };
	auto norm = std::array<float64, 4>();
	for (auto i = 0; i != 4; ++i) {
		_peak[i] = std::max(raw[i], std::max(0.02, _peak[i] * decay));
		norm[i] = playing ? std::clamp(raw[i] / _peak[i], 0., 1.) : 0.;
	}
	// The beat: the bass well above its recent average.
	const auto avgRate = 1. - std::pow(0.92, dt * 60.);
	_bassAvg += (norm[0] - _bassAvg) * avgRate;
	const auto kick = (norm[0] > _bassAvg * 1.35 && norm[0] > 0.5) ? 1. : 0.;

	_target = { { norm[0], norm[1], norm[2], norm[3], kick } };
	for (auto i = 0; i != 5; ++i) {
		const auto up = (_target[i] > _value[i]);
		const auto rate = (i == 4) ? (up ? 40. : 7.) : (up ? 22. : 7.);
		_value[i] += (_target[i] - _value[i]) * std::min(1., dt * rate);
	}
	_slowBass += (_target[0] - _slowBass) * std::min(1., dt * 1.5);
	_calmLevel += (_target[3] - _calmLevel) * std::min(1., dt * 1.2);
	_beatAge += dt;
	_hit = false;
	if (_kickArmed && _target[4] > 0.6 && _beatAge > 0.18) {
		_beatAge = 0.;
		_kickArmed = false;
		_hit = true;
	}
	if (_target[4] < 0.35) {
		_kickArmed = true;
	}

	// 7. A pause: almost still and paler; a wake-up burst on play.
	const auto paused = !playing;
	_pauseK += ((paused ? 1. : 0.) - _pauseK)
		* std::min(1., dt * (paused ? 1.2 : 4.));
	if (_wasPaused && !paused) {
		_wake = 1.;
		_hit = true;
	}
	_wasPaused = paused;
	_wake = std::max(0., _wake - dt * 1.4);
	_playing = playing;
	_time += dt;
}

void MusicVisual::updateColors(float64 dt, crl::time now) {
	if (now >= _coverCheckAt) {
		_coverCheckAt = now + kCoverCheck;
		using namespace Media::Player;
		const auto state = instance()->getState(AudioMsgId::Type::Song);
		auto cover = QImage();
		if (const auto session = Cast::RemoteSession()) {
			// The remote: the colors of the host's song.
			cover = Cast::RemoteCover(session);
		} else if (state.id
			&& !Media::Player::IsStoppedOrStopping(state.state)) {
			if (const auto document = state.id.audio()) {
				cover = MusicCovers::Get(document, state.id.contextId());
			}
		}
		if (cover.isNull() && SystemMusic::Current().valid()) {
			cover = SystemMusic::Current().cover;
		}
		if (cover.isNull() && _fallbackCover) {
			cover = _fallbackCover();
		}
		const auto key = cover.isNull() ? qint64(-1) : cover.cacheKey();
		if (key != _coverCacheKey) {
			_coverCacheKey = key;
			const auto dominant = Dominant(cover);
			auto palette = std::array<Rgb, 5>();
			for (auto i = 0; i != 5; ++i) {
				palette[i] = {
					float64(dominant[i].redF()),
					float64(dominant[i].greenF()),
					float64(dominant[i].blueF()) };
			}
			newPalette(palette, now - _songChangedAt < 4000);
		}
	}
	// 8. The colors: to the cover softly, flowing in as a wave, and a
	// little shimmer (more with the highs).
	_sweep = std::min(1., _sweep + dt / 2.2);
	const auto ease = std::min(1., dt * 2.2);
	for (auto i = 0; i != 5; ++i) {
		const auto lean = 0.5 + 0.5 * std::sin(_time * 0.35 + i * 1.257)
			* (0.6 + 0.8 * _value[2]);
		const auto &own = _palette[i];
		const auto &next = _palette[(i + 1) % 5];
		for (auto j = 0; j != 3; ++j) {
			const auto want = own[j] + (next[j] - own[j]) * 0.3 * lean;
			_colors[i][j] += (want - _colors[i][j]) * ease;
		}
	}
}

} // namespace Window
