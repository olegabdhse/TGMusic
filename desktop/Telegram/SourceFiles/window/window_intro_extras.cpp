/*
TG Check: the buttons of the login page (see the header).
*/
#include "window/window_intro_extras.h"
#include "window/window_lang.h"

#include "window/window_connection.h"
#include "window/window_updater.h"
#include "ui/widgets/buttons.h"
#include "ui/rp_widget.h"
#include "ui/layers/show.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"

namespace Window {

not_null<Ui::RpWidget*> CreateIntroExtras(
		not_null<QWidget*> parent,
		std::shared_ptr<Ui::Show> show,
		not_null<Main::Account*> account) {
	// The saved connection works here too (the VPN mode starts its tunnel),
	// the updates are checked without an account.
	RestoreConnection();
	Updater::Start();

	const auto result = Ui::CreateChild<Ui::RpWidget>(parent.get());
	result->setObjectName(u"tgcheck_intro_extras"_q);

	const auto connection = Ui::CreateChild<Ui::RoundButton>(
		result,
		rpl::single(Window::Tr(u"Подключение"_q)),
		st::defaultBoxButton);
	connection->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	connection->setClickedCallback([=] {
		ShowConnectionPanel(show, account);
	});

	// The access ended: to pay from the phone by a QR code.
	const auto pay = Ui::CreateChild<Ui::RoundButton>(
		result,
		rpl::single(Window::Tr(u"Оплатить VPN"_q)),
		st::defaultBoxButton);
	pay->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	pay->setClickedCallback([=] {
		ShowVpnPayBox(show);
	});

	using namespace Updater;
	const auto update = Ui::CreateChild<Ui::RoundButton>(
		result,
		StatusTextValue(),
		st::defaultBoxButton);
	update->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	update->setClickedCallback([] { Act(); });

	// Side by side, the update first: the row is placed by the login page.
	const auto layout = [=] {
		const auto skip = st::defaultBoxButton.height / 4;
		pay->setVisible(VpnNeedsPayment());
		auto x = 0;
		if (!pay->isHidden()) {
			pay->moveToLeft(x, 0);
			x += pay->width() + skip;
		}
		update->moveToLeft(x, 0);
		x += update->width() + skip;
		connection->moveToLeft(x, 0);
		result->resize(
			x + connection->width(),
			std::max(update->height(), connection->height()));
	};
	update->widthValue() | rpl::on_next([=](int) { layout(); }, result->lifetime());
	connection->widthValue() | rpl::on_next([=](int) { layout(); }, result->lifetime());
	VpnAccessChanges() | rpl::on_next([=] { layout(); }, result->lifetime());
	result->show();
	return result;
}

} // namespace Window
