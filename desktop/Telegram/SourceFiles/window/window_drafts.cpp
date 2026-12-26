/*
TG Check: the branches of drafts in a chat, see window_drafts.h.
*/
#include "window/window_drafts.h"

#include "api/api_common.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "api/api_polls.h"
#include "api/api_todo_lists.h"
#include "core/shortcuts.h"
#include "iv/editor/iv_editor_session.h"
#include "media/audio/media_audio_capture.h"
#include "media/audio/media_audio_edit.h"
#include "media/audio/media_audio_track.h"
#include "base/bytes.h"
#include "core/click_handler_types.h"
#include "core/file_utilities.h"
#include "data/data_todo_list.h"
#include "history/view/history_view_cursor_state.h"
#include "data/data_photo.h"
#include "media/media_video_encode.h"
#include "data/data_poll.h"
#include "data/data_media_types.h"
#include "iv/iv_data.h"
#include "iv/iv_rich_page.h"
#include "base/debug_log.h"
#include "base/call_delayed.h"
#include "base/event_filter.h"
#include "base/random.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/history_view_element.h"
#include "main/main_session.h"
#include "settings.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/path_shift_gradient.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/text/text_entity.h"
#include "ui/rp_widget.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/popup_menu.h"
#include "lang/lang_keys.h"
#include "styles/style_menu_icons.h"
#include "window/themes/window_theme.h"
#include "window/window_lang.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_widgets.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMimeDatabase>
#include <QtGui/QMouseEvent>

namespace Window::Drafts {
namespace {

constexpr auto kMaxDrafts = 5;

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QFont FontOf(const style::font &font, int size) {
	auto result = font->f;
	result.setPixelSize(Px(size));
	return result;
}

// One message of a draft, as it was "sent" in the draft mode.
struct Part {
	enum class Kind {
		Text,
		Media, // A file, a photo, a voice or a video message.
		Document, // A sticker or a GIF (they are on the server already).
		Photo, // A photo on the server already.
		Poll, // A poll: its InputMedia.
		Rich, // An article: its InputRichMessage.
	};
	Kind kind = Kind::Text;
	TextWithTags text; // The text, or the caption of a file.
	QString path; // The copy of the file in tdata.
	SendMediaType type = SendMediaType::File;
	uint64 groupId = 0; // One album: the same id.
	bool spoiler = false;
	QByteArray waveform; // Encoded, of a voice.
	crl::time duration = 0; // Of a voice or a video message.
	DocumentId documentId = 0;
	PhotoId photoId = 0;
	QByteArray tl; // The poll / the article as TL bytes.

	// While the app runs: what Telegram made of the file, for the preview.
	std::shared_ptr<FilePrepareResult> prepared;
};

struct Draft {
	int id = 0;
	std::vector<Part> parts;
};

// A file going through Telegram's preparing: for the preview of a draft
// (after a restart) or to the chat (the draft is sent).
struct Expected {
	PeerId peer = 0;
	int draftId = 0;
	int part = 0;
	QString path;
	QByteArray content;
	bool send = false;
};

struct Store {
	base::flat_map<PeerId, std::vector<Draft>> drafts;
	base::flat_set<PeerId> loaded;
	base::flat_map<PeerId, int> active; // The draft mode of a chat.
	std::vector<Expected> expected;
	base::flat_map<PeerId, int> passthrough; // Requests of a draft sent.
	// A part being edited: what is "sent" next takes its place (an album:
	// all of its files, one after another).
	struct Replace {
		int draftId = 0;
		int index = 0;
		int count = 0; // The parts replaced; 0 when the first one came.
		int insertAt = 0;
		uint64 groupId = 0;
	};
	base::flat_map<PeerId, Replace> replace;
	// The messages of the preview: the part each one shows.
	base::flat_map<FullMsgId, std::tuple<PeerId, int, int>> previewItems;
	rpl::event_stream<PeerId> changes;
	rpl::event_stream<PeerId> blocked;
	base::flat_set<QString> making; // The edited videos being written.
	bool sending = false;
};

// The place of a file on the servers is known to the document only.
template <auto Member>
struct DocumentDcAccess {
	friend int32 DocumentDc(const DocumentData &document) {
		return document.*Member;
	}
};
template struct DocumentDcAccess<&DocumentData::_dc>;
int32 DocumentDc(const DocumentData &document);

// A song of the draft whole: after a restart nothing else knows its file.
[[nodiscard]] QByteArray SongToTL(not_null<DocumentData*> document) {
	const auto song = document->song();
	const auto dc = DocumentDc(*document);
	if (!song || !dc) {
		return QByteArray();
	}
	return document->mtpInput().match([&](const MTPDinputDocument &data) {
		using Flag = MTPDdocumentAttributeAudio::Flag;
		auto attributes = QVector<MTPDocumentAttribute>{
			MTP_documentAttributeAudio(
				MTP_flags(Flag::f_title | Flag::f_performer),
				MTP_int(document->duration() / 1000),
				MTP_string(song->title),
				MTP_string(song->performer),
				MTPbytes()),
			MTP_documentAttributeFilename(MTP_string(document->filename())),
		};
		return SerializeTL<MTPDocument>(MTP_document(
			MTP_flags(0),
			data.vid(),
			data.vaccess_hash(),
			data.vfile_reference(),
			MTP_int(document->date),
			MTP_string(document->mimeString()),
			MTP_long(document->size),
			MTPVector<MTPPhotoSize>(),
			MTPVector<MTPVideoSize>(),
			MTP_int(dc),
			MTP_vector<MTPDocumentAttribute>(std::move(attributes))));
	}, [](const MTPDinputDocumentEmpty &) {
		return QByteArray();
	});
}

[[nodiscard]] not_null<DocumentData*> PartDocument(
		not_null<Main::Session*> session,
		const Part &part) {
	const auto result = session->data().document(part.documentId);
	if (!result->hasRemoteLocation() && !part.tl.isEmpty()) {
		if (const auto saved = DeserializeTL<MTPDocument>(part.tl)) {
			return session->data().processDocument(*saved);
		}
	}
	return result;
}

[[nodiscard]] Store &Instance() {
	static auto result = Store();
	return result;
}

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/tgcheck_drafts2/"_q;
}

[[nodiscard]] QString FilesFolder() {
	return Folder() + u"files/"_q;
}

[[nodiscard]] QString PathFor(PeerId peer) {
	return Folder() + QString::number(peer.value) + u".json"_q;
}

[[nodiscard]] QJsonArray TagsToJson(const TextWithTags &text) {
	auto result = QJsonArray();
	for (const auto &tag : text.tags) {
		result.push_back(QJsonArray{ tag.offset, tag.length, tag.id });
	}
	return result;
}

[[nodiscard]] TextWithTags TextFromJson(const QJsonObject &object) {
	auto result = TextWithTags();
	result.text = object.value(u"text"_q).toString();
	for (const auto &tag : object.value(u"tags"_q).toArray()) {
		const auto list = tag.toArray();
		if (list.size() == 3) {
			result.tags.push_back({
				list[0].toInt(),
				list[1].toInt(),
				list[2].toString(),
			});
		}
	}
	return result;
}

void Save(PeerId peer) {
	auto &store = Instance();
	const auto &drafts = store.drafts[peer];
	QDir().mkpath(Folder());
	if (drafts.empty()) {
		QFile::remove(PathFor(peer));
		return;
	}
	auto array = QJsonArray();
	for (const auto &draft : drafts) {
		auto parts = QJsonArray();
		for (const auto &part : draft.parts) {
			if (store.making.contains(part.path)) {
				continue; // No file yet, saved when it is written.
			}
			parts.push_back(QJsonObject{
				{ u"kind"_q, int(part.kind) },
				{ u"text"_q, part.text.text },
				{ u"tags"_q, TagsToJson(part.text) },
				{ u"path"_q, part.path },
				{ u"type"_q, int(part.type) },
				{ u"group"_q, QString::number(part.groupId) },
				{ u"spoiler"_q, part.spoiler },
				{ u"waveform"_q, QString::fromLatin1(part.waveform.toBase64()) },
				{ u"duration"_q, qint64(part.duration) },
				{ u"document"_q, QString::number(part.documentId) },
				{ u"photo"_q, QString::number(part.photoId) },
				{ u"tl"_q, QString::fromLatin1(part.tl.toBase64()) },
			});
		}
		array.push_back(QJsonObject{
			{ u"id"_q, draft.id },
			{ u"parts"_q, parts },
		});
	}
	auto file = QFile(PathFor(peer));
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		file.write(QJsonDocument(array).toJson(QJsonDocument::Compact));
	}
}

[[nodiscard]] std::vector<Draft> &Load(PeerId peer) {
	auto &store = Instance();
	auto &result = store.drafts[peer];
	if (store.loaded.contains(peer)) {
		return result;
	}
	store.loaded.emplace(peer);
	auto file = QFile(PathFor(peer));
	if (!file.open(QIODevice::ReadOnly)) {
		return result;
	}
	for (const auto &value : QJsonDocument::fromJson(file.readAll()).array()) {
		const auto object = value.toObject();
		auto draft = Draft{ .id = object.value(u"id"_q).toInt() };
		for (const auto &partValue : object.value(u"parts"_q).toArray()) {
			const auto p = partValue.toObject();
			auto part = Part();
			part.kind = Part::Kind(p.value(u"kind"_q).toInt());
			part.text = TextFromJson(p);
			part.path = p.value(u"path"_q).toString();
			part.type = SendMediaType(p.value(u"type"_q).toInt());
			part.groupId = p.value(u"group"_q).toString().toULongLong();
			part.spoiler = p.value(u"spoiler"_q).toBool();
			part.waveform = QByteArray::fromBase64(
				p.value(u"waveform"_q).toString().toLatin1());
			part.duration = crl::time(p.value(u"duration"_q).toInteger());
			part.documentId = p.value(u"document"_q).toString().toULongLong();
			part.photoId = p.value(u"photo"_q).toString().toULongLong();
			part.tl = QByteArray::fromBase64(p.value(u"tl"_q).toString().toLatin1());
			if (part.kind == Part::Kind::Rich) {
				continue; // The articles are not kept in the drafts any more.
			}
			if (part.kind == Part::Kind::Media && !QFile::exists(part.path)) {
				continue;
			}
			draft.parts.push_back(std::move(part));
		}
		if (draft.id > 0) {
			result.push_back(std::move(draft));
		}
	}
	return result;
}

