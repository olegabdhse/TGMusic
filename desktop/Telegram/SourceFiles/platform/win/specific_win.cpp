/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/win/specific_win.h"

#include "platform/win/main_window_win.h"
#include "platform/win/notifications_manager_win.h"
#include "platform/win/windows_app_user_model_id.h"
#include "platform/win/windows_dlls.h"
#include "platform/win/windows_autostart_task.h"
#include "base/platform/base_platform_info.h"
#include "base/platform/win/base_windows_co_task_mem.h"
#include "base/platform/win/base_windows_safe_library.h"
#include "base/platform/win/base_windows_shlobj_h.h"
#include "base/platform/win/base_windows_winrt.h"
#include "base/call_delayed.h"
#include "window/window_updater_version.h"
#include "core/version.h"
#include "history/history_location_manager.h"
#include "core/crash_reports.h"

#include <QtCore/QOperatingSystemVersion>
#include <QtWidgets/QApplication>
#include <QtGui/QDesktopServices>
#include <QtGui/QWindow>

#include <ShObjIdl_core.h>
#include <shellapi.h>

#include <openssl/conf.h>
#include <openssl/engine.h>
#include <openssl/err.h>

#include <dbghelp.h>
#include <Strsafe.h>


#include <sal.h>
#include <strsafe.h>
#include <propvarutil.h>
#include <intsafe.h>
#include <TlHelp32.h>

#include <QtCore/QDirIterator>
#include <QtCore/QStorageInfo>
#include <QtCore/QDate>
#include <thread>
#include <guiddef.h>
#include <locale.h>

#include <ShellScalingApi.h>

#ifndef DCX_USESTYLE
#define DCX_USESTYLE 0x00010000
#endif

#ifndef WM_NCPOINTERUPDATE
#define WM_NCPOINTERUPDATE 0x0241
#define WM_NCPOINTERDOWN 0x0242
#define WM_NCPOINTERUP 0x0243
#endif

// Windows 10 version 2004 and later. Older systems only have WDA_MONITOR,
// which leaves the window in the capture but paints it black.
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

using namespace ::Platform;

namespace {

bool themeInited = false;
bool finished = true;
QMargins simpleMargins, margins;
HICON bigIcon = 0, smallIcon = 0, overlayIcon = 0;

[[nodiscard]] uint64 WindowIdFromHWND(HWND value) {
	return (reinterpret_cast<uint64>(value) & 0xFFFFFFFFULL);
}

struct FindToActivateRequest {
	uint64 processId = 0;
	uint64 windowId = 0;
	HWND result = nullptr;
	uint32 resultLevel = 0; // Larger is better.
};

BOOL CALLBACK FindToActivate(HWND hwnd, LPARAM lParam) {
	const auto request = reinterpret_cast<FindToActivateRequest*>(lParam);

	DWORD dwProcessId;
	::GetWindowThreadProcessId(hwnd, &dwProcessId);

	if ((uint64)dwProcessId != request->processId) {
		return TRUE;
	}
	// Found a Top-Level window.
	if (WindowIdFromHWND(hwnd) == request->windowId) {
		request->result = hwnd;
		request->resultLevel = 3;
		return FALSE;
	}
	const auto data = static_cast<uint32>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
	if ((data != 1 && data != 2) || (data <= request->resultLevel)) {
		return TRUE;
	}
	request->result = hwnd;
	request->resultLevel = data;
	return TRUE;
}

void DeleteMyModules() {
	constexpr auto kMaxPathLong = 32767;
	auto exePath = std::array<WCHAR, kMaxPathLong + 1>{ 0 };
	const auto exeLength = GetModuleFileName(
		nullptr,
		exePath.data(),
		kMaxPathLong + 1);
	if (!exeLength || exeLength >= kMaxPathLong + 1) {
		return;
	}
	const auto exe = std::wstring(exePath.data());
	const auto last1 = exe.find_last_of('\\');
	const auto last2 = exe.find_last_of('/');
	const auto last = std::max(
		(last1 == std::wstring::npos) ? -1 : int(last1),
		(last2 == std::wstring::npos) ? -1 : int(last2));
	if (last < 0) {
		return;
	}
	const auto modules = exe.substr(0, last + 1) + L"modules";
	for (const auto arch : { L"x86", L"x64", L"arm64" }) {
		const auto folder = modules + L'\\' + arch;
		DeleteFile((folder + L"\\d3d\\d3dcompiler_47.dll").c_str());
		DeleteFile((folder + L"\\TelegramWidgetHelper.exe").c_str());
		RemoveDirectory((folder + L"\\d3d").c_str());
		RemoveDirectory(folder.c_str());
	}
	RemoveDirectory(modules.c_str());
}

void DeleteMyStartLogs() {
	Logs::closeMain();
	for (auto i = 0; i != 10; ++i) {
		QFile::remove(cWorkingDir() + u"log_start%1.txt"_q.arg(i));
	}
}

bool ManageAppLink(
		bool create,
		bool silent,
		const GUID &folderId,
		const wchar_t *args,
		const wchar_t *description) {
	if (cExeName().isEmpty()) {
		return false;
	}
	PWSTR startupFolder;
	HRESULT hr = SHGetKnownFolderPath(
		folderId,
		KF_FLAG_CREATE,
		nullptr,
		&startupFolder);
	const auto guard = gsl::finally([&] {
		CoTaskMemFree(startupFolder);
	});
	if (!SUCCEEDED(hr)) {
		WCHAR buffer[64];
		const auto size = base::array_size(buffer) - 1;
		const auto length = StringFromGUID2(folderId, buffer, size);
		if (length > 0 && length <= size) {
			buffer[length] = 0;
			if (!silent) LOG(("App Error: could not get %1 folder: %2").arg(buffer).arg(hr));
		}
		return false;
	}
	const auto lnk = QString::fromWCharArray(startupFolder)
		+ '\\'
		+ AppFile.utf16()
		+ u".lnk"_q;
	if (!create) {
		QFile::remove(lnk);
		return true;
	}
	const auto shellLink = base::WinRT::TryCreateInstance<IShellLink>(
		CLSID_ShellLink);
	if (!shellLink) {
		if (!silent) LOG(("App Error: could not create instance of IID_IShellLink %1").arg(hr));
		return false;
	}
	QString exe = QDir::toNativeSeparators(cExeDir() + cExeName()), dir = QDir::toNativeSeparators(QDir(cWorkingDir()).absolutePath());
	shellLink->SetArguments(args);
	shellLink->SetPath(exe.toStdWString().c_str());
	shellLink->SetWorkingDirectory(dir.toStdWString().c_str());
	shellLink->SetDescription(description);

	if (const auto propertyStore = shellLink.try_as<IPropertyStore>()) {
		PROPVARIANT appIdPropVar;
		hr = InitPropVariantFromString(AppUserModelId::Id().c_str(), &appIdPropVar);
		if (SUCCEEDED(hr)) {
			hr = propertyStore->SetValue(AppUserModelId::Key(), appIdPropVar);
			PropVariantClear(&appIdPropVar);
			if (SUCCEEDED(hr)) {
				hr = propertyStore->Commit();
			}
		}
	}

	const auto persistFile = shellLink.try_as<IPersistFile>();
	if (!persistFile) {
		if (!silent) LOG(("App Error: could not create interface IID_IPersistFile %1").arg(hr));
		return false;
	}
	hr = persistFile->Save(lnk.toStdWString().c_str(), TRUE);
	if (!SUCCEEDED(hr)) {
		if (!silent) LOG(("App Error: could not save IPersistFile to path %1").arg(lnk));
		return false;
	}
	return true;
}

} // namespace

