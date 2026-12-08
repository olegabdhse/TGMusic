/*
TG Check: the profile page, see window_profile.h.
*/
#include "window/window_sections_rail.h"
#include "window/window_profile.h"

#include <QtWidgets/QApplication>
#include "window/window_activity.h"
#include "window/window_lang.h"

#include "window/window_music.h"
#include "window/window_ghost.h"
#include "window/window_music_covers.h"
#include "window/window_session_controller.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "core/application.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_birthday.h"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "data/data_saved_music.h"
#include "data/data_star_gift.h"
#include "data/data_peer_common.h"
#include "data/data_changes.h"
#include "data/data_audio_msg_id.h"
#include "data/components/credits.h"
#include "media/player/media_player_instance.h"
#include "history/history_item.h"
#include "api/api_premium.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "info/peer_gifts/info_peer_gifts_common.h"
#include "settings/settings_credits_graphics.h"
#include "boxes/star_gift_preview_box.h"
#include "base/event_filter.h"
#include "ui/controls/stars_rating.h"
#include "data/data_peer_values.h"
#include "data/data_stories.h"
#include "data/data_story.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "main/main_app_config.h"
#include "info/stories/info_stories_widget.h"
#include "info/info_memento.h"
#include "info/info_wrap_widget.h"
#include "info/info_controller.h"
#include "settings/sections/settings_information.h"
#include "settings/sections/settings_credits.h"
#include "ui/image/image.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/userpic_view.h"
#include "ui/widgets/scroll_area.h"
#include "chat_helpers/stickers_lottie.h"
#include "lottie/lottie_animation.h"
#include "lottie/lottie_multi_player.h"
#include "ui/top_background_gradient.h"
#include "styles/style_info_profile_top_bar.h"
#include "styles/style_basic.h"
#include "styles/style_widgets.h"
#include "styles/style_dialogs.h"
#include "styles/style_menu_icons.h"

namespace Window {
namespace {

using namespace Info::PeerGifts;

constexpr auto kPerPage = 100;
constexpr auto kMaxGifts = 500;

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QFont FontOf(const style::font &base, int px) {
	auto result = base->f;
	result.setPixelSize(Px(px));
	return result;
}

[[nodiscard]] QString Elided(const QFont &font, const QString &text, int width) {
	return QFontMetrics(font).elidedText(text, Qt::ElideRight, std::max(width, 0));
}

[[nodiscard]] QString Spaced(qint64 value) {
	auto text = QString::number(value);
	for (auto i = text.size() - 3; i > 0; i -= 3) {
		text.insert(i, QChar(0x202F));
	}
	return text;
}

[[nodiscard]] QString GiftsWord(int count) {
	const auto mod10 = count % 10;
	const auto mod100 = count % 100;
	return (mod10 == 1 && mod100 != 11)
		? Window::Tr(u"подарок"_q)
		: (mod10 >= 2 && mod10 <= 4 && (mod100 < 10 || mod100 >= 20))
		? Window::Tr(u"подарка"_q)
		: Window::Tr(u"подарков"_q);
}

[[nodiscard]] QString ProfileBirthdayText(const Data::Birthday &birthday) {
	static const auto months = std::array<QString, 12>{
		Window::Tr(u"января"_q), Window::Tr(u"февраля"_q), Window::Tr(u"марта"_q), Window::Tr(u"апреля"_q), Window::Tr(u"мая"_q), Window::Tr(u"июня"_q),
		Window::Tr(u"июля"_q), Window::Tr(u"августа"_q), Window::Tr(u"сентября"_q), Window::Tr(u"октября"_q), Window::Tr(u"ноября"_q), Window::Tr(u"декабря"_q),
	};
	if (!birthday.day()) {
		return QString();
	}
	auto result = u"%1 %2"_q.arg(birthday.day()).arg(months[birthday.month() - 1]);
	if (const auto year = birthday.year()) {
		const auto today = QDate::currentDate();
		auto age = today.year() - year;
		if (today.month() < birthday.month()
			|| (today.month() == birthday.month() && today.day() < birthday.day())) {
			--age;
		}
		result += u" %1 (%2 %3)"_q.arg(year).arg(age).arg(
			(age % 10 == 1 && age % 100 != 11)
				? Window::Tr(u"год"_q)
				: (age % 10 >= 2 && age % 10 <= 4 && (age % 100 < 10 || age % 100 >= 20))
				? Window::Tr(u"года"_q)
				: Window::Tr(u"лет"_q));
	}
	return result;
}

void PaintStar(QPainter &p, QRectF rect) {
	auto hq = PainterHighQualityEnabler(p);
	auto path = QPainterPath();
	const auto c = rect.center();
	const auto outer = rect.width() / 2.;
	const auto inner = outer * 0.45;
	for (auto i = 0; i != 10; ++i) {
		const auto r = (i % 2) ? inner : outer;
		const auto angle = -3.14159265358979 / 2. + i * 3.14159265358979 / 5.;
		const auto point = c + QPointF(std::cos(angle) * r, std::sin(angle) * r);
		if (!i) {
			path.moveTo(point);
		} else {
			path.lineTo(point);
		}
	}
	path.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0xF5, 0xB3, 0x2A));
	p.drawPath(path);
}

struct Hit {
	QRect rect;
	Fn<void()> callback;
};

void PaintChip(QPainter &p, QRect rect, const QString &text, bool active, bool over) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(active
		? st::activeButtonBg
		: (over ? st::windowBgRipple : st::windowBgOver));
	p.drawRoundedRect(QRectF(rect), rect.height() / 2., rect.height() / 2.);
	p.setPen(active ? st::activeButtonFg : st::windowBoldFg);
	p.setFont(FontOf(st::semiboldFont, 12));
	p.drawText(rect, Qt::AlignCenter, text);
}

// The left card: of your own profile or of anybody's.
void ShowStoriesInPage(
	not_null<SessionController*> controller,
	not_null<UserData*> user,
	int albumId);

class ProfileCard final : public Ui::RpWidget {
public:
	ProfileCard(
		QWidget *parent,
		not_null<SessionController*> controller,
		not_null<UserData*> user)
	: RpWidget(parent)
	, _controller(controller)
	, _user(user)
	, _self(user->isSelf())
	, _delegate(&controller->session(), GiftButtonMode::Minimal)
	, _rating(std::make_unique<Ui::StarsRating>(
		this,
		controller->uiShow(),
		user->isSelf() ? QString() : user->shortName(),
		Data::StarsRatingValue(user),
		(user->isSelf()
			? Fn<Data::StarsRatingPending()>([=] {
				return user->owner().pendingStarsRating();
			})
			: Fn<Data::StarsRatingPending()>()))) {
		setMouseTracking(true);
		const auto session = &controller->session();
		session->changes().peerUpdates(
			_user,
			Data::PeerUpdate::Flag::Photo
				| Data::PeerUpdate::Flag::Name
				| Data::PeerUpdate::Flag::Username
				| Data::PeerUpdate::Flag::PhoneNumber
				| Data::PeerUpdate::Flag::Birthday
				| Data::PeerUpdate::Flag::OnlineStatus
				| Data::PeerUpdate::Flag::About
				| Data::PeerUpdate::Flag::FullInfo
				| Data::PeerUpdate::Flag::EmojiStatus
		) | rpl::on_next([=] { update(); }, lifetime());
		session->downloaderTaskFinished() | rpl::on_next([=] { update(); }, lifetime());
		MusicCovers::Updates() | rpl::on_next([=] { update(); }, lifetime());
		session->data().savedMusic().changed() | rpl::on_next([=] { update(); }, lifetime());
		session->data().savedMusic().loadMore(_user->id);
		_rating->widthValue() | rpl::on_next([=] { placeRating(); }, lifetime());
		Data::StarsRatingValue(user) | rpl::on_next([=] { update(); }, lifetime());
		if (_self) {
			// The balance comes at once from the cache, the server is asked
			// in the background: it used to wait for the server.
			session->credits().balanceValue(
			) | rpl::on_next([=] { update(); }, lifetime());
			session->credits().load(false);
		}
		// Stories.
		auto &stories = session->data().stories();
		stories.albumIdsChanged() | rpl::on_next([=] { update(); }, lifetime());
		stories.albumIdsLoadMore(_user->id, Data::kStoriesAlbumIdSaved);
	}

