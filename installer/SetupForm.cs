using System;
using System.Drawing;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace TgCheck.Setup;

/// <summary>Окно установки (и удаления, если запущено с /uninstall) в цветах приложения.</summary>
internal sealed class SetupForm : Form
{
    private static readonly Color Bg = Color.FromArgb(0x17, 0x21, 0x2B);
    private static readonly Color Surface = Color.FromArgb(0x20, 0x2B, 0x36);
    private static readonly Color Accent = Color.FromArgb(0x2A, 0xAB, 0xEE);
    private static readonly Color TextColor = Color.FromArgb(0xF5, 0xF7, 0xFA);
    private static readonly Color Muted = Color.FromArgb(0x8C, 0x9B, 0xAB);

    private readonly CheckBox _desktop = new() { Text = "Ярлык на рабочем столе", Checked = true };
    private readonly CheckBox _removeData = new() { Text = "Удалить также вход в аккаунт и кэш", Checked = false };
    private readonly ProgressBar _progress = new() { Height = 6, Visible = false, Style = ProgressBarStyle.Continuous };
    private readonly Button _main = new();
    private readonly Button _cancel = new() { Text = "Отмена" };
    private readonly Label _status = new() { AutoSize = false, Height = 22 };
    private bool _done;
    // Идёт загрузка: «Отмена» и закрытие окна её прерывают.
    private CancellationTokenSource? _download;
    private bool _closeAfterCancel;
    // Файл уже скачан и ставится (секунды): окно не закрывается посередине.
    private bool _installing;

    public SetupForm()
    {
        var uninstall = Installer.UninstallMode;
        Text = uninstall ? "Удаление TGMusic" : "Установка TGMusic";
        Font = new Font("Segoe UI", 10f);
        BackColor = Bg;
        ForeColor = TextColor;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(480, 330);
        try { Icon = Icon.ExtractAssociatedIcon(Assembly.GetExecutingAssembly().Location); } catch { }

        var logo = new PictureBox { Size = new Size(72, 72), Location = new Point(28, 28), SizeMode = PictureBoxSizeMode.Zoom };
        using (var png = Assembly.GetExecutingAssembly().GetManifestResourceStream("logo.png"))
            if (png is not null) logo.Image = Image.FromStream(png);
        var title = new Label
        {
            Text = uninstall ? "TGMusic " + Installer.Version : "TGMusic", Font = new Font("Segoe UI Semibold", 16f), AutoSize = true, Location = new Point(116, 32),
        };
        // Ставится последний релиз с GitHub — его версию и показываем (узнаём в фоне, без задержки окна).
        if (!uninstall)
            Shown += (_, _) => Task.Run(Installer.Latest).ContinueWith(t =>
            {
                if (!IsDisposed && IsHandleCreated) BeginInvoke(new Action(() =>
                {
                    title.Text = "TGMusic " + (t.Result?.Version ?? "");
                    if (t.Result is null)
                        _status.Text = "Не удалось связаться с GitHub — проверьте интернет.";
                }));
            });
        // Старая TG Check на этом компьютере: её заменит TGMusic, вход переносится.
        var old = !uninstall && Installer.OldInstallFound();
        var subtitle = new Label
        {
            Text = uninstall
                ? "Программа и ярлыки будут удалены с этого компьютера."
                : old
                ? "Найдена TG Check — она будет заменена на TGMusic, вход сохранится."
                : "Telegram-клиент для Windows: чаты, профиль, подарки и музыка.",
            ForeColor = Muted, AutoSize = false, Size = new Size(340, 44), Location = new Point(118, 66),
        };
        var path = new Label
        {
            Text = "Папка: " + Installer.InstallDir, ForeColor = Muted, Font = new Font("Segoe UI", 8.5f),
            AutoSize = false, Size = new Size(424, 34), Location = new Point(28, 118), AutoEllipsis = true,
        };
        Controls.AddRange([logo, title, subtitle, path]);

        var y = 160;
        foreach (var box in uninstall ? new[] { _removeData } : new[] { _desktop })
        {
            box.ForeColor = TextColor;
            box.AutoSize = true;
            box.Location = new Point(28, y);
            Controls.Add(box);
            y += 30;
        }

        _status.Location = new Point(28, 234);
        _status.Width = 424;
        _status.ForeColor = Muted;
        _progress.Location = new Point(28, 258);
        _progress.Width = 424;
        Controls.Add(_status);
        Controls.Add(_progress);

        Style(_main, primary: true);
        _main.Text = uninstall ? "Удалить" : Installer.IsInstalled ? "Обновить" : "Установить";
        _main.Location = new Point(332, 280);
        _main.Click += async (_, _) => await (uninstall ? UninstallAsync() : InstallAsync());
        Style(_cancel, primary: false);
        _cancel.Location = new Point(216, 280);
        _cancel.Click += (_, _) =>
        {
            if (_download is { IsCancellationRequested: false }) _download.Cancel();
            else Close();
        };
        // Закрыть окно во время загрузки — то же, что «Отмена»: файл не остаётся недокачанным.
        FormClosing += (_, e) =>
        {
            if (_installing && _download is null) { e.Cancel = true; return; }
            if (_download is null) return;
            e.Cancel = true;
            _closeAfterCancel = true;
            if (!_download.IsCancellationRequested) _download.Cancel();
        };
        Controls.Add(_main);
        Controls.Add(_cancel);
        AcceptButton = _main;
    }