QString psAppDataPath() {
	static const int maxFileLen = MAX_PATH * 10;
	WCHAR wstrPath[maxFileLen];
	if (GetEnvironmentVariable(L"APPDATA", wstrPath, maxFileLen)) {
		QDir appData(QString::fromStdWString(std::wstring(wstrPath)));
#ifdef OS_WIN_STORE
		return appData.absolutePath() + u"/Telegram Desktop UWP/"_q;
#else // OS_WIN_STORE
		// TGMusic: its own folder, never the data of the official
		// Telegram Desktop (when the exe folder is not writable); the one
		// of TG Check ("TG Check") is moved by MigrateFromTgCheck.
		return appData.absolutePath() + u"/TGMusic/"_q;
#endif // OS_WIN_STORE
	}
	return QString();
}

QString psAppDataPathOld() {
	static const int maxFileLen = MAX_PATH * 10;
	WCHAR wstrPath[maxFileLen];
	if (GetEnvironmentVariable(L"APPDATA", wstrPath, maxFileLen)) {
		QDir appData(QString::fromStdWString(std::wstring(wstrPath)));
		return appData.absolutePath() + '/' + AppNameOld.utf16() + '/';
	}
	return QString();
}

void psDoCleanup() {
	try {
		Platform::AutostartToggle(false);
		psSendToMenu(false, true);
		AppUserModelId::CleanupShortcut();
		DeleteMyModules();
		DeleteMyStartLogs();
	} catch (...) {
	}
}

int psCleanup() {
	__try
	{
		psDoCleanup();
	}
	__except(EXCEPTION_EXECUTE_HANDLER)
	{
		return 0;
	}
	return 0;
}

void psDoFixPrevious() {
	try {
		static const int bufSize = 4096;
		DWORD checkType = 0;
		DWORD checkSize = bufSize * 2;
		WCHAR checkStr[bufSize] = { 0 };
		HKEY newKey1 = nullptr;
		HKEY newKey2 = nullptr;
		HKEY oldKey1 = nullptr;
		HKEY oldKey2 = nullptr;

		const auto appId = AppId.utf16();
		const auto newKeyStr1 = QString("Software\\Wow6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\%1_is1").arg(appId).toStdWString();
		const auto newKeyStr2 = QString("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\%1_is1").arg(appId).toStdWString();
		const auto oldKeyStr1 = QString("SOFTWARE\\Wow6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\%1_is1").arg(appId).toStdWString();
		const auto oldKeyStr2 = QString("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\%1_is1").arg(appId).toStdWString();
		const auto newKeyRes1 = RegOpenKeyEx(HKEY_CURRENT_USER, newKeyStr1.c_str(), 0, KEY_READ, &newKey1);
		const auto newKeyRes2 = RegOpenKeyEx(HKEY_CURRENT_USER, newKeyStr2.c_str(), 0, KEY_READ, &newKey2);
		const auto oldKeyRes1 = RegOpenKeyEx(HKEY_LOCAL_MACHINE, oldKeyStr1.c_str(), 0, KEY_READ, &oldKey1);
		const auto oldKeyRes2 = RegOpenKeyEx(HKEY_LOCAL_MACHINE, oldKeyStr2.c_str(), 0, KEY_READ, &oldKey2);

		const auto existNew1 = (newKeyRes1 == ERROR_SUCCESS) && (RegQueryValueEx(newKey1, L"InstallDate", 0, &checkType, (BYTE*)checkStr, &checkSize) == ERROR_SUCCESS); checkSize = bufSize * 2;
		const auto existNew2 = (newKeyRes2 == ERROR_SUCCESS) && (RegQueryValueEx(newKey2, L"InstallDate", 0, &checkType, (BYTE*)checkStr, &checkSize) == ERROR_SUCCESS); checkSize = bufSize * 2;
		const auto existOld1 = (oldKeyRes1 == ERROR_SUCCESS) && (RegQueryValueEx(oldKey1, L"InstallDate", 0, &checkType, (BYTE*)checkStr, &checkSize) == ERROR_SUCCESS); checkSize = bufSize * 2;
		const auto existOld2 = (oldKeyRes2 == ERROR_SUCCESS) && (RegQueryValueEx(oldKey2, L"InstallDate", 0, &checkType, (BYTE*)checkStr, &checkSize) == ERROR_SUCCESS); checkSize = bufSize * 2;

		if (newKeyRes1 == ERROR_SUCCESS) RegCloseKey(newKey1);
		if (newKeyRes2 == ERROR_SUCCESS) RegCloseKey(newKey2);
		if (oldKeyRes1 == ERROR_SUCCESS) RegCloseKey(oldKey1);
		if (oldKeyRes2 == ERROR_SUCCESS) RegCloseKey(oldKey2);

		if (existNew1 || existNew2) {
			if (existOld1) RegDeleteKey(HKEY_LOCAL_MACHINE, oldKeyStr1.c_str());
			if (existOld2) RegDeleteKey(HKEY_LOCAL_MACHINE, oldKeyStr2.c_str());
		}

		QString userDesktopLnk, commonDesktopLnk;
		WCHAR userDesktopFolder[MAX_PATH], commonDesktopFolder[MAX_PATH];
		HRESULT userDesktopRes = SHGetFolderPath(0, CSIDL_DESKTOPDIRECTORY, 0, SHGFP_TYPE_CURRENT, userDesktopFolder);
		HRESULT commonDesktopRes = SHGetFolderPath(0, CSIDL_COMMON_DESKTOPDIRECTORY, 0, SHGFP_TYPE_CURRENT, commonDesktopFolder);
		if (SUCCEEDED(userDesktopRes)) {
			userDesktopLnk = QString::fromWCharArray(userDesktopFolder) + "\\Telegram.lnk";
		}
		if (SUCCEEDED(commonDesktopRes)) {
			commonDesktopLnk = QString::fromWCharArray(commonDesktopFolder) + "\\Telegram.lnk";
		}
		QFile userDesktopFile(userDesktopLnk), commonDesktopFile(commonDesktopLnk);
		if (QFile::exists(userDesktopLnk) && QFile::exists(commonDesktopLnk) && userDesktopLnk != commonDesktopLnk) {
			QFile::remove(commonDesktopLnk);
		}
	} catch (...) {
	}
}