	// The pinned gifts go around the userpic as in Telegram (its profile top
	// bar): only the collectible ones, up to six, each an animated sticker on
	// a soft gradient of its backdrop, at shuffled places around the userpic.
	void setPinnedGifts(std::vector<GiftTypeStars> gifts) {
		_pinnedGifts.clear();
		_pinnedLoading.destroy();
		auto positions = std::vector<int>{ 0, 1, 2, 3, 4, 5 };
		ranges::shuffle(positions);
		for (const auto &gift : gifts) {
			const auto unique = gift.info.unique.get();
			if (!unique) {
				continue;
			} else if (_pinnedGifts.size() == positions.size()) {
				break;
			}
			auto entry = PinnedGift{ .document = gift.info.document };
			entry.media = gift.info.document->createMediaView();
			entry.media->checkStickerSmall();
			if (unique->backdrop.centerColor.isValid()
				&& unique->backdrop.edgeColor.isValid()) {
				entry.bg = Ui::CreateTopBgGradient(
					QSize(PinnedGiftSize() * 2, PinnedGiftSize() * 2),
					unique->backdrop.centerColor,
					anim::with_alpha(unique->backdrop.edgeColor, 0.0),
					false);
			}
			entry.position = positions[_pinnedGifts.size()];
			_pinnedGifts.push_back(std::move(entry));
		}
		if (_pinnedGifts.empty()) {
			_lottiePlayer = nullptr;
			update();
			return;
		} else if (!_lottiePlayer) {
			_lottiePlayer = std::make_unique<Lottie::MultiPlayer>(
				Lottie::Quality::Default);
			_lottiePlayer->updates() | rpl::on_next([=] {
				update();
			}, lifetime());
		}
		rpl::single(
			rpl::empty_value()
		) | rpl::then(
			_user->session().downloaderTaskFinished()
		) | rpl::on_next([=] {
			auto allLoaded = true;
			for (auto &entry : _pinnedGifts) {
				if (entry.animation) {
					continue;
				} else if (entry.media->loaded()) {
					entry.animation = ChatHelpers::LottieAnimationFromDocument(
						_lottiePlayer.get(),
						entry.media.get(),
						ChatHelpers::StickerLottieSize::PinnedProfileUniqueGiftSize,
						QSize(PinnedGiftSize(), PinnedGiftSize())
							* style::DevicePixelRatio());
				} else {
					allLoaded = false;
				}
			}
			if (allLoaded) {
				_pinnedLoading.destroy();
			}
			update();
		}, _pinnedLoading);
		update();
	}

	[[nodiscard]] static int PinnedGiftSize() {
		return Px(26);
	}

	// The places around the userpic as in Telegram's profile: three at
	// each side on an ellipse a bit wider than the ring, clear of it.
	[[nodiscard]] QPointF pinnedGiftPosition(int position, QRect userpic) const {
		const auto c = QPointF(userpic.center()) + QPointF(0.5, 0.5);
		const auto rx = userpic.width() / 2. + Px(48);
		const auto ry = userpic.height() / 2. + Px(22);
		// Left: up, middle, down; right: the same.
		static constexpr auto kAngles = std::array<double, 6>{
			180., 142., 218., 0., 38., -38.,
		};
		const auto angle = kAngles[std::clamp(position, 0, 5)] * 3.14159265358979 / 180.;
		return c + QPointF(std::cos(angle) * rx, -std::sin(angle) * ry);
	}

	void setGiftsCount(int count) {
		_giftsCount = count;
		update();
	}

	// The height the content needs: the page scrolls the card.
	[[nodiscard]] rpl::producer<int> contentHeightValue() const {
		return _contentHeight.value();
	}
	[[nodiscard]] int contentHeightValueNow() const {
		return _contentHeight.current();
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		placePinned();
		placeRating();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		const auto pad = Px(22);
		const auto inner = width() - pad * 2;
		auto y = kAvatarTop();

		// The userpic in a gradient ring, the pinned gifts around it.
		const auto size = kAvatarSize();
		const auto ring = QRect((width() - Px(132)) / 2, y, Px(132), Px(132));
		const auto avatar = QRect((width() - size) / 2, y + (Px(132) - size) / 2, size, size);
		{
			auto gradient = QLinearGradient(ring.topLeft(), ring.bottomRight());
			gradient.setColorAt(0., QColor(0x5C, 0xC6, 0xF7));
			gradient.setColorAt(0.5, QColor(0x2A, 0x8F, 0xD6));
			gradient.setColorAt(1., QColor(0x8E, 0x6B, 0xF5));
			p.setPen(QPen(QBrush(gradient), Px(3)));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QRectF(ring).adjusted(1.5, 1.5, -1.5, -1.5));
			_user->paintUserpic(p, _userpic, avatar.x(), avatar.y(), size, true);
			if (_self) {
				_hits.push_back({ avatar, [=] { editProfile(); } });
			} else {
				_hits.push_back({ avatar, [=] { openUserpic(); } });
			}
		}
		paintPinnedGifts(p, avatar);
		y = ring.bottom() + Px(12);

		// The rating of Telegram itself right under the userpic.
		if (_user->starsRating()) {
			if (_ratingTop != y) {
				_ratingTop = y;
				crl::on_main(this, [=] { placeRating(); });
			}
			y += Px(36);
		}

		// Somebody else's name (yours is in the title of the page).
		if (!_self) {
			const auto font = FontOf(st::semiboldFont, 18);
			p.setPen(st::windowBoldFg);
			p.setFont(font);
			p.drawText(QRect(pad, y, inner, Px(26)), Qt::AlignCenter, Elided(font, _user->name(), inner));
			y += Px(28);
		}

