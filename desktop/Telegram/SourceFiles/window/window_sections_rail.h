/*
TG Check: the side rail that replaces the vertical folders column.
Top: main menu. Sections: Chats, Profile, Music. Bottom: proxy and settings.
Folders themselves are always shown as tabs above the chat list.
*/
#pragma once

#include "ui/rp_widget.h"
#include "ui/widgets/side_bar_button.h"

namespace Window {

class SessionController;
class RailProxyButton;
class RailGearButton;
class RailUserpic;
class Island;

// The colors of the rail: the drawer of the settings goes on from its card.
[[nodiscard]] QColor RailOuterColor();
// The background around the cards (the chats list, the rail, the pages):
// darker than the cards; on a dark theme much darker, else they merged.
[[nodiscard]] QColor CardsOuterColor();
// The theme of TGMusic applied before: made again from the one in the app
// when it changed there (a new version of the app).
void RefreshEmbeddedTheme();
[[nodiscard]] QColor RailCardColor();

class SectionsRail final {
public:
	enum class Section {
		Chats,
		Profile,
		Music,
		News,
	};

	SectionsRail(
		not_null<Ui::RpWidget*> parent,
		not_null<SessionController*> session);
	~SectionsRail();

private:
	void setup();
	void setupChatsBadge();
	void setupMainMenuIcon();
	void setupNews();
	void layout(int height);
	void open(Section section);
	void setActive(Section section);
	[[nodiscard]] not_null<Ui::SideBarButton*> sectionButton(Section section);

	const not_null<SessionController*> _session;
	const not_null<Ui::RpWidget*> _parent;
	Ui::RpWidget _outer;
	bool _drawerShown = false;
	Ui::SideBarButton _menu;
	Ui::SideBarButton _chats;
	Ui::SideBarButton _profile;
	Ui::SideBarButton _music;
	Ui::SideBarButton _news;
	std::unique_ptr<RailUserpic> _userpic;
	std::unique_ptr<RailGearButton> _settings;
	std::unique_ptr<RailProxyButton> _proxy;
	std::unique_ptr<Island> _island;
	Section _active = Section::Chats;
	bool _newsAvailable = false;
	bool _newsShown = false;

};

// The news of Telegram came to the place of the list of chats or left it.
void NotifyNewsShown(not_null<SessionController*> session, bool shown);

} // namespace Window
