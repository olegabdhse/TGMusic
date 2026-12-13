/*
TG Check: the connection choice, see window_connection.h.
*/
#include "window/window_connection.h"
#include "window/window_updater_version.h"
#include "window/window_lang.h"
#include "lang/lang_keys.h"

#include "window/window_session_controller.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/core_settings_proxy.h"
#include "mtproto/mtproto_proxy_data.h"
#include "mtproto/facade.h"
#include "mtproto/mtp_instance.h"
#include "mtproto/sender.h"
#include "boxes/connection_box.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include <QtCore/QPointer>
#include "main/main_session.h"
#include "window/window_cast.h"
#include "history/history.h"
#include "data/data_folder.h"
#include <QtGui/QClipboard>
#include "apiwrap.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_peer_id.h"
#include "base/unixtime.h"
#include "base/call_delayed.h"
#include "base/random.h"
#include "window/window_controller.h"
#include "ui/boxes/confirm_box.h"
#include "ui/basic_click_handlers.h"
#include "qr/qr_generate.h"
#include "settings.h"
#include "storage/localstorage.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/buttons.h"
#include "ui/vertical_list.h"
#include "ui/painter.h"
#include "ui/abstract_button.h"
#include "styles/style_menu_icons.h"
#include "styles/style_layers.h"
#include "styles/style_boxes.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QSslCertificate>
#include <QtNetwork/QSslSocket>
#include <QtNetwork/QSslConfiguration>
#include <QtNetwork/QSslError>
#include <QtCore/QRandomGenerator>
#include <QtCore/QDateTime>
#include <QtCore/QSysInfo>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include <windows.h>
#include <wininet.h>

#pragma comment(lib, "wininet.lib")

// Written by the build script from the build settings; the values are not
// in the sources and never shown.
#if __has_include("../../../out/tgcheck_build_secrets.h")
#include "../../../out/tgcheck_build_secrets.h"
#endif

#ifndef TGC_BUILTIN_PROXY
#define TGC_BUILTIN_PROXY ""
#endif
#ifndef TGC_XRAY
#define TGC_XRAY ""
#endif
#ifndef TGC_XRAY_ALT
#define TGC_XRAY_ALT ""
#endif
#ifndef TGC_RESERVE_HOST
#define TGC_RESERVE_HOST ""
#endif
#ifndef TGC_XRAY_XHTTP
#define TGC_XRAY_XHTTP ""
#endif
#ifndef TGC_XRAY_XHTTP_ALT
#define TGC_XRAY_XHTTP_ALT ""
#endif
#ifndef TGC_VPN_API
#define TGC_VPN_API ""
#endif
#ifndef TGC_VPN_PIN
#define TGC_VPN_PIN ""
#endif