		// The username and the status.
		const auto username = _user->username();
		if (!username.isEmpty()) {
			p.setPen(st::windowActiveTextFg);
			p.setFont(FontOf(st::normalFont, 15));
			p.drawText(QRect(pad, y, inner, Px(22)), Qt::AlignCenter, '@' + username);
			y += Px(22);
		}
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 12));
		p.drawText(QRect(pad, y + Px(2), inner, Px(16)), Qt::AlignCenter, _self
			? (Window::Ghost::Enabled() ? Window::Tr(u"режим призрака"_q) : Window::Tr(u"в сети"_q))
			: Data::OnlineText(_user, base::unixtime::now()));
		y += Px(30);

		// "★ 12 звёзд" and "35 подарков": the number bold, the word dim.
		{
			const auto bold = FontOf(st::semiboldFont, 14);
			const auto dim = FontOf(st::normalFont, 12);
			struct Pill {
				QString number;
				QString word;
				bool star = false;
				Fn<void()> callback;
			};
			auto pills = std::vector<Pill>();
			if (_self) {
				pills.push_back({
					Spaced(_controller->session().credits().balance().whole()),
					Window::Tr(u"звёзд"_q),
					true,
					[=] { _controller->showSettings(::Settings::CreditsId()); },
				});
			}
			pills.push_back({ QString::number(_giftsCount), GiftsWord(_giftsCount), false, nullptr });
			auto widths = std::vector<int>();
			auto total = 0;
			for (const auto &pill : pills) {
				const auto w = Px(14) + (pill.star ? Px(20) : 0)
					+ QFontMetrics(bold).horizontalAdvance(pill.number)
					+ Px(5) + QFontMetrics(dim).horizontalAdvance(pill.word) + Px(14);
				widths.push_back(w);
				total += w;
			}
			total += Px(8) * (int(pills.size()) - 1);
			auto x = (width() - total) / 2;
			for (auto i = 0; i != int(pills.size()); ++i) {
				const auto &pill = pills[i];
				const auto r = QRect(x, y, widths[i], Px(32));
				p.setPen(Qt::NoPen);
				p.setBrush((pill.callback && r.contains(_mouse)) ? st::windowBgRipple : st::windowBgOver);
				p.drawRoundedRect(QRectF(r), Px(16), Px(16));
				auto left = r.x() + Px(14);
				if (pill.star) {
					PaintStar(p, QRectF(left, r.y() + (r.height() - Px(14)) / 2., Px(14), Px(14)));
					left += Px(20);
				}
				p.setPen(st::windowBoldFg);
				p.setFont(bold);
				const auto nw = QFontMetrics(bold).horizontalAdvance(pill.number);
				p.drawText(QRect(left, r.y(), nw, r.height()), Qt::AlignLeft | Qt::AlignVCenter, pill.number);
				p.setPen(st::windowSubTextFg);
				p.setFont(dim);
				p.drawText(QRect(left + nw + Px(5), r.y(), r.right() - left - nw, r.height()), Qt::AlignLeft | Qt::AlignVCenter, pill.word);
				if (pill.callback) {
					_hits.push_back({ r, pill.callback });
				}
				x += widths[i] + Px(8);
			}
			y += Px(46);
		}

		// The profile music: the first song on its blurred cover.
		const auto &music = _controller->session().data().savedMusic().list(_user->id);
		if (!music.empty()) {
			const auto item = music.front();
			const auto media = item->media();
			const auto document = media ? media->document() : nullptr;
			const auto card = QRect(pad, y, inner, Px(92));
			const auto cover = document ? MusicCovers::Get(document, item->fullId()) : QImage();
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(card), Px(14), Px(14));
			if (!cover.isNull()) {
				// A tiny copy stretched over the card: a soft blur.
				const auto tiny = cover.scaled(8, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
					.scaled(card.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
				auto brush = QBrush(tiny);
				brush.setTransform(QTransform::fromTranslate(card.x(), card.y()));
				p.fillPath(path, brush);
				p.fillPath(path, QColor(0, 0, 0, 0x60));
			} else {
				p.fillPath(path, st::windowBgOver);
			}
			const auto coverRect = QRect(card.x() + Px(14), card.y() + Px(14), Px(64), Px(64));
			MusicCovers::Paint(p, coverRect, cover, Px(10));
			const auto song = document ? document->song() : nullptr;
			const auto textLeft = coverRect.right() + Px(14);
			const auto textWidth = card.right() - textLeft - Px(10);
			p.setPen(cover.isNull() ? st::windowBoldFg->c : QColor(255, 255, 255));
			const auto titleFont = FontOf(st::semiboldFont, 15);
			p.setFont(titleFont);
			p.drawText(QRect(textLeft, card.y() + Px(24), textWidth, Px(22)), Qt::AlignLeft | Qt::AlignVCenter,
				Elided(titleFont, (song && !song->title.isEmpty()) ? song->title : (document ? document->filename() : QString()), textWidth));
			p.setPen(cover.isNull() ? st::windowSubTextFg->c : QColor(255, 255, 255, 0xB0));
			p.setFont(FontOf(st::normalFont, 13));
			p.drawText(QRect(textLeft, card.y() + Px(48), textWidth, Px(20)), Qt::AlignLeft | Qt::AlignVCenter,
				Elided(FontOf(st::normalFont, 13), song ? song->performer : QString(), textWidth));
			if (document) {
				_hits.push_back({ card, [=] { playMusic(0); } });
			}
			y += Px(100);
			const auto total = std::max(
				int(music.size()),
				_controller->session().data().savedMusic().count(_user->id));
			const auto all = QRect(pad, y, inner, Px(34));
			p.setPen(Qt::NoPen);
			p.setBrush(all.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
			p.drawRoundedRect(QRectF(all), Px(10), Px(10));
			p.setPen(st::windowBoldFg);
			p.setFont(FontOf(st::semiboldFont, 13));
			p.drawText(all, Qt::AlignCenter, (_songsOpen
				? Window::Tr(u"Свернуть"_q)
				: Window::Tr(u"Все песни · %1"_q).arg(total)));
			_hits.push_back({ all, [=] {
				_songsOpen = !_songsOpen;
				if (_songsOpen) {
					_controller->session().data().savedMusic().loadMore(_user->id);
				}
				update();
			} });
			y += Px(44);
			if (_songsOpen) {
				// The whole list of the profile music.
				const auto nameFont = FontOf(st::semiboldFont, 13);
				const auto dimFont = FontOf(st::normalFont, 12);
				for (auto i = 0; i != int(music.size()); ++i) {
					const auto entry = music[i];
					const auto entryMedia = entry->media();
					const auto entryDocument = entryMedia ? entryMedia->document() : nullptr;
					if (!entryDocument) {
						continue;
					}
					const auto row = QRect(pad - Px(6), y, inner + Px(12), Px(48));
					if (row.contains(_mouse)) {
						p.setPen(Qt::NoPen);
						p.setBrush(st::windowBgOver);
						p.drawRoundedRect(QRectF(row), Px(10), Px(10));
					}
					const auto rowCover = QRect(row.x() + Px(6), row.y() + Px(6), Px(36), Px(36));
					MusicCovers::Paint(p, rowCover, MusicCovers::Get(entryDocument, entry->fullId()), Px(8));
					const auto entrySong = entryDocument->song();
					const auto left = rowCover.right() + Px(10);
					const auto w = row.right() - left - Px(6);
					p.setPen(st::windowBoldFg);
					p.setFont(nameFont);
					p.drawText(QRect(left, row.y() + Px(6), w, Px(18)), Qt::AlignLeft | Qt::AlignVCenter,
						Elided(nameFont, (entrySong && !entrySong->title.isEmpty()) ? entrySong->title : entryDocument->filename(), w));
					p.setPen(st::windowSubTextFg);
					p.setFont(dimFont);
					p.drawText(QRect(left, row.y() + Px(25), w, Px(16)), Qt::AlignLeft | Qt::AlignVCenter,
						Elided(dimFont, entrySong ? entrySong->performer : QString(), w));
					_hits.push_back({ row, [=] { playMusic(i); } });
					y += Px(50);
				}
				y += Px(6);
			}
		}

		// Information.
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 16));
		p.drawText(QRect(pad, y, inner, Px(24)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Информация"_q));
		y += Px(34);
		const auto row = [&](const QString &value, const QString &label, Fn<void()> eye, bool shown, const style::icon *rowIcon = nullptr) {
			if (value.isEmpty()) {
				return;
			}
			const auto font = FontOf(st::normalFont, 14);
			const auto textLeft = pad + Px(10) + (rowIcon ? Px(34) : 0);
			const auto textWidth = pad + inner - textLeft - Px(40);
			const auto lines = QFontMetrics(font).boundingRect(
				QRect(0, 0, textWidth, 10000),
				Qt::TextWordWrap,
				value).height();
			const auto valueHeight = std::max(Px(20), std::min(lines, Px(120)));
			const auto rowRect = QRect(pad, y - Px(4), inner, valueHeight + Px(26));
			if (rowRect.contains(_mouse)) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgOver);
				p.drawRoundedRect(QRectF(rowRect), Px(10), Px(10));
			}
			if (rowIcon) {
				rowIcon->paint(
					p,
					pad + Px(10),
					y + (Px(20) - rowIcon->height()) / 2 + Px(4),
					width(),
					st::windowSubTextFg->c);
			}
			p.setPen(st::windowBoldFg);
			p.setFont(font);
			p.drawText(QRect(textLeft, y, textWidth, valueHeight), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, value);
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 11));
			p.drawText(QRect(textLeft, y + valueHeight, inner, Px(16)), Qt::AlignLeft | Qt::AlignVCenter, label);
			if (eye) {
				// Telegram's eye: open while hidden, crossed while shown.
				const auto rect = QRect(pad + inner - Px(34), y + Px(2), Px(34), Px(34));
				if (rect.contains(_mouse)) {
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowBgOver);
					p.drawEllipse(rect);
				}
				const auto &icon = shown ? st::menuIconStealth : st::menuIconShowInChat;
				icon.paint(
					p,
					rect.x() + (rect.width() - icon.width()) / 2,
					rect.y() + (rect.height() - icon.height()) / 2,
					width(),
					rect.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
				_hits.push_back({ rect, eye });
			}
			y += valueHeight + Px(30);
		};
		if (_self) {
			row(QString::number(peerToUser(_user->id).bare), u"ID"_q, nullptr, false, &st::menuIconInfo);
		}
		{
			auto phone = _user->phone();
			if (!phone.isEmpty()) {
				phone = '+' + phone;
				if (!_phoneShown && phone.size() > 6) {
					phone = phone.left(4)
						+ QString(phone.size() - 6, QChar(0x2022))
						+ phone.right(2);
				}
				row(phone, Window::Tr(u"Телефон"_q), [=] { _phoneShown = !_phoneShown; update(); }, _phoneShown, &st::menuIconPhone);
			}
		}
		if (!username.isEmpty()) {
			row('@' + username, Window::Tr(u"Имя пользователя"_q), nullptr, false, &st::menuIconProfile);
		}
		row(_user->about(), Window::Tr(u"О себе"_q), nullptr, false, &st::menuIconChatBubble);
		row(ProfileBirthdayText(_user->birthday()), Window::Tr(u"День рождения"_q), nullptr, false, &st::menuIconGiftPremium);
		if (Activity::Available(_user)) {
			// The map of the activity: when online, how fast the answers.
			const auto font = FontOf(st::normalFont, 14);
			const auto textLeft = pad + Px(10) + Px(34);
			const auto rowRect = QRect(pad, y - Px(4), inner, Px(46));
			if (rowRect.contains(_mouse)) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgOver);
				p.drawRoundedRect(QRectF(rowRect), Px(10), Px(10));
			}
			st::menuIconStats.paint(
				p,
				pad + Px(10),
				y + (Px(20) - st::menuIconStats.height()) / 2 + Px(4),
				width(),
				st::windowSubTextFg->c);
			p.setPen(st::windowActiveTextFg);
			p.setFont(font);
			p.drawText(QRect(textLeft, y, inner, Px(20)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Карта активности"_q));
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 11));
			p.drawText(QRect(textLeft, y + Px(20), inner, Px(16)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Когда обычно в сети и как быстро отвечает"_q));
			const auto user = _user;
			const auto controller = _controller;
			_hits.push_back({ rowRect, [=] { Activity::ShowBox(controller, user); } });
			y += Px(50);
		}

		// Stories: a grid of three, "Архив" for your own.
		{
			auto &stories = _controller->session().data().stories();
			const auto &ids = stories.albumIds(_user->id, Data::kStoriesAlbumIdSaved).list;
			const auto header = QRect(pad, y, inner, Px(24));
			p.setPen(st::windowBoldFg);
			p.setFont(FontOf(st::semiboldFont, 16));
			p.drawText(header, Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Истории"_q));
			if (_self) {
				const auto font = FontOf(st::semiboldFont, 13);
				const auto text = Window::Tr(u"Архив"_q);
				const auto w = QFontMetrics(font).horizontalAdvance(text) + Px(8);
				const auto archive = QRect(header.right() - w, header.y(), w, Px(24));
				auto linkFont = font;
				linkFont.setUnderline(archive.contains(_mouse));
				p.setPen(st::windowActiveTextFg);
				p.setFont(linkFont);
				p.drawText(archive, Qt::AlignRight | Qt::AlignVCenter, text);
				_hits.push_back({ archive, [=] {
					openStories(Data::kStoriesAlbumIdArchive);
				} });
			}
			y += Px(34);
			if (ids.empty()) {
				p.setPen(st::windowSubTextFg);
				p.setFont(FontOf(st::normalFont, 13));
				p.drawText(QRect(pad, y, inner, Px(22)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Нет историй"_q));
				y += Px(34);
			} else {
				const auto gap = Px(6);
				const auto cell = (inner - gap * 2) / 3;
				const auto tileHeight = cell * 16 / 9;
				const auto count = std::min(int(ids.size()), 9);
				for (auto i = 0; i != count; ++i) {
					const auto id = ids[i];
					const auto tile = QRect(
						pad + (i % 3) * (cell + gap),
						y + (i / 3) * (tileHeight + gap),
						cell,
						tileHeight);
					paintStory(p, tile, id);
					_hits.push_back({ tile, [=] {
						_controller->openPeerStory(
							_user,
							id,
							{ Data::StoriesContextAlbum{ Data::kStoriesAlbumIdSaved } });
					} });
				}
				y += ((count + 2) / 3) * (tileHeight + gap) + Px(10);
			}
		}

		_contentHeight = y + Px(10);
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		auto over = false;
		for (const auto &hit : _hits) {
			over = over || hit.rect.contains(_mouse);
		}
		setCursor(over ? style::cur_pointer : style::cur_default);
		update();
	}

	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(e->pos())) {
				if (const auto callback = _hits[i].callback) {
					callback();
				}
				break;
			}
		}
	}

