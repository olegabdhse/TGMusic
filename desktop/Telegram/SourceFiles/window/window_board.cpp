/*
TG Check: the board mode, see window_board.h.
*/
#include "window/window_board.h"
#include "window/window_lang.h"

#include "settings.h"
#include "ui/rp_widget.h"
#include "ui/painter.h"
#include "ui/controls/send_button.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/scroll_area.h"
#include "ui/resize_area.h"
#include "ui/widgets/fields/input_field.h"
#include "history/history_inner_widget.h"
#include "history/view/history_view_list_widget.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/controls/history_view_voice_record_bar.h"
#include "ui/effects/animations.h"
#include "base/event_filter.h"
#include "base/timer.h"
#include "styles/style_basic.h"
#include "styles/style_window.h"

#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QAbstractSlider>
#include <QtWidgets/QScrollBar>

namespace Window::Board {
namespace {

constexpr auto kHoldDelay = crl::time(150);
constexpr auto kHoldFill = crl::time(650);

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QString File() {
	return cWorkingDir() + u"tdata/tgcheck_island.ini"_q;
}

[[nodiscard]] QString Name(Block block) {
	switch (block) {
	case Block::List: return u"list"_q;
	case Block::Chat: return u"chat"_q;
	case Block::Third: return u"third"_q;
	case Block::Music: return u"music"_q;
	}
	return QString();
}

[[nodiscard]] QString Title(Block block) {
	switch (block) {
	case Block::List: return Window::Tr(u"Список чатов"_q);
	case Block::Chat: return Window::Tr(u"Чат"_q);
	case Block::Third: return Window::Tr(u"Профиль"_q);
	case Block::Music: return Window::Tr(u"Музыка"_q);
	}
	return QString();
}

[[nodiscard]] std::vector<Block> DefaultOrder() {
	return { Block::List, Block::Chat, Block::Third, Block::Music };
}

struct State {
	std::vector<Block> order = DefaultOrder();
	std::optional<Block> top;
	rpl::event_stream<> changes;
};

[[nodiscard]] State &Current() {
	static auto result = [] {
		const auto state = new State();
		const auto saved = QSettings(File(), QSettings::IniFormat).value(
			u"board_order"_q).toString().split(',', Qt::SkipEmptyParts);
		auto order = std::vector<Block>();
		for (const auto &name : saved) {
			for (const auto block : DefaultOrder()) {
				if (Name(block) == name && !ranges::contains(order, block)) {
					order.push_back(block);
				}
			}
		}
		if (order.size() == DefaultOrder().size()) {
			state->order = std::move(order);
		}
		const auto top = QSettings(File(), QSettings::IniFormat).value(
			u"board_top"_q).toString();
		for (const auto block : { Block::List, Block::Music }) {
			if (Name(block) == top) {
				state->top = block;
			}
		}
		return state;
	}();
	return *result;
}

// The board open now (one for the app).
[[nodiscard]] QPointer<QWidget> &OpenBoard() {
	static auto result = QPointer<QWidget>();
	return result;
}

// The ring that fills around the cursor while the mouse is held.
class HoldRing final : public Ui::RpWidget {
public:
	explicit HoldRing(not_null<QWidget*> parent)
	: RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		resize(Px(46), Px(46));
		hide();
	}

	void start(QPoint center, Fn<void()> done) {
		move(center - QPoint(width() / 2, height() / 2));
		show();
		raise();
		_done = std::move(done);
		_progress.start([=] {
			update();
			if (!_progress.animating() && _done) {
				const auto done = base::take(_done);
				hide();
				done();
			}
		}, 0., 1., kHoldFill, anim::linear);
	}

	void cancel() {
		_done = nullptr;
		_progress.stop();
		hide();
	}