namespace Window {
namespace {

// The official xray.exe of XTLS/Xray-core v26.10.31, as in the TG Check app:
// checked before each start, a changed file is not run.
constexpr auto kXraySha256 = "d5b558191cccb1e92a5772b68b8cab67717b26f634b0f15153215f65ae982a7e";

enum class Choice {
	None,
	BuiltIn,
	Vpn,
	Own,
	Direct,
};

[[nodiscard]] QString ChoiceFile() {
	return cWorkingDir() + u"tdata/tgcheck_island.ini"_q;
}

[[nodiscard]] Choice SavedChoice() {
	const auto value = QSettings(ChoiceFile(), QSettings::IniFormat).value(
		u"connection"_q).toString();
	return (value == u"builtin"_q)
		? Choice::BuiltIn
		: (value == u"vpn"_q)
		? Choice::Vpn
		: (value == u"own"_q)
		? Choice::Own
		: (value == u"direct"_q)
		? Choice::Direct
		: Choice::None;
}

void SaveChoice(Choice choice) {
	auto settings = QSettings(ChoiceFile(), QSettings::IniFormat);
	settings.setValue(u"connection"_q, (choice == Choice::BuiltIn)
		? u"builtin"_q
		: (choice == Choice::Vpn)
		? u"vpn"_q
		: (choice == Choice::Own)
		? u"own"_q
		: u"direct"_q);
}

// t.me/proxy?server=&port=&secret=, tg://proxy?..., t.me/socks?...,
// socks5://[user:pass@]host:port.
[[nodiscard]] MTP::ProxyData ParseProxy(const QString &link) {
	auto result = MTP::ProxyData();
	const auto url = QUrl(link.trimmed());
	if (url.scheme() == u"socks5"_q) {
		result.type = MTP::ProxyData::Type::Socks5;
		result.host = url.host();
		result.port = url.port(1080);
		result.user = url.userName();
		result.password = url.password();
		return result;
	}
	const auto query = QUrlQuery(url);
	const auto path = url.path().toLower();
	const auto socks = path.endsWith(u"socks"_q) || (url.host() == u"socks"_q);
	result.type = socks
		? MTP::ProxyData::Type::Socks5
		: MTP::ProxyData::Type::Mtproto;
	result.host = query.queryItemValue(u"server"_q);
	result.port = query.queryItemValue(u"port"_q).toUInt();
	if (socks) {
		result.user = query.queryItemValue(u"user"_q);
		result.password = query.queryItemValue(u"pass"_q);
	} else {
		result.password = query.queryItemValue(u"secret"_q);
	}
	if (result.host.isEmpty() || !result.port) {
		return MTP::ProxyData();
	}
	return result;
}

[[nodiscard]] bool HasBuiltIn() {
	return bool(ParseProxy(QString::fromUtf8(TGC_BUILTIN_PROXY)));
}

[[nodiscard]] QString XrayPath();

// The tunnel goes by XHTTP when the build has its entries: the same Reality
// masking (the same domains and keys), but the connections of the browsers
// ride inside a few long ones, as Telegram's do, instead of a new handshake
// through the tunnel for each. The TCP entries stay for builds without it.
[[nodiscard]] QString MainXrayLink() {
	const auto xhttp = QString::fromUtf8(TGC_XRAY_XHTTP).trimmed();
	return xhttp.startsWith(u"vless://"_q, Qt::CaseInsensitive)
		? xhttp
		: QString::fromUtf8(TGC_XRAY).trimmed();
}

[[nodiscard]] QString AltXrayEntries() {
	const auto xhttp = QString::fromUtf8(TGC_XRAY_XHTTP).trimmed();
	return xhttp.startsWith(u"vless://"_q, Qt::CaseInsensitive)
		? QString::fromUtf8(TGC_XRAY_XHTTP_ALT)
		: QString::fromUtf8(TGC_XRAY_ALT);
}

[[nodiscard]] bool HasVpn() {
	return MainXrayLink().startsWith(u"vless://"_q, Qt::CaseInsensitive)
		&& !XrayPath().isEmpty();
}

// ---- The paid access (the tgmusic-vpn service on our server).
//
// A key of its own for each device: the server gives it to a device bound to
// a Telegram profile with the access (a day of the trial, paid, or free for
// the chosen ones). The device is bound by the bot: the app starts it from
// the signed in account with the secret code of the device, so the profile
// is told by Telegram, not by the app. To sign in at all, a short key of the
// "login" inbound: an hour, the servers of Telegram only.
struct Access {
	QString state; // none, login, trial, paid, exempt, expired, limit.
	TimeId until = 0;
	QString uuid;
	int port = 0;
	// The entries of the tunnel from the server (its own settings: ports,
	// masking, keys of Reality), the build's ones only before the first.
	QStringList links;
	QString bot;
	int price = 0;
	bool loaded = false;
	bool asking = false;
	TimeId warnedUntil = 0;
	// Unbound by its owner in the bot: not bound again by itself.
	bool unbound = false;
	// v3: the state of the subscription of the device while it reaches
	// Telegram with a login key (no access): "expired".
	QString access;
	TimeId accessUntil = 0;
	// The account that pays for this device (0: none, < 0: the device alone).
	int64 owner = 0;
};

[[nodiscard]] Access &CurrentAccess() {
	static auto result = Access();
	return result;
}

[[nodiscard]] rpl::event_stream<> &AccessStream() {
	static auto result = rpl::event_stream<>();
	return result;
}

[[nodiscard]] bool PaidVpn() {
	return !QString::fromUtf8(TGC_VPN_API).trimmed().isEmpty();
}

[[nodiscard]] bool ActiveState(const QString &state) {
	return (state == u"trial"_q)
		|| (state == u"paid"_q)
		|| (state == u"exempt"_q);
}

[[nodiscard]] bool HasDeviceKey(const Access &access) {
	return ActiveState(access.state) && !access.uuid.isEmpty();
}

// v3: the state of the subscription: the device's own, or that of its
// profile while it has only a login key.
[[nodiscard]] QString AccessState(const Access &access) {
	return (!ActiveState(access.state) && !access.access.isEmpty())
		? access.access
		: access.state;
}

[[nodiscard]] bool HasLoginKey(const Access &access) {
	return (access.state == u"login"_q)
		&& !access.uuid.isEmpty()
		&& access.port > 0
		&& access.until > base::unixtime::now() + 60;
}

[[nodiscard]] QString AccessFile() {
	return cWorkingDir() + u"tdata/tgcheck_vpn.ini"_q;
}

// The secret of this device: made once, known to the app and (by its hash)
// to the server only.
[[nodiscard]] QString DeviceCode() {
	static auto result = QString();
	if (!result.isEmpty()) {
		return result;
	}
	auto settings = QSettings(AccessFile(), QSettings::IniFormat);
	result = settings.value(u"device"_q).toString();
	static const auto valid = QRegularExpression(u"^[A-Za-z0-9_-]{32,60}$"_q);
	if (!valid.match(result).hasMatch()) {
		auto bytes = QByteArray(32, Qt::Uninitialized);
		for (auto i = 0; i != bytes.size(); i += 4) {
			const auto value = QRandomGenerator::system()->generate();
			memcpy(bytes.data() + i, &value, 4);
		}
		result = QString::fromLatin1(bytes.toBase64(
			QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
		settings.setValue(u"device"_q, result);
	}
	return result;
}

void LoadAccess() {
	auto &access = CurrentAccess();
	if (access.loaded) {
		return;
	}
	access.loaded = true;
	const auto settings = QSettings(AccessFile(), QSettings::IniFormat);
	// The last answer of the server: the tunnel starts with it at once,
	// before the server answers again (or when it cannot be reached).
	access.state = settings.value(u"state"_q).toString();
	access.until = TimeId(settings.value(u"until"_q).toLongLong());
	access.uuid = settings.value(u"key"_q).toString();
	access.links = settings.value(u"links"_q).toStringList();
	access.bot = settings.value(u"bot"_q).toString();
	access.price = settings.value(u"price"_q).toInt();
	access.warnedUntil = TimeId(settings.value(u"warned"_q).toLongLong());
	if (!ActiveState(access.state)) {
		access.uuid = QString();
		access.links = QStringList();
		access.state = QString();
	}
}

void SaveAccess() {
	const auto &access = CurrentAccess();
	auto settings = QSettings(AccessFile(), QSettings::IniFormat);
	const auto keep = ActiveState(access.state);
	settings.setValue(u"state"_q, keep ? access.state : QString());
	settings.setValue(u"until"_q, qint64(access.until));
	settings.setValue(u"key"_q, keep ? access.uuid : QString());
	settings.setValue(u"links"_q, keep ? access.links : QStringList());
	settings.setValue(u"bot"_q, access.bot);
	settings.setValue(u"price"_q, access.price);
	settings.setValue(u"warned"_q, qint64(access.warnedUntil));
}

// HTTPS to our server, its own certificate checked by its fingerprint (no
// authority signs it; another one is never trusted). Directly: never through
// the tunnel or the proxy of Windows.
void AskVpnServer(
		const QString &path,
		Fn<void(QJsonObject answer, int status)> done,
		QJsonObject extra = QJsonObject()) {
	static auto network = (QNetworkAccessManager*)nullptr;
	if (!network) {
		network = new QNetworkAccessManager(QCoreApplication::instance());
		network->setProxy(QNetworkProxy::NoProxy);
	}
	auto request = QNetworkRequest(QUrl(
		u"https://"_q + QString::fromUtf8(TGC_VPN_API).trimmed() + path));
	request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);
	request.setTransferTimeout(12000);
	auto body = QJsonObject();
	body.insert(u"code"_q, DeviceCode());
	// What the device is, for the list of the devices in the bot.
	auto system = QSysInfo::prettyProductName();
	system = system.section(u" Version"_q, 0, 0).trimmed();
	body.insert(u"platform"_q, system);
	body.insert(u"name"_q, QSysInfo::machineHostName());
	body.insert(u"app"_q, u"TGMusic "_q + QString::fromLatin1(TGC_DESKTOP_VERSION));
	// The machine (MachineGuid of Windows), only as a hash: a reinstall or a
	// second copy on the same machine replaces its old place in the limit,
	// two machines with the same name never do.
	static const auto machine = [] {
		const auto id = QSysInfo::machineUniqueId();
		return id.isEmpty()
			? QString()
			: QString::fromLatin1(QCryptographicHash::hash(
				"tgmusic-machine:" + id,
				QCryptographicHash::Sha256).toHex().left(32));
	}();
	if (!machine.isEmpty()) {
		body.insert(u"machine"_q, machine);
	}
	// v3: the subscription on the devices (no start of the bot to bind).
	body.insert(u"v"_q, 2);
	// The cast: the devices of every account signed in here (until signed
	// out), believed by the server only on a network of their devices.
	body.insert(u"accounts"_q, VpnAccountIds());
	for (auto i = extra.begin(); i != extra.end(); ++i) {
		body.insert(i.key(), i.value());
	}
	const auto reply = network->post(
		request,
		QJsonDocument(body).toJson(QJsonDocument::Compact));
	const auto pin = QByteArray(TGC_VPN_PIN).trimmed().toLower();
	const auto pinned = [=] {
		return !pin.isEmpty() && (reply->sslConfiguration().peerCertificate(
		).digest(QCryptographicHash::Sha256).toHex() == pin);
	};
	QObject::connect(reply, &QNetworkReply::sslErrors, [=](
			const QList<QSslError> &errors) {
		if (pinned()) {
			reply->ignoreSslErrors(errors);
		}
	});
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (!pinned() || !status) {
			LOG(("TG Check vpn: the server did not answer (%1)."
				).arg(int(reply->error())));
			done(QJsonObject(), 0);
			return;
		}
		done(QJsonDocument::fromJson(reply->readAll()).object(), status);
	});
}

void RestartTunnelForKey();
void MaybeWarnAccess();
void ProveAccounts(const QJsonArray &linked);

void ApplyAccessAnswer(const QJsonObject &answer) {
	if (answer.isEmpty()) {
		return;
	}
	auto &access = CurrentAccess();
	const auto wasKey = access.uuid;
	const auto wasLinks = access.links;
	const auto wasState = access.state;
	access.state = answer.value(u"state"_q).toString();
	access.until = TimeId(answer.value(u"until"_q).toVariant().toLongLong());
	access.uuid = answer.value(u"uuid"_q).toString();
	access.port = answer.value(u"port"_q).toInt();
	access.unbound = answer.value(u"unbound"_q).toBool();
	access.access = ActiveState(access.state)
		? QString()
		: answer.value(u"access"_q).toString();
	access.accessUntil = TimeId(
		answer.value(u"access_until"_q).toVariant().toLongLong());
	access.owner = answer.value(u"user"_q).toVariant().toLongLong();
	if (answer.contains(u"linked"_q)) {
		ProveAccounts(answer.value(u"linked"_q).toArray());
	}
	access.links = QStringList();
	for (const auto &value : answer.value(u"links"_q).toArray()) {
		const auto link = value.toString().trimmed();
		if (link.startsWith(u"vless://"_q, Qt::CaseInsensitive)) {
			access.links.push_back(link);
		}
	}
	if (const auto bot = answer.value(u"bot"_q).toString(); !bot.isEmpty()) {
		access.bot = bot;
	}
	if (const auto price = answer.value(u"price"_q).toInt()) {
		access.price = price;
	}
	SaveAccess();
	if (access.state != wasState) {
		LOG(("TG Check vpn: %1").arg(access.state));
	}
	AccessStream().fire({});
	if (access.uuid != wasKey || access.links != wasLinks) {
		RestartTunnelForKey();
	}
	MaybeWarnAccess();
}

void RefreshAccess(Fn<void()> done = nullptr) {
	if (!PaidVpn()) {
		return;
	}
	LoadAccess();
	AskVpnServer(u"/v1/status"_q, [=](QJsonObject answer, int status) {
		if (status == 200) {
			ApplyAccessAnswer(answer);
		}
		if (done) {
			done();
		}
	});
}

// A key to start the tunnel with: the device's own one, else the short one
// to sign in (and to bind the device).
void EnsureKey(Fn<void(bool)> done) {
	LoadAccess();
	const auto &access = CurrentAccess();
	if (!PaidVpn() || HasDeviceKey(access) || HasLoginKey(access)) {
		done(true);
		return;
	}
	AskVpnServer(u"/v1/login"_q, [=](QJsonObject answer, int status) {
		if (status == 200 || status == 429) {
			ApplyAccessAnswer(answer);
		}
		const auto &access = CurrentAccess();
		done(HasDeviceKey(access) || HasLoginKey(access));
	});
}

[[nodiscard]] QString WithKey(QString link, const QString &key, int port) {
	static const auto id = QRegularExpression(
		u"^(vless://)[^@]+@"_q,
		QRegularExpression::CaseInsensitiveOption);
	link.replace(id, u"\\1"_q + key + u"@"_q);
	if (port > 0) {
		static const auto portExpression = QRegularExpression(
			u"(@(?:\\[[^\\]]+\\]|[^:/?#@]+):)\\d+"_q);
		link.replace(portExpression, u"\\1"_q + QString::number(port));
	}
	return link;
}

// The tunnel's entries: "port:domain" of TG_XRAY_ALT change the port and the
// masking domain (in Russia the connections with some domains are cut), and
// the reserve host goes first for each one.
[[nodiscard]] std::vector<QString> BaseXrayLinks() {
	const auto link = MainXrayLink();
	if (!link.startsWith(u"vless://"_q, Qt::CaseInsensitive)) {
		return {};
	}
	auto entries = std::vector<QString>();
	for (const auto &part : AltXrayEntries().split(',', Qt::SkipEmptyParts)) {
		const auto pair = part.trimmed().split(':');
		if (pair.size() != 2 || !pair[0].toInt() || pair[1].isEmpty()) {
			continue;
		}
		// No look-behind of a variable length (PCRE does not take it: the
		// port stayed the old one and the server dropped the entry), the
		// host is captured and put back.
		auto entry = link;
		static const auto port = QRegularExpression(u"(@(?:\\[[^\\]]+\\]|[^:/?#@]+):)\\d+"_q);
		static const auto sni = QRegularExpression(u"([?&]sni=)[^&#]*"_q);
		entry.replace(port, u"\\1"_q + pair[0].trimmed());
		entry.replace(sni, u"\\1"_q + pair[1].trimmed());
		entries.push_back(entry);
	}
	// The link itself as it is goes last.
	if (!ranges::contains(entries, link)) {
		entries.push_back(link);
	}
	const auto reserve = QString::fromUtf8(TGC_RESERVE_HOST).trimmed();
	if (reserve.isEmpty()) {
		return entries;
	}
	auto result = std::vector<QString>();
	static const auto host = QRegularExpression(u"@(\\[[^\\]]+\\]|[^:/?#@]+)"_q);
	for (const auto &entry : entries) {
		auto reserved = entry;
		reserved.replace(host, u"@"_q + reserve);
		result.push_back(reserved);
		result.push_back(entry);
	}
	return result;
}

// vless://id@host:port?security=reality&sni=&pbk=&sid=&fp=&flow= → the
// Xray settings: SOCKS5 in on 127.0.0.1, VLESS out.
// The entries with the key of this device; the login key goes by its own
// inbound only (the main entry's settings, its port). No key, no entries.
[[nodiscard]] std::vector<QString> XrayLinks() {
	auto result = BaseXrayLinks();
	if (!PaidVpn()) {
		return result;
	}
	const auto &access = CurrentAccess();
	if ((HasDeviceKey(access) || HasLoginKey(access))
		&& !access.links.isEmpty()) {
		// The server's entries as they are.
		return std::vector<QString>(access.links.begin(), access.links.end());
	} else if (HasDeviceKey(access)) {
		for (auto &link : result) {
			link = WithKey(link, access.uuid, 0);
		}
		return result;
	} else if (HasLoginKey(access)) {
		auto login = std::vector<QString>();
		const auto main = WithKey(MainXrayLink(), access.uuid, access.port);
		const auto reserve = QString::fromUtf8(TGC_RESERVE_HOST).trimmed();
		if (!reserve.isEmpty()) {
			static const auto host = QRegularExpression(
				u"@(\\[[^\\]]+\\]|[^:/?#@]+)"_q);
			auto reserved = main;
			reserved.replace(host, u"@"_q + reserve);
			login.push_back(reserved);
		}
		login.push_back(main);
		return login;
	}
	return {};
}

[[nodiscard]] QJsonObject XrayOutbound(const QString &tag, const QString &link) {
	const auto url = QUrl(link);
	const auto query = QUrlQuery(url);
	const auto value = [&](const QString &key, const QString &fallback) {
		const auto result = query.queryItemValue(key, QUrl::FullyDecoded);
		return result.isEmpty() ? fallback : result;
	};
	const auto network = value(u"type"_q, u"tcp"_q);
	const auto xhttp = (network == u"xhttp"_q);
	auto user = QJsonObject{
		{ u"id"_q, QUrl::fromPercentEncoding(url.userName(QUrl::FullyEncoded).toUtf8()) },
		{ u"encryption"_q, u"none"_q },
	};
	if (!xhttp) {
		// Vision is for the plain TCP only.
		user.insert(u"flow"_q, value(u"flow"_q, u"xtls-rprx-vision"_q));
	}
	auto stream = QJsonObject{
		{ u"network"_q, network },
		{ u"security"_q, u"reality"_q },
		{ u"realitySettings"_q, QJsonObject{
			{ u"serverName"_q, value(u"sni"_q, QString()) },
			{ u"fingerprint"_q, value(u"fp"_q, u"chrome"_q) },
			{ u"publicKey"_q, value(u"pbk"_q, QString()) },
			{ u"shortId"_q, value(u"sid"_q, QString()) },
		} },
	};
	if (xhttp) {
		stream.insert(u"xhttpSettings"_q, QJsonObject{
			{ u"path"_q, value(u"path"_q, u"/"_q) },
			{ u"mode"_q, value(u"mode"_q, u"auto"_q) },
		});
	}
	return QJsonObject{
		{ u"tag"_q, tag },
		{ u"protocol"_q, u"vless"_q },
		{ u"settings"_q, QJsonObject{
			{ u"vnext"_q, QJsonArray{ QJsonObject{
				{ u"address"_q, url.host() },
				{ u"port"_q, url.port(443) },
				{ u"users"_q, QJsonArray{ user } },
			} } },
		} },
		{ u"streamSettings"_q, stream },
	};
}

// As the Android app: one Xray with every entry, it measures them itself and
// uses the fastest that answers, moving to another when one stops.
[[nodiscard]] QByteArray XrayConfig(
		const std::vector<QString> &links,
		int localPort,
		int httpPort) {
	auto outbounds = QJsonArray();
	for (auto i = 0; i != int(links.size()); ++i) {
		outbounds.push_back(XrayOutbound(u"t%1"_q.arg(i + 1), links[i]));
	}
	// Past the tunnel: the Russian sites (through it they are slower many
	// times, and some, as Gosuslugi, do not open from abroad at all) and the
	// local network. Matched by the name, so no geo files are needed.
	outbounds.push_back(QJsonObject{
		{ u"tag"_q, u"direct"_q },
		{ u"protocol"_q, u"freedom"_q },
	});
	auto directDomains = QJsonArray();
	for (const auto &domain : {
		"ru", "su", "xn--p1ai", "xn--p1acf", "xn--d1acj3b", "by", "kz",
		"yandex.com", "yandex.net", "yastatic.net", "yandex.cloud",
		"ya.cc", "yango.com", "vk.com", "vk.me", "vk.cc", "vkuser.net",
		"vkuseraudio.net", "vkuservideo.net", "userapi.com", "vk-cdn.net",
		"vkontakte.com", "mycdn.me", "okcdn.ru", "max.im", "mail.ru",
		"imgsmail.ru", "wbbasket.ru", "wbstatic.net", "wb.ru",
		"ozone.ru", "ozonusercontent.com", "avito.st", "sber.ru",
		"sberbank.com", "tbank.ru", "tinkoff.ru", "rutube.ru",
		"kinopoisk.ru", "dzen.ru", "2gis.com", "drom.ru", "hh.ru",
		"rzd.ru", "gosuslugi.ru", "nalog.gov.ru", "mos.ru",
	}) {
		directDomains.push_back(u"domain:"_q + QString::fromLatin1(domain));
	}
	const auto sniffing = QJsonObject{
		{ u"enabled"_q, true },
		{ u"destOverride"_q, QJsonArray{ u"http"_q, u"tls"_q, u"quic"_q } },
		{ u"routeOnly"_q, true },
	};
	const auto config = QJsonObject{
		{ u"log"_q, QJsonObject{ { u"loglevel"_q, u"warning"_q } } },
		{ u"inbounds"_q, QJsonArray{
			QJsonObject{
				{ u"listen"_q, u"127.0.0.1"_q },
				{ u"port"_q, localPort },
				{ u"protocol"_q, u"socks"_q },
				{ u"settings"_q, QJsonObject{ { u"udp"_q, true } } },
				{ u"sniffing"_q, sniffing },
			},
			// The proxy of Windows for the browsers and the other apps.
			QJsonObject{
				{ u"listen"_q, u"127.0.0.1"_q },
				{ u"port"_q, httpPort },
				{ u"protocol"_q, u"http"_q },
				{ u"sniffing"_q, sniffing },
			},
		} },
		{ u"outbounds"_q, outbounds },
		{ u"routing"_q, QJsonObject{
			{ u"domainStrategy"_q, u"AsIs"_q },
			{ u"balancers"_q, QJsonArray{ QJsonObject{
				{ u"tag"_q, u"b"_q },
				{ u"selector"_q, QJsonArray{ u"t"_q } },
				{ u"strategy"_q, QJsonObject{ { u"type"_q, u"leastPing"_q } } },
			} } },
			{ u"rules"_q, QJsonArray{
				QJsonObject{
					{ u"type"_q, u"field"_q },
					{ u"domain"_q, directDomains },
					{ u"outboundTag"_q, u"direct"_q },
				},
				QJsonObject{
					{ u"type"_q, u"field"_q },
					{ u"ip"_q, QJsonArray{
						u"10.0.0.0/8"_q,
						u"172.16.0.0/12"_q,
						u"192.168.0.0/16"_q,
						u"127.0.0.0/8"_q,
						u"169.254.0.0/16"_q,
						u"fc00::/7"_q,
						u"fe80::/10"_q,
					} },
					{ u"outboundTag"_q, u"direct"_q },
				},
				QJsonObject{
					{ u"type"_q, u"field"_q },
					{ u"network"_q, u"tcp,udp"_q },
					{ u"balancerTag"_q, u"b"_q },
				},
			} },
		} },
		{ u"observatory"_q, QJsonObject{
			{ u"subjectSelector"_q, QJsonArray{ u"t"_q } },
			{ u"probeUrl"_q, u"https://www.google.com/generate_204"_q },
			{ u"probeInterval"_q, u"1m"_q },
			{ u"enableConcurrency"_q, true },
		} },
	};
	return QJsonDocument(config).toJson(QJsonDocument::Compact);
}

[[nodiscard]] bool GenuineXray(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return false;
	}
	auto hash = QCryptographicHash(QCryptographicHash::Sha256);
	hash.addData(&file);
	return hash.result().toHex() == QByteArray(kXraySha256);
}

