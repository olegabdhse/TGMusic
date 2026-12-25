/*
TG Check: the settings drawer, see window_settings_drawer.h.
*/
#include "window/window_settings_drawer.h"
#include "base/unique_qptr.h"

#include "window/window_session_controller.h"
#include "window/section_widget.h"
#include "window/window_sections_rail.h"
#include "window/section_memento.h"
#include "info/info_memento.h"
#include "info/info_wrap_widget.h"
#include "info/info_controller.h"
#include "info/info_content_widget.h"
#include "settings/settings_common.h"
#include "settings/sections/settings_main.h"
#include "info/settings/info_settings_widget.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "data/data_user.h"
#include "ui/rp_widget.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/effects/animations.h"
#include "base/event_filter.h"
#include "styles/style_basic.h"
#include "styles/style_window.h"
#include "styles/style_dialogs.h"

#include <QtGui/QKeyEvent>

namespace Window {
namespace {

constexpr auto kDuration = crl::time(220);

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

int &PushWidth() {
	static auto result = 0;
	return result;
}

// Where the settings were left (the subsection and its scroll): the gear
// opens them there again, not at the top as Telegram does.
std::shared_ptr<SectionMemento> &Saved() {
	static auto result = std::shared_ptr<SectionMemento>();
	return result;
}

[[nodiscard]] rpl::variable<bool> &DrawerShown() {
	static auto result = rpl::variable<bool>(false);
	return result;
}

// A settings memento: Info with the settings key.
[[nodiscard]] bool IsSettings(const std::shared_ptr<SectionMemento> &memento) {
	const auto info = dynamic_cast<Info::Memento*>(memento.get());
	return info
		&& (info->stackSize() > 0)
		&& (info->content()->settingsSelf() != nullptr);
}

class SettingsDrawer final : public Ui::RpWidget {
public:
	SettingsDrawer(
		not_null<QWidget*> parent,
		not_null<SessionController*> controller,
		const std::shared_ptr<SectionMemento> &memento)
	: RpWidget(parent)
	, _controller(controller) {
		setObjectName(u"tgcheck_settings_drawer"_q);
		const auto info = static_cast<Info::Memento*>(memento.get());
		// The card slides inside a clip of its visible part; the widget
		// itself takes the whole place at once, painted as the rail's
		// background (no black under it, the chats move only once).
		_clip = Ui::CreateChild<Ui::RpWidget>(this);
		_clip->show();
		_wrap.create(_clip, controller, Info::Wrap::Narrow, info);
		_wrap->show();
		// Not over the chats: they move aside while it slides out. It lives
		// in the body of the window: it goes with the account's controller.
		controller->lifetime().add([] {
			Saved() = nullptr;
		});
		// Another account: the new chats were placed while the drawer still
		// pushed them aside, they take the place again once it is gone.
		const auto window = controller->widget();
		controller->lifetime().add(crl::guard(this, [=] {
			PushWidth() = 0;
			DrawerShown() = false;
			delete this;
			crl::on_main(window.get(), [=] {
				window->updateControlsGeometry();
			});
		}));
		// Escape closes, as in the TG Check app.
		base::install_event_filter(this, parent->window(), [=](
				not_null<QEvent*> e) {
			if (e->type() == QEvent::KeyPress
				&& static_cast<QKeyEvent*>(e.get())->key() == Qt::Key_Escape
				&& !_hiding
				&& isVisible()) {
				// Back inside the settings, then closed.
				if (!_wrap->showBackFromStackInternal(SectionShow())) {
					close();
				}
				return base::EventFilterResult::Cancel;
			}
			return base::EventFilterResult::Continue;
		});
		base::install_event_filter(this, parent, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Resize) {
				if (_slide) {
					_shown.stop();
					finishSliding();
				}
				if (!_hiding) {
					place();
				}
			}
			return base::EventFilterResult::Continue;
		});
		_wide = grabContent();
		show();
		place();
		_narrow = grabContent();
		DrawerShown() = true;
		// It slides as a picture: the live settings (a scroll with many
		// widgets) moved and repainted each frame stalled a frame or two.
		startSliding(0., 1.);
	}