[[nodiscard]] Draft *FindDraft(PeerId peer, int id) {
	auto &drafts = Load(peer);
	const auto i = ranges::find(drafts, id, &Draft::id);
	return (i != end(drafts)) ? &*i : nullptr;
}

[[nodiscard]] Draft *ActiveDraft(PeerId peer) {
	auto &store = Instance();
	const auto i = store.active.find(peer);
	return (i != end(store.active)) ? FindDraft(peer, i->second) : nullptr;
}

// A part into the draft: in its place when a part is being edited, else
// at the end.
void PutPart(PeerId peer, not_null<Draft*> draft, Part &&part) {
	auto &store = Instance();
	auto &parts = draft->parts;
	const auto i = store.replace.find(peer);
	if (i == end(store.replace) || i->second.draftId != draft->id) {
		parts.push_back(std::move(part));
		return;
	}
	auto &r = i->second;
	if (r.count > 0) {
		const auto from = std::clamp(r.index, 0, int(parts.size()));
		const auto till = std::clamp(r.index + r.count, from, int(parts.size()));
		parts.erase(begin(parts) + from, begin(parts) + till);
		r.groupId = part.groupId;
		parts.insert(begin(parts) + from, std::move(part));
		r.count = 0;
		r.insertAt = from + 1;
		if (!r.groupId) {
			store.replace.erase(i);
		}
	} else if (r.groupId && part.groupId == r.groupId) {
		const auto at = std::clamp(r.insertAt++, 0, int(parts.size()));
		parts.insert(begin(parts) + at, std::move(part));
	} else {
		store.replace.erase(i);
		parts.push_back(std::move(part));
	}
}

void Changed(PeerId peer) {
	Save(peer);
	Instance().changes.fire_copy(peer);
}

// The file kept in tdata: the copy of the file or its bytes.
[[nodiscard]] QString KeepFile(const std::shared_ptr<FilePrepareResult> &file) {
	QDir().mkpath(FilesFolder());
	const auto prefix = FilesFolder()
		+ QString::number(base::RandomValue<uint32>(), 16)
		+ '_';
	if (!file->filepath.isEmpty() && QFile::exists(file->filepath)) {
		const auto target = prefix + QFileInfo(file->filepath).fileName();
		return QFile::copy(file->filepath, target) ? target : QString();
	}
	if (file->content.isEmpty()) {
		return QString();
	}
	auto name = file->filename;
	if (name.isEmpty()) {
		const auto mime = QMimeDatabase().mimeTypeForName(file->filemime);
		name = u"file."_q + (mime.preferredSuffix().isEmpty()
			? u"bin"_q
			: mime.preferredSuffix());
	}
	const auto target = prefix + name;
	auto out = QFile(target);
	if (!out.open(QIODevice::WriteOnly)) {
		return QString();
	}
	out.write(file->content);
	return target;
}

[[nodiscard]] bool EditedVideo(const std::shared_ptr<FilePrepareResult> &file) {
	return file->videoSource || file->animationJob;
}

[[nodiscard]] bool StillMaking(const Draft &draft, const std::vector<int> &indices) {
	return ranges::any_of(indices, [&](int index) {
		return Instance().making.contains(draft.parts[index].path);
	});
}

[[nodiscard]] QString EditedVideoPath(
		const std::shared_ptr<FilePrepareResult> &file) {
	QDir().mkpath(FilesFolder());
	const auto name = QFileInfo(file->filename).completeBaseName();
	return FilesFolder()
		+ QString::number(base::RandomValue<uint32>(), 16)
		+ '_'
		+ (name.isEmpty() ? u"video"_q : name)
		+ u".mp4"_q;
}

void Replay(
	not_null<History*> history,
	int draftId,
	const std::vector<int> &indices,
	bool send);

// A video cut or changed in the editor: Telegram applies that only while
// uploading, the draft must keep the result, never the original.
void MakeEditedVideo(
		not_null<History*> history,
		int draftId,
		const std::shared_ptr<FilePrepareResult> &file,
		const QString &path) {
	const auto peer = history->peer->id;
	const auto weak = base::make_weak(&history->session());
	crl::async([=] {
		auto ready = false;
		if (const auto job = file->animationJob) {
			const auto result = Media::Encode::Run(Media::Encode::Job(*job));
			auto out = QFile(path);
			ready = !result.empty()
				&& out.open(QIODevice::WriteOnly)
				&& (out.write(result.bytes) == result.bytes.size());
		} else {
			const auto result = Media::Encode::TranscodeVideo(
				*file->videoSource);
			ready = !result.empty() && QFile::rename(result.path, path);
			if (!ready && !result.empty()) {
				QFile::remove(result.path);
			}
		}
		crl::on_main([=] {
			auto &store = Instance();
			store.making.remove(path);
			const auto draft = FindDraft(peer, draftId);
			const auto i = draft
				? ranges::find(draft->parts, path, &Part::path)
				: std::vector<Part>::iterator();
			if (!draft || i == end(draft->parts)) {
				QFile::remove(path); // Removed from the draft meanwhile.
				return;
			}
			LOG(("TG Check drafts: an edited video %1"
				).arg(ready ? u"written"_q : u"failed"_q));
			if (!ready) {
				QFile::remove(path);
				draft->parts.erase(i);
				Changed(peer);
				store.blocked.fire_copy(peer);
				return;
			}
			const auto index = int(i - begin(draft->parts));
			Changed(peer);
			if (const auto session = weak.get()) {
				// Prepared again from the written file for the preview.
				Replay(session->data().history(peer), draftId, { index }, false);
			}
		});
	});
}

// The length and the wave of a voice / video message from its document.
void ReadAudio(const MTPDocument &document, Part &part) {
	document.match([&](const MTPDdocument &data) {
		for (const auto &attribute : data.vattributes().v) {
			attribute.match([&](const MTPDdocumentAttributeAudio &audio) {
				part.duration = crl::time(audio.vduration().v) * 1000;
				if (const auto wave = audio.vwaveform()) {
					part.waveform = wave->v;
				}
			}, [&](const MTPDdocumentAttributeVideo &video) {
				part.duration = crl::time(video.vduration().v * 1000.);
			}, [](const auto &) {});
		}
	}, [](const auto &) {});
}

[[nodiscard]] bool SameFile(
		const Expected &expected,
		const std::shared_ptr<FilePrepareResult> &file) {
	if (!expected.path.isEmpty()) {
		return (QFileInfo(file->filepath).absoluteFilePath()
			== QFileInfo(expected.path).absoluteFilePath());
	}
	return !expected.content.isEmpty() && (file->content == expected.content);
}

} // namespace

bool InDraftMode(PeerId peer) {
	return ActiveDraft(peer) != nullptr;
}

bool EditingPart(PeerId peer) {
	const auto active = ActiveDraft(peer);
	auto &store = Instance();
	const auto i = store.replace.find(peer);
	return active
		&& (i != end(store.replace))
		&& (i->second.draftId == active->id)
		&& (i->second.count > 0);
}

QString FieldHint(PeerId peer) {
	return !InDraftMode(peer)
		? QString()
		: EditingPart(peer)
		? Tr(u"Редактирование сообщения черновика"_q)
		: Tr(u"Написать в черновик"_q);
}

bool IsPreviewItem(FullMsgId id) {
	return Instance().previewItems.contains(id);
}

bool BlockRich(not_null<History*> history) {
	if (!InDraftMode(history->peer->id)) {
		return false;
	}
	LOG(("TG Check drafts: an article held back in the draft mode"));
	Instance().blocked.fire_copy(history->peer->id);
	return true;
}

bool CaptureText(not_null<History*> history, const TextWithTags &text) {
	auto &store = Instance();
	if (store.sending || text.text.trimmed().isEmpty()) {
		return false;
	}
	const auto draft = ActiveDraft(history->peer->id);
	if (!draft) {
		return false;
	}
	PutPart(history->peer->id, draft, { .kind = Part::Kind::Text, .text = text });
	LOG(("TG Check drafts: a text kept in the draft"));
	Changed(history->peer->id);
	return true;
}

bool CaptureDocument(
		not_null<History*> history,
		not_null<DocumentData*> document) {
	auto &store = Instance();
	if (store.sending) {
		return false;
	}
	const auto draft = ActiveDraft(history->peer->id);
	if (!draft) {
		return false;
	}
	PutPart(history->peer->id, draft, {
		.kind = Part::Kind::Document,
		.documentId = document->id,
		.tl = SongToTL(document),
	});
	LOG(("TG Check drafts: a sticker / GIF kept in the draft"));
	Changed(history->peer->id);
	return true;
}

