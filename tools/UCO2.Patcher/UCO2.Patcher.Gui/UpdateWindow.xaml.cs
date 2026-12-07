using System.Diagnostics;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Documents;
using System.Windows.Media;
using UCO2.Patcher.Core;

namespace UCO2.Patcher.Gui;

/// <summary>
/// "What's new" before an update: the notes of every release between the installed version and the
/// latest, newest first, so the user can decide before anything is downloaded.
/// </summary>
public partial class UpdateWindow : Window
{
    private readonly string releaseUrl;

    public UpdateWindow(string currentVersion, ReleaseInfo latest, IReadOnlyList<ReleaseNote> notes)
    {
        InitializeComponent();
        releaseUrl = latest.HtmlUrl;
        VersionBadge.Text = latest.TagName;
        SubheadingText.Text = notes.Count > 1
            ? $"You have {currentVersion}. {notes.Count} releases since then; nothing is downloaded until you confirm."
            : $"You have {currentVersion}. Nothing is downloaded until you confirm.";
        NotesViewer.Document = BuildDocument(notes);
    }

    private void Install_Click(object sender, RoutedEventArgs e) => DialogResult = true;

    private void GitHub_Click(object sender, RoutedEventArgs e)
    {
        if (!string.IsNullOrWhiteSpace(releaseUrl))
            Process.Start(new ProcessStartInfo { FileName = releaseUrl, UseShellExecute = true });
    }

    // ---- Markdown (the subset release notes use) -> FlowDocument --------------------------------

    private FlowDocument BuildDocument(IReadOnlyList<ReleaseNote> notes)
    {
        var doc = new FlowDocument
        {
            FontFamily = FontFamily,
            FontSize = 13,
            Foreground = Brush("TextBrush"),
            Background = Brush("WindowBrush"),
            PagePadding = new Thickness(14, 10, 14, 18),
        };
        if (notes.Count == 0)
        {
            doc.Blocks.Add(new Paragraph(new Run("The release notes couldn't be loaded. Use \"View on GitHub\" to read them."))
                { Foreground = Brush("MutedBrush") });
            return doc;
        }

        foreach (ReleaseNote note in notes)
        {
            var title = new Paragraph { Margin = new Thickness(0, doc.Blocks.Count == 0 ? 0 : 18, 0, 2) };
            title.Inlines.Add(new Run(note.TagName) { FontSize = 18, FontWeight = FontWeights.SemiBold, Foreground = Brush("TextBrightBrush") });
            if (note.PublishedAt is DateTimeOffset when)
                title.Inlines.Add(new Run($"   {when.LocalDateTime:d MMM yyyy}") { Foreground = Brush("FaintBrush"), FontSize = 12 });
            doc.Blocks.Add(title);
            AddMarkdown(doc, note.Body);
        }
        return doc;
    }

    private void AddMarkdown(FlowDocument doc, string markdown)
    {
        List? list = null;
        foreach (string raw in markdown.Replace("\r", "").Split('\n'))
        {
            string line = raw.TrimEnd();
            // GitHub's auto "Full Changelog" compare link and the "New Contributors" chatter aren't useful here
            if (line.StartsWith("**Full Changelog**", StringComparison.Ordinal)) continue;

            Match bullet = Regex.Match(line, @"^\s*[-*]\s+(.*)$");
            if (bullet.Success)
            {
                list ??= new List { MarkerStyle = TextMarkerStyle.Disc, Margin = new Thickness(0, 2, 0, 6), Padding = new Thickness(18, 0, 0, 0) };
                var item = new Paragraph { Margin = new Thickness(0, 0, 0, 5) };
                AddInlines(item.Inlines, bullet.Groups[1].Value);
                list.ListItems.Add(new ListItem(item));
                continue;
            }
            if (list is not null) { doc.Blocks.Add(list); list = null; }
            if (line.Length == 0) continue;

            Match heading = Regex.Match(line, @"^(#{1,6})\s+(.*)$");
            if (heading.Success)
            {
                var h = new Paragraph { Margin = new Thickness(0, 10, 0, 4), FontWeight = FontWeights.Bold, FontSize = 12,
                                        Foreground = Brush("MutedBrush") };
                h.Inlines.Add(new Run(heading.Groups[2].Value.ToUpperInvariant()));
                doc.Blocks.Add(h);
                continue;
            }
            if (line.StartsWith('>'))
            {
                var q = new Paragraph { Margin = new Thickness(0, 2, 0, 6), Foreground = Brush("MutedBrush"), FontStyle = FontStyles.Italic };
                AddInlines(q.Inlines, line.TrimStart('>', ' '));
                doc.Blocks.Add(q);
                continue;
            }
            var p = new Paragraph { Margin = new Thickness(0, 2, 0, 6) };
            AddInlines(p.Inlines, line);
            doc.Blocks.Add(p);
        }
        if (list is not null) doc.Blocks.Add(list);
    }

    // **bold**, `code`, [text](url) -> text; everything else plain
    private static readonly Regex InlineToken = new(@"\*\*(.+?)\*\*|`([^`]+)`|\[([^\]]+)\]\([^)]+\)", RegexOptions.Compiled);

    private void AddInlines(InlineCollection target, string text)
    {
        int at = 0;
        foreach (Match m in InlineToken.Matches(text))
        {
            if (m.Index > at) target.Add(new Run(text[at..m.Index]));
            if (m.Groups[1].Success)
                target.Add(new Run(m.Groups[1].Value) { FontWeight = FontWeights.SemiBold, Foreground = Brush("TextBrightBrush") });
            else if (m.Groups[2].Success)
                target.Add(new Run(m.Groups[2].Value) { FontFamily = new FontFamily("Consolas"), Background = Brush("FieldBrush") });
            else
                target.Add(new Run(m.Groups[3].Value) { Foreground = Brush("AccentBrush") });
            at = m.Index + m.Length;
        }
        if (at < text.Length) target.Add(new Run(text[at..]));
    }

    private Brush Brush(string key) => (Brush)FindResource(key);
}