private:
	void placeRating() {
		_rating->moveTo((width() - _rating->width()) / 2, _ratingTop);
		_rating->raise();
	}

	[[nodiscard]] static int kAvatarTop() {
		return Px(44);
	}
	[[nodiscard]] static int kAvatarSize() {
		return Px(118);
	}

	void placePinned() {
	}

	void paintPinnedGifts(QPainter &p, QRect userpic) {
		for (auto &gift : _pinnedGifts) {
			if (!gift.animation || !gift.animation->ready()) {
				continue;
			}
			const auto c = pinnedGiftPosition(gift.position, userpic);
			auto frame = gift.animation->frame();
			frame.setDevicePixelRatio(style::DevicePixelRatio());
			if (_lottiePlayer) {
				_lottiePlayer->markFrameShown();
			}
			if (!gift.bg.isNull()) {
				const auto bgSize = gift.bg.width() / style::DevicePixelRatio();
				p.drawImage(c - QPointF(bgSize / 2., bgSize / 2.), gift.bg);
			}
			const auto frameSize = frame.width() / style::DevicePixelRatio();
			p.drawImage(c - QPointF(frameSize / 2., frameSize / 2.), frame);
		}
	}

	// The photos of the profile in the viewer of Telegram.
	void openUserpic() {
		const auto id = _user->userpicPhotoId();
		if (!id) {
			return;
		}
		const auto photo = _user->owner().photo(id);
		if (photo->date()) {
			_controller->openPhoto(photo, _user);
		}
	}

	void editProfile() {
		_controller->showSettings(::Settings::InformationId());
	}

	void openStories(int albumId) {
		// Straight into the page, in the place of the gifts.
		ShowStoriesInPage(_controller, _user, albumId);
	}

	void playMusic(int index) {
		const auto &music = _controller->session().data().savedMusic().list(_user->id);
		if (index < 0 || index >= int(music.size())) {
			return;
		}
		const auto item = music[index];
		const auto media = item->media();
		if (const auto document = media ? media->document() : nullptr) {
			Media::Player::instance()->play(AudioMsgId(document, item->fullId()));
		}
	}

	void paintStory(QPainter &p, QRect tile, StoryId id) {
		auto path = QPainterPath();
		path.addRoundedRect(QRectF(tile), Px(10), Px(10));
		p.fillPath(path, st::windowBgOver);
		auto &stories = _controller->session().data().stories();
		const auto full = FullStoryId{ _user->id, id };
		const auto story = stories.lookup(full);
		if (!story) {
			stories.resolve(full, crl::guard(this, [=] { update(); }));
			return;
		}
		auto image = QImage();
		if (const auto photo = (*story)->photo()) {
			auto &view = _storyPhotos[photo];
			if (!view) {
				view = photo->createMediaView();
				view->wanted(Data::PhotoSize::Small, Data::FileOriginStory(full));
			}
			if (const auto small = view->image(Data::PhotoSize::Small)) {
				image = small->original();
			} else if (const auto inline_ = view->thumbnailInline()) {
				image = inline_->original();
			}
		} else if (const auto document = (*story)->document()) {
			auto &view = _storyDocuments[document];
			if (!view) {
				view = document->createMediaView();
				view->thumbnailWanted(Data::FileOriginStory(full));
			}
			if (const auto thumbnail = view->thumbnail()) {
				image = thumbnail->original();
			} else if (const auto inline_ = view->thumbnailInline()) {
				image = inline_->original();
			}
		}
		if (image.isNull()) {
			return;
		}
		// Cropped to fill the tile.
		const auto ratio = style::DevicePixelRatio();
		const auto scaled = image.scaled(
			tile.size() * ratio,
			Qt::KeepAspectRatioByExpanding,
			Qt::SmoothTransformation);
		auto cropped = scaled.copy(
			(scaled.width() - tile.width() * ratio) / 2,
			(scaled.height() - tile.height() * ratio) / 2,
			tile.width() * ratio,
			tile.height() * ratio);
		cropped.setDevicePixelRatio(ratio);
		auto brush = QBrush(cropped);
		brush.setTransform(QTransform::fromTranslate(tile.x(), tile.y()));
		p.fillPath(path, brush);
	}

	const not_null<SessionController*> _controller;
	const not_null<UserData*> _user;
	const bool _self = false;
	Delegate _delegate;
	const std::unique_ptr<Ui::StarsRating> _rating;
	int _ratingTop = 0;
	struct PinnedGift {
		not_null<DocumentData*> document;
		std::shared_ptr<Data::DocumentMedia> media;
		Lottie::Animation *animation = nullptr;
		QImage bg;
		int position = 0;
	};
	std::vector<PinnedGift> _pinnedGifts;
	std::unique_ptr<Lottie::MultiPlayer> _lottiePlayer;
	rpl::lifetime _pinnedLoading;
	Ui::PeerUserpicView _userpic;
	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);
	int _giftsCount = 0;
	bool _phoneShown = false;
	bool _songsOpen = false;
	rpl::variable<int> _contentHeight = 0;
	base::flat_map<
		not_null<PhotoData*>,
		std::shared_ptr<Data::PhotoMedia>> _storyPhotos;
	base::flat_map<
		not_null<DocumentData*>,
		std::shared_ptr<Data::DocumentMedia>> _storyDocuments;

};