bool CaptureFile(
		not_null<History*> history,
		const std::shared_ptr<FilePrepareResult> &file) {
	auto &store = Instance();
	const auto peer = history->peer->id;
	// Expected: prepared again for a preview, or going to the chat.
	for (auto i = begin(store.expected); i != end(store.expected); ++i) {
		if (i->peer != peer || !SameFile(*i, file)) {
			continue;
		}
		const auto expected = *i;
		store.expected.erase(i);
		if (expected.send) {
			return false;
		}
		if (const auto draft = FindDraft(peer, expected.draftId)) {
			if (expected.part < int(draft->parts.size())) {
				draft->parts[expected.part].prepared = file;
				store.changes.fire_copy(peer);
			}
		}
		return true;
	}
	const auto draft = ActiveDraft(peer);
	if (!draft) {
		return false;
	}
	const auto edited = EditedVideo(file);
	auto part = Part{
		.kind = Part::Kind::Media,
		.text = file->caption,
		.path = edited ? EditedVideoPath(file) : KeepFile(file),
		.type = file->type,
		.spoiler = file->spoiler,
		.prepared = file,
	};
	if (part.path.isEmpty()) {
		store.blocked.fire_copy(peer);
		return true; // Taken anyway: never to the chat in the draft mode.
	}
	if (const auto album = file->album.lock()) {
		part.groupId = album->groupId;
	}
	if (part.type == SendMediaType::Audio || part.type == SendMediaType::Round) {
		ReadAudio(file->document, part);
	}
	const auto path = part.path;
	if (edited) {
		store.making.emplace(path);
	}
	PutPart(peer, draft, std::move(part));
	if (edited) {
		MakeEditedVideo(history, draft->id, file, path);
	}
	LOG(("TG Check drafts: a file kept in the draft (type %1)").arg(int(file->type)));
	Changed(peer);
	return true;
}

void SaveAbandonedFiles(
		not_null<PeerData*> peer,
		const std::vector<QString> &paths,
		const std::vector<QByteArray> &contents,
		const std::vector<QString> &names,
		const std::vector<bool> &photos,
		const TextWithTags &caption,
		bool group) {
	const auto id = peer->id;
	auto &drafts = Load(id);
	auto next = 1;
	for (const auto &draft : drafts) {
		next = std::max(next, draft.id + 1);
	}
	auto draft = Draft{ .id = next };
	const auto groupId = (group && paths.size() > 1)
		? base::RandomValue<uint64>()
		: uint64(0);
	QDir().mkpath(FilesFolder());
	for (auto i = 0; i != int(paths.size()); ++i) {
		const auto prefix = FilesFolder()
			+ QString::number(base::RandomValue<uint32>(), 16)
			+ '_';
		auto kept = QString();
		if (!paths[i].isEmpty() && QFile::exists(paths[i])) {
			const auto target = prefix + QFileInfo(paths[i]).fileName();
			if (QFile::copy(paths[i], target)) {
				kept = target;
			}
		} else if (i < int(contents.size()) && !contents[i].isEmpty()) {
			const auto target = prefix
				+ (names[i].isEmpty() ? u"image.png"_q : names[i]);
			auto out = QFile(target);
			if (out.open(QIODevice::WriteOnly)) {
				out.write(contents[i]);
				kept = target;
			}
		}
		if (kept.isEmpty()) {
			continue;
		}
		draft.parts.push_back({
			.kind = Part::Kind::Media,
			.text = draft.parts.empty() ? caption : TextWithTags(),
			.path = kept,
			.type = photos[i] ? SendMediaType::Photo : SendMediaType::File,
			.groupId = groupId,
		});
	}
	if (draft.parts.empty()) {
		return;
	}
	// Kept even at five of five: these files would be lost else.
	drafts.push_back(std::move(draft));
	LOG(("TG Check drafts: the attachments left in the box kept as a draft"));
	Changed(id);
}

bool CapturePhoto(not_null<History*> history, not_null<PhotoData*> photo) {
	auto &store = Instance();
	if (store.sending) {
		return false;
	}
	const auto draft = ActiveDraft(history->peer->id);
	if (!draft) {
		return false;
	}
	PutPart(history->peer->id, draft, { .kind = Part::Kind::Photo, .photoId = photo->id });
	LOG(("TG Check drafts: a photo kept in the draft"));
	Changed(history->peer->id);
	return true;
}

bool CapturePoll(
		not_null<History*> history,
		const QByteArray &inputMedia,
		const TextWithEntities &text) {
	auto &store = Instance();
	if (store.sending) {
		return false;
	}
	const auto draft = ActiveDraft(history->peer->id);
	if (!draft) {
		return false;
	}
	PutPart(history->peer->id, draft, {
		.kind = Part::Kind::Poll,
		.text = TextWithTags{
			text.text,
			TextUtilities::ConvertEntitiesToTextTags(text.entities),
		},
		.tl = inputMedia,
	});
	LOG(("TG Check drafts: a poll kept in the draft"));
	Changed(history->peer->id);
	return true;
}

bool BlockSend(not_null<History*> history, uint64 randomId) {
	auto &store = Instance();
	const auto peer = history->peer->id;
	if (store.sending || !ActiveDraft(peer)) {
		return false;
	}
	// The files of a draft being sent: their requests go after the upload.
	if (const auto i = store.passthrough.find(peer);
		i != end(store.passthrough) && i->second > 0) {
		--i->second;
		return false;
	}
	const auto owner = &history->owner();
	const auto id = owner->messageIdByRandomId(randomId);
	crl::on_main(&history->session(), [=] {
		if (const auto item = owner->message(id)) {
			item->destroy();
		}
	});
	LOG(("TG Check drafts: a message of another kind held back in the draft mode"));
	store.blocked.fire_copy(peer);
	return true;
}

namespace {

// Telegram's own preparing of a part again (no file from the draft goes to
// the chat this way unless `send`).
void Replay(
		not_null<History*> history,
		int draftId,
		const std::vector<int> &indices,
		bool send) {
	auto &store = Instance();
	const auto draft = FindDraft(history->peer->id, draftId);
	if (!draft || indices.empty()) {
		return;
	}
	const auto session = &history->session();
	auto action = Api::SendAction(history);
	action.clearDraft = false;
	const auto &first = draft->parts[indices.front()];
	if (first.type == SendMediaType::Audio || first.type == SendMediaType::Round) {
		auto file = QFile(first.path);
		if (!file.open(QIODevice::ReadOnly)) {
			return;
		}
		const auto bytes = file.readAll();
		store.expected.push_back({
			.peer = history->peer->id,
			.draftId = draftId,
			.part = indices.front(),
			.content = bytes,
			.send = send,
		});
		if (send) {
			++store.passthrough[history->peer->id];
		}
		session->api().sendVoiceMessage(
			bytes,
			documentWaveformDecode(first.waveform),
			first.duration,
			(first.type == SendMediaType::Round),
			nullptr, // The kept file is cut already.
			action);
		return;
	}
	if (send) {
		++store.passthrough[history->peer->id];
	}
	auto paths = QStringList();
	for (const auto index : indices) {
		paths.push_back(draft->parts[index].path);
		store.expected.push_back({
			.peer = history->peer->id,
			.draftId = draftId,
			.part = index,
			.path = draft->parts[index].path,
			.send = send,
		});
	}
	auto list = Storage::PrepareMediaList(
		paths,
		st::sendMediaPreviewSize,
		session->premium());
	if (list.error != Ui::PreparedList::Error::None) {
		return;
	}
	for (auto k = 0; k < int(list.files.size()) && k < int(indices.size()); ++k) {
		const auto &part = draft->parts[indices[k]];
		list.files[k].caption = part.text;
		list.files[k].spoiler = part.spoiler;
	}
	const auto album = (indices.size() > 1)
		? std::make_shared<SendingAlbum>()
		: nullptr;
	session->api().sendFiles(std::move(list), first.type, album, action);
}

// The parts of the draft in groups: an album together, the rest one by one.
[[nodiscard]] std::vector<std::vector<int>> Groups(const Draft &draft) {
	auto result = std::vector<std::vector<int>>();
	for (auto i = 0; i != int(draft.parts.size()); ++i) {
		const auto &part = draft.parts[i];
		if (!result.empty()
			&& part.kind == Part::Kind::Media
			&& part.groupId
			&& draft.parts[result.back().front()].groupId == part.groupId) {
			result.back().push_back(i);
		} else {
			result.push_back({ i });
		}
	}
	return result;
}

void SendPart(not_null<History*> history, int draftId, std::vector<int> group) {
	auto &store = Instance();
	const auto draft = FindDraft(history->peer->id, draftId);
	if (!draft) {
		return;
	}
	const auto &part = draft->parts[group.front()];
	const auto session = &history->session();
	auto action = Api::SendAction(history);
	action.clearDraft = false;
	store.sending = true;
	switch (part.kind) {
	case Part::Kind::Text: {
		auto message = Api::MessageToSend(action);
		message.textWithTags = part.text;
		session->api().sendMessage(std::move(message));
	} break;
	case Part::Kind::Document: {
		const auto document = PartDocument(session, part);
		if (document->hasRemoteLocation()) {
			Api::SendExistingDocument(Api::MessageToSend(action), document);
		}
	} break;
	case Part::Kind::Media:
		Replay(history, draftId, group, true);
		break;
	case Part::Kind::Photo: {
		const auto photo = session->data().photo(part.photoId);
		if (!photo->isNull()) {
			Api::SendExistingPhoto(Api::MessageToSend(action), photo);
		}
	} break;
	case Part::Kind::Poll: {
		const auto media = DeserializeTL<MTPInputMedia>(part.tl);
		if (media) {
			media->match([&](const MTPDinputMediaTodo &data) {
				auto todo = TodoListData(
					&session->data(),
					FullMsgId(history->peer->id, history->nextNonHistoryEntryId()));
				data.vtodo().match([&](const MTPDtodoList &mtp) {
					todo.applyChanges(mtp);
				});
				session->api().todoLists().create(todo, action, nullptr, nullptr);
			}, [&](const MTPDinputMediaPoll &data) {
				auto poll = PollData(&session->data(), base::RandomValue<PollId>());
				data.vpoll().match([&](const MTPDpoll &mtp) {
					poll.applyChanges(mtp);
				});
				if (const auto correct = data.vcorrect_answers()) {
					for (const auto &index : correct->v) {
						if (index.v >= 0 && index.v < int(poll.answers.size())) {
							poll.answers[index.v].correct = true;
						}
					}
				}
				session->api().polls().create(
					poll,
					TextWithEntities{
						part.text.text,
						TextUtilities::ConvertTextTagsToEntities(part.text.tags),
					},
					action,
					nullptr,
					nullptr);
			}, [](const auto &) {});
		}
	} break;
	}
	store.sending = false;
}

class PreviewDelegate final : public HistoryView::DefaultElementDelegate {
public:
	PreviewDelegate(
		not_null<QWidget*> parent,
		not_null<SessionController*> controller,
		not_null<Ui::ChatStyle*> st,
		Fn<void()> update)
	: _parent(parent)
	, _controller(controller)
	, _pathGradient(HistoryView::MakePathShiftGradient(st, update)) {
	}

