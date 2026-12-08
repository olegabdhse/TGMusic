/*
TG Check: the map of a contact's activity. While the app runs, the times a
user is online are kept locally (Telegram itself keeps no history of it);
with the times of their messages in the chat it makes a map of the days and
the hours, the usual hours online and how fast they answer.
*/
#pragma once

class UserData;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Window::Activity {

// Starts keeping the online times of the users of the session.
void Attach(not_null<Main::Session*> session);

// Whether a map makes sense for the user (not you, not a bot).
[[nodiscard]] bool Available(not_null<UserData*> user);

void ShowBox(
	not_null<SessionController*> controller,
	not_null<UserData*> user);

} // namespace Window::Activity
