/*
TG Check: the chats list taken to the top of the window (the board mode): a
row of userpics with the unread counts; the hovered one shows its name and
the last message in a bubble at its side; a click opens the chat.
*/
#pragma once

namespace Window {

class SessionController;

[[nodiscard]] QString TopChatsObjectName();

// Creates the row as a child of the main widget (hidden).
not_null<QWidget*> CreateTopChats(
	not_null<QWidget*> main,
	not_null<SessionController*> controller);

} // namespace Window