int psFixPrevious() {
	__try
	{
		psDoFixPrevious();
	}
	__except(EXCEPTION_EXECUTE_HANDLER)
	{
		return 0;
	}
	return 0;
}

namespace Platform {
namespace ThirdParty {
namespace {

void StartOpenSSL() {
	// Don't use dynamic OpenSSL config, it can load unwanted DLLs.
	OPENSSL_load_builtin_modules();
	ENGINE_load_builtin_engines();
	ERR_clear_error();
	OPENSSL_no_config();
}

} // namespace

void start() {
	StartOpenSSL();
	Dlls::CheckLoadedModules();
}

} // namespace ThirdParty

void start() {
	const auto supported = base::WinRT::Supported();
	LOG(("WinRT Supported: %1").arg(Logs::b(supported)));

	// https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/setlocale-wsetlocale#utf-8-support
	setlocale(LC_ALL, ".UTF8");

	const auto appUserModelId = AppUserModelId::Id();
	SetCurrentProcessExplicitAppUserModelID(appUserModelId.c_str());
	LOG(("AppUserModelID: %1").arg(appUserModelId));
}

void finish() {
}

void SetApplicationIcon(const QIcon &icon) {
	QApplication::setWindowIcon(icon);
}

QString SingleInstanceLocalServerName(const QString &hash) {
	return u"Global\\"_q + hash + '-' + cGUIDStr();
}

#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
std::optional<bool> IsDarkMode() {
	static const auto kSystemVersion = QOperatingSystemVersion::current();
	static const auto kDarkModeAddedVersion = QOperatingSystemVersion(
		QOperatingSystemVersion::Windows,
		10,
		0,
		17763);
	static const auto kSupported = (kSystemVersion >= kDarkModeAddedVersion);
	if (!kSupported) {
		return std::nullopt;
	}

	HIGHCONTRAST hcf = {};
	hcf.cbSize = static_cast<UINT>(sizeof(HIGHCONTRAST));
	if (SystemParametersInfo(SPI_GETHIGHCONTRAST, hcf.cbSize, &hcf, FALSE)
			&& (hcf.dwFlags & HCF_HIGHCONTRASTON)) {
		return std::nullopt;
	}

	const auto keyName = L""
		"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
	const auto valueName = L"AppsUseLightTheme";
	auto key = HKEY();
	auto result = RegOpenKeyEx(HKEY_CURRENT_USER, keyName, 0, KEY_READ, &key);
	if (result != ERROR_SUCCESS) {
		return std::nullopt;
	}

	DWORD value = 0, type = 0, size = sizeof(value);
	result = RegQueryValueEx(key, valueName, 0, &type, (LPBYTE)&value, &size);
	RegCloseKey(key);
	if (result != ERROR_SUCCESS) {
		return std::nullopt;
	}

	return (value == 0);
}
#endif // Qt < 6.5.0

bool AutostartSupported() {
	return true;
}

void AutostartRequestStateFromSystem(Fn<void(bool)> callback) {
#ifdef OS_WIN_STORE
	AutostartTask::RequestState([=](bool enabled) {
		crl::on_main([=] {
			callback(enabled);
		});
	});
#endif // OS_WIN_STORE
}

void AutostartToggle(bool enabled, Fn<void(bool)> done) {
#ifdef OS_WIN_STORE
	const auto requested = enabled;
	const auto callback = [=](bool enabled) { crl::on_main([=] {
		if (!Core::IsAppLaunched()) {
			return;
		}
		done(enabled);
		if (!requested || enabled) {
			return;
		} else if (const auto window = Core::App().activeWindow()) {
			window->show(Ui::MakeConfirmBox({
				.text = tr::lng_settings_auto_start_disabled_uwp(),
				.confirmed = [](Fn<void()> close) {
					AutostartTask::OpenSettings();
					close();
				},
				.confirmText = tr::lng_settings_open_system_settings(),
			}));
		}
	}); };
	AutostartTask::Toggle(
		enabled,
		done ? Fn<void(bool)>(callback) : nullptr);
#else // OS_WIN_STORE
	const auto silent = !done;
	const auto success = ManageAppLink(
		enabled,
		silent,
		FOLDERID_Startup,
		L"-autostart",
		L"Telegram autorun link.\n"
		"You can disable autorun in Telegram settings.");
	if (done) {
		done(enabled && success);
	}
#endif // OS_WIN_STORE
}

bool AutostartSkip() {
#ifdef OS_WIN_STORE
	return false;
#else // OS_WIN_STORE
	return !cAutoStart();
#endif // OS_WIN_STORE
}

void WriteCrashDumpDetails() {
#ifndef TDESKTOP_DISABLE_CRASH_REPORTS
	PROCESS_MEMORY_COUNTERS data = { 0 };
	if (Dlls::GetProcessMemoryInfo
		&& Dlls::GetProcessMemoryInfo(
			GetCurrentProcess(),
			&data,
			sizeof(data))) {
		const auto mb = 1024 * 1024;
		CrashReports::dump()
			<< "Memory-usage: "
			<< (data.PeakWorkingSetSize / mb)
			<< " MB (peak), "
			<< (data.WorkingSetSize / mb)
			<< " MB (current)\n";
		CrashReports::dump()
			<< "Pagefile-usage: "
			<< (data.PeakPagefileUsage / mb)
			<< " MB (peak), "
			<< (data.PagefileUsage / mb)
			<< " MB (current)\n";
	}
#endif // TDESKTOP_DISABLE_CRASH_REPORTS
}

bool ScreenshotProtectionSupported() {
	return true;
}

bool AmbientScreenshotProtectionSupported() {
	// Display affinity hides the window from the viewer, not just captures.
	return false;
}

void SetWindowScreenshotProtection(not_null<QWidget*> window, bool enabled) {
	const auto handle = window->internalWinId();
	if (!handle) {
		return;
	}
	const auto hwnd = reinterpret_cast<HWND>(handle);
	if (!enabled) {
		SetWindowDisplayAffinity(hwnd, WDA_NONE);
	} else if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
		SetWindowDisplayAffinity(hwnd, WDA_MONITOR);
	}
}

void SetWindowPriority(not_null<QWidget*> window, uint32 priority) {
	const auto hwnd = reinterpret_cast<HWND>(window->winId());
	Assert(hwnd != nullptr);

	SetWindowLongPtr(hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(priority));
}

uint64 ActivationWindowId(not_null<QWidget*> window) {
	return WindowIdFromHWND(reinterpret_cast<HWND>(window->winId()));
}

void ActivateOtherProcess(uint64 processId, uint64 windowId) {
	auto request = FindToActivateRequest{
		.processId = processId,
		.windowId = windowId,
	};
	::EnumWindows((WNDENUMPROC)FindToActivate, (LPARAM)&request);
	if (const auto hwnd = request.result) {
		::SetForegroundWindow(hwnd);
		::SetFocus(hwnd);
	}
}

