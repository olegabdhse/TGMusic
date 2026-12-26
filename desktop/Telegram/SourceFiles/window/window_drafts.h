/*
TG Check: the branches of drafts in a chat, kept only on this computer.

Over the field a bar: "+ Создать черновик" and up to five drafts. A draft
chosen, the chat is in the draft mode: everything sent with Telegram's own
field (text, files, albums, voice and video messages, stickers, GIFs) goes
into the draft instead of the chat, nothing reaches the server. The draft is
shown over the chat as real messages of Telegram, as the scheduled ones are,
and is sent (all or one by one) or deleted from there.
*/
#pragma once

#include "ui/effects/animations.h"

class History;
class HistoryItem;
class DocumentData;
class PhotoData;
class PeerData;
struct FilePrepareResult;

namespace Iv {
struct RichPage;
} // namespace Iv

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Media::Audio {
class Track;
} // namespace Media::Audio

namespace Window {
class SessionController;
} // namespace Window

namespace Window::Drafts {

// The hooks of the sending: true when taken into the draft of the chat.
[[nodiscard]] bool CaptureText(
	not_null<History*> history,
	const TextWithTags &text);
[[nodiscard]] bool CaptureDocument(
	not_null<History*> history,
	not_null<DocumentData*> document);
[[nodiscard]] bool CaptureFile(
	not_null<History*> history,
	const std::shared_ptr<FilePrepareResult> &file);
[[nodiscard]] bool CapturePhoto(
	not_null<History*> history,
	not_null<PhotoData*> photo);
// A poll: its InputMedia (serialized) and the text.
[[nodiscard]] bool CapturePoll(
	not_null<History*> history,
	const QByteArray &inputMedia,
	const TextWithEntities &text);

// The attachments left in the box of the files (the chat changed, the box
// closed not by "Отмена"): a new draft of the chat, over the limit too.
void SaveAbandonedFiles(
	not_null<PeerData*> peer,
	const std::vector<QString> &paths,
	const std::vector<QByteArray> &contents,
	const std::vector<QString> &names,
	const std::vector<bool> &photos,
	const TextWithTags &caption,
	bool group);

// A draft of TG Check is open in the chat (no articles then: the menu has
// no item of them, an article is held back).
[[nodiscard]] bool InDraftMode(PeerId peer);
// A message of the open draft is being edited.
[[nodiscard]] bool EditingPart(PeerId peer);
// The words of the empty field while a draft is open (empty: the usual ones).
[[nodiscard]] QString FieldHint(PeerId peer);
// A message of the preview of a draft (played, opened as a real one).
[[nodiscard]] bool IsPreviewItem(FullMsgId id);
[[nodiscard]] bool BlockRich(not_null<History*> history);

// The last guard, for any other kind of message: in the draft mode nothing
// goes to the chat (true: held back, its local message removed).
[[nodiscard]] bool BlockSend(not_null<History*> history, uint64 randomId);

// A TL object as bytes and back (to keep a poll or an article in a draft).
template <typename Type>
[[nodiscard]] QByteArray SerializeTL(const Type &value) {
	auto buffer = mtpBuffer();
	value.write(buffer);
	return QByteArray(
		reinterpret_cast<const char*>(buffer.constData()),
		buffer.size() * sizeof(mtpPrime));
}
template <typename Type>
[[nodiscard]] std::optional<Type> DeserializeTL(const QByteArray &bytes) {
	auto from = reinterpret_cast<const mtpPrime*>(bytes.constData());
	const auto end = from + bytes.size() / sizeof(mtpPrime);
	auto result = Type();
	if (!result.read(from, end)) {
		return std::nullopt;
	}
	return result;
}

class Bar;
class Preview;
class Trim;

class Panel final {
public:
	Panel(
		not_null<Ui::RpWidget*> parent,
		not_null<SessionController*> controller,
		not_null<QWidget*> scroll,
		Fn<void()> relayout);
	~Panel();

	// The chat shown and whether one can write there now.
	void setHistory(History *history, bool canSend);

	// The height the bar takes over the field (0 when hidden).
	[[nodiscard]] int barHeight() const;

	// Kept for the callers (the drafts are saved as they change).
	void saveOpen();

	// Gives the focus back to the usual field.
	Fn<void()> focusField;
	// The usual field and its attaching, for editing a part of a draft.
	Fn<void(const TextWithTags&)> setFieldText;
	Fn<void(const QStringList&)> attachFiles;
	Fn<void()> modeChanged;
	Fn<void()> hintChanged;

private:
	void refresh();
	void place();
	void activate(int id); // 0: a new draft; -1: the mode off.
	void toggleVoice(const QString &path);
	void editPart(int index, HistoryItem *item);

	const not_null<Ui::RpWidget*> _parent;
	const not_null<SessionController*> _controller;
	const not_null<QWidget*> _scroll;
	const Fn<void()> _relayout;
	History *_history = nullptr;
	bool _canSend = false;
	std::unique_ptr<Bar> _bar;
	std::unique_ptr<Preview> _preview;
	std::unique_ptr<Trim> _trim;
	std::unique_ptr<::Media::Audio::Track> _voice;
	QString _voicePath;
	int _shownHeight = 0;
	bool _barStacked = false;
	bool _inMode = false;
	bool _previewStacked = false;
	bool _previewHiding = false;
	Ui::Animations::Simple _previewAnimation;
	rpl::lifetime _lifetime;

};

} // namespace Window::Drafts
