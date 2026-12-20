// Local ESP32-S3 firmware updater. The guard is read-only and runs before esptool.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.IO.Ports;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using System.Web.Script.Serialization;

internal sealed class EspFlashDialog : Form
{
    private const string FlashScriptResource = "VolvoSuite.EspFlash.ps1";
    private const string FirmwareManifestResource = "VolvoSuite.Firmware.Manifest.txt";
    private const string FirmwareAppResource = "VolvoSuite.Firmware.App.bin";
    private const string FirmwareBootResource = "VolvoSuite.Firmware.Bootloader.bin";
    private const string FirmwarePartitionResource = "VolvoSuite.Firmware.PartitionTable.bin";
    private const string FirmwareCacheVersion = "v60.9.1-esp-v60.1-";
    private const string AppImage = "ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin";
    private const string AppHash = "1C8ACBF3DA521E7B85C8A07E49C33ED2605CEF83A996E07AB2AD4B138BBBFF23";
    private const string BootHash = "A68A437186741DF6C069CC74A5DD14B3D180DCBF2A5FEA9F6E81186DA01FA1EF";
    private const string PartitionHash = "7F00B6C042A89B15B0CAC534F82ED988CAF29278FF5700B0C511EB1B5BB7C820";
    private readonly ComboBox ports = new ComboBox();
    private readonly TextBox firmwarePath = new TextBox();
    private readonly Button browseFirmware = new Button();
    private readonly RadioButton appOnly = new RadioButton();
    private readonly RadioButton fullFactory = new RadioButton();
    private readonly CheckBox isolated = new CheckBox();
    private readonly CheckBox blankBoard = new CheckBox();
    private readonly Button flash = new Button();
    private readonly TextBox log = new TextBox();
    private readonly Label state = new Label();
    private bool flashing;
    private string firmwareRoot;
    private static string embeddedPackageError;
    private readonly JavaScriptSerializer json = new JavaScriptSerializer();

