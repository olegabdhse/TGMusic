/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// TG Check: the folders column is replaced by the sections rail.
// The name FiltersMenu stays, so the widely included
// window_session_controller.h is left untouched (rebuilds stay small).
// The original folders column lives in window_filters_menu.cpp,
// which is no longer compiled.
#include "window/window_sections_rail.h"

namespace Window {

class FiltersMenu final {
public:
	FiltersMenu(
		not_null<Ui::RpWidget*> parent,
		not_null<SessionController*> session)
	: _rail(parent, session) {
	}

private:
	SectionsRail _rail;

};

} // namespace Window