bool WaitForProcessExit(uint64 processId, crl::time timeout) {
	const auto process = ::OpenProcess(
		SYNCHRONIZE,
		FALSE,
		DWORD(processId));
	if (!process) {
		return (::GetLastError() == ERROR_INVALID_PARAMETER);
	}
	const auto guard = gsl::finally([&] { ::CloseHandle(process); });
	return (::WaitForSingleObject(process, DWORD(timeout)) == WAIT_OBJECT_0);
}

// TGMusic 1.0.0: the move from TG Check, by the same rules as the installer
// (TgCheck.Setup/Installer.cs, MigrateOldInstall). Started from a folder
// "TG Check" or as TgCheck.exe, the app copies itself to
// %LOCALAPPDATA%\Programs\TGMusic\TGMusic.exe, moves its login (tdata) there
// unless TGMusic has its own login already, and starts from there; the new
// process (-tgcmigrated "pid|old folder|moved tdata") waits for the old one
// to exit and then replaces the shortcuts and the "Apps" entry and removes
// the old files. Any failure before the start: everything stays, the app
// runs from the old place, the login is never lost.
namespace {

QStringList MigrationLog;

void MigrationNote(const QString &text) {
	MigrationLog.push_back(text);
}

[[nodiscard]] QString EnvFolder(const wchar_t *name) {
	WCHAR buffer[MAX_PATH * 4] = { 0 };
	const auto length = GetEnvironmentVariable(
		name,
		buffer,
		DWORD(std::size(buffer)));
	if (!length || length >= std::size(buffer)) {
		return QString();
	}
	return QDir::fromNativeSeparators(QString::fromWCharArray(buffer));
}

[[nodiscard]] QString NewInstallDir() {
	const auto local = EnvFolder(L"LOCALAPPDATA");
	return local.isEmpty() ? QString() : (local + u"/Programs/TGMusic/"_q);
}

[[nodiscard]] QString OldInstallDir() {
	const auto local = EnvFolder(L"LOCALAPPDATA");
	return local.isEmpty() ? QString() : (local + u"/Programs/TG Check/"_q);
}

[[nodiscard]] QString OldRoamingDir() {
	const auto roaming = EnvFolder(L"APPDATA");
	return roaming.isEmpty() ? QString() : (roaming + u"/TG Check/"_q);
}

[[nodiscard]] bool SamePath(const QString &a, const QString &b) {
	const auto clean = [](const QString &path) {
		return QDir::cleanPath(QDir::fromNativeSeparators(path)).toLower();
	};
	return clean(a) == clean(b);
}

[[nodiscard]] bool HasLogin(const QString &tdata) {
	return QFileInfo::exists(tdata + u"/key_datas"_q);
}

[[nodiscard]] QString ProcessPath(DWORD pid) {
	const auto process = OpenProcess(
		PROCESS_QUERY_LIMITED_INFORMATION,
		FALSE,
		pid);
	if (!process) {
		return QString();
	}
	WCHAR buffer[MAX_PATH * 4] = { 0 };
	auto size = DWORD(std::size(buffer));
	const auto ok = QueryFullProcessImageName(process, 0, buffer, &size);
	CloseHandle(process);
	return ok ? QString::fromWCharArray(buffer, int(size)) : QString();
}

// Another copy of the old app (or TGMusic from the new folder) is running:
// its files are busy, nothing is moved now.
[[nodiscard]] bool OtherInstanceRunning(const QStringList &paths) {
	const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE) {
		return true;
	}
	const auto self = GetCurrentProcessId();
	auto entry = PROCESSENTRY32W();
	entry.dwSize = sizeof(entry);
	auto result = false;
	for (auto ok = Process32FirstW(snapshot, &entry)
		; ok && !result
		; ok = Process32NextW(snapshot, &entry)) {
		if (entry.th32ProcessID == self) {
			continue;
		}
		const auto name = QString::fromWCharArray(entry.szExeFile).toLower();
		if (name != u"tgcheck.exe"_q && name != u"tgmusic.exe"_q) {
			continue;
		}
		const auto path = ProcessPath(entry.th32ProcessID);
		for (const auto &check : paths) {
			if (!path.isEmpty() && SamePath(path, check)) {
				result = true;
			}
		}
	}
	CloseHandle(snapshot);
	return result;
}

[[nodiscard]] bool RemoveTree(const QString &path) {
	return QDir(path).removeRecursively();
}

// As MoveTree of the installer: one rename on the same disk, else a copy,
// checked file by file (the size), and only then the source goes. Here the
// source of a copy stays until the old process exits (the new one removes
// it), so a failed start can always go back.
[[nodiscard]] bool MoveTree(
		QString source,
		QString target,
		bool *renamed) {
	source = QDir::cleanPath(source);
	target = QDir::cleanPath(target);
	*renamed = false;
	const auto targetExisted = QFileInfo::exists(target);
	if (!targetExisted
		&& QStorageInfo(source).rootPath() == QStorageInfo(
			QFileInfo(target).absolutePath()).rootPath()) {
		if (MoveFileEx(
				QDir::toNativeSeparators(source).toStdWString().c_str(),
				QDir::toNativeSeparators(target).toStdWString().c_str(),
				0)) {
			*renamed = true;
			return true;
		}
		MigrationNote(u"rename of %1 failed: %2, copying"_q
			.arg(source)
			.arg(GetLastError()));
	}
	auto files = QStringList();
	auto it = QDirIterator(
		source,
		QDir::Files | QDir::Hidden | QDir::System,
		QDirIterator::Subdirectories);
	while (it.hasNext()) {
		files.push_back(it.next());
	}
	const auto fail = [&](const QString &why) {
		MigrationNote(u"copy of %1 failed: %2"_q.arg(source, why));
		if (!targetExisted) {
			RemoveTree(target);
		}
		return false;
	};
	for (const auto &file : files) {
		const auto copy = target + file.mid(source.size());
		QDir().mkpath(QFileInfo(copy).absolutePath());
		QFile::remove(copy);
		if (!QFile::copy(file, copy)) {
			return fail(file);
		}
	}
	for (const auto &file : files) {
		const auto copy = QFileInfo(target + file.mid(source.size()));
		if (!copy.exists() || copy.size() != QFileInfo(file).size()) {
			return fail(u"the copy differs: "_q + file);
		}
	}
	return true;
}

[[nodiscard]] bool StartProcess(
		const QString &exe,
		const QString &folder,
		const QStringList &arguments) {
	const auto quote = [](const QString &value) {
		auto result = QString(value);
		result.replace(QChar('"'), u"\"\""_q);
		return QChar('"') + result + QChar('"');
	};
	auto line = quote(QDir::toNativeSeparators(exe));
	for (const auto &argument : arguments) {
		line += QChar(' ') + quote(argument);
	}
	auto command = line.toStdWString();
	auto startup = STARTUPINFOW();
	startup.cb = sizeof(startup);
	auto info = PROCESS_INFORMATION();
	const auto ok = CreateProcessW(
		nullptr,
		command.data(),
		nullptr,
		nullptr,
		FALSE,
		0,
		nullptr,
		QDir::toNativeSeparators(folder).toStdWString().c_str(),
		&startup,
		&info);
	if (!ok) {
		MigrationNote(u"start of %1 failed: %2"_q.arg(exe).arg(GetLastError()));
		return false;
	}
	CloseHandle(info.hThread);
	CloseHandle(info.hProcess);
	return true;
}

