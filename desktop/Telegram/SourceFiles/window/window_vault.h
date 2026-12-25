/*
TG Check: the vault of the TG Check app - the messages deleted by the others
and the previous texts of the edited ones. Telegram tells about a deletion
only by the number, so the message is kept the moment it goes away: it
stays in the feed marked "удалено" while the app runs, and in the list of
the deleted of its chat after that. The files are in tdata/tgcheck_vault,
encrypted for this Windows user (DPAPI), as the cache of the TG Check app.
*/
#pragma once

#include "base/object_ptr.h"

class History;
class HistoryItem;
class PeerData;
class QPainter;

namespace HistoryView {
class Element;
} // namespace HistoryView

namespace Main {
class Session;
} // namespace Main

namespace Ui {
struct ChatPaintContext;
} // namespace Ui

namespace Ui {
class BoxContent;
} // namespace Ui

namespace Window::Vault {

struct Deleted {
	MsgId id = 0;
	QString from;
	QString text;
	TimeId date = 0;
	TimeId deletedAt = 0;
	uint64 user = 0; // The account it was in.
	QByteArray tl; // The message itself, for the feed.
};

struct Edit {
	TimeId at = 0;
	QString text;
};

[[nodiscard]] bool Enabled();
void SetEnabled(bool enabled);

// The item is deleted by the server: kept (true) or let go (false).
[[nodiscard]] bool KeepDeleted(not_null<HistoryItem*> item);
[[nodiscard]] bool IsDeleted(not_null<const HistoryItem*> item);

// A message came or was changed: remembered on the disk, so
// one deleted later is kept even when it is not in the memory any more
// (after a restart of the app).
void Arrived(
	not_null<Main::Session*> session,
	const MTPMessage &message,
	bool edited = false);

// The server deleted messages the app has not loaded. No peer: a private
// chat or a small group, their numbers are common for the account.
void DeletedUnloaded(
	not_null<Main::Session*> session,
	PeerId channel,
	const std::vector<MsgId> &ids);

// The loaded part of a chat with its deleted messages in their places.
[[nodiscard]] QVector<MTPMessage> WithDeleted(
	not_null<History*> history,
	const QVector<MTPMessage> &slice,
	MsgId after,
	MsgId before);

// Deleted by the user here: it does not come back to the feed.
void Forget(not_null<HistoryItem*> item);
void ForgetFeed(not_null<History*> history); // The chat was cleared.

// Draws a message; the deleted one kept here is half see-through.
void PaintElement(
	QPainter &p,
	not_null<HistoryView::Element*> view,
	const Ui::ChatPaintContext &context);

// The text of the item is going to change.
void RememberEdit(not_null<HistoryItem*> item, const QString &oldText);
[[nodiscard]] std::vector<Edit> Edits(not_null<const HistoryItem*> item);

[[nodiscard]] std::vector<Deleted> DeletedIn(not_null<PeerData*> peer);

// The list of the deleted of the chat, a click opens the message.
void ShowDeletedBox(not_null<PeerData*> peer, Fn<void(MsgId)> open, Fn<void(object_ptr<Ui::BoxContent>)> show);
// The versions of the text of the item.
[[nodiscard]] object_ptr<Ui::BoxContent> EditsBox(not_null<HistoryItem*> item);

// Everything kept: removed.
void Clear();

} // namespace Window::Vault
