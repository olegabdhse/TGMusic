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

class HistoryItem;
class PeerData;
class Painter;

namespace HistoryView {
class Element;
} // namespace HistoryView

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

// Draws a message; the deleted one kept here is half see-through.
void PaintElement(
	Painter &p,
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
