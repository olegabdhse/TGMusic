/*
TG Check: updates of this desktop build (see the header).
*/
#include "window/window_updater.h"
#include "window/window_lang.h"

#include "window/window_updater_version.h"
#include "window/window_whats_new.h"
#include "core/application.h"
#include "window/window_controller.h"
#include "settings.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/widgets/labels.h"
#include "ui/vertical_list.h"
#include "styles/style_layers.h"
#include "styles/style_boxes.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <zlib.h>
#include <windows.h>

namespace Window::Updater {
namespace {

constexpr auto kFirstCheckDelay = 20 * crl::time(1000);
constexpr auto kCheckPeriod = 6 * 3600 * crl::time(1000);
// TG Check 3.0 and on: the releases of the app itself ("vX.Y.Z", the
// latest), the C# versions before are older and never taken.
constexpr auto kTagPrefix = "v";
constexpr auto kExeAsset = "TGMusic.exe";
constexpr auto kHashAsset = "TGMusic.exe.sha256";

struct Asset {
	QString url;
	qint64 size = 0;
};

struct Data {
	QNetworkAccessManager *network = nullptr;
	// The update found, until the user downloads it.
	std::map<QString, Asset> pending;
	QString pendingVersion;
	bool boxShown = false;
	QTimer *timer = nullptr;
	rpl::variable<Status> status;
	bool started = false;
	bool busy = false;
	bool toastShown = false;
	// The notes of the release being installed (for "What's new").
	QString notes;
	QString notesUrl;
};

[[nodiscard]] Data &State_() {
	static auto result = Data();
	return result;
}

[[nodiscard]] QString Repo() {
	// TGMusic 1.0.0 and on: its own public repo, the tags "vX.Y.Z" newer
	// than this version (the TG Check releases are never taken).
	return u"olegabdhse/TGMusic"_q;
}

[[nodiscard]] QNetworkAccessManager *Network() {
	auto &data = State_();
	if (!data.network) {
		data.network = new QNetworkAccessManager(QCoreApplication::instance());
	}
	return data.network;
}

[[nodiscard]] QNetworkRequest Request(const QString &url) {
	auto result = QNetworkRequest(QUrl(url));
	result.setHeader(QNetworkRequest::UserAgentHeader, u"TGMusic-Desktop"_q);
	result.setRawHeader("Accept", "application/vnd.github+json, */*");
	result.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	result.setTransferTimeout(60000);
	return result;
}

[[nodiscard]] std::vector<int> Parts(const QString &version) {
	auto result = std::vector<int>();
	for (const auto &part : version.split('.')) {
		result.push_back(part.toInt());
	}
	while (result.size() < 3) {
		result.push_back(0);
	}
	return result;
}

[[nodiscard]] bool Newer(const QString &a, const QString &b) {
	return Parts(a) > Parts(b);
}

[[nodiscard]] QString ExePath() {
	return QCoreApplication::applicationFilePath();
}

[[nodiscard]] QString Folder() {
	const auto result = cWorkingDir() + u"tdata/tgcheck_update"_q;
	QDir().mkpath(result);
	return result;
}

[[nodiscard]] QByteArray FileSha256(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return QByteArray();
	}
	auto hash = QCryptographicHash(QCryptographicHash::Sha256);
	hash.addData(&file);
	return hash.result().toHex();
}

void SetStatus(State state, QString version = QString(), int progress = 0) {
	State_().status = Status{
		.state = state,
		.version = version,
		.progress = progress,
	};
}

// A zlib stream read by parts (the patch streams are hundreds of MB
// unpacked: never whole in memory).
class Inflater final {
public:
	Inflater(const uchar *data, qint64 size) {
		inflateInit(&_stream);
		_stream.next_in = const_cast<Bytef*>(data);
		_stream.avail_in = uInt(size);
	}
	~Inflater() {
		inflateEnd(&_stream);
	}
	Inflater(const Inflater &) = delete;
	Inflater &operator=(const Inflater &) = delete;

