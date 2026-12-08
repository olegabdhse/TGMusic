/*
TG Check: the frames of the screen (see the header).
*/
#include "window/window_vsync.h"

#include "base/debug_log.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif // Q_OS_WIN

namespace Window::Vsync {
namespace {

struct State {
	std::vector<Animation*> active;
	bool delivering = false;
	float64 frameTime = 0.;
	float64 lastMeasured = 0.;
	float64 period = 1000. / 60.;

	std::mutex mutex;
	std::condition_variable wake;
	bool wanted = false;
	std::atomic<bool> pending = false;
	bool started = false;

	// The watch of the main thread (the test builds): where it was when it
	// did not come to a frame of the screen in time.
	std::atomic<float64> postedAt = 0.;
#ifdef Q_OS_WIN
	HANDLE mainThread = nullptr;
#endif // Q_OS_WIN
	float64 statsSince = 0.;
	float64 lastDelivered = 0.;
	int statsFrames = 0;
	int statsLate = 0;
	float64 statsWorstGap = 0.;
	float64 statsWorstTick = 0.;
};

State &Instance() {
	static auto result = State();
	return result;
}

// Milliseconds on the clock of crl::now(), with the fractions.
[[nodiscard]] float64 PreciseNow() {
#ifdef Q_OS_WIN
	static const auto frequency = [] {
		auto value = LARGE_INTEGER();
		QueryPerformanceFrequency(&value);
		return float64(value.QuadPart);
	}();
	static const auto offset = [] {
		auto value = LARGE_INTEGER();
		QueryPerformanceCounter(&value);
		return float64(crl::now()) - value.QuadPart * 1000. / frequency;
	}();
	auto value = LARGE_INTEGER();
	QueryPerformanceCounter(&value);
	return value.QuadPart * 1000. / frequency + offset;
#else // Q_OS_WIN
	return float64(crl::now());
#endif // Q_OS_WIN
}

// Waits for the next frame of the screen; false when it can not.
bool WaitFrame() {
#ifdef Q_OS_WIN
	using Method = HRESULT(WINAPI*)();
	static const auto flush = [] {
		const auto dll = LoadLibraryW(L"dwmapi.dll");
		return dll
			? reinterpret_cast<Method>(GetProcAddress(dll, "DwmFlush"))
			: Method(nullptr);
	}();
	return flush && SUCCEEDED(flush());
#else // Q_OS_WIN
	return false;
#endif // Q_OS_WIN
}

void Deliver(float64 measured) {
	auto &state = Instance();
	if (state.active.empty()) {
		return;
	}
	// Evenly spaced: the time of a frame goes on by the period of the
	// screen, the measured moment (late by the waking of the threads) only
	// keeps it from drifting.
	if (state.lastMeasured > 0.) {
		const auto delta = measured - state.lastMeasured;
		if (delta > state.period * 0.6 && delta < state.period * 1.4) {
			state.period = state.period * 0.95 + delta * 0.05;
		}
	}
	state.lastMeasured = measured;
	if (state.frameTime <= 0.
		|| std::abs(measured - state.frameTime) > state.period * 3.) {
		state.frameTime = measured;
	} else {
		const auto frames = std::max(
			1.,
			std::round((measured - state.frameTime) / state.period));
		state.frameTime += frames * state.period;
		if (std::abs(state.frameTime - measured) > state.period * 0.5) {
			state.frameTime = measured;
		}
	}
	state.delivering = true;
	const auto started = PreciseNow();
	const auto list = state.active;
	for (const auto animation : list) {
		if (ranges::find(state.active, animation) != end(state.active)) {
			animation->tick();
		}
	}
	state.delivering = false;

	// How the frames went, every ten seconds.
	const auto finished = PreciseNow();
	if (state.lastDelivered > 0.) {
		const auto gap = started - state.lastDelivered;
		if (gap < 500.) {
			++state.statsFrames;
			if (gap > state.period * 1.6) {
				++state.statsLate;
			}
			state.statsWorstGap = std::max(state.statsWorstGap, gap);
		}
	}
	state.lastDelivered = started;
	state.statsWorstTick = std::max(state.statsWorstTick, finished - started);
	if (state.statsSince <= 0.) {
		state.statsSince = finished;
	} else if (finished - state.statsSince > 10000.) {
		auto memory = qint64(0);
#ifdef Q_OS_WIN
		auto counters = PROCESS_MEMORY_COUNTERS_EX();
		if (K32GetProcessMemoryInfo(
				GetCurrentProcess(),
				reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
				sizeof(counters))) {
			memory = qint64(counters.PrivateUsage) / (1024 * 1024);
		}
#endif // Q_OS_WIN
		LOG(("TG Check frames: %1 in 10 s, %2 late, the worst gap %3 ms, "
			"the longest tick %4 ms, the screen %5 ms, memory %6 MB"
			).arg(state.statsFrames
			).arg(state.statsLate
			).arg(state.statsWorstGap, 0, 'f', 1
			).arg(state.statsWorstTick, 0, 'f', 1
			).arg(state.period, 0, 'f', 2
			).arg(memory));
		state.statsSince = finished;
		state.statsFrames = state.statsLate = 0;
		state.statsWorstGap = state.statsWorstTick = 0.;
	}
}

#ifdef Q_OS_WIN
// The main thread did not take the frame for long: where is it? Stopped
// for a moment, its registers and a copy of its stack taken, let go; the
// return addresses into the exe found in the copy (written as offsets in
// the exe, read with its .pdb afterwards).
void SampleMain(float64 late) {
	auto &state = Instance();
	if (!state.mainThread) {
		return;
	}
	const auto exe = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
	const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
	const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(exe + dos->e_lfanew);
	const auto from = quint64(exe);
	const auto till = from + nt->OptionalHeader.SizeOfImage;

	constexpr auto kCopy = 96 * 1024;
	static auto copy = std::vector<char>(kCopy);
	auto context = CONTEXT();
	context.ContextFlags = CONTEXT_FULL;
	auto copied = SIZE_T(0);
	if (SuspendThread(state.mainThread) == DWORD(-1)) {
		return;
	}
	const auto got = GetThreadContext(state.mainThread, &context);
	if (got) {
		// Up to the end of the stack's committed memory, no further.
		auto info = MEMORY_BASIC_INFORMATION();
		if (VirtualQuery(
				reinterpret_cast<void*>(context.Rsp),
				&info,
				sizeof(info))) {
			const auto end = quint64(info.BaseAddress) + info.RegionSize;
			const auto size = std::min(quint64(kCopy), end - context.Rsp);
			memcpy(copy.data(), reinterpret_cast<void*>(context.Rsp), size);
			copied = SIZE_T(size);
		}
	}
	ResumeThread(state.mainThread);
	if (!got) {
		return;
	}
	const auto offset = [&](quint64 address) {
		return (address >= from && address < till)
			? (u"+"_q + QString::number(address - from, 16))
			: (u"@"_q + QString::number(address, 16));
	};
	auto list = QStringList();
	for (auto i = SIZE_T(0); i + 8 <= copied && list.size() < 48; i += 8) {
		auto value = quint64();
		memcpy(&value, copy.data() + i, 8);
		if (value >= from && value < till) {
			const auto text = offset(value);
			if (!list.contains(text)) {
				list.push_back(text);
			}
		}
	}
	LOG(("TG Check stall: the main thread is late %1 ms, at %2; stack: %3"
		).arg(late, 0, 'f', 0
		).arg(offset(context.Rip)
		).arg(list.join(' ')));
}
#endif // Q_OS_WIN

void Run() {
	auto &state = Instance();
	while (true) {
		{
			std::unique_lock lock(state.mutex);
			state.wake.wait(lock, [&] { return state.wanted; });
		}
		// The frames of the screen by DwmFlush; on some computers it comes
		// back at once (the thread spun, a core busy, all lagged) or late and
		// unevenly (screens of different rates, G-Sync): then an even timer
		// of 60 frames a second for the rest of the run.
		static auto useTimer = false;
		static auto timerNext = 0.;
		static auto checkFrom = 0.;
		static auto checkFrames = 0;
		static auto checkFast = 0;
		static auto checkSlow = 0;
		if (!useTimer) {
			const auto before = PreciseNow();
			const auto ok = WaitFrame();
			const auto took = PreciseNow() - before;
			if (!ok) {
				useTimer = true;
				LOG(("TG Check frames: no DwmFlush, an even timer instead."));
			} else {
				if (!checkFrom) {
					checkFrom = before;
				}
				++checkFrames;
				if (took < 3.) {
					++checkFast;
				} else if (took > 25.) {
					++checkSlow;
				}
				if (checkFrames >= 120) {
					// Mostly too fast or too slow: the timer.
					if (checkFast > 90 || checkSlow > 60) {
						useTimer = true;
						LOG(("TG Check frames: DwmFlush %1 (%2 fast, %3 slow of "
							"%4), an even timer instead."
							).arg(checkFast > 90 ? u"does not wait"_q : u"is late"_q
							).arg(checkFast
							).arg(checkSlow
							).arg(checkFrames));
					}
					checkFrom = 0.;
					checkFrames = checkFast = checkSlow = 0;
				}
			}
		}
		if (useTimer) {
#ifdef Q_OS_WIN
			// The sleeps of Windows are 15.6 ms steps by default: 1 ms.
			static const auto precise = [] {
				using Method = UINT(WINAPI*)(UINT);
				const auto dll = LoadLibraryW(L"winmm.dll");
				const auto method = dll
					? reinterpret_cast<Method>(GetProcAddress(dll, "timeBeginPeriod"))
					: Method(nullptr);
				if (method) {
					method(1);
				}
				return true;
			}();
			(void)precise;
#endif // Q_OS_WIN
			constexpr auto kStep = 1000. / 60.;
			const auto now = PreciseNow();
			if (timerNext <= 0. || timerNext < now - kStep * 2) {
				timerNext = now + kStep;
			}
			const auto wait = timerNext - now;
			if (wait > 0.) {
				std::this_thread::sleep_for(
					std::chrono::microseconds(int64(wait * 1000.)));
			}
			timerNext += kStep;
		}
		const auto measured = PreciseNow();
		// A fast screen (144 Hz): every second frame, evenly. The waves at
		// 144 repaints a second kept the main thread busy all the time, at
		// 72 they look the same.
		static auto lastWake = 0.;
		static auto screenPeriod = 0.;
		static auto skipThis = false;
		if (lastWake > 0.) {
			const auto delta = measured - lastWake;
			if (delta > 2. && delta < 50.) {
				screenPeriod = (screenPeriod > 0.)
					? (screenPeriod * 0.9 + delta * 0.1)
					: delta;
			}
		}
		lastWake = measured;
		if (screenPeriod > 0. && screenPeriod < 10.) {
			skipThis = !skipThis;
			if (skipThis) {
				continue;
			}
		}
		if (!state.pending.exchange(true)) {
			state.postedAt = measured;
			crl::on_main([=] {
				Instance().pending = false;
				Deliver(measured);
			});
		} else {
#ifdef Q_OS_WIN
			// Still not taken: a stall of the main thread. Looked at once
			// past 30 ms and once more past 120 ms.
			static auto sampledFor = 0.;
			static auto sampledTimes = 0;
			const auto posted = state.postedAt.load();
			const auto late = measured - posted;
			if (sampledFor != posted) {
				sampledFor = posted;
				sampledTimes = 0;
			}
			if ((late > 30. && sampledTimes == 0)
				|| (late > 120. && sampledTimes == 1)) {
				++sampledTimes;
				SampleMain(late);
			}
#endif // Q_OS_WIN
		}
	}
}

void Want(bool wanted) {
	auto &state = Instance();
	{
		std::lock_guard lock(state.mutex);
		if (state.wanted == wanted) {
			return;
		}
		state.wanted = wanted;
	}
	if (wanted) {
#ifdef Q_OS_WIN
		if (!state.mainThread) {
			DuplicateHandle(
				GetCurrentProcess(),
				GetCurrentThread(),
				GetCurrentProcess(),
				&state.mainThread,
				THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
				FALSE,
				0);
		}
#endif // Q_OS_WIN
		state.frameTime = 0.;
		state.lastMeasured = 0.;
		if (!state.started) {
			state.started = true;
			std::thread(Run).detach();
		}
		state.wake.notify_all();
	}
}

} // namespace

float64 FrameTime() {
	const auto &state = Instance();
	return (!state.active.empty() && state.frameTime > 0.)
		? state.frameTime
		: float64(crl::now());
}

Animation::Animation(Fn<void()> callback) : _callback(std::move(callback)) {
}

Animation::~Animation() {
	stop();
}

void Animation::init(Fn<void()> callback) {
	_callback = std::move(callback);
}

void Animation::start() {
	if (_animating) {
		return;
	}
	_animating = true;
	auto &state = Instance();
	state.active.push_back(this);
	Want(true);
}

void Animation::stop() {
	if (!_animating) {
		return;
	}
	_animating = false;
	auto &state = Instance();
	state.active.erase(
		ranges::remove(state.active, this),
		end(state.active));
	if (state.active.empty()) {
		Want(false);
	}
}

bool Animation::animating() const {
	return _animating;
}

void Animation::tick() {
	if (_animating && _callback) {
		_callback();
	}
}

} // namespace Window::Vsync