// A gift as a card of the TG Check app: the gift on its backdrop, the number
// and the pin over it, the sender's userpic in the corner, the name and the
// model or the price below.
// Telegram's gift buttons of the profile grid: as large as the card (the
// background fills it), the model, the pin and the number in Telegram's own
// sizes - sharp, not scaled; the rest as Telegram's delegate.
class CardGiftDelegate final : public GiftButtonDelegate {
public:
	explicit CardGiftDelegate(not_null<Main::Session*> session)
	: _base(session, GiftButtonMode::Minimal) {
	}

	// Telegram's own size: the proportions of the cards.
	[[nodiscard]] QSize baseSize() {
		return _base.buttonSize();
	}
	void setSize(QSize size) {
		if (_size != size) {
			_size = size;
			_background = QImage();
		}
	}

	TextWithEntities star() override { return _base.star(); }
	TextWithEntities monostar() override { return _base.monostar(); }
	TextWithEntities monoton() override { return _base.monoton(); }
	TextWithEntities ministar() override { return _base.ministar(); }
	Ui::Text::MarkedContext textContext() override {
		return _base.textContext();
	}
	QSize buttonSize() override {
		return _size.isEmpty() ? _base.buttonSize() : _size;
	}
	QMargins buttonExtend() const override { return _base.buttonExtend(); }
	auto buttonPatternEmoji(
		not_null<Data::UniqueGift*> unique,
		Fn<void()> repaint)
	-> std::unique_ptr<Ui::Text::CustomEmoji> override {
		return _base.buttonPatternEmoji(unique, std::move(repaint));
	}
	QImage background() override {
		if (_background.isNull()) {
			_background = Ui::GenerateGiftCardBackground(
				buttonSize(),
				buttonExtend());
		}
		return _background;
	}
	rpl::producer<not_null<DocumentData*>> sticker(
			const GiftDescriptor &descriptor) override {
		return _base.sticker(descriptor);
	}
	not_null<StickerPremiumMark*> hiddenMark() override {
		return _base.hiddenMark();
	}
	QImage cachedBadge(const GiftBadge &badge) override {
		return _base.cachedBadge(badge);
	}
	bool amPremium() override { return _base.amPremium(); }
	void invalidateCache() override {
		_background = QImage();
		_base.invalidateCache();
	}
	QImage &craftUnavailableFrameCache(
			not_null<GiftButton*> button,
			TimeId until) override {
		return _base.craftUnavailableFrameCache(button, until);
	}

private:
	Delegate _base;
	QSize _size;
	QImage _background;

};

// A gift of the grid: Telegram's button over the card width, the sender
// over its corner, the name and the model under it.
class GiftCard final : public Ui::AbstractButton {
public:
	GiftCard(QWidget *parent, not_null<GiftButtonDelegate*> delegate)
	: AbstractButton(parent)
	, _delegate(delegate)
	, _button(Ui::CreateChild<GiftButton>(this, delegate))
	, _overlay(Ui::CreateChild<Ui::RpWidget>(this)) {
		_button->setAttribute(Qt::WA_TransparentForMouseEvents);
		_overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
		_overlay->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(_overlay);
			paintOverlay(p);
		}, lifetime());
		setCursor(style::cur_pointer);
	}

	void setGift(
			const Data::SavedStarGift &gift,
			PeerData *sender,
			const GiftDescriptor &descriptor) {
		_sender = sender;
		_pinned = gift.pinned;
		const auto unique = gift.info.unique.get();
		_number = unique ? unique->number : 0;
		_name = unique ? unique->title : Window::Tr(u"Подарок"_q);
		_subtitle = unique
			? unique->model.name
			: (gift.starsConverted > 0)
			? Window::Tr(u"Продажа: %1"_q).arg(gift.starsConverted)
			: Window::Tr(u"Цена: %1"_q).arg(gift.info.stars);
		_button->setDescriptor(descriptor, GiftButtonMode::Minimal);
		relayout();
		update();
		_overlay->update();
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		relayout();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(QPen(st::windowBgRipple, Px(1)));
		p.setBrush(isOver() ? st::windowBgRipple : st::windowBgOver);
		p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), Px(14), Px(14));
		const auto pad = Px(12);
		const auto top = _textTop;
		const auto textWidth = width() - pad * 2;
		const auto nameFont = FontOf(st::semiboldFont, 13);
		p.setPen(st::windowBoldFg);
		p.setFont(nameFont);
		p.drawText(QRect(pad, top, textWidth, Px(20)), Qt::AlignLeft | Qt::AlignVCenter, Elided(nameFont, _name, textWidth));
		const auto subFont = FontOf(st::normalFont, 12);
		auto left = pad;
		if (!_number) {
			PaintStar(p, QRectF(left, top + Px(24) + (Px(18) - Px(11)) / 2., Px(11), Px(11)));
			left += Px(15);
		}
		p.setPen(st::windowSubTextFg);
		p.setFont(subFont);
		p.drawText(QRect(left, top + Px(24), textWidth - (left - pad), Px(18)), Qt::AlignLeft | Qt::AlignVCenter, Elided(subFont, _subtitle, textWidth - (left - pad)));
	}

	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	void relayout() {
		const auto pad = Px(8);
		const auto size = _delegate->buttonSize();
		const auto image = QRect(pad, pad, width() - pad * 2, size.height());
		_button->setGeometry(image, _delegate->buttonExtend());
		_overlay->setGeometry(image);
		_overlay->raise();
		_textTop = image.bottom() + Px(10);
	}

	void paintOverlay(QPainter &p) {
		auto hq = PainterHighQualityEnabler(p);
		if (_sender) {
			const auto size = Px(24);
			const auto rect = QRect(Px(7), _overlay->height() - size - Px(6), size, size);
			_sender->paintUserpic(p, _userpic, rect.x(), rect.y(), size, true);
			p.setPen(QPen(QColor(255, 255, 255, 0xE6), Px(2)));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QRectF(rect).adjusted(-0.5, -0.5, 0.5, 0.5));
		}
	}

	const not_null<GiftButtonDelegate*> _delegate;
	const not_null<GiftButton*> _button;
	const not_null<Ui::RpWidget*> _overlay;
	int _textTop = 0;
	PeerData *_sender = nullptr;
	Ui::PeerUserpicView _userpic;
	int _number = 0;
	bool _pinned = false;
	QString _name;
	QString _subtitle;

};

