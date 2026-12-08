/*
TG Check: the vault of the deleted and edited messages (see the header).
*/
#include "window/window_vault.h"
#include "window/window_lang.h"

#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "ui/chat/chat_style.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "base/unixtime.h"
#include "base/timer.h"
#include "settings.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/labels.h"
#include "ui/abstract_button.h"
#include "ui/painter.h"
#include "ui/vertical_list.h"
#include "styles/style_layers.h"
#include "styles/style_boxes.h"
#include "styles/style_basic.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSettings>

#include <windows.h>
#include <dpapi.h>

#pragma comment(lib, "crypt32.lib")

namespace Window::Vault {
namespace {

constexpr auto kMaxDeletedPerChat = 500;
constexpr auto kMaxEditsPerMessage = 20;

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/tgcheck_vault"_q;
}

[[nodiscard]] QString FileFor(PeerId peer) {
	return Folder() + u"/%1.dat"_q.arg(peer.value);
}

// Encrypted for this Windows user, as the cache of the TG Check app.
[[nodiscard]] QByteArray Protect(const QByteArray &data, bool encrypt) {
	auto in = DATA_BLOB{ DWORD(data.size()), (BYTE*)data.data() };
	auto out = DATA_BLOB{ 0, nullptr };
	static auto entropyBytes = QByteArray("TgCheck.Vault.v1");
	auto entropy = DATA_BLOB{
		DWORD(entropyBytes.size()),
		(BYTE*)entropyBytes.data() };
	const auto ok = encrypt
		? CryptProtectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)
		: CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
	if (!ok) {
		return QByteArray();
	}
	const auto result = QByteArray((const char*)out.pbData, int(out.cbData));
	LocalFree(out.pbData);
	return result;
}

struct Chat {
	std::vector<Deleted> deleted;
	base::flat_map<MsgId, std::vector<Edit>> edits;
	bool loaded = false;
	bool dirty = false;
};

struct State {
	base::flat_map<PeerId, Chat> chats;
	// The deleted ones still shown in the feed (this run of the app).
	base::flat_set<FullMsgId> shownDeleted;
	// Not a static QObject: those die after the application at the exit.
	base::Timer *saveTimer = nullptr;
	std::optional<bool> enabled;
};

[[nodiscard]] State &Current() {
	static auto result = State();
	return result;
}

void SaveDirty() {
	QDir().mkpath(Folder());
	for (auto &[peer, chat] : Current().chats) {
		if (!chat.dirty) {
			continue;
		}
		chat.dirty = false;
		auto deleted = QJsonArray();
		for (const auto &d : chat.deleted) {
			deleted.push_back(QJsonObject{
				{ u"id"_q, double(d.id.bare) },
				{ u"from"_q, d.from },
				{ u"text"_q, d.text },
				{ u"date"_q, double(d.date) },
				{ u"deleted"_q, double(d.deletedAt) },
			});
		}
		auto edits = QJsonObject();
		for (const auto &[id, list] : chat.edits) {
			auto versions = QJsonArray();
			for (const auto &e : list) {
				versions.push_back(QJsonObject{
					{ u"at"_q, double(e.at) },
					{ u"text"_q, e.text },
				});
			}
			edits.insert(QString::number(id.bare), versions);
		}
		const auto json = QJsonDocument(QJsonObject{
			{ u"deleted"_q, deleted },
			{ u"edits"_q, edits },
		}).toJson(QJsonDocument::Compact);
		auto file = QFile(FileFor(peer));
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(Protect(json, true));
		}
	}
}

void ScheduleSave() {
	auto &state = Current();
	if (!state.saveTimer) {
		state.saveTimer = new base::Timer(SaveDirty);
		// The rest is written before the quit.
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
			SaveDirty();
		});
	}
	if (!state.saveTimer->isActive()) {
		state.saveTimer->callOnce(1500);
	}
}