	bool showInternal(
			not_null<SectionMemento*> memento,
			const SectionShow &params) {
		if (_hiding) {
			return false;
		}
		return _wrap->showInternal(memento, params);
	}

	void close() {
		if (_hiding) {
			return;
		}
		_hiding = true;
		DrawerShown() = false;
		Saved() = _wrap->createMemento();
		const auto from = _shown.value(1.);
		if (_slide) {
			// Closed on its way out: the same pictures go back.
			setPush(0);
		} else {
			_narrow = grabContent();
			setPush(0);
			_wide = grabContent();
		}
		startSliding(from, 0.);
	}

	[[nodiscard]] bool hiding() const {
		return _hiding;
	}

private:
	// The chats (or the page shown) as a picture, in one of the two widths.
	struct Content {
		QPixmap image;
		int fixed = 0; // The cards at the right that do not move.
	};

	[[nodiscard]] Content grabContent() const {
		const auto main = _controller->content();
		if (main->isHidden() || main->size().isEmpty()) {
			return {};
		}
		auto result = Content();
		result.image = Ui::GrabWidget(
			main.get(),
			QRect(QPoint(), main->size()),
			RailOuterColor());
		const auto find = [&](const QString &name) {
			const auto widget = main->findChild<QWidget*>(
				name,
				Qt::FindDirectChildrenOnly);
			return (widget && !widget->isHidden()) ? widget : nullptr;
		};
		if (find(u"tgcheck_music_page"_q)
			|| find(u"tgcheck_profile_page"_q)) {
			return result;
		}
		auto edge = main->width();
		for (const auto &name : {
				u"tgcheck_music_side"_q,
				u"tgcheck_card_mask_third"_q }) {
			const auto widget = find(name);
			if (widget
				&& widget->x() < edge
				&& widget->x() + widget->width() + Px(24) >= edge) {
				edge = widget->x();
			}
		}
		result.fixed = main->width() - edge;
		return result;
	}

	void setPush(int push) {
		if (PushWidth() != push) {
			PushWidth() = push;
			_controller->widget()->updateControlsGeometry();
		}
	}

	// The chats are laid out once, under the pictures, and never while they
	// move: each frame is only two pictures drawn, on any computer. They go
	// with the edge of the settings and melt into their new width.
	void startSliding(float64 from, float64 to) {
		const auto full = _clip->size();
		if (_cache.isNull() && !full.isEmpty()) {
			_cache = Ui::GrabWidget(_wrap.data(), QRect(QPoint(), full));
		}
		_clip->hide();
		if (!_slide) {
			const auto left = x() + join();
			_slide = base::make_unique_q<Ui::RpWidget>(parentWidget());
			_slide->setAttribute(Qt::WA_OpaquePaintEvent);
			_slide->setGeometry(
				left,
				0,
				std::max(parentWidget()->width() - left, 1),
				parentWidget()->height());
			_slide->paintRequest() | rpl::on_next([=] {
				auto p = QPainter(_slide.get());
				paintSlide(p);
			}, _slide->lifetime());
			_slide->show();
		}
		_slide->raise();
		// From now: the grab itself may take a frame, it is not counted.
		_shown.stop();
		_shown.start([=] {
			if (_slide) {
				_slide->update();
			}
			if (!_shown.animating()) {
				finishSliding();
			}
		}, from, to, kDuration, anim::easeOutCirc);
		update();
	}

	void paintSlide(QPainter &p) {
		const auto shown = std::clamp(_shown.value(_hiding ? 0. : 1.), 0., 1.);
		const auto full = _clip->width();
		const auto shift = int(std::round(full * shown));
		const auto w = _slide->width();
		const auto h = _slide->height();
		const auto &wide = _wide.image;
		const auto &narrow = _narrow.image;
		const auto fixed = (_wide.fixed == _narrow.fixed) ? _wide.fixed : 0;
		if (wide.isNull() || narrow.isNull()) {
			p.fillRect(0, 0, w, h, RailOuterColor());
		} else {
			p.fillRect(0, 0, shift, h, RailOuterColor());
			p.setClipRect(shift, 0, std::max(w - fixed - shift, 0), h);
			if (shown < 1.) {
				p.drawPixmap(shift, 0, wide);
			}
			if (shown > 0.) {
				p.setOpacity(shown);
				p.drawPixmap(shift, 0, narrow);
				p.setOpacity(1.);
			}
			if (fixed > 0) {
				p.setClipRect(w - fixed, 0, fixed, h);
				p.drawPixmap(full, 0, narrow);
			}
			p.setClipping(false);
		}
		if (shift > 0 && !_cache.isNull()) {
			auto hq = PainterHighQualityEnabler(p);
			const auto r = QRectF(0, vertical(), shift, _clip->height());
			p.setClipPath(CardPath(r, std::min(Px(14) * 1., shift / 2.)));
			p.drawPixmap(shift - full, vertical(), _cache);
		}
	}