// The gifts: header, filters and the grid of Telegram's gift buttons.
class GiftsCard final : public Ui::RpWidget {
public:
	GiftsCard(
		QWidget *parent,
		not_null<SessionController*> controller,
		not_null<UserData*> user)
	: RpWidget(parent)
	, _controller(controller)
	, _user(user)
	, _delegate(&controller->session())
	, _search(this, st::dialogsFilter, rpl::single(Window::Tr(u"Поиск: название, отправитель, номер…"_q)))
	, _scroll(this)
	, _grid(_scroll->setOwnedWidget(object_ptr<Ui::RpWidget>(_scroll.data()))) {
		setMouseTracking(true);
		_search->changes() | rpl::on_next([=] {
			_query = _search->getLastText().trimmed().toLower();
			layoutGrid();
			update();
		}, lifetime());
		load();
	}

	[[nodiscard]] rpl::producer<int> countValue() const {
		return _count.value();
	}
	[[nodiscard]] rpl::producer<std::vector<GiftTypeStars>> pinnedValue() const {
		return _pinned.value();
	}

protected:
	// As in the TG Check app: the title and "Продать за звёзды", the search,
	// the filters and the sorting, then the grid.
	void resizeEvent(QResizeEvent *e) override {
		const auto pad = Px(22);
		_search->resizeToWidth(std::min(Px(300), width() / 2));
		_search->moveToLeft(width() - pad - _search->width(), Px(20) + (Px(34) - _search->height()) / 2);
		const auto top = kGridTop();
		_scroll->setGeometry(Px(16), top, width() - Px(24), height() - top - Px(12));
		{
			// The bottom corners of the card.
			auto path = QPainterPath();
			path.addRoundedRect(
				QRectF(-Px(16), -top, width(), height()).adjusted(0, 0, 0, 0),
				Px(14),
				Px(14));
			auto region = QRegion(path.toFillPolygon().toPolygon());
			_scroll->setMask(region.intersected(QRegion(_scroll->rect())));
		}
		layoutGrid();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(rect()), Px(14), Px(14));
		const auto pad = Px(22);
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 20));
		p.drawText(QRect(pad, Px(20), Px(110), Px(32)), Qt::AlignLeft | Qt::AlignVCenter, Window::Tr(u"Подарки"_q));
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(pad + Px(96), Px(20), Px(80), Px(32)), Qt::AlignLeft | Qt::AlignVCenter,
			QString::number(_gifts.size()));
		// Filters and sorting.
		const auto now = base::unixtime::now();
		const auto count = [&](int filter) {
			return int(ranges::count_if(_gifts, [&](const Data::SavedStarGift &gift) {
				return Matches(gift, filter, now);
			}));
		};
		static const auto names = std::array<QString, 5>{
			Window::Tr(u"Все"_q), Window::Tr(u"Обычные"_q), Window::Tr(u"Уникальные"_q), Window::Tr(u"Можно продать"_q), Window::Tr(u"Скрытые"_q),
		};
		auto x = pad;
		const auto y = Px(70);
		const auto font = FontOf(st::semiboldFont, 12);
		// "Можно продать" and "Скрытые" are of your own gifts only: in the
		// profiles of others they were always empty.
		const auto filters = _user->isSelf() ? int(names.size()) : 3;
		if (_filter >= filters) {
			_filter = 0;
		}
		for (auto i = 0; i != filters; ++i) {
			const auto text = u"%1 %2"_q.arg(names[i]).arg(count(i));
			const auto w = QFontMetrics(font).horizontalAdvance(text) + Px(26);
			const auto rect = QRect(x, y, w, Px(30));
			PaintChip(p, rect, text, _filter == i, rect.contains(_mouse));
			_hits.push_back({ rect, [=] { _filter = i; layoutGrid(); update(); } });
			x += w + Px(8);
		}
		x += Px(12);
		static const auto sorts = std::array<QString, 3>{ Window::Tr(u"Новые"_q), Window::Tr(u"Старые"_q), Window::Tr(u"Ценные"_q) };
		for (auto i = 0; i != int(sorts.size()); ++i) {
			const auto w = QFontMetrics(font).horizontalAdvance(sorts[i]) + Px(26);
			const auto rect = QRect(x, y, w, Px(30));
			if (rect.right() > width() - pad) {
				break;
			}
			PaintChip(p, rect, sorts[i], _sort == i, rect.contains(_mouse));
			_hits.push_back({ rect, [=] { _sort = i; layoutGrid(); update(); } });
			x += w + Px(8);
		}
		if (_gifts.empty()) {
			p.setPen(st::windowSubTextFg);
			p.setFont(FontOf(st::normalFont, 13));
			p.drawText(QRect(pad, kGridTop() + Px(6), width() - pad * 2, Px(30)), Qt::AlignLeft | Qt::AlignVCenter,
				_loading ? Window::Tr(u"Загрузка…"_q) : Window::Tr(u"Подарков пока нет"_q));
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		auto over = false;
		for (const auto &hit : _hits) {
			over = over || hit.rect.contains(_mouse);
		}
		setCursor(over ? style::cur_pointer : style::cur_default);
		update(QRect(0, 0, width(), kGridTop()));
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		for (auto i = int(_hits.size()) - 1; i >= 0; --i) {
			if (_hits[i].rect.contains(e->pos())) {
				if (const auto callback = _hits[i].callback) {
					callback();
				}
				break;
			}
		}
	}