    internal EspFlashDialog()
    {
        Text = "Flash / Update ESP32-S3";
        ClientSize = new Size(700, 591);
        MinimumSize = new Size(580, 535);
        StartPosition = FormStartPosition.CenterParent;
        Font = new Font("Segoe UI", 10f);
        AutoScaleMode = AutoScaleMode.Dpi;
        var portLabel = new Label { Text = "ESP32-S3 USB COM port", AutoSize = true,
            Location = new Point(20, 18) };
        ports.Location = new Point(20, 45);
        ports.Size = new Size(475, 30);
        ports.DropDownStyle = ComboBoxStyle.DropDownList;
        var refresh = new Button { Text = "Refresh", Location = new Point(507, 43),
            Size = new Size(95, 31) };
        refresh.Click += delegate { RefreshPorts(); };
        var firmwareLabel = new Label { Text = "Verified v60.1 ESP firmware (bundled or selected folder)", AutoSize = true,
            Location = new Point(20, 88) };
        firmwarePath.Location = new Point(20, 112);
        firmwarePath.Size = new Size(542, 29);
        firmwarePath.ReadOnly = true;
        firmwarePath.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        browseFirmware.Text = "Browse...";
        browseFirmware.Location = new Point(574, 111);
        browseFirmware.Size = new Size(101, 31);
        browseFirmware.Anchor = AnchorStyles.Top | AnchorStyles.Right;
        browseFirmware.Click += delegate { BrowseFirmware(); };
        appOnly.Text = "Update app only at 0x10000 — backs up app/NVS; first boot may update NVS";
        appOnly.Location = new Point(20, 153);
        appOnly.Size = new Size(655, 29);
        appOnly.Checked = true;
        fullFactory.Text = "Full factory flash — bootloader, partition table and app (blank board only)";
        fullFactory.Location = new Point(20, 188);
        fullFactory.Size = new Size(655, 29);
        isolated.Text = "CEM power is OFF; CANH/CANL are disconnected; USB and FRAM remain powered.";
        isolated.Location = new Point(20, 229);
        isolated.Size = new Size(655, 30);
        blankBoard.Text = "For full factory flash: this is a blank board with no saved data to preserve.";
        blankBoard.Location = new Point(20, 263);
        blankBoard.Size = new Size(655, 30);
        flash.Text = "Check idle & flash";
        flash.Location = new Point(20, 306);
        flash.Size = new Size(160, 36);
        flash.Click += delegate { StartFlash(); };
        state.Text = "Select a verified firmware package and stop/disarm search first.";
        state.Location = new Point(194, 311);
        state.Size = new Size(480, 34);
        state.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        log.Location = new Point(20, 358);
        log.Size = new Size(655, 214);
        log.Anchor = AnchorStyles.Top | AnchorStyles.Bottom | AnchorStyles.Left | AnchorStyles.Right;
        log.Multiline = true;
        log.ScrollBars = ScrollBars.Vertical;
        log.ReadOnly = true;
        log.Font = new Font("Consolas", 9f);
        log.BackColor = Color.FromArgb(18, 26, 36);
        log.ForeColor = Color.FromArgb(221, 234, 246);
        Controls.AddRange(new Control[] { portLabel, ports, refresh, firmwareLabel,
            firmwarePath, browseFirmware, appOnly,
            fullFactory, isolated, blankBoard, flash, state, log });
        RefreshPorts();
        firmwareRoot = FindFirmwarePackageRoot();
        firmwarePath.Text = firmwareRoot ?? "No verified package found. Select an extracted VolvoSuite folder.";
        if (firmwareRoot != null && embeddedPackageError == null)
            state.Text = "Bundled ESP firmware verified and loaded. Stop/disarm search before flashing.";
        if (firmwareRoot == null && !String.IsNullOrEmpty(embeddedPackageError)) {
            state.Text = "Bundled firmware unavailable. Select a verified folder.";
            log.Text = embeddedPackageError + Environment.NewLine;
        }
        FormClosing += delegate(object sender, FormClosingEventArgs e) {
            if (flashing) {
                e.Cancel = true;
                MessageBox.Show(this, "Wait for flash and readback verification to finish.",
                    "Firmware update running", MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
            }
        };
    }

    private void RefreshPorts()
    {
        string prior = ports.Text;
        string[] names = SerialPort.GetPortNames();
        Array.Sort(names, StringComparer.OrdinalIgnoreCase);
        ports.Items.Clear();
        foreach (string name in names) ports.Items.Add(name);
        if (Array.IndexOf(names, prior) >= 0) ports.SelectedItem = prior;
        else if (names.Length > 0) ports.SelectedIndex = 0;
    }

    private void BrowseFirmware()
    {
        using (var picker = new FolderBrowserDialog {
            Description = "Select the extracted VolvoSuite folder containing DIY\\SHA256SUMS.txt",
            ShowNewFolderButton = false,
            SelectedPath = firmwareRoot ?? Application.StartupPath
        }) {
            if (picker.ShowDialog(this) != DialogResult.OK) return;
            string selected = picker.SelectedPath;
            string reason;
            if (!TryVerifyFirmwarePackageRoot(selected, out reason)) {
                MessageBox.Show(this, reason, "Firmware package not verified",
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }
            firmwareRoot = Path.GetFullPath(selected);
            firmwarePath.Text = firmwareRoot;
            state.Text = "Firmware package verified. Stop/disarm search before flashing.";
        }
    }

    private static string[] DirectChildren(string folder)
    {
        try { return Directory.Exists(folder) ? Directory.GetDirectories(folder) : new string[0]; }
        catch (IOException) { return new string[0]; }
        catch (UnauthorizedAccessException) { return new string[0]; }
    }

    private static string FindFirmwarePackageRoot()
    {
        var candidates = new List<string> { Application.StartupPath };
        string pictures = Environment.GetFolderPath(Environment.SpecialFolder.MyPictures);
        string downloads = Path.Combine(Environment.GetFolderPath(
            Environment.SpecialFolder.UserProfile), "Downloads");
        foreach (string parent in new[] { pictures, downloads }) {
            candidates.Add(parent);
            candidates.AddRange(DirectChildren(parent));
        }
        return FindFirmwarePackageRootFromCandidates(Path.Combine(
            SuiteAccess.DataRoot, "firmware-packages"), candidates);
    }

    internal static string FindFirmwarePackageRootFromCandidates(
        string embeddedCacheParent, IEnumerable<string> candidates)
    {
        embeddedPackageError = null;
        try {
            string embedded = ExtractEmbeddedFirmwarePackage(embeddedCacheParent);
            if (embedded != null) return embedded;
        } catch (IOException error) { embeddedPackageError = error.Message; }
          catch (UnauthorizedAccessException error) { embeddedPackageError = error.Message; }
          catch (InvalidOperationException error) { embeddedPackageError = error.Message; }
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (string candidate in candidates) {
            if (String.IsNullOrWhiteSpace(candidate) || !seen.Add(candidate)) continue;
            string reason;
            if (TryVerifyFirmwarePackageRoot(candidate, out reason)) return Path.GetFullPath(candidate);
        }
        return null;
    }

    private static void CopyEmbeddedFirmware(Assembly assembly, string resource, string file)
    {
        using (Stream input = assembly.GetManifestResourceStream(resource)) {
            if (input == null) throw new InvalidOperationException(
                "The embedded ESP firmware resource is missing: " + resource);
            using (var output = new FileStream(file, FileMode.CreateNew,
                    FileAccess.Write, FileShare.None)) input.CopyTo(output);
        }
    }

    internal static string ExtractEmbeddedFirmwarePackage(string cacheParent)
    {
        if (String.IsNullOrWhiteSpace(cacheParent))
            throw new ArgumentException("A firmware cache directory is required.", "cacheParent");
        string parent = Path.GetFullPath(cacheParent);
        string baseName = FirmwareCacheVersion + AppHash.Substring(0, 12);
        string reason;
        for (int slot = 0; slot < 10; ++slot) {
            string name = baseName + (slot == 0 ? "" : "-repair-" + slot);
            string destination = Path.Combine(parent, name);
            if (TryVerifyFirmwarePackageRoot(destination, out reason)) return destination;
            if (Directory.Exists(destination) || File.Exists(destination)) continue;
            Directory.CreateDirectory(parent);
            string stage = Path.Combine(parent, ".staging-" + Guid.NewGuid().ToString("N"));
            try {
                string diy = Path.Combine(stage, "DIY");
                string firmware = Path.Combine(diy, "firmware");
                Directory.CreateDirectory(firmware);
                Assembly assembly = Assembly.GetExecutingAssembly();
                CopyEmbeddedFirmware(assembly, FirmwareManifestResource,
                    Path.Combine(diy, "SHA256SUMS.txt"));
                CopyEmbeddedFirmware(assembly, FirmwareAppResource,
                    Path.Combine(firmware, AppImage));
                CopyEmbeddedFirmware(assembly, FirmwareBootResource,
                    Path.Combine(firmware, "bootloader.bin"));
                CopyEmbeddedFirmware(assembly, FirmwarePartitionResource,
                    Path.Combine(firmware, "partition-table.bin"));
                if (!TryVerifyFirmwarePackageRoot(stage, out reason))
                    throw new InvalidOperationException(
                        "The embedded ESP firmware failed SHA-256 validation: " + reason);
                try { Directory.Move(stage, destination); }
                catch (IOException) {
                    if (TryVerifyFirmwarePackageRoot(destination, out reason))
                        return destination;
                    if (Directory.Exists(destination) || File.Exists(destination)) continue;
                    throw;
                }
                return destination;
            } finally {
                try {
                    if (Directory.Exists(stage)) Directory.Delete(stage, true);
                } catch (IOException) { }
                  catch (UnauthorizedAccessException) { }
            }
        }
        throw new IOException("No unused verified ESP firmware cache directory is available.");
    }

    private static string Sha256(string file)
    {
        using (var sha = SHA256.Create())
        using (var input = File.OpenRead(file))
            return BitConverter.ToString(sha.ComputeHash(input)).Replace("-", "");
    }

    private static bool ManifestContains(string manifest, string relative, string hash)
    {
        int matches = 0;
        foreach (string line in File.ReadAllLines(manifest)) {
            int separator = line.IndexOfAny(new[] { ' ', '\t' });
            if (separator < 0) continue;
            string listedPath = line.Substring(separator).Trim().Replace('\\', '/');
            if (!String.Equals(listedPath, relative, StringComparison.Ordinal)) continue;
            if (!String.Equals(line.Substring(0, separator), hash,
                    StringComparison.OrdinalIgnoreCase)) return false;
            matches++;
        }
        return matches == 1;
    }

    internal static bool TryVerifyFirmwarePackageRoot(string root, out string reason)
    {
        reason = "Select an extracted VolvoSuite package folder containing DIY\\SHA256SUMS.txt and the v60.1 ESP image.";
        if (String.IsNullOrWhiteSpace(root)) return false;
        try {
            string diy = Path.Combine(root, "DIY");
            string manifest = Path.Combine(diy, "SHA256SUMS.txt");
            if (!File.Exists(manifest)) return false;
            var images = new[] {
                new[] { AppImage, AppHash },
                new[] { "bootloader.bin", BootHash },
                new[] { "partition-table.bin", PartitionHash }
            };
            foreach (string[] image in images) {
                string relative = "firmware/" + image[0];
                string file = Path.Combine(diy, "firmware", image[0]);
                if (!File.Exists(file)) {
                    reason = "The selected folder is missing " + relative + ".";
                    return false;
                }
                if (!ManifestContains(manifest, relative, image[1]) ||
                    !String.Equals(Sha256(file), image[1], StringComparison.OrdinalIgnoreCase)) {
                    reason = "Firmware SHA-256 verification failed for " + relative + ".";
                    return false;
                }
            }
            reason = "Firmware package verified.";
            return true;
        } catch (IOException error) { reason = error.Message; }
          catch (UnauthorizedAccessException error) { reason = error.Message; }
          catch (ArgumentException error) { reason = error.Message; }
        return false;
    }

    internal static string ExtractFlashScript()
    {
        using (Stream source = Assembly.GetExecutingAssembly().GetManifestResourceStream(
                FlashScriptResource)) {
            if (source == null) throw new InvalidOperationException(
                "The embedded ESP flasher script is missing from this VolvoSuite build.");
            string folder = Path.Combine(SuiteAccess.DataRoot, "flash-helper",
                Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string script = Path.Combine(folder, "EspFlash.ps1");
            using (var target = new FileStream(script, FileMode.CreateNew,
                    FileAccess.Write, FileShare.None)) source.CopyTo(target);
            return script;
        }
    }

    private void Append(string line)
    {
        if (IsDisposed || !IsHandleCreated) return;
        if (InvokeRequired) { BeginInvoke((MethodInvoker)delegate { Append(line); }); return; }
        if (String.IsNullOrEmpty(line)) return;
        log.AppendText(line + Environment.NewLine);
        if (line.Length < 120) state.Text = line;
    }

    private void Finish(string message, bool success)
    {
        if (IsDisposed || !IsHandleCreated) return;
        if (InvokeRequired) {
            BeginInvoke((MethodInvoker)delegate { Finish(message, success); }); return;
        }
        Append(message);
        state.Text = message;
        state.ForeColor = success ? Color.FromArgb(20, 113, 69) : Color.DarkRed;
        flashing = false;
        flash.Enabled = true;
        ports.Enabled = true;
        browseFirmware.Enabled = true;
        appOnly.Enabled = true;
        fullFactory.Enabled = true;
    }

    private void StartFlash()
    {
        if (flashing) return;
        if (String.IsNullOrEmpty(ports.Text)) {
            MessageBox.Show(this, "Select an ESP USB COM port.", "COM port required");
            return;
        }
        if (!isolated.Checked) {
            MessageBox.Show(this, "Turn off CEM power and disconnect CANH/CANL before flashing.",
                "Isolate the CEM", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        if (fullFactory.Checked && !blankBoard.Checked) {
            MessageBox.Show(this, "Full factory flash is for a blank board. Confirm that no saved data must be preserved.",
                "Confirm blank board", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        string selectedPort = ports.Text;
        string mode = appOnly.Checked ? "AppOnly" : "FullFactory";
        string selectedRoot = firmwareRoot;
        string packageError;
        if (!TryVerifyFirmwarePackageRoot(selectedRoot, out packageError)) {
            MessageBox.Show(this, packageError,
                "Firmware update", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return;
        }
        flashing = true;
        flash.Enabled = false;
        ports.Enabled = false;
        browseFirmware.Enabled = false;
        appOnly.Enabled = false;
        fullFactory.Enabled = false;
        state.ForeColor = Color.FromArgb(30, 49, 67);
        Append("Checking live ESP status before any reset or write...");
        ThreadPool.QueueUserWorkItem(delegate {
            try {
                CheckIdle(selectedPort, mode == "FullFactory");
                Append("The ESP is idle. Starting verified " + mode + " update...");
                RunScript(selectedRoot, selectedPort, mode);
            } catch (Exception error) {
                Finish("Flash blocked or failed: " + error.Message, false);
            }
        });
    }

    private static string Quoted(string value)
    {
        return "\"" + value.Replace("\"", "\\\"") + "\"";
    }

    private void RunScript(string root, string port, string mode)
    {
        string script = ExtractFlashScript();
        try {
            var info = new ProcessStartInfo("powershell.exe",
                "-NoProfile -ExecutionPolicy Bypass -File " + Quoted(script) +
                " -Port " + Quoted(port) + " -Mode " + Quoted(mode) +
                " -FirmwareRoot " + Quoted(root) +
                (mode == "FullFactory" ? " -BlankBoardConfirmed" : "")) {
                UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true,
                WorkingDirectory = root
            };
            using (var child = new Process { StartInfo = info }) {
                child.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e) {
                    if (e.Data != null) Append(e.Data);
                };
                child.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e) {
                    if (e.Data != null) Append(e.Data);
                };
                if (!child.Start()) throw new InvalidOperationException("Could not start the flasher.");
                child.BeginOutputReadLine();
                child.BeginErrorReadLine();
                child.WaitForExit();
                int code = child.ExitCode;
                if (code != 0) throw new IOException("Flasher exited with code " + code +
                    ". Review the progress log before reconnecting the CEM.");
            }
        } finally {
            try { Directory.Delete(Path.GetDirectoryName(script), true); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        Finish("Firmware update and SHA-256 readback verification complete.", true);
    }

    private void CheckIdle(string portName, bool blankBoardMode)
    {
        using (var port = new SerialPort(portName, 115200, Parity.None, 8, StopBits.One)) {
            port.DtrEnable = false;
            port.RtsEnable = false;
            port.NewLine = "\n";
            port.Encoding = Encoding.ASCII;
            port.WriteTimeout = 1500;
            try { port.Open(); }
            catch (UnauthorizedAccessException) {
                throw new InvalidOperationException("COM port " + portName +
                    " is in use. Close the ESP monitor or other serial app, then retry.");
            }
            port.DiscardInBuffer();
            Dictionary<string, object> status;
            try { status = Query(port, "status", 4000); }
            catch (TimeoutException) {
                if (!blankBoardMode || String.Equals(portName, "COM14",
                    StringComparison.OrdinalIgnoreCase)) throw;
                Append("No installed Volvo app replied. Proceeding only as a confirmed blank board.");
                return;
            }
            AssertIdleReply(status, "status");
            if (blankBoardMode) throw new InvalidOperationException(
                "An installed Volvo app replied. Full factory flash is for a blank board only; use App Only.");
            string platform = JsonText(status, "platform");
            if (platform == "p2") {
                var p2 = Query(port, "p2status", 4000);
                AssertIdleReply(p2, "p2status");
                if (Bool(p2, "autoResume"))
                    throw new InvalidOperationException(
                        "P2 search or auto-resume is active. Stop and disarm it before flashing.");
            } else if (platform == "p1") {
                AssertP1Idle(Query(port, "p1status", 4000));
            } else if (platform == "p3") {
                if (Bool(status, "armed"))
                    throw new InvalidOperationException(
                        "P3 auto-resume is armed. Stop and disarm it before flashing.");
                var e2 = Query(port, "e2status", 4000);
                AssertIdleReply(e2, "e2status");
            } else {
                throw new InvalidOperationException("ESP platform status is unknown; flash guard cannot verify idle state.");
            }
        }
    }

    private Dictionary<string, object> Query(SerialPort port, string op, int timeoutMs)
    {
        port.WriteLine("{\"op\":\"" + op + "\"}");
        var watch = Stopwatch.StartNew();
        while (watch.ElapsedMilliseconds < timeoutMs) {
            port.ReadTimeout = Math.Max(1, Math.Min(500,
                timeoutMs - (int)watch.ElapsedMilliseconds));
            string line;
            try { line = port.ReadLine(); }
            catch (TimeoutException) { continue; }
            if (!line.TrimStart().StartsWith("{", StringComparison.Ordinal)) continue;
            try {
                var reply = json.Deserialize<Dictionary<string, object>>(line);
                if (MatchingReply(reply, op)) return reply;
            } catch (ArgumentException) { }
              catch (InvalidOperationException) { }
        }
        throw new TimeoutException("No usable " + op + " response from " + port.PortName +
            ". The board may be busy or disconnected.");
    }

    internal static bool MatchingReply(Dictionary<string, object> reply, string op)
    {
        return reply != null && JsonText(reply, "op") == op;
    }

    internal static void AssertIdleReply(Dictionary<string, object> reply, string op)
    {
        if (Busy(reply)) throw new InvalidOperationException(
            "An ESP search or read is running/stopping. Stop it normally before flashing.");
        string error = JsonText(reply, "error");
        if (String.IsNullOrEmpty(error)) return;
        bool checkpointNotice = (op == "status" || op == "p1status") &&
            JsonText(reply, "platform") == "p1" &&
            error == "p1_depth_checkpoint_present";
        if (!checkpointNotice && !IdleP1DepthInitFault(reply, op))
            throw new InvalidOperationException("ESP " + op + " returned: " + error);
    }

    internal static void AssertP1Idle(Dictionary<string, object> reply)
    {
        AssertIdleReply(reply, "p1status");
        if (JsonText(reply, "platform") != "p1")
            throw new InvalidOperationException("P1 status did not confirm the P1 platform.");
        long dumpTotal;
        if (!Int64.TryParse(JsonText(reply, "dumpTotal"), NumberStyles.Integer,
                CultureInfo.InvariantCulture, out dumpTotal) || dumpTotal < 0)
            throw new InvalidOperationException("P1 status did not confirm a valid dump length.");
        if (!String.IsNullOrEmpty(JsonText(reply, "dumpKind")) || dumpTotal > 0)
            throw new InvalidOperationException("A P1 memory read is active. Stop safely before flashing.");
    }

    private static bool IdleP1DepthInitFault(Dictionary<string, object> reply, string op)
    {
        if (op != "status" && op != "p1status") return false;
        if (JsonText(reply, "platform") != "p1" ||
            JsonText(reply, "state") != "error" ||
            JsonText(reply, "search") != "idle" ||
            JsonText(reply, "depthSearchState") != "error") return false;
        string error = JsonText(reply, "error");
        if (error != "p1_depth_worker_create_failed" &&
            error != "p1_depth_checkpoint_begin_failed" &&
            error != "p1_depth_checkpoint_record_invalid" &&
            error != "p1_depth_beam_clear_failed" &&
            error != "p1_depth_tree_clear_failed" &&
            error != "p1_depth_journal_begin_failed") return false;
        object canReady, rmtReady, programmingMode;
        if (!reply.TryGetValue("canReady", out canReady) ||
            !reply.TryGetValue("rmtReady", out rmtReady) ||
            !reply.TryGetValue("programmingMode", out programmingMode) ||
            !(canReady is bool) || !(rmtReady is bool) ||
            !(programmingMode is bool) || (bool)canReady || (bool)rmtReady ||
            (bool)programmingMode || !reply.ContainsKey("dumpKind") ||
            !String.IsNullOrEmpty(JsonText(reply, "dumpKind"))) return false;
        long dumpTotal;
        return reply.ContainsKey("dumpTotal") &&
            Int64.TryParse(JsonText(reply, "dumpTotal"), NumberStyles.Integer,
                CultureInfo.InvariantCulture, out dumpTotal) && dumpTotal == 0;
    }

    private static string JsonText(Dictionary<string, object> row, string key)
    {
        object value;
        return row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }

    private static bool Bool(Dictionary<string, object> row, string key)
    {
        object value;
        return row.TryGetValue(key, out value) && value is bool && (bool)value;
    }

    private static bool Busy(Dictionary<string, object> row)
    {
        string search = JsonText(row, "search");
        string state = JsonText(row, "state");
        string searchState = JsonText(row, "searchState");
        string depthState = JsonText(row, "depthSearchState");
        return search == "running" || state == "running" ||
            state == "searching" || state == "stopping" ||
            searchState == "starting" || searchState == "ranking" ||
            searchState == "sweeping" || searchState == "stopping" ||
            searchState == "running" || depthState == "starting" ||
            depthState == "ranking" || depthState == "sweeping" ||
            depthState == "stopping" || depthState == "running" ||
            !String.IsNullOrEmpty(JsonText(row, "dumpKind")) ||
            Bool(row, "running") || Bool(row, "canReady") ||
            Bool(row, "rmtReady") || Bool(row, "programmingMode");
    }
}