// Xray goes inside Telegram.exe (as xray.exe.gz in the TG Check app): the
// one next to the exe is taken when it is genuine, else the built-in copy is
// written once into tdata and checked by its hash before every start.
[[nodiscard]] QString XrayPath() {
	static auto cached = QString();
	if (!cached.isEmpty() && GenuineXray(cached)) {
		return cached;
	}
	const auto besideExe = QCoreApplication::applicationDirPath() + u"/xray.exe"_q;
	if (GenuineXray(besideExe)) {
		return cached = besideExe;
	}
	const auto folder = cWorkingDir() + u"tdata/tgcheck_xray"_q;
	const auto path = folder + u"/xray.exe"_q;
	if (GenuineXray(path)) {
		return cached = path;
	}
	QDir().mkpath(folder);
	QFile::remove(path);
	const auto module = GetModuleHandleW(nullptr);
	const auto info = FindResourceW(module, L"TGCHECK_XRAY", MAKEINTRESOURCEW(10));
	const auto loaded = info ? LoadResource(module, info) : nullptr;
	const auto data = loaded ? LockResource(loaded) : nullptr;
	const auto size = info ? SizeofResource(module, info) : 0;
	if (!data || !size) {
		return QString();
	}
	auto target = QFile(path + u".part"_q);
	if (!target.open(QIODevice::WriteOnly | QIODevice::Truncate)
		|| target.write(static_cast<const char*>(data), qint64(size)) != qint64(size)) {
		target.close();
		target.remove();
		return QString();
	}
	target.close();
	if (!target.rename(path) || !GenuineXray(path)) {
		QFile::remove(path);
		return QString();
	}
	return cached = path;
}

[[nodiscard]] int FreePort() {
	auto server = QTcpServer();
	if (!server.listen(QHostAddress::LocalHost, 0)) {
		return 0;
	}
	const auto result = int(server.serverPort());
	server.close();
	return result;
}

// The same ports every time: Telegram's proxy stays valid across restarts.
constexpr auto kTunnelPort = 28917;
constexpr auto kTunnelHttpPort = 28918;
constexpr auto kTunnelRestart = 3000;
constexpr auto kTunnelFastExit = crl::time(10000);
constexpr auto kTunnelFastExitsToGiveUp = 3;

// One tunnel for the app: closed with the app, even after a crash (a
// Windows job that kills it when the app's handle is gone).
struct Tunnel {
	QProcess *process = nullptr;
	HANDLE job = nullptr;
	int port = 0;
	int httpPort = 0;
	int generation = 0;
	bool listening = false;
	int fastExits = 0;
	crl::time startedAt = 0;
	// One shot, for the box that asked; taken as soon as they are used.
	Fn<void()> onReady;
	Fn<void()> onFailed;
};

[[nodiscard]] Tunnel &Xray() {
	static auto result = Tunnel();
	return result;
}

// The VPN mode for the whole computer: the proxy of Windows (the browsers
// and most apps take it) goes to the tunnel while it runs. The settings of
// before are kept in tdata and put back when the tunnel stops, when the app
// quits and on the next start after a crash.
[[nodiscard]] QString TakeString(LPWSTR value) {
	if (!value) {
		return QString();
	}
	const auto result = QString::fromWCharArray(value);
	GlobalFree(value);
	return result;
}

void NotifyProxyChanged() {
	InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
	InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
}

bool WriteSystemProxy(
		DWORD flags,
		const QString &server,
		const QString &bypass,
		const QString &autoUrl) {
	auto serverW = server.toStdWString();
	auto bypassW = bypass.toStdWString();
	auto autoW = autoUrl.toStdWString();
	INTERNET_PER_CONN_OPTIONW options[4] = {};
	options[0].dwOption = INTERNET_PER_CONN_FLAGS;
	options[0].Value.dwValue = flags;
	options[1].dwOption = INTERNET_PER_CONN_PROXY_SERVER;
	options[1].Value.pszValue = serverW.data();
	options[2].dwOption = INTERNET_PER_CONN_PROXY_BYPASS;
	options[2].Value.pszValue = bypassW.data();
	options[3].dwOption = INTERNET_PER_CONN_AUTOCONFIG_URL;
	options[3].Value.pszValue = autoW.data();
	auto list = INTERNET_PER_CONN_OPTION_LISTW();
	list.dwSize = sizeof(list);
	list.pszConnection = nullptr;
	list.dwOptionCount = 4;
	list.dwOptionError = 0;
	list.pOptions = options;
	const auto result = InternetSetOptionW(
		nullptr,
		INTERNET_OPTION_PER_CONNECTION_OPTION,
		&list,
		sizeof(list));
	NotifyProxyChanged();
	return result;
}

// The bypass list of our proxy: with the local address it marks the proxy
// of Windows as ours (not one the user had).
const auto kOurBypass = u"<local>;localhost;127.*;10.*;172.16.*;192.168.*"_q;

[[nodiscard]] bool IsOurProxy(DWORD flags, const QString &server, const QString &bypass) {
	return (flags & PROXY_TYPE_PROXY)
		&& server.startsWith(u"127.0.0.1:"_q)
		&& (bypass == kOurBypass);
}

struct SystemProxy {
	DWORD flags = PROXY_TYPE_DIRECT;
	QString server;
	QString bypass;
	QString autoUrl;
	bool read = false;
};

[[nodiscard]] SystemProxy ReadSystemProxy() {
	INTERNET_PER_CONN_OPTIONW options[4] = {};
	options[0].dwOption = INTERNET_PER_CONN_FLAGS;
	options[1].dwOption = INTERNET_PER_CONN_PROXY_SERVER;
	options[2].dwOption = INTERNET_PER_CONN_PROXY_BYPASS;
	options[3].dwOption = INTERNET_PER_CONN_AUTOCONFIG_URL;
	auto list = INTERNET_PER_CONN_OPTION_LISTW();
	list.dwSize = sizeof(list);
	list.dwOptionCount = 4;
	list.pOptions = options;
	auto size = DWORD(sizeof(list));
	auto result = SystemProxy();
	if (!InternetQueryOptionW(
			nullptr,
			INTERNET_OPTION_PER_CONNECTION_OPTION,
			&list,
			&size)) {
		return result;
	}
	result.flags = options[0].Value.dwValue;
	result.server = TakeString(options[1].Value.pszValue);
	result.bypass = TakeString(options[2].Value.pszValue);
	result.autoUrl = TakeString(options[3].Value.pszValue);
	result.read = true;
	return result;
}

// No proxy, the automatic setup (a script, the detection) left as it was.
void WriteNoProxy(DWORD flags, const QString &autoUrl) {
	WriteSystemProxy(
		(flags & ~DWORD(PROXY_TYPE_PROXY)) | PROXY_TYPE_DIRECT,
		QString(),
		QString(),
		autoUrl);
}

void RestoreSystemProxy() {
	auto settings = QSettings(ChoiceFile(), QSettings::IniFormat);
	if (!settings.value(u"sys_proxy_set"_q).toBool()) {
		return;
	}
	const auto flags = DWORD(settings.value(
		u"sys_proxy_flags"_q,
		int(PROXY_TYPE_DIRECT)).toInt());
	const auto server = settings.value(u"sys_proxy_server"_q).toString();
	const auto bypass = settings.value(u"sys_proxy_bypass"_q).toString();
	const auto autoUrl = settings.value(u"sys_proxy_auto"_q).toString();
	if (IsOurProxy(flags, server, bypass)) {
		// "Before" was our own proxy already (left by a run that did not
		// put it back): put back no proxy, else the VPN stayed for good.
		WriteNoProxy(flags, autoUrl);
		LOG(("TG Check VPN: system proxy restored to none (ours was saved)"));
	} else {
		WriteSystemProxy(flags, server, bypass, autoUrl);
		LOG(("TG Check VPN: system proxy restored"));
	}
	settings.setValue(u"sys_proxy_set"_q, false);
}