private:
	// What can really be sold now: a unique gift you own, when Telegram
	// allows to resell and to pass it already; a usual one you can still
	// turn into stars (the conversion period is not over).
	[[nodiscard]] bool CanSell(
			const Data::SavedStarGift &gift,
			TimeId now) const {
		if (!_user->isSelf() || gift.refunded) {
			return false;
		}
		if (const auto unique = gift.info.unique.get()) {
			return !unique->burned
				&& (!unique->ownerId || unique->ownerId == _user->id)
				&& unique->canResellAt <= now
				&& unique->canTransferAt <= now
				&& unique->starsForResale <= 0;
		}
		const auto period = _controller->session().appConfig().stargiftConvertPeriodMax();
		return gift.mine
			&& (gift.starsConverted > 0)
			&& (gift.date + period > now);
	}

	[[nodiscard]] bool Matches(
			const Data::SavedStarGift &gift,
			int filter,
			TimeId now) const {
		const auto unique = gift.info.unique.get();
		switch (filter) {
		case 1: return !unique;
		case 2: return unique != nullptr;
		case 3: return CanSell(gift, now);
		case 4: return gift.hidden;
		}
		return true;
	}

	void load() {
		_loading = true;
		using Flag = MTPpayments_GetSavedStarGifts::Flag;
		_controller->session().api().request(MTPpayments_GetSavedStarGifts(
			MTP_flags(Flag()),
			_user->input(),
			MTP_int(0),
			MTP_string(_offset),
			MTP_int(kPerPage)
		)).done(crl::guard(this, [=](const MTPpayments_SavedStarGifts &result) {
			const auto &data = result.data();
			const auto owner = &_user->owner();
			owner->processUsers(data.vusers());
			owner->processChats(data.vchats());
			for (const auto &gift : data.vgifts().v) {
				if (auto parsed = Api::FromTL(_user, gift)) {
					_gifts.push_back(std::move(*parsed));
				}
			}
			const auto next = data.vnext_offset();
			if (next && !qs(*next).isEmpty() && _gifts.size() < kMaxGifts) {
				_offset = qs(*next);
				load();
			} else {
				_loading = false;
			}
			_count = int(_gifts.size());
			auto pinned = std::vector<GiftTypeStars>();
			for (const auto &gift : _gifts) {
				if (gift.pinned) {
					pinned.push_back(GiftTypeStars{
						.info = gift.info,
						.date = gift.date,
						.pinned = true,
						.mine = _user->isSelf(),
					});
				}
			}
			_pinned = std::move(pinned);
			layoutGrid();
			update();
		})).fail(crl::guard(this, [=] {
			_loading = false;
			update();
		})).send();
	}

	[[nodiscard]] int kGridTop() const {
		return Px(70) + Px(30) + Px(16);
	}

	[[nodiscard]] bool Found(const Data::SavedStarGift &gift) const {
		if (_query.isEmpty()) {
			return true;
		}
		auto text = QString();
		if (const auto unique = gift.info.unique.get()) {
			text += unique->title + ' ' + unique->model.name + ' '
				+ unique->pattern.name + ' ' + unique->backdrop.name
				+ u" #"_q + QString::number(unique->number);
		}
		if (gift.fromId && !gift.anonymous) {
			if (const auto from = _user->owner().peerLoaded(gift.fromId)) {
				text += ' ' + from->name() + ' ' + from->username();
			}
		}
		text += ' ' + gift.message.text;
		return text.toLower().contains(_query);
	}

	void layoutGrid() {
		const auto now = base::unixtime::now();
		auto order = std::vector<int>();
		for (auto i = 0; i != int(_gifts.size()); ++i) {
			if (Matches(_gifts[i], _filter, now) && Found(_gifts[i])) {
				order.push_back(i);
			}
		}
		ranges::stable_sort(order, [&](int a, int b) {
			const auto &ga = _gifts[a];
			const auto &gb = _gifts[b];
			// The pinned ones first, as in Telegram.
			if (ga.pinned != gb.pinned) {
				return ga.pinned;
			}
			switch (_sort) {
			case 1: return ga.date < gb.date;
			case 2: {
				const auto va = (ga.info.unique ? 1'000'000'000LL : 0) + ga.info.stars;
				const auto vb = (gb.info.unique ? 1'000'000'000LL : 0) + gb.info.stars;
				return va > vb;
			}
			}
			return ga.date > gb.date;
		});
		// As the AdaptiveGrid of the TG Check app: the columns fill the
		// width, at least 172 px each, 14 px apart.
		const auto gap = Px(14);
		const auto width = _scroll->width() - Px(14);
		const auto perRow = std::max(1, (width + gap) / (Px(172) + gap));
		const auto cell = (width - gap * (perRow - 1)) / perRow;
		// As the GiftCard of the TG Check app: the picture is a square of
		// the card width with an 8 px margin, the button fills it.
		const auto imageWidth = cell - Px(16);
		const auto imageHeight = imageWidth;
		_delegate.setSize(QSize(imageWidth, imageHeight));
		const auto height = Px(8) + imageHeight + Px(10) + Px(46);
		while (_buttons.size() < order.size()) {
			const auto button = Ui::CreateChild<GiftCard>(_grid.get(), &_delegate);
			button->show();
			_buttons.push_back(button);
		}
		for (auto i = 0; i != int(_buttons.size()); ++i) {
			const auto button = _buttons[i];
			if (i >= int(order.size())) {
				button->hide();
				continue;
			}
			const auto &gift = _gifts[order[i]];
			auto sender = (PeerData*)nullptr;
			if (!gift.anonymous && gift.fromId) {
				sender = _user->owner().peerLoaded(gift.fromId);
			}
			button->setGift(gift, sender, GiftTypeStars{
				.info = gift.info,
				.date = gift.date,
				.pinned = gift.pinned,
				.hidden = gift.hidden,
				.mine = _user->isSelf(),
			});
			const auto x = (i % perRow) * (cell + gap);
			const auto y = (i / perRow) * (height + gap);
			button->setGeometry(x, y, cell, height);
			button->show();
			const auto saved = gift;
			button->setClickedCallback([=] {
				::Settings::ShowSavedStarGiftBox(_controller, _user, saved);
			});
		}
		const auto rows = (int(order.size()) + perRow - 1) / perRow;
		_grid->resize(width, std::max(1, rows * (height + gap)));
	}

	const not_null<SessionController*> _controller;
	const not_null<UserData*> _user;
	CardGiftDelegate _delegate;
	object_ptr<Ui::InputField> _search;
	QString _query;
	object_ptr<Ui::ScrollArea> _scroll;
	const not_null<Ui::RpWidget*> _grid;
	std::vector<not_null<GiftCard*>> _buttons;
	std::vector<Data::SavedStarGift> _gifts;
	QString _offset;
	bool _loading = false;
	rpl::variable<int> _count = 0;
	rpl::variable<std::vector<GiftTypeStars>> _pinned;
	int _filter = 0;
	int _sort = 0;
	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);

};

class ProfilePage final : public Ui::RpWidget {
public:
	ProfilePage(
		QWidget *parent,
		not_null<SessionController*> controller,
		not_null<UserData*> user)
	: RpWidget(parent)
	, _controller(controller)
	, _user(user)
	, _scroll(this)
	, _card(_scroll->setOwnedWidget(object_ptr<ProfileCard>(_scroll.data(), controller, user)))
	, _gifts(this, controller, user) {
		setObjectName(u"tgcheck_profile_page"_q);
		setMouseTracking(true);
		_gifts->countValue() | rpl::on_next([=](int count) {
			_card->setGiftsCount(count);
		}, lifetime());
		_gifts->pinnedValue(
		) | rpl::on_next([=](std::vector<GiftTypeStars> gifts) {
			_card->setPinnedGifts(std::move(gifts));
		}, lifetime());
		_card->contentHeightValue() | rpl::on_next([=] {
			resizeCard();
		}, lifetime());
	}

	[[nodiscard]] not_null<UserData*> user() const {
		return _user;
	}

	// A section of Telegram (the stories, the archive) in the place of the
	// gifts, with its own head; "back" brings the gifts again.
	void showInner(std::shared_ptr<Info::Memento> memento) {
		_inner.destroy();
		_innerMemento = std::move(memento);
		_inner.create(
			this,
			_controller,
			Info::Wrap::Narrow,
			_innerMemento.get());
		_inner->setGeometry(_gifts->geometry());
		_inner->show();
		_inner->raise();
		_gifts->hide();
	}

	bool closeInner() {
		if (!_inner) {
			return false;
		} else if (_inner->showBackFromStackInternal(SectionShow())) {
			return true;
		}
		_inner.destroy();
		_innerMemento = nullptr;
		_gifts->show();
		return true;
	}

