/*
TG Check: the speed and the smoothness of the scrolling, see
window_scroll_speed.h.
*/
#include "window/window_scroll_speed.h"

#include "settings.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QCursor>
#include <QtGui/QWheelEvent>
#include <QtGui/QWindow>
#include <QtWidgets/QApplication>
#include <qpa/qwindowsysteminterface.h>

#include <deque>

namespace Window::ScrollSpeed {
namespace {

[[nodiscard]] QString File() {
	return cWorkingDir() + u"tdata/tgcheck_controls.ini"_q;
}

int &Current() {
	static auto result = [] {
		const auto value = QSettings(File(), QSettings::IniFormat).value(
			u"scroll_speed"_q,
			100).toInt();
		return std::clamp(value, kMin, kMax);
	}();
	return result;
}

int &Smooth() {
	static auto result = [] {
		const auto value = QSettings(File(), QSettings::IniFormat).value(
			u"scroll_smooth"_q,
			0).toInt();
		return std::clamp(value, 0, 100);
	}();
	return result;
}

[[nodiscard]] QPoint Scaled(QPoint delta, float64 ratio) {
	// Never to zero: a slow step still moves.
	const auto one = [&](int value) {
		if (!value) {
			return 0;
		}
		const auto result = int(std::round(value * ratio));
		return result ? result : (value > 0 ? 1 : -1);
	};
	return { one(delta.x()), one(delta.y()) };
}

// Qt keeps the steps of the event protected: changed in place, the event
// goes on its usual way (a copy sent again does not reach the parents, the
// scroll areas, in Qt 6: the wheel did not scroll at all).
class WheelAccess final : public QWheelEvent {
public:
	static void Set(not_null<QWheelEvent*> e, QPoint pixel, QPoint angle) {
		const auto raw = static_cast<WheelAccess*>(e.get());
		raw->m_pixelDelta = pixel;
		raw->m_angleDelta = angle;
	}
};

// The speed: each wheel event of the system gets its steps scaled once.
// The smoothness: a step of a mouse wheel does not jump at once, it is
// given to the window again as small system wheel events that fade out,
// so every scroll of the app (lists, chats, settings, the music) moves
// smoothly without knowing about it.
class Filter final : public QObject {
public:
	explicit Filter(QObject *parent) : QObject(parent) {
		_timer.setTimerType(Qt::PreciseTimer);
		_timer.setInterval(kTick);
		connect(&_timer, &QTimer::timeout, this, [=] { tick(); });
		_clock.start();
	}

	bool eventFilter(QObject *object, QEvent *e) override {
		if (e->type() != QEvent::Wheel || !e->spontaneous()) {
			return false;
		}
		const auto wheel = static_cast<QWheelEvent*>(e);
		if (object->isWindowType()) {
			return windowWheel(static_cast<QWindow*>(object), wheel);
		} else if (object->isWidgetType()) {
			widgetWheel(wheel);
		}
		return false;
	}

private:
	static constexpr auto kTick = 8;

	struct Sent {
		ulong time = 0;
		QPoint angle;
	};

	// The first stop of a wheel event from the system: the window.
	bool windowWheel(not_null<QWindow*> window, not_null<QWheelEvent*> e) {
		// Ours, sent by the smooth steps: goes on as it is.
		const auto i = std::find_if(begin(_sent), end(_sent), [&](
				const Sent &sent) {
			return (sent.time == e->timestamp())
				&& (sent.angle == e->angleDelta());
		});
		if (i != end(_sent)) {
			_sent.erase(begin(_sent), i + 1);
			remember(e);
			return false;
		}
		// Only the steps of a mouse wheel: a touchpad (pixel steps,
		// phases) is smooth by itself; Ctrl + wheel zooms as it was.
		const auto mouse = e->pixelDelta().isNull()
			&& (e->phase() == Qt::NoScrollPhase)
			&& (e->source() == Qt::MouseEventNotSynthesized)
			&& !(e->modifiers() & Qt::ControlModifier);
		if (!Smooth() || !mouse) {
			return false;
		}
		const auto angle = Scaled(e->angleDelta(), Current() / 100.);
		if (_window != window.get()
			|| (angle.x() * _pending.x() < 0)
			|| (angle.y() * _pending.y() < 0)) {
			// Another window or the other way: the rest is dropped.
			_pending = QPointF();
		}
		_window = window.get();
		_modifiers = e->modifiers();
		_pending += QPointF(angle);
		if (!_timer.isActive()) {
			_timer.start();
			tick();
		}
		e->accept();
		return true;
	}

	// The same event at each widget it goes through.
	void widgetWheel(not_null<QWheelEvent*> e) {
		// Already scaled: the copies for the parents, the smooth steps.
		const auto same = (e->timestamp() == _lastTime)
			&& (e->angleDelta() == _lastAngle)
			&& (e->pixelDelta() == _lastPixel);
		if (same
			|| Current() == 100
			|| (e->modifiers() & Qt::ControlModifier)) {
			return;
		}
		const auto ratio = Current() / 100.;
		WheelAccess::Set(
			e,
			Scaled(e->pixelDelta(), ratio),
			Scaled(e->angleDelta(), ratio));
		remember(e);
	}

	void remember(not_null<QWheelEvent*> e) {
		_lastTime = e->timestamp();
		_lastAngle = e->angleDelta();
		_lastPixel = e->pixelDelta();
	}

	void tick() {
		const auto window = _window.data();
		if (!window || !window->isVisible()) {
			stop();
			return;
		}
		// The part given now: the more smooth, the less of the rest.
		const auto part = 1. - 0.9 * (Smooth() / 100.);
		const auto take = [&](float64 rest) {
			if (std::abs(rest) < 1.) {
				return 0;
			}
			const auto value = int(std::round(rest * part));
			return value ? value : (rest > 0 ? 1 : -1);
		};
		const auto angle = QPoint(take(_pending.x()), take(_pending.y()));
		if (angle.isNull()) {
			stop();
			return;
		}
		_pending -= QPointF(angle);
		const auto global = QPointF(QCursor::pos());
		const auto local = window->mapFromGlobal(global);
		// A time of its own for each step: ours are known by it.
		_time = std::max(_time + 1, ulong(_clock.elapsed()));
		_sent.push_back({ _time, angle });
		if (_sent.size() > 64) {
			_sent.pop_front();
		}
		QWindowSystemInterface::handleWheelEvent(
			window,
			_time,
			local,
			global,
			QPoint(),
			angle,
			_modifiers);
	}

	void stop() {
		_timer.stop();
		_pending = QPointF();
	}

	QTimer _timer;
	QElapsedTimer _clock;
	QPointer<QWindow> _window;
	Qt::KeyboardModifiers _modifiers;
	QPointF _pending;
	ulong _time = 0;
	std::deque<Sent> _sent;

	quint64 _lastTime = 0;
	QPoint _lastAngle;
	QPoint _lastPixel;

};

} // namespace

int Value() {
	return Current();
}

void SetValue(int percent) {
	Current() = std::clamp(percent, kMin, kMax);
	auto settings = QSettings(File(), QSettings::IniFormat);
	settings.setValue(u"scroll_speed"_q, Current());
}

int Smoothness() {
	return Smooth();
}

void SetSmoothness(int percent) {
	Smooth() = std::clamp(percent, 0, 100);
	auto settings = QSettings(File(), QSettings::IniFormat);
	settings.setValue(u"scroll_smooth"_q, Smooth());
}

void Install() {
	static auto installed = false;
	if (installed) {
		return;
	}
	installed = true;
	qApp->installEventFilter(new Filter(qApp));
}

} // namespace Window::ScrollSpeed
