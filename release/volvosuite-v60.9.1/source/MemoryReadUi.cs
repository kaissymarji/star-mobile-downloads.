using System;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Windows.Forms;

internal static class MemoryReadProgress
{
    internal static int Calculate(long done, long total, int maximum)
    {
        if (maximum < 0)
            throw new ArgumentOutOfRangeException("maximum");
        if (total <= 0 || maximum == 0) return 0;
        long bounded = Math.Max(0L, Math.Min(done, total));
        decimal scaled = (decimal)bounded * maximum / total;
        return (int)Decimal.Round(scaled, 0, MidpointRounding.AwayFromZero);
    }

    internal static string PercentText(long done, long total)
    {
        if (total <= 0) return "—";
        long bounded = Math.Max(0L, Math.Min(done, total));
        decimal percent = (decimal)bounded * 100m / total;
        return percent.ToString("0.0", CultureInfo.InvariantCulture) + "%";
    }
}

internal static class HexDumpFormatter
{
    internal const int BytesPerLine = 16;

    internal static string FormatPage(byte[] data, int offset, int count)
    {
        if (data == null) throw new ArgumentNullException("data");
        if (offset < 0 || offset > data.Length)
            throw new ArgumentOutOfRangeException("offset");
        if (count < 0) throw new ArgumentOutOfRangeException("count");
        int available = Math.Min(count, data.Length - offset);
        int end = offset + available;
        var text = new StringBuilder(Math.Max(64, available * 5));
        for (int line = offset; line < end; line += BytesPerLine)
        {
            int lineLength = Math.Min(BytesPerLine, end - line);
            text.Append(line.ToString("X8", CultureInfo.InvariantCulture));
            text.Append("  ");
            for (int column = 0; column < BytesPerLine; column++)
            {
                if (column < lineLength)
                    text.Append(data[line + column].ToString("X2",
                        CultureInfo.InvariantCulture));
                else
                    text.Append("  ");
                text.Append(column == 7 ? "  " : " ");
            }
            text.Append("|");
            for (int column = 0; column < lineLength; column++)
            {
                byte value = data[line + column];
                text.Append(value >= 32 && value <= 126 ? (char)value : '.');
            }
            for (int column = lineLength; column < BytesPerLine; column++)
                text.Append(' ');
            text.Append('|');
            if (line + lineLength < end) text.AppendLine();
        }
        return text.ToString();
    }
}