	[[nodiscard]] bool read(uchar *to, qint64 size) {
		_stream.next_out = to;
		_stream.avail_out = uInt(size);
		while (_stream.avail_out > 0) {
			const auto code = inflate(&_stream, Z_NO_FLUSH);
			if (code == Z_STREAM_END) {
				return _stream.avail_out == 0;
			} else if (code != Z_OK) {
				return false;
			}
		}
		return true;
	}

private:
	z_stream _stream = {};

};

[[nodiscard]] qint64 Get64(const uchar *from) {
	auto result = quint64();
	for (auto i = 0; i != 8; ++i) {
		result |= quint64(from[i]) << (i * 8);
	}
	return qint64(result);
}

// The patch of the release script (tgcdiff): the new exe from the running
// one by "add" blocks (old bytes + byte differences) and "extra" blocks.
[[nodiscard]] bool ApplyPatch(
		const QString &source,
		const QString &patchPath,
		const QString &target) {
	constexpr auto kHeader = qint64(64);
	auto oldFile = QFile(source);
	auto patchFile = QFile(patchPath);
	auto outFile = QFile(target);
	if (!oldFile.open(QIODevice::ReadOnly)
		|| !patchFile.open(QIODevice::ReadOnly)
		|| !outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}
	const auto oldSize = oldFile.size();
	const auto patchSize = patchFile.size();
	const auto old = oldFile.map(0, oldSize);
	const auto patch = patchFile.map(0, patchSize);
	if (!old || !patch || patchSize < kHeader || memcmp(patch, "TGCDIFF1", 8)) {
		return false;
	}
	const auto newSize = Get64(patch + 8);
	const auto ctrlLen = Get64(patch + 16);
	const auto ctrlZ = Get64(patch + 24);
	const auto diffZ = Get64(patch + 40);
	const auto extraZ = Get64(patch + 56);
	if (newSize <= 0
		|| ctrlLen % 24
		|| ctrlZ < 0 || diffZ < 0 || extraZ < 0
		|| kHeader + ctrlZ + diffZ + extraZ != patchSize) {
		return false;
	}
	auto ctrl = Inflater(patch + kHeader, ctrlZ);
	auto diff = Inflater(patch + kHeader + ctrlZ, diffZ);
	auto extra = Inflater(patch + kHeader + ctrlZ + diffZ, extraZ);
	constexpr auto kChunk = qint64(1024 * 1024);
	auto buffer = QByteArray(kChunk, Qt::Uninitialized);
	const auto bytes = reinterpret_cast<uchar*>(buffer.data());
	auto newPos = qint64(0);
	auto oldPos = qint64(0);
	for (auto c = qint64(0); c != ctrlLen; c += 24) {
		uchar triple[24];
		if (!ctrl.read(triple, 24)) {
			return false;
		}
		const auto add = Get64(triple);
		const auto ext = Get64(triple + 8);
		const auto seek = Get64(triple + 16);
		if (add < 0
			|| ext < 0
			|| newPos + add + ext > newSize
			|| oldPos < 0
			|| oldPos + add > oldSize) {
			return false;
		}
		for (auto done = qint64(0); done != add;) {
			const auto part = std::min(kChunk, add - done);
			if (!diff.read(bytes, part)) {
				return false;
			}
			for (auto i = qint64(0); i != part; ++i) {
				bytes[i] = uchar(bytes[i] + old[oldPos + done + i]);
			}
			if (outFile.write(buffer.constData(), part) != part) {
				return false;
			}
			done += part;
		}
		for (auto done = qint64(0); done != ext;) {
			const auto part = std::min(kChunk, ext - done);
			if (!extra.read(bytes, part)
				|| outFile.write(buffer.constData(), part) != part) {
				return false;
			}
			done += part;
		}
		newPos += add + ext;
		oldPos += add + seek;
	}
	outFile.close();
	return (newPos == newSize) && (outFile.size() == newSize);
}

// The new exe in place of the running one: the running one is renamed
// (Windows allows it), removed on the next start.
[[nodiscard]] bool Install(const QString &ready) {
	const auto exe = ExePath();
	const auto old = exe + u".old"_q;
	QFile::remove(old);
	if (!QFile::rename(exe, old)) {
		return false;
	}
	if (!QFile::rename(ready, exe) && !QFile::copy(ready, exe)) {
		QFile::rename(old, exe);
		return false;
	}
	QFile::remove(ready);
	return true;
}

// The update is in place: a box that only restarts (no close, no Escape).
void ShowReadyBox(const QString &version) {
	auto &data = State_();
	if (data.boxShown) {
		return;
	}
	const auto window = Core::App().activePrimaryWindow();
	if (!window) {
		return;
	}
	data.boxShown = true;
	window->uiShow()->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"Обновление установлено"_q)));
		box->setCloseByEscape(false);
		box->setCloseByOutsideClick(false);
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			rpl::single(Window::Tr(u"TGMusic %1 загружен и установлен. Перезапустите приложение, чтобы начать работу в новой версии."_q).arg(version)),
			st::boxLabel));
		box->addButton(
			rpl::single(Window::Tr(u"Перезапустить"_q)),
			[] { Core::Restart(); });
	}), Ui::LayerOption::KeepOther);
}