	[[nodiscard]] bool innerShown() const {
		return _inner != nullptr;
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		const auto cardWidth = std::min(Px(370), width() / 3);
		// The title is the head of the left card: both cards from the top.
		const auto top = Px(52);
		_leftCard = QRect(0, 0, cardWidth, height());
		_action = QRect(
			_leftCard.x() + Px(14),
			_leftCard.bottom() - Px(54),
			_leftCard.width() - Px(28),
			Px(42));
		_scroll->setGeometry(0, top + Px(6), cardWidth, _action.y() - Px(10) - (top + Px(6)));
		{
			auto path = QPainterPath();
			path.addRoundedRect(
				QRectF(0, -Px(6), _scroll->width(), _scroll->height() + Px(6) + Px(20)),
				Px(14),
				Px(14));
			_scroll->setMask(QRegion(path.toFillPolygon().toPolygon()));
		}
		resizeCard();
		_gifts->setGeometry(cardWidth + Px(18), 0, width() - cardWidth - Px(18), height());
		if (_inner) {
			_inner->setGeometry(_gifts->geometry());
		}
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.fillRect(e->rect(), CardsOuterColor());
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(_leftCard), Px(14), Px(14));
		// The bottom of the left panel, under a thin line.
		p.setBrush(st::windowBgOver);
		p.drawRect(QRect(_leftCard.x(), _action.y() - Px(8), _leftCard.width(), Px(1)));
		{
			const auto self = _user->isSelf();
			const auto over = _action.contains(_mouse);
			if (over) {
				p.setBrush(st::windowBgOver);
				p.drawRoundedRect(QRectF(_action), Px(10), Px(10));
			}
			const auto &icon = self ? st::menuIconLeave : st::menuIconChatBubble;
			const auto font = FontOf(st::semiboldFont, 13);
			const auto text = self ? Window::Tr(u"Выйти из аккаунта"_q) : Window::Tr(u"Открыть чат"_q);
			const auto full = icon.width() + Px(10) + QFontMetrics(font).horizontalAdvance(text);
			const auto x = _action.x() + (_action.width() - full) / 2;
			const auto color = self ? st::attentionButtonFg->c : st::windowActiveTextFg->c;
			icon.paint(p, x, _action.y() + (_action.height() - icon.height()) / 2, width(), color);
			p.setPen(color);
			p.setFont(font);
			p.drawText(
				QRect(x + icon.width() + Px(10), _action.y(), full, _action.height()),
				Qt::AlignLeft | Qt::AlignVCenter,
				text);
		}
		auto left = _leftCard.x() + Px(18);
		if (!_user->isSelf()) {
			// Back to the chats.
			_back = QRect(_leftCard.x() + Px(10), Px(10), Px(36), Px(32));
			p.setPen(Qt::NoPen);
			p.setBrush(_back.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
			p.drawRoundedRect(QRectF(_back), Px(10), Px(10));
			auto pen = QPen(st::windowBoldFg, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			p.setPen(pen);
			const auto c = QPointF(_back.center()) + QPointF(0.5, 0.5);
			p.drawLine(c + QPointF(Px(3), -Px(6)), c + QPointF(-Px(3), 0));
			p.drawLine(c + QPointF(-Px(3), 0), c + QPointF(Px(3), Px(6)));
			left = _back.right() + Px(12);
		}
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 18));
		p.drawText(QRect(left, 0, _leftCard.right() - left, Px(52)), Qt::AlignLeft | Qt::AlignVCenter,
			_user->isSelf() ? Window::Tr(u"Мой профиль"_q) : Window::Tr(u"Профиль"_q));
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		setCursor((_back.contains(_mouse) || _action.contains(_mouse))
			? style::cur_pointer
			: style::cur_default);
		update(_back);
		update(_action);
	}

	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		update(_action);
		update(_back);
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		} else if (_back.contains(e->pos())) {
			HideProfilePage(_controller);
		} else if (_action.contains(e->pos())) {
			if (_user->isSelf()) {
				Core::App().logoutWithChecks(&_controller->session().account());
			} else {
				HideProfilePage(_controller);
				_controller->showPeerHistory(_user);
			}
		}
	}

private:
	object_ptr<Info::WrapWidget> _inner = { nullptr };
	std::shared_ptr<Info::Memento> _innerMemento;

	void resizeCard() {
		const auto height = std::max(_scroll->height(), _card->contentHeightValueNow());
		_card->resize(_scroll->width(), height);
	}

	const not_null<SessionController*> _controller;
	const not_null<UserData*> _user;
	object_ptr<Ui::ScrollArea> _scroll;
	const not_null<ProfileCard*> _card;
	object_ptr<GiftsCard> _gifts;
	QRect _back;
	QRect _leftCard;
	QRect _action;
	QPoint _mouse = QPoint(-1, -1);

};

[[nodiscard]] QWidget *FindPage(not_null<SessionController*> controller) {
	if (!controller->widget()->sessionContent()) {
		return nullptr;
	}
	return controller->content()->findChild<QWidget*>(
		u"tgcheck_profile_page"_q,
		Qt::FindDirectChildrenOnly);
}

void Relayout(not_null<SessionController*> controller) {
	const auto main = controller->content();
	main->resize(main->width() + 1, main->height());
	main->resize(main->width() - 1, main->height());
}


void ShowStoriesInPage(
		not_null<SessionController*> controller,
		not_null<UserData*> user,
		int albumId) {
	const auto page = static_cast<ProfilePage*>(FindPage(controller));
	if (page && !page->isHidden() && page->user() == user) {
		LOG(("TG Check: stories %1 in the profile page").arg(albumId));
		page->showInner(Info::Stories::Make(user, albumId));
	} else {
		controller->showSection(Info::Stories::Make(user, albumId));
	}
}
} // namespace

void ShowProfilePage(not_null<SessionController*> controller) {
	ShowUserProfilePage(controller, controller->session().user());
}

void ShowUserProfilePage(
		not_null<SessionController*> controller,
		not_null<UserData*> user) {
	if (!controller->widget()->sessionContent()) {
		return;
	}
	auto page = static_cast<ProfilePage*>(FindPage(controller));
	// As the profile of Telegram: each opening shows it as it is now (the
	// full info, the gifts, the stories asked again); only a page shown
	// right now for the same user stays.
	if (page && (page->user() != user || page->isHidden())) {
		delete page;
		page = nullptr;
	}
	controller->session().api().requestFullPeer(user);
	if (!page) {
		page = Ui::CreateChild<ProfilePage>(
			controller->content().get(),
			controller,
			user);
	}
	page->show();
	page->raise();
	Relayout(controller);
}

void HideProfilePage(not_null<SessionController*> controller) {
	if (const auto page = FindPage(controller)) {
		if (!page->isHidden()) {
			// The keys off the page first (else Qt gave them to the search
			// of the chats).
			if (const auto focused = QApplication::focusWidget()) {
				if (page->isAncestorOf(focused)) {
					controller->widget()->setFocus();
				}
			}
			page->hide();
			Relayout(controller);
			// The chat is seen again: what is in it is read now.
			crl::on_main(controller, [=] {
				controller->widget()->checkActivation();
				RestoreFocusAfterOverlay(controller);
			});
		}
	}
}

bool ShowInProfilePage(
		not_null<SessionController*> controller,
		const std::shared_ptr<Window::SectionMemento> &memento,
		const Window::SectionShow &params) {
	// The stories of the user of the page open in the page; anything
	// else gives the place to itself.
	if (!ProfilePageShown(controller)) {
		return false;
	}
	const auto page = static_cast<ProfilePage*>(FindPage(controller));
	const auto info = std::dynamic_pointer_cast<Info::Memento>(memento);
	const auto stories = (info && info->stackSize() > 0)
		? dynamic_cast<Info::Stories::Memento*>(info->content().get())
		: nullptr;
	if (stories && stories->peer() == page->user().get()) {
		page->showInner(info);
		return true;
	}
	HideProfilePage(controller);
	return false;
}

bool CloseProfileInner(not_null<SessionController*> controller) {
	if (!ProfilePageShown(controller)) {
		return false;
	}
	const auto page = static_cast<ProfilePage*>(FindPage(controller));
	return page->closeInner();
}

bool ProfilePageShown(not_null<SessionController*> controller) {
	const auto page = FindPage(controller);
	return page && !page->isHidden();
}

} // namespace Window