	void finishSliding() {
		_cache = QPixmap();
		_wide = _narrow = Content();
		if (_hiding) {
			hide();
			_slide = nullptr;
			setPush(0);
			crl::on_main(this, [=] {
				delete this;
			});
			return;
		}
		_clip->show();
		_slide = nullptr;
		update();
	}

	[[nodiscard]] int join() const {
		return Px(14);
	}

	[[nodiscard]] int vertical() const {
		return Px(14);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto join = this->join();
		const auto vertical = this->vertical();
		const auto radius = Px(14) * 1.;
		const auto card = RailCardColor();
		// Around the card: the rail's background. The strip over the rail
		// is not painted (masked out): its buttons stay as they are.
		if (!_slide) {
			p.fillRect(QRect(join, 0, width() - join, height()), RailOuterColor());
		}
		// The join: only the rounded corners of the rail card are filled,
		// in the same frame as the card itself slides out.
		if (!_hiding || _slide) {
			const auto bottom = height() - vertical;
			auto corners = QPainterPath();
			corners.addRect(QRectF(0, vertical, join, radius));
			corners.addRect(QRectF(0, bottom - radius, join, radius));
			auto round = QPainterPath();
			round.addRoundedRect(
				QRectF(-2 * radius, vertical, 2 * radius, bottom - vertical),
				radius,
				radius);
			p.setPen(Qt::NoPen);
			p.setBrush(card);
			p.drawPath(corners.subtracted(round));
		}
	}

	[[nodiscard]] static QPainterPath CardPath(QRectF r, float64 radius) {
		auto path = QPainterPath();
		path.moveTo(r.topLeft());
		path.lineTo(r.right() - radius, r.top());
		path.quadTo(r.topRight(), QPointF(r.right(), r.top() + radius));
		path.lineTo(r.right(), r.bottom() - radius);
		path.quadTo(r.bottomRight(), QPointF(r.right() - radius, r.bottom()));
		path.lineTo(r.bottomLeft());
		path.closeSubpath();
		return path;
	}

	void place() {
		const auto parent = parentWidget();
		// The continuation of the rail card: the same margins at the top
		// and the bottom, flush with the rail, rounded at the right.
		const auto rail = st::windowFiltersWidth;
		const auto full = std::min(Px(380), std::max(parent->width() - rail, 1));
		const auto vertical = this->vertical();
		const auto height = std::max(parent->height() - 2 * vertical, 1);
		const auto join = this->join();
		const auto size = QSize(full, height);
		const auto changed = (_clip->size() != size)
			|| (this->height() != parent->height());
		setGeometry(rail - join, 0, full + join, parent->height());
		_clip->setGeometry(join, vertical, full, height);
		_wrap->setGeometry(0, 0, full, height);
		// The chats move aside at once when it opens, back when it is gone.
		setPush(_hiding ? 0 : full);
		if (changed) {
			_clip->setMask(QRegion(
				CardPath(QRectF(_clip->rect()), Px(14) * 1.)
					.toFillPolygon().toPolygon()));
			// Over the rail only the corners: the clicks there go to its
			// buttons, the right part of them is not covered.
			auto mask = QRegion(rect());
			mask -= QRegion(
				0,
				vertical + join,
				join,
				std::max(this->height() - 2 * (vertical + join), 0));
			setMask(mask);
		}
		raise();
	}

	const not_null<SessionController*> _controller;
	Ui::RpWidget *_clip = nullptr;
	object_ptr<Info::WrapWidget> _wrap = { nullptr };
	Ui::Animations::Simple _shown;
	QPixmap _cache;
	Content _wide;
	Content _narrow;
	// Over the body while it slides: the settings and the chats moving.
	base::unique_qptr<Ui::RpWidget> _slide;
	bool _hiding = false;

};