// Our proxy left in Windows while not in the VPN mode (an update, a crash,
// the data of another copy): taken away.
void RemoveStrayProxy() {
	const auto current = ReadSystemProxy();
	if (current.read
		&& IsOurProxy(current.flags, current.server, current.bypass)) {
		WriteNoProxy(current.flags, current.autoUrl);
		LOG(("TG Check VPN: our system proxy was left on, removed"));
	}
}

void ApplySystemProxy(int httpPort) {
	if (!httpPort) {
		RestoreSystemProxy();
		return;
	}
	auto settings = QSettings(ChoiceFile(), QSettings::IniFormat);
	if (!settings.value(u"sys_proxy_set"_q).toBool()) {
		// The settings of before, once: to be put back. Our own proxy left
		// there is not "before": then no proxy is.
		const auto before = ReadSystemProxy();
		if (!before.read) {
			return;
		}
		const auto ours = IsOurProxy(before.flags, before.server, before.bypass);
		settings.setValue(u"sys_proxy_flags"_q, int(ours
			? ((before.flags & ~DWORD(PROXY_TYPE_PROXY)) | PROXY_TYPE_DIRECT)
			: before.flags));
		settings.setValue(u"sys_proxy_server"_q, ours ? QString() : before.server);
		settings.setValue(u"sys_proxy_bypass"_q, ours ? QString() : before.bypass);
		settings.setValue(u"sys_proxy_auto"_q, before.autoUrl);
		settings.setValue(u"sys_proxy_set"_q, true);
		settings.sync();
	}
	const auto done = WriteSystemProxy(
		PROXY_TYPE_DIRECT | PROXY_TYPE_PROXY,
		u"127.0.0.1:%1"_q.arg(httpPort),
		kOurBypass,
		QString());
	LOG(("TG Check VPN: system proxy to local port %1, %2"
		).arg(httpPort
		).arg(done ? u"applied"_q : u"FAILED"_q));
}

void StopXray() {
	auto &tunnel = Xray();
	RestoreSystemProxy();
	tunnel.httpPort = 0;
	++tunnel.generation;
	if (const auto process = base::take(tunnel.process)) {
		process->kill();
		process->waitForFinished(1000);
		process->deleteLater();
	}
	tunnel.port = 0;
	tunnel.listening = false;
	tunnel.fastExits = 0;
	base::take(tunnel.onReady);
	base::take(tunnel.onFailed);
}

void KillWithUs(QProcess *process) {
	auto &tunnel = Xray();
	if (!tunnel.job) {
		tunnel.job = CreateJobObjectW(nullptr, nullptr);
		if (!tunnel.job) {
			return;
		}
		auto info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
		info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject(
			tunnel.job,
			JobObjectExtendedLimitInformation,
			&info,
			sizeof(info));
	}
	const auto handle = OpenProcess(
		PROCESS_SET_QUOTA | PROCESS_TERMINATE,
		FALSE,
		DWORD(process->processId()));
	if (handle) {
		AssignProcessToJobObject(tunnel.job, handle);
		CloseHandle(handle);
	}
}

[[nodiscard]] int TunnelPort(int wanted, int other) {
	auto server = QTcpServer();
	if (wanted != other
		&& server.listen(QHostAddress::LocalHost, quint16(wanted))) {
		server.close();
		return wanted;
	}
	for (auto i = 0; i != 20; ++i) {
		const auto port = FreePort();
		if (port && port != other) {
			return port;
		}
	}
	return 0;
}

// What the browsers go through, asked once for each start of the tunnel:
// the log tells a tunnel that does not carry them from apps ignoring it.
void CheckWebThroughTunnel(int httpPort) {
	const auto started = crl::now();
	const auto socket = new QTcpSocket(qApp);
	socket->setProxy(QNetworkProxy::NoProxy);
	const auto done = std::make_shared<bool>(false);
	const auto report = [=](const QString &result) {
		if (std::exchange(*done, true)) {
			return;
		}
		LOG(("TG Check VPN: web through the tunnel in %1 ms: %2"
			).arg(crl::now() - started
			).arg(result));
		socket->abort();
		socket->deleteLater();
	};
	QObject::connect(socket, &QTcpSocket::connected, socket, [=] {
		socket->write(
			"GET http://www.gstatic.com/generate_204 HTTP/1.1\r\n"
			"Host: www.gstatic.com\r\n"
			"Connection: close\r\n\r\n");
	});
	QObject::connect(socket, &QTcpSocket::readyRead, socket, [=] {
		report(QString::fromLatin1(socket->readLine(96)).trimmed());
	});
	QObject::connect(socket, &QTcpSocket::errorOccurred, socket, [=] {
		report(socket->errorString());
	});
	QTimer::singleShot(20000, socket, [=] {
		report(u"no answer"_q);
	});
	socket->connectToHost(QHostAddress::LocalHost, quint16(httpPort));
}

// Telegram goes through the tunnel; the rest of the computer only in the
// VPN mode. Nothing is touched when it is already so: a change of the proxy
// makes Telegram connect anew.
void UseTunnel() {
	using Settings = MTP::ProxyData::Settings;
	const auto &tunnel = Xray();
	auto proxy = MTP::ProxyData();
	proxy.type = MTP::ProxyData::Type::Socks5;
	proxy.host = u"127.0.0.1"_q;
	proxy.port = uint32(tunnel.port);
	const auto &settings = Core::App().settings().proxy();
	if (!settings.isEnabled() || !(settings.selected() == proxy)) {
		Core::App().setCurrentProxy(proxy, Settings::Enabled);
	}
	if (SavedChoice() == Choice::Vpn) {
		ApplySystemProxy(tunnel.httpPort);
		static auto checked = 0;
		if (checked != tunnel.generation) {
			checked = tunnel.generation;
			CheckWebThroughTunnel(tunnel.httpPort);
		}
	} else {
		RestoreSystemProxy();
	}
}

void TunnelFailed() {
	auto &tunnel = Xray();
	base::take(tunnel.onReady);
	if (const auto failed = base::take(tunnel.onFailed)) {
		failed();
	}
}

void StartXrayProcess() {
	auto &tunnel = Xray();
	const auto generation = ++tunnel.generation;
	const auto links = XrayLinks();
	const auto exe = XrayPath();
	const auto port = TunnelPort(kTunnelPort, 0);
	const auto httpPort = TunnelPort(kTunnelHttpPort, port);
	if (links.empty() || exe.isEmpty() || !port || !httpPort) {
		LOG(("TG Check VPN: nothing to start the tunnel with"));
		TunnelFailed();
		return;
	}
	const auto process = new QProcess();
	process->setProcessChannelMode(QProcess::MergedChannels);
	// The output is read and dropped: a full pipe would stop Xray.
	QObject::connect(process, &QProcess::readyRead, [=] {
		process->readAll();
	});
	process->start(exe, { u"run"_q, u"-config"_q, u"stdin:"_q, u"-format"_q, u"json"_q });
	if (!process->waitForStarted(3000)) {
		delete process;
		LOG(("TG Check VPN: xray did not start"));
		TunnelFailed();
		return;
	}
	KillWithUs(process);
	// The keys go through the standard input: never written to the disk.
	process->write(XrayConfig(links, port, httpPort));
	process->closeWriteChannel();
	tunnel.process = process;
	tunnel.port = port;
	tunnel.httpPort = httpPort;
	tunnel.listening = false;
	tunnel.startedAt = crl::now();

	const auto tries = std::make_shared<int>(0);
	const auto timer = new QTimer(process);
	QObject::connect(timer, &QTimer::timeout, [=] {
		auto &tunnel = Xray();
		if (tunnel.generation != generation) {
			timer->stop();
			return;
		}
		auto socket = QTcpSocket();
		socket.setProxy(QNetworkProxy::NoProxy);
		socket.connectToHost(QHostAddress::LocalHost, quint16(port));
		if (socket.waitForConnected(80)) {
			socket.abort();
			timer->stop();
			tunnel.listening = true;
			LOG(("TG Check VPN: xray listens, %1 entries").arg(links.size()));
			UseTunnel();
			if (const auto ready = base::take(tunnel.onReady)) {
				base::take(tunnel.onFailed);
				ready();
			}
		} else if (++*tries > 80) {
			timer->stop();
			process->kill();
		}
	});
	timer->start(100);

	// It stopped by itself: started again, the internet of the computer is
	// not left pointing at a port nobody listens.
	QObject::connect(process, &QProcess::finished, [=](int code) {
		auto &tunnel = Xray();
		if (tunnel.generation != generation || tunnel.process != process) {
			return;
		}
		tunnel.process = nullptr;
		tunnel.listening = false;
		process->deleteLater();
		RestoreSystemProxy();
		LOG(("TG Check VPN: xray stopped, code %1").arg(code));
		tunnel.fastExits = (crl::now() - tunnel.startedAt < kTunnelFastExit)
			? (tunnel.fastExits + 1)
			: 0;
		if (tunnel.fastExits >= kTunnelFastExitsToGiveUp) {
			LOG(("TG Check VPN: xray keeps stopping, given up"));
			tunnel.fastExits = 0;
			TunnelFailed();
			return;
		}
		const auto next = tunnel.generation;
		QTimer::singleShot(kTunnelRestart, qApp, [=] {
			if (Xray().generation == next && !Xray().process) {
				StartXrayProcess();
			}
		});
	});
}

// The list of "own" proxies of Telegram keeps only the user's own: the
// local tunnels of the VPN mode (a new port each time), the built-in proxy
// (never shown) and repeats go away.
void CleanProxyList() {
	auto &settings = Core::App().settings().proxy();
	auto &list = settings.list();
	const auto builtIn = ParseProxy(QString::fromUtf8(TGC_BUILTIN_PROXY));
	auto seen = std::vector<MTP::ProxyData>();
	auto changed = false;
	for (auto i = begin(list); i != end(list);) {
		const auto local = (i->host == u"127.0.0.1"_q)
			|| (i->host == u"localhost"_q);
		const auto mine = builtIn && (*i == builtIn);
		if (local || mine || ranges::contains(seen, *i)) {
			i = list.erase(i);
			changed = true;
		} else {
			seen.push_back(*i);
			++i;
		}
	}
	if (changed) {
		Local::writeSettings();
	}
}

// The tunnel: the same Xray for both modes, switching them never restarts
// it. Telegram goes through it always, the whole computer only in the VPN
// mode.
void ShowPayPrompt();

void StartTunnelWithKey(bool wholeComputer, Fn<void(QString)> report);

void StartTunnel(bool wholeComputer, Fn<void(QString)> report) {
	if (!PaidVpn()) {
		StartTunnelWithKey(wholeComputer, report);
		return;
	}
	EnsureKey([=](bool ok) {
		if (ok) {
			StartTunnelWithKey(wholeComputer, report);
			return;
		}
		LOG(("TG Check vpn: no key, the tunnel is not started"));
		report(Window::Tr(u"VPN и прокси не оплачены"_q));
		ShowPayPrompt();
	});
}

void StartTunnelWithKey(bool wholeComputer, Fn<void(QString)> report) {
	auto &tunnel = Xray();
	const auto done = [=] {
		report(wholeComputer
			? Window::Tr(u"VPN-режим включён для всего компьютера"_q)
			: Window::Tr(u"Подключено через встроенный прокси"_q));
	};
	if (tunnel.process && tunnel.listening) {
		UseTunnel();
		done();
		return;
	}
	tunnel.onReady = done;
	tunnel.onFailed = [=] {
		report(Window::Tr(u"Туннель не запустился, подключение не изменено"_q));
	};
	if (!tunnel.process) {
		StartXrayProcess();
	}
}

// Nothing chosen: Telegram directly, as for most people; only when it does
// not connect (or the connection is gone for a while) the tunnel takes it
// up, so those without blocks never load the proxy. The next start tries
// the direct way again.
struct Auto {
	QTimer *timer = nullptr;
	QPointer<MTP::Instance> mtp;
	rpl::lifetime lifetime;
	crl::time lastConnected = 0;
	bool fallen = false;
};

[[nodiscard]] Auto &AutoState() {
	static auto result = Auto();
	return result;
}

void StopAuto() {
	auto &state = AutoState();
	if (state.timer) {
		state.timer->stop();
	}
	state.lifetime.destroy();
}