	[[nodiscard]] bool running() const {
		return _done != nullptr;
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto progress = _progress.value(1.);
		const auto r = QRectF(rect()).marginsRemoved(QMarginsF(Px(5), Px(5), Px(5), Px(5)));
		auto back = st::windowBg->c;
		back.setAlpha(0xC0);
		p.setPen(QPen(back, Px(5)));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(r);
		auto pen = QPen(st::windowActiveTextFg, Px(3));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.drawArc(r, 90 * 16, -int(360 * 16 * progress));
	}

private:
	Ui::Animations::Simple _progress;
	Fn<void()> _done;

};

// The board: all the cards of the chats page as plain tiles with their names
// (the hidden now are dimmed), in a row under the top slot; dragged along
// the row, the chats list and the music player also to the top slot and back.
class BoardOverlay final : public Ui::RpWidget {
public:
	// A child of the window itself, over the main widget: the top row and
	// the side player raise themselves among the children of the main
	// widget and covered the board (its top slot, its clicks) before.
	BoardOverlay(
		not_null<QWidget*> main,
		Fn<base::flat_map<Block, QRect>()> cards,
		Fn<void()> relayout)
	: RpWidget(main->window())
	, _relayout(std::move(relayout))
	, _focusBefore(QApplication::focusWidget()) {
		OpenBoard() = this;
		setObjectName(u"tgcheck_board_overlay"_q);
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		// The same place as the main widget: the places of the cards are
		// in its coordinates.
		setGeometry(QRect(main->mapTo(main->window(), QPoint()), main->size()));
		// Over everything of the window while open: the side player and
		// the pages raise themselves on their changes.
		_keepOnTop.setCallback([=] {
			const auto &siblings = parentWidget()->children();
			if (!siblings.isEmpty() && siblings.back() != this) {
				raise();
			}
		});
		_keepOnTop.callEach(150);
		// Plain cards with the names, nothing of the real interface: no
		// pictures (grabbing the window made the start slow).
		const auto now = cards();
		for (const auto block : DefaultOrder()) {
			auto tile = Tile();
			tile.block = block;
			const auto i = now.find(block);
			if (i != end(now) && !i->second.isEmpty()) {
				tile.shown = true;
				tile.natural = i->second.width();
				tile.x = tile.targetX = i->second.x();
				tile.y = tile.targetY = i->second.y();
				tile.w = tile.targetW = i->second.width();
				tile.h = tile.targetH = i->second.height();
			}
			_tiles.push_back(std::move(tile));
		}
		// The board starts at the top of the window whatever stands at the
		// top now: the cards under a top card are lower, the row is not.
		_rowTopBase = Px(14);
		layoutTiles(true);
		_motion.init([=] { animate(); });
		_motion.start();
		_shown.start([=] { update(); }, 0., 1., 200, anim::easeOutCirc);
		show();
		raise();
		setFocus();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto shown = _shown.value(1.);
		auto shade = st::dialogsBg->c.darker(170);
		shade.setAlphaF(0.94 * shown);
		p.fillRect(rect(), shade);

		auto font = st::semiboldFont->f;
		font.setPixelSize(Px(14));
		p.setFont(font);
		p.setPen(st::windowFg);
		p.drawText(
			QRect(0, height() - Px(100), width(), Px(30)),
			Qt::AlignCenter,
			Window::Tr(u"Перетащите блоки на места · список чатов и плеер можно вынести наверх и вернуть обратно"_q));
		_done = QRect((width() - Px(120)) / 2, height() - Px(60), Px(120), Px(40));

		// The top slot: empty, or under the card that is there.
		{
			const auto dragged = draggedTile();
			const auto zone = topZone();
			const auto canDrop = dragged && CanBeTop(dragged->block);
			const auto over = canDrop && zone.contains(_mouse);
			auto pen = QPen(canDrop ? st::windowActiveTextFg->c : QColor(255, 255, 255, 0x40), Px(2));
			pen.setStyle(over ? Qt::SolidLine : Qt::DashLine);
			p.setPen(pen);
			auto fill = st::windowActiveTextFg->c;
			fill.setAlpha(over ? 0x40 : canDrop ? 0x18 : 0x08);
			p.setBrush(fill);
			p.drawRoundedRect(QRectF(zone), Px(14), Px(14));
			p.setPen(st::windowSubTextFg);
			p.drawText(zone, Qt::AlignCenter, over
				? Window::Tr(u"Отпустите — блок встанет наверх"_q)
				: Window::Tr(u"Наверх: список чатов или плеер"_q));
		}

		const auto dragged = draggedTile();
		for (const auto &tile : _tiles) {
			if (&tile != dragged) {
				paintTile(p, tile, false);
			}
		}
		if (dragged) {
			paintTile(p, *dragged, true);
		}

		p.setPen(Qt::NoPen);
		p.setBrush(_done.contains(_mouse) ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawRoundedRect(QRectF(_done), Px(12), Px(12));
		p.setPen(st::activeButtonFg);
		p.setFont(font);
		p.drawText(_done, Qt::AlignCenter, Window::Tr(u"Готово"_q));
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		_mouse = e->pos();
		if (_done.contains(e->pos())) {
			finish();
			return;
		}
		for (auto &tile : _tiles) {
			if (tileRect(tile).contains(e->pos())) {
				_pressed = true;
				_dragging = tile.block;
				// Taken as a neat small card under the cursor, whatever its
				// size on the board.
				tile.w = tile.targetW = Px(200);
				tile.h = tile.targetH = Px(140);
				_grab = QPoint(Px(100), Px(70));
				tile.x = tile.targetX = e->pos().x() - _grab.x();
				tile.y = tile.targetY = e->pos().y() - _grab.y();
				update();
				return;
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		const auto dragged = draggedTile();
		if (!dragged) {
			auto over = _done.contains(_mouse);
			for (const auto &tile : _tiles) {
				over = over || tileRect(tile).contains(_mouse);
			}
			setCursor(over ? style::cur_pointer : style::cur_default);
			update();
			return;
		}
		setCursor(style::cur_sizeall);
		dragged->x = dragged->targetX = e->pos().x() - _grab.x();
		dragged->y = dragged->targetY = e->pos().y() - _grab.y();
		if (!topZone().contains(_mouse)) {
			reorderByDrag();
		}
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		const auto dragged = draggedTile();
		if (!dragged) {
			return;
		}
		_pressed = false;
		const auto block = dragged->block;
		if (CanBeTop(block) && topZone().contains(e->pos())) {
			SetTop(block);
		} else {
			if (Top() == block) {
				SetTop(std::nullopt);
			}
			// The order of the row by the places of the tiles.
			auto row = std::vector<std::pair<double, Block>>();
			for (const auto &tile : _tiles) {
				if (Top() != tile.block) {
					row.emplace_back(tile.x + tile.w / 2., tile.block);
				}
			}
			ranges::sort(row, ranges::less(), &std::pair<double, Block>::first);
			auto present = std::vector<Block>();
			for (const auto &[x, b] : row) {
				present.push_back(b);
			}
			auto order = Order();
			auto k = 0;
			for (auto &b : order) {
				if (ranges::contains(present, b)) {
					b = present[k++];
				}
			}
			SetOrder(order);
		}
		layoutTiles(false);
		_motion.start();
		update();
	}

	void keyPressEvent(QKeyEvent *e) override {
		if (e->key() == Qt::Key_Escape
			|| e->key() == Qt::Key_Enter
			|| e->key() == Qt::Key_Return) {
			finish();
		}
	}

private:
	struct Tile {
		Block block = Block::Chat;
		bool shown = false;
		int natural = 0;
		double x = 0.;
		double y = 0.;
		double w = 0.;
		double h = 0.;
		double targetX = 0.;
		double targetY = 0.;
		double targetW = 0.;
		double targetH = 0.;
	};

	[[nodiscard]] int margin() const {
		return Px(8);
	}

	// The width of a card in the row: its own (the list taken from the top
	// gets a usual one), or a usual one for the hidden now.
	[[nodiscard]] int rowWidth(const Tile &tile) const {
		if (!tile.natural || tile.natural > width() / 3) {
			return (tile.block == Block::List) ? Px(340) : Px(320);
		}
		return std::max(tile.natural, Px(240));
	}

	[[nodiscard]] int rowTop() const {
		return _rowTopBase + TopHeight() + margin();
	}

	[[nodiscard]] int rowHeight() const {
		return std::max(height() - Px(112) - rowTop(), Px(120));
	}

	// The places of all the cards: the widths they have (or usual ones for
	// the hidden now), in the order of the board, the top one in the slot.
	void layoutTiles(bool initial) {
		auto widths = base::flat_map<Block, int>();
		for (const auto &tile : _tiles) {
			if (Top() == tile.block || tile.block == Block::Chat) {
				continue;
			}
			widths[tile.block] = rowWidth(tile);
		}
		const auto places = Place(widths, width(), margin());
		for (auto &tile : _tiles) {
			if (Top() == tile.block) {
				const auto zone = topZone();
				tile.targetX = zone.x();
				tile.targetY = zone.y();
				tile.targetW = zone.width();
				tile.targetH = zone.height();
			} else if (const auto i = places.find(tile.block); i != end(places)) {
				tile.targetX = i->second.first;
				tile.targetY = rowTop();
				tile.targetW = i->second.second;
				tile.targetH = rowHeight();
			}
			if (initial && !tile.natural) {
				// The hidden now come up from under the row.
				tile.x = tile.targetX;
				tile.y = height();
				tile.w = tile.targetW;
				tile.h = tile.targetH;
			}
		}
	}

	[[nodiscard]] Tile *draggedTile() {
		if (!_pressed) {
			return nullptr;
		}
		const auto i = ranges::find(_tiles, _dragging, &Tile::block);
		return (i != end(_tiles)) ? &*i : nullptr;
	}

	[[nodiscard]] QRect topZone() const {
		return QRect(
			margin(),
			_rowTopBase,
			width() - 2 * margin(),
			TopHeight());
	}

	[[nodiscard]] QRect tileRect(const Tile &tile) const {
		return QRect(
			int(std::round(tile.x)),
			int(std::round(tile.y)),
			int(std::round(tile.w)),
			int(std::round(tile.h)));
	}

	void paintTile(QPainter &p, const Tile &tile, bool lifted) {
		auto rect = QRectF(tileRect(tile));
		if (rect.isEmpty()) {
			return;
		}
		if (lifted) {
			rect = rect.marginsAdded(QMarginsF(Px(6), Px(6), Px(6), Px(6)));
		}
		auto path = QPainterPath();
		path.addRoundedRect(rect, Px(14), Px(14));
		if (lifted) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 0x60));
			p.drawRoundedRect(rect.translated(0, Px(6)), Px(16), Px(16));
		}
		p.save();
		p.setClipPath(path);
		p.fillRect(rect, st::windowBg);
		if (!tile.shown) {
			p.fillRect(rect, QColor(0, 0, 0, 0x30));
		}
		p.restore();
		p.setPen(QPen(lifted ? st::windowActiveTextFg->c : QColor(255, 255, 255, 0x50), Px(2)));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(rect, Px(14), Px(14));
		auto font = st::semiboldFont->f;
		font.setPixelSize(Px(15));
		const auto title = Title(tile.block);
		const auto tw = QFontMetrics(font).horizontalAdvance(title) + Px(32);
		const auto pill = QRectF(rect.center().x() - tw / 2., rect.center().y() - Px(20), tw, Px(40));
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 0xA0));
		p.drawRoundedRect(pill, Px(20), Px(20));
		p.setPen(Qt::white);
		p.setFont(font);
		p.drawText(pill, Qt::AlignCenter, title);
		if (!tile.shown) {
			auto small = st::normalFont->f;
			small.setPixelSize(Px(12));
			p.setFont(small);
			p.setPen(QColor(255, 255, 255, 0xA0));
			p.drawText(
				QRectF(rect.x(), pill.bottom() + Px(6), rect.width(), Px(18)),
				Qt::AlignCenter,
				Window::Tr(u"появится, когда откроется"_q));
		}
	}

	// The row tiles make room for the dragged one by its middle.
	void reorderByDrag() {
		const auto dragged = draggedTile();
		const auto center = dragged->x + dragged->w / 2.;
		(void)center;
		auto others = std::vector<Tile*>();
		for (auto &tile : _tiles) {
			if (&tile != dragged && Top() != tile.block) {
				others.push_back(&tile);
			}
		}
		ranges::sort(others, ranges::less(), [](const Tile *t) {
			return t->targetX + t->targetW / 2.;
		});
		// The room is shared as the board will share it: the chat takes
		// the rest.
		auto fixed = 0.;
		for (const auto other : others) {
			if (other->block != Block::Chat) {
				fixed += other->targetW;
			}
		}
		const auto draggedWidth = (dragged->block == Block::Chat)
			? 0.
			: double(rowWidth(*dragged));
		const auto chatWidth = std::max(
			width() - margin() * (int(others.size()) + 2) - fixed - draggedWidth,
			double(Px(120)));
		const auto slot = (dragged->block == Block::Chat) ? chatWidth : draggedWidth;
		auto x = double(margin());
		auto placed = false;
		for (const auto other : others) {
			const auto w = (other->block == Block::Chat) ? chatWidth : other->targetW;
			if (!placed && center < x + w / 2.) {
				x += slot + margin();
				placed = true;
			}
			other->targetX = x;
			other->targetY = rowTop();
			other->targetW = w;
			other->targetH = rowHeight();
			x += w + margin();
		}
		_motion.start();
	}

	void animate() {
		auto moving = false;
		const auto dragged = draggedTile();
		for (auto &tile : _tiles) {
			if (&tile == dragged) {
				continue;
			}
			const auto step = [&](double &value, double target) {
				const auto d = target - value;
				if (std::abs(d) > 0.5) {
					value += d * 0.25;
					moving = true;
				} else {
					value = target;
				}
			};
			step(tile.x, tile.targetX);
			step(tile.y, tile.targetY);
			step(tile.w, tile.targetW);
			step(tile.h, tile.targetH);
		}
		if (!moving) {
			_motion.stop();
		}
		update();
	}

	void finish() {
		hide();
		// The focus back where it was (the search took it before).
		if (_focusBefore && _focusBefore->isVisible()) {
			_focusBefore->setFocus();
		} else if (const auto window = this->window()) {
			window->setFocus();
		}
		if (_relayout) {
			_relayout();
		}
		crl::on_main(this, [=] { delete this; });
	}

	Fn<void()> _relayout;
	std::vector<Tile> _tiles;
	int _rowTopBase = 0;
	bool _pressed = false;
	Block _dragging = Block::Chat;
	QPoint _grab;
	QPoint _mouse;
	QRect _done;
	Ui::Animations::Basic _motion;
	Ui::Animations::Simple _shown;
	base::Timer _keepOnTop;
	QPointer<QWidget> _focusBefore;

};

} // namespace

