/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "platform/platform_specific.h"

#include <windows.h>

namespace Platform {

inline bool CheckAppTranslocation() {
	return true;
}

inline void IgnoreApplicationActivationRightNow() {
}

inline rpl::producer<bool> ApplicationHiddenValue() {
	return rpl::single(false);
}

inline int64 ClipboardChangeCount() {
	return 0;
}

inline bool TrayIconSupported() {
	return true;
}

inline bool SkipTaskbarSupported() {
	return true;
}

inline bool PreventsQuit(Core::QuitReason reason) {
	return false;
}

inline void ActivateThisProcess() {
}

// 1 - secondary, 2 - primary.
void SetWindowPriority(not_null<QWidget*> window, uint32 priority);

[[nodiscard]] uint64 ActivationWindowId(not_null<QWidget*> window);

// Activate window with windowId (if found) or the largest priority.
void ActivateOtherProcess(uint64 processId, uint64 windowId);

[[nodiscard]] bool WaitForProcessExit(uint64 processId, crl::time timeout);

inline bool LocalSocketPeerAllowed(qintptr) {
	return true;
}

inline QString ApplicationIconName() {
	return {};
}

inline QString ExecutablePathForShortcuts() {
	return cExeDir() + cExeName();
}

// TGMusic: the move from TG Check (see specific_win.cpp). True: the app
// was started from the new place, this process exits now.
bool MigrateFromTgCheck(const QStringList &arguments);
// After the logs started: its notes, and in the process started from the
// new place, the rest of the move (shortcuts, Apps entry, old files).
void FinishTgCheckMigration(const QStringList &arguments);

namespace ThirdParty {

void start();

} // namespace ThirdParty
} // namespace Platform

inline void psCheckLocalSocket(const QString &) {
}

QString psAppDataPath();
QString psAppDataPathOld();
void psSendToMenu(bool send, bool silent = false);

int psCleanup();
int psFixPrevious();

inline QByteArray psDownloadPathBookmark(const QString &path) {
	return QByteArray();
}
inline void psDownloadPathEnableAccess() {
}
