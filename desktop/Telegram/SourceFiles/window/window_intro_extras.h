/*
TG Check: the buttons of the login page: the connection choice (the VPN
mode, the built-in proxy...) and the update of TG Check, so both work
before the account is added.
*/
#pragma once

namespace Ui {
class RpWidget;
class Show;
} // namespace Ui

namespace Main {
class Account;
} // namespace Main

namespace Window {

[[nodiscard]] not_null<Ui::RpWidget*> CreateIntroExtras(
	not_null<QWidget*> parent,
	std::shared_ptr<Ui::Show> show,
	not_null<Main::Account*> account);

} // namespace Window
