/*
TG Check: the settings slide out at the left over the chats, as the settings
panel of the TG Check app, instead of taking the place of the chat.
*/
#pragma once

namespace Window {
class SessionController;
class SectionMemento;
struct SectionShow;
} // namespace Window

namespace Window {

// Called first by MainWidget::showSection(): true when the settings were
// shown in the drawer (or a settings subsection inside it).
[[nodiscard]] bool ShowSettingsInDrawer(
	not_null<SessionController*> controller,
	const std::shared_ptr<SectionMemento> &memento,
	const SectionShow &params);

// The rail joins the drawer while it is open (no rounded corners between).
[[nodiscard]] rpl::producer<bool> SettingsDrawerShownValue();

// The width the drawer takes now (0..its width while it slides): the chats
// and the chat move right by it, as in the TG Check app.
[[nodiscard]] int SettingsDrawerPushWidth();

// Closes the drawer when it is open.
bool CloseSettingsDrawer(not_null<SessionController*> controller);

// The rail's gear: opens the drawer, or closes it when open.
void ToggleSettingsDrawer(not_null<SessionController*> controller);

} // namespace Window