[[nodiscard]] QString ShortcutTarget(IShellLink *link) {
	WCHAR buffer[MAX_PATH * 4] = { 0 };
	if (!SUCCEEDED(link->GetPath(buffer, int(std::size(buffer)), nullptr, 0))) {
		return QString();
	}
	return QString::fromWCharArray(buffer);
}

void PointShortcut(
		IShellLink *link,
		const QString &exe,
		const QString &folder) {
	const auto native = QDir::toNativeSeparators(exe).toStdWString();
	link->SetPath(native.c_str());
	link->SetWorkingDirectory(
		QDir::toNativeSeparators(QDir::cleanPath(folder)).toStdWString().c_str());
	link->SetIconLocation(native.c_str(), 0);
}

void CreateShortcut(const QString &path, const QString &exe, const QString &folder) {
	const auto link = base::WinRT::TryCreateInstance<IShellLink>(
		CLSID_ShellLink);
	if (!link) {
		return;
	}
	PointShortcut(link.get(), exe, folder);
	link->SetDescription(L"Telegram-клиент TGMusic");
	if (const auto file = link.try_as<IPersistFile>()) {
		const auto ok = file->Save(
			QDir::toNativeSeparators(path).toStdWString().c_str(),
			TRUE);
		LOG(("TGMusic migration: shortcut %1 %2"
			).arg(path
			).arg(SUCCEEDED(ok) ? "created" : "failed"));
	}
}

// The pinned shortcuts of the taskbar and the startup ones that lead to the
// old exe lead to the new one (the pin and the autostart stay).
void RetargetShortcuts(
		const QString &folder,
		const QString &oldExe,
		const QString &exe,
		const QString &exeFolder) {
	const auto list = QDir(folder).entryInfoList(
		{ u"*.lnk"_q },
		QDir::Files | QDir::Hidden);
	for (const auto &entry : list) {
		const auto link = base::WinRT::TryCreateInstance<IShellLink>(
			CLSID_ShellLink);
		const auto file = link
			? link.try_as<IPersistFile>()
			: winrt::com_ptr<IPersistFile>();
		if (!file) {
			continue;
		}
		const auto path = QDir::toNativeSeparators(
			entry.absoluteFilePath()).toStdWString();
		if (!SUCCEEDED(file->Load(path.c_str(), STGM_READWRITE))
			|| !SamePath(ShortcutTarget(link.get()), oldExe)) {
			continue;
		}
		PointShortcut(link.get(), exe, exeFolder);
		if (const auto store = link.try_as<IPropertyStore>()) {
			auto value = PROPVARIANT();
			if (SUCCEEDED(InitPropVariantFromString(
					AppUserModelId::Id().c_str(),
					&value))) {
				store->SetValue(AppUserModelId::Key(), value);
				PropVariantClear(&value);
				store->Commit();
			}
		}
		const auto ok = file->Save(path.c_str(), TRUE);
		LOG(("TGMusic migration: shortcut %1 retargeted: %2"
			).arg(entry.absoluteFilePath()
			).arg(SUCCEEDED(ok) ? "ok" : "failed"));
	}
}

[[nodiscard]] QString KnownFolder(const GUID &id) {
	PWSTR path = nullptr;
	if (!SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) {
		return QString();
	}
	const auto result = QDir::fromNativeSeparators(QString::fromWCharArray(path));
	CoTaskMemFree(path);
	return result;
}

void SetRegistryString(HKEY key, const wchar_t *name, const QString &value) {
	const auto data = value.toStdWString();
	RegSetValueEx(
		key,
		name,
		0,
		REG_SZ,
		reinterpret_cast<const BYTE*>(data.c_str()),
		DWORD((data.size() + 1) * sizeof(wchar_t)));
}

void SetRegistryNumber(HKEY key, const wchar_t *name, DWORD value) {
	RegSetValueEx(
		key,
		name,
		0,
		REG_DWORD,
		reinterpret_cast<const BYTE*>(&value),
		sizeof(value));
}

constexpr auto kUninstallKey
	= L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TGMusic";
constexpr auto kOldUninstallKey
	= L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TGCheck";

// The entry of "Apps" as the installer writes it; only with its uninstaller
// ("Uninstall TGMusic.exe" is the installer itself, the app can't make it):
// without one the entry is left to the installer.
void WriteUninstallEntry(const QString &dir, const QString &exe) {
	const auto uninstaller = dir + u"Uninstall TGMusic.exe"_q;
	if (!QFileInfo::exists(uninstaller)) {
		LOG(("TGMusic migration: no uninstaller, no Apps entry"));
		return;
	}
	HKEY key = nullptr;
	if (RegCreateKeyEx(
			HKEY_CURRENT_USER,
			kUninstallKey,
			0,
			nullptr,
			0,
			KEY_WRITE,
			nullptr,
			&key,
			nullptr) != ERROR_SUCCESS) {
		return;
	}
	const auto native = [](const QString &path) {
		return QDir::toNativeSeparators(path);
	};
	SetRegistryString(key, L"DisplayName", u"TGMusic"_q);
	SetRegistryString(
		key,
		L"DisplayVersion",
		QString::fromLatin1(TGC_DESKTOP_VERSION));
	SetRegistryString(key, L"Publisher", u"TGMusic"_q);
	SetRegistryString(key, L"DisplayIcon", native(exe) + u",0"_q);
	SetRegistryString(
		key,
		L"InstallLocation",
		native(QDir::cleanPath(dir)));
	SetRegistryString(
		key,
		L"UninstallString",
		u"\"%1\" /uninstall"_q.arg(native(uninstaller)));
	SetRegistryString(
		key,
		L"URLInfoAbout",
		u"https://github.com/olegabdhse/TGMusic"_q);
	SetRegistryString(
		key,
		L"InstallDate",
		QDate::currentDate().toString(u"yyyyMMdd"_q));
	SetRegistryNumber(key, L"NoModify", 1);
	SetRegistryNumber(key, L"NoRepair", 1);
	SetRegistryNumber(
		key,
		L"EstimatedSize",
		DWORD(QFileInfo(exe).size() / 1024));
	RegCloseKey(key);
	LOG(("TGMusic migration: Apps entry written"));
}