// The answer to a check from the button: seen even when the text stays.
void ToastAbout(State state, const QString &version) {
	const auto window = Core::App().activePrimaryWindow();
	if (!window) {
		return;
	}
	const auto text = (state == State::Latest)
		? Window::Tr(u"У вас последняя версия TGMusic %1"_q).arg(CurrentVersion())
		: (state == State::Available)
		? Window::Tr(u"Доступна TGMusic %1"_q).arg(version)
		: (state == State::Failed)
		? Window::Tr(u"Не удалось проверить обновления"_q)
		: QString();
	if (!text.isEmpty()) {
		window->showToast(text);
	}
}

void Finish(State state, QString version = QString()) {
	State_().busy = false;
	SetStatus(state, version);
	if (state == State::Ready) {
		WhatsNew::Remember(version, State_().notes, State_().notesUrl);
		ShowReadyBox(version);
	}
}

// Downloads a file into the folder of the updates, reports the progress.
void Download(
		const QString &url,
		const QString &path,
		qint64 size,
		const QString &version,
		Fn<void(bool)> done) {
	auto file = std::make_shared<QFile>(path);
	if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		done(false);
		return;
	}
	auto fileRequest = Request(url);
	fileRequest.setRawHeader("Accept", "application/octet-stream");
	const auto reply = Network()->get(fileRequest);
	const auto written = std::make_shared<qint64>(0);
	const auto failed = std::make_shared<bool>(false);
	QObject::connect(reply, &QNetworkReply::readyRead, [=] {
		const auto bytes = reply->readAll();
		if (file->write(bytes) != bytes.size()) {
			*failed = true;
			reply->abort();
			return;
		}
		*written += bytes.size();
		if (size > 0) {
			SetStatus(
				State::Downloading,
				version,
				int(std::min(*written * 100 / size, qint64(100))));
		}
	});
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto rest = reply->readAll();
		if (!rest.isEmpty() && file->write(rest) != rest.size()) {
			*failed = true;
		}
		file->close();
		const auto ok = !*failed
			&& reply->error() == QNetworkReply::NoError
			&& (size <= 0 || file->size() == size);
		if (!ok) {
			file->remove();
		}
		done(ok);
	});
}

void InstallFull(
		const std::map<QString, Asset> &assets,
		const QString &version,
		const QByteArray &sha) {
	const auto i = assets.find(QString::fromLatin1(kExeAsset));
	if (i == end(assets)) {
		Finish(State::Failed);
		return;
	}
	const auto path = Folder() + u"/Telegram.exe.new"_q;
	Download(i->second.url, path, i->second.size, version, [=](bool ok) {
		if (!ok || FileSha256(path) != sha) {
			QFile::remove(path);
			Finish(State::Failed);
		} else if (!Install(path)) {
			Finish(State::Failed);
		} else {
			Finish(State::Ready, version);
		}
	});
}