	// The photos, the files, the voice and the round messages of a draft
	// open and play as in a chat (the default delegate did nothing).
	void elementOpenPhoto(
			not_null<PhotoData*> photo,
			FullMsgId context) override {
		_controller->openPhoto(photo, { context });
	}
	void elementOpenDocument(
			not_null<DocumentData*> document,
			FullMsgId context,
			bool showInMediaView) override {
		_controller->openDocument(document, showInMediaView, { context });
	}

	bool elementAnimationsPaused() override {
		return !_parent->window()->isActiveWindow();
	}
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient() override {
		return _pathGradient.get();
	}
	HistoryView::Context elementContext() override {
		return HistoryView::Context::History;
	}

private:
	const not_null<QWidget*> _parent;
	const not_null<SessionController*> _controller;
	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;

};

struct Hit {
	QRect rect;
	Fn<void()> callback;
};

void PaintCross(QPainter &p, QPointF center, double size, QColor color) {
	auto pen = QPen(color, Px(1) * 1.6);
	pen.setCapStyle(Qt::RoundCap);
	p.setPen(pen);
	p.drawLine(center + QPointF(-size, -size), center + QPointF(size, size));
	p.drawLine(center + QPointF(-size, size), center + QPointF(size, -size));
}

} // namespace

// The trimming of a voice of a draft: the length as a wave, two handles,
// listening to the chosen part; recording a new voice replaces it.
class Trim final : public Ui::RpWidget {
public:
	Trim(
		QWidget *parent,
		QByteArray content,
		VoiceWaveform waveform,
		crl::time duration)
	: RpWidget(parent)
	, _content(std::move(content))
	, _waveform(std::move(waveform))
	, _duration(std::max(duration, crl::time(1)))
	, _till(1.)
	, _timer([=] { tick(); }) {
		setMouseTracking(true);
	}
	~Trim() {
		_track = nullptr;
	}

	Fn<void(Media::AudioEditResult)> saved;
	Fn<void()> closed;
	Fn<void()> recordAgain;

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		const auto radius = Px(14);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(rect()), radius, radius);
		const auto pad = Px(16);
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 14));
		p.drawText(QRect(pad, Px(8), width(), Px(26)), Qt::AlignLeft | Qt::AlignVCenter, Tr(u"Обрезка голосового"_q));

		// Play the chosen part.
		const auto play = QRect(pad, Px(44), Px(36), Px(36));
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowActiveTextFg);
		p.drawEllipse(play);
		p.setBrush(st::activeButtonFg);
		const auto c = QPointF(play.center()) + QPointF(0.5, 0.5);
		if (_track) {
			p.drawRoundedRect(QRectF(c.x() - Px(5), c.y() - Px(6), Px(3), Px(12)), 1., 1.);
			p.drawRoundedRect(QRectF(c.x() + Px(2), c.y() - Px(6), Px(3), Px(12)), 1., 1.);
		} else {
			auto path = QPainterPath();
			path.moveTo(c + QPointF(-Px(4), -Px(6)));
			path.lineTo(c + QPointF(Px(6), 0));
			path.lineTo(c + QPointF(-Px(4), Px(6)));
			path.closeSubpath();
			p.drawPath(path);
		}
		_hits.push_back({ play, [=] { togglePlay(); } });

		// The wave with the chosen part and the handles.
		_wave = QRect(play.right() + Px(16), Px(40), width() - play.right() - Px(16) - pad, Px(44));
		const auto bars = std::max(1, _wave.width() / Px(4));
		const auto count = int(_waveform.size());
		const auto fromX = _wave.x() + _wave.width() * _from;
		const auto tillX = _wave.x() + _wave.width() * _till;
		auto inside = st::windowActiveTextFg->c;
		auto outside = st::windowSubTextFg->c;
		outside.setAlphaF(0.4);
		for (auto i = 0; i != bars; ++i) {
			const auto value = count
				? std::clamp(int(_waveform[i * count / bars]), 0, 31)
				: 6;
			const auto h = std::max(Px(3), value * (_wave.height() - Px(8)) / 31);
			const auto x = _wave.x() + i * Px(4);
			p.setBrush((x + Px(1) >= fromX && x <= tillX) ? inside : outside);
			p.drawRoundedRect(QRectF(x, _wave.center().y() - h / 2., Px(2), h), 1., 1.);
		}
		if (_track) {
			const auto played = std::clamp(
				(crl::now() - _playStarted) / double(std::max(_playLength, crl::time(1))),
				0.,
				1.);
			const auto x = fromX + (tillX - fromX) * played;
			p.setBrush(st::windowBoldFg);
			p.drawRect(QRectF(x - 1, _wave.y(), 2, _wave.height()));
		}
		for (const auto x : { fromX, tillX }) {
			p.setBrush(st::windowBoldFg);
			p.drawRoundedRect(QRectF(x - Px(3), _wave.y() - Px(2), Px(6), _wave.height() + Px(4)), Px(3), Px(3));
		}
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 12));
		p.drawText(
			QRect(_wave.x(), _wave.bottom() + Px(4), _wave.width(), Px(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			u"%1 – %2 / %3"_q
				.arg(TimeText(crl::time(_duration * _from)))
				.arg(TimeText(crl::time(_duration * _till)))
				.arg(TimeText(_duration)));

		// The hint and the buttons.
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 12));
		const auto bottom = height() - Px(44);
		auto right = width() - pad;
		const auto button = [&](const QString &text, bool primary, Fn<void()> callback) {
			const auto font = FontOf(st::semiboldFont, 13);
			const auto w = QFontMetrics(font).horizontalAdvance(text) + Px(28);
			const auto rect = QRect(right - w, bottom + Px(6), w, Px(30));
			p.setPen(Qt::NoPen);
			p.setBrush(primary
				? st::windowActiveTextFg
				: (rect.contains(_mouse) ? st::windowBgRipple : st::windowBgOver));
			p.drawRoundedRect(QRectF(rect), rect.height() / 2., rect.height() / 2.);
			p.setPen(primary ? st::activeButtonFg : st::windowBoldFg);
			p.setFont(font);
			p.drawText(rect, Qt::AlignCenter, text);
			_hits.push_back({ rect, std::move(callback) });
			right = rect.x() - Px(8);
		};
		button(Tr(u"Сохранить"_q), true, [=] { save(); });
		button(Tr(u"Перезаписать"_q), false, [=] {
			stopPlay();
			if (recordAgain) {
				recordAgain();
			}
		});
		button(Tr(u"Отмена"_q), false, [=] { if (closed) closed(); });
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 12));
		p.drawText(
			QRect(pad, bottom + Px(6), right - pad - Px(8), Px(30)),
			Qt::AlignLeft | Qt::AlignVCenter,
			QFontMetrics(FontOf(st::normalFont, 12)).elidedText(
				Tr(u"Чтобы перезаписать, просто запишите новое"_q),
				Qt::ElideRight,
				right - pad - Px(8)));
	}

	void mousePressEvent(QMouseEvent *e) override {
		const auto pos = e->pos();
		if (_wave.marginsAdded({ Px(10), Px(10), Px(10), Px(10) }).contains(pos)) {
			const auto fromX = _wave.x() + _wave.width() * _from;
			const auto tillX = _wave.x() + _wave.width() * _till;
			_drag = (std::abs(pos.x() - fromX) <= std::abs(pos.x() - tillX)) ? 1 : 2;
			dragTo(pos.x());
		}
	}
	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		if (_drag) {
			dragTo(_mouse.x());
			return;
		}
		auto over = _wave.marginsAdded({ Px(10), Px(10), Px(10), Px(10) }).contains(_mouse);
		for (const auto &hit : _hits) {
			over = over || hit.rect.contains(_mouse);
		}
		setCursor(over ? style::cur_pointer : style::cur_default);
		update();
	}
	void mouseReleaseEvent(QMouseEvent *e) override {
		if (base::take(_drag)) {
			return;
		}
		for (const auto &hit : _hits) {
			if (hit.rect.contains(e->pos())) {
				if (const auto callback = hit.callback) {
					callback();
				}
				return;
			}
		}
	}

