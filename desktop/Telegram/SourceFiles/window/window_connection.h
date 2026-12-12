/*
TG Check: the connection choice of the TG Check app: the built-in proxy, the
VPN mode (an own Xray tunnel, VLESS + Reality, as a local SOCKS5), your own
proxy or direct. The built-in addresses come from the build settings and are
never shown.
*/
#pragma once

class QJsonArray;
class QJsonObject;

namespace Ui {
class Show;
} // namespace Ui

namespace Main {
class Account;
class Session;
} // namespace Main

namespace Window {

class SessionController;

// The panel of the rail's connection button.
void ShowConnectionPanel(not_null<SessionController*> controller);

// The same panel without a session: on the login page.
void ShowConnectionPanel(
	std::shared_ptr<Ui::Show> show,
	not_null<Main::Account*> account);

// On start: the saved choice is applied again (the VPN mode starts Xray).
void RestoreConnection();

// The paid VPN and proxy (the builds with the service of the access):
// the line for the title of the window ("" without it), its changes.
[[nodiscard]] QString VpnTitleText();
[[nodiscard]] rpl::producer<> VpnAccessChanges();
// The access ended (or the logins of the address are over): to pay first.
[[nodiscard]] bool VpnNeedsPayment();
void VpnPay();
// The login page: the bot by a QR code, to pay from the phone.
void ShowVpnPayBox(std::shared_ptr<Ui::Show> show);
// v3: the subscription on the devices: the bot of the access, a link for
// another device of a paid subscription, that link opened in this app.
[[nodiscard]] bool VpnIsAccessBot(const QString &username);
// v3.1: the code of this device (the WebSocket of the cast says it first).
[[nodiscard]] QString VpnDeviceCode();
// Every Telegram account signed in here.
[[nodiscard]] QJsonArray VpnAccountIds();
void ShowVpnInviteBox(std::shared_ptr<Ui::Show> show);
void VpnJoinInvite(std::shared_ptr<Ui::Show> show, const QString &token);

// TGMusic cast relay: a POST to the access server with the code of this
// device; status 0 when it did not answer (or the build has no server).
[[nodiscard]] bool CastRelayAvailable();
// v2.0: the relay does not know this device (no VPN binding: never bound,
// a new code, the limit of devices, unbound in the bot): the bot is started
// with "c_" + the code, the server notes it for the cast of this profile only
// (apart from the VPN) and deletes the start. At most once in 10 minutes.
void StartCastLink(not_null<Main::Session*> session);
// v3.1: the WebSocket of the cast: "hello" goes first; "closed" tells
// whether it had been open (an attempt that never opened: false).
class CastSocket final {
public:
	struct Callbacks {
		Fn<void()> opened;
		Fn<void(QJsonObject)> message;
		Fn<void(bool wasOpen)> closed;
	};
	CastSocket(QJsonObject hello, Callbacks callbacks);
	~CastSocket();

	[[nodiscard]] bool isOpen() const;
	bool send(const QJsonObject &o);

private:
	struct Private;
	std::unique_ptr<Private> _p;
	Fn<void(int, const QByteArray&)> _write;

};

void CastRelayPost(
	const QString &path,
	QJsonObject body,
	crl::time timeout,
	Fn<void(QJsonObject answer, int status)> done);

} // namespace Window