const std::vector<Block> &Order() {
	return Current().order;
}

bool IsDefaultOrder() {
	return Order() == DefaultOrder();
}

void SetOrder(std::vector<Block> order) {
	auto &state = Current();
	if (state.order == order) {
		return;
	}
	state.order = std::move(order);
	auto names = QStringList();
	for (const auto block : state.order) {
		names.push_back(Name(block));
	}
	QSettings(File(), QSettings::IniFormat).setValue(
		u"board_order"_q,
		names.join(','));
	state.changes.fire({});
}

rpl::producer<> OrderChanges() {
	return Current().changes.events();
}

std::optional<Block> Top() {
	return Current().top;
}

void SetTop(std::optional<Block> block) {
	auto &state = Current();
	if (block && !CanBeTop(*block)) {
		return;
	} else if (state.top == block) {
		return;
	}
	state.top = block;
	QSettings(File(), QSettings::IniFormat).setValue(
		u"board_top"_q,
		block ? Name(*block) : QString());
	state.changes.fire({});
}

bool CanBeTop(Block block) {
	return (block == Block::List) || (block == Block::Music);
}

int TopHeight() {
	// Two rows: the folders and the buttons, the userpics under them.
	return Px(104);
}

bool Changed() {
	return !IsDefaultOrder() || Top().has_value();
}

