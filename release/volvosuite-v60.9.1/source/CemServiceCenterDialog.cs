// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Windows.Forms;

// The frozen client has verified readers and dump-export tools. No key-write,
// clone-write, CCF-write, or service command is exposed without a verified
// device implementation.
internal sealed class CemServiceCenterDialog : Form
{
    private readonly VehicleResolution selected;
    private readonly Label dumpDetails = new Label();
    private readonly Button viewDump = new Button();
    private readonly Button saveCopy = new Button();
    private readonly Button openExistingTool = new Button();
    private string dumpPath;
    private string dumpSha256;

    internal CemServiceCenterDialog(VehicleResolution vehicle)
    {
        selected = vehicle;
        Text = "CEM Service Center · verified tools";
        StartPosition = FormStartPosition.CenterParent;
        ClientSize = new Size(720, 480);
        MinimumSize = new Size(610, 390);
        Font = new Font("Segoe UI", 9.5f);

        var heading = new Label {
            Dock = DockStyle.Top, Height = 69, Padding = new Padding(14, 9, 14, 2),
            Text = selected == null ?
                "Choose model and year in Volvo Suite to route a live CEM tool. Local dump verification is available below." :
                selected.Model + " " + selected.ModelYear.ToString(CultureInfo.InvariantCulture) +
                " · " + selected.Platform + "\n" + selected.Note
        };
        var tabs = new TabControl { Dock = DockStyle.Fill };
        tabs.TabPages.Add(BuildDumpPage());
        tabs.TabPages.Add(BuildToolsPage());
        Controls.Add(tabs);
        Controls.Add(heading);
    }

    private TabPage BuildDumpPage()
    {
        var page = new TabPage("Verified dump backup") {
            BackColor = Color.White, Padding = new Padding(16) };
        var description = new Label {
            Text = "Open an existing dump, calculate its SHA-256, inspect it, or save a hash-checked copy. No CEM command is sent.",
            Location = new Point(17, 16), Size = new Size(655, 48) };
        var choose = new Button { Text = "Open dump…",
            Location = new Point(17, 77), Size = new Size(135, 35) };
        choose.Click += delegate { ChooseDump(); };
        viewDump.Text = "View verified hex";
        viewDump.Location = new Point(162, 77);
        viewDump.Size = new Size(150, 35);
        viewDump.Enabled = false;
        viewDump.Click += delegate { ViewDump(); };
        saveCopy.Text = "Save verified copy…";
        saveCopy.Location = new Point(322, 77);
        saveCopy.Size = new Size(175, 35);
        saveCopy.Enabled = false;
        saveCopy.Click += delegate { SaveCopy(); };
        dumpDetails.Text = "No dump selected.";
        dumpDetails.Location = new Point(17, 132);
        dumpDetails.Size = new Size(655, 185);
        dumpDetails.Anchor = AnchorStyles.Top | AnchorStyles.Left |
            AnchorStyles.Right;
        dumpDetails.AutoEllipsis = true;
        page.Controls.AddRange(new Control[] {
            description, choose, viewDump, saveCopy, dumpDetails });
        return page;
    }

    private TabPage BuildToolsPage()
    {
        var page = new TabPage("Current CEM tools") {
            BackColor = Color.White, Padding = new Padding(16) };
        var label = new Label {
            Location = new Point(17, 16), Size = new Size(655, 135),
            Text = selected == null ?
                "Select a verified Volvo model and year in the main window first." :
                selected.Supported ?
                "Open the existing " + selected.Platform +
                (selected.Platform == VolvoPlatform.P2 && selected.HsCanBaud == 250000 ?
                    " known-PIN V200 helper" : " tool") +
                ". Its own live identity and authorization checks still apply.\n\n" +
                "Key programming, CCF writes, and clone writes are not available in this build." :
                selected.Note + "\nNo P1/P2/P3 tool is available for this selection."
        };
        openExistingTool.Text = "Open existing platform tool";
        openExistingTool.Location = new Point(17, 165);
        openExistingTool.Size = new Size(250, 37);
        openExistingTool.Enabled = selected != null && selected.Supported;
        openExistingTool.Click += delegate { DialogResult = DialogResult.OK; };
        page.Controls.Add(label);
        page.Controls.Add(openExistingTool);
        return page;
    }

    private void ChooseDump()
    {
        using (var picker = new OpenFileDialog {
            Title = "Choose an existing CEM dump", Filter =
                "Binary files (*.bin)|*.bin|All files (*.*)|*.*",
            CheckFileExists = true })
        {
            if (picker.ShowDialog(this) != DialogResult.OK) return;
            try
            {
                string selectedPath = Path.GetFullPath(picker.FileName);
                string hash = VerifiedDumpExporter.Sha256File(selectedPath);
                long size = new FileInfo(selectedPath).Length;
                dumpPath = selectedPath;
                dumpSha256 = hash;
                dumpDetails.Text = "File: " + selectedPath + "\nBytes: " +
                    size.ToString("N0", CultureInfo.InvariantCulture) +
                    "\nSHA-256: " + hash +
                    "\nThis hash verifies a local copy; it does not prove the CEM read is complete.";
                viewDump.Enabled = true;
                saveCopy.Enabled = true;
            }
            catch (Exception error)
            {
                dumpPath = null;
                dumpSha256 = null;
                viewDump.Enabled = false;
                saveCopy.Enabled = false;
                MessageBox.Show(this, error.Message, "Dump verification failed",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }
    }

    private void ViewDump()
    {
        try { VerifiedDumpHexDialog.ShowDump(this, dumpPath,
            "CEM dump", dumpSha256); }
        catch (Exception error)
        {
            MessageBox.Show(this, error.Message, "Dump changed",
                MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    private void SaveCopy()
    {
        using (var picker = new SaveFileDialog {
            Title = "Save SHA-256 verified dump copy", Filter =
                "Binary files (*.bin)|*.bin|All files (*.*)|*.*",
            FileName = Path.GetFileName(dumpPath), OverwritePrompt = true })
        {
            if (picker.ShowDialog(this) != DialogResult.OK) return;
            try
            {
                VerifiedDumpExporter.Export(dumpPath, picker.FileName,
                    dumpSha256, true);
                MessageBox.Show(this, "Verified copy saved:\n" +
                    picker.FileName, "CEM dump", MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
            }
            catch (Exception error)
            {
                MessageBox.Show(this, error.Message,
                    "Verified copy not saved", MessageBoxButtons.OK,
                    MessageBoxIcon.Error);
            }
        }
    }
}