internal static class VerifiedDumpExporter
{
    internal static string Sha256File(string path)
    {
        if (String.IsNullOrWhiteSpace(path))
            throw new ArgumentException("A dump path is required.", "path");
        using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read,
            FileShare.Read))
        using (var sha = SHA256.Create())
        {
            byte[] digest = sha.ComputeHash(stream);
            var text = new StringBuilder(digest.Length * 2);
            foreach (byte value in digest)
                text.Append(value.ToString("x2", CultureInfo.InvariantCulture));
            return text.ToString();
        }
    }

    internal static string Export(string sourcePath, string destinationPath,
        string expectedSha256, bool overwrite)
    {
        if (String.IsNullOrWhiteSpace(sourcePath) || !File.Exists(sourcePath))
            throw new FileNotFoundException("The verified dump is unavailable.",
                sourcePath);
        if (String.IsNullOrWhiteSpace(destinationPath))
            throw new ArgumentException("Choose a destination file.",
                "destinationPath");
        string source = Path.GetFullPath(sourcePath);
        string destination = Path.GetFullPath(destinationPath);
        string expected = NormalizeSha(expectedSha256);
        string sourceSha = Sha256File(source);
        if (expected.Length == 0) expected = sourceSha;
        if (!String.Equals(sourceSha, expected,
                StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException(
                "The verified dump SHA-256 no longer matches; no copy was saved.");
        if (String.Equals(source, destination,
                StringComparison.OrdinalIgnoreCase))
            return source;
        string directory = Path.GetDirectoryName(destination);
        if (String.IsNullOrEmpty(directory) || !Directory.Exists(directory))
            throw new DirectoryNotFoundException(
                "The selected destination folder does not exist.");
        if (File.Exists(destination) && !overwrite)
            throw new IOException(
                "A file already exists at the selected destination.");
        string staged = Path.Combine(directory, "." +
            Path.GetFileName(destination) + "." +
            Guid.NewGuid().ToString("N") + ".partial");
        try
        {
            File.Copy(source, staged, false);
            if (new FileInfo(staged).Length != new FileInfo(source).Length ||
                !String.Equals(Sha256File(staged), expected,
                    StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException(
                    "The staged dump copy failed SHA-256 verification.");
            if (File.Exists(destination))
                File.Replace(staged, destination, null);
            else
                File.Move(staged, destination);
            if (!String.Equals(Sha256File(destination), expected,
                    StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException(
                    "The exported dump failed SHA-256 verification.");
            return destination;
        }
        finally
        {
            if (File.Exists(staged)) File.Delete(staged);
        }
    }

    private static string NormalizeSha(string value)
    {
        string normalized = (value ?? "").Trim().ToLowerInvariant();
        if (normalized.Length == 0) return "";
        if (normalized.Length != 64)
            throw new InvalidDataException("The verified dump SHA-256 is invalid.");
        for (int index = 0; index < normalized.Length; index++)
        {
            char digit = normalized[index];
            if (!((digit >= '0' && digit <= '9') ||
                  (digit >= 'a' && digit <= 'f')))
                throw new InvalidDataException(
                    "The verified dump SHA-256 is invalid.");
        }
        return normalized;
    }
}

internal sealed class VerifiedDumpHexDialog : Form
{
    private const int PageBytes = 4096;
    private readonly byte[] data;
    private readonly string dumpPath;
    private readonly string sha256;
    private readonly Label details = new Label();
    private readonly TextBox hex = new TextBox();
    private readonly NumericUpDown page = new NumericUpDown();
    private readonly Button previous = new Button();
    private readonly Button next = new Button();

    private VerifiedDumpHexDialog(string path, string title,
        string expectedSha256)
    {
        dumpPath = Path.GetFullPath(path);
        sha256 = VerifiedDumpExporter.Sha256File(dumpPath);
        if (!String.IsNullOrWhiteSpace(expectedSha256) &&
            !String.Equals(sha256, expectedSha256.Trim(),
                StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException(
                "The dump changed after verification; the hex viewer was not opened.");
        data = File.ReadAllBytes(dumpPath);
        Text = String.IsNullOrWhiteSpace(title) ?
            "Verified dump · Hex" : title + " · Verified hex";
        StartPosition = FormStartPosition.CenterParent;
        ClientSize = new Size(930, 650);
        MinimumSize = new Size(720, 480);
        Font = new Font("Segoe UI", 9.5f);

        details.Dock = DockStyle.Top;
        details.Height = 55;
        details.Padding = new Padding(10, 7, 10, 4);
        details.AutoEllipsis = true;

        hex.Dock = DockStyle.Fill;
        hex.Multiline = true;
        hex.ReadOnly = true;
        hex.WordWrap = false;
        hex.ScrollBars = ScrollBars.Both;
        hex.BackColor = Color.White;
        hex.Font = new Font("Consolas", 10f);

        var actions = new FlowLayoutPanel {
            Dock = DockStyle.Bottom, Height = 48,
            FlowDirection = FlowDirection.LeftToRight,
            Padding = new Padding(8, 7, 8, 4), WrapContents = false
        };
        previous.Text = "Previous";
        previous.Size = new Size(92, 31);
        previous.Click += delegate {
            if (page.Value > page.Minimum) page.Value--;
        };
        next.Text = "Next";
        next.Size = new Size(92, 31);
        next.Click += delegate {
            if (page.Value < page.Maximum) page.Value++;
        };
        page.Width = 76;
        page.Minimum = 1;
        page.Maximum = Math.Max(1,
            (decimal)((data.Length + PageBytes - 1) / PageBytes));
        page.Value = 1;
        page.ValueChanged += delegate { RenderPage(); };
        var save = new Button { Text = "Save verified copy As…",
            Size = new Size(178, 31) };
        save.Click += delegate { SaveCopy(); };
        var folder = new Button { Text = "Open folder",
            Size = new Size(110, 31) };
        folder.Click += delegate { SelectDumpInExplorer(); };
        var upload = new Button { Text = "Upload to Xhorse…",
            Size = new Size(157, 31) };
        upload.Click += delegate { OpenXhorseUpload(); };
        var close = new Button { Text = "Close", Size = new Size(86, 31),
            DialogResult = DialogResult.OK };
        actions.Controls.AddRange(new Control[] { previous, next, page, save,
            folder, upload, close });
        Controls.Add(hex);
        Controls.Add(actions);
        Controls.Add(details);
        AcceptButton = close;
        CancelButton = close;
        RenderPage();
    }

    internal static void ShowDump(IWin32Window owner, string path,
        string title, string expectedSha256)
    {
        using (var dialog = new VerifiedDumpHexDialog(path, title,
            expectedSha256))
            dialog.ShowDialog(owner);
    }

    private void RenderPage()
    {
        int pageNumber = Decimal.ToInt32(page.Value);
        int offset = (pageNumber - 1) * PageBytes;
        int count = Math.Min(PageBytes, Math.Max(0, data.Length - offset));
        hex.Text = HexDumpFormatter.FormatPage(data, offset, count);
        hex.SelectionStart = 0;
        hex.SelectionLength = 0;
        int pages = Decimal.ToInt32(page.Maximum);
        details.Text = Path.GetFileName(dumpPath) + " · " +
            data.Length.ToString("N0", CultureInfo.InvariantCulture) +
            " bytes · Page " + pageNumber.ToString(CultureInfo.InvariantCulture) +
            "/" + pages.ToString(CultureInfo.InvariantCulture) +
            " · Offset 0x" + offset.ToString("X8", CultureInfo.InvariantCulture) +
            " · SHA-256 " + sha256 + "\n" + dumpPath;
        previous.Enabled = pageNumber > 1;
        next.Enabled = pageNumber < pages;
    }

    private void SaveCopy()
    {
        using (var chooser = new SaveFileDialog())
        {
            chooser.Title = "Save a verified dump copy";
            chooser.Filter = "Binary image (*.bin)|*.bin|All files (*.*)|*.*";
            chooser.DefaultExt = "bin";
            chooser.AddExtension = true;
            chooser.OverwritePrompt = true;
            chooser.FileName = Path.GetFileName(dumpPath);
            chooser.InitialDirectory = Path.GetDirectoryName(dumpPath);
            if (chooser.ShowDialog(this) != DialogResult.OK) return;
            try
            {
                string exported = VerifiedDumpExporter.Export(dumpPath,
                    chooser.FileName, sha256, true);
                MessageBox.Show(this,
                    "Verified copy saved.\n\n" + exported +
                    "\n\nSHA-256: " + sha256,
                    "Dump saved", MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
            }
            catch (Exception error)
            {
                MessageBox.Show(this, error.Message, "Dump was not saved",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
        }
    }

    private void SelectDumpInExplorer()
    {
        try
        {
            Process.Start(new ProcessStartInfo {
                FileName = "explorer.exe",
                Arguments = "/select,\"" + dumpPath + "\"",
                UseShellExecute = true
            });
        }
        catch (Exception error)
        {
            MessageBox.Show(this, error.Message, "Folder could not be opened",
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
        }
    }

    private void OpenXhorseUpload()
    {
        try
        {
            SelectDumpInExplorer();
            Clipboard.SetText(dumpPath);
            Process.Start(new ProcessStartInfo {
                FileName = "https://i.xhorse.com",
                UseShellExecute = true
            });
            MessageBox.Show(this,
                "The verified BIN is selected in File Explorer and its path is " +
                "copied. Choose it in the Xhorse website's file picker.\n\n" +
                "VolvoSuite does not upload any file automatically.",
                "Manual Xhorse upload", MessageBoxButtons.OK,
                MessageBoxIcon.Information);
        }
        catch (Exception error)
        {
            MessageBox.Show(this, error.Message, "Xhorse could not be opened",
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
        }
    }
}
