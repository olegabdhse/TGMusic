using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using Microsoft.Win32;

namespace TgCheck.Setup;

/// <summary>Последний релиз на GitHub: версия, описание (Markdown), адреса программы и её контрольной суммы.</summary>
internal sealed class Release
{
    public Release(string version, string notes, string exeUrl, long exeSize, string? hashUrl)
    {
        Version = version;
        Notes = notes;
        ExeUrl = exeUrl;
        ExeSize = exeSize;
        HashUrl = hashUrl;
    }

    public string Version { get; }
    public string Notes { get; }
    public string ExeUrl { get; }
    public long ExeSize { get; }
    public string? HashUrl { get; }
}

/// <summary>
/// Установка TGMusic (клиент на основе Telegram Desktop) в папку пользователя без прав администратора: exe, ярлыки,
/// запись в «Приложения» Windows. Старая TG Check заменяется: вход (tdata) переносится, её ярлыки, запись
/// в «Приложениях» и папка удаляются. Дальше программа обновляется сама — патчами из релизов.
/// </summary>
internal static class Installer
{
    public const string AppName = "TGMusic";
    private const string Repo = "olegabdhse/TGMusic";
    private const string ExeName = "TGMusic.exe";
    private const string HashName = "TGMusic.exe.sha256";
    private const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\TGMusic";

    // Старая TG Check: Programs\TG Check\TgCheck.exe, вход рядом (tdata) или в %APPDATA%\TG Check.
    private const string OldName = "TG Check";
    private const string OldExeName = "TgCheck.exe";
    private const string OldUninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\TGCheck";

    private static Release? _latest;

    /// <summary>Последний релиз (один запрос на запуск установщика). null — нет сети или GitHub не ответил.</summary>
    public static Release? Latest()
    {
        if (_latest is not null) return _latest;
        try
        {
            ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
            var request = (HttpWebRequest)WebRequest.Create($"https://api.github.com/repos/{Repo}/releases/latest");
            request.UserAgent = "TGMusic-Setup";
            request.Accept = "application/vnd.github+json";
            request.Timeout = 10000;
            using var response = request.GetResponse();
            using var reader = new StreamReader(response.GetResponseStream()!, Encoding.UTF8);
            var json = new JavaScriptSerializer { MaxJsonLength = int.MaxValue }.Deserialize<Dictionary<string, object>>(reader.ReadToEnd());
            var tag = (json["tag_name"] as string ?? "").TrimStart('v', 'V');
            var notes = json.TryGetValue("body", out var body) ? body as string ?? "" : "";
            string? exeUrl = null, hashUrl = null;
            long exeSize = 0;
            // JavaScriptSerializer gives the arrays as ArrayList (not object[]).
            if (json.TryGetValue("assets", out var assetsValue) && assetsValue is System.Collections.IEnumerable assets)
            {
                foreach (var asset in assets.OfType<Dictionary<string, object>>())
                {
                    var name = asset["name"] as string;
                    // Файл — через API: обычные ссылки GitHub на файлы релизов
                    // (github.com/.../releases/download) временами отвечают 504, API работает.
                    var url = asset["url"] as string ?? asset["browser_download_url"] as string;
                    if (string.Equals(name, ExeName, StringComparison.OrdinalIgnoreCase))
                    {
                        exeUrl = url;
                        exeSize = Convert.ToInt64(asset["size"]);
                    }
                    else if (string.Equals(name, HashName, StringComparison.OrdinalIgnoreCase))
                    {
                        hashUrl = url;
                    }
                }
            }
            if (exeUrl is null) return null;
            return _latest = new Release(tag, notes, exeUrl, exeSize, hashUrl);
        }
        catch { return null; }
    }