void StartTunnel(bool wholeComputer, Fn<void(QString)> report);

void StartAuto() {
	using Settings = MTP::ProxyData::Settings;
	constexpr auto kNoConnection = 15 * crl::time(1000);
	auto &state = AutoState();
	StopAuto();
	state.fallen = false;
	state.lastConnected = crl::now();
	StopXray();
	Core::App().setCurrentProxy(MTP::ProxyData(), Settings::Disabled);
	LOG(("TG Check connection: auto, direct first"));
	if (!Core::App().domain().started()) {
		return;
	}
	Core::App().domain().activeValue(
	) | rpl::filter([](Main::Account *account) {
		return account != nullptr;
	}) | rpl::map([](Main::Account *account) {
		return account->mtpValue();
	}) | rpl::flatten_latest(
	) | rpl::on_next([](not_null<MTP::Instance*> instance) {
		AutoState().mtp = instance.get();
	}, state.lifetime);
	if (!state.timer) {
		state.timer = new QTimer(QCoreApplication::instance());
		QObject::connect(state.timer, &QTimer::timeout, [=] {
			auto &state = AutoState();
			if (state.fallen || SavedChoice() != Choice::None) {
				state.timer->stop();
				return;
			}
			const auto now = crl::now();
			const auto connected = state.mtp
				&& (state.mtp->dcstate() == MTP::ConnectedState);
			if (connected) {
				state.lastConnected = now;
			} else if (now - state.lastConnected >= kNoConnection) {
				// No Telegram directly: the fastest entry of the tunnel
				// (Xray picks it by the ping), or the built-in proxy.
				state.fallen = true;
				state.timer->stop();
				LOG(("TG Check connection: no direct connection, the tunnel"));
				if (HasVpn()) {
					StartTunnel(false, [](QString) {});
				} else if (const auto proxy = ParseProxy(
						QString::fromUtf8(TGC_BUILTIN_PROXY))) {
					Core::App().setCurrentProxy(proxy, Settings::Enabled);
				}
			}
		});
	}
	state.timer->start(2000);
}

void Apply(Choice choice, Fn<void(QString)> report) {
	using Settings = MTP::ProxyData::Settings;
	StopAuto();
	SaveChoice(choice);
	CleanProxyList();
	switch (choice) {
	case Choice::BuiltIn: {
		if (HasVpn()) {
			StartTunnel(false, report);
			break;
		}
		StopXray();
		const auto proxy = ParseProxy(QString::fromUtf8(TGC_BUILTIN_PROXY));
		if (proxy) {
			Core::App().setCurrentProxy(proxy, Settings::Enabled);
			report(Window::Tr(u"Подключено через встроенный прокси"_q));
		} else {
			report(Window::Tr(u"В этой сборке нет встроенного прокси"_q));
		}
	} break;
	case Choice::Vpn: {
		StartTunnel(true, report);
	} break;
	case Choice::Direct: {
		StopXray();
		Core::App().setCurrentProxy(MTP::ProxyData(), Settings::Disabled);
		report(Window::Tr(u"Подключено напрямую — без прокси"_q));
	} break;
	case Choice::Own:
	case Choice::None: {
		StopXray();
	} break;
	}
}

// The key changed (bound, paid, ended): the running tunnel takes the new one;
// without a key Telegram goes directly.
void RestartTunnelForKey() {
	if (!PaidVpn() || !Xray().process) {
		return;
	}
	const auto &access = CurrentAccess();
	const auto whole = (SavedChoice() == Choice::Vpn);
	StopXray();
	if (HasDeviceKey(access) || HasLoginKey(access)) {
		LOG(("TG Check vpn: the tunnel again with the new key"));
		StartTunnelWithKey(whole, [](QString) {});
	} else {
		using Settings = MTP::ProxyData::Settings;
		Core::App().setCurrentProxy(MTP::ProxyData(), Settings::Disabled);
	}
}

[[nodiscard]] QString BotLink(const QString &start) {
	const auto &access = CurrentAccess();
	return u"https://t.me/"_q
		+ (access.bot.isEmpty() ? u"TgMusic_off_bot"_q : access.bot)
		+ (start.isEmpty() ? QString() : (u"?start="_q + start));
}

[[nodiscard]] Window::Controller *SignedInWindow() {
	const auto window = Core::App().activePrimaryWindow();
	return (window && window->sessionController()) ? window : nullptr;
}

// (defined above)

// Paid in the bot: the state again every few seconds for a while, the new
// one (the title, the key of the tunnel) at once and not in a minute.
void WatchForPayment() {
	static auto left = std::make_shared<int>(0);
	const auto running = (*left > 0);
	*left = 45;
	if (running) {
		return;
	}
	const auto ask = std::make_shared<Fn<void()>>();
	*ask = [=] {
		if (--*left <= 0) {
			return;
		}
		const auto was = CurrentAccess().until;
		const auto wasState = CurrentAccess().state;
		RefreshAccess([=] {
			const auto &access = CurrentAccess();
			if (access.state == u"paid"_q
				&& (wasState != u"paid"_q || access.until != was)) {
				*left = 0;
				return;
			}
			base::call_delayed(4000, [=] { (*ask)(); });
		});
	};
	base::call_delayed(4000, [=] { (*ask)(); });
}

// The subscription of this device is paid from another Telegram account
// than the one signed in here.
[[nodiscard]] bool OwnedByOther(not_null<Window::Controller*> window) {
	const auto &access = CurrentAccess();
	const auto state = AccessState(access);
	if (access.owner <= 0
		|| (state != u"paid"_q && state != u"exempt"_q)) {
		return false;
	}
	const auto controller = window->sessionController();
	return controller
		&& (access.owner != int64(controller->session().userId().bare));
}

// The bot: in the app when signed in, else the browser (the phone).
void OpenBot(const QString &start, bool confirmed = false) {
	// v3: the payment is for this device, whoever pays: its code goes too.
	const auto pay = (start == u"pay"_q);
	if (pay && !confirmed) {
		if (const auto window = SignedInWindow(); window && OwnedByOther(window)) {
			// q_: agreed here to move the device, the bot asks no more.
			// Or this account renews that subscription (a single payment):
			// the device stays in it.
			window->uiShow()->showBox(Box([=](not_null<Ui::GenericBox*> box) {
				box->setTitle(rpl::single(Window::Tr(u"VPN и прокси"_q)));
				box->setWidth(style::ConvertScale(400));
				box->addRow(object_ptr<Ui::FlatLabel>(
					box,
					Window::Tr(u"Подписка этого устройства оплачена с другого аккаунта Telegram. Её можно продлить и отсюда: устройство останется в ней."_q)
						+ u"\n\n"_q
						+ Window::Tr(u"Если продолжить с этого аккаунта, устройство перейдёт в его подписку, а прежняя останется без него."_q),
					st::boxLabel));
				box->addButton(rpl::single(Window::Tr(u"Продлить ту подписку"_q)), [=] {
					box->closeBox();
					WatchForPayment();
					const auto link = BotLink(u"e_"_q + DeviceCode());
					if (SignedInWindow()) {
						UrlClickHandler::Open(link);
					} else {
						QDesktopServices::openUrl(QUrl(link));
					}
				});
				box->addButton(rpl::single(Window::Tr(u"Продолжить с этого аккаунта"_q)), [=] {
					box->closeBox();
					OpenBot(start, true);
				});
				box->addButton(rpl::single(Window::Tr(u"Отмена"_q)), [=] {
					box->closeBox();
				});
			}));
			return;
		}
	}
	if (pay) {
		WatchForPayment();
	}
	const auto link = BotLink(pay
		? ((confirmed ? u"q_"_q : u"p_"_q) + DeviceCode())
		: start);
	if (SignedInWindow()) {
		UrlClickHandler::Open(link);
	} else {
		QDesktopServices::openUrl(QUrl(link));
	}
}

[[nodiscard]] QString PriceText() {
	const auto price = CurrentAccess().price;
	return tr::lng_gift_stars_title(tr::now, lt_count, price ? price : 100);
}

[[nodiscard]] QString UntilText(TimeId until) {
	return QDateTime::fromSecsSinceEpoch(until).toString(u"dd.MM.yyyy HH:mm"_q);
}

void ShowPayBox(
		std::shared_ptr<Ui::Show> show,
		const QString &text) {
	show->showBox(Ui::MakeConfirmBox({
		.text = text,
		.confirmed = [=](Fn<void()> close) {
			close();
			OpenBot(u"pay"_q);
		},
		.confirmText = Window::Tr(u"Оплатить"_q),
		.cancelText = Window::Tr(u"Закрыть"_q),
		.title = Window::Tr(u"VPN и прокси"_q),
	}));
}

// The ended access (a tunnel asked for): the bot to pay.
void ShowPayPrompt() {
	static auto shown = crl::time(0);
	if (shown && crl::now() - shown < 10 * 60 * crl::time(1000)) {
		return;
	}
	const auto window = Core::App().activePrimaryWindow();
	if (!window) {
		return;
	}
	shown = crl::now();
	const auto &access = CurrentAccess();
	const auto text = (access.state == u"limit"_q)
		? Window::Tr(u"С этого адреса сегодня уже входили через VPN. Оплатите доступ в боте — %1 в месяц, до 3 устройств."_q).arg(PriceText())
		: Window::Tr(u"Доступ к VPN и прокси закончился. Оплатите его в боте — %1 в месяц, до 3 устройств."_q).arg(PriceText());
	ShowPayBox(window->uiShow(), text);
}

// A day before the end: once for each end, with the buttons to pay and to
// close; the ended access once a run.
void MaybeWarnAccess() {
	auto &access = CurrentAccess();
	const auto now = base::unixtime::now();
	const auto window = SignedInWindow();
	if (!window) {
		return;
	}
	if ((access.state == u"paid"_q || access.state == u"trial"_q)
		&& access.until > now
		&& access.until - now < 24 * 3600
		&& access.warnedUntil != access.until) {
		access.warnedUntil = access.until;
		SaveAccess();
		const auto text = (access.state == u"trial"_q)
			? Window::Tr(u"Пробный период VPN и прокси заканчивается %1. Дальше — %2 в месяц, до 3 устройств."_q).arg(UntilText(access.until), PriceText())
			: Window::Tr(u"Оплаченный доступ к VPN и прокси заканчивается %1. Продлите его, чтобы соединение не прервалось."_q).arg(UntilText(access.until));
		ShowPayBox(window->uiShow(), text);
	} else if (AccessState(access) == u"expired"_q) {
		static auto warned = false;
		if (!warned) {
			warned = true;
			ShowPayPrompt();
		}
	}
}

// v3: the server knows the device by itself (no start of the bot to bind
// it); the chat of the bot is put into the archive, once a run and account.
void ArchiveBotChat(base::weak_ptr<Main::Session> weak, PeerId id, int attempt) {
	const auto session = weak.get();
	if (!session) {
		return;
	}
	const auto history = session->data().historyLoaded(id);
	if (history && history->inChatList()) {
		if (!history->folder()) {
			session->api().toggleHistoryArchived(history, true, [] {});
		}
		return;
	}
	if (attempt < 6) {
		base::call_delayed(5000, [=] { ArchiveBotChat(weak, id, attempt + 1); });
	}
}