// The folder of the old version goes whole when its tdata is moved (or
// there is none), else all but tdata. Only the known folders of TG Check:
// in any other folder only the old exe (it may be a user's folder).
void DeleteOldFolder(const QString &dir, const QString &moved, bool known) {
	if (dir.isEmpty() || !QFileInfo::exists(dir)) {
		return;
	}
	const auto data = dir + u"tdata"_q;
	const auto dataGone = !QFileInfo::exists(data)
		|| (!moved.isEmpty() && SamePath(data, moved));
	if (!known) {
		for (const auto &name : {
				u"TgCheck.exe"_q,
				u"TgCheck.exe.old"_q,
				u"Uninstall TG Check.exe"_q }) {
			QFile::remove(dir + name);
		}
		if (dataGone && QFileInfo::exists(data)) {
			RemoveTree(data);
		}
		LOG(("TGMusic migration: the old exe removed from %1").arg(dir));
		return;
	}
	if (dataGone) {
		const auto ok = RemoveTree(dir);
		LOG(("TGMusic migration: %1 removed: %2").arg(dir).arg(Logs::b(ok)));
		return;
	}
	const auto entries = QDir(dir).entryInfoList(
		QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
	for (const auto &entry : entries) {
		if (entry.fileName().compare(u"tdata"_q, Qt::CaseInsensitive) == 0) {
			continue;
		} else if (entry.isDir()) {
			RemoveTree(entry.absoluteFilePath());
		} else {
			QFile::remove(entry.absoluteFilePath());
		}
	}
	LOG(("TGMusic migration: %1 cleaned, its tdata kept").arg(dir));
}

void FinishMigration(DWORD pid, QString oldDir, QString moved) {
	if (const auto process = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
		WaitForSingleObject(process, 30000);
		CloseHandle(process);
	}
	Sleep(500); // The files of a closed process are let go a bit later.
	const auto coInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	const auto newDir = NewInstallDir();
	const auto exe = newDir + u"TGMusic.exe"_q;
	const auto oldExe = oldDir + u"TgCheck.exe"_q;
	const auto known = SamePath(oldDir, OldInstallDir());

	// The other files of the old folder (settings, cache): to the new one,
	// when there are none such there.
	if (known && QFileInfo::exists(oldDir)) {
		const auto entries = QDir(oldDir).entryInfoList(
			QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
		for (const auto &entry : entries) {
			const auto name = entry.fileName();
			if (name.compare(u"tdata"_q, Qt::CaseInsensitive) == 0
				|| name.endsWith(u".exe"_q, Qt::CaseInsensitive)
				|| name.endsWith(u".new"_q, Qt::CaseInsensitive)
				|| QFileInfo::exists(newDir + name)) {
				continue;
			}
			MoveFileEx(
				QDir::toNativeSeparators(entry.absoluteFilePath()).toStdWString().c_str(),
				QDir::toNativeSeparators(newDir + name).toStdWString().c_str(),
				MOVEFILE_COPY_ALLOWED);
		}
	}

	// Shortcuts: "TG Check.lnk" goes, "TGMusic.lnk" comes (on the desktop
	// when the old one was there).
	const auto programs = KnownFolder(FOLDERID_Programs);
	const auto desktop = KnownFolder(FOLDERID_Desktop);
	const auto startup = KnownFolder(FOLDERID_Startup);
	const auto roaming = EnvFolder(L"APPDATA");
	auto hadDesktop = false;
	if (!desktop.isEmpty()) {
		const auto old = desktop + u"/TG Check.lnk"_q;
		hadDesktop = QFileInfo::exists(old);
		QFile::remove(old);
	}
	if (!programs.isEmpty()) {
		QFile::remove(programs + u"/TG Check.lnk"_q);
		CreateShortcut(programs + u"/TGMusic.lnk"_q, exe, newDir);
	}
	if (hadDesktop) {
		CreateShortcut(desktop + u"/TGMusic.lnk"_q, exe, newDir);
	}
	if (!roaming.isEmpty()) {
		RetargetShortcuts(
			roaming
				+ u"/Microsoft/Internet Explorer/Quick Launch/User Pinned/TaskBar"_q,
			oldExe,
			exe,
			newDir);
	}
	if (!startup.isEmpty()) {
		RetargetShortcuts(startup, oldExe, exe, newDir);
	}

	// "Apps": the entry of TG Check goes, the one of TGMusic comes.
	RegDeleteTree(HKEY_CURRENT_USER, kOldUninstallKey);
	WriteUninstallEntry(newDir, exe);

	DeleteOldFolder(oldDir, moved, known);
	if (!SamePath(oldDir, OldRoamingDir())) {
		DeleteOldFolder(OldRoamingDir(), moved, true);
	}
	if (SUCCEEDED(coInit)) {
		CoUninitialize();
	}
	LOG(("TGMusic migration: finished"));
}

} // namespace

bool MigrateFromTgCheck(const QStringList &arguments) {
	const auto exeDir = cExeDir();
	const auto exeName = cExeName();
	const auto newDir = NewInstallDir();
	if (exeDir.isEmpty() || exeName.isEmpty() || newDir.isEmpty()) {
		return false;
	}
	const auto folderName = QDir(exeDir).dirName();
	const auto oldOne = (exeName.compare(u"TgCheck.exe"_q, Qt::CaseInsensitive) == 0)
		|| (folderName.compare(u"TG Check"_q, Qt::CaseInsensitive) == 0);
	const auto inPlace = SamePath(exeDir, newDir);
	if (!oldOne
		|| (inPlace
			&& exeName.compare(u"TgCheck.exe"_q, Qt::CaseInsensitive) != 0)) {
		// An early TGMusic was put as TgCheck.exe into the TGMusic folder:
		// renamed the same way (its tdata is in place already).
		return false;
	}
	for (const auto &argument : arguments) {
		if (argument == u"-workdir"_q
			|| argument == u"-cleanup"_q
			|| argument == u"-fixprevious"_q
			|| argument == u"-tgcmigrated"_q) {
			MigrationNote(u"skipped: %1"_q.arg(argument));
			return false;
		}
	}
	const auto self = exeDir + exeName;
	const auto exe = newDir + u"TGMusic.exe"_q;
	if (OtherInstanceRunning({ self, exe })) {
		MigrationNote(u"skipped: another copy is running"_q);
		return false;
	}
	const auto createdDir = !QFileInfo::exists(newDir);
	if (!QDir().mkpath(newDir)) {
		MigrationNote(u"skipped: can't make %1"_q.arg(newDir));
		return false;
	}
	const auto undoDir = [&] {
		if (createdDir) {
			QDir().rmdir(newDir);
		}
	};

	// The exe: a TGMusic already there stays (it updates itself).
	auto copiedExe = false;
	if (!QFileInfo::exists(exe)) {
		const auto temp = exe + u".new"_q;
		QFile::remove(temp);
		if (!QFile::copy(self, temp)
			|| QFileInfo(temp).size() != QFileInfo(self).size()
			|| !QFile::rename(temp, exe)) {
			QFile::remove(temp);
			MigrationNote(u"failed: the exe was not copied"_q);
			undoDir();
			return false;
		}
		copiedExe = true;
	}
	const auto undoExe = [&] {
		if (copiedExe) {
			QFile::remove(exe);
		}
		undoDir();
	};

	// The login: from the old folder, else %APPDATA%\TG Check (the one
	// with a login first); never over a login of TGMusic.
	const auto newData = newDir + u"tdata"_q;
	auto candidates = QStringList();
	for (const auto &dir : { exeDir, OldInstallDir(), OldRoamingDir() }) {
		const auto data = dir + u"tdata"_q;
		if (!dir.isEmpty()
			&& QFileInfo(data).isDir()
			&& !ranges::any_of(candidates, [&](const QString &c) {
				return SamePath(c, data);
			})) {
			candidates.push_back(data);
		}
	}
	const auto withLogin = ranges::find_if(candidates, HasLogin);
	const auto source = (withLogin != candidates.end())
		? *withLogin
		: candidates.isEmpty()
		? QString()
		: candidates.front();
	auto moved = QString();
	auto renamed = false;
	const auto newDataExisted = QFileInfo::exists(newData);
	if (!source.isEmpty() && !SamePath(source, newData)) {
		if (newDataExisted && HasLogin(newData)) {
			MigrationNote(u"TGMusic has its own login: %1 stays"_q.arg(source));
		} else if (!MoveTree(source, newData, &renamed)) {
			undoExe();
			return false;
		} else {
			moved = source;
		}
	}

	auto args = QStringList();
	for (auto i = 1; i < arguments.size(); ++i) {
		args.push_back(arguments[i]);
	}
	args.push_back(u"-tgcmigrated"_q);
	args.push_back(u"%1|%2|%3"_q
		.arg(GetCurrentProcessId())
		.arg(exeDir, moved));
	if (StartProcess(exe, newDir, args)) {
		return true;
	}
	// Not started: all back, the app runs from the old place.
	if (!moved.isEmpty() && renamed) {
		if (!MoveFileEx(
				QDir::toNativeSeparators(newData).toStdWString().c_str(),
				QDir::toNativeSeparators(moved).toStdWString().c_str(),
				0)) {
			// Can't go back: the login is safe in the new folder, the
			// app runs with it from there.
			MigrationNote(u"the login stays in %1"_q.arg(newData));
			cForceWorkingDir(newDir);
			return false;
		}
	} else if (!moved.isEmpty() && !newDataExisted) {
		// A copy: the source is untouched, the copy goes.
		RemoveTree(newData);
	}
	undoExe();
	return false;
}

void FinishTgCheckMigration(const QStringList &arguments) {
	if (!MigrationLog.isEmpty()) {
		for (const auto &line : base::take(MigrationLog)) {
			LOG(("TGMusic migration: %1").arg(line));
		}
	}
	const auto i = arguments.indexOf(u"-tgcmigrated"_q);
	if (i < 0 || i + 1 >= arguments.size()) {
		return;
	}
	const auto parts = arguments[i + 1].split(QChar('|'));
	if (parts.size() != 3 || parts[1].isEmpty()) {
		return;
	}
	const auto pid = DWORD(parts[0].toULong());
	const auto oldDir = parts[1];
	const auto moved = parts[2];
	LOG(("TGMusic migration: from %1 (pid %2), tdata moved from %3"
		).arg(oldDir
		).arg(pid
		).arg(moved.isEmpty() ? u"-"_q : moved));
	std::thread([=] {
		FinishMigration(pid, oldDir, moved);
	}).detach();
}

} // namespace Platform