void Update(const std::map<QString, Asset> &assets, const QString &version) {
	const auto shaAsset = assets.find(QString::fromLatin1(kHashAsset));
	if (shaAsset == end(assets)) {
		Finish(State::Failed);
		return;
	}
	SetStatus(State::Downloading, version, 0);
	auto shaRequest = Request(shaAsset->second.url);
	shaRequest.setRawHeader("Accept", "application/octet-stream");
	const auto reply = Network()->get(shaRequest);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto sha = reply->readAll().trimmed().left(64).toLower();
		if (reply->error() != QNetworkReply::NoError || sha.size() != 64) {
			Finish(State::Failed);
			return;
		}
		// The patch from this version: a few MB. Built against the
		// published exe: a local build of the same version does not fit,
		// then the whole exe is taken.
		const auto patch = assets.find(
			u"TGMusic-%1.patch"_q.arg(CurrentVersion()));
		if (patch == end(assets)) {
			InstallFull(assets, version, sha);
			return;
		}
		const auto patchPath = Folder() + u"/update.patch"_q;
		Download(
			patch->second.url,
			patchPath,
			patch->second.size,
			version,
			[=](bool ok) {
				if (!ok) {
					InstallFull(assets, version, sha);
					return;
				}
				const auto target = Folder() + u"/Telegram.exe.new"_q;
				const auto source = ExePath();
				crl::async([=] {
					QFile::remove(target);
					const auto applied = ApplyPatch(source, patchPath, target)
						&& (FileSha256(target) == sha);
					crl::on_main([=] {
						QFile::remove(patchPath);
						if (!applied) {
							QFile::remove(target);
							InstallFull(assets, version, sha);
						} else if (!Install(target)) {
							Finish(State::Failed);
						} else {
							Finish(State::Ready, version);
						}
					});
				});
			});
	});
}

void Check(bool manual) {
	auto &data = State_();
	if (data.busy) {
		return;
	} else if (CurrentStatus().state == State::Ready) {
		// Installed already: waits for the restart.
		SetStatus(State::Ready, CurrentStatus().version);
		return;
	} else if (!manual && CurrentStatus().state == State::Available) {
		// Found already: the plaque waits for the user.
		return;
	}
	data.busy = true;
	SetStatus(State::Checking);
	const auto url = u"https://api.github.com/repos/%1/releases?per_page=30"_q
		.arg(Repo());
	const auto reply = Network()->get(Request(url));
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError) {
			LOG(("TG Check update: the check failed, %1"
				).arg(reply->errorString()));
			Finish(manual ? State::Failed : State::Idle);
			if (manual) {
				ToastAbout(State::Failed, QString());
			}
			return;
		}
		const auto list = QJsonDocument::fromJson(reply->readAll()).array();
		auto best = QString();
		auto assets = std::map<QString, Asset>();
		for (const auto &value : list) {
			const auto release = value.toObject();
			const auto tag = release.value(u"tag_name"_q).toString();
			if (release.value(u"draft"_q).toBool()
				|| !tag.startsWith(QString::fromLatin1(kTagPrefix))) {
				continue;
			}
			const auto version = tag.mid(int(strlen(kTagPrefix)));
			if (!Newer(version, CurrentVersion())
				|| (!best.isEmpty() && !Newer(version, best))) {
				continue;
			}
			best = version;
			State_().notes = release.value(u"body"_q).toString();
			State_().notesUrl = release.value(u"html_url"_q).toString();
			assets.clear();
			for (const auto &asset : release.value(u"assets"_q).toArray()) {
				const auto object = asset.toObject();
				assets[object.value(u"name"_q).toString()] = Asset{
					// Through the API: the plain download links of GitHub
					// answer 504 at times, the API gives the file itself.
					.url = object.value(u"url"_q).toString().isEmpty()
						? object.value(u"browser_download_url"_q).toString()
						: object.value(u"url"_q).toString(),
					.size = qint64(object.value(u"size"_q).toDouble()),
				};
			}
		}
		if (best.isEmpty()) {
			Finish(State::Latest);
			if (manual) {
				ToastAbout(State::Latest, QString());
			}
			return;
		}
		// Not downloaded by itself: the user takes it when it suits.
		State_().pending = assets;
		State_().pendingVersion = best;
		Finish(State::Available, best);
		if (manual) {
			ToastAbout(State::Available, best);
		}
	});
}

