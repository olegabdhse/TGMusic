/*
TG Check: "Мой профиль" as in the TG Check app: the profile card on the left
(userpic, rating, username, stars and gifts, profile music, information,
log out) and the gifts with filters on the right.
*/
#pragma once

class UserData;

namespace Window {

class SessionController;

void ShowProfilePage(not_null<SessionController*> controller);
// Anybody's profile in the same page (a click on a user's profile).
void ShowUserProfilePage(
	not_null<SessionController*> controller,
	not_null<UserData*> user);
void HideProfilePage(not_null<SessionController*> controller);
[[nodiscard]] bool ProfilePageShown(not_null<SessionController*> controller);
// "Back" inside the page: the stories shown in it close first.
bool CloseProfileInner(not_null<SessionController*> controller);

class SectionMemento;
struct SectionShow;

// Called by MainWidget::showSection(): the pages of the gifts section stay
// in the profile page; anything else hides the page.
[[nodiscard]] bool ShowInProfilePage(
	not_null<SessionController*> controller,
	const std::shared_ptr<SectionMemento> &memento,
	const SectionShow &params);

} // namespace Window