namespace {
	void _psLogError(const char *str, LSTATUS code) {
		LPWSTR errorTextFormatted = nullptr;
		auto formatFlags = FORMAT_MESSAGE_FROM_SYSTEM
			| FORMAT_MESSAGE_ALLOCATE_BUFFER
			| FORMAT_MESSAGE_IGNORE_INSERTS;
		FormatMessage(
			formatFlags,
			NULL,
			code,
			MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
			(LPTSTR)&errorTextFormatted,
			0,
			0);
		auto errorText = errorTextFormatted
			? errorTextFormatted
			: L"(Unknown error)";
		LOG((str).arg(code).arg(QString::fromStdWString(errorText)));
		LocalFree(errorTextFormatted);
	}

	bool _psOpenRegKey(LPCWSTR key, PHKEY rkey) {
		DEBUG_LOG(("App Info: opening reg key %1...").arg(QString::fromStdWString(key)));
		LSTATUS status = RegOpenKeyEx(HKEY_CURRENT_USER, key, 0, KEY_QUERY_VALUE | KEY_WRITE, rkey);
		if (status != ERROR_SUCCESS) {
			if (status == ERROR_FILE_NOT_FOUND) {
				status = RegCreateKeyEx(HKEY_CURRENT_USER, key, 0, 0, REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_WRITE, 0, rkey, 0);
				if (status != ERROR_SUCCESS) {
					QString msg = u"App Error: could not create '%1' registry key, error %2"_q.arg(QString::fromStdWString(key)).arg(u"%1: %2"_q);
					_psLogError(msg.toUtf8().constData(), status);
					return false;
				}
			} else {
				QString msg = u"App Error: could not open '%1' registry key, error %2"_q.arg(QString::fromStdWString(key)).arg(u"%1: %2"_q);
				_psLogError(msg.toUtf8().constData(), status);
				return false;
			}
		}
		return true;
	}

	bool _psSetKeyValue(HKEY rkey, LPCWSTR value, QString v) {
		static const int bufSize = 4096;
		DWORD defaultType, defaultSize = bufSize * 2;
		WCHAR defaultStr[bufSize] = { 0 };
		if (RegQueryValueEx(rkey, value, 0, &defaultType, (BYTE*)defaultStr, &defaultSize) != ERROR_SUCCESS || defaultType != REG_SZ || defaultSize != (v.size() + 1) * 2 || QString::fromStdWString(defaultStr) != v) {
			WCHAR tmp[bufSize] = { 0 };
			if (!v.isEmpty()) StringCbPrintf(tmp, bufSize, v.replace(QChar('%'), u"%%"_q).toStdWString().c_str());
			LSTATUS status = RegSetValueEx(rkey, value, 0, REG_SZ, (BYTE*)tmp, (wcslen(tmp) + 1) * sizeof(WCHAR));
			if (status != ERROR_SUCCESS) {
				QString msg = u"App Error: could not set %1, error %2"_q.arg(value ? ('\'' + QString::fromStdWString(value) + '\'') : u"(Default)"_q).arg("%1: %2");
				_psLogError(msg.toUtf8().constData(), status);
				return false;
			}
		}
		return true;
	}
}