// Telegram 7.5 colors the code in messages and shows the widgets in its own
// small process, an exe in the modules folder. The updates carry TGMusic.exe
// alone, so that exe is inside it and is put to its place when missing or
// left from another version. Not on the main thread.
void PlaceWidgetHelper(const QString &appFolder) {
	const auto module = GetModuleHandleW(nullptr);
	const auto info = FindResourceW(
		module,
		L"TGCHECK_WIDGET_HELPER",
		MAKEINTRESOURCEW(10));
	const auto loaded = info ? LoadResource(module, info) : nullptr;
	const auto data = loaded ? LockResource(loaded) : nullptr;
	const auto size = info ? qint64(SizeofResource(module, info)) : 0;
	if (!data || !size) {
		return;
	}
	const auto bytes = QByteArray::fromRawData(
		static_cast<const char*>(data),
		size);
	const auto folder = appFolder + u"/modules/x64"_q;
	const auto path = folder + u"/TelegramWidgetHelper.exe"_q;
	const auto same = [&] {
		auto file = QFile(path);
		return file.open(QIODevice::ReadOnly)
			&& (file.size() == size)
			&& (file.readAll() == bytes);
	};
	if (same()) {
		return;
	}
	QDir().mkpath(folder);
	const auto part = path + u".part"_q;
	auto file = QFile(part);
	const auto written = file.open(QIODevice::WriteOnly | QIODevice::Truncate)
		&& (file.write(bytes) == size)
		&& file.flush();
	file.close();
	if (written) {
		QFile::remove(path);
	}
	if (!written || !QFile::rename(part, path)) {
		QFile::remove(part);
	}
	LOG(("TG Check helper: %1").arg(same() ? "placed" : "not placed"));
}

} // namespace

QString CurrentVersion() {
	return QString::fromLatin1(TGC_DESKTOP_VERSION);
}

void Start() {
	auto &data = State_();
	if (data.started) {
		return;
	}
	data.started = true;
	// The exe of the previous version, renamed by the last update.
	QFile::remove(ExePath() + u".old"_q);
	crl::async([folder = QCoreApplication::applicationDirPath()] {
		PlaceWidgetHelper(folder);
	});
	data.timer = new QTimer(QCoreApplication::instance());
	QObject::connect(data.timer, &QTimer::timeout, [=] {
		State_().timer->setInterval(int(kCheckPeriod));
		Check(false);
	});
	data.timer->start(int(kFirstCheckDelay));
}

void CheckNow() {
	Start();
	Check(true);
}

void DownloadNow() {
	auto &data = State_();
	if (data.busy
		|| CurrentStatus().state != State::Available
		|| data.pendingVersion.isEmpty()) {
		return;
	}
	data.busy = true;
	Update(data.pending, data.pendingVersion);
}

Status CurrentStatus() {
	return State_().status.current();
}

rpl::producer<Status> StatusValue() {
	return State_().status.value();
}

void RestartToUpdate() {
	Core::Restart();
}

QString StatusText(const Status &status) {
	switch (status.state) {
	case State::Checking: return Window::Tr(u"Проверка обновлений…"_q);
	case State::Available:
		return Window::Tr(u"Скачать TGMusic %1"_q).arg(status.version);
	case State::Downloading:
		return Window::Tr(u"Загрузка %1 · %2%"_q)
			.arg(status.version)
			.arg(status.progress);
	case State::Ready:
		return Window::Tr(u"Перезапустить: TGMusic %1"_q).arg(status.version);
	case State::Latest:
		return Window::Tr(u"Последняя версия · %1"_q).arg(CurrentVersion());
	case State::Failed: return Window::Tr(u"Не удалось обновить · повторить"_q);
	case State::Idle: break;
	}
	return Window::Tr(u"Проверить обновления"_q);
}

rpl::producer<QString> StatusTextValue() {
	return StatusValue() | rpl::map(StatusText);
}

void Act() {
	const auto state = CurrentStatus().state;
	if (state == State::Ready) {
		RestartToUpdate();
	} else if (state == State::Available) {
		DownloadNow();
	} else if (state != State::Checking && state != State::Downloading) {
		CheckNow();
	}
}

} // namespace Window::Updater
