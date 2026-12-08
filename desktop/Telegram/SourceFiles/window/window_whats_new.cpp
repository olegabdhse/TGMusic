/*
TG Check: "What's new" after an update (see the header).
*/
#include "window/window_whats_new.h"

#include "window/window_lang.h"
#include "window/window_updater.h"
#include "settings.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/rp_widget.h"
#include "styles/style_layers.h"
#include "styles/style_basic.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QPointer>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>
#include <QtGui/QResizeEvent>
#include <QtGui/QWheelEvent>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtWidgets/QTextBrowser>
#include <QtWidgets/QScrollBar>

namespace Window::WhatsNew {
namespace {

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

// TGMusic: the notes of its own releases only, in their own folder; the
// notes kept by TG Check (tdata/tgcheck_update/notes-*.json, its "1.0.0"
// among them) are never shown and get deleted.
constexpr auto kRepo = "olegabdhse/TGMusic";

[[nodiscard]] QString Folder() {
	return cWorkingDir() + u"tdata/tgmusic_notes"_q;
}

[[nodiscard]] QString FileFor(const QString &version) {
	return Folder() + u"/notes-%1.json"_q.arg(version);
}

void DeleteOldNotes() {
	auto old = QDir(cWorkingDir() + u"tdata/tgcheck_update"_q);
	const auto list = old.entryList(
		{ u"notes-*.json"_q },
		QDir::Files);
	for (const auto &name : list) {
		old.remove(name);
	}
}

// Kept notes of this version from the TGMusic releases, else empty.
[[nodiscard]] QJsonObject Kept(const QString &version) {
	auto file = QFile(FileFor(version));
	if (!file.open(QIODevice::ReadOnly)) {
		return {};
	}
	const auto json = QJsonDocument::fromJson(file.readAll()).object();
	if (json.value(u"repo"_q).toString() != QString::fromLatin1(kRepo)
		|| json.value(u"version"_q).toString() != version
		|| json.value(u"notes"_q).toString().trimmed().isEmpty()) {
		file.close();
		QFile::remove(FileFor(version));
		return {};
	}
	return json;
}

[[nodiscard]] QSettings Ini() {
	return QSettings(
		cWorkingDir() + u"tdata/tgcheck_island.ini"_q,
		QSettings::IniFormat);
}

[[nodiscard]] QNetworkAccessManager *Network() {
	static const auto result = new QNetworkAccessManager(
		QCoreApplication::instance());
	return result;
}

// GitHub writes the pictures as HTML tags: Markdown pictures for Qt.
[[nodiscard]] QString Prepare(QString notes) {
	static const auto img = QRegularExpression(
		u"<img\\b[^>]*?\\bsrc=\"([^\"]+)\"[^>]*>"_q,
		QRegularExpression::CaseInsensitiveOption);
	notes.replace(img, u"\n\n![](\\1)\n\n"_q);
	// A bare link to a picture on its own line (GitHub shows it as one).
	static const auto bare = QRegularExpression(
		u"^(https://github\\.com/user-attachments/assets/\\S+)\\s*$"_q,
		QRegularExpression::MultilineOption);
	notes.replace(bare, u"![](\\1)"_q);
	return notes;
}

// The notes as on GitHub; the pictures come from the network and fit the
// width.
class NotesView final : public QTextBrowser {
public:
	explicit NotesView(QWidget *parent) : QTextBrowser(parent) {
		setFrameShape(QFrame::NoFrame);
		setOpenLinks(false);
		setOpenExternalLinks(false);
		// The box scrolls (as every box of Telegram): the text takes its
		// whole height, no scroll bars of Qt here.
		setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		viewport()->setAutoFillBackground(false);
		setStyleSheet(u"QTextBrowser { background: transparent; }"_q);
		auto palette = this->palette();
		palette.setColor(QPalette::Text, st::windowFg->c);
		palette.setColor(QPalette::Link, st::windowActiveTextFg->c);
		setPalette(palette);
		auto font = st::normalFont->f;
		font.setPixelSize(Px(14));
		setFont(font);
		document()->setDocumentMargin(Px(4));
		connect(this, &QTextBrowser::anchorClicked, [](const QUrl &url) {
			QDesktopServices::openUrl(url);
		});
	}

	void setNotes(const QString &markdown) {
		_markdown = markdown;
		relayout();
	}

