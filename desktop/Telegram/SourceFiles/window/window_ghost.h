/*
TG Check: the ghost mode, as GhostMode of the TG Check app: what is not
sent to Telegram. "Online" is never sent while it is on; the read marks,
the typing, the listened marks of voice messages and the story views each
can be shown or hidden; the messages go delayed (the server publishes them
itself, an ordinary send would show you online).
*/
#pragma once

class History;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Window::Ghost {

[[nodiscard]] bool Enabled();
void SetEnabled(bool enabled);
[[nodiscard]] rpl::producer<bool> EnabledValue();

[[nodiscard]] bool HideRead();
void SetHideRead(bool value);
[[nodiscard]] bool HideTyping();
void SetHideTyping(bool value);
[[nodiscard]] bool HideListened();
void SetHideListened(bool value);
[[nodiscard]] bool HideStoryViews();
void SetHideStoryViews(bool value);
[[nodiscard]] bool DelaySends();
void SetDelaySends(bool value);

// What is blocked right now (the mode is on and the part is hidden).
[[nodiscard]] bool BlocksRead();
[[nodiscard]] bool BlocksTyping();
[[nodiscard]] bool BlocksListened();
[[nodiscard]] bool BlocksStoryViews();
[[nodiscard]] bool DelaysNow();

[[nodiscard]] bool ShowNotice();
void SetShowNotice(bool value);

// On / off from the button, Ctrl+G or the settings: "offline" goes out at
// once, and when turned on the window about the delayed sending is shown
// (it can be hidden for the next times).
void Toggle(not_null<SessionController*> controller);

// Telegram shows you online after your actions on its own: while the mode
// is on, "offline" is sent again and again, as the TG Check app does.
void Attach(not_null<Main::Session*> session);
void Set(not_null<SessionController*> controller, bool enabled);

// The ghost of the TG Check app (a 24x24 path) in the rect.
void PaintIcon(QPainter &p, QRectF rect, QColor color);

// The publish delays: files and videos take longer on the server.
inline constexpr auto kMessageDelay = 12;
inline constexpr auto kFileDelay = 30;

// A send delayed by the ghost mode (a schedule a few seconds ahead): the
// chat stays open, the page of the scheduled messages is not shown.
[[nodiscard]] bool IsDelay(TimeId scheduled);

// After a delayed send: a few seconds past its time the server is asked
// what was missed (the published message, the scheduled list), as its
// updates were lost sometimes (a reconnect, the VPN, "offline" all the
// time) and the message hung among the scheduled, not shown in the chat.
void Watch(not_null<History*> history, TimeId scheduled);

} // namespace Window::Ghost
