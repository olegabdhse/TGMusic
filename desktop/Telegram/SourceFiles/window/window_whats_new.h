/*
TG Check: "What's new" after an update - the notes of the release drawn as
on its page of GitHub: the headings, the lists, the bold, the links and the
pictures (also given as <img src="..."> tags).
*/
#pragma once

namespace Ui {
class Show;
} // namespace Ui

namespace Window::WhatsNew {

// The notes of a version, kept by the updater with the update.
void Remember(const QString &version, const QString &notes, const QString &url);

// Once after the update to this version: the box with its notes.
void ShowIfNeeded(std::shared_ptr<Ui::Show> show);

// The box of the notes of the version (any time).
void Show(std::shared_ptr<Ui::Show> show, const QString &version);

} // namespace Window::WhatsNew