[[nodiscard]] Chat &ChatFor(PeerId peer) {
	auto &chat = Current().chats[peer];
	if (chat.loaded) {
		return chat;
	}
	chat.loaded = true;
	auto file = QFile(FileFor(peer));
	if (!file.open(QIODevice::ReadOnly)) {
		return chat;
	}
	const auto json = QJsonDocument::fromJson(Protect(file.readAll(), false)).object();
	for (const auto &value : json.value(u"deleted"_q).toArray()) {
		const auto o = value.toObject();
		chat.deleted.push_back(Deleted{
			.id = MsgId(int64(o.value(u"id"_q).toDouble())),
			.from = o.value(u"from"_q).toString(),
			.text = o.value(u"text"_q).toString(),
			.date = TimeId(o.value(u"date"_q).toDouble()),
			.deletedAt = TimeId(o.value(u"deleted"_q).toDouble()),
		});
	}
	const auto edits = json.value(u"edits"_q).toObject();
	for (auto i = edits.begin(); i != edits.end(); ++i) {
		auto &list = chat.edits[MsgId(i.key().toLongLong())];
		for (const auto &value : i.value().toArray()) {
			const auto o = value.toObject();
			list.push_back(Edit{
				.at = TimeId(o.value(u"at"_q).toDouble()),
				.text = o.value(u"text"_q).toString(),
			});
		}
	}
	return chat;
}

[[nodiscard]] QString TextOf(not_null<HistoryItem*> item) {
	const auto text = item->originalText().text;
	if (!text.isEmpty()) {
		return text;
	}
	// A media without a caption: what it is.
	return item->notificationText().text;
}

[[nodiscard]] QString When(TimeId time) {
	return base::unixtime::parse(time).toString(u"d MMM, HH:mm"_q);
}

// A row of the list of the deleted: who, when, the text; a click opens.
class DeletedRow final : public Ui::AbstractButton {
public:
	DeletedRow(QWidget *parent, Deleted data)
	: AbstractButton(parent)
	, _data(std::move(data)) {
		setCursor(style::cur_pointer);
		_text.setText(st::defaultTextStyle, _data.text);
	}

	int resizeGetHeight(int newWidth) override {
		const auto inner = newWidth - Px(24);
		return Px(10) + st::normalFont->height + Px(4)
			+ std::min(_text.countHeight(inner), st::normalFont->height * 4)
			+ Px(10);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = Painter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(isOver() ? st::windowBgOver : st::windowBgRipple);
		p.drawRoundedRect(QRectF(rect()).adjusted(0, Px(2), 0, -Px(2)), Px(10), Px(10));
		const auto inner = width() - Px(24);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(Px(12), Px(10), inner, st::normalFont->height),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(_data.from, inner / 2));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(Px(12), Px(10), inner, st::normalFont->height),
			Qt::AlignRight | Qt::AlignVCenter,
			Window::Tr(u"удалено "_q) + When(_data.deletedAt));
		p.setPen(st::windowFg);
		_text.drawElided(p, Px(12), Px(10) + st::normalFont->height + Px(4), inner, 4);
	}

	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	const Deleted _data;
	Ui::Text::String _text;

};

} // namespace

bool Enabled() {
	auto &state = Current();
	if (!state.enabled) {
		state.enabled = QSettings(
			cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
			QSettings::IniFormat).value(u"vault_enabled"_q, true).toBool();
	}
	return *state.enabled;
}

void SetEnabled(bool enabled) {
	Current().enabled = enabled;
	QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat).setValue(u"vault_enabled"_q, enabled);
}

bool KeepDeleted(not_null<HistoryItem*> item) {
	if (!Enabled()
		|| item->isService()
		|| item->isLocal()
		|| !item->isRegular()) {
		return false;
	}
	const auto peer = item->history()->peer->id;
	auto &chat = ChatFor(peer);
	const auto from = item->displayFrom()
		? item->displayFrom()->name()
		: item->from()->name();
	chat.deleted.push_back(Deleted{
		.id = item->id,
		.from = item->out() ? Window::Tr(u"Вы"_q) : from,
		.text = TextOf(item),
		.date = item->date(),
		.deletedAt = base::unixtime::now(),
	});
	if (chat.deleted.size() > kMaxDeletedPerChat) {
		chat.deleted.erase(chat.deleted.begin());
	}
	chat.dirty = true;
	ScheduleSave();
	Current().shownDeleted.emplace(item->fullId());
	return true;
}

bool IsDeleted(not_null<const HistoryItem*> item) {
	return Current().shownDeleted.contains(item->fullId());
}