private:
	[[nodiscard]] static QString TimeText(crl::time ms) {
		const auto seconds = int(ms / 1000);
		const auto tenths = int((ms % 1000) / 100);
		return u"%1:%2.%3"_q
			.arg(seconds / 60)
			.arg(seconds % 60, 2, 10, QChar('0'))
			.arg(tenths);
	}

	void dragTo(int x) {
		const auto value = std::clamp(
			(x - _wave.x()) / double(std::max(_wave.width(), 1)),
			0.,
			1.);
		const auto minimal = 500. / _duration; // Half a second at least.
		if (_drag == 1) {
			_from = std::min(value, _till - minimal);
			_from = std::max(_from, 0.);
		} else {
			_till = std::max(value, _from + minimal);
			_till = std::min(_till, 1.);
		}
		stopPlay();
		update();
	}

	[[nodiscard]] Media::AudioEditResult cut() const {
		return Media::TrimAudioToRange(
			_content,
			crl::time(_duration * _from),
			crl::time(_duration * _till));
	}

	void togglePlay() {
		if (_track) {
			stopPlay();
			update();
			return;
		}
		const auto part = cut();
		if (part.content.isEmpty()) {
			return;
		}
		_track = ::Media::Audio::Current().createTrack();
		_track->fillFromData(bytes::make_vector(part.content));
		_track->playOnce();
		_playStarted = crl::now();
		_playLength = part.duration;
		_timer.callEach(30);
		update();
	}

	void stopPlay() {
		_timer.cancel();
		_track = nullptr;
	}

	void tick() {
		if (_track) {
			_track->updateState();
			if (crl::now() - _playStarted > _playLength + 300) {
				stopPlay();
			}
		}
		update();
	}

	void save() {
		stopPlay();
		if (_from <= 0.001 && _till >= 0.999) {
			if (closed) {
				closed();
			}
			return;
		}
		auto result = cut();
		if (result.content.isEmpty()) {
			return;
		}
		if (saved) {
			saved(std::move(result));
		}
	}

	const QByteArray _content;
	const VoiceWaveform _waveform;
	const crl::time _duration = 0;
	double _from = 0.;
	double _till = 1.;
	int _drag = 0; // 1 the start, 2 the end.
	QRect _wave;
	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);
	std::unique_ptr<::Media::Audio::Track> _track;
	crl::time _playStarted = 0;
	crl::time _playLength = 0;
	base::Timer _timer;

};

// The bar over the field: the drafts and the draft mode.
class Bar final : public Ui::RpWidget {
public:
	explicit Bar(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
	}

	Fn<void(int)> choose; // 0: a new one, -1: the mode off.
	Fn<void(int)> remove;
	std::vector<std::pair<int, QString>> tabs;
	int active = -1;
	int activeCount = 0;
	bool editing = false;
	Fn<void()> cancelEdit;

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		p.fillRect(rect(), st::historyComposeAreaBg);
		if (active > 0) {
			// The draft mode: the bar is tinted, it is seen at once.
			auto tint = st::windowActiveTextFg->c;
			tint.setAlphaF(0.08);
			p.fillRect(rect(), tint);
		}
		const auto h = height();
		const auto chipH = Px(28);
		const auto y = (h - chipH) / 2;
		auto x = Px(12);
		const auto font = FontOf(st::normalFont, 13);
		const auto metrics = QFontMetrics(font);
		for (const auto &[id, title] : tabs) {
			const auto tabId = id;
			const auto text = metrics.elidedText(title, Qt::ElideRight, Px(140));
			const auto chip = QRect(x, y, metrics.horizontalAdvance(text) + Px(42), chipH);
			// Room for the plus and the cross only: the words are in the field.
			if (chip.right() > width() - Px(88)) {
				break;
			}
			const auto cross = QRect(chip.right() - Px(26), chip.y() + Px(2), Px(24), chipH - Px(4));
			const auto on = (tabId == active);
			auto bg = on
				? st::windowActiveTextFg->c
				: (chip.contains(_mouse) ? st::windowBgRipple->c : st::windowBgOver->c);
			if (on) {
				bg.setAlphaF(0.2);
			}
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawRoundedRect(QRectF(chip), chipH / 2., chipH / 2.);
			p.setPen(on ? st::windowActiveTextFg->c : st::windowBoldFg->c);
			p.setFont(font);
			p.drawText(chip.adjusted(Px(12), 0, -Px(28), 0), Qt::AlignLeft | Qt::AlignVCenter, text);
			PaintCross(
				p,
				QPointF(cross.center()) + QPointF(0.5, 0.5),
				Px(1) * 3.5,
				cross.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
			_hits.push_back({ cross, [=] { if (remove) remove(tabId); } });
			_hits.push_back({ chip, [=] { if (choose) choose(on ? -1 : tabId); } });
			x = chip.right() + Px(8);
		}
		if (int(tabs.size()) < kMaxDrafts) {
			const auto label = tabs.empty()
				? (u"+  "_q + Tr(u"Создать черновик"_q))
				: u"+"_q;
			const auto chip = QRect(
				x,
				y,
				tabs.empty() ? (metrics.horizontalAdvance(label) + Px(28)) : chipH,
				chipH);
			p.setPen(Qt::NoPen);
			p.setBrush(chip.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
			p.drawRoundedRect(QRectF(chip), chipH / 2., chipH / 2.);
			p.setPen(st::windowActiveTextFg);
			p.setFont(tabs.empty() ? font : FontOf(st::semiboldFont, 16));
			p.drawText(chip, Qt::AlignCenter, label);
			_hits.push_back({ chip, [=] { if (choose) choose(0); } });
			x = chip.right() + Px(8);
		}
		if (active > 0) {
			// The cross leaves the draft mode.
			const auto close = QRect(width() - Px(36), (h - Px(24)) / 2, Px(24), Px(24));
			PaintCross(
				p,
				QPointF(close.center()) + QPointF(0.5, 0.5),
				Px(1) * 4.,
				close.contains(_mouse) ? st::windowBoldFg->c : st::windowSubTextFg->c);
			_hits.push_back({ close, [=] {
				if (editing && cancelEdit) {
					cancelEdit(); // The cross ends the edit first.
				} else if (choose) {
					choose(-1);
				}
			} });
		}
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
		for (const auto &hit : _hits) {
			if (hit.rect.contains(e->pos())) {
				if (const auto callback = hit.callback) {
					callback();
				}
				return;
			}
		}
	}

private:
	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);

};

// The draft as real messages of Telegram, over the chat.
class Preview final : public Ui::RpWidget {
public:
	Preview(
		QWidget *parent,
		not_null<SessionController*> controller,
		not_null<History*> history)
	: RpWidget(parent)
	, _controller(controller)
	, _history(history)
	, _theme(Window::Theme::DefaultChatThemeOn(lifetime()))
	, _style(std::make_unique<Ui::ChatStyle>(
		history->session().colorIndicesValue()))
	, _delegate(std::make_unique<PreviewDelegate>(
		this,
		controller,
		_style.get(),
		[=] { update(); })) {
		_style->apply(_theme.get());
		setMouseTracking(true);
		const auto session = &history->session();
		session->data().viewRepaintRequest(
		) | rpl::on_next([=](Data::RequestViewRepaint data) {
			if (_views.contains(data.view)) {
				update();
			}
		}, lifetime());
		session->data().viewResizeRequest(
		) | rpl::on_next([=](not_null<HistoryView::Element*> view) {
			if (_views.contains(view)) {
				relayout();
			}
		}, lifetime());
		session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			update();
		}, lifetime());
	}
	~Preview() {
		clear();
	}

	Fn<void(int)> sendPart; // The index of the first part of a group.
	Fn<void(int)> removePart;
	Fn<void()> sendAll;
	Fn<void()> removeAll;
	Fn<void()> collapse; // Folds the draft: the mode off.
	Fn<void(int)> trimPart; // A voice: its trimming.
	Fn<void(int, HistoryItem*)> openPart; // A click on a message.
	Fn<void(int, HistoryItem*)> editPart; // The pencil of a message.
	base::flat_set<int> editable;
	base::flat_set<int> voices; // The parts that are voices.

	void showDraft(const Draft &draft) {
		clear();
		const auto session = &_history->session();
		const auto fields = [&] {
			return HistoryItemCommonFields{
				.id = _history->nextNonHistoryEntryId(),
				.flags = (MessageFlag::FakeHistoryItem
					| MessageFlag::Outgoing
					| MessageFlag::HasFromId),
				.from = session->userPeerId(),
				.date = base::unixtime::now(),
			};
		};
		for (const auto &group : Groups(draft)) {
			for (const auto index : group) {
				const auto &part = draft.parts[index];
				auto item = (HistoryItem*)nullptr;
				switch (part.kind) {
				case Part::Kind::Text:
					item = _history->addNewLocalMessage(
						fields(),
						TextWithEntities{
							part.text.text,
							TextUtilities::ConvertTextTagsToEntities(part.text.tags),
						},
						MTP_messageMediaEmpty());
					break;
				case Part::Kind::Document:
					item = _history->addNewLocalMessage(
						fields(),
						PartDocument(session, part),
						TextWithEntities());
					break;
				case Part::Kind::Media:
					if (part.prepared) {
						item = Api::MakeFilePreviewItem(
							_history,
							part.prepared,
							part.path);
					}
					break;
				case Part::Kind::Photo:
					item = _history->addNewLocalMessage(
						fields(),
						session->data().photo(part.photoId),
						TextWithEntities());
					break;
				case Part::Kind::Poll:
					if (const auto media = DeserializeTL<MTPInputMedia>(part.tl)) {
						media->match([&](const MTPDinputMediaTodo &data) {
							item = _history->addNewLocalMessage(
								fields(),
								TextWithEntities(),
								MTP_messageMediaToDo(
									MTP_flags(0),
									data.vtodo(),
									MTPVector<MTPTodoCompletion>()));
						}, [&](const MTPDinputMediaPoll &data) {
							item = _history->addNewLocalMessage(
								fields(),
								TextWithEntities{
									part.text.text,
									TextUtilities::ConvertTextTagsToEntities(part.text.tags),
								},
								MTP_messageMediaPoll(
									MTP_flags(0),
									data.vpoll(),
									MTP_pollResults(
										MTP_flags(0),
										MTPVector<MTPPollAnswerVoters>(),
										MTPint(),
										MTPVector<MTPPeer>(),
										MTPstring(),
										MTPVector<MTPMessageEntity>(),
										MTPMessageMedia()),
									MTPMessageMedia()));
						}, [](const auto &) {});
					}
					break;
				}
				if (item) {
					Instance().previewItems[item->fullId()] = {
						_history->peer->id,
						draft.id,
						index,
					};
					auto view = item->createView(_delegate.get());
					_views.emplace(view.get());
					_entries.push_back({ item, std::move(view), group.front(), index });
				} else {
					_entries.push_back({ nullptr, nullptr, group.front(), index });
				}
			}
		}
		voices.clear();
		editable.clear();
		for (auto i = 0; i != int(draft.parts.size()); ++i) {
			const auto &part = draft.parts[i];
			if (part.kind == Part::Kind::Media && part.type == SendMediaType::Audio) {
				voices.emplace(i);
			}
			if (part.kind == Part::Kind::Text
				|| part.kind == Part::Kind::Media) {
				editable.emplace(i);
			}
		}
		for (auto &entry : _entries) {
			if (entry.view) {
				entry.view->initDimensions();
			}
		}
		relayout();
	}

	[[nodiscard]] int contentHeight() const {
		return _contentHeight;
	}

