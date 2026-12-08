/*
TG Check: the connection choice of the TG Check app: the built-in proxy, the
VPN mode (an own Xray tunnel, VLESS + Reality, as a local SOCKS5), your own
proxy or direct. The built-in addresses come from the build settings and are
never shown.
*/
#pragma once

namespace Ui {
class Show;
} // namespace Ui

namespace Main {
class Account;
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

// TGMusic cast relay: a POST to the access server with the code of this
// device; status 0 when it did not answer (or the build has no server).
[[nodiscard]] bool CastRelayAvailable();
void CastRelayPost(
	const QString &path,
	QJsonObject body,
	crl::time timeout,
	Fn<void(QJsonObject answer, int status)> done);

} // namespace Window