void PaintElement(
		Painter &p,
		not_null<HistoryView::Element*> view,
		const Ui::ChatPaintContext &context) {
	if (!IsDeleted(view->data())) {
		view->draw(p, context);
		return;
	}
	// Into an image first: the parts of a message set their own opacity,
	// the painter's one would not hold for all of them.
	const auto clip = context.clip.intersected(
		QRect(0, 0, view->width(), view->height()));
	if (clip.isEmpty()) {
		return;
	}
	const auto ratio = style::DevicePixelRatio();
	auto image = QImage(
		clip.size() * ratio,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	image.fill(Qt::transparent);
	{
		auto q = Painter(&image);
		q.translate(-clip.topLeft());
		view->draw(q, context);
	}
	const auto opacity = p.opacity();
	p.setOpacity(opacity * 0.55);
	p.drawImage(clip.topLeft(), image);
	p.setOpacity(opacity);
}

void RememberEdit(not_null<HistoryItem*> item, const QString &oldText) {
	if (!Enabled() || oldText.isEmpty() || item->isService()) {
		return;
	}
	auto &chat = ChatFor(item->history()->peer->id);
	auto &list = chat.edits[item->id];
	if (!list.empty() && list.back().text == oldText) {
		return;
	}
	list.push_back(Edit{
		.at = base::unixtime::now(),
		.text = oldText,
	});
	if (list.size() > kMaxEditsPerMessage) {
		list.erase(list.begin());
	}
	chat.dirty = true;
	ScheduleSave();
}

std::vector<Edit> Edits(not_null<const HistoryItem*> item) {
	auto &chat = ChatFor(item->history()->peer->id);
	const auto i = chat.edits.find(item->id);
	return (i != end(chat.edits)) ? i->second : std::vector<Edit>();
}

std::vector<Deleted> DeletedIn(not_null<PeerData*> peer) {
	auto result = ChatFor(peer->id).deleted;
	ranges::reverse(result);
	return result;
}

void ShowDeletedBox(
		not_null<PeerData*> peer,
		Fn<void(MsgId)> open,
		Fn<void(object_ptr<Ui::BoxContent>)> show) {
	const auto list = DeletedIn(peer);
	show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"Удалённые сообщения"_q)));
		box->setWidth(Px(440));
		if (list.empty()) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(Window::Tr(u"В этом чате удалённых сообщений нет. TGMusic сохраняет сообщения, которые удалили при открытом приложении."_q)),
				st::boxLabel));
		}
		for (const auto &deleted : list) {
			const auto row = box->addRow(
				object_ptr<DeletedRow>(box, deleted),
				style::margins(
					st::boxRowPadding.left(),
					0,
					st::boxRowPadding.right(),
					Px(4)));
			const auto id = deleted.id;
			row->setClickedCallback([=] {
				box->closeBox();
				open(id);
			});
		}
		box->addButton(rpl::single(Window::Tr(u"Закрыть"_q)), [=] { box->closeBox(); });
	}));
}

object_ptr<Ui::BoxContent> EditsBox(not_null<HistoryItem*> item) {
	auto versions = std::vector<std::pair<QString, QString>>();
	versions.emplace_back(Window::Tr(u"Сейчас"_q), item->originalText().text);
	auto edits = Edits(item);
	ranges::reverse(edits);
	for (const auto &edit : edits) {
		versions.emplace_back(Window::Tr(u"До правки "_q) + When(edit.at), edit.text);
	}
	return Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"История правок"_q)));
		box->setWidth(Px(440));
		for (const auto &[when, text] : versions) {
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(when),
				st::boxDividerLabel));
			box->addRow(
				object_ptr<Ui::FlatLabel>(box, rpl::single(text), st::boxLabel),
				style::margins(
					st::boxRowPadding.left(),
					Px(2),
					st::boxRowPadding.right(),
					Px(12)));
		}
		box->addButton(rpl::single(Window::Tr(u"Закрыть"_q)), [=] { box->closeBox(); });
	});
}

void Clear() {
	auto &state = Current();
	state.chats.clear();
	state.shownDeleted.clear();
	QDir(Folder()).removeRecursively();
}

} // namespace Window::Vault