base::flat_map<Block, std::pair<int, int>> Place(
		const base::flat_map<Block, int> &widths,
		int totalWidth,
		int margin) {
	auto present = std::vector<Block>();
	auto others = 0;
	for (const auto block : Order()) {
		const auto i = widths.find(block);
		const auto width = (i != end(widths)) ? i->second : 0;
		if (block == Block::Chat || width > 0) {
			present.push_back(block);
			if (block != Block::Chat) {
				others += width;
			}
		}
	}
	const auto chat = std::max(
		totalWidth - margin * (int(present.size()) + 1) - others,
		1);
	auto result = base::flat_map<Block, std::pair<int, int>>();
	auto x = margin;
	for (const auto block : present) {
		const auto width = (block == Block::Chat) ? chat : widths.find(block)->second;
		result[block] = { x, width };
		x += width + margin;
	}
	return result;
}

namespace {

// The press is on a message (its bubble), not on the empty place of the
// list of the messages.
[[nodiscard]] bool OnMessage(not_null<QWidget*> widget, QPoint global) {
	const auto view = HistoryView::Element::Hovered();
	if (!view) {
		return false;
	}
	if (const auto inner = dynamic_cast<HistoryInner*>(widget.get())) {
		const auto top = inner->itemTop(view);
		if (top < 0) {
			return false;
		}
		const auto local = inner->mapFromGlobal(global);
		return view->pointState(local - QPoint(0, top))
			!= HistoryView::PointState::Outside;
	}
	// The other lists (replies, scheduled, the topics): the row of the
	// message under the mouse.
	return dynamic_cast<HistoryView::ListWidget*>(widget.get()) != nullptr;
}

// The long press anywhere on a card opens the board. The press is held back
// while it may be a hold: a click (released soon) or a drag (moved) gets it
// as usual, a hold never does, so it neither opens the profile from the
// chat header nor focuses the search.
class HoldFilter final : public QObject {
public:
	HoldFilter(
		not_null<QWidget*> main,
		Fn<base::flat_map<Block, QRect>()> cards,
		Fn<void()> relayout)
	: QObject(main.get())
	, _main(main)
	, _cards(std::move(cards))
	, _relayout(std::move(relayout))
	, _ring(Ui::CreateChild<HoldRing>(main.get()))
	, _timer([=] { startRing(); }) {
		qApp->installEventFilter(this);
	}
	~HoldFilter() {
		qApp->removeEventFilter(this);
	}

protected:
	bool eventFilter(QObject *object, QEvent *e) override {
		if (_replaying || !object->isWidgetType()) {
			return false;
		}
		switch (e->type()) {
		case QEvent::MouseButtonPress:
			return pressed(
				static_cast<QWidget*>(object),
				static_cast<QMouseEvent*>(e));
		case QEvent::MouseMove:
			if (_deferred) {
				const auto mouse = static_cast<QMouseEvent*>(e);
				const auto delta = mouse->globalPosition().toPoint() - _global;
				if (delta.manhattanLength() > Px(6)) {
					// A drag: the press goes first, then this move.
					cancelRing();
					replay();
				}
			}
			return false;
		case QEvent::MouseButtonRelease:
			if (_deferred) {
				// A click: the press, then this release.
				cancelRing();
				replay();
				return false;
			} else if (_swallowRelease) {
				_swallowRelease = false;
				return true;
			}
			return false;
		case QEvent::WindowDeactivate:
			if (_deferred) {
				cancelRing();
				replay();
			}
			return false;
		default:
			return false;
		}
	}

private:
	bool pressed(not_null<QWidget*> widget, not_null<QMouseEvent*> mouse) {
		if (mouse->button() != Qt::LeftButton
			|| _deferred
			|| !_main->isVisible()
			|| _main->window() != QApplication::activeWindow()
			|| !_main->isAncestorOf(widget)) {
			return false;
		}
		// The board itself is open: its own presses.
		if (const auto board = OpenBoard().data(); board && !board->isHidden()) {
			return false;
		}
		// A hold is the action of these: the voice and the round video
		// are recorded while the button is held down.
		for (auto w = widget.get(); w && w != _main; w = w->parentWidget()) {
			if (dynamic_cast<Ui::SendButton*>(w)
				|| dynamic_cast<HistoryView::Controls::VoiceRecordBar*>(w)) {
				return false;
			}
			// The music player (its volume and seek lines), the sliders
			// and the scroll bars are held and dragged: the board never
			// opens from them.
			if (w->objectName().startsWith(u"tgcheck_music"_q)
				|| dynamic_cast<Ui::ContinuousSlider*>(w)
				|| dynamic_cast<Ui::ScrollBar*>(w)
				|| dynamic_cast<QAbstractSlider*>(w)
				|| dynamic_cast<QScrollBar*>(w)
				|| dynamic_cast<Ui::ResizeArea*>(w)
				// The field: its text is selected by a held press.
				|| dynamic_cast<Ui::InputField*>(w)) {
				return false;
			}
			// A message itself (selected, dragged, its actions): not the
			// empty place of the chat around the messages.
			if (OnMessage(w, mouse->globalPosition().toPoint())) {
				return false;
			}
			// Anything that shows a cursor of a drag here (the edges and
			// grips of the panels, the dividers of the columns).
			if (w->testAttribute(Qt::WA_SetCursor)) {
				switch (w->cursor().shape()) {
				case Qt::SizeHorCursor:
				case Qt::SizeVerCursor:
				case Qt::SizeFDiagCursor:
				case Qt::SizeBDiagCursor:
				case Qt::SizeAllCursor:
				case Qt::SplitHCursor:
				case Qt::SplitVCursor:
				case Qt::OpenHandCursor:
				case Qt::ClosedHandCursor:
					return false;
				default:
					break;
				}
			}
		}
		const auto global = mouse->globalPosition().toPoint();
		const auto local = _main->mapFromGlobal(global);
		auto onCard = false;
		for (const auto &[block, rect] : _cards()) {
			onCard = onCard || (!rect.isEmpty() && rect.contains(local));
		}
		if (!onCard) {
			return false;
		}
		_deferred = true;
		_target = widget.get();
		_global = global;
		_local = mouse->position();
		_modifiers = mouse->modifiers();
		_timer.callOnce(kHoldDelay);
		return true;
	}