    private static string LocalAppData => Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
    private static string RoamingAppData => Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);

    public static string InstallDir { get; } = Path.Combine(LocalAppData, "Programs", AppName);
    public static string InstalledExe => Path.Combine(InstallDir, ExeName);
    private static string UninstallerPath => Path.Combine(InstallDir, "Uninstall TGMusic.exe");
    private static string StartMenuShortcut => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.Programs), AppName + ".lnk");
    private static string DesktopShortcut => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), AppName + ".lnk");

    private static string OldInstallDir { get; } = Path.Combine(LocalAppData, "Programs", OldName);
    private static string OldInstalledExe => Path.Combine(OldInstallDir, OldExeName);
    private static string OldUninstallerPath => Path.Combine(OldInstallDir, "Uninstall TG Check.exe");
    private static string OldRoamingDir => Path.Combine(RoamingAppData, OldName);
    private static string OldStartMenuShortcut => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.Programs), OldName + ".lnk");
    private static string OldDesktopShortcut => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), OldName + ".lnk");
    // Закреплённые на панели задач ярлыки и автозапуск: если ведут на старый exe — перенаправляются на новый.
    private static string[] PinnedAndStartupDirs =>
    [
        Path.Combine(RoamingAppData, @"Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar"),
        Environment.GetFolderPath(Environment.SpecialFolder.Startup),
    ];

    public static string Version
    {
        get
        {
            var v = Assembly.GetExecutingAssembly().GetName().Version;
            return v is null ? "" : $"{v.Major}.{v.Minor}.{Math.Max(v.Build, 0)}";
        }
    }

    /// <summary>Есть старая TG Check (программа, её вход, ярлыки или запись в «Приложениях»): её заменит TGMusic.</summary>
    public static bool OldInstallFound()
    {
        try
        {
            if (File.Exists(OldInstalledExe) || Directory.Exists(Path.Combine(OldInstallDir, "tdata"))
                || Directory.Exists(Path.Combine(OldRoamingDir, "tdata"))
                || File.Exists(OldStartMenuShortcut) || File.Exists(OldDesktopShortcut)) return true;
            using var key = Registry.CurrentUser.OpenSubKey(OldUninstallKey);
            return key is not null;
        }
        catch { return false; }
    }

    /// <summary>Запущенные TGMusic и TG Check (их нужно закрыть, иначе exe и вход не перенести).</summary>
    public static Process[] RunningApp() =>
        Process.GetProcessesByName("TGMusic").Concat(Process.GetProcessesByName("TgCheck")).ToArray();

    /// <summary>Запущена старая TG Check.</summary>
    public static bool OldAppRunning() => Process.GetProcessesByName("TgCheck").Length > 0;

    // Сначала просим закрыться (как крестик окна), не вышло за несколько секунд — завершаем.
    private static void StopApp()
    {
        foreach (var p in RunningApp())
        {
            try
            {
                if (p.CloseMainWindow()) p.WaitForExit(8000);
                if (!p.HasExited)
                {
                    p.Kill();
                    p.WaitForExit(5000);
                }
            }
            catch { /* уже закрылась */ }
        }
        // Файлы закрытой программы отпускаются не мгновенно.
        Thread.Sleep(500);
    }

    public static void Install(Release release, bool desktopShortcut, IProgress<int> progress,
        IProgress<string>? status = null, CancellationToken token = default)
    {
        var createdDir = !Directory.Exists(InstallDir);
        Directory.CreateDirectory(InstallDir);
        progress.Report(3);

        ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
        var tmp = InstalledExe + ".new";
        try
        {
            Download(release, tmp, progress, status, token);
        }
        catch
        {
            // Недокачанный файл не оставляем; установленная программа не тронута.
            try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
            if (createdDir) try { Directory.Delete(InstallDir); } catch { }
            if (token.IsCancellationRequested) throw new OperationCanceledException(token);
            throw;
        }
        progress.Report(86);

        // Скачано — закрываем программу и переносим старую TG Check (её вход) в папку TGMusic.
        status?.Report("Закрываю запущенную программу…");
        StopApp();
        try
        {
            MigrateOldInstall(status);
        }
        catch (Exception ex)
        {
            try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
            throw new InvalidOperationException("не удалось перенести вход из TG Check (" + ex.Message
                + "). Ничего не удалено — закройте TG Check и попробуйте ещё раз.", ex);
        }
        progress.Report(88);

        status?.Report("Устанавливаю…");
        if (File.Exists(InstalledExe)) File.Delete(InstalledExe);
        File.Move(tmp, InstalledExe);
        // Ранняя сборка TGMusic ставилась под старым именем exe.
        try { var stray = Path.Combine(InstallDir, OldExeName); if (File.Exists(stray)) File.Delete(stray); } catch { }

        // Окно «Что нового» уже показал установщик: программа его второй раз не открывает.
        MarkWhatsNewShown(release.Version);

        var self = Assembly.GetExecutingAssembly().Location;
        if (!string.Equals(Path.GetFullPath(self), Path.GetFullPath(UninstallerPath), StringComparison.OrdinalIgnoreCase))
            File.Copy(self, UninstallerPath, overwrite: true);
        try { var stray = Path.Combine(InstallDir, "Uninstall TG Check.exe"); if (File.Exists(stray)) File.Delete(stray); } catch { }
        progress.Report(90);

        CreateShortcut(StartMenuShortcut);
        if (desktopShortcut) CreateShortcut(DesktopShortcut);
        else if (File.Exists(DesktopShortcut)) File.Delete(DesktopShortcut);
        progress.Report(95);

        using (var key = Registry.CurrentUser.CreateSubKey(UninstallKey))
        {
            key.SetValue("DisplayName", AppName);
            key.SetValue("DisplayVersion", release.Version);
            key.SetValue("Publisher", AppName);
            key.SetValue("DisplayIcon", InstalledExe + ",0");
            key.SetValue("InstallLocation", InstallDir);
            key.SetValue("UninstallString", $"\"{UninstallerPath}\" /uninstall");
            key.SetValue("URLInfoAbout", $"https://github.com/{Repo}");
            key.SetValue("InstallDate", DateTime.Now.ToString("yyyyMMdd"));
            key.SetValue("NoModify", 1, RegistryValueKind.DWord);
            key.SetValue("NoRepair", 1, RegistryValueKind.DWord);
            key.SetValue("EstimatedSize", (int)(new FileInfo(InstalledExe).Length / 1024), RegistryValueKind.DWord);
        }
        progress.Report(100);
    }

    private static void Download(Release release, string tmp, IProgress<int> progress, IProgress<string>? status,
        CancellationToken token)
    {
        // Контрольная сумма — чтобы не поставить недокачанный или подменённый файл.
        string? expected = null;
        if (release.HashUrl is not null)
        {
            using var hashResponse = FileRequest(release.HashUrl).GetResponse();
            using var reader = new StreamReader(hashResponse.GetResponseStream()!, Encoding.ASCII);
            expected = reader.ReadToEnd().Trim().Split(' ', '\t', '\n', '\r')[0].ToLowerInvariant();
        }

        var request = FileRequest(release.ExeUrl);
        // Отмена обрывает запрос: чтение из сети иначе ждёт следующего куска.
        using var abort = token.Register(() => { try { request.Abort(); } catch { } });
        using (var response = (HttpWebResponse)request.GetResponse())
        using (var source = response.GetResponseStream()!)
        using (var target = File.Create(tmp))
        using (var sha = SHA256.Create())
        {
            var total = response.ContentLength > 0 ? response.ContentLength : release.ExeSize;
            var buffer = new byte[1 << 16];
            long done = 0;
            int read;
            var clock = Stopwatch.StartNew();
            var lastReport = -1000L;
            long speedFrom = 0, speedAt = 0;
            var speed = 0.0;
            while ((read = source.Read(buffer, 0, buffer.Length)) > 0)
            {
                token.ThrowIfCancellationRequested();
                target.Write(buffer, 0, read);
                sha.TransformBlock(buffer, 0, read, null, 0);
                done += read;
                if (total > 0) progress.Report(3 + (int)(82 * done / total));
                var now = clock.ElapsedMilliseconds;
                if (status is not null && now - lastReport >= 500)
                {
                    lastReport = now;
                    // Скорость за последние ~3 секунды, сглаженная.
                    if (now - speedAt >= 3000 || speed == 0)
                    {
                        var current = (done - speedFrom) / Math.Max((now - speedAt) / 1000.0, 0.001);
                        speed = speed == 0 ? current : speed * 0.5 + current * 0.5;
                        speedFrom = done;
                        speedAt = now;
                    }
                    status.Report(DownloadText(done, total, speed));
                }
            }
            token.ThrowIfCancellationRequested();
            sha.TransformFinalBlock(new byte[0], 0, 0);
            var actual = BitConverter.ToString(sha.Hash).Replace("-", "").ToLowerInvariant();
            if (expected is not null && actual != expected)
                throw new InvalidOperationException("Файл скачался с ошибкой (не совпала контрольная сумма) — попробуйте ещё раз.");
        }
        if (new FileInfo(tmp).Length < 1024 * 1024)
            throw new InvalidOperationException("Не удалось скачать программу — проверьте интернет и попробуйте ещё раз.");
    }

    // Файл релиза: через API он приходит при Accept: application/octet-stream
    // (переадресация в хранилище GitHub, по ней запрос идёт сам).
    private static HttpWebRequest FileRequest(string url)
    {
        var request = (HttpWebRequest)WebRequest.Create(url);
        request.UserAgent = "TGMusic-Setup";
        request.Accept = "application/octet-stream";
        request.AllowAutoRedirect = true;
        request.Timeout = 60000;
        request.ReadWriteTimeout = 120000;
        return request;
    }

    // Вход в аккаунт: файл key_datas в tdata (есть, если в программе выполнен вход).
    private static bool HasLogin(string tdata) => File.Exists(Path.Combine(tdata, "key_datas"));

    /// <summary>
    /// TG Check → TGMusic. Вход (tdata) из старой папки, иначе из %APPDATA%\TG Check, переносится в папку TGMusic
    /// (если там ещё нет своего входа) и проверяется. Остальные файлы старой папки — туда же, если их там нет.
    /// Затем удаляются старые ярлыки, запись в «Приложениях» и папки. tdata удаляется только перенесённая.
    /// Ошибка переноса входа — исключение, старые файлы при этом не тронуты.
    /// </summary>
    private static void MigrateOldInstall(IProgress<string>? status)
    {
        var newData = Path.Combine(InstallDir, "tdata");
        var candidates = new[] { Path.Combine(OldInstallDir, "tdata"), Path.Combine(OldRoamingDir, "tdata") }
            .Where(Directory.Exists).ToList();
        var source = candidates.FirstOrDefault(HasLogin) ?? candidates.FirstOrDefault();
        string? moved = null;
        if (source is not null)
        {
            if (Directory.Exists(newData) && HasLogin(newData))
            {
                // В TGMusic уже есть свой вход — старые данные не трогаем.
                status?.Report("Вход в TGMusic уже есть — данные TG Check оставлены на месте.");
            }
            else
            {
                status?.Report("Переношу вход из TG Check…");
                MoveTree(source, newData);
                moved = source;
            }
        }

        var oldFound = Directory.Exists(OldInstallDir) || File.Exists(OldStartMenuShortcut) || File.Exists(OldDesktopShortcut);
        using (var key = Registry.CurrentUser.OpenSubKey(OldUninstallKey)) oldFound |= key is not null;
        if (!oldFound && moved is null) return;
        status?.Report("Удаляю старую TG Check…");

        // Прочие файлы старой папки (настройки, кэш) — в новую, если там таких нет.
        if (Directory.Exists(OldInstallDir))
        {
            foreach (var entry in Directory.GetFileSystemEntries(OldInstallDir))
            {
                var name = Path.GetFileName(entry);
                if (name.Equals("tdata", StringComparison.OrdinalIgnoreCase)
                    || name.Equals(OldExeName, StringComparison.OrdinalIgnoreCase)
                    || name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
                    || name.EndsWith(".new", StringComparison.OrdinalIgnoreCase)) continue;
                var target = Path.Combine(InstallDir, name);
                if (File.Exists(target) || Directory.Exists(target)) continue;
                try
                {
                    if (Directory.Exists(entry)) MoveTree(entry, target);
                    else File.Move(entry, target);
                }
                catch { /* не нужно для работы — останется и удалится вместе с папкой */ }
            }
        }

        foreach (var old in new[] { OldStartMenuShortcut, OldDesktopShortcut })
        {
            try { if (File.Exists(old)) File.Delete(old); } catch { }
        }
        foreach (var dir in PinnedAndStartupDirs) RetargetShortcuts(dir, OldInstalledExe);
        try { Registry.CurrentUser.DeleteSubKeyTree(OldUninstallKey, throwOnMissingSubKey: false); } catch { }

        DeleteOldFolder(OldInstallDir, moved);
        DeleteOldFolder(OldRoamingDir, moved);
    }

    // Папка старой версии удаляется целиком, если её tdata перенесена (или её нет); иначе всё, кроме tdata.
    private static void DeleteOldFolder(string dir, string? movedData)
    {
        if (!Directory.Exists(dir)) return;
        var data = Path.Combine(dir, "tdata");
        var dataGone = !Directory.Exists(data)
            || (movedData is not null && string.Equals(Path.GetFullPath(data), Path.GetFullPath(movedData), StringComparison.OrdinalIgnoreCase));
        try
        {
            if (dataGone)
            {
                Directory.Delete(dir, recursive: true);
                return;
            }
            foreach (var entry in Directory.GetFileSystemEntries(dir))
            {
                if (string.Equals(Path.GetFileName(entry), "tdata", StringComparison.OrdinalIgnoreCase)) continue;
                try
                {
                    if (Directory.Exists(entry)) Directory.Delete(entry, recursive: true);
                    else File.Delete(entry);
                }
                catch { }
            }
        }
        catch { /* занято — останется, на работу TGMusic не влияет */ }
    }

    /// <summary>
    /// Перенести папку: на том же диске — одним переименованием; иначе (или если переименовать нельзя) —
    /// копия, сверка каждого файла по размеру и только потом удаление исходной. При ошибке исходная не тронута.
    /// </summary>
    private static void MoveTree(string source, string target)
    {
        source = Path.GetFullPath(source).TrimEnd('\\');
        target = Path.GetFullPath(target).TrimEnd('\\');
        var targetExisted = Directory.Exists(target);
        if (!targetExisted && string.Equals(Path.GetPathRoot(source), Path.GetPathRoot(target), StringComparison.OrdinalIgnoreCase))
        {
            try
            {
                Directory.Move(source, target);
                return;
            }
            catch (IOException) { /* файл занят — копируем */ }
            catch (UnauthorizedAccessException) { }
        }

        var files = Directory.GetFiles(source, "*", SearchOption.AllDirectories);
        try
        {
            Directory.CreateDirectory(target);
            foreach (var dir in Directory.GetDirectories(source, "*", SearchOption.AllDirectories))
                Directory.CreateDirectory(target + dir.Substring(source.Length));
            foreach (var file in files)
                File.Copy(file, target + file.Substring(source.Length), overwrite: true);
            foreach (var file in files)
            {
                var copy = new FileInfo(target + file.Substring(source.Length));
                if (!copy.Exists || copy.Length != new FileInfo(file).Length)
                    throw new IOException("копия не совпала: " + Path.GetFileName(file));
            }
        }
        catch
        {
            if (!targetExisted) try { Directory.Delete(target, recursive: true); } catch { }
            throw;
        }
        // Всё скопировано и сверено — исходную можно удалить.
        try { Directory.Delete(source, recursive: true); } catch { }
    }

    // Ярлыки в папке, ведущие на старый exe, — на новый (закрепление на панели задач и автозапуск сохраняются).
    private static void RetargetShortcuts(string dir, string oldExe)
    {
        try
        {
            if (!Directory.Exists(dir)) return;
            var shellType = Type.GetTypeFromProgID("WScript.Shell");
            if (shellType is null) return;
            dynamic shell = Activator.CreateInstance(shellType)!;
            foreach (var path in Directory.GetFiles(dir, "*.lnk"))
            {
                try
                {
                    dynamic link = shell.CreateShortcut(path);
                    if (!string.Equals((string)link.TargetPath, oldExe, StringComparison.OrdinalIgnoreCase)) continue;
                    link.TargetPath = InstalledExe;
                    link.WorkingDirectory = InstallDir;
                    link.IconLocation = InstalledExe + ",0";
                    link.Save();
                }
                catch { }
            }
        }
        catch { }
    }

    // Настройки программы лежат в tdata рядом с exe (ini Qt: раздел [General]).
    private static void MarkWhatsNewShown(string version)
    {
        try
        {
            var dir = Path.Combine(InstallDir, "tdata");
            Directory.CreateDirectory(dir);
            var ini = Path.Combine(dir, "tgcheck_island.ini");
            var lines = File.Exists(ini) ? File.ReadAllLines(ini).ToList() : new List<string>();
            lines.RemoveAll(l => l.StartsWith("whats_new_shown=", StringComparison.Ordinal));
            var general = lines.FindIndex(l => l.Trim() == "[General]");
            if (general < 0)
            {
                lines.Insert(0, "[General]");
                general = 0;
            }
            lines.Insert(general + 1, "whats_new_shown=" + version);
            File.WriteAllLines(ini, lines, new UTF8Encoding(false));
        }
        catch { /* не страшно: программа покажет окно сама */ }
    }

    // Ярлык с иконкой самой программы (через WScript.Shell — есть в любой Windows).
    private static void CreateShortcut(string path)
    {
        var shellType = Type.GetTypeFromProgID("WScript.Shell") ?? throw new InvalidOperationException("WScript.Shell недоступен.");
        dynamic shell = Activator.CreateInstance(shellType)!;
        dynamic link = shell.CreateShortcut(path);
        link.TargetPath = InstalledExe;
        link.WorkingDirectory = InstallDir;
        link.IconLocation = InstalledExe + ",0";
        link.Description = "Telegram-клиент TGMusic";
        link.Save();
    }

    /// <summary>Удалить программу, ярлыки и запись в «Приложениях»; данные (вход, кэш) — по желанию.</summary>
    public static void Uninstall(bool removeUserData)
    {
        StopApp();
        foreach (var file in new[]
        {
            StartMenuShortcut, DesktopShortcut, OldStartMenuShortcut, OldDesktopShortcut, InstalledExe,
            Path.Combine(InstallDir, OldExeName),
        })
            if (File.Exists(file)) File.Delete(file);
        Registry.CurrentUser.DeleteSubKeyTree(UninstallKey, throwOnMissingSubKey: false);
        Registry.CurrentUser.DeleteSubKeyTree(OldUninstallKey, throwOnMissingSubKey: false);
        if (removeUserData)
        {
            // Вход и кэш TGMusic (рядом с программой, запасной — в %APPDATA%) и старой TG Check 2.x.
            foreach (var data in new[]
            {
                Path.Combine(InstallDir, "tdata"),
                Path.Combine(RoamingAppData, AppName),
                Path.Combine(LocalAppData, "TgCheck"),
            })
            {
                if (Directory.Exists(data)) Directory.Delete(data, recursive: true);
            }
        }
        // Сам деинсталлятор запущен из папки программы — удаляем его и папку после выхода
        // (папку целиком — только если удаляются и данные).
        var rmdir = removeUserData ? "rmdir /s /q" : "rmdir /q";
        Process.Start(new ProcessStartInfo("cmd.exe",
            $"/c timeout /t 2 /nobreak > nul & del /f /q \"{UninstallerPath}\" & {rmdir} \"{InstallDir}\"")
        {
            CreateNoWindow = true,
            UseShellExecute = false,
        });
    }

    private static string DownloadText(long done, long total, double speed)
    {
        static string Mb(double bytes) => (bytes / 1048576.0).ToString("0.0");
        var text = total > 0 ? $"Загрузка: {Mb(done)} из {Mb(total)} МБ" : $"Загрузка: {Mb(done)} МБ";
        if (speed > 0)
        {
            text += $" · {Mb(speed)} МБ/с";
            if (total > done)
            {
                var left = TimeSpan.FromSeconds((total - done) / speed);
                text += left.TotalMinutes >= 1
                    ? $" · осталось ~{(int)Math.Ceiling(left.TotalMinutes)} мин"
                    : $" · осталось ~{Math.Max((int)left.TotalSeconds, 1)} с";
            }
        }
        return text;
    }

    /// <summary>TGMusic уже установлен (тогда кнопка — «Обновить»).</summary>
    public static bool IsInstalled => File.Exists(InstalledExe);

    public static void Launch() => Process.Start(new ProcessStartInfo(InstalledExe) { WorkingDirectory = InstallDir, UseShellExecute = true });

    public static string[] Args { get; set; } = [];
    public static bool UninstallMode => Args.Any(a => a.Equals("/uninstall", StringComparison.OrdinalIgnoreCase));
}