protected:
	void resizeEvent(QResizeEvent *e) override {
		relayout();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		_hits.clear();
		{
			const auto radius = Px(14);
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(0, 0, width(), height() + radius), radius, radius);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBg);
			p.drawPath(path);
		}
		const auto pad = Px(14);
		// The messages.
		p.save();
		p.setClipRect(QRect(0, kHeader(), width(), height() - kHeader()));
		p.translate(0, kHeader() - _scroll);
		auto context = _theme->preparePaintContext(
			_style.get(),
			rect(),
			rect(),
			rect(),
			!window()->isActiveWindow());
		// The clip in the coordinates of the messages (they are scrolled
		// under the header): else the captions under a photo or a video,
		// "outside" the clip, were not drawn.
		context.translate(0, -(kHeader() - _scroll));
		auto y = 0;
		auto rects = std::vector<std::pair<QRect, int>>();
		for (const auto &entry : _entries) {
			const auto height = entry.view ? entry.view->height() : Px(36);
			if (entry.view) {
				context.outbg = entry.view->hasOutLayout();
				entry.view->draw(p, context);
			} else {
				p.setPen(st::windowSubTextFg);
				p.setFont(st::normalFont->f);
				p.drawText(QRect(0, 0, width() - pad, height), Qt::AlignRight | Qt::AlignVCenter, Tr(u"Загрузка…"_q));
			}
			rects.emplace_back(
				QRect(0, kHeader() + y - _scroll, width(), height),
				entry.group);
			p.translate(0, height);
			context.translate(0, -height);
			y += height;
		}
		p.restore();

		// The header, over the messages scrolled under it.
		{
			const auto radius = Px(14);
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(0, 0, width(), kHeader() + radius), radius, radius);
			p.save();
			p.setClipRect(QRect(0, 0, width(), kHeader()));
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBg);
			p.drawPath(path);
			p.restore();
		}
		// The header: the name of the draft and the actions for all.
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 14));
		p.drawText(QRect(pad, Px(6), width(), Px(28)), Qt::AlignLeft | Qt::AlignVCenter, Tr(u"Черновик"_q));
		auto right = width() - pad;
		const auto button = [&](const QString &text, bool primary, Fn<void()> callback) {
			const auto font = FontOf(st::semiboldFont, 12);
			const auto w = QFontMetrics(font).horizontalAdvance(text) + Px(24);
			const auto rect = QRect(right - w, Px(7), w, Px(26));
			const auto over = rect.contains(_mouse);
			p.setPen(Qt::NoPen);
			if (primary) {
				p.setBrush(st::windowActiveTextFg);
			} else {
				p.setBrush(over ? st::windowBgRipple : st::windowBgOver);
			}
			p.drawRoundedRect(QRectF(rect), rect.height() / 2., rect.height() / 2.);
			p.setPen(primary ? st::activeButtonFg : st::windowBoldFg);
			p.setFont(font);
			p.drawText(rect, Qt::AlignCenter, text);
			_hits.push_back({ rect, std::move(callback) });
			right = rect.x() - Px(8);
		};
		button(Tr(u"Отправить всё"_q), true, [=] { if (sendAll) sendAll(); });
		button(Tr(u"Удалить черновик"_q), false, [=] { if (removeAll) removeAll(); });
		button(Tr(u"Свернуть"_q), false, [=] { if (collapse) collapse(); });


		// Under the mouse: the "more" button of the message (of an album)
		// at its left; its actions are in Telegram's own menu (the right
		// click opens it too).
		for (const auto &[rect, group] : rects) {
			if (!rect.contains(_mouse) || rect.bottom() < kHeader()) {
				continue;
			}
			auto full = rect;
			for (const auto &[other, otherGroup] : rects) {
				if (otherGroup == group) {
					full = full.united(other);
				}
			}
			const auto visibleTop = std::max(full.y(), kHeader());
			const auto visibleBottom = std::min(full.y() + full.height(), height());
			const auto more = QRect(
				Px(14),
				(visibleTop + visibleBottom) / 2 - Px(14),
				Px(28),
				Px(28));
			p.setPen(Qt::NoPen);
			p.setBrush(more.contains(_mouse) ? st::windowBgRipple : st::windowBgOver);
			p.drawEllipse(more);
			p.setBrush(st::windowBoldFg);
			const auto c = QRectF(more).center();
			for (const auto dx : { -Px(6), 0, Px(6) }) {
				p.drawEllipse(c + QPointF(dx, 0), Px(1) * 1.6, Px(1) * 1.6);
			}
			const auto index = group;
			_hits.push_back({ more, [=] { showMenu(index); } });
			break;
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		_mouse = e->pos();
		auto over = false;
		for (const auto &hit : _hits) {
			over = over || hit.rect.contains(_mouse);
		}
		// The links of the messages: play, open, view.
		auto link = ClickHandlerPtr();
		auto host = (ClickHandlerHost*)nullptr;
		if (!over && _mouse.y() >= kHeader()) {
			auto top = kHeader() - _scroll;
			for (const auto &entry : _entries) {
				const auto height = entry.view ? entry.view->height() : Px(36);
				if (entry.view && _mouse.y() >= top && _mouse.y() < top + height) {
					const auto state = entry.view->textState(
						QPoint(_mouse.x(), _mouse.y() - top),
						HistoryView::StateRequest());
					link = state.link;
					host = entry.view.get();
					_linkItem = entry.item ? entry.item->fullId() : FullMsgId();
					break;
				}
				top += height;
			}
		}
		ClickHandler::setActive(link, host);
		setCursor((over || link) ? style::cur_pointer : style::cur_default);
		update();
	}
	void leaveEventHook(QEvent *e) override {
		_mouse = QPoint(-1, -1);
		ClickHandler::clearActive();
		update();
	}
	void mousePressEvent(QMouseEvent *e) override {
		ClickHandler::pressed();
	}

	void contextMenuEvent(QContextMenuEvent *e) override {
		const auto pos = e->pos();
		if (pos.y() < kHeader()) {
			return;
		}
		auto top = kHeader() - _scroll;
		for (const auto &entry : _entries) {
			const auto height = entry.view ? entry.view->height() : Px(36);
			if (pos.y() >= top && pos.y() < top + height) {
				showMenu(entry.group);
				return;
			}
			top += height;
		}
	}

	// Telegram's menu of a message of the draft.
	void showMenu(int index) {
		auto item = (HistoryItem*)nullptr;
		for (const auto &entry : _entries) {
			if (entry.group == index && entry.item) {
				item = entry.item;
				break;
			}
		}
		_menu = base::make_unique_q<Ui::PopupMenu>(
			this,
			st::popupMenuWithIcons);
		_menu->addAction(tr::lng_send_button(tr::now), [=] {
			if (sendPart) {
				sendPart(index);
			}
		}, &st::menuIconSend);
		if (editable.contains(index)) {
			_menu->addAction(tr::lng_context_edit_msg(tr::now), [=] {
				if (editPart) {
					editPart(index, item);
				}
			}, &st::menuIconEdit);
		}
		if (voices.contains(index)) {
			_menu->addAction(Tr(u"Обрезать"_q), [=] {
				if (trimPart) {
					trimPart(index);
				}
			}, &st::menuIconShrink);
		}
		_menu->addSeparator();
		_menu->addAction(tr::lng_context_delete_msg(tr::now), [=] {
			if (removePart) {
				removePart(index);
			}
		}, &st::menuIconDeleteAttention);
		_menu->popup(QCursor::pos());
	}
	void mouseReleaseEvent(QMouseEvent *e) override {
		for (const auto &hit : _hits) {
			if (hit.rect.contains(e->pos())) {
				ClickHandler::unpressed();
				if (const auto callback = hit.callback) {
					callback();
				}
				return;
			}
		}
		if (const auto activated = ClickHandler::unpressed()) {
			LOG(("TG Check drafts: a click on %1 of the item %2"
				).arg(typeid(*activated).name()
				).arg(_linkItem.msg.bare));
			const auto delegate = _delegate.get();
			ActivateClickHandler(window(), activated, {
				e->button(),
				QVariant::fromValue(ClickHandlerContext{
					.itemId = _linkItem,
					.elementDelegate = [=] {
						return (HistoryView::ElementDelegate*)delegate;
					},
					.sessionWindow = base::make_weak(_controller),
				}),
			});
			return;
		}
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (e->pos().y() >= kHeader()
			&& openPart) {
			auto top = kHeader() - _scroll;
			for (const auto &entry : _entries) {
				const auto height = entry.view ? entry.view->height() : Px(36);
				if (e->pos().y() >= top && e->pos().y() < top + height) {
					openPart(entry.part, entry.item);
					return;
				}
				top += height;
			}
			return;
		}
		if (const auto activated = ClickHandlerPtr()) {
			const auto delegate = _delegate.get();
			ActivateClickHandler(window(), activated, {
				e->button(),
				QVariant::fromValue(ClickHandlerContext{
					.itemId = _linkItem,
					.elementDelegate = [=] {
						return (HistoryView::ElementDelegate*)delegate;
					},
					.sessionWindow = base::make_weak(_controller),
				}),
			});
		}
	}
	void wheelEvent(QWheelEvent *e) override {
		const auto pixel = e->pixelDelta();
		const auto dy = pixel.isNull() ? (e->angleDelta().y() / 2) : pixel.y();
		const auto max = std::max(0, _contentHeight - (height() - kHeader()));
		_scroll = std::clamp(_scroll - dy, 0, max);
		update();
	}

