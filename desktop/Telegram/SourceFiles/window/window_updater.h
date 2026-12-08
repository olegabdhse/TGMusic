/*
TG Check: updates of this desktop build through GitHub Releases, as in the
TG Check app: the release "vX.Y.Z" carries TgCheck.exe, its SHA-256
and a patch from the previous version (tgcdiff, about 10 MB instead of
the whole exe). The new exe is put in place of the running one (Windows lets
rename a running exe) and starts with the next launch.
*/
#pragma once

namespace Window::Updater {

[[nodiscard]] QString CurrentVersion();

// Starts the checks (once): soon after the start, then every 6 hours.
// Works without an account too: from the login page.
void Start();

// A check right now (the button on the login page and in the settings).
void CheckNow();

// The found update is downloaded only when the user asks (the plaque under
// the chats, the button of the login page); when it is in place, a box that
// can't be closed offers the restart.
void DownloadNow();

enum class State {
	Idle,
	Checking,
	Available, // Found, waits for the user to download it.
	Downloading,
	Ready, // Installed, starts with the next launch.
	Latest,
	Failed,
};

struct Status {
	State state = State::Idle;
	QString version; // The new one (Downloading, Ready).
	int progress = 0; // 0..100 while downloading.
};

[[nodiscard]] Status CurrentStatus();
[[nodiscard]] rpl::producer<Status> StatusValue();

// Restarts into the installed update.
void RestartToUpdate();

// The text of the update button by the state ("Проверить обновления" when
// idle) and its action: check, download or restart, as the state asks.
[[nodiscard]] QString StatusText(const Status &status);
[[nodiscard]] rpl::producer<QString> StatusTextValue();
void Act();

} // namespace Window::Updater