void BindDevice(not_null<Main::Session*> session) {
	static auto bound = base::flat_set<uint64>();
	if (!PaidVpn() || bound.contains(session->uniqueId())) {
		return;
	}
	bound.emplace(session->uniqueId());
	const auto &access = CurrentAccess();
	const auto username = access.bot.isEmpty()
		? u"TgMusic_off_bot"_q
		: access.bot;
	const auto weak = base::make_weak(session);
	LOG(("TG Check vpn: binding the device"));
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(username),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto session = weak.get();
		if (!session) {
			return;
		}
		session->data().processUsers(result.data().vusers());
		session->data().processChats(result.data().vchats());
		const auto peer = session->data().peerLoaded(
			peerFromMTP(result.data().vpeer()));
		const auto bot = peer ? peer->asUser() : nullptr;
		if (!bot) {
			return;
		}
		ArchiveBotChat(weak, bot->id, 0);
		if (true) {
			return;
		}
		session->api().request(MTPmessages_StartBot(
			bot->inputUser(),
			MTP_inputPeerEmpty(),
			MTP_long(base::RandomValue<uint64>()),
			MTP_string(u"d_"_q + DeviceCode())
		)).done([=](const MTPUpdates &updates) {
			if (const auto session = weak.get()) {
				session->api().applyUpdates(updates);
			}
			// The key comes in a moment: asked a few times.
			const auto left = std::make_shared<int>(30);
			const auto ask = std::make_shared<Fn<void()>>();
			*ask = [=] {
				RefreshAccess([=] {
					if (HasDeviceKey(CurrentAccess())
						|| CurrentAccess().state == u"expired"_q
						|| --*left <= 0) {
						return;
					}
					base::call_delayed(3000, [=] { (*ask)(); });
				});
			};
			base::call_delayed(1500, [=] { (*ask)(); });
		}).fail([=](const MTP::Error &error) {
			LOG(("TG Check vpn: the bot not started: %1").arg(error.type()));
		}).send();
	}).fail([=](const MTP::Error &error) {
		LOG(("TG Check vpn: the bot not found: %1").arg(error.type()));
	}).send();
}

void StartAccessWatch() {
	if (!PaidVpn()) {
		return;
	}
	LoadAccess();
	RefreshAccess();
	// The state again now and then: the end, the payment, the renewal.
	const auto timer = new QTimer(QCoreApplication::instance());
	QObject::connect(timer, &QTimer::timeout, [] {
		RefreshAccess();
		MaybeWarnAccess();
		AccessStream().fire({});
	});
	// A minute: a payment, an end, a change on the server are seen soon.
	timer->start(60 * 1000);
	// Back in the app (after the bot on the phone, say): asked at once.
	QObject::connect(qApp, &QGuiApplication::applicationStateChanged, [](
			Qt::ApplicationState state) {
		static auto last = crl::time(0);
		if (state == Qt::ApplicationActive
			&& crl::now() - last > 10 * crl::time(1000)) {
			last = crl::now();
			RefreshAccess();
		}
	});
	// Signed in: the device is bound to the account (asked every few
	// seconds until it is, the session comes later than this start).
	const auto bind = new QTimer(QCoreApplication::instance());
	QObject::connect(bind, &QTimer::timeout, [=] {
		if (!Core::App().domain().started()) {
			return;
		}
		auto &account = Core::App().domain().active();
		if (account.sessionExists()) {
			Window::Cast::Start(&account.session());
		}
		// An account signed in or out: the server learns it at once, the
		// cast of the devices of a signed out account ends with it (a
		// closed app keeps what it said last).
		static auto accounts = QJsonArray();
		if (const auto now = VpnAccountIds(); now != accounts) {
			const auto first = accounts.isEmpty() && !now.isEmpty();
			accounts = now;
			if (!first) {
				RefreshAccess();
			}
		}
		if (account.sessionExists()
			&& account.mtp().dcstate() == MTP::ConnectedState) {
			BindDevice(&account.session());
		}
	});
	bind->start(5000);
}

} // namespace

QString VpnDeviceCode() {
	return DeviceCode();
}

namespace {

// The proof that an account is signed in here: a start of the bot with the
// code of this device, from that very account (no one else can send it).
// The server believes the account only if this device also says it is
// signed in to it. Quiet: the bot answers nothing and takes the start
// away, its chat goes to the archive. Once per account and device.
constexpr auto kProofRetry = crl::time(30 * 60 * 1000);

void ProveAccount(not_null<Main::Session*> session) {
	const auto &access = CurrentAccess();
	const auto username = access.bot.isEmpty()
		? u"TgMusic_off_bot"_q
		: access.bot;
	const auto weak = base::make_weak(session);
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(username),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto session = weak.get();
		if (!session) {
			return;
		}
		session->data().processUsers(result.data().vusers());
		session->data().processChats(result.data().vchats());
		const auto peer = session->data().peerLoaded(
			peerFromMTP(result.data().vpeer()));
		const auto bot = peer ? peer->asUser() : nullptr;
		if (!bot) {
			return;
		}
		const auto botId = bot->id;
		session->api().request(MTPmessages_StartBot(
			bot->inputUser(),
			MTP_inputPeerEmpty(),
			MTP_long(base::RandomValue<uint64>()),
			MTP_string(u"l_"_q + DeviceCode())
		)).done([=](const MTPUpdates &updates) {
			if (const auto session = weak.get()) {
				session->api().applyUpdates(updates);
			}
			ArchiveBotChat(weak, botId, 0);
			base::call_delayed(5000, [] { RefreshAccess(); });
		}).fail([=](const MTP::Error &error) {
			LOG(("TG Check vpn: account not shown, %1").arg(error.type()));
		}).send();
	}).send();
}

void ProveAccounts(const QJsonArray &linked) {
	static auto asked = base::flat_map<uint64, crl::time>();
	auto known = base::flat_set<uint64>();
	for (const auto &value : linked) {
		known.emplace(uint64(value.toVariant().toLongLong()));
	}
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (!account->sessionExists()) {
			continue;
		}
		const auto session = &account->session();
		const auto id = session->userId().bare;
		if (known.contains(id)) {
			continue;
		}
		auto &at = asked[id];
		if (at && crl::now() - at < kProofRetry) {
			continue;
		}
		at = crl::now();
		ProveAccount(session);
	}
}

} // namespace

QJsonArray VpnAccountIds() {
	auto result = QJsonArray();
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		if (account->sessionExists()) {
			result.push_back(double(account->session().userId().bare));
		}
	}
	return result;
}

bool VpnIsAccessBot(const QString &username) {
	if (!PaidVpn()) {
		return false;
	}
	LoadAccess();
	const auto &bot = CurrentAccess().bot;
	return !username.compare(
		bot.isEmpty() ? u"TgMusic_off_bot"_q : bot,
		Qt::CaseInsensitive);
}

// v3: a link for another device to join the subscription of this one.
void ShowVpnInviteBox(std::shared_ptr<Ui::Show> show) {
	AskVpnServer(u"/v1/invite"_q, [=](QJsonObject answer, int status) {
		const auto link = answer.value(u"link"_q).toString();
		if (status != 200 || link.isEmpty()) {
			const auto error = answer.value(u"error"_q).toString();
			show->showToast((error == u"unpaid"_q)
				? Window::Tr(u"Пригласить устройство можно только из оплаченной подписки."_q)
				: (error == u"limit"_q)
				? Window::Tr(u"В подписке уже 3 устройства. Отвяжите одно в боте, чтобы добавить новое."_q)
				: Window::Tr(u"Не удалось связаться с сервером, попробуйте позже."_q));
			return;
		}
		show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
			box->setTitle(rpl::single(Window::Tr(u"Пригласить устройство"_q)));
			box->setWidth(style::ConvertScale(380));
			box->addRow(object_ptr<Ui::FlatLabel>(
				box,
				Window::Tr(u"Откройте эту ссылку в TGMusic на устройстве, которое нужно подключить. Ссылка работает сутки и один раз."_q),
				st::boxLabel));
			const auto label = box->addRow(
				object_ptr<Ui::FlatLabel>(box, link, st::boxLabel),
				style::margins(st::boxRowPadding.left(), style::ConvertScale(10), st::boxRowPadding.right(), 0));
			label->setSelectable(true);
			box->addButton(rpl::single(Window::Tr(u"Копировать"_q)), [=] {
				QGuiApplication::clipboard()->setText(link);
				show->showToast(Window::Tr(u"Ссылка скопирована"_q));
			});
			box->addButton(rpl::single(Window::Tr(u"Закрыть"_q)), [=] {
				box->closeBox();
			});
		}));
	});
}

// v3: an invite opened in this app: this device joins that subscription.
void VpnJoinInvite(std::shared_ptr<Ui::Show> show, const QString &token) {
	if (!PaidVpn() || token.isEmpty()) {
		return;
	}
	show->showBox(Ui::MakeConfirmBox({
		.text = Window::Tr(u"Подключить это устройство к подписке по приглашению?"_q),
		.confirmed = [=](Fn<void()> close) {
			close();
			auto extra = QJsonObject();
			extra.insert(u"token"_q, token);
			AskVpnServer(u"/v1/join"_q, [=](QJsonObject answer, int status) {
				if (status == 200) {
					ApplyAccessAnswer(answer);
					show->showToast(Window::Tr(u"Устройство подключено к подписке."_q));
					return;
				}
				const auto error = answer.value(u"error"_q).toString();
				show->showToast((error == u"invite"_q)
					? Window::Tr(u"Приглашение недействительно: оно уже использовано или прошли сутки."_q)
					: (error == u"limit"_q)
					? Window::Tr(u"В подписке уже 3 устройства. Пусть владелец отвяжет одно в боте."_q)
					: (error == u"last"_q)
					? Window::Tr(u"Это устройство — последнее в своей оплаченной подписке, перенести его нельзя."_q)
					: Window::Tr(u"Не удалось связаться с сервером, попробуйте позже."_q));
			}, extra);
		},
		.confirmText = Window::Tr(u"Подключить"_q),
		.cancelText = Window::Tr(u"Отмена"_q),
		.title = Window::Tr(u"VPN и прокси"_q),
	}));
}

QString VpnTitleText() {
	if (!PaidVpn()) {
		return QString();
	}
	LoadAccess();
	const auto &access = CurrentAccess();
	const auto now = base::unixtime::now();
	if (access.state == u"trial"_q && access.until > now) {
		const auto left = access.until - now;
		const auto amount = (left >= 3600)
			? Window::Tr(u"%1 ч"_q).arg(left / 3600)
			: Window::Tr(u"%1 мин"_q).arg(std::max(left / 60, 1));
		return Window::Tr(u"VPN и прокси: пробный период, осталось %1"_q).arg(amount);
	} else if (access.state == u"paid"_q && access.until > now) {
		return Window::Tr(u"VPN и прокси оплачены · следующая оплата %1"_q).arg(
			QDateTime::fromSecsSinceEpoch(access.until).toString(u"dd.MM.yyyy"_q));
	} else if (access.state == u"exempt"_q) {
		return Window::Tr(u"VPN и прокси: бесплатно"_q);
	} else if (AccessState(access) == u"expired"_q) {
		return Window::Tr(u"VPN и прокси не оплачены"_q);
	}
	return QString();
}

rpl::producer<> VpnAccessChanges() {
	return AccessStream().events();
}

bool VpnNeedsPayment() {
	if (!PaidVpn()) {
		return false;
	}
	LoadAccess();
	const auto state = AccessState(CurrentAccess());
	return (state == u"expired"_q) || (state == u"limit"_q);
}

void VpnPay() {
	OpenBot(u"pay"_q);
}

// The login page with the access ended: the bot by a QR code (the phone has
// Telegram), the app connects by itself once paid.
void ShowVpnPayBox(std::shared_ptr<Ui::Show> show) {
	const auto link = BotLink(u"p_"_q + DeviceCode());
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"VPN и прокси"_q)));
		box->setWidth(style::ConvertScale(360));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			Window::Tr(u"Отсканируйте код телефоном: откроется бот, оплатите в нём доступ — %1 в месяц, до 3 устройств. После оплаты TGMusic подключится сам."_q).arg(PriceText()),
			st::boxLabel));
		const auto qr = Qr::Generate(
			Qr::Encode(link.toUtf8(), Qr::Redundancy::Medium),
			style::ConvertScale(5),
			Qt::black);
		const auto image = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			style::margins(0, style::ConvertScale(12), 0, style::ConvertScale(4)));
		image->resize(image->width(), qr.height() / style::DevicePixelRatio() + style::ConvertScale(16));
		image->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(image);
			const auto size = qr.size() / style::DevicePixelRatio();
			const auto x = (image->width() - size.width()) / 2;
			p.fillRect(QRect(x - style::ConvertScale(8), 0, size.width() + style::ConvertScale(16), size.height() + style::ConvertScale(16)), Qt::white);
			p.drawImage(QRect(QPoint(x, style::ConvertScale(8)), size), qr);
		}, image->lifetime());
		box->addButton(rpl::single(Window::Tr(u"Открыть бота"_q)), [=] {
			WatchForPayment();
			QDesktopServices::openUrl(QUrl(link));
		});
		box->addButton(rpl::single(Window::Tr(u"Закрыть"_q)), [=] {
			box->closeBox();
		});
		// Paid: the key comes; the tunnel starts with it.
		const auto timer = Ui::CreateChild<QTimer>(box.get());
		QObject::connect(timer, &QTimer::timeout, [=] {
			RefreshAccess([=] {
				if (HasDeviceKey(CurrentAccess())) {
					box->closeBox();
				}
			});
		});
		timer->start(4000);
	}));
}