private:
	struct Entry {
		HistoryItem *item = nullptr;
		std::unique_ptr<HistoryView::Element> view;
		int group = 0;
		int part = 0;
	};

	[[nodiscard]] static int kHeader() {
		return Px(40);
	}

	void relayout() {
		auto height = Px(4);
		const auto inner = std::max(width(), st::msgMinWidth + Px(10));
		for (auto &entry : _entries) {
			height += entry.view
				? entry.view->resizeGetHeight(inner)
				: Px(36);
		}
		height += Px(6);
		const auto changed = (_contentHeight != height);
		_contentHeight = height;
		// The end of the draft is seen: scrolled to the bottom.
		_scroll = std::max(0, _contentHeight - (this->height() - kHeader()));
		if (changed && heightChanged) {
			heightChanged();
		}
		update();
	}

	void clear() {
		base::take(_views);
		for (auto &entry : base::take(_entries)) {
			entry.view = nullptr;
			if (const auto item = entry.item) {
				Instance().previewItems.remove(item->fullId());
				item->destroy();
			}
		}
	}

public:
	Fn<void()> heightChanged;

private:
	const not_null<SessionController*> _controller;
	const not_null<History*> _history;
	const std::shared_ptr<Ui::ChatTheme> _theme;
	FullMsgId _linkItem;
	const std::unique_ptr<Ui::ChatStyle> _style;
	const std::unique_ptr<PreviewDelegate> _delegate;
	std::vector<Entry> _entries;
	base::flat_set<not_null<const HistoryView::Element*>> _views;
	base::unique_qptr<Ui::PopupMenu> _menu;
	std::vector<Hit> _hits;
	QPoint _mouse = QPoint(-1, -1);
	int _contentHeight = 0;
	int _scroll = 0;

};

Panel::Panel(
	not_null<Ui::RpWidget*> parent,
	not_null<SessionController*> controller,
	not_null<QWidget*> scroll,
	Fn<void()> relayout)
: _parent(parent)
, _controller(controller)
, _scroll(scroll)
, _relayout(std::move(relayout)) {
	_bar = std::make_unique<Bar>(parent);
	_bar->hide();
	_bar->choose = [=](int id) { activate(id); };
	_bar->cancelEdit = [=] {
		if (_history) {
			Instance().replace.remove(_history->peer->id);
			refresh();
		}
	};
	_bar->remove = [=](int id) {
		if (!_history) {
			return;
		}
		const auto peer = _history->peer->id;
		auto &drafts = Load(peer);
		drafts.erase(ranges::remove(drafts, id, &Draft::id), end(drafts));
		auto &store = Instance();
		if (const auto i = store.active.find(peer);
			i != end(store.active) && i->second == id) {
			store.active.erase(i);
		}
		Changed(peer);
	};
	base::install_event_filter(_bar.get(), _scroll, [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Move || e->type() == QEvent::Resize) {
			place();
		}
		return base::EventFilterResult::Continue;
	});
	Instance().changes.events(
	) | rpl::on_next([=](PeerId peer) {
		if (_history && _history->peer->id == peer) {
			refresh();
		}
	}, _lifetime);
	Instance().blocked.events(
	) | rpl::on_next([=](PeerId peer) {
		if (_history && _history->peer->id == peer) {
			_controller->showToast(
				Tr(u"Такое сообщение нельзя сохранить в черновик"_q));
		}
	}, _lifetime);
}

Panel::~Panel() = default;

void Panel::setHistory(History *history, bool canSend) {
	if (_history == history && _canSend == canSend) {
		// The chat hides all its children for the animation of a show and
		// shows only its own after: the bar comes back by itself.
		const auto shown = history && canSend;
		if (_bar->isHidden() == shown) {
			_bar->setVisible(shown);
			if (_preview) {
				_preview->setVisible(shown);
			}
			place();
		}
		return;
	}
	if (_history != history) {
		_preview = nullptr;
	}
	_history = history;
	_canSend = canSend;
	refresh();
}

int Panel::barHeight() const {
	return _shownHeight;
}

void Panel::saveOpen() {
}

void Panel::editPart(int index, HistoryItem *item) {
	if (!_history) {
		return;
	}
	const auto peer = _history->peer->id;
	const auto draft = ActiveDraft(peer);
	if (!draft || index >= int(draft->parts.size())) {
		return;
	}
	auto group = std::vector<int>{ index };
	for (const auto &list : Groups(*draft)) {
		if (ranges::contains(list, index)) {
			group = list;
		}
	}
	const auto &part = draft->parts[group.front()];
	// What is "sent" next replaces the part (all of an album).
	Instance().replace[peer] = {
		.draftId = draft->id,
		.index = group.front(),
		.count = int(group.size()),
	};
	if (part.kind == Part::Kind::Text) {
		if (setFieldText) {
			setFieldText(part.text);
		}
		if (focusField) {
			focusField();
		}
	} else if (part.kind == Part::Kind::Media
		&& (part.type == SendMediaType::Audio
			|| part.type == SendMediaType::Round)) {
		// Recorded again: Telegram's own recording, locked.
		Shortcuts::Launch((part.type == SendMediaType::Round)
			? Shortcuts::Command::RecordRound
			: Shortcuts::Command::RecordVoice);
	} else if (part.kind == Part::Kind::Media) {
		// The box of the files with them: Telegram's editor of photos,
		// the trimming of videos, the caption.
		auto paths = QStringList();
		for (const auto i : group) {
			paths.push_back(draft->parts[i].path);
		}
		if (setFieldText) {
			setFieldText(part.text);
		}
		if (attachFiles) {
			attachFiles(paths);
		}
	}
	refresh();
}

void Panel::toggleVoice(const QString &path) {
	if (_voice && _voicePath == path) {
		_voice = nullptr;
		return;
	}
	_voice = nullptr;
	_voicePath = path;
	_voice = ::Media::Audio::Current().createTrack();
	_voice->fillFromFile(path);
	if (_voice->failed()) {
		_voice = nullptr;
		return;
	}
	_voice->playOnce();
}

void Panel::activate(int id) {
	if (!_history) {
		return;
	}
	auto &store = Instance();
	const auto peer = _history->peer->id;
	auto &drafts = Load(peer);
	if (id < 0) {
		store.active.remove(peer);
	} else if (id == 0) {
		if (int(drafts.size()) >= kMaxDrafts) {
			_controller->showToast(Tr(u"Не больше %1 черновиков в чате"_q).arg(kMaxDrafts));
			return;
		}
		auto next = 1;
		for (const auto &draft : drafts) {
			next = std::max(next, draft.id + 1);
		}
		drafts.push_back({ .id = next });
		store.active[peer] = next;
		Save(peer);
	} else {
		store.active[peer] = id;
		// The files of the draft prepared by Telegram again for the preview.
		if (const auto draft = FindDraft(peer, id)) {
			for (const auto &group : Groups(*draft)) {
				const auto &part = draft->parts[group.front()];
				if (part.kind == Part::Kind::Media && !part.prepared) {
					Replay(_history, id, group, false);
				}
			}
		}
	}
	refresh();
	if (focusField) {
		focusField();
	}
}