	void startRing() {
		if (!_deferred) {
			return;
		}
		_ring->start(_main->mapFromGlobal(_global), [=] {
			// A hold: the press is dropped, its release too.
			_deferred = false;
			_target = nullptr;
			_swallowRelease = true;
			new BoardOverlay(_main, _cards, _relayout);
		});
	}

	void cancelRing() {
		_timer.cancel();
		_ring->cancel();
	}

	void replay() {
		_deferred = false;
		const auto target = base::take(_target);
		if (!target) {
			return;
		}
		auto press = QMouseEvent(
			QEvent::MouseButtonPress,
			_local,
			QPointF(_global),
			Qt::LeftButton,
			Qt::LeftButton,
			_modifiers);
		_replaying = true;
		QApplication::sendEvent(target, &press);
		_replaying = false;
	}

	const not_null<QWidget*> _main;
	const Fn<base::flat_map<Block, QRect>()> _cards;
	const Fn<void()> _relayout;
	const not_null<HoldRing*> _ring;
	base::Timer _timer;
	QPointer<QWidget> _target;
	QPoint _global;
	QPointF _local;
	Qt::KeyboardModifiers _modifiers;
	bool _deferred = false;
	bool _replaying = false;
	bool _swallowRelease = false;

};

} // namespace

void Setup(
		not_null<QWidget*> main,
		Fn<base::flat_map<Block, QRect>()> cards,
		Fn<void()> relayout) {
	new HoldFilter(main, std::move(cards), std::move(relayout));
}

} // namespace Window::Board