void RestoreConnection() {
	static auto restored = false;
	if (restored) {
		return;
	}
	restored = true;
	LOG(("TG Check version: %1").arg(TGC_DESKTOP_VERSION));
	StartAccessWatch();
	// Left by a crash: the proxy of Windows back as it was.
	RestoreSystemProxy();
	if (SavedChoice() != Choice::Vpn) {
		RemoveStrayProxy();
	}
	CleanProxyList();
	QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
		RestoreSystemProxy();
		base::take(Xray().onReady);
		base::take(Xray().onFailed);
	});
	const auto choice = SavedChoice();
	// The proxy of Telegram may still point to the local tunnel (the app was
	// stopped in the VPN mode before the new choice was saved, or another
	// copy shares the data): without the tunnel it would wait forever.
	if (choice != Choice::Vpn && choice != Choice::BuiltIn) {
		using Settings = MTP::ProxyData::Settings;
		const auto &proxy = Core::App().settings().proxy();
		const auto &selected = proxy.selected();
		// With an own proxy only our tunnel's port: one's own local proxy
		// stays as it is.
		const auto local = ((selected.host == u"127.0.0.1"_q)
			|| (selected.host == u"localhost"_q))
			&& (choice != Choice::Own || selected.port == kTunnelPort);
		if (proxy.isEnabled() && local) {
			LOG(("TG Check connection: the proxy to the stopped tunnel removed"));
			Core::App().setCurrentProxy(MTP::ProxyData(), Settings::Disabled);
		}
	}
	if (choice == Choice::Vpn || choice == Choice::BuiltIn) {
		Apply(choice, [](QString) {});
	} else if (choice == Choice::None) {
		StartAuto();
	}
}

namespace {

[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QFont FontOf(const style::font &base, int px) {
	auto result = base->f;
	result.setPixelSize(Px(px));
	return result;
}

// A way to connect as a card: an icon in a circle, the title, the text
// about it and the mark of the chosen one, as in the TG Check app.
class ConnectionOption final : public Ui::AbstractButton {
public:
	ConnectionOption(
		QWidget *parent,
		QString title,
		QString about,
		const style::icon *icon,
		bool active)
	: AbstractButton(parent)
	, _title(std::move(title))
	, _about(std::move(about))
	, _icon(icon)
	, _active(active) {
		setCursor(style::cur_pointer);
	}

protected:
	int resizeGetHeight(int newWidth) override {
		const auto textWidth = newWidth - textLeft() - Px(44);
		const auto about = QFontMetrics(FontOf(st::normalFont, 12)).boundingRect(
			QRect(0, 0, std::max(textWidth, 1), 10000),
			Qt::TextWordWrap,
			_about).height();
		return Px(14) + Px(20) + Px(4) + about + Px(14);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto inset = _active ? 1.5 : 0.5;
		const auto r = QRectF(rect()).adjusted(inset, inset, -inset, -inset);
		p.setPen(_active
			? QPen(st::windowActiveTextFg, Px(2))
			: QPen(Qt::NoPen));
		p.setBrush(isOver() ? st::windowBgRipple : st::windowBgOver);
		p.drawRoundedRect(r, Px(14), Px(14));

		// The icon in a circle.
		const auto circle = QRect(Px(14), Px(14), Px(38), Px(38));
		auto accent = st::windowActiveTextFg->c;
		accent.setAlpha(_active ? 255 : 40);
		p.setPen(Qt::NoPen);
		p.setBrush(accent);
		p.drawEllipse(circle);
		const auto iconColor = _active ? st::windowBg->c : st::windowActiveTextFg->c;
		if (_icon) {
			_icon->paint(
				p,
				circle.x() + (circle.width() - _icon->width()) / 2,
				circle.y() + (circle.height() - _icon->height()) / 2,
				width(),
				iconColor);
		} else {
			// Direct: an arrow straight ahead.
			auto pen = QPen(iconColor, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			const auto c = QPointF(circle.center()) + QPointF(0.5, 0.5);
			p.drawLine(c + QPointF(-Px(7), 0), c + QPointF(Px(7), 0));
			p.drawLine(c + QPointF(Px(2), -Px(5)), c + QPointF(Px(7), 0));
			p.drawLine(c + QPointF(Px(2), Px(5)), c + QPointF(Px(7), 0));
		}

		// The texts.
		const auto left = textLeft();
		const auto textWidth = width() - left - Px(44);
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 14));
		p.drawText(QRect(left, Px(14), textWidth, Px(20)), Qt::AlignLeft | Qt::AlignVCenter, _title);
		p.setPen(st::windowSubTextFg);
		p.setFont(FontOf(st::normalFont, 12));
		p.drawText(
			QRect(left, Px(38), textWidth, height() - Px(38) - Px(10)),
			Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
			_about);

		// The mark: a filled circle with a tick for the chosen one.
		const auto mark = QRect(width() - Px(34), (height() - Px(20)) / 2, Px(20), Px(20));
		if (_active) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(mark);
			auto pen = QPen(st::windowBg, Px(2));
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			const auto c = QPointF(mark.center()) + QPointF(0.5, 0.5);
			p.drawLine(c + QPointF(-Px(4), 0), c + QPointF(-Px(1), Px(3)));
			p.drawLine(c + QPointF(-Px(1), Px(3)), c + QPointF(Px(5), -Px(3)));
		} else {
			p.setPen(QPen(st::windowSubTextFg, Px(2)));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QRectF(mark).adjusted(1, 1, -1, -1));
		}
	}

	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	[[nodiscard]] int textLeft() const {
		return Px(14) + Px(38) + Px(14);
	}

	QString _title;
	QString _about;
	const style::icon *_icon = nullptr;
	bool _active = false;

};

// The current way at the top: a colored dot and the text.
class ConnectionStatus final : public Ui::RpWidget {
public:
	ConnectionStatus(QWidget *parent, QString text, bool protectedWay)
	: RpWidget(parent)
	, _text(std::move(text))
	, _protected(protectedWay) {
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return Px(40);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(QRectF(rect()), height() / 2., height() / 2.);
		const auto dot = QRect(Px(14), (height() - Px(10)) / 2, Px(10), Px(10));
		p.setBrush(_protected ? QColor(0x4F, 0xBF, 0x67) : QColor(0xF5, 0xB3, 0x2A));
		p.drawEllipse(dot);
		p.setPen(st::windowBoldFg);
		p.setFont(FontOf(st::semiboldFont, 13));
		p.drawText(
			QRect(dot.right() + Px(10), 0, width() - dot.right() - Px(24), height()),
			Qt::AlignLeft | Qt::AlignVCenter,
			_text);
	}

private:
	QString _text;
	bool _protected = false;

};

} // namespace

void ShowConnectionPanel(not_null<SessionController*> controller) {
	ShowConnectionPanel(
		std::static_pointer_cast<Ui::Show>(controller->uiShow()),
		&controller->session().account());
}

// The bot of the access as a card: its picture, its name and what it is for;
// a click opens it (in the app when signed in, else the browser).
class VpnBotCard final : public Ui::AbstractButton {
public:
	explicit VpnBotCard(QWidget *parent) : AbstractButton(parent) {
		resize(width(), Px(64));
		setCursor(style::cur_pointer);
		_logo = QImage(u":/gui/art/logo_256_no_margin.png"_q);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = rect().marginsRemoved({ Px(4), Px(4), Px(4), Px(4) });
		p.setPen(Qt::NoPen);
		p.setBrush(isOver() ? st::windowBgOver : st::windowBgRipple);
		p.drawRoundedRect(QRectF(r), Px(12), Px(12));
		const auto size = r.height() - Px(14);
		const auto avatar = QRect(r.x() + Px(8), r.y() + Px(7), size, size);
		if (!_logo.isNull()) {
			auto path = QPainterPath();
			path.addEllipse(QRectF(avatar));
			p.save();
			p.setClipPath(path);
			p.drawImage(avatar, _logo);
			p.restore();
		}
		const auto left = avatar.right() + Px(12);
		auto name = st::semiboldFont->f;
		name.setPixelSize(Px(14));
		p.setFont(name);
		p.setPen(st::windowBoldFg);
		p.drawText(QRect(left, r.y() + Px(10), r.right() - left - Px(8), Px(20)),
			Qt::AlignLeft | Qt::AlignVCenter,
			u"@"_q + (CurrentAccess().bot.isEmpty() ? u"TgMusic_off_bot"_q : CurrentAccess().bot));
		auto about = st::normalFont->f;
		about.setPixelSize(Px(12));
		p.setFont(about);
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(left, r.y() + Px(30), r.right() - left - Px(8), Px(18)),
			Qt::AlignLeft | Qt::AlignVCenter,
			Window::Tr(u"Для оплаты VPN и прокси"_q));
	}
	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	QImage _logo;

};

void ShowConnectionPanel(
		std::shared_ptr<Ui::Show> show,
		not_null<Main::Account*> account) {
	if (PaidVpn()) {
		LoadAccess();
	}
	const auto current = SavedChoice();
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Window::Tr(u"Подключение"_q)));
		box->setWidth(Px(420));
		const auto &proxy = Core::App().settings().proxy();
		const auto now = !proxy.isEnabled()
			? Window::Tr(u"Сейчас напрямую — без прокси"_q)
			: (current == Choice::Vpn && Xray().port)
			? Window::Tr(u"Сейчас через VPN-режим"_q)
			: (current == Choice::BuiltIn)
			? Window::Tr(u"Сейчас через встроенный прокси"_q)
			: Window::Tr(u"Сейчас через свой прокси"_q);
		box->addRow(object_ptr<ConnectionStatus>(box, now, proxy.isEnabled()));
		// The ping of the connection as it is: a small request to Telegram
		// through it, again every 3 s while the panel is open.
		{
			const auto ping = box->lifetime().make_state<
				rpl::variable<QString>>(Window::Tr(u"Пинг: измеряется…"_q));
			box->addRow(
				object_ptr<Ui::FlatLabel>(box, ping->value(), st::boxDividerLabel),
				style::margins(
					st::boxRowPadding.left(),
					Px(6),
					st::boxRowPadding.right(),
					0));
			const auto sender = box->lifetime().make_state<MTP::Sender>(
				&account->mtp());
			const auto measure = std::make_shared<Fn<void()>>();
			const auto timer = Ui::CreateChild<QTimer>(box.get());
			const auto pending = std::make_shared<crl::time>(0);
			*measure = [=] {
				if (*pending) {
					// The last one is still without an answer.
					if (crl::now() - *pending > 2500) {
						*ping = Window::Tr(u"Пинг: нет ответа · подключение…"_q);
					}
					return;
				}
				const auto started = *pending = crl::now();
				sender->request(MTPhelp_GetNearestDc(
				)).done([=] {
					*pending = 0;
					*ping = Window::Tr(u"Пинг: %1 мс"_q).arg(crl::now() - started);
				}).fail([=] {
					*pending = 0;
					*ping = Window::Tr(u"Пинг: нет ответа"_q);
				}).send();
			};
			QObject::connect(timer, &QTimer::timeout, [=] { (*measure)(); });
			timer->start(3000);
			(*measure)();
		}
		if (PaidVpn()) {
			// The bot of the paid VPN and proxy, at hand.
			const auto card = box->addRow(
				object_ptr<VpnBotCard>(box),
				style::margins(st::boxRowPadding.left(), Px(10), st::boxRowPadding.right(), 0));
			card->setClickedCallback([=] {
				OpenBot(VpnNeedsPayment() ? u"pay"_q : QString());
			});
			const auto state = AccessState(CurrentAccess());
			if (state == u"paid"_q || state == u"exempt"_q) {
				box->addLeftButton(
					rpl::single(Window::Tr(u"Пригласить устройство"_q)),
					[=] { ShowVpnInviteBox(show); });
			}
		}
		Ui::AddSkip(box->verticalLayout());
		const auto report = [=](QString text) {
			show->showToast(text);
		};
		const auto add = [&](
				const QString &title,
				const QString &about,
				const style::icon *icon,
				bool active,
				Fn<void()> callback) {
			const auto option = box->addRow(
				object_ptr<ConnectionOption>(box, title, about, icon, active),
				style::margins(
					st::boxRowPadding.left(),
					0,
					st::boxRowPadding.right(),
					Px(8)));
			option->setClickedCallback(callback);
		};
		if (HasVpn()) {
			add(
				Window::Tr(u"VPN-режим"_q),
				Window::Tr(u"Весь компьютер через свой туннель (VLESS + Reality): браузеры, приложения и Telegram. Для блокировок выглядит как обычный HTTPS."_q),
				&st::menuIconLock,
				current == Choice::Vpn,
				[=] { box->closeBox(); Apply(Choice::Vpn, report); });
		}
		if (HasBuiltIn()) {
			add(
				Window::Tr(u"Встроенный прокси"_q),
				Window::Tr(HasVpn()
					? u"Тот же туннель, только для Telegram: остальной компьютер работает как обычно."_q
					: u"Прокси TGMusic: ничего настраивать не нужно."_q),
				&st::menuIconNetwork,
				current == Choice::BuiltIn,
				[=] { box->closeBox(); Apply(Choice::BuiltIn, report); });
		}
		add(
			Window::Tr(u"Свой прокси"_q),
			Window::Tr(u"MTProxy или SOCKS5 из списка Telegram."_q),
			&st::menuIconLink,
			current == Choice::Own,
			[=] {
				box->closeBox();
				Apply(Choice::Own, report);
				show->showBox(ProxiesBoxController::CreateOwningBox(account));
			});
		add(
			Window::Tr(u"Напрямую"_q),
			Window::Tr(u"Без прокси и туннеля."_q),
			nullptr,
			current == Choice::Direct,
			[=] { box->closeBox(); Apply(Choice::Direct, report); });
		box->addButton(rpl::single(Window::Tr(u"Готово"_q)), [=] { box->closeBox(); });
	}));
}