void Panel::refresh() {
	const auto shown = _history && _canSend;
	const auto height = shown ? Px(40) : 0;
	auto &store = Instance();
	_bar->tabs.clear();
	const auto peer = _history ? _history->peer->id : PeerId();
	if (_history) {
		auto index = 0;
		for (const auto &draft : Load(peer)) {
			++index;
			auto title = QString();
			for (const auto &part : draft.parts) {
				if (part.kind == Part::Kind::Text) {
					title = part.text.text.simplified();
					break;
				}
			}
			if (title.isEmpty()) {
				title = Tr(u"Черновик"_q) + ' ' + QString::number(index);
			}
			_bar->tabs.emplace_back(draft.id, title);
		}
	}
	const auto active = _history ? ActiveDraft(peer) : nullptr;
	_bar->active = active ? active->id : -1;
	// The draft mode on / off: the menus of the field made again (no
	// article in them while a draft is open).
	if (_inMode != (active != nullptr)) {
		_inMode = (active != nullptr);
		if (modeChanged) {
			crl::on_main(_parent, [=] {
				if (modeChanged) {
					modeChanged();
				}
			});
		}
	}
	_bar->activeCount = active ? int(active->parts.size()) : 0;
	{
		const auto was = _bar->editing;
		_bar->editing = active && EditingPart(peer);
		if (was != _bar->editing && active && hintChanged) {
			crl::on_main(_parent, [=] {
				if (hintChanged) {
					hintChanged();
				}
			});
		}
	}
	_bar->setVisible(shown);
	_bar->update();

	// The preview of the draft in the mode, when it has anything.
	if (shown && active && !active->parts.empty()) {
		if (_previewHiding) {
			_previewHiding = false;
			_previewAnimation.start([=] { place(); }, 0., 1., 220, anim::easeOutCubic);
		}
		if (!_preview) {
			_previewStacked = false;
			_previewAnimation.stop();
			_previewAnimation.start([=] { place(); }, 0., 1., 220, anim::easeOutCubic);
			_preview = std::make_unique<Preview>(_parent, _controller, _history);
			_preview->collapse = [=] { activate(-1); };
			_preview->editPart = [=](int index, HistoryItem *item) {
				editPart(index, item);
			};
			_preview->openPart = [=](int index, HistoryItem *item) {
				const auto draft = ActiveDraft(peer);
				if (!draft || index >= int(draft->parts.size())) {
					return;
				}
				const auto &part = draft->parts[index];
				const auto session = &_history->session();
				const auto context = SessionController::MessageContext{
					.id = item ? item->fullId() : FullMsgId(),
				};
				const auto media = item ? item->media() : nullptr;
				if (part.kind == Part::Kind::Photo
					|| (media && media->photo())) {
					const auto photo = media && media->photo()
						? media->photo()
						: session->data().photo(part.photoId).get();
					_controller->openPhoto(photo, context);
				} else if (part.kind == Part::Kind::Media
					&& part.type == SendMediaType::Audio) {
					toggleVoice(part.path);
				} else if (part.kind == Part::Kind::Media
					&& part.type == SendMediaType::Round) {
					if (media && media->document()) {
						_controller->openDocument(media->document(), true, context);
					}
				} else if (part.kind == Part::Kind::Media) {
					const auto document = (media && media->document())
						? media->document()
						: nullptr;
					if (document && (document->isVideoFile() || document->isGifv())) {
						_controller->openDocument(document, true, context);
					} else if (!part.path.isEmpty()) {
						File::Launch(part.path);
					}
				} else if (part.kind == Part::Kind::Document) {
					if (const auto document = PartDocument(session, part).get()) {
						if (!document->sticker()) {
							_controller->openDocument(document, true, context);
						}
					}
				}
			};
			_preview->trimPart = [=](int index) {
				const auto draft = ActiveDraft(peer);
				if (!draft || index >= int(draft->parts.size())) {
					return;
				}
				const auto &part = draft->parts[index];
				auto file = QFile(part.path);
				if (!file.open(QIODevice::ReadOnly)) {
					return;
				}
				const auto draftId = draft->id;
				_trim = std::make_unique<Trim>(
					_parent,
					file.readAll(),
					documentWaveformDecode(part.waveform),
					part.duration);
				_trim->closed = [=] {
					crl::on_main(_parent, [=] { _trim = nullptr; });
				};
				_trim->recordAgain = [=] {
					crl::on_main(_parent, [=] {
						_trim = nullptr;
						editPart(index, nullptr);
					});
				};
				_trim->saved = [=](Media::AudioEditResult result) {
					if (const auto draft = FindDraft(peer, draftId)) {
						if (index < int(draft->parts.size())) {
							auto &part = draft->parts[index];
							QDir().mkpath(FilesFolder());
							const auto path = FilesFolder()
								+ QString::number(base::RandomValue<uint32>(), 16)
								+ u"_voice.ogg"_q;
							auto out = QFile(path);
							if (out.open(QIODevice::WriteOnly)) {
								out.write(result.content);
								out.close();
								part.path = path;
								part.waveform = documentWaveformEncode5bit(result.waveform);
								part.duration = result.duration;
								part.prepared = nullptr;
								Changed(peer);
								// Prepared again by Telegram for the preview.
								Replay(_history, draftId, { index }, false);
							}
						}
					}
					crl::on_main(_parent, [=] { _trim = nullptr; });
				};
				_trim->show();
				place();
			};
			_preview->heightChanged = [=] { place(); };
			_preview->sendAll = [=] {
				const auto draft = ActiveDraft(peer);
				if (!draft) {
					return;
				}
				const auto id = draft->id;
				for (const auto &group : Groups(*draft)) {
					if (StillMaking(*draft, group)) {
						_controller->showToast(
							Tr(u"Видео ещё готовится, подождите немного"_q));
						return;
					}
				}
				for (const auto &group : Groups(*draft)) {
					SendPart(_history, id, group);
				}
				auto &drafts = Load(peer);
				drafts.erase(ranges::remove(drafts, id, &Draft::id), end(drafts));
				Instance().active.remove(peer);
				Changed(peer);
				_controller->showToast(Tr(u"Черновик отправлен"_q));
			};
			_preview->removeAll = [=] {
				if (const auto draft = ActiveDraft(peer)) {
					_bar->remove(draft->id);
				}
			};
			_preview->sendPart = [=](int first) {
				const auto draft = ActiveDraft(peer);
				if (!draft) {
					return;
				}
				for (const auto &group : Groups(*draft)) {
					if (group.front() == first) {
						if (StillMaking(*draft, group)) {
							_controller->showToast(
								Tr(u"Видео ещё готовится, подождите немного"_q));
							return;
						}
						SendPart(_history, draft->id, group);
						for (auto k = int(group.size()) - 1; k >= 0; --k) {
							draft->parts.erase(begin(draft->parts) + group[k]);
						}
						break;
					}
				}
				Changed(peer);
			};
			_preview->removePart = [=](int first) {
				const auto draft = ActiveDraft(peer);
				if (!draft) {
					return;
				}
				for (const auto &group : Groups(*draft)) {
					if (group.front() == first) {
						for (auto k = int(group.size()) - 1; k >= 0; --k) {
							draft->parts.erase(begin(draft->parts) + group[k]);
						}
						break;
					}
				}
				Changed(peer);
			};
		}
		_preview->showDraft(*active);
		_preview->setVisible(true);
	} else if (_preview && !_previewHiding) {
		// Slides away, then goes.
		_previewHiding = true;
		_previewAnimation.start([=] {
			place();
			if (!_previewAnimation.animating() && _previewHiding) {
				_previewHiding = false;
				crl::on_main(_parent, [=] {
					if (!_previewHiding && !_previewAnimation.animating()
						&& _preview
						&& !(_history && ActiveDraft(_history->peer->id))) {
						_preview = nullptr;
					}
				});
			}
		}, 1., 0., 180, anim::easeInCubic);
	}

	if (_shownHeight != height) {
		_shownHeight = height;
		if (_relayout) {
			_relayout();
		}
	}
	place();
}

void Panel::place() {
	const auto geometry = _scroll->geometry();
	// Not isVisible(): while the chat shows with an animation it is
	// hidden itself, the bar stayed in the corner with no size.
	if (!_bar->isHidden()) {
		_bar->setGeometry(
			geometry.x(),
			geometry.y() + geometry.height(),
			geometry.width(),
			_shownHeight);
	}
	// Just over the list of the messages, under all the rest (the menus
	// of the field, the recording): once, when made.
	if (!_barStacked && _bar->parentWidget() == _scroll->parentWidget()) {
		_barStacked = true;
		_bar->stackUnder(_scroll);
		_scroll->stackUnder(_bar.get());
	}
	if (_preview && !_previewStacked) {
		_previewStacked = true;
		_preview->stackUnder(_scroll);
		_scroll->stackUnder(_preview.get());
	}
	if (_trim) {
		const auto height = Px(170);
		_trim->setGeometry(
			geometry.x() + Px(8),
			geometry.y() + geometry.height() - height - Px(8),
			geometry.width() - Px(16),
			height);
		_trim->raise();
	}
	if (_preview) {
		const auto wanted = Px(40) + _preview->contentHeight();
		const auto height = std::clamp(
			wanted,
			Px(80),
			std::max(geometry.height() * 6 / 10, Px(120)));
		// Slides up from the bar (and down when it goes).
		const auto shown = _previewAnimation.value(_previewHiding ? 0. : 1.);
		const auto visible = std::max(1, int(std::round(height * shown)));
		_preview->setGeometry(
			geometry.x(),
			geometry.y() + geometry.height() - visible,
			geometry.width(),
			height);
		_preview->setVisible(shown > 0.01);
	}
}

} // namespace Window::Drafts