    private static void Style(Button b, bool primary)
    {
        b.Size = new Size(120, 36);
        b.FlatStyle = FlatStyle.Flat;
        b.FlatAppearance.BorderSize = 0;
        b.BackColor = primary ? Accent : Surface;
        b.ForeColor = Color.White;
        b.Font = new Font("Segoe UI Semibold", 10f);
        b.Cursor = Cursors.Hand;
    }

    // Установка → программа сразу открывается, установщик закрывается (без лишних кликов).
    private async Task InstallAsync()
    {
        if (Installer.RunningApp().Length > 0 &&
            MessageBox.Show(this, Installer.OldAppRunning()
                    ? "TG Check сейчас запущена. После загрузки TGMusic она будет закрыта и заменена, вход сохранится. Продолжить?"
                    : "TGMusic сейчас запущен. После загрузки он будет закрыт и обновлён. Продолжить?",
                Text, MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK)
            return;
        Busy("Скачиваю последнюю версию TGMusic…");
        var desktop = _desktop.Checked;
        try
        {
            var release = await Task.Run(Installer.Latest)
                ?? throw new InvalidOperationException("нет связи с GitHub — проверьте интернет и попробуйте ещё раз.");
            var progress = new Progress<int>(p =>
            {
                _progress.Value = Math.Min(100, p);
                // Скачано: дальше секунды установки, их не прерываем.
                if (p > 85 && _download is not null)
                {
                    _download = null;
                    _cancel.Enabled = false;
                    _status.Text = "Устанавливаю…";
                }
            });
            var status = new Progress<string>(text =>
            {
                // После отмены надпись «Загрузка отменена» не перебивается; после загрузки — шаги установки.
                if (_progress.Visible && _download is not { IsCancellationRequested: true }) _status.Text = text;
            });
            using var cts = new CancellationTokenSource();
            _download = cts;
            _installing = true;
            _cancel.Enabled = true;
            try
            {
                await Task.Run(() => Installer.Install(release, desktop, progress, status, cts.Token));
            }
            finally
            {
                _download = null;
                _installing = false;
            }
            _status.Text = "Готово!";
            // Что нового в этой версии — как окно в самой программе.
            if (!string.IsNullOrWhiteSpace(release.Notes))
            {
                Hide();
                using var notes = new NotesForm(release);
                notes.ShowDialog();
            }
            Installer.Launch();
            Close();
        }
        catch (OperationCanceledException)
        {
            if (_closeAfterCancel) { Close(); return; }
            _status.Text = "Загрузка отменена.";
            _progress.Visible = false;
            _progress.Value = 0;
            _main.Enabled = true;
            _cancel.Enabled = true;
            _desktop.Enabled = true;
        }
        catch (Exception ex)
        {
            if (_closeAfterCancel) { Close(); return; }
            Failed(ex);
        }
    }

    private async Task UninstallAsync()
    {
        if (_done) { Close(); return; }
        Busy("Удаление…");
        var removeData = _removeData.Checked;
        try
        {
            await Task.Run(() => Installer.Uninstall(removeData));
            _done = true;
            _progress.Value = 100;
            _status.Text = "TGMusic удалён.";
            _main.Text = "Закрыть";
            _main.Enabled = true;
            _cancel.Visible = false;
        }
        catch (Exception ex)
        {
            Failed(ex);
        }
    }

    private void Busy(string text)
    {
        _status.Text = text;
        _progress.Visible = true;
        _main.Enabled = false;
        _cancel.Enabled = false;
        _desktop.Enabled = _removeData.Enabled = false;
    }

    private void Failed(Exception ex)
    {
        _status.Text = "Не получилось: " + ex.Message;
        _main.Enabled = true;
        _cancel.Enabled = true;
        _progress.Visible = false;
    }
}