namespace Platform {

PermissionStatus GetPermissionStatus(PermissionType type) {
	if (type == PermissionType::Microphone) {
		PermissionStatus result = PermissionStatus::Granted;
		HKEY hKey;
		LSTATUS res = RegOpenKeyEx(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone", 0, KEY_QUERY_VALUE, &hKey);
		if (res == ERROR_SUCCESS) {
			wchar_t buf[20];
			DWORD length = sizeof(buf);
			res = RegQueryValueEx(hKey, L"Value", NULL, NULL, (LPBYTE)buf, &length);
			if (res == ERROR_SUCCESS) {
				if (wcscmp(buf, L"Deny") == 0) {
					result = PermissionStatus::Denied;
				}
			}
			RegCloseKey(hKey);
		}
		return result;
	}
	return PermissionStatus::Granted;
}

void RequestPermission(PermissionType type, Fn<void(PermissionStatus)> resultCallback) {
	resultCallback(PermissionStatus::Granted);
}

void OpenSystemSettingsForPermission(PermissionType type) {
	if (type == PermissionType::Microphone) {
		crl::on_main([] {
			ShellExecute(
				nullptr,
				L"open",
				L"ms-settings:privacy-microphone",
				nullptr,
				nullptr,
				SW_SHOWDEFAULT);
		});
	}
}

bool OpenSystemSettings(SystemSettingsType type) {
	if (type == SystemSettingsType::Audio) {
		crl::on_main([] {
			WinExec("control.exe mmsys.cpl", SW_SHOW);
			//QDesktopServices::openUrl(QUrl("ms-settings:sound"));
		});
	}
	return true;
}

void NewVersionLaunched(int oldVersion) {
	if (oldVersion <= 4009009) {
		AppUserModelId::CheckPinned();
	}
	if (oldVersion > 0 && oldVersion < 2008012) {
		// Reset icons cache, because we've changed the application icon.
		if (Dlls::SHChangeNotify) {
			Dlls::SHChangeNotify(
				SHCNE_ASSOCCHANGED,
				SHCNF_IDLIST,
				nullptr,
				nullptr);
		}
	}
}

QImage DefaultApplicationIcon() {
	return Window::Logo();
}

QString LocalizedCurrencyName(
		const QString &currency,
		const QString &languageId) {
	// Windows 10 1903+ ships ICU as icu.dll and 1703+ as icuuc.dll, both
	// exporting the unversioned C API. ucurr_getName() reports
	// U_USING_DEFAULT_WARNING both when it has no name and answers the ISO
	// code itself, and when it fell back to the default (system) locale,
	// which here would mean a name in the wrong language.
	using GetName = const char16_t*(*)(
		const char16_t *currency,
		const char *locale,
		int nameStyle,
		int8_t *isChoiceFormat,
		int32_t *length,
		int *errorCode);
	static const auto method = [] {
		auto result = GetName();
		for (const auto name : { L"icu.dll", L"icuuc.dll" }) {
			const auto library = base::Platform::SafeLoadLibrary(name);
			if (base::Platform::LoadMethod(library, "ucurr_getName", result)) {
				break;
			}
		}
		return result;
	}();
	if (!method) {
		return QString();
	}
	constexpr auto kLongName = 1;
	constexpr auto kUsingDefaultWarning = -127;
	const auto code = currency.toUpper();
	const auto locale = languageId.toUtf8();
	auto choice = int8_t();
	auto length = int32_t();
	auto error = 0;
	const auto name = method(
		reinterpret_cast<const char16_t*>(code.utf16()),
		locale.constData(),
		kLongName,
		&choice,
		&length,
		&error);
	return (!name || error > 0 || error == kUsingDefaultWarning || length <= 0)
		? QString()
		: QString(reinterpret_cast<const QChar*>(name), length);
}

CoreCounts CountCores() {
	using Info = SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX;
	auto size = DWORD();
	if (GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size)
		|| GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
		return {};
	}
	auto buffer = std::vector<std::byte>(size);
	if (!GetLogicalProcessorInformationEx(
			RelationProcessorCore,
			reinterpret_cast<Info*>(buffer.data()),
			&size)) {
		return {};
	}
	auto fastest = -1;
	auto result = CoreCounts();
	for (auto offset = DWORD(); offset < size;) {
		const auto info = reinterpret_cast<const Info*>(
			buffer.data() + offset);
		if (!info->Size || info->Size > size - offset) {
			break;
		} else if (info->Relationship == RelationProcessorCore) {
			const auto efficiency = int(info->Processor.EfficiencyClass);
			++result.physical;
			if (efficiency > fastest) {
				fastest = efficiency;
				result.performance = 1;
			} else if (efficiency == fastest) {
				++result.performance;
			}
		}
		offset += info->Size;
	}
	return result;
}

std::vector<QString> KeyboardLanguages() {
	auto result = std::vector<QString>();
	const auto add = [&](HKL layout) {
		WCHAR name[LOCALE_NAME_MAX_LENGTH] = { 0 };
		const auto length = LCIDToLocaleName(
			MAKELCID(LOWORD(layout), SORT_DEFAULT),
			name,
			LOCALE_NAME_MAX_LENGTH,
			0);
		if (length > 1) {
			result.push_back(QString::fromWCharArray(name, length - 1));
		}
	};
	add(GetKeyboardLayout(0));
	const auto count = GetKeyboardLayoutList(0, nullptr);
	if (count > 0) {
		auto list = std::vector<HKL>(count);
		list.resize(GetKeyboardLayoutList(count, list.data()));
		for (const auto layout : list) {
			add(layout);
		}
	}
	return result;
}

void LaunchMaps(const Data::LocationPoint &point, Fn<void()> fail) {
	const auto aar = base::WinRT::TryCreateInstance<
		IApplicationAssociationRegistration
	>(CLSID_ApplicationAssociationRegistration);
	if (!aar) {
		fail();
		return;
	}

	auto handler = base::CoTaskMemString();
	const auto result = aar->QueryCurrentDefault(
		L"geo",
		AT_URLPROTOCOL,
		AL_EFFECTIVE,
		handler.put());
	if (FAILED(result)
		|| !handler
		|| !handler.data()
		|| std::wstring(handler.data()) == L"geo") {
		fail();
		return;
	}

	const auto url = u"geo:%1,%2"_q;
	if (!QDesktopServices::openUrl(
		url.arg(point.latAsString(), point.lonAsString()))) {
		fail();
	}
}

} // namespace Platform

void psSendToMenu(bool send, bool silent) {
	ManageAppLink(
		send,
		silent,
		FOLDERID_SendTo,
		L"--",
		L"Telegram send to link.\n"
		"You can disable send to menu item in Telegram settings.");
}

// Stubs while we still support Windows 7.
extern "C" {

STDAPI GetDpiForMonitor(
		_In_ HMONITOR hmonitor,
		_In_ MONITOR_DPI_TYPE dpiType,
		_Out_ UINT *dpiX,
		_Out_ UINT *dpiY) {
	return Dlls::GetDpiForMonitor
		? Dlls::GetDpiForMonitor(hmonitor, dpiType, dpiX, dpiY)
		: E_FAIL;
}

STDAPI GetScaleFactorForMonitor(
		_In_ HMONITOR hMon,
		_Out_ DEVICE_SCALE_FACTOR *pScale) {
	return Dlls::GetScaleFactorForMonitor
		? Dlls::GetScaleFactorForMonitor(hMon, pScale)
		: E_FAIL;
}

} // extern "C"