	[[nodiscard]] rpl::producer<int> contentHeightValue() const {
		return _contentHeight.value();
	}

protected:
	QVariant loadResource(int type, const QUrl &name) override {
		if (type != QTextDocument::ImageResource
			|| (name.scheme() != u"https"_q && name.scheme() != u"http"_q)) {
			return QTextBrowser::loadResource(type, name);
		}
		const auto key = name.toString();
		const auto i = _images.find(key);
		if (i != _images.end()) {
			return fitted(i->second);
		}
		if (!_loading.contains(key)) {
			_loading.emplace(key);
			auto request = QNetworkRequest(name);
			request.setHeader(QNetworkRequest::UserAgentHeader, u"TGMusic-Desktop"_q);
			request.setAttribute(
				QNetworkRequest::RedirectPolicyAttribute,
				QNetworkRequest::NoLessSafeRedirectPolicy);
			const auto reply = Network()->get(request);
			const auto weak = QPointer<NotesView>(this);
			connect(reply, &QNetworkReply::finished, [=] {
				reply->deleteLater();
				if (!weak) {
					return;
				}
				auto image = QImage::fromData(reply->readAll());
				if (image.isNull()) {
					return;
				}
				weak->_images[key] = std::move(image);
				// Laid out again with the picture in place.
				weak->relayout();
			});
		}
		// A thin empty line while the picture loads.
		auto empty = QImage(QSize(1, 1), QImage::Format_ARGB32_Premultiplied);
		empty.fill(Qt::transparent);
		return empty;
	}

	void resizeEvent(QResizeEvent *e) override {
		QTextBrowser::resizeEvent(e);
		if (e->oldSize().width() != width()) {
			relayout();
		}
	}

	void wheelEvent(QWheelEvent *e) override {
		// The box scrolls, not this view.
		e->ignore();
	}

private:
	[[nodiscard]] QImage fitted(const QImage &image) const {
		const auto max = viewport()->width() - Px(12);
		if (max <= 0 || image.width() <= max) {
			return image;
		}
		return image.scaledToWidth(max, Qt::SmoothTransformation);
	}

	void relayout() {
		if (_markdown.isEmpty()) {
			return;
		}
		setMarkdown(_markdown);
		document()->setTextWidth(viewport()->width());
		_contentHeight = int(std::ceil(document()->size().height()));
	}

	QString _markdown;
	rpl::variable<int> _contentHeight = 0;
	std::map<QString, QImage> _images;
	std::set<QString> _loading;

};

} // namespace

void Remember(const QString &version, const QString &notes, const QString &url) {
	QDir().mkpath(Folder());
	auto file = QFile(FileFor(version));
	if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		file.write(QJsonDocument(QJsonObject{
			{ u"repo"_q, QString::fromLatin1(kRepo) },
			{ u"version"_q, version },
			{ u"notes"_q, notes },
			{ u"url"_q, url },
		}).toJson(QJsonDocument::Compact));
	}
}

void Show(std::shared_ptr<Ui::Show> show, const QString &version) {
	const auto json = Kept(version);
	if (json.isEmpty()) {
		return;
	}
	const auto notes = Prepare(json.value(u"notes"_q).toString());
	const auto url = json.value(u"url"_q).toString();
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(
			Window::Tr(u"Что нового в TGMusic %1"_q).arg(version)));
		box->setWidth(Px(600));
		// Taller notes scroll inside the box, as everywhere in Telegram.
		box->setMaxHeight(Px(600));
		const auto holder = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::margins(
				st::boxRowPadding.left() - Px(4),
				0,
				st::boxRowPadding.right() - Px(4),
				0));
		const auto view = new NotesView(holder);
		holder->widthValue() | rpl::on_next([=](int width) {
			view->resize(width, std::max(view->height(), 1));
		}, holder->lifetime());
		view->contentHeightValue() | rpl::on_next([=](int height) {
			view->resize(holder->width(), height);
			holder->resize(holder->width(), height);
		}, holder->lifetime());
		view->setNotes(notes);
		view->show();
		(void)url;
		box->addButton(
			rpl::single(Window::Tr(u"Закрыть"_q)),
			[=] { box->closeBox(); });
	}));
}

void ShowIfNeeded(std::shared_ptr<Ui::Show> show) {
	const auto version = Updater::CurrentVersion();
	DeleteOldNotes();
	if (Ini().value(u"whats_new_shown"_q).toString() == version) {
		return;
	}
	const auto showNow = [=] {
		if (!show->valid()) {
			return;
		}
		Ini().setValue(u"whats_new_shown"_q, version);
		Show(show, version);
	};
	if (!Kept(version).isEmpty()) {
		// After the window is shown and settled.
		crl::on_main(showNow);
		return;
	}
	// Came by another way (TG Check moved itself here, the installer): the
	// notes of this version from its TGMusic release; nothing until then.
	auto request = QNetworkRequest(QUrl(
		u"https://api.github.com/repos/%1/releases/tags/v%2"_q
			.arg(QString::fromLatin1(kRepo), version)));
	request.setHeader(QNetworkRequest::UserAgentHeader, u"TGMusic-Desktop"_q);
	request.setRawHeader("Accept", "application/vnd.github+json");
	const auto reply = Network()->get(request);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (reply->error() != QNetworkReply::NoError) {
			return;
		}
		const auto json = QJsonDocument::fromJson(reply->readAll()).object();
		const auto notes = json.value(u"body"_q).toString();
		if (notes.trimmed().isEmpty()
			|| json.value(u"tag_name"_q).toString() != (u"v"_q + version)) {
			return;
		}
		Remember(version, notes, json.value(u"html_url"_q).toString());
		showNow();
	});
}

} // namespace Window::WhatsNew