[[nodiscard]] SettingsDrawer *FindDrawer(
		not_null<SessionController*> controller) {
	const auto body = controller->widget()->bodyWidget();
	if (!body) {
		return nullptr;
	}
	const auto result = static_cast<SettingsDrawer*>(
		body->findChild<QWidget*>(
			u"tgcheck_settings_drawer"_q,
			Qt::FindDirectChildrenOnly));
	return (result && !result->hiding()) ? result : nullptr;
}

// A subsection opened from outside the settings (the profile info from the
// profile page): the main settings go under it, its back arrow leads there.
[[nodiscard]] std::shared_ptr<SectionMemento> WithMainBelow(
		const std::shared_ptr<SectionMemento> &memento) {
	const auto info = std::dynamic_pointer_cast<Info::Memento>(memento);
	if (!info || !info->stackSize()) {
		return memento;
	}
	const auto top = dynamic_cast<Info::Settings::Memento*>(info->content().get());
	if (!top || top->type() == ::Settings::MainId()) {
		return memento;
	}
	auto stack = info->takeStack();
	const auto first = dynamic_cast<Info::Settings::Memento*>(stack.front().get());
	if (first && first->type() != ::Settings::MainId()) {
		stack.insert(
			begin(stack),
			std::make_shared<Info::Settings::Memento>(
				first->self(),
				::Settings::MainId()));
	}
	return std::make_shared<Info::Memento>(std::move(stack));
}

} // namespace

bool ShowSettingsInDrawer(
		not_null<SessionController*> controller,
		const std::shared_ptr<SectionMemento> &memento,
		const SectionShow &params) {
	if (!memento || !IsSettings(memento)) {
		return false;
	} else if (!controller->isPrimary()
		|| !controller->widget()->sessionContent()) {
		return false;
	}
	// An open drawer takes its subsections even when the chats it moved
	// aside went into one column.
	if (const auto drawer = FindDrawer(controller)) {
		if (drawer->showInternal(memento.get(), params)) {
			return true;
		}
		drawer->close();
	} else if (controller->adaptive().isOneColumn()) {
		return false;
	}
	// One still on its way back goes at once: the chats are in place.
	const auto body = controller->widget()->bodyWidget();
	delete body->findChild<QWidget*>(
		u"tgcheck_settings_drawer"_q,
		Qt::FindDirectChildrenOnly);
	new SettingsDrawer(
		controller->widget()->bodyWidget(),
		controller,
		WithMainBelow(memento));
	return true;
}

int SettingsDrawerPushWidth() {
	return PushWidth();
}

rpl::producer<bool> SettingsDrawerShownValue() {
	return DrawerShown().value();
}

bool CloseSettingsDrawer(not_null<SessionController*> controller) {
	if (const auto drawer = FindDrawer(controller)) {
		drawer->close();
		return true;
	}
	return false;
}

// The settings left there are opened again only when their stack starts at
// the main settings (the back arrow leads to them). A subsection opened by
// itself (the profile info from the profile page) had no way back: the gear
// opened it again and again.
[[nodiscard]] std::shared_ptr<SectionMemento> SavedWithMain() {
	const auto saved = base::take(Saved());
	const auto info = std::dynamic_pointer_cast<Info::Memento>(saved);
	if (!info || !IsSettings(saved)) {
		return nullptr;
	}
	auto stack = info->takeStack();
	const auto first = stack.empty()
		? nullptr
		: dynamic_cast<Info::Settings::Memento*>(stack.front().get());
	if (!first || first->type() != ::Settings::MainId()) {
		return nullptr;
	}
	return std::make_shared<Info::Memento>(std::move(stack));
}

void ToggleSettingsDrawer(not_null<SessionController*> controller) {
	if (const auto drawer = FindDrawer(controller)) {
		drawer->close();
	} else if (const auto saved = SavedWithMain();
			saved
			&& IsSettings(saved)
			&& ShowSettingsInDrawer(controller, saved, SectionShow())) {
	} else {
		controller->showSettings();
	}
}

} // namespace Window