bool CastRelayAvailable() {
	return PaidVpn();
}

void CastRelayPost(
		const QString &path,
		QJsonObject body,
		crl::time timeout,
		Fn<void(QJsonObject answer, int status)> done) {
	if (!PaidVpn()) {
		done(QJsonObject(), 0);
		return;
	}
	static auto network = (QNetworkAccessManager*)nullptr;
	if (!network) {
		network = new QNetworkAccessManager(QCoreApplication::instance());
		network->setProxy(QNetworkProxy::NoProxy);
	}
	auto request = QNetworkRequest(QUrl(
		u"https://"_q + QString::fromUtf8(TGC_VPN_API).trimmed() + path));
	request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_q);
	request.setTransferTimeout(int(timeout));
	body.insert(u"code"_q, DeviceCode());
	const auto reply = network->post(
		request,
		QJsonDocument(body).toJson(QJsonDocument::Compact));
	const auto pin = QByteArray(TGC_VPN_PIN).trimmed().toLower();
	const auto pinned = [=] {
		return !pin.isEmpty() && (reply->sslConfiguration().peerCertificate(
		).digest(QCryptographicHash::Sha256).toHex() == pin);
	};
	QObject::connect(reply, &QNetworkReply::sslErrors, [=](
			const QList<QSslError> &errors) {
		if (pinned()) {
			reply->ignoreSslErrors(errors);
		}
	});
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (!pinned() || !status) {
			done(QJsonObject(), 0);
			return;
		}
		done(QJsonDocument::fromJson(reply->readAll()).object(), status);
	});
}

// v3.1: the WebSocket of the cast: one connection both ways.
struct CastSocket::Private {
	QSslSocket socket;
	QByteArray buffer;
	bool upgraded = false;
	bool open = false;
	bool closedFired = false;
	QJsonObject hello;
	Callbacks callbacks;
	base::Timer watchdog;
	crl::time lastData = 0;
};

CastSocket::CastSocket(QJsonObject hello, Callbacks callbacks)
: _p(std::make_unique<Private>()) {
	_p->hello = std::move(hello);
	_p->callbacks = std::move(callbacks);
	const auto p = _p.get();
	const auto api = QString::fromUtf8(TGC_VPN_API).trimmed();
	const auto colon = api.lastIndexOf(':');
	const auto host = (colon > 0) ? api.mid(0, colon) : api;
	const auto port = (colon > 0) ? api.mid(colon + 1).toInt() : 443;
	const auto pin = QByteArray(TGC_VPN_PIN).trimmed().toLower();
	const auto pinned = [=] {
		return !pin.isEmpty() && (p->socket.peerCertificate(
		).digest(QCryptographicHash::Sha256).toHex() == pin);
	};
	const auto fail = [=] {
		if (p->closedFired) {
			return;
		}
		p->closedFired = true;
		const auto wasOpen = p->open;
		p->open = false;
		p->watchdog.cancel();
		p->socket.abort();
		if (const auto closed = p->callbacks.closed) {
			// The owner may destroy this object in the callback.
			crl::on_main(&p->socket, [=] { closed(wasOpen); });
		}
	};
	const auto writeFrame = [=](int opcode, const QByteArray &data) {
		auto frame = QByteArray();
		frame.append(char(0x80 | opcode));
		const auto n = data.size();
		if (n < 126) {
			frame.append(char(0x80 | n));
		} else if (n < 65536) {
			frame.append(char(0x80 | 126));
			frame.append(char((n >> 8) & 0xFF));
			frame.append(char(n & 0xFF));
		} else {
			frame.append(char(0x80 | 127));
			for (auto i = 7; i >= 0; --i) {
				frame.append(char((quint64(n) >> (8 * i)) & 0xFF));
			}
		}
		const auto mask = base::RandomValue<quint32>();
		const char m[4] = {
			char(mask & 0xFF),
			char((mask >> 8) & 0xFF),
			char((mask >> 16) & 0xFF),
			char((mask >> 24) & 0xFF),
		};
		frame.append(m, 4);
		for (auto i = 0; i != n; ++i) {
			frame.append(char(data[i] ^ m[i & 3]));
		}
		p->socket.write(frame);
	};
	_write = writeFrame;
	QObject::connect(&p->socket, &QSslSocket::sslErrors, [=](
			const QList<QSslError> &errors) {
		if (pinned()) {
			p->socket.ignoreSslErrors(errors);
		}
	});
	QObject::connect(&p->socket, &QSslSocket::encrypted, [=] {
		if (!pinned()) {
			fail();
			return;
		}
		auto key = QByteArray(16, Qt::Uninitialized);
		base::RandomFill(key.data(), key.size());
		p->socket.write(("GET /v1/cast/ws HTTP/1.1\r\nHost: "
			+ host.toUtf8()
			+ "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
			"Sec-WebSocket-Key: " + key.toBase64()
			+ "\r\nSec-WebSocket-Version: 13\r\n\r\n"));
	});
	QObject::connect(&p->socket, &QSslSocket::readyRead, [=] {
		p->buffer.append(p->socket.readAll());
		p->lastData = crl::now();
		if (!p->upgraded) {
			const auto end = p->buffer.indexOf("\r\n\r\n");
			if (end < 0) {
				if (p->buffer.size() > 4096) {
					fail();
				}
				return;
			}
			if (!p->buffer.startsWith("HTTP/1.1 101")) {
				fail();
				return;
			}
			p->buffer.remove(0, end + 4);
			p->upgraded = true;
			writeFrame(1, QJsonDocument(p->hello).toJson(
				QJsonDocument::Compact));
		}
		while (p->buffer.size() >= 2) {
			const auto b1 = uchar(p->buffer[0]);
			const auto b2 = uchar(p->buffer[1]);
			auto offset = 2;
			quint64 n = b2 & 0x7F;
			if (n == 126) {
				if (p->buffer.size() < 4) {
					return;
				}
				n = (quint64(uchar(p->buffer[2])) << 8)
					| uchar(p->buffer[3]);
				offset = 4;
			} else if (n == 127) {
				if (p->buffer.size() < 10) {
					return;
				}
				n = 0;
				for (auto i = 0; i != 8; ++i) {
					n = (n << 8) | uchar(p->buffer[2 + i]);
				}
				offset = 10;
			}
			if (n > (1U << 20)) {
				fail();
				return;
			}
			if (quint64(p->buffer.size()) < offset + n) {
				return;
			}
			const auto data = p->buffer.mid(offset, int(n));
			p->buffer.remove(0, offset + int(n));
			const auto opcode = int(b1 & 0x0F);
			if (opcode == 8) {
				fail();
				return;
			} else if (opcode == 9) {
				writeFrame(10, data);
				continue;
			} else if (opcode != 1) {
				continue;
			}
			const auto o = QJsonDocument::fromJson(data).object();
			if (!p->open) {
				p->open = true;
				if (const auto opened = p->callbacks.opened) {
					opened();
				}
			}
			if (const auto message = p->callbacks.message) {
				message(o);
			}
			if (p->closedFired) {
				return;
			}
		}
	});
	QObject::connect(&p->socket, &QSslSocket::disconnected, fail);
	QObject::connect(&p->socket, &QSslSocket::errorOccurred, fail);
	// The server says something every 20 s: a silent minute is a dead line.
	p->watchdog.setCallback([=] {
		if (crl::now() - p->lastData > crl::time(45000)) {
			fail();
		}
	});
	p->lastData = crl::now();
	p->watchdog.callEach(crl::time(5000));
	p->socket.setProxy(QNetworkProxy::NoProxy);
	p->socket.setPeerVerifyMode(QSslSocket::VerifyNone);
	p->socket.connectToHostEncrypted(host, quint16(port));
	p->socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
}

CastSocket::~CastSocket() {
	_p->closedFired = true;
	_p->socket.abort();
}

bool CastSocket::isOpen() const {
	return _p->open;
}

bool CastSocket::send(const QJsonObject &o) {
	if (!_p->open) {
		return false;
	}
	_write(1, QJsonDocument(o).toJson(QJsonDocument::Compact));
	return true;
}

void StartCastLink(not_null<Main::Session*> session) {
	static auto at = crl::time(0);
	if (!CastRelayAvailable()
		|| (at && crl::now() - at < crl::time(10 * 60 * 1000))) {
		return;
	}
	at = crl::now();
	const auto &access = CurrentAccess();
	const auto username = access.bot.isEmpty()
		? u"TgMusic_off_bot"_q
		: access.bot;
	const auto weak = base::make_weak(session);
	LOG(("TG Cast: noting the device for the cast"));
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(username),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto session = weak.get();
		if (!session) {
			return;
		}
		session->data().processUsers(result.data().vusers());
		session->data().processChats(result.data().vchats());
		const auto peer = session->data().peerLoaded(
			peerFromMTP(result.data().vpeer()));
		const auto bot = peer ? peer->asUser() : nullptr;
		if (!bot) {
			at = 0;
			return;
		}
		session->api().request(MTPmessages_StartBot(
			bot->inputUser(),
			MTP_inputPeerEmpty(),
			MTP_long(base::RandomValue<uint64>()),
			MTP_string(u"c_"_q + DeviceCode())
		)).done([=](const MTPUpdates &updates) {
			if (const auto session = weak.get()) {
				session->api().applyUpdates(updates);
			}
		}).fail([=](const MTP::Error &error) {
			at = 0;
			LOG(("TG Cast: the bot not started: %1").arg(error.type()));
		}).send();
	}).fail([=](const MTP::Error &error) {
		at = 0;
	}).send();
}

} // namespace Window
