using System;
using System.Drawing;
using System.Net;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;

namespace TgCheck.Setup;

/// <summary>
/// «Что нового» после установки — описание релиза как на его странице GitHub (и как в окне самой программы):
/// заголовки, списки, жирный, ссылки и картинки (в том числе теги &lt;img&gt;, которые GitHub ставит для скриншотов).
/// </summary>
internal sealed class NotesForm : Form
{
    private static readonly Color Bg = Color.FromArgb(0x17, 0x21, 0x2B);
    private static readonly Color Accent = Color.FromArgb(0x2A, 0xAB, 0xEE);

    public NotesForm(Release release)
    {
        Text = "Что нового в TGMusic " + release.Version;
        Font = new Font("Segoe UI", 10f);
        BackColor = Bg;
        FormBorderStyle = FormBorderStyle.Sizable;
        MinimizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(640, 620);
        try { Icon = Icon.ExtractAssociatedIcon(System.Reflection.Assembly.GetExecutingAssembly().Location); } catch { }

        var browser = new WebBrowser
        {
            Dock = DockStyle.Fill,
            IsWebBrowserContextMenuEnabled = false,
            AllowWebBrowserDrop = false,
            ScriptErrorsSuppressed = true,
            WebBrowserShortcutsEnabled = false,
        };
        // Ссылки — в обычном браузере, а не внутри окна.
        browser.Navigating += (_, e) =>
        {
            if (e.Url.Scheme is "http" or "https")
            {
                e.Cancel = true;
                try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(e.Url.ToString()) { UseShellExecute = true }); } catch { }
            }
        };
        browser.DocumentText = Html(release);

        var bottom = new Panel { Dock = DockStyle.Bottom, Height = 64, BackColor = Bg };
        var open = new Button
        {
            Text = "Открыть TGMusic",
            Size = new Size(170, 38),
            FlatStyle = FlatStyle.Flat,
            BackColor = Accent,
            ForeColor = Color.White,
            Font = new Font("Segoe UI Semibold", 10f),
            Cursor = Cursors.Hand,
            Anchor = AnchorStyles.Right | AnchorStyles.Top,
        };
        open.FlatAppearance.BorderSize = 0;
        open.Location = new Point(ClientSize.Width - open.Width - 20, 13);
        open.Click += (_, _) => { DialogResult = DialogResult.OK; Close(); };
        bottom.Controls.Add(open);
        Controls.Add(browser);
        Controls.Add(bottom);
        AcceptButton = open;
    }

    private static string Html(Release release)
    {
        var body = new StringBuilder();
        var inList = false;
        var paragraph = new StringBuilder();
        void FlushParagraph()
        {
            if (paragraph.Length == 0) return;
            body.Append("<p>").Append(paragraph).Append("</p>");
            paragraph.Clear();
        }
        void CloseList()
        {
            if (!inList) return;
            body.Append("</ul>");
            inList = false;
        }
        foreach (var raw in release.Notes.Replace("\r\n", "\n").Split('\n'))
        {
            var line = raw.TrimEnd();
            var trimmed = line.TrimStart();
            if (trimmed.Length == 0)
            {
                FlushParagraph();
                CloseList();
                continue;
            }
            var heading = Regex.Match(trimmed, @"^(#{1,4})\s+(.*)$");
            if (heading.Success)
            {
                FlushParagraph();
                CloseList();
                var level = Math.Min(heading.Groups[1].Length + 1, 4);
                body.Append($"<h{level}>").Append(Inline(heading.Groups[2].Value)).Append($"</h{level}>");
                continue;
            }
            var item = Regex.Match(trimmed, @"^[-*+]\s+(.*)$");
            if (item.Success)
            {
                FlushParagraph();
                if (!inList)
                {
                    body.Append("<ul>");
                    inList = true;
                }
                body.Append("<li>").Append(Inline(item.Groups[1].Value)).Append("</li>");
                continue;
            }
            if (Regex.IsMatch(trimmed, @"^(-{3,}|\*{3,})$"))
            {
                FlushParagraph();
                CloseList();
                body.Append("<hr>");
                continue;
            }
            CloseList();
            if (paragraph.Length > 0) paragraph.Append(' ');
            paragraph.Append(Inline(trimmed));
        }
        FlushParagraph();
        CloseList();

        return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><meta http-equiv=\"X-UA-Compatible\" content=\"IE=edge\">"
            + "<style>"
            + "html,body{background:#17212B;color:#F5F7FA;font-family:'Segoe UI',sans-serif;font-size:15px;margin:0;}"
            + "body{padding:18px 24px 24px 24px;}"
            + "h2{font-size:22px;margin:18px 0 8px 0;} h3{font-size:18px;margin:16px 0 6px 0;} h4{font-size:16px;margin:12px 0 4px 0;}"
            + "p{margin:6px 0;line-height:1.45;} ul{margin:4px 0 8px 0;padding-left:22px;} li{margin:3px 0;line-height:1.4;}"
            + "a{color:#2AABEE;} code{background:#202B36;padding:1px 5px;border-radius:4px;}"
            + "img{max-width:100%;height:auto;border-radius:10px;margin:8px 0;} hr{border:0;border-top:1px solid #2B3A48;}"
            + "</style></head><body>" + body + "</body></html>";
    }

    // Строка Markdown: картинки, ссылки, жирный, курсив, код; готовые теги <img> GitHub — как есть.
    private static string Inline(string text)
    {
        var tags = new System.Collections.Generic.List<string>();
        text = Regex.Replace(text, @"<img\b[^>]*>", m =>
        {
            var src = Regex.Match(m.Value, "src=\"([^\"]+)\"", RegexOptions.IgnoreCase);
            if (!src.Success) return "";
            tags.Add($"<img src=\"{WebUtility.HtmlEncode(src.Groups[1].Value)}\">");
            return $"\u0001{tags.Count - 1}\u0002";
        }, RegexOptions.IgnoreCase);
        text = WebUtility.HtmlEncode(text);
        text = Regex.Replace(text, @"!\[([^\]]*)\]\(([^)\s]+)\)", "<img src=\"$2\" alt=\"$1\">");
        text = Regex.Replace(text, @"\[([^\]]+)\]\(([^)\s]+)\)", "<a href=\"$2\">$1</a>");
        text = Regex.Replace(text, @"\*\*(.+?)\*\*", "<b>$1</b>");
        text = Regex.Replace(text, @"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", "<i>$1</i>");
        text = Regex.Replace(text, @"`([^`]+)`", "<code>$1</code>");
        text = Regex.Replace(text, "\u0001(\\d+)\u0002", m => tags[int.Parse(m.Groups[1].Value)]);
        return text;
    }
}
