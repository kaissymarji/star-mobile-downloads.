// Embedded status monitor. Polling stays on the USB host side; animation is local.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.IO.Ports;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using System.Web.Script.Serialization;
using VolvoSuiteVisuals;

internal sealed class EspMonitorDialog : Form
{
    private readonly string requestedPlatform;
    private readonly Action openP2Reset;
    private readonly ComboBox ports = new ComboBox();
    private readonly Button connect = new Button();
    private readonly Button p2Identify = new Button();
    private readonly Button start = new Button();
    private readonly Button p1Resume = new Button();
    private readonly Button restoreP1 = new Button();
    private readonly Button p1BranchNext = new Button();
    private readonly Button stop = new Button();
    private readonly Button reveal = new Button();
    private readonly Button reset = new Button();
    private readonly Button restoreP2 = new Button();
    private readonly Button readEeprom = new Button();
    private readonly Button readFlash = new Button();
    private readonly Button knownPin = new Button();
    private readonly Button p1Handoff = new Button();
    private readonly ProgressBar p1DumpProgress = new ProgressBar();
    private readonly Label p1DumpPercent = new Label();
    private readonly Label summary = new Label();
    private readonly Label activePacing = new Label();
    private readonly ComboBox pacingChoice = new ComboBox();
    private readonly Button applyPacing = new Button();
    private readonly ComboBox p1ConnectionChoice = new ComboBox();
    private readonly Label p1ConnectionStatus = new Label();
    private readonly ComboBox p1ShuffleChoice = new ComboBox();
    private readonly TextBox p1ShuffleInput = new TextBox();
    private readonly Label p1ShuffleStatus = new Label();
    private readonly Button p1ApplyShuffle = new Button();
    private readonly Button p1ApplyMode = new Button();
    private readonly Button p1Identify = new Button();
    private readonly TextBox p1Module = new TextBox();
    private readonly ComboBox p1DepthChoice = new ComboBox();
    private readonly Label p1DepthStatus = new Label();
    private readonly PinTumblerControl tumbler = new PinTumblerControl();
    private readonly System.Windows.Forms.Timer pollTimer = new System.Windows.Forms.Timer();
    private readonly JavaScriptSerializer json = new JavaScriptSerializer();
    private readonly ModuleHistory history = new ModuleHistory(SuiteAccess.DataRoot);
    private readonly P1DepthRankArchiver p1RankArchiver;
    private readonly object portLock = new object();
    private SerialPort port;
    private bool linkStatusUnknown;
    private bool polling;
    private bool closed;
    private string activePlatform = "";
    private string pacingPlatform = "";
    private bool pacingSupported;
    private bool p1SearchCapable;
    private bool p1DepthCapable;
    private bool p1DepthStopPending;
    private uint p1DepthSessionId;
    private string p1DepthConfirmedModule = "";
    private P1ReconnectWatch p1ReconnectWatch;
    private bool p1ReconnectPending;
    private bool p1ReconnectBusy;
    private int p1ReconnectAttempt;
    private bool p1DepthSavedPinAvailable;
    private bool p1DiagnosticBusy;
    private bool p1Running;
    private bool p1DumpBusy;
    private bool p1DumpCancel;
    private bool p1HasPin;
    private string p1HandoffPin;
    private uint p1Part;
    private uint p1AutoLabelPart;
    private string p1GeneratedToken = "";
    private string p1ConfirmedModuleToken = "";
    private long p1TotalElapsed;
    private Dictionary<string, object> p1ResumeStatus;
    private Dictionary<string, object> p1LastStatus;
    private Dictionary<string, object> p1TerminalFoundDepth;
    private Dictionary<string, object> p2ResumeStatus;
    private bool p2ResumeBusy;
    private bool p2Running;
    private Dictionary<string, object> p1RankOriginStatus;
    private P1BranchPlan p1BranchPlan;
    private bool p1BranchBusy;

    internal EspMonitorDialog(string platform, Action resetCallback)
    {
        requestedPlatform = platform;
        p1RankArchiver = new P1DepthRankArchiver(history);
        openP2Reset = resetCallback;
        Text = "Volvo Suite | Live ESP monitor";
        ClientSize = new Size(930, requestedPlatform == "P1" ? 796 : 660);
        MinimumSize = new Size(650, requestedPlatform == "P1" ? 656 : 520);
        StartPosition = FormStartPosition.CenterParent;
        Font = new Font("Segoe UI", 10f);
        var top = new Panel { Dock = DockStyle.Top,
            Height = requestedPlatform == "P1" ? 296 : 136,
            BackColor = Color.FromArgb(235, 243, 251),
            AutoScroll = requestedPlatform == "P1" };
        var portLabel = new Label { Text = "ESP32-S3 USB port", Location = new Point(17, 13),
            AutoSize = true };
        ports.Location = new Point(17, 39);
        ports.Width = 165;
        ports.DropDownStyle = ComboBoxStyle.DropDownList;
        connect.Text = "Connect";
        connect.Location = new Point(194, 37);
        connect.Size = new Size(94, 32);
        connect.Click += delegate { ToggleConnection(); };
        var refresh = new Button { Text = "Refresh ports", Location = new Point(300, 37),
            Size = new Size(112, 32) };
        refresh.Click += delegate { RefreshPorts(); };
        summary.Text = requestedPlatform == "P1" ?
            "Connect P1, then Search for PIN. Every Start begins a fresh search on the live CEM." :
            "Connect to view live " + requestedPlatform + " ESP search telemetry.";
        summary.Location = new Point(requestedPlatform == "P2" ? 552 : 428, 31);
        summary.Size = new Size(requestedPlatform == "P2" ? 336 : 460, 47);
        summary.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        if (requestedPlatform == "P2") {
            p2Identify.Text = "Identify P2";
            p2Identify.Location = new Point(428, 37);
            p2Identify.Size = new Size(112, 32);
            p2Identify.Click += delegate { SendAction("p2identify"); };
            top.Controls.Add(p2Identify);
        }
        var pacingLabel = new Label { Text = "Search pacing", Location = new Point(17, 99),
            AutoSize = true };
        pacingChoice.Location = new Point(135, 92);
        pacingChoice.Width = 230;
        pacingChoice.DropDownStyle = ComboBoxStyle.DropDownList;
        applyPacing.Text = "Apply";
        applyPacing.Location = new Point(374, 91);
        applyPacing.Size = new Size(68, 32);
        applyPacing.Click += delegate { SendPacing(); };
        activePacing.Location = new Point(453, 98);
        activePacing.Size = new Size(445, 26);
        activePacing.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        activePacing.Font = new Font("Segoe UI", 10f, FontStyle.Bold);
        activePacing.Text = "Active: waiting for ESP";
        top.Controls.AddRange(new Control[] { portLabel, ports, connect, refresh, summary,
            pacingLabel, pacingChoice, applyPacing, activePacing });
        if (requestedPlatform == "P1") {
            var modeLabel = new Label { Text = "P1 connection", Location = new Point(17, 138),
                AutoSize = true };
            p1ConnectionChoice.Location = new Point(135, 132);
            p1ConnectionChoice.Width = 385;
            p1ConnectionChoice.DropDownStyle = ComboBoxStyle.DropDownList;
            p1ConnectionChoice.Items.AddRange(new object[] {
                "Bench Mode (Direct CEM Harness)",
                "OBD2 Mode (AKL · Ignition OFF Cold-Boot Catch — ESP32 Alone)" });
            p1ConnectionChoice.SelectedIndex = 0;
            p1ApplyMode.Text = "Apply mode";
            p1ApplyMode.Location = new Point(530, 131);
            p1ApplyMode.Size = new Size(105, 32);
            p1ApplyMode.Click += delegate { ApplyP1ConnectionMode(); };
            p1Identify.Text = "Identify P1";
            p1Identify.Location = new Point(644, 131);
            p1Identify.Size = new Size(112, 32);
            p1Identify.Click += delegate { SendAction("p1identify"); };
            p1ConnectionStatus.Location = new Point(17, 160);
            p1ConnectionStatus.Size = new Size(720, 22);
            p1ConnectionStatus.Text = "Connection: unconfirmed until ESP status";
            var moduleLabel = new Label { Text = "Module label", Location = new Point(766, 138),
                AutoSize = true };
            p1Module.Location = new Point(766, 160);
            p1Module.Width = 145;
            p1Module.MaxLength = 17;
            p1Module.CharacterCasing = CharacterCasing.Upper;
            var guidance = new Label {
                Text = "OBD2 AKL: ignition OFF, window down, doors latched. Connect ESP to pins 6/14; during the 30s catch window cycle the CEM +30 fuse or battery negative with a 13.2–13.6 V maintainer.",
                Location = new Point(17, 177), Size = new Size(735, 38),
                ForeColor = Color.FromArgb(68, 85, 105) };
            // Keep this guidance to the left of the fixed module-label field.
            guidance.Anchor = AnchorStyles.Top | AnchorStyles.Left;
            var shuffleLabel = new Label { Text = "Search order",
                Location = new Point(17, 226), AutoSize = true };
            p1ShuffleChoice.Location = new Point(135, 218);
            p1ShuffleChoice.Width = 194;
            p1ShuffleChoice.DropDownStyle = ComboBoxStyle.DropDownList;
            p1ShuffleChoice.Items.AddRange(new object[] {
                "Auto (part table)",
                "Custom six indices",
                "Standard P1 (0,1,2,3,4,5)",
                "Early P1 (2,4,5,0,3,1)" });
            p1ShuffleChoice.SelectedIndex = 0;
            p1ShuffleInput.Location = new Point(339, 220);
            p1ShuffleInput.Width = 137;
            p1ShuffleInput.Text = "";
            p1ShuffleInput.Enabled = false;
            p1ShuffleChoice.SelectedIndexChanged += delegate {
                p1ShuffleInput.Enabled = p1ShuffleChoice.SelectedIndex == 1;
                if (p1ShuffleChoice.SelectedIndex == 2)
                    p1ShuffleInput.Text = "0,1,2,3,4,5";
                else if (p1ShuffleChoice.SelectedIndex == 3)
                    p1ShuffleInput.Text = "2,4,5,0,3,1";
            };
            p1ApplyShuffle.Text = "Apply order";
            p1ApplyShuffle.Location = new Point(490, 218);
            p1ApplyShuffle.Size = new Size(108, 31);
            p1ApplyShuffle.Click += delegate { ApplyP1Shuffle(); };
            p1ShuffleStatus.Location = new Point(608, 226);
            p1ShuffleStatus.Size = new Size(290, 25);
            p1ShuffleStatus.Text = "Active order: waiting for ESP";
            var depthLabel = new Label { Text = "Rank depth", Location = new Point(17, 263),
                AutoSize = true };
            p1DepthChoice.Location = new Point(135, 255);
            p1DepthChoice.Width = 220;
            p1DepthChoice.DropDownStyle = ComboBoxStyle.DropDownList;
            p1DepthChoice.Items.AddRange(new object[] {
                "Auto (2 or 3)", "Force 3 ranked bytes", "Force 2 ranked bytes" });
            p1DepthChoice.SelectedIndex = 0;
            p1DepthChoice.Enabled = false;
            p1DepthStatus.Location = new Point(367, 260);
            p1DepthStatus.Size = new Size(526, 28);
            p1DepthStatus.Text = "Depth: waiting for ESP capability";
            top.Controls.AddRange(new Control[] { modeLabel, p1ConnectionChoice,
                p1ApplyMode, p1Identify, p1ConnectionStatus,
                moduleLabel, p1Module, guidance,
                shuffleLabel, p1ShuffleChoice, p1ShuffleInput,
                p1ApplyShuffle, p1ShuffleStatus, depthLabel,
                p1DepthChoice, p1DepthStatus });
        }
        var actions = new FlowLayoutPanel { Dock = DockStyle.Bottom,
            Height = requestedPlatform == "P1" ? 132 : 58,
            Padding = new Padding(12, 8, 8, 6), BackColor = Color.White,
            AutoScroll = requestedPlatform == "P1" };
        start.Text = requestedPlatform == "P1" ? "Start fresh P1 search" :
            requestedPlatform == "P2" ? "Resume P2 checkpoint" : "Start";
        start.Size = new Size(requestedPlatform == "P2" ? 186 : 145, 34);
        start.Click += delegate { StartSearch(); };
        p1Resume.Text = "Resume saved P1";
        p1Resume.Size = new Size(136, 34);
        p1Resume.Click += delegate {
            if (p1ResumeStatus != null &&
                Flag(p1ResumeStatus, "depthCheckpointBranchMode"))
                RunP1BranchNext();
            else RunP1Resume();
        };
        restoreP1.Text = "Restore P1 archive";
        restoreP1.Size = new Size(169, 34);
        restoreP1.Click += delegate { RunP1ArchiveRestore(); };
        p1BranchNext.Text = "Next ranked prefix";
        p1BranchNext.Size = new Size(156, 34);
        p1BranchNext.Click += delegate { RunP1BranchNext(); };
        stop.Text = requestedPlatform == "P1" ? "Stop / exit" : "Stop";
        stop.Size = new Size(112, 34);
        stop.Click += delegate {
            p1ReconnectPending = false;
            p1ReconnectWatch = null;
            if (p1DumpBusy) { p1DumpCancel = true;
                summary.Text = "Stopping P1 memory read safely..."; return; }
            if (activePlatform == "p1" && p1DepthCapable &&
                p1DepthSessionId != 0) { RunP1DepthStop(); return; }
            SendAction(activePlatform == "p2" ? "p2stop" :
            activePlatform == "p1" ? "p1stop" : "stop"); };
        reveal.Text = "Reveal saved PIN";
        reveal.Size = new Size(164, 34);
        reveal.Click += delegate {
            if (activePlatform == "p1" && p1DepthCapable &&
                p1DepthSessionId != 0) { RunP1DepthReveal(); return; }
            SendAction(activePlatform == "p2" ? "p2reveal" :
                activePlatform == "p1" ? "p1reveal" : "reveal");
        };
        reset.Text = "Reset & Start New P2";
        reset.Size = new Size(183, 34);
        reset.Click += delegate {
            Disconnect();
            Close();
            if (openP2Reset != null) openP2Reset();
        };
        restoreP2.Text = "Restore P2 archive";
        restoreP2.Size = new Size(169, 34);
        restoreP2.Click += delegate { RunP2ArchiveRestore(); };
        readEeprom.Text = "Save EEPROM 4 KB";
        readEeprom.Size = new Size(149, 34);
        readEeprom.Click += delegate { RunP1Dump("eeprom"); };
        readFlash.Text = "Read Full Flash";
        readFlash.Size = new Size(151, 34);
        readFlash.Click += delegate { RunP1Dump("flash"); };
        knownPin.Text = "Known PIN unlock";
        knownPin.Size = new Size(153, 34);
        knownPin.Click += delegate { RunP1KnownPinUnlock(); };
        p1Handoff.Text = "Copy PIN & open V200";
        p1Handoff.Size = new Size(193, 34);
        p1Handoff.Click += delegate { BeginP1Handoff(); };
        var dumpProgressPanel = new Panel { Width = 884, Height = 27,
            Margin = new Padding(3, 0, 3, 0) };
        p1DumpProgress.Minimum = 0;
        p1DumpProgress.Maximum = 10000;
        p1DumpProgress.Value = 0;
        p1DumpProgress.Style = ProgressBarStyle.Continuous;
        p1DumpProgress.SetBounds(0, 3, 715, 20);
        p1DumpProgress.Anchor = AnchorStyles.Top | AnchorStyles.Left |
            AnchorStyles.Right;
        p1DumpPercent.Text = "Dump progress: idle";
        p1DumpPercent.TextAlign = ContentAlignment.MiddleRight;
        p1DumpPercent.SetBounds(724, 1, 158, 24);
        p1DumpPercent.Anchor = AnchorStyles.Top | AnchorStyles.Right;
        dumpProgressPanel.Controls.AddRange(new Control[] {
            p1DumpProgress, p1DumpPercent });
        actions.Controls.AddRange(requestedPlatform == "P1" ?
            new Control[] { start, p1Resume, restoreP1, p1BranchNext, stop, reveal, readEeprom, readFlash,
                knownPin, p1Handoff, dumpProgressPanel } :
            new Control[] { start, stop, reveal, reset, restoreP2 });
        tumbler.Dock = DockStyle.Fill;
        Controls.Add(tumbler);
        Controls.Add(actions);
        Controls.Add(top);
        RefreshPorts();
        UpdateButtons();
        pollTimer.Interval = 1000;
        pollTimer.Tick += delegate { Poll(); };
        FormClosing += delegate { closed = true; pollTimer.Stop(); Disconnect(); };
    }

    private void RefreshPorts()
    {
        string previous = ports.Text;
        string[] names = SerialPort.GetPortNames();
        Array.Sort(names, StringComparer.OrdinalIgnoreCase);
        ports.Items.Clear();
        foreach (string name in names) ports.Items.Add(name);
        if (Array.IndexOf(names, previous) >= 0) ports.SelectedItem = previous;
        else if (names.Length > 0) ports.SelectedIndex = 0;
    }

    private void ToggleConnection()
    {
        if (port != null) {
            if (p1DumpBusy) { p1DumpCancel = true;
                summary.Text = "Stopping P1 memory read before disconnect...";
                return;
            }
            if (p1DiagnosticBusy) {
                summary.Text = "P1 timing audit is bounded and finishing safely...";
                return;
            }
            Disconnect(); return;
        }
        if (String.IsNullOrEmpty(ports.Text)) {
            MessageBox.Show(this, "Select the ESP USB COM port.", "Live monitor"); return;
        }
        try {
            var connected = new SerialPort(ports.Text, 115200, Parity.None, 8, StopBits.One) {
                DtrEnable = false, RtsEnable = false, NewLine = "\n",
                Encoding = Encoding.ASCII, WriteTimeout = 1500
            };
            connected.Open();
            connected.DiscardInBuffer();
            port = connected;
            connect.Text = "Disconnect";
            ports.Enabled = false;
            summary.Text = "Reading live status from " + port.PortName + "...";
            pollTimer.Start();
            Poll();
        } catch (Exception error) {
            Disconnect();
            MessageBox.Show(this, error.Message, "ESP connection", MessageBoxButtons.OK,
                MessageBoxIcon.Error);
        }
        UpdateButtons();
    }

    private void Disconnect()
    {
        bool searchMayBeRunning = p1Running || p2Running;
        // Closing the monitor must not stop an ESP worker. Remember only a
        // session that this process observed running and fully confirmed.
        p1ReconnectPending = !closed && p1Running &&
            p1ReconnectWatch != null;
        if (!p1ReconnectPending) p1ReconnectWatch = null;
        p1ReconnectBusy = false;
        ++p1ReconnectAttempt;
        pollTimer.Stop();
        lock (portLock) {
            if (port != null) { try { port.Dispose(); } catch (IOException) { } port = null; }
        }
        activePlatform = "";
        pacingPlatform = "";
        pacingSupported = false;
        linkStatusUnknown = false;
        p1SearchCapable = false;
        p1DepthCapable = false;
        p1DepthStopPending = false;
        p1DepthSessionId = 0;
        p1DepthConfirmedModule = "";
        p1DepthSavedPinAvailable = false;
        p1DepthChoice.Enabled = false;
        p1DepthStatus.Text = searchMayBeRunning && !closed ?
            "Depth: ESP status unknown; reconnect to confirm" :
            "Depth: waiting for ESP capability";
        p1Running = false;
        p1DumpBusy = false;
        p1DumpCancel = false;
        p1HasPin = false;
        p1Part = 0;
        p1AutoLabelPart = 0;
        p1Module.Clear();
        p1TotalElapsed = 0;
        if (requestedPlatform == "P1") p1ShuffleChoice.SelectedIndex = 0;
        p1ShuffleStatus.Text = "Active order: waiting for ESP";
        p1ConnectionStatus.Text = "Connection: unconfirmed until ESP status";
        p1ResumeStatus = null;
        p1LastStatus = null;
        p1TerminalFoundDepth = null;
        p2ResumeStatus = null;
        p2ResumeBusy = false;
        p2Running = false;
        p1RankOriginStatus = null;
        p1BranchPlan = null;
        p1BranchBusy = false;
        p1GeneratedToken = "";
        p1ConfirmedModuleToken = "";
        p1DiagnosticBusy = false;
        activePacing.Text = "Active: waiting for ESP";
        tumbler.SetPacingBadge("");
        connect.Text = "Connect";
        ports.Enabled = true;
        if (searchMayBeRunning && !closed) {
            summary.Text = "USB disconnected — ESP search state unknown; reconnect to confirm.";
            tumbler.SetStatusUnknown();
        } else tumbler.SetDisconnected();
        UpdateButtons();
    }

    private void Poll()
    {
        if (polling || port == null) return;
        polling = true;
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> status = null;
            Dictionary<string, object> depthStatus = null;
            string archiveError = null;
            Exception failure = null;
            try {
                lock (portLock) {
                    if (port != null) {
                        status = Query("status", 3500);
                        string seen = JsonText(status, "platform");
                        string requested = requestedPlatform.ToLowerInvariant();
                        bool running = JsonText(status, "search") == "running" ||
                            JsonText(status, "state") == "searching" ||
                            Flag(status, "e2Running");
                        if (seen != requested && !running &&
                            (requested == "p1" || requested == "p2" || requested == "p3")) {
                            Dictionary<string, object> selected = Query("platform", 5000,
                                "{\"op\":\"platform\",\"value\":\"" + requested + "\"}");
                            string error = JsonText(selected, "error");
                            if (!String.IsNullOrEmpty(error))
                                throw new InvalidOperationException(
                                    "Cannot select " + requested.ToUpperInvariant() +
                                    " on ESP: " + error);
                            status = Query("status", 3500);
                        }
                        if (JsonText(status, "platform") == "p1")
                            status = Query("p1status", 3500);
                        if (!FirmwareConfirmation.IsStatus(status,
                            requestedPlatform.ToLowerInvariant()))
                            throw new InvalidDataException(
                                "ESP status did not confirm the selected platform.");
                        try { history.Observe(status, JsonText(status, "platform")); }
                        catch (IOException) { /* USB monitoring remains available. */ }
                        catch (UnauthorizedAccessException) { }
                        uint depthSession;
                        if (P1DepthConfirmation.Capable(status) &&
                            UInt32.TryParse(JsonText(status, "depthSessionId"),
                                NumberStyles.None, CultureInfo.InvariantCulture,
                                out depthSession) && depthSession != 0) {
                            depthStatus = Query("p1depthstatus", 3500,
                                json.Serialize(new Dictionary<string, object> {
                                    {"op", "p1depthstatus"},
                                    {"sessionId", depthSession}
                                }));
                            try { history.Observe(depthStatus, "p1"); }
                            catch (IOException) { }
                            catch (UnauthorizedAccessException) { }
                            try {
                                if (!Flag(depthStatus, "branchMode")) {
                                    p1RankArchiver.Poll(depthStatus,
                                        delegate(uint session, int position,
                                                 int page, uint runGeneration,
                                                 uint runSeed) {
                                            var request =
                                                new Dictionary<string, object> {
                                                    {"op", "p1depthrankpage"},
                                                    {"sessionId", session},
                                                    {"position", position},
                                                    {"page", page}
                                                };
                                            if (runGeneration != 0) {
                                                request.Add("rankRunGeneration",
                                                    runGeneration);
                                                request.Add("rankRunSeed", runSeed);
                                            }
                                            return Query("p1depthrankpage", 3500,
                                                json.Serialize(request));
                                        });
                                }
                            } catch (Exception error) {
                                archiveError = error.Message;
                            }
                        }
                    }
                }
            }
            catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                polling = false;
                if (failure != null) {
                    linkStatusUnknown = true;
                    p2ResumeStatus = null;
                    summary.Text = "USB status lost — ESP search state unknown. " +
                        "Click Disconnect, then Connect to confirm. " + failure.Message;
                    activePacing.Text = "Active: UNCONFIRMED · refresh status";
                    p1ShuffleStatus.Text = "Active order: UNCONFIRMED";
                    p1ConnectionStatus.Text = "Connection: UNCONFIRMED";
                    p1DepthStatus.Text = "Depth: ESP status unknown; reconnect to confirm";
                    tumbler.SetStatusUnknown();
                    UpdateButtons();
                    return;
                }
                linkStatusUnknown = false;
                if (status != null) Display(status);
                Dictionary<string, object> depthForDisplay = depthStatus;
                if (P1DepthConfirmation.FoundOverridesGeneric(status,
                        p1TerminalFoundDepth) &&
                    !P1DepthConfirmation.ReadyForDirectActions(depthStatus))
                    depthForDisplay = p1TerminalFoundDepth;
                if (depthForDisplay != null) DisplayP1Depth(depthForDisplay);
                MaybeRecoverP1Watch(status, depthStatus);
                if (archiveError != null) summary.Text +=
                    " · Rank archive: " + archiveError;
                else if (p1RankArchiver.MissingPages > 0)
                    summary.Text += " · " + p1RankArchiver.MissingPages +
                        " rank evidence pages unavailable from ESP RAM";
            });
        });
    }

    private void MaybeRecoverP1Watch(Dictionary<string, object> status,
        Dictionary<string, object> depthStatus)
    {
        P1ReconnectWatch watch = p1ReconnectWatch;
        if (!p1ReconnectPending || watch == null || p1ReconnectBusy ||
            port == null || activePlatform != "p1") return;
        P1ReconnectDecision decision = watch.Decide(status, depthStatus);
        // The usual case is a live worker: reconnect is watch-only.
        if (decision == P1ReconnectDecision.Attach) {
            p1ReconnectPending = false;
            summary.Text = "Reconnected to the same running P1 search; no resume needed.";
            return;
        }
        if (decision == P1ReconnectDecision.Wait) return;
        if (decision == P1ReconnectDecision.Block) {
            p1ReconnectPending = false;
            p1ReconnectWatch = null;
            summary.Text = "ESP state differs from the watched P1 session. " +
                "Automatic resume was blocked; identify the module before starting.";
            UpdateButtons();
            return;
        }
        p1ReconnectPending = false;
        p1ReconnectBusy = true;
        int attempt = ++p1ReconnectAttempt;
        summary.Text = "USB reconnect interrupted the ESP search. " +
            "Re-identifying this CEM and checking the exact saved session...";
        UpdateButtons();
        ThreadPool.QueueUserWorkItem(delegate {
            Exception failure = null;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null)
                        throw new IOException("ESP disconnected.");
                    Dictionary<string, object> identity =
                        Query("p1identify", 45000);
                    if (!watch.MatchesIdentity(identity))
                        throw new InvalidOperationException(
                            "The live P1 part, observed ID1, or connection mode differs.");
                    Dictionary<string, object> ready =
                        Query("p1status", 3500);
                    if (!watch.MatchesReadyCheckpoint(ready))
                        throw new InvalidOperationException(
                            "The saved session, profile, or byte order differs.");
                    Dictionary<string, object> reply =
                        Query("p1depthresume", 150000,
                            json.Serialize(watch.ResumeCommand()));
                    if (!watch.MatchesResumeAck(reply))
                        throw new InvalidDataException(
                            "ESP did not confirm this exact P1 depth resume.");
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (attempt != p1ReconnectAttempt) return;
                p1ReconnectBusy = false;
                if (failure == null) {
                    p1DepthSessionId = watch.SessionId;
                    summary.Text = "The same P1 session resumed after USB reconnect. " +
                        "Waiting for live rank status...";
                } else {
                    p1ReconnectWatch = null;
                    summary.Text = "Automatic P1 reconnect blocked: " +
                        failure.Message + " Use manual Resume after checking the CEM.";
                }
                Poll();
                UpdateButtons();
            });
        });
    }

    private void Display(Dictionary<string, object> row)
    {
        activePlatform = JsonText(row, "platform");
        if (!String.Equals(activePlatform, requestedPlatform, StringComparison.OrdinalIgnoreCase)) {
            p2ResumeStatus = null;
            p2Running = false;
            tumbler.SetDisconnected();
            tumbler.SetPacingBadge("");
            pacingSupported = false;
            summary.Text = "ESP is set to " + activePlatform.ToUpperInvariant() +
                ". Stop its active search before switching to " +
                requestedPlatform + ".";
            UpdateButtons();
            return;
        }
        if (activePlatform == "p1" &&
            (JsonText(row, "op") == "p1status" ||
             JsonText(row, "op") == "p1depthstatus" ||
             JsonText(row, "op") == "p1identify"))
            p1LastStatus = row;
        string state = JsonText(row, "state");
        string mode = JsonText(row, "connMode");
        if (mode != "bench" && mode != "obd2") mode = "unconfirmed";
        p1ConnectionStatus.Text = mode == "unconfirmed" ?
            "Connection: UNCONFIRMED" :
            "Connection: " + mode.ToUpperInvariant() + " · ESP confirmed";
        RefreshPacingChoice(row);
        if (activePlatform == "p1") {
            p1ResumeStatus = FirmwareConfirmation.CanResumeP1Depth(row) ||
                FirmwareConfirmation.CanResumeP1(row) ||
                Flag(row, "depthCheckpointBranchMode") &&
                Flag(row, "depthCheckpointBranchResumable") ?
                row : null;
            p1SearchCapable = Flag(row, "p1SearchCapable");
            p1DepthCapable = P1DepthConfirmation.Capable(row);
            p1DepthStatus.Text = p1DepthCapable ?
                "Depth: waiting for session confirmation" :
                "Depth: legacy firmware · no depth control";
            uint echoedDepthSession;
            if (UInt32.TryParse(JsonText(row, "depthSessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out echoedDepthSession)) {
                if (echoedDepthSession != p1DepthSessionId) {
                    p1DepthConfirmedModule = "";
                    p1DepthSavedPinAvailable = false;
                    p1TerminalFoundDepth = null;
                }
                p1DepthSessionId = echoedDepthSession;
            } else if (!p1DepthCapable) {
                p1DepthSessionId = 0;
                p1DepthConfirmedModule = "";
                p1DepthSavedPinAvailable = false;
                p1TerminalFoundDepth = null;
            }
            p1Running = JsonText(row, "search") == "running" ||
                state == "catching_bootloader" ||
                p1DepthCapable && P1DepthConfirmation.Running(row);
            if (P1DepthConfirmation.FoundOverridesGeneric(row,
                    p1TerminalFoundDepth)) p1Running = false;
            p1DepthChoice.Enabled = p1DepthCapable &&
                (!p1Running || P1DepthConfirmation.FoundOverridesGeneric(
                    row, p1TerminalFoundDepth)) &&
                !p1DumpBusy && !p1DepthStopPending;
            p1HasPin = Flag(row, "hasPin");
            if (!p1ConnectionChoice.Focused && mode != "unconfirmed")
                p1ConnectionChoice.SelectedIndex = mode == "obd2" ? 1 : 0;
            long phaseNumber = (long)Number(row, "phase");
            bool found = p1DepthCapable ?
                P1DepthConfirmation.CurrentFound(row) :
                state == "found" || phaseNumber == 4 && Flag(row, "hasPin");
            bool exhausted = !found && (p1DepthCapable ?
                JsonText(row, "searchState") == "exhausted" :
                phaseNumber == 5 || state == "exhausted" ||
                    JsonText(row, "result") == "exhausted");
            string phase = state == "catching_bootloader" ?
                "CATCHING BOOTLOADER" : P1PhaseName(phaseNumber);
            uint livePart;
            UInt32.TryParse(JsonText(row, "part"), NumberStyles.Integer,
                CultureInfo.InvariantCulture, out livePart);
            if (livePart != p1Part) {
                string previousInput = p1Module.Text.Trim().ToUpperInvariant();
                if (previousInput == p1ConfirmedModuleToken ||
                    previousInput == p1GeneratedToken)
                    p1Module.Clear();
                p1DepthConfirmedModule = "";
                p1ConfirmedModuleToken = "";
                p1RankOriginStatus = null;
                p1BranchPlan = null;
                p1TerminalFoundDepth = null;
            }
            p1Part = livePart;
            uint activeP1Session;
            if (Flag(row, "identified") &&
                UInt32.TryParse(JsonText(row, "sessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out activeP1Session) && activeP1Session != 0 &&
                ValidP1Label(JsonText(row, "moduleLabel")))
                p1ConfirmedModuleToken = JsonText(row, "moduleLabel");
            if (CemModuleIdentity.IsFingerprintToken(
                    p1ConfirmedModuleToken) && !p1Module.Focused)
                p1Module.Text = p1ConfirmedModuleToken;
            if (p1DepthCapable && p1BranchPlan == null &&
                Flag(row, "depthCheckpoint") &&
                !Flag(row, "depthBeamActive")) {
                try {
                    p1BranchPlan = Flag(row, "depthCheckpointBranchMode") ?
                        P1BranchProtocol.OpenPlanFromCheckpointStatus(
                            SuiteAccess.DataRoot, row) :
                        P1BranchProtocol.OpenPlanFromRankCheckpointStatus(
                            SuiteAccess.DataRoot, row);
                } catch (FileNotFoundException) {
                    // The rank session may predate host branch planning.
                } catch (Exception error) {
                    summary.Text = "P1 branch plan unavailable: " +
                        error.Message;
                }
            }
            bool liveIdentified = Flag(row, "identified") && p1Part != 0;
            string shuffleSource = JsonText(row, "shuffleSource");
            string activeShuffle = P1ShuffleStatusText(row);
            p1ShuffleStatus.Text = activeShuffle.Length > 0 ?
                "Active order: " + shuffleSource + " · " + activeShuffle :
                "Active order: waiting for ESP";
            if (p1Part != 0 && !p1Module.Focused) {
                string entered = p1Module.Text.Trim().ToUpperInvariant();
                uint numericLabel;
                bool staleNumeric = UInt32.TryParse(entered,
                    NumberStyles.Integer, CultureInfo.InvariantCulture,
                    out numericLabel) && numericLabel != p1Part;
                bool staleDefault = p1AutoLabelPart != 0 &&
                    p1AutoLabelPart != p1Part &&
                    (entered == P1DefaultLabel(p1AutoLabelPart) ||
                     entered == p1GeneratedToken);
                if (entered.Length == 0 || staleNumeric || staleDefault) {
                    p1GeneratedToken = NewP1ModuleToken(p1Part);
                    p1Module.Text = p1GeneratedToken;
                    p1AutoLabelPart = p1Part;
                }
            }
            p1TotalElapsed = (long)Number(row, "totalElapsedSec");
            long dumpTotal = (long)Number(row, "dumpTotal");
            bool reading = dumpTotal > 0 && (long)Number(row, "dumpDone") < dumpTotal &&
                JsonText(row, "dumpKind").Length > 0;
            TimingReadout timing = reading ? SearchTiming.ForP1Dump(true,
                p1TotalElapsed,
                (long)Number(row, "dumpDone"), dumpTotal,
                Number(row, "bytesPerSec")) : SearchTiming.ForP1(phaseNumber,
                p1Running, found, (long)Number(row, "totalElapsedSec"),
                !row.ContainsKey("elapsedKnown") || Flag(row, "elapsedKnown"),
                row.ContainsKey("rankRemainingProbes") ?
                    (long)Number(row, "rankRemainingProbes") : -1,
                (long)Number(row, "bruteIndex"), (long)Number(row, "bruteTotal"),
                Number(row, "rate"));
            tumbler.SetP1(JsonText(row, "part"), mode,
                reading ? "READING " + JsonText(row, "dumpKind") : phase,
                p1Running || reading, reading ? Number(row, "bytesPerSec") / 1024.0 :
                    Number(row, "rate"), (int)Number(row, "lockedMask"),
                (int)Number(row, "activeMask"),
                (int)Number(row, "signalLockPct"),
                found || exhausted ? "" : JsonText(row, "liveHex"));
            tumbler.SetTimingTitle(reading ? "ETA TO DUMP" : "ETA TO PIN");
            tumbler.SetTiming(timing);
            summary.Text = found ?
                FirmwareConfirmation.SavedResultLabel(row) +
                " Press the ESP button, then click Reveal saved PIN." :
                exhausted ? "Search exhausted — no verified PIN for P1 part " +
                p1Part.ToString(CultureInfo.InvariantCulture) +
                ". Search for PIN starts fresh from zero." :
                !p1SearchCapable ?
                (!liveIdentified ?
                "P1 ready to re-identify the connected CEM. Start fresh identifies it automatically." :
                "P1 part " + p1Part.ToString(CultureInfo.InvariantCulture) +
                " · native search unavailable in the connected ESP firmware") :
                "P1 " + (reading ? "memory read" : state) + " · " +
                (reading ? JsonText(row, "dumpKind").ToUpperInvariant() : phase) +
                " · " + timing.RateText() + " · " + activePacing.Text;
            string p1ObservedId1 = CemModuleIdentity.FingerprintFromReply(row);
            if (p1ObservedId1.Length > 0)
                summary.Text += " · apparent ID1 " + p1ObservedId1 +
                    " (unverified 50 96; not a serial)";
            if (!String.IsNullOrEmpty(JsonText(row, "error")))
                summary.Text += " · " + JsonText(row, "error");
            string depthFault = P1DepthConfirmation.FaultLabel(row);
            if (p1DepthCapable && depthFault.Length > 0)
                summary.Text += " · " + depthFault;
            if (JsonText(row, "p1MemorySupport") == "unsupported")
                summary.Text += " · EEPROM/Flash reader unsupported for MCU " +
                    JsonText(row, "p1MemoryMcuId");
        } else if (activePlatform == "p2") {
            p2ResumeStatus = FirmwareConfirmation.CanResumeP2(row) ? row : null;
            string phase = state == "catching_bootloader" ?
                "CATCHING BOOTLOADER" : PhaseName(Number(row, "phase"));
            bool running = JsonText(row, "search") == "running";
            p2Running = running;
            bool found = state == "found";
            bool elapsedKnown = Flag(row, "elapsedKnown") &&
                row.ContainsKey("totalElapsedSec");
            TimingReadout timing = SearchTiming.ForP2((long)Number(row, "phase"),
                running, found, (long)Number(row, "totalElapsedSec"),
                elapsedKnown, row.ContainsKey("rankRemainingSamples") ?
                    (long)Number(row, "rankRemainingSamples") : -1,
                (long)Number(row, "bruteIndex"),
                (long)Number(row, "bruteTotal"), Number(row, "rate"),
                Number(row, "rankRate"), Number(row, "expectedBruteRate"));
            tumbler.SetP2(JsonText(row, "cemType"), JsonText(row, "part"), mode,
                phase, running, Number(row, "rate"),
                (int)Number(row, "lockedMask"), (int)Number(row, "activeMask"),
                (int)Number(row, "rankConf"), JsonText(row, "liveHex"));
            tumbler.SetTiming(timing);
            tumbler.SetTimingTitle("ETA TO PIN");
            int[] p2EchoedOrder;
            string p2OrderSource = JsonText(row, "shuffleSource");
            string confirmedOrder =
                (p2OrderSource == "manual" || p2OrderSource == "default") &&
                P2ByteOrder.TryEcho(row, out p2EchoedOrder) ?
                    P2ByteOrder.Format(p2EchoedOrder) : "";
            string rankProfile = JsonText(row, "rankProfile");
            bool confirmedProfile = mode != "unconfirmed" &&
                P2ByteOrder.ConfirmedRankProfile(row, rankProfile, mode, true);
            bool legacyProfile = confirmedProfile &&
                P2ByteOrder.ConfirmedLegacyRankProfile(row, rankProfile, mode);
            summary.Text = "P2 " + state + " · " + phase + " · " +
                timing.RateText() + " · " + activePacing.Text +
                " · connection " + mode.ToUpperInvariant() +
                (confirmedProfile ? " · ESP rank " +
                    (legacyProfile ? "LEGACY " : "") +
                    rankProfile.ToUpperInvariant() +
                    (legacyProfile ? " (earlier B2 policy)" : " (revised B2 policy)") :
                    " · ESP rank profile unconfirmed") +
                (confirmedOrder.Length > 0 ?
                    " · ESP byte order " + confirmedOrder :
                    " · ESP byte order unconfirmed") +
                (Flag(row, "autoResumeRequiresConfirmation") ?
                    " · Auto-resume awaits same-CEM confirmation; open the P2 monitor to Resume." : "") +
                (p2ResumeStatus != null ?
                    " · Saved checkpoint: choose Resume or New Search." : "") +
                (found && Flag(row, "hasPin") ?
                    " · " + FirmwareConfirmation.SavedResultLabel(row) : "") +
                (String.IsNullOrEmpty(JsonText(row, "error")) ? "" :
                    " · " + JsonText(row, "error")) +
                (JsonText(row, "result") == "exhausted" ?
                    " · Selected prefixes exhausted; other prefixes remain possible." : "");
            string p2ObservedId1 = CemModuleIdentity.FingerprintFromReply(row);
            if (p2ObservedId1.Length > 0)
                summary.Text += " · apparent ID1 " + p2ObservedId1 +
                    " (unverified 50 96; not a serial)";
        } else if (activePlatform == "p3") {
            bool running = state == "searching";
            bool found = state == "found";
            bool elapsedKnown = row.ContainsKey("totalElapsedSec") &&
                (!row.ContainsKey("elapsedKnown") || Flag(row, "elapsedKnown"));
            TimingReadout timing = SearchTiming.ForP3(running, found,
                (long)Number(row, "totalElapsedSec"), elapsedKnown,
                (long)Number(row, "next"), (long)Number(row, "totalSpace"),
                Number(row, "p3Rate"));
            tumbler.SetP3(JsonText(row, "vin"), mode, state, running,
                Number(row, "p3Rate"), (long)Number(row, "next"));
            tumbler.SetTiming(timing);
            tumbler.SetTimingTitle("ETA TO PIN");
            summary.Text = "P3 " + state + " · " + timing.RateText() +
                " · " + activePacing.Text + " · connection " +
                mode.ToUpperInvariant() +
                (String.IsNullOrEmpty(JsonText(row, "error")) ? "" :
                    " · " + JsonText(row, "error"));
        } else {
            tumbler.SetDisconnected();
            summary.Text = "Select P1, P2, or P3 on the ESP before monitoring.";
        }
        UpdateButtons();
    }

    private void RefreshPacingChoice(Dictionary<string, object> row)
    {
        if (activePlatform != pacingPlatform) {
            pacingChoice.Items.Clear();
            if (activePlatform == "p1" || activePlatform == "p2")
                pacingChoice.Items.AddRange(new object[] {
                    "Auto (Recommended)", "Turbo", "Fast", "Safe" });
            else if (activePlatform == "p3")
                pacingChoice.Items.AddRange(new object[] {
                    "Auto / Lookahead", "Standard Safe" });
            pacingPlatform = activePlatform;
        }
        string requested = JsonText(row, activePlatform == "p3" ?
            "p3PacingRequested" : "pacingRequested").ToLowerInvariant();
        pacingSupported = activePlatform != "p3" ?
            requested == "auto" || requested == "turbo" ||
            requested == "fast" || requested == "safe" :
            requested == "auto" || requested == "safe" || requested == "manual";
        int selected = activePlatform != "p3" ?
            requested == "turbo" ? 1 : requested == "fast" ? 2 :
            requested == "safe" ? 3 : 0 : requested == "safe" ? 1 :
            requested == "manual" ? -1 : 0;
        if (pacingSupported && !pacingChoice.Focused)
            pacingChoice.SelectedIndex = selected;
        string actual = JsonText(row, activePlatform == "p1" ? "pacingActive" :
            activePlatform == "p2" ? "p2Pacing" : "mode")
            .ToUpperInvariant();
        if (activePlatform == "p3" && actual == "FAST") actual = "LOOKAHEAD";
        string control = activePlatform == "p3" ? "" : JsonText(row, "pacingControl");
        if (control != "auto" && control != "manual")
            control = requested == "auto" ? "auto" : "manual";
        string badge = pacingSupported && actual.Length > 0 ?
            control.ToUpperInvariant() + " · " + actual : "PACING UNAVAILABLE";
        activePacing.Text = "Active: " + badge;
        tumbler.SetPacingBadge(badge);
    }

    private static string PhaseName(double phase)
    {
        switch ((int)phase) {
            case 0: return "PROFILE";
            case 1: return "RANK";
            case 2: return "BRUTE";
            case 3: return "VERIFY";
            default: return "IDLE";
        }
    }

    private void DisplayP1Depth(Dictionary<string, object> row)
    {
        uint session;
        if (!UInt32.TryParse(JsonText(row, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out session) || session == 0 ||
            p1DepthSessionId != session) {
            p1DepthStatus.Text = "Depth: firmware session unconfirmed";
            p1DepthSavedPinAvailable = false;
            return;
        }
        string requested = JsonText(row, "prefixDepthRequested");
        if (P1DepthConfirmation.ConfirmedStatus(row,
                JsonText(row, "moduleId"), session, p1Part, requested)) {
            p1DepthConfirmedModule = JsonText(row, "moduleId");
            p1DepthStatus.Text = P1DepthConfirmation.ConfirmedLabel(row);
            p1Part = (uint)Number(row, "part");
            string searchState = JsonText(row, "searchState");
            p1Running = P1DepthConfirmation.Running(row);
            p1TerminalFoundDepth =
                P1DepthConfirmation.ReadyForDirectActions(row) ? row : null;
            if (p1Running && !p1ReconnectPending) {
                P1ReconnectWatch observed = P1ReconnectWatch.Capture(row);
                if (observed != null) p1ReconnectWatch = observed;
            } else if (!p1Running && !p1ReconnectPending)
                p1ReconnectWatch = null;
            bool verifiedFound = P1DepthConfirmation.CurrentFound(row);
            p1DepthSavedPinAvailable = P1DepthConfirmation.SavedFound(row);
            p1HasPin = verifiedFound;
            int lockedMask, activeMask;
            P1DepthConfirmation.WireMasks(row, out lockedMask,
                out activeMask);
            int phase = P1DepthConfirmation.Phase(row);
            long elapsed = (long)Number(row, "totalElapsedSec");
            double rate = Number(row, "rate");
            long suffixIndex = (long)Number(row, "suffixIndex");
            long suffixTotal = (long)Number(row, "suffixTotal");
            TimingReadout timing = SearchTiming.ForP1(phase, p1Running,
                verifiedFound, elapsed, true,
                P1DepthConfirmation.RankRemainingProbes(row),
                suffixIndex, suffixTotal, rate, Flag(row, "beamActive"));
            string phaseLabel = searchState == "ranking" ? "RANK" :
                searchState == "sweeping" ? "SWEEP" :
                p1DepthSavedPinAvailable ? "SAVED PIN" :
                searchState.ToUpperInvariant();
            string beamLabel = P1DepthConfirmation.BeamLabel(row);
            if (beamLabel.Length > 0) phaseLabel += " · " + beamLabel;
            tumbler.SetP1(JsonText(row, "part"),
                JsonText(row, "connMode"), phaseLabel, p1Running,
                rate, lockedMask, activeMask,
                (int)(Number(row, "rankCompletedCells") / 4.0), "");
            tumbler.SetTimingTitle("ETA TO PIN");
            tumbler.SetTiming(timing);
            p1TotalElapsed = elapsed;
            if (verifiedFound) summary.Text =
                FirmwareConfirmation.SavedResultLabel(row) +
                " Reveal reads the saved record; it does not recheck the connected CEM.";
            else if (p1DepthSavedPinAvailable) summary.Text =
                "Saved verified PIN from a completed search. The connected CEM " +
                "has not been reauthorized; press ESP BOOT to reveal the saved record.";
            string fault = P1DepthConfirmation.FaultLabel(row);
            if (fault.Length > 0) summary.Text = fault;
            if (searchState == "incomplete") {
                summary.Text = "Bounded P1 suffix slice complete at " +
                    JsonText(row, "suffixIndex") + "/" +
                    JsonText(row, "suffixTotal") +
                    ". Resume this exact module and profile to continue" +
                    (beamLabel.Length > 0 ? " " + beamLabel : "") + ".";
            }
            if (searchState == "exhausted" && Flag(row, "beamActive"))
                summary.Text = "Selected on-chip Top-K prefixes exhausted; " +
                    "no PIN verified. Other prefixes remain possible.";
            if (searchState == "prefix_exhausted" && !Flag(row, "beamActive")) summary.Text =
                "This three-byte prefix was exhausted; the PIN may be under another prefix.";
            if (searchState == "inconclusive") summary.Text =
                "B0/B1 timing rank inconclusive; no suffix sweep was started.";
            if (!p1BranchBusy && !Flag(row, "beamActive")) {
                try {
                    if (Flag(row, "branchMode")) {
                        if (p1BranchPlan == null)
                            p1BranchPlan =
                                P1BranchProtocol.OpenPlanFromBranchStatus(
                                    SuiteAccess.DataRoot, row);
                        bool advanced = P1BranchProtocol.ObserveBranchStatus(
                            p1BranchPlan, row);
                        p1DepthStatus.Text =
                            P1BranchProtocol.BranchLabel(p1BranchPlan);
                        if (advanced && !p1BranchPlan.Complete)
                            summary.Text =
                                "Prefix exhausted with CAN/RMT released. " +
                                "Next ranked prefix is ready.";
                        else if (advanced && p1BranchPlan.Complete)
                            summary.Text = p1BranchPlan.Found ?
                                "P1 PIN verified on a ranked prefix." :
                                "All planned P1 prefixes were exhausted.";
                    } else if (searchState == "prefix_exhausted" ||
                               searchState == "exhausted") {
                        p1BranchPlan =
                            P1BranchProtocol.CreatePlanFromRankStatus(
                                SuiteAccess.DataRoot, row);
                        p1RankOriginStatus = row;
                        p1DepthStatus.Text =
                            P1BranchProtocol.BranchLabel(p1BranchPlan);
                        if (!p1BranchPlan.Complete)
                            summary.Text =
                                "Original prefix exhausted and bus released. " +
                                "Next ranked prefix is ready.";
                    }
                } catch (FileNotFoundException) {
                    summary.Text =
                        "P1 branch session has no matching host plan.";
                } catch (Exception error) {
                    summary.Text =
                        "P1 branch plan: " + error.Message;
                }
            }
        } else {
            p1DepthSavedPinAvailable = false;
            p1DepthStatus.Text =
                "Depth: waiting for live part, profile and byte-order confirmation";
        }
        if (p1DepthStopPending && P1DepthConfirmation.Terminal(row)) {
            if (Flag(row, "canReleased") && !Flag(row, "canReady") &&
                !Flag(row, "rmtReady")) {
                p1DepthStopPending = false;
                p1Running = false;
                summary.Text = Flag(row, "exitTxFault") ?
                    "ESP CAN/RMT released; CEM exit transmission fault was reported." :
                    "P1 stopped; ESP CAN and RMT are released.";
            } else summary.Text =
                "P1 terminal state reported, but CAN/RMT release is unconfirmed.";
        }
        p1DepthChoice.Enabled = p1DepthCapable &&
            (!p1Running || P1DepthConfirmation.FoundOverridesGeneric(
                p1LastStatus, p1TerminalFoundDepth)) &&
            !p1DumpBusy && !p1DepthStopPending;
        UpdateButtons();
    }

    private static string P1PhaseName(long phase)
    {
        switch (phase) {
            case 1: return "RANK 1–3";
            case 2: return "PREPARE SWEEP";
            case 3: return "SWEEP 3 BYTES";
            case 4: return "FOUND";
            case 5: return "EXHAUSTED";
            case 6: return "ERROR";
            default: return "IDLE";
        }
    }

    private void UpdateButtons()
    {
        connect.Enabled = !p1ReconnectBusy;
        bool connected = port != null && !linkStatusUnknown &&
            !p1ReconnectBusy;
        bool p1IdleForActions = !p1Running ||
            P1DepthConfirmation.FoundOverridesGeneric(p1LastStatus,
                p1TerminalFoundDepth);
        start.Enabled = connected && !p1DumpBusy && !p1DiagnosticBusy &&
            !p1DepthStopPending && !p2ResumeBusy &&
            (activePlatform == "p3" || activePlatform == "p1" &&
             p1IdleForActions || activePlatform == "p2" &&
             p2ResumeStatus != null);
        start.Text = activePlatform == "p1" ? "Start fresh P1 search" :
            activePlatform == "p2" || requestedPlatform == "P2" ?
            "Resume P2 checkpoint" : "Start";
        p1Resume.Enabled = connected && activePlatform == "p1" &&
            p1ResumeStatus != null && p1IdleForActions && !p1DumpBusy &&
            !p1DiagnosticBusy && !p1DepthStopPending;
        restoreP1.Enabled = connected && activePlatform == "p1" &&
            p1DepthCapable && p1IdleForActions && !p1DumpBusy &&
            !p1DiagnosticBusy && !p1DepthStopPending;
        p1BranchNext.Enabled = connected && activePlatform == "p1" &&
            p1DepthCapable && p1IdleForActions && !p1DumpBusy &&
            !p1DiagnosticBusy && !p1DepthStopPending && !p1BranchBusy &&
            (p1ResumeStatus == null ||
             !Flag(p1ResumeStatus, "depthBeamActive")) &&
            (p1BranchPlan != null ? !p1BranchPlan.Complete :
             p1RankOriginStatus != null);
        p1BranchNext.Text = p1BranchPlan != null &&
            p1BranchPlan.Current != null &&
            p1BranchPlan.Current.State == P1BranchPlan.Outcome.Running ?
            "Resume prefix" : "Next ranked prefix";
        stop.Enabled = connected && !p1DiagnosticBusy &&
            (p1DumpBusy || activePlatform == "p2" ||
            activePlatform == "p3" || activePlatform == "p1");
        reveal.Enabled = stop.Enabled && !p1DumpBusy &&
            (activePlatform != "p1" || (p1HasPin ||
                p1DepthSavedPinAvailable) &&
                (!p1DepthCapable || p1DepthConfirmedModule.Length > 0));
        reset.Enabled = connected && !p1DumpBusy && !p1DiagnosticBusy &&
            !p2ResumeBusy && activePlatform == "p2";
        restoreP2.Enabled = reset.Enabled;
        restoreP2.Visible = activePlatform == "p2";
        p1ApplyMode.Enabled = connected && activePlatform == "p1" &&
            p1IdleForActions && !p1DumpBusy && !p1DiagnosticBusy;
        p1ApplyShuffle.Enabled = p1ApplyMode.Enabled;
        p1Identify.Enabled = connected && activePlatform == "p1" &&
            p1IdleForActions && !p1DumpBusy && !p1DiagnosticBusy;
        p2Identify.Enabled = connected && activePlatform == "p2" &&
            !p2ResumeBusy && !p2Running;
        p1ConnectionChoice.Enabled = p1ApplyMode.Enabled;
        p1Module.Enabled = connected && activePlatform == "p1" &&
            p1IdleForActions && !p1DumpBusy && !p1DiagnosticBusy;
        readEeprom.Enabled = connected && activePlatform == "p1" &&
            p1IdleForActions && !p1DumpBusy && !p1DiagnosticBusy;
        readFlash.Enabled = readEeprom.Enabled;
        knownPin.Enabled = connected && activePlatform == "p1" &&
            p1IdleForActions && !p1DumpBusy && !p1DiagnosticBusy;
        p1Handoff.Enabled = connected && activePlatform == "p1" &&
            (p1HasPin || p1DepthSavedPinAvailable) &&
            p1IdleForActions && !p1DumpBusy && !p1DiagnosticBusy;
        pacingChoice.Enabled = connected && pacingSupported && !p1DiagnosticBusy;
        applyPacing.Enabled = connected && pacingSupported &&
            pacingChoice.SelectedIndex >= 0;
    }

    private void StartSearch()
    {
        p1ReconnectPending = false;
        p1ReconnectWatch = null;
        if (activePlatform == "p3") SendAction("start");
        else if (activePlatform == "p1") RunP1Search();
        else if (activePlatform == "p2") RunP2Resume();
    }

    private void RunP2Resume()
    {
        Dictionary<string, object> saved = p2ResumeStatus;
        if (port == null || activePlatform != "p2" || p2ResumeBusy ||
            !FirmwareConfirmation.CanResumeP2(saved)) return;
        string partText = JsonText(saved, "checkpointPart");
        string module = JsonText(saved, "checkpointModule");
        string session = JsonText(saved, "checkpointSessionId");
        string profileId = JsonText(saved, "profileId");
        string fingerprint = JsonText(saved, "profileFingerprint");
        string rankProfile = JsonText(saved, "rankProfile");
        string mode = JsonText(saved, "checkpointConnMode");
        int[] savedOrder;
        bool savedManual;
        if (!P2ByteOrder.TryCheckpointEcho(saved, out savedOrder,
                out savedManual)) return;
        if (MessageBox.Show(this,
            "Resume this checkpoint only on the SAME physical P2 CEM. " +
            "Part numbers may repeat across modules.\n\n" +
            "Electronic part: " + partText + "\nModule: " + module +
            "\nSession: " + session + "\nProfile: " + profileId +
            " (" + rankProfile + ")\nConnection: " + mode +
            "\nSaved byte order: " + P2ByteOrder.Format(savedOrder) +
            (savedManual ? " (manual)" : " (automatic)") +
            "\n\nChoose No to use New Search instead. " +
            "Confirm this exact CEM is connected?",
            "Resume P2 checkpoint", MessageBoxButtons.YesNo,
            MessageBoxIcon.Warning) != DialogResult.Yes) return;
        p2ResumeBusy = true;
        UpdateButtons();
        summary.Text = "Re-identifying the live P2 CEM before Resume...";
        ThreadPool.QueueUserWorkItem(delegate {
            Exception failure = null;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    Dictionary<string, object> before = Query("p2status", 5000);
                    if (!FirmwareConfirmation.SameP2Checkpoint(saved, before))
                        throw new InvalidOperationException(
                            "The P2 checkpoint changed before Resume. Refresh status and choose again.");
                    Dictionary<string, object> identity = Query("p2identify", 65000);
                    if (!Flag(identity, "identified") ||
                        JsonText(identity, "error").Length != 0 ||
                        JsonText(identity, "part") != partText ||
                        JsonText(identity, "connMode") != mode ||
                        !Flag(identity, "checkpointResumable") ||
                        JsonText(identity, "profileId") != profileId ||
                        JsonText(identity, "profileFingerprint") != fingerprint ||
                        !P2ByteOrder.ConfirmedRankProfile(identity,
                            rankProfile, mode, true))
                        throw new InvalidOperationException(
                            "Live P2 part, connection, or rank profile differs from the saved checkpoint. Resume was blocked.");
                    CemModuleIdentity.RequireMatch(identity, module);
                    Dictionary<string, object> confirmed = Query("p2status", 5000);
                    if (!FirmwareConfirmation.SameP2Checkpoint(saved, confirmed))
                        throw new InvalidOperationException(
                            "The saved P2 module, session, profile, or byte order changed after Identify. Resume was blocked.");
                    var command = new Dictionary<string, object> {
                        {"op", "p2resume"}, {"module", module},
                        {"expectedPart", UInt32.Parse(partText,
                            CultureInfo.InvariantCulture)},
                        {"confirm", true}, {"rankProfile", rankProfile}
                    };
                    Dictionary<string, object> reply = Query("p2resume", 150000,
                        json.Serialize(command));
                    if (JsonText(reply, "error").Length != 0)
                        throw new InvalidOperationException(
                            "ESP refused P2 Resume: " + JsonText(reply, "error"));
                    if (!P2ByteOrder.ConfirmedStart(reply, "p2resume",
                            UInt32.Parse(partText, CultureInfo.InvariantCulture),
                            module, mode, savedOrder, savedManual,
                            rankProfile) ||
                        JsonText(reply, "sessionId") != session ||
                        JsonText(reply, "profileId") != profileId ||
                        JsonText(reply, "profileFingerprint") != fingerprint) {
                        try {
                            Dictionary<string, object> stopped = Query("p2stop", 30000);
                            if (JsonText(stopped, "error").Length != 0 ||
                                Flag(stopped, "releaseFault") ||
                                Flag(stopped, "exitTxFault"))
                                throw new InvalidDataException(
                                    "ESP Stop/release was not confirmed.");
                        } catch (Exception stopFailure) {
                            throw new InvalidDataException(
                                "ESP Resume echo did not match the saved session; Stop/release also failed: " +
                                stopFailure.Message);
                        }
                        throw new InvalidDataException(
                            "ESP Resume echo did not match the saved session; search was stopped.");
                    }
                    try { history.Event("p2", "checkpoint_resumed", reply); }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                p2ResumeBusy = false;
                p2ResumeStatus = null;
                summary.Text = failure == null ?
                    "P2 checkpoint resumed on the re-identified CEM." :
                    "P2 Resume blocked: " + failure.Message;
                Poll();
                UpdateButtons();
            });
        });
    }

    private void RunP2ArchiveRestore()
    {
        if (port == null || activePlatform != "p2") return;
        restoreP2.Enabled = false;
        summary.Text = "Identifying the live P2 CEM and checking saved archives...";
        ThreadPool.QueueUserWorkItem(delegate {
            List<P2CheckpointArchive.Entry> entries = null;
            Exception failure = null;
            var archive = new P2CheckpointArchive(SuiteAccess.DataRoot);
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    var current = Query("p2status", 5000);
                    if (JsonText(current, "search") == "running" ||
                        JsonText(current, "state") == "searching")
                        throw new InvalidOperationException(
                            "Stop the active P2 search before restoring an archive.");
                    var identified = Query("p2identify", 65000);
                    string error = JsonText(identified, "error");
                    uint part;
                    if (error.Length != 0 ||
                        !UInt32.TryParse(JsonText(identified, "part"),
                            NumberStyles.None, CultureInfo.InvariantCulture,
                            out part) || part == 0)
                        throw new InvalidOperationException(error.Length > 0 ?
                            error : "ESP did not identify a live P2 CEM.");
                    entries = archive.FindArchives(part,
                        CemModuleIdentity.FingerprintFromReply(identified)).FindAll(
                        delegate(P2CheckpointArchive.Entry item) {
                            return item.Resumable;
                        });
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) {
                    summary.Text = "P2 archive: " + failure.Message;
                    MessageBox.Show(this, failure.Message, "Restore P2",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    UpdateButtons();
                    return;
                }
                if (entries == null || entries.Count == 0) {
                    summary.Text = "No resumable P2 archive matches the live part.";
                    MessageBox.Show(this,
                        "No resumable checkpoint archive matches the live electronic part.",
                        "Restore P2", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    UpdateButtons();
                    return;
                }
                P2CheckpointArchive.Entry selected = null;
                using (var picker = new Form { Text = "Select P2 module checkpoint",
                    Width = 770, Height = 320,
                    StartPosition = FormStartPosition.CenterParent,
                    FormBorderStyle = FormBorderStyle.FixedDialog,
                    MaximizeBox = false, MinimizeBox = false }) {
                    var notice = new Label { Left = 14, Top = 12,
                        Width = 725, Height = 45,
                        Text = "Select the archive for this exact physical CEM. " +
                            "A part number alone does not identify a unique module." };
                    var list = new ListBox { Left = 14, Top = 62,
                        Width = 725, Height = 165 };
                    foreach (P2CheckpointArchive.Entry item in entries)
                        list.Items.Add(item);
                    var accept = new Button { Text = "Restore selected",
                        Left = 480, Top = 236, Width = 126,
                        DialogResult = DialogResult.OK };
                    var cancel = new Button { Text = "Cancel", Left = 615,
                        Top = 236, Width = 124,
                        DialogResult = DialogResult.Cancel };
                    picker.Controls.AddRange(new Control[] {
                        notice, list, accept, cancel });
                    picker.AcceptButton = accept;
                    picker.CancelButton = cancel;
                    if (picker.ShowDialog(this) != DialogResult.OK ||
                        list.SelectedItem == null) {
                        UpdateButtons();
                        return;
                    }
                    selected = (P2CheckpointArchive.Entry)list.SelectedItem;
                }
                if (MessageBox.Show(this,
                    "Confirm this archive belongs to the SAME physical CEM now connected. " +
                    "The ESP will re-identify the live part before restoring. " +
                    "Any current FRAM checkpoint will be archived first. Continue?",
                    "Confirm same P2 CEM", MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning) != DialogResult.Yes) {
                    UpdateButtons();
                    return;
                }
                summary.Text = "Archiving current P2 state and restoring the selected session...";
                ThreadPool.QueueUserWorkItem(delegate {
                    Dictionary<string, object> confirmed = null;
                    Exception restoreError = null;
                    try {
                        lock (portLock) {
                            if (port == null) throw new IOException("ESP disconnected.");
                            var current = Query("p2status", 5000);
                            if (JsonText(current, "search") == "running" ||
                                JsonText(current, "state") == "searching")
                                throw new InvalidOperationException(
                                    "P2 search started while selecting the archive.");
                            bool replaceCurrent = Flag(current, "checkpoint");
                            Func<string, string, Dictionary<string, object>> send =
                                delegate(string operation, string command) {
                                    return Query(operation, 15000, command);
                                };
                            if (replaceCurrent && archive.Capture(send) == null)
                                throw new InvalidOperationException(
                                    "Current P2 checkpoint could not be archived.");
                            archive.Restore(selected, send, replaceCurrent);
                            confirmed = Query("p2status", 5000);
                        }
                    } catch (Exception error) { restoreError = error; }
                    if (closed || !IsHandleCreated) return;
                    BeginInvoke((MethodInvoker)delegate {
                        if (restoreError != null) {
                            summary.Text = "P2 restore: " + restoreError.Message;
                            MessageBox.Show(this, restoreError.Message,
                                "Restore P2", MessageBoxButtons.OK,
                                MessageBoxIcon.Warning);
                        } else {
                            Display(confirmed);
                            summary.Text = "P2 checkpoint restored for " +
                                selected.ModuleId + ". Resume only on this same CEM.";
                        }
                        UpdateButtons();
                    });
                });
            });
        });
    }

    private void RunP1ArchiveRestore()
    {
        if (port == null || activePlatform != "p1" || p1Running ||
            p1DumpBusy || p1DiagnosticBusy) return;
        restoreP1.Enabled = false;
        summary.Text = "Identifying the live P1 CEM and checking saved archives...";
        ThreadPool.QueueUserWorkItem(delegate {
            List<P1CheckpointArchive.Entry> entries = null;
            Exception failure = null;
            var archive = new P1CheckpointArchive(SuiteAccess.DataRoot);
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    var current = Query("p1status", 5000);
                    if (P1DepthConfirmation.Running(current))
                        throw new InvalidOperationException(
                            "Stop the active P1 search before restoring an archive.");
                    var identified = Query("p1identify", 65000);
                    RequireP1Success(identified, "P1 identify");
                    uint part;
                    if (!UInt32.TryParse(JsonText(identified, "part"),
                        NumberStyles.None, CultureInfo.InvariantCulture,
                        out part) || part == 0)
                        throw new InvalidOperationException(
                            "ESP did not identify a live P1 CEM.");
                    entries = archive.FindArchives(part,
                        CemModuleIdentity.FingerprintFromReply(identified)).FindAll(
                        delegate(P1CheckpointArchive.Entry item) {
                            return item.Resumable;
                        });
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) {
                    summary.Text = "P1 archive: " + failure.Message;
                    MessageBox.Show(this, failure.Message, "Restore P1",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    UpdateButtons();
                    return;
                }
                if (entries == null || entries.Count == 0) {
                    summary.Text = "No resumable P1 archive matches the live part.";
                    MessageBox.Show(this,
                        "No resumable checkpoint archive matches the live electronic part.",
                        "Restore P1", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    UpdateButtons();
                    return;
                }
                P1CheckpointArchive.Entry selected = null;
                using (var picker = new Form { Text = "Select P1 module checkpoint",
                    Width = 770, Height = 320,
                    StartPosition = FormStartPosition.CenterParent,
                    FormBorderStyle = FormBorderStyle.FixedDialog,
                    MaximizeBox = false, MinimizeBox = false }) {
                    var notice = new Label { Left = 14, Top = 12,
                        Width = 725, Height = 45,
                        Text = "Select the archive for this exact physical CEM. " +
                            "A part number alone does not identify a unique module." };
                    var list = new ListBox { Left = 14, Top = 62,
                        Width = 725, Height = 165 };
                    foreach (P1CheckpointArchive.Entry item in entries)
                        list.Items.Add(item);
                    var accept = new Button { Text = "Restore selected",
                        Left = 480, Top = 236, Width = 126,
                        DialogResult = DialogResult.OK };
                    var cancel = new Button { Text = "Cancel", Left = 615,
                        Top = 236, Width = 124,
                        DialogResult = DialogResult.Cancel };
                    picker.Controls.AddRange(new Control[] {
                        notice, list, accept, cancel });
                    picker.AcceptButton = accept;
                    picker.CancelButton = cancel;
                    if (picker.ShowDialog(this) != DialogResult.OK ||
                        list.SelectedItem == null) {
                        UpdateButtons();
                        return;
                    }
                    selected = (P1CheckpointArchive.Entry)list.SelectedItem;
                }
                if (MessageBox.Show(this,
                    "Confirm this archive belongs to the SAME physical CEM now connected. " +
                    "The ESP will re-identify the live part before restoring. " +
                    "Any current P1 FRAM checkpoint will be archived first. Continue?",
                    "Confirm same P1 CEM", MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning) != DialogResult.Yes) {
                    UpdateButtons();
                    return;
                }
                summary.Text = "Archiving current P1 state and restoring the selected session...";
                ThreadPool.QueueUserWorkItem(delegate {
                    Dictionary<string, object> confirmed = null;
                    Exception restoreError = null;
                    try {
                        lock (portLock) {
                            if (port == null) throw new IOException("ESP disconnected.");
                            var current = Query("p1status", 5000);
                            if (P1DepthConfirmation.Running(current))
                                throw new InvalidOperationException(
                                    "P1 search started while selecting the archive.");
                            Func<string, string, Dictionary<string, object>> send =
                                delegate(string operation, string command) {
                                    return Query(operation, 15000, command);
                                };
                            Dictionary<string, object> archiveProbe = send(
                                "p1deptharchivepage",
                                "{\"op\":\"p1deptharchivepage\",\"page\":0}");
                            bool unarchivableCurrent =
                                JsonText(archiveProbe, "error") ==
                                "p1_depth_archive_mismatch";
                            bool replaceCurrent = false;
                            if (!unarchivableCurrent)
                                replaceCurrent = archive.Capture(send) != null;
                            try {
                                archive.Restore(selected, send, replaceCurrent);
                            } catch (InvalidOperationException error) {
                                if (!unarchivableCurrent ||
                                    error.Message != "P1 p1deptharchivebegin failed: " +
                                        "p1_depth_archive_mismatch") throw;
                                bool discardConfirmed = false;
                                if (closed || !IsHandleCreated)
                                    throw new OperationCanceledException(
                                        "P1 window closed; FRAM state retained.");
                                Invoke((MethodInvoker)delegate {
                                    if (!closed) discardConfirmed =
                                        MessageBox.Show(this,
                                        "The current P1 FRAM record is legacy or " +
                                        "corrupt and cannot be archived. Discard " +
                                        "that P1 resume state to restore the " +
                                        "selected archive?\n\nThis cannot be undone. " +
                                        "P2/P3 storage is untouched.",
                                        "Discard unarchivable P1 checkpoint",
                                        MessageBoxButtons.YesNo,
                                        MessageBoxIcon.Warning) == DialogResult.Yes;
                                });
                                if (!discardConfirmed)
                                    throw new OperationCanceledException(
                                        "Restore cancelled; current P1 FRAM state retained.");
                                archive.Restore(selected, send, true);
                            }
                            confirmed = Query("p1status", 5000);
                        }
                    } catch (Exception error) { restoreError = error; }
                    if (closed || !IsHandleCreated) return;
                    BeginInvoke((MethodInvoker)delegate {
                        if (restoreError != null) {
                            summary.Text = "P1 restore: " + restoreError.Message;
                            MessageBox.Show(this, restoreError.Message,
                                "Restore P1", MessageBoxButtons.OK,
                                MessageBoxIcon.Warning);
                        } else {
                            Display(confirmed);
                            summary.Text = "P1 checkpoint restored for " +
                                selected.ModuleId + ". Resume only on this same CEM.";
                        }
                        UpdateButtons();
                    });
                });
            });
        });
    }

    private void ApplyP1ConnectionMode()
    {
        if (port == null || activePlatform != "p1" || p1Running) return;
        string value = p1ConnectionChoice.SelectedIndex == 1 ? "obd2" : "bench";
        p1ConnectionStatus.Text = "Connection: APPLYING · awaiting ESP";
        RunP1Command("connmode", "{\"op\":\"connmode\",\"value\":\"" +
            value + "\"}", 10000);
    }

    private void ApplyP1Shuffle()
    {
        if (port == null || activePlatform != "p1" || p1Running ||
            p1DumpBusy || p1DiagnosticBusy) return;
        int[] requested;
        try {
            requested = p1ShuffleChoice.SelectedIndex == 1 ?
                ParseP1Shuffle(p1ShuffleInput.Text) :
                p1ShuffleChoice.SelectedIndex == 2 ?
                    new int[] { 0, 1, 2, 3, 4, 5 } :
                p1ShuffleChoice.SelectedIndex == 3 ?
                    new int[] { 2, 4, 5, 0, 3, 1 } : null;
        }
        catch (FormatException error) {
            MessageBox.Show(this, error.Message, "P1 byte order",
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        p1ShuffleStatus.Text = "Order: awaiting ESP";
        p1ApplyShuffle.Enabled = false;
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Exception failure = null;
            try {
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    var command = new Dictionary<string, object> {
                        {"op", "p1shuffle"}
                    };
                    if (requested == null) command.Add("mode", "auto");
                    else {
                        Dictionary<string, object> identity = Query("p1identify", 45000);
                        RequireP1Success(identity, "P1 identify");
                        uint livePart;
                        if (!UInt32.TryParse(JsonText(identity, "part"),
                            NumberStyles.Integer, CultureInfo.InvariantCulture,
                            out livePart) || livePart == 0)
                            throw new InvalidOperationException(
                                "P1 byte order requires a live nonzero part.");
                        command.Add("p1Shuffle", requested);
                        command.Add("expectedPart", livePart);
                    }
                    reply = Query("p1shuffle", 45000, json.Serialize(command));
                    if (!FirmwareConfirmation.IsP1ShuffleAck(reply, requested))
                        throw new InvalidOperationException(
                            JsonText(reply, "error").Length > 0 ?
                            JsonText(reply, "error") :
                            "ESP did not echo the selected P1 byte order.");
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) {
                    p1ShuffleStatus.Text = "Order: UNCONFIRMED";
                    MessageBox.Show(this, failure.Message, "P1 byte order",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                } else {
                    Display(reply);
                    try { history.Event("p1", "byte_order_applied", reply); }
                    catch (Exception) { }
                }
                Poll();
                UpdateButtons();
            });
        });
    }

    private void RunP1Search()
    {
        if (port == null || activePlatform != "p1" || p1Running || p1DumpBusy) return;
        int[] shuffleOverride;
        try {
            shuffleOverride = p1ShuffleChoice.SelectedIndex == 1 ?
                ParseP1Shuffle(p1ShuffleInput.Text) :
                p1ShuffleChoice.SelectedIndex == 2 ?
                    new int[] { 0, 1, 2, 3, 4, 5 } :
                p1ShuffleChoice.SelectedIndex == 3 ?
                    new int[] { 2, 4, 5, 0, 3, 1 } : null;
        } catch (FormatException error) {
            MessageBox.Show(this, error.Message, "P1 byte order",
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        string label = p1Module.Text.Trim().ToUpperInvariant();
        if (!ValidP1Label(label)) {
            MessageBox.Show(this, "Use 1–17 letters, numbers, hyphens, or underscores for the P1 module label.",
                "P1 module label", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        string finalLabel = label;
        string requestedDepth = P1DepthConfirmation.RequestedMode(
            p1DepthChoice.SelectedIndex);
        uint oldAutoLabelPart = p1AutoLabelPart;
        start.Enabled = false;
        p1Resume.Enabled = false;
        summary.Text = "Identifying the live P1 CEM and starting a fresh on-chip search...";
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Exception failure = null;
            string chosenLabel = null;
            uint startedDepthSession = 0;
            string confirmedPacing = "";
            bool discardUnarchivableP1 = false;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    Dictionary<string, object> identified = Query("p1identify", 45000);
                    RequireP1Success(identified, "P1 identify");
                    history.Observe(identified, "p1");
                    uint identifiedPart;
                    if (!UInt32.TryParse(JsonText(identified, "part"),
                        NumberStyles.Integer, CultureInfo.InvariantCulture,
                        out identifiedPart) || identifiedPart == 0)
                        throw new InvalidOperationException("P1 did not return a valid live part number.");
                    string identifiedFingerprint =
                        CemModuleIdentity.FingerprintFromReply(identified);
                    Dictionary<string, object> capability = Query("p1status", 3500);
                    P1DepthConfirmation.RequireFreshSearchCapability(capability);
                    confirmedPacing =
                        P1DepthConfirmation.ConfirmedPacingMode(capability);
                    var archive = new P1CheckpointArchive(SuiteAccess.DataRoot);
                    Dictionary<string, object> archiveProbe = Query(
                        "p1deptharchivepage", 15000,
                        "{\"op\":\"p1deptharchivepage\",\"page\":0}");
                    if (JsonText(archiveProbe, "error") ==
                        "p1_depth_archive_mismatch") {
                        bool discardConfirmed = false;
                        if (closed || !IsHandleCreated)
                            throw new OperationCanceledException(
                                "P1 window closed; checkpoint retained.");
                        Invoke((MethodInvoker)delegate {
                            if (!closed) discardConfirmed =
                                MessageBox.Show(this,
                                "The saved P1 FRAM record is legacy or corrupt " +
                                "and cannot be archived. Discard this P1 " +
                                "resume state and start a fresh search?\n\n" +
                                "This cannot be undone. P2/P3 storage is untouched.",
                                "Discard unarchivable P1 checkpoint",
                                MessageBoxButtons.YesNo,
                                MessageBoxIcon.Warning) == DialogResult.Yes;
                            });
                        if (!discardConfirmed)
                            throw new OperationCanceledException(
                                "Fresh P1 start cancelled; saved state retained.");
                        discardUnarchivableP1 = true;
                    } else {
                        archive.Capture(delegate(string operation,
                            string commandText) {
                            return Query(operation, 15000, commandText);
                        });
                    }
                    uint numericLabel;
                    bool staleNumeric = UInt32.TryParse(finalLabel,
                        NumberStyles.Integer, CultureInfo.InvariantCulture,
                        out numericLabel) && numericLabel != identifiedPart;
                    bool staleDefault = oldAutoLabelPart != 0 &&
                        oldAutoLabelPart != identifiedPart &&
                        finalLabel == P1DefaultLabel(oldAutoLabelPart);
                    bool autoLabel = finalLabel.Length == 0 || staleNumeric ||
                        staleDefault || finalLabel == P1DefaultLabel(identifiedPart) ||
                        finalLabel == p1GeneratedToken ||
                        CemModuleIdentity.HasReservedIdentityPrefix(finalLabel);
                    chosenLabel = autoLabel ? NewP1ModuleToken(identifiedPart) :
                        finalLabel;
                    var command = new Dictionary<string, object>();
                    command.Add("op", "p1depthstart");
                    command.Add("moduleId", chosenLabel);
                    command.Add("expectedPart", identifiedPart);
                    command.Add("platform", "p1");
                    command.Add("prefixDepth", requestedDepth);
                    command.Add("pacingMode", confirmedPacing);
                    if (discardUnarchivableP1)
                        command.Add("discardArchive", true);
                    if (shuffleOverride != null)
                        command.Add("p1Shuffle", shuffleOverride);
                    Dictionary<string, object> beforeStart = Query(
                        "p1depthstatus", 5000);
                    if (JsonText(beforeStart, "platform") != "p1" ||
                        JsonText(beforeStart, "searchProfile") != "depth")
                        throw new InvalidDataException(
                            "ESP P1 session status is unavailable before Start.");
                    uint previousSession =
                        P1DepthConfirmation.SessionId(beforeStart);
                    Exception startError = null;
                    try {
                        reply = Query("p1depthstart",
                            45000, json.Serialize(command));
                        if (!P1DepthConfirmation.StartAck(reply, chosenLabel,
                                requestedDepth, confirmedPacing,
                                out startedDepthSession))
                            startError = new InvalidDataException(
                                "ESP did not confirm the P1 depth session.");
                    } catch (Exception error) { startError = error; }
                    if (startError != null)
                        throw new InvalidDataException(
                            RecoverFailedP1Start(reply, chosenLabel,
                                identifiedFingerprint, identifiedPart,
                                previousSession, requestedDepth,
                                confirmedPacing, startError),
                            startError);
                    string requestedLabel = chosenLabel;
                    Dictionary<string, object> confirmedStatus = null;
                    try {
                        chosenLabel = P1DepthConfirmation.WaitForFreshStart(
                            delegate {
                                confirmedStatus = Query("p1depthstatus", 5000,
                                    json.Serialize(new Dictionary<string, object> {
                                        {"op", "p1depthstatus"},
                                        {"sessionId", startedDepthSession}
                                    }));
                                return confirmedStatus;
                            }, requestedLabel, identifiedFingerprint,
                            startedDepthSession,
                            identifiedPart, requestedDepth, 45000);
                        history.Observe(confirmedStatus, "p1");
                    } catch {
                        try {
                            Query("p1depthstop", 30000, json.Serialize(
                                new Dictionary<string, object> {
                                    {"op", "p1depthstop"},
                                    {"sessionId", startedDepthSession}
                                }));
                        } catch (Exception) { /* Preserve the identity failure. */ }
                        throw;
                    }
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure == null && chosenLabel != null) {
                    p1Module.Text = chosenLabel;
                    p1AutoLabelPart = 0;
                    p1GeneratedToken = chosenLabel;
                    p1DepthSessionId = startedDepthSession;
                    p1DepthStatus.Text =
                        "Depth: live module, profile and byte order confirmed";
                }
                if (failure != null)
                    MessageBox.Show(this, failure.Message, "Native P1 search",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                else summary.Text =
                    CemModuleIdentity.IsGeneratedFallback(chosenLabel) ?
                    "P1 search started. This automatic session label cannot authorize Resume; use a physical-module label for the next fresh run." :
                    "P1 Top-K search started on the ESP; firmware identity and profile confirmed. " +
                    "Only one P1 checkpoint can reside in FRAM at a time.";
                Poll();
                UpdateButtons();
            });
        });
    }

    // A lost or malformed Start ACK is not proof that the ESP stayed idle.
    // Check its new session before sending a session-bound Stop. Never send a
    // global P1 Stop here: another worker may have become active meanwhile.
    private string RecoverFailedP1Start(Dictionary<string, object> reply,
        string requestedModule, string identifiedFingerprint,
        uint expectedPart, uint previousSession, string requestedDepth,
        string requestedPacing, Exception startError)
    {
        Dictionary<string, object> status = null;
        string cleanup = "";
        try { status = Query("p1depthstatus", 5000); }
        catch (Exception error) {
            cleanup = "Live ESP status check failed: " + error.Message;
        }
        uint session;
        uint acknowledged = P1DepthConfirmation.StartResponseSession(
            reply, requestedModule);
        bool belongs = P1DepthConfirmation.StartStatusBelongs(
            status, requestedModule, identifiedFingerprint, expectedPart,
            previousSession, acknowledged, requestedDepth,
            requestedPacing, out session);
        if (belongs && P1DepthConfirmation.Running(status)) {
            try {
                var stopCommand = new Dictionary<string, object> {
                    {"op", "p1depthstop"}, {"sessionId", session}
                };
                Dictionary<string, object> stopReply = Query(
                    "p1depthstop", 30000, json.Serialize(stopCommand));
                if (!P1DepthConfirmation.StartStopAck(stopReply, session))
                    throw new InvalidDataException(
                        "ESP did not confirm a Stop for this P1 session: " +
                        JsonText(stopReply, "error"));
                var releaseWait = Stopwatch.StartNew();
                do {
                    status = Query("p1depthstatus", 5000,
                        json.Serialize(new Dictionary<string, object> {
                            {"op", "p1depthstatus"},
                            {"sessionId", session}
                        }));
                    if (P1DepthConfirmation.StartStopReleased(status, session)) {
                        cleanup = "This P1 session was stopped; ESP CAN/RMT released.";
                        break;
                    }
                    Thread.Sleep(250);
                } while (releaseWait.ElapsedMilliseconds < 15000);
                if (cleanup.Length == 0)
                    cleanup = "Stop was requested for this P1 session, " +
                        "but ESP CAN/RMT release is unconfirmed.";
            } catch (Exception error) {
                cleanup = "This P1 session may still be running; " +
                    "session-bound Stop failed: " + error.Message;
            }
        } else if (status != null &&
                   P1DepthConfirmation.Running(status) && !belongs) {
            cleanup = "A running P1 session could not be attributed to " +
                "this Start; no Stop was sent.";
        }
        string detail = P1DepthConfirmation.StartFailureDetail(
            reply, status, belongs);
        if (detail == "ESP did not confirm the P1 depth session." &&
            startError != null && startError.Message != detail)
            detail += " " + startError.Message;
        return cleanup.Length == 0 ? detail : detail + " " + cleanup;
    }

    private void RunP1DepthStop()
    {
        uint session = p1DepthSessionId;
        if (port == null || session == 0) return;
        p1DepthStopPending = true;
        stop.Enabled = false;
        summary.Text = "Stopping this P1 session; waiting for CAN/RMT release…";
        ThreadPool.QueueUserWorkItem(delegate {
            Exception failure = null;
            try {
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    var command = new Dictionary<string, object> {
                        {"op", "p1depthstop"}, {"sessionId", session}
                    };
                    Dictionary<string, object> reply = Query("p1depthstop",
                        30000, json.Serialize(command));
                    if (JsonText(reply, "op") != "p1depthstop" ||
                        JsonText(reply, "sessionId") != session.ToString(
                            CultureInfo.InvariantCulture) ||
                        JsonText(reply, "error").Length > 0 ||
                        !Flag(reply, "stopping"))
                        throw new InvalidDataException(
                            "ESP did not acknowledge this P1 session Stop.");
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) summary.Text =
                    "P1 Stop acknowledgement failed: " + failure.Message +
                    " · checking live status for CAN release.";
                Poll();
                UpdateButtons();
            });
        });
    }

    private void RunP1BranchNext()
    {
        if (port == null || activePlatform != "p1" || p1Running ||
            p1DumpBusy || p1BranchBusy) return;
        P1BranchPlan plan = p1BranchPlan;
        try {
            if (plan == null && p1ResumeStatus != null &&
                Flag(p1ResumeStatus, "depthCheckpointBranchMode"))
                plan = P1BranchProtocol.OpenPlanFromCheckpointStatus(
                    SuiteAccess.DataRoot, p1ResumeStatus);
            if (plan == null && p1RankOriginStatus != null &&
                !Flag(p1RankOriginStatus, "beamActive"))
                plan = P1BranchProtocol.CreatePlanFromRankStatus(
                    SuiteAccess.DataRoot, p1RankOriginStatus);
            if (plan == null || plan.Complete || plan.Current == null)
                throw new InvalidOperationException(
                    "No verified ranked prefix remains.");
        } catch (Exception error) {
            summary.Text = "P1 branch start blocked: " + error.Message;
            return;
        }
        string action = plan.Current.State ==
            P1BranchPlan.Outcome.Running ? "Resume" : "Start";
        if (MessageBox.Show(this,
            action + " " + P1BranchProtocol.BranchLabel(plan) + " on the " +
            "same physical P1 CEM?\n\nElectronic part: " +
            plan.Key.Part.ToString(CultureInfo.InvariantCulture) +
            "\nModule token: " + plan.Key.ModuleId +
            "\nRank session: " +
            plan.Key.RankSessionId.ToString(CultureInfo.InvariantCulture) +
            "\nByte order: " + String.Join(",", Array.ConvertAll(
                plan.Key.Shuffle, delegate(byte value) {
                    return value.ToString(CultureInfo.InvariantCulture);
                })) +
            "\n\nThe ESP will freshly verify the live part and saved " +
            "profile before sending PIN trials.",
            "Confirm P1 ranked prefix", MessageBoxButtons.YesNo,
            MessageBoxIcon.Warning) != DialogResult.Yes) return;
        p1BranchBusy = true;
        p1BranchPlan = plan;
        UpdateButtons();
        summary.Text = "Checking live CEM and saved branch profile...";
        ThreadPool.QueueUserWorkItem(delegate {
            Exception failure = null;
            uint acknowledgedSession = 0;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException(
                        "ESP disconnected.");
                    Dictionary<string, object> identified =
                        Query("p1identify", 45000);
                    RequireP1Success(identified, "P1 identify");
                    if (!Flag(identified, "identified") ||
                        JsonText(identified, "part") !=
                            plan.Key.Part.ToString(
                                CultureInfo.InvariantCulture))
                        throw new InvalidDataException(
                            "Live P1 part differs from the ranked plan.");
                    Dictionary<string, object> discovery =
                        Query("p1status", 3500);
                    if (!P1DepthConfirmation.Capable(discovery))
                        throw new InvalidDataException(
                            "ESP no longer supports P1 depth branches.");
                    if (plan.Current.State ==
                        P1BranchPlan.Outcome.Running) {
                        P1BranchPlan saved =
                            P1BranchProtocol.OpenPlanFromCheckpointStatus(
                                SuiteAccess.DataRoot, discovery);
                        if (saved.Cursor != plan.Cursor ||
                            !saved.Key.Matches(plan.Key))
                            throw new InvalidDataException(
                                "P1 branch checkpoint differs from this plan.");
                    } else if (!P1BranchProtocol.CheckpointAllowsStart(
                            plan, discovery))
                        throw new InvalidDataException(
                            "Saved ESP checkpoint is not the released " +
                            "predecessor for this prefix.");
                    if (plan.Current.State == P1BranchPlan.Outcome.Planned) {
                        var archive = new P1CheckpointArchive(SuiteAccess.DataRoot);
                        if (archive.Capture(delegate(string operation,
                            string commandText) {
                            return Query(operation, 15000, commandText);
                        }) == null)
                            throw new InvalidDataException(
                                "The predecessor P1 checkpoint could not be archived.");
                    }
                    Dictionary<string, object> command =
                        P1BranchProtocol.BuildCommand(plan);
                    string op = Convert.ToString(command["op"],
                        CultureInfo.InvariantCulture);
                    Dictionary<string, object> reply = Query(op, 150000,
                        json.Serialize(command));
                    if (JsonText(reply, "error") == "unknown_op")
                        throw new InvalidOperationException(
                            "P1 ranked-prefix branches require the " +
                            "updated ESP firmware.");
                    RequireP1Success(reply, "P1 branch");
                    if (!P1BranchProtocol.StartAck(reply, plan,
                            out acknowledgedSession))
                        throw new InvalidDataException(
                            "ESP did not acknowledge the exact ranked " +
                            "prefix, module, and origin profile.");
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                p1BranchBusy = false;
                if (failure == null) {
                    p1DepthSessionId = acknowledgedSession;
                    p1RankOriginStatus = null;
                    summary.Text = "P1 prefix acknowledged; waiting for " +
                        "fresh live part, shuffle, and profile confirmation.";
                } else summary.Text =
                    "P1 branch start blocked: " + failure.Message;
                Poll();
                UpdateButtons();
            });
        });
    }

    private void RunP1DepthReveal()
    {
        uint session = p1DepthSessionId;
        string module = p1DepthConfirmedModule;
        uint part = p1Part;
        if (port == null || session == 0 || module.Length == 0 || part == 0) {
            summary.Text = "P1 reveal requires a confirmed saved module session.";
            return;
        }
        reveal.Enabled = false;
        ThreadPool.QueueUserWorkItem(delegate {
            string wirePin = null;
            string saveError = null;
            Exception failure = null;
            try {
                lock (portLock) {
                    var command = new Dictionary<string, object> {
                        {"op", "p1depthreveal"}, {"sessionId", session}
                    };
                    Dictionary<string, object> reply = Query("p1depthreveal",
                        15000, json.Serialize(command));
                    if (!P1DepthConfirmation.VerifiedWirePin(reply, session,
                            module, part, out wirePin))
                        throw new InvalidDataException(
                            "ESP did not return a saved session PIN with two recorded positive replies.");
                    try { history.SaveVerifiedPin("p1", wirePin, reply, module); }
                    catch (Exception error) { saveError = error.Message; }
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) summary.Text =
                    "P1 PIN reveal: " + failure.Message;
                else {
                    MessageBox.Show(this, "P1 part " + part +
                        "\n" + P1DepthConfirmation.SavedRevealLabel(true) + wirePin,
                        "Saved P1 PIN", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    summary.Text = saveError == null ?
                        "P1 search PIN saved under its module/session/profile; current CEM not rechecked." :
                        "Saved PIN returned; local record could not be saved: " + saveError;
                }
                Poll();
                UpdateButtons();
            });
        });
    }

    private void RunP1Resume()
    {
        Dictionary<string, object> saved = p1ResumeStatus;
        if (port == null || activePlatform != "p1" || p1Running ||
            p1DumpBusy || saved == null ||
            !(FirmwareConfirmation.CanResumeP1Depth(saved) ||
              FirmwareConfirmation.CanResumeP1(saved))) return;
        bool resumeDepth = FirmwareConfirmation.CanResumeP1Depth(saved);
        string keyPrefix = resumeDepth ? "depthCheckpoint" : "checkpoint";
        string module = JsonText(saved, keyPrefix + "Module");
        string part = JsonText(saved, keyPrefix + "Part");
        string profile = JsonText(saved, keyPrefix + "ProfileId");
        uint sessionId = UInt32.Parse(JsonText(saved, keyPrefix + "SessionId"),
            CultureInfo.InvariantCulture);
        object shuffle = saved[keyPrefix + "Shuffle"];
        if (MessageBox.Show(this,
            "Resume only on the same physical P1 CEM. Part numbers are not unique.\n\n" +
            "Saved part: " + part + "\nModule token: " + module +
            "\nProfile: " + profile + "\nSession: " + sessionId +
            "\nSaved byte order: " + json.Serialize(shuffle) +
            "\n\nOnly the most recent P1 session remains in ESP FRAM. " +
            "Confirm this exact CEM is connected?",
            "Resume saved P1 search", MessageBoxButtons.YesNo,
            MessageBoxIcon.Warning) != DialogResult.Yes) return;
        p1ReconnectPending = false;
        p1ReconnectWatch = null;
        p1Resume.Enabled = false;
        start.Enabled = false;
        summary.Text = "Re-identifying the physical P1 CEM before resume...";
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Exception failure = null;
            bool usedDepth = false;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP disconnected.");
                    Dictionary<string, object> identity = Query("p1identify", 45000);
                    RequireP1Success(identity, "P1 identify");
                    if (!Flag(identity, "identified") ||
                        JsonText(identity, "part") != part)
                        throw new InvalidOperationException(
                            "Live P1 part differs from the saved checkpoint. Resume was blocked.");
                    CemModuleIdentity.RequireMatch(identity, module);
                    Dictionary<string, object> capability = Query("p1status", 3500);
                    usedDepth = resumeDepth;
                    if (resumeDepth && !P1DepthConfirmation.Capable(capability))
                        throw new InvalidOperationException(
                            "ESP no longer advertises P1 depth resume capability.");
                    string savedDepth = JsonText(saved,
                        keyPrefix + "PrefixDepthRequested");
                    string savedPacing = JsonText(saved,
                        keyPrefix + "PacingRequested");
                    if (usedDepth && !P1DepthConfirmation.ValidSavedResumePolicy(
                            savedDepth, savedPacing))
                        throw new InvalidDataException(
                            "Saved P1 depth/pacing profile is missing or invalid.");
                    var command = new Dictionary<string, object> {
                        {"op", usedDepth ? "p1depthresume" : "p1resume"},
                        {usedDepth ? "moduleId" : "module", module},
                        {"expectedPart", UInt32.Parse(part,
                            CultureInfo.InvariantCulture)},
                        {"sessionId", sessionId}
                    };
                    if (usedDepth) {
                        command.Add("platform", "p1");
                        command.Add("confirm", true);
                        command.Add("p1Shuffle", shuffle);
                        command.Add("profileFingerprint", UInt32.Parse(
                            JsonText(saved, keyPrefix + "ProfileFingerprint"),
                            CultureInfo.InvariantCulture));
                    } else {
                        command.Add("confirm", true);
                        command.Add("p1Shuffle", shuffle);
                    }
                    reply = Query(usedDepth ? "p1depthresume" : "p1resume",
                        150000, json.Serialize(command));
                    if (usedDepth) {
                        if (!P1DepthConfirmation.ResumeAck(reply, module,
                                sessionId, UInt32.Parse(part,
                                    CultureInfo.InvariantCulture), profile,
                                UInt32.Parse(JsonText(saved,
                                    keyPrefix + "ProfileFingerprint"),
                                    CultureInfo.InvariantCulture),
                                savedDepth, savedPacing))
                            throw new InvalidDataException(
                                "ESP did not confirm this saved P1 depth session.");
                    } else RequireP1Success(reply, "P1 resume");
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                summary.Text = failure != null ?
                    "P1 resume blocked: " + failure.Message :
                    usedDepth ?
                    "P1 depth resume accepted; waiting for live part, profile and byte-order confirmation." :
                    "P1 checkpoint resumed on the re-identified CEM.";
                if (failure == null && usedDepth) p1DepthSessionId = sessionId;
                Poll();
                UpdateButtons();
            });
        });
    }

    private static bool ValidP1Label(string label)
    {
        if (label.Length > 17) return false;
        foreach (char c in label)
            if (!(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') &&
                c != '-' && c != '_') return false;
        return true;
    }

    private static int[] ParseP1Shuffle(string value)
    {
        string[] pieces = (value ?? "").Split(',');
        if (pieces.Length != 6)
            throw new FormatException("Enter six distinct indices 0–5, such as 2,4,5,0,3,1.");
        var order = new int[6];
        var seen = new bool[6];
        for (int i = 0; i < order.Length; ++i) {
            int index;
            if (!Int32.TryParse(pieces[i].Trim(), NumberStyles.None,
                    CultureInfo.InvariantCulture, out index) ||
                index < 0 || index > 5 || seen[index])
                throw new FormatException("P1 byte order must contain each index 0–5 exactly once.");
            seen[index] = true;
            order[i] = index;
        }
        return order;
    }

    private static string P1ShuffleStatusText(Dictionary<string, object> row)
    {
        object raw;
        if (!row.TryGetValue("p1Shuffle", out raw)) return "";
        var values = raw as System.Collections.IEnumerable;
        if (values == null) return "";
        var result = new List<string>();
        foreach (object item in values)
            result.Add(Convert.ToString(item, CultureInfo.InvariantCulture));
        return result.Count == 6 ? String.Join(",", result.ToArray()) : "";
    }

    private static string P1DefaultLabel(uint part)
    {
        return "P1-" + part.ToString("D10", CultureInfo.InvariantCulture) +
            "-001";
    }

    private static string NewP1ModuleToken(uint part)
    {
        return ModuleSessionPaths.NewAutomaticP1ModuleToken(part);
    }

    private static void RequireP1Success(Dictionary<string, object> reply,
        string operation)
    {
        if (reply == null) throw new IOException(operation + " returned no response.");
        string error = JsonText(reply, "error");
        if (!String.IsNullOrEmpty(error)) throw new InvalidOperationException(
            operation + ": " + error);
    }

    private void RunP1Command(string op, string command, int timeoutMs)
    {
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Exception failure = null;
            try { lock (portLock) {
                if (port != null) reply = Query(op, timeoutMs, command);
            } } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                string error = failure != null ? failure.Message : JsonText(reply, "error");
                if (op == "connmode") {
                    string desired = "";
                    try {
                        var request = json.Deserialize<Dictionary<string, object>>(command);
                        desired = JsonText(request, "value");
                    } catch (Exception) { }
                    if (!FirmwareConfirmation.IsConnectionAck(reply, "p1", desired)) {
                        p1ConnectionStatus.Text = "Connection: UNCONFIRMED · refresh status";
                        if (error.Length == 0) error = "ESP did not echo the requested P1 connection mode.";
                    } else {
                        p1ConnectionStatus.Text = "Connection: " +
                            desired.ToUpperInvariant() + " · ESP confirmed";
                        try { history.Event("p1", "connection_applied", reply); }
                        catch (Exception) { }
                    }
                }
                if (!String.IsNullOrEmpty(error)) MessageBox.Show(this, error,
                    "P1 " + op, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                Poll();
            });
        });
    }

    private void RunP1Diagnostic(string op)
    {
        if (port == null || activePlatform != "p1" || p1Running ||
            p1DumpBusy || p1DiagnosticBusy ||
            (op == "p1pulseaudit" && p1Part == 0)) return;
        p1DiagnosticBusy = true;
        summary.Text = op == "p1pulseaudit" ?
            "Auditing 32 rejected P1 trials and their RMT/CAN timing..." :
            "Checking the isolated P1 FRAM journal...";
        UpdateButtons();
        uint expectedPart = p1Part;
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Dictionary<string, object> afterStatus = null;
            Exception failure = null;
            string identityError = "";
            try {
                lock (portLock) {
                    if (port == null) throw new IOException("ESP USB disconnected.");
                    string command = op == "p1pulseaudit" ?
                        "{\"op\":\"p1pulseaudit\",\"expectedPart\":" +
                        expectedPart.ToString(CultureInfo.InvariantCulture) + "}" :
                        "{\"op\":\"p1framdiag\"}";
                    reply = Query(op, op == "p1pulseaudit" ? 60000 : 15000,
                        command);
                    if (op == "p1pulseaudit") {
                        if (Flag(reply, "completed") && Flag(reply, "clean") &&
                            Flag(reply, "frameAssociationVerified") &&
                            JsonText(reply, "part") ==
                            expectedPart.ToString(CultureInfo.InvariantCulture)) {
                            // The bounded audit sends FF C8 and clears live
                            // identity. Restore it so a universal firmware
                            // can offer Search without another manual step.
                            try {
                                Dictionary<string, object> identified =
                                    Query("p1identify", 45000);
                                if (!Flag(identified, "identified") ||
                                    JsonText(identified, "part") !=
                                    expectedPart.ToString(CultureInfo.InvariantCulture))
                                    identityError = "live_part_changed_or_identify_failed";
                            } catch (Exception error) {
                                identityError = "reidentify_failed: " + error.Message;
                            }
                        }
                        try { afterStatus = Query("p1status", 3500); }
                        catch (Exception) { /* Poll retries a transient status miss. */ }
                    }
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (afterStatus != null) Display(afterStatus);
                else if (op == "p1pulseaudit") p1SearchCapable = false;
                if (identityError.Length > 0) p1SearchCapable = false;
                p1DiagnosticBusy = false;
                string error = failure != null ? failure.Message : JsonText(reply, "error");
                if (op == "p1pulseaudit" && failure == null && reply != null) {
                    uint reportedPart;
                    bool samePart = UInt32.TryParse(JsonText(reply, "part"),
                        NumberStyles.Integer, CultureInfo.InvariantCulture,
                        out reportedPart) && reportedPart == expectedPart;
                    bool verified = Flag(reply, "frameAssociationVerified") &&
                        samePart &&
                        Flag(reply, "clean") && Flag(reply, "completed");
                    string reason = JsonText(reply, "auditReason");
                    if (reason.Length == 0 && !verified)
                        reason = !samePart ? "live_part_changed" :
                            error.Length > 0 ? error : "frame_association_unverified";
                    if (identityError.Length > 0) reason = identityError;
                    string message = "P1 timing audit for part " +
                        JsonText(reply, "part") + ": " +
                        JsonText(reply, "captured") + "/" +
                        JsonText(reply, "attempted") + " captures (missed " +
                        JsonText(reply, "missedCaptures") + ").\n" +
                        "Inter-frame gap min/median/max: " +
                        JsonText(reply, "minGapTicks") + "/" +
                        JsonText(reply, "medianGapTicks") + "/" +
                        JsonText(reply, "maxGapTicks") +
                        " ticks at 100 ns/tick (" +
                        JsonText(reply, "minGapNs") + "/" +
                        JsonText(reply, "medianGapNs") + "/" +
                        JsonText(reply, "maxGapNs") + " ns).\n" +
                        (verified ? "Frame capture passed on this module. " :
                        "Frame capture failed: " + reason + ". ") +
                        (identityError.Length > 0 ?
                        "Live identity could not be restored: " + identityError + ". " : "") +
                        "Experimental Search availability follows live firmware status; Start/Resume performs its own timing check. B0 ranking and PIN recovery remain unproven.";
                    summary.Text = verified && identityError.Length == 0 ?
                        "P1 frame capture passed for part " + reportedPart +
                        " · Start repeats timing check" :
                        "P1 timing audit failed · " + reason;
                    MessageBox.Show(this, message, "P1 timing audit",
                        MessageBoxButtons.OK, verified && identityError.Length == 0 ? MessageBoxIcon.Information :
                        MessageBoxIcon.Warning);
                } else if (!String.IsNullOrEmpty(error)) {
                    summary.Text = "P1 diagnostic: " + error;
                    MessageBox.Show(this, error, "P1 diagnostic",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                } else if (op == "p1framdiag") {
                    bool clean = Flag(reply, "completed") && Flag(reply, "clean") &&
                        JsonText(reply, "guardBeforeCrc32") ==
                        JsonText(reply, "guardAfterCrc32");
                    string message = clean ?
                        "P1 FRAM check passed. Other checkpoint ranges have the same CRC32: " +
                        JsonText(reply, "guardAfterCrc32") + "." :
                        "P1 FRAM check did not pass. Leave saved searches untouched.";
                    summary.Text = message;
                    MessageBox.Show(this, message, "P1 FRAM check",
                        MessageBoxButtons.OK, clean ? MessageBoxIcon.Information :
                        MessageBoxIcon.Warning);
                } else {
                    summary.Text = "P1 diagnostic returned no result.";
                    MessageBox.Show(this, summary.Text, "P1 diagnostic",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                UpdateButtons();
                Poll();
            });
        });
    }

    private void RunP1Dump(string kind)
    {
        if (port == null || activePlatform != "p1" || p1DumpBusy ||
            (p1Running && !P1DepthConfirmation.FoundOverridesGeneric(
                p1LastStatus, p1TerminalFoundDepth)) ||
            (kind != "eeprom" && kind != "flash"))
            return;
        string currentModule = p1Module.Text.Trim().ToUpperInvariant();
        if (!ValidP1Label(currentModule)) {
            MessageBox.Show(this, "Enter a valid current P1 module label or leave it blank for a fresh session token.",
                "P1 module label", MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            return;
        }
        uint displayedPart = p1Part;
        string suggestedPart = displayedPart == 0 ? "CEM" :
            displayedPart.ToString(CultureInfo.InvariantCulture);
        string requestedExport;
        using (var chooser = new SaveFileDialog()) {
            chooser.Title = "Save verified P1 " + kind + " dump";
            chooser.Filter = "Binary image (*.bin)|*.bin";
            chooser.FileName = "P1_" + suggestedPart + "_" +
                (kind == "eeprom" ? "RightMCU_EEPROM" :
                    "RightMCU_Flash") + "_" +
                DateTime.Now.ToString("yyyyMMdd_HHmmss",
                    CultureInfo.InvariantCulture) + ".bin";
            chooser.InitialDirectory = Environment.GetFolderPath(
                Environment.SpecialFolder.MyDocuments);
            chooser.OverwritePrompt = true;
            if (chooser.ShowDialog(this) != DialogResult.OK) return;
            requestedExport = chooser.FileName;
        }
        p1DumpBusy = true;
        p1DumpCancel = false;
        p1DumpProgress.Value = 0;
        p1DumpPercent.Text = "0.0% · waiting";
        pollTimer.Stop();
        summary.Text = kind == "eeprom" ?
            "Identifying P1 CEM · two verified live EEPROM reads · save 4 KB..." :
            "Identifying the live P1 CEM before " + kind + " read...";
        UpdateButtons();
        ThreadPool.QueueUserWorkItem(delegate {
            P1UsbDumpResult result = null;
            string exportedPath = "";
            Exception failure = null;
            Exception exportFailure = null;
            var watch = Stopwatch.StartNew();
            var samples = new Queue<Tuple<long, long>>();
            long lastUiMs = -1000;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP USB disconnected.");
                    Dictionary<string, object> identified = Query("p1identify", 45000);
                    RequireP1Success(identified, "P1 identify");
                    uint expectedPart;
                    if (!UInt32.TryParse(JsonText(identified, "part"),
                            NumberStyles.Integer, CultureInfo.InvariantCulture,
                            out expectedPart) || expectedPart == 0)
                        throw new InvalidOperationException(
                            "P1 memory read requires a valid live part number.");
                    if (displayedPart != 0 && displayedPart != expectedPart &&
                        currentModule.Length > 0)
                        throw new InvalidOperationException(
                            "The live P1 part changed. Confirm the current module label before reading.");
                    string path = history.NewDumpPath("p1", expectedPart, kind);
                    result = P1UsbDumpReceiver.Read(port, kind, path, expectedPart,
                        delegate(long done, long total) {
                            long nowMs = watch.ElapsedMilliseconds;
                            samples.Enqueue(Tuple.Create(done, nowMs));
                            while (samples.Count > 1 &&
                                samples.Peek().Item2 < nowMs - 3000)
                                samples.Dequeue();
                            if (nowMs - lastUiMs < 160 && done < total) return;
                            lastUiMs = nowMs;
                            Tuple<long, long> first = samples.Peek();
                            double dt = Math.Max(0.001,
                                (nowMs - first.Item2) / 1000.0);
                            double bytesPerSecond = samples.Count > 1 ?
                                (done - first.Item1) / dt :
                                done / Math.Max(0.001, nowMs / 1000.0);
                            if (closed || !IsHandleCreated) return;
                            BeginInvoke((MethodInvoker)delegate {
                                if (closed) return;
                                int percent = (int)(100 * done / Math.Max(1, total));
                                p1DumpProgress.Value = MemoryReadProgress.Calculate(
                                    done, total, p1DumpProgress.Maximum);
                                p1DumpPercent.Text =
                                    MemoryReadProgress.PercentText(done, total);
                                summary.Text = (kind == "eeprom" ?
                                    "P1 EEPROM live × 2" :
                                    "P1 FLASH read") + " · " + percent + "% · " +
                                    done.ToString("N0", CultureInfo.InvariantCulture) +
                                    "/" + total.ToString("N0",
                                        CultureInfo.InvariantCulture) + " bytes";
                                tumbler.SetP1(expectedPart.ToString(
                                    CultureInfo.InvariantCulture),
                                    p1ConnectionChoice.SelectedIndex == 1 ?
                                        "obd2" : "bench", "READING " + kind,
                                    true, bytesPerSecond / 1024.0, 0, 0, 0, "");
                                tumbler.SetTimingTitle("ETA TO DUMP");
                                tumbler.SetTiming(SearchTiming.ForP1Dump(true,
                                    p1TotalElapsed, done, total,
                                    bytesPerSecond));
                            });
                        }, delegate { return closed || p1DumpCancel; },
                        null, currentModule, SuiteAccess.DataRoot);
                    history.RecordVerifiedDump("p1", identified, result);
                    try {
                        exportedPath = VerifiedDumpExporter.Export(
                            result.BinaryPath, requestedExport,
                            result.Sha256, true);
                    } catch (Exception error) {
                        // The two-pass read and canonical publication already
                        // succeeded. A removable-drive or destination failure
                        // must not discard or mislabel that verified result.
                        exportFailure = error;
                        exportedPath = result.BinaryPath;
                    }
                }
            } catch (Exception error) {
                failure = error;
                try { lock (portLock) {
                    if (port != null && port.IsOpen)
                        Query("p1stop", 15000);
                } } catch (Exception) { }
            }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                p1DumpBusy = false;
                p1DumpCancel = false;
                pollTimer.Start();
                if (failure != null) {
                    p1DumpProgress.Value = 0;
                    p1DumpPercent.Text = "Dump not exported";
                    MessageBox.Show(this, failure.Message, "P1 memory read",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                } else if (result != null) {
                    p1DumpProgress.Value = p1DumpProgress.Maximum;
                    p1DumpPercent.Text = "100.0% · verified";
                    string exportNotice = exportFailure == null ?
                        "Your verified copy: " + exportedPath :
                        "The verified read was saved internally, but the selected copy could not be written:\n" +
                        exportFailure.Message + "\n\nCanonical verified dump: " +
                        result.BinaryPath;
                    MessageBox.Show(this, "Two independent P1 hardware reads matched.\n" +
                        (kind == "eeprom" ?
                            result.McuPartId == "0xc411" || result.McuPartId == "0xc410" ||
                            result.McuPartId == "0xc001" || result.McuPartId == "0xc000" ?
                            "Saved 4,096 bytes read live from the right MCU in one session.\n" :
                            "Saved 4,096 bytes: first 1,024 are FF placeholders; remaining 3,072 were read live.\n" : "") +
                        exportNotice +
                        "\nCanonical history copy: " + result.BinaryPath +
                        "\nTimestamped backup: " + result.BackupPath +
                        "\nSHA-256: " + result.Sha256,
                        "P1 memory read complete", MessageBoxButtons.OK,
                        exportFailure == null ? MessageBoxIcon.Information :
                            MessageBoxIcon.Warning);
                    VerifiedDumpHexDialog.ShowDump(this, exportedPath,
                        "P1 " + kind.ToUpperInvariant() + " · " +
                        result.Part.ToString(CultureInfo.InvariantCulture),
                        result.Sha256);
                }
                Poll();
                UpdateButtons();
            });
        });
    }

    private void RunP1KnownPinUnlock()
    {
        if (port == null || activePlatform != "p1" ||
            (p1Running && !P1DepthConfirmation.FoundOverridesGeneric(
                p1LastStatus, p1TerminalFoundDepth)) || p1DumpBusy) return;
        string enteredPin;
        using (var dialog = new Form { Text = "P1 known PIN unlock",
            ClientSize = new Size(395, 205), StartPosition = FormStartPosition.CenterParent,
            FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false,
            MinimizeBox = false, Font = Font }) {
            var prompt = new Label { Text = "Verified PIN (wire B0–B5; no shuffle):",
                Location = new Point(17, 14), AutoSize = true };
            var input = new TextBox { Location = new Point(17, 43), Width = 260,
                MaxLength = 12, UseSystemPasswordChar = true };
            var show = new CheckBox { Text = "Show", Location = new Point(290, 45),
                AutoSize = true };
            show.CheckedChanged += delegate { input.UseSystemPasswordChar = !show.Checked; };
            var validation = new Label { Text = "", ForeColor = Color.DarkRed,
                Location = new Point(17, 76), Size = new Size(365, 20) };
            var recall = new Button { Text = "Recall verified record...",
                Location = new Point(17, 105), Size = new Size(180, 30) };
            recall.Click += delegate {
                if (p1Part == 0) {
                    validation.Text = "Identify the live CEM first.";
                    return;
                }
                try {
                    string recalled = HistoryPinPicker.Select(dialog, history, "p1",
                        p1Part.ToString(CultureInfo.InvariantCulture),
                        p1Module.Text.Trim().ToUpperInvariant(), p1LastStatus);
                    if (recalled != null) input.Text = recalled;
                } catch (Exception error) { validation.Text = error.Message; }
            };
            var unlock = new Button { Text = "Verify PIN", Location = new Point(174, 155),
                Size = new Size(104, 32) };
            var cancel = new Button { Text = "Cancel", Location = new Point(286, 155),
                Size = new Size(92, 32), DialogResult = DialogResult.Cancel };
            unlock.Click += delegate {
                if (input.Text.Length != 12 ||
                    !System.Text.RegularExpressions.Regex.IsMatch(input.Text, "^[0-9]{12}$")) {
                    validation.Text = "Enter exactly 12 decimal digits."; return;
                }
                dialog.DialogResult = DialogResult.OK;
                dialog.Close();
            };
            dialog.Controls.AddRange(new Control[] { prompt, input, show,
                validation, recall, unlock, cancel });
            dialog.AcceptButton = unlock;
            dialog.CancelButton = cancel;
            if (dialog.ShowDialog(this) != DialogResult.OK) return;
            enteredPin = input.Text;
            input.Clear();
        }
        string pin = enteredPin;
        string enteredModule = p1Module.Text.Trim().ToUpperInvariant();
        bool explicitModule = ValidP1Label(enteredModule) &&
            enteredModule != p1GeneratedToken &&
            enteredModule != P1DefaultLabel(p1Part);
        string requestedModule = explicitModule ||
            enteredModule == p1ConfirmedModuleToken &&
            p1ConfirmedModuleToken.Length > 0 ? enteredModule : "";
        knownPin.Enabled = false;
        summary.Text = "Identifying P1 CEM before known PIN verification...";
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Exception failure = null;
            string historyWarning = "";
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP USB disconnected.");
                    Dictionary<string, object> identified = Query("p1identify", 45000);
                    RequireP1Success(identified, "P1 identify");
                    uint actual;
                    if (!UInt32.TryParse(JsonText(identified, "part"),
                        NumberStyles.Integer, CultureInfo.InvariantCulture,
                        out actual) || actual == 0)
                        throw new InvalidOperationException(
                            "P1 did not return a valid live part number.");
                    var unlockCommand = new Dictionary<string, object> {
                        {"op", "p1unlock"}, {"pin", pin},
                        {"expectedPart", actual}
                    };
                    if (requestedModule.Length > 0)
                        unlockCommand["module"] = requestedModule;
                    reply = Query("p1unlock", 25000,
                        json.Serialize(unlockCommand));
                    RequireP1Success(reply, "P1 known PIN unlock");
                    if (!Flag(reply, "verified") || !Flag(reply, "hasPin"))
                        throw new InvalidOperationException(
                            "P1 did not confirm a verified unlock; memory read stays locked.");
                    if (requestedModule.Length > 0 &&
                        JsonText(reply, "moduleLabel") != requestedModule)
                        throw new InvalidDataException(
                            "P1 unlock confirmed a different module label.");
                    try {
                        var verified = new Dictionary<string, object>(reply);
                        verified["pin"] = pin;
                        history.SaveVerifiedPin("p1", pin, verified,
                            requestedModule);
                    } catch (Exception error) {
                        historyWarning = " Local PIN history: " + error.Message;
                    }
                }
            } catch (Exception error) { failure = error; }
            finally { pin = null; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null)
                    MessageBox.Show(this, failure.Message, "P1 known PIN unlock",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                else {
                    string confirmedModule = JsonText(reply, "moduleLabel");
                    if (ValidP1Label(confirmedModule)) {
                        p1ConfirmedModuleToken = confirmedModule;
                        if (p1ResumeStatus == null) {
                            p1Module.Text = confirmedModule;
                            p1GeneratedToken = "";
                            p1AutoLabelPart = 0;
                        }
                        summary.Text = "P1 known PIN verified on live CEM · module " +
                            confirmedModule + "." + historyWarning;
                    } else summary.Text =
                        "P1 known PIN verified on live CEM · module unconfirmed." +
                        historyWarning;
                }
                Poll();
                UpdateButtons();
            });
        });
    }

    internal string TakeP1HandoffPin()
    {
        string pin = p1HandoffPin;
        p1HandoffPin = null;
        return pin;
    }

    private void BeginP1Handoff()
    {
        uint depthSession = p1DepthSessionId;
        uint depthPart = p1Part;
        string depthModule = p1DepthConfirmedModule;
        bool depthRoute = p1DepthCapable && depthSession != 0 &&
            depthModule.Length > 0 &&
            (p1HasPin || p1DepthSavedPinAvailable);
        if (port == null || activePlatform != "p1" ||
            !(p1HasPin || depthRoute) ||
            (p1Running && !P1DepthConfirmation.FoundOverridesGeneric(
                p1LastStatus, p1TerminalFoundDepth)) || p1DumpBusy) return;
        DialogResult choice = MessageBox.Show(this,
            "Hold the ESP's physical PIN reveal button, then click OK. " +
            "The saved PIN will be copied to the clipboard for up to 60 seconds. " +
            "In the V200 reader, select Known PIN and paste it. Other apps can read " +
            "the clipboard during this window.",
            "Copy verified P1 PIN to V200", MessageBoxButtons.OKCancel,
            MessageBoxIcon.Information);
        if (choice != DialogResult.OK) return;
        p1Handoff.Enabled = false;
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            string revealedPin = null;
            Exception failure = null;
            try {
                SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port == null) throw new IOException("ESP USB disconnected.");
                    if (depthRoute) {
                        reply = Query("p1depthreveal", 15000,
                            json.Serialize(new Dictionary<string, object> {
                                {"op", "p1depthreveal"},
                                {"sessionId", depthSession}
                            }));
                        if (!P1DepthConfirmation.VerifiedWirePin(reply,
                                depthSession, depthModule, depthPart,
                                out revealedPin))
                            throw new InvalidDataException(
                                "ESP did not return the verified saved P1 depth PIN.");
                    } else {
                        reply = Query("p1reveal", 10000);
                        RequireP1Success(reply, "P1 reveal");
                        revealedPin = JsonText(reply, "pin");
                    }
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) {
                    MessageBox.Show(this, failure.Message, "P1 V200 handoff",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    UpdateButtons();
                    return;
                }
                string pin = revealedPin;
                uint part;
                if (pin.Length != 12 ||
                    !System.Text.RegularExpressions.Regex.IsMatch(pin, "^[0-9]{12}$") ||
                    !UInt32.TryParse(JsonText(reply, "part"),
                        NumberStyles.Integer, CultureInfo.InvariantCulture,
                        out part) || part == 0 || p1Part != 0 && part != p1Part) {
                    MessageBox.Show(this,
                        "P1 reveal did not return a saved PIN matching the reported part.",
                        "P1 V200 handoff", MessageBoxButtons.OK,
                        MessageBoxIcon.Warning);
                    UpdateButtons();
                    return;
                }
                try {
                    try { history.SaveVerifiedPin("p1", pin, reply,
                        depthRoute ? depthModule : p1Module.Text.Trim()); }
                    catch (Exception) { /* Handoff still works if history is unavailable. */ }
                    Clipboard.SetText(pin, TextDataFormat.UnicodeText);
                    p1HandoffPin = pin;
                    Disconnect();
                    Close();
                } catch (System.Runtime.InteropServices.ExternalException error) {
                    MessageBox.Show(this, "Clipboard unavailable: " + error.Message,
                        "P1 V200 handoff", MessageBoxButtons.OK,
                        MessageBoxIcon.Warning);
                    UpdateButtons();
                }
            });
        });
    }

    private void SendAction(string op)
    {
        if (port == null || String.IsNullOrEmpty(op)) return;
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Dictionary<string, object> p2FoundStatus = null;
            Exception failure = null;
            try {
                if (op == "start" || op == "p2reveal" ||
                    op == "p1reveal" || op == "reveal")
                    SuiteAccess.CheckEntitlement();
                lock (portLock) {
                    if (port != null) {
                        if (op == "p2reveal")
                            p2FoundStatus = Query("p2status", 3500);
                        reply = Query(op,
                            op == "p2identify" ? 65000 :
                            op == "p1identify" ? 45000 :
                            op == "p1stop" || op == "p2stop" ? 20000 : 10000);
                    }
                }
            }
            catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null) {
                    MessageBox.Show(this, failure.Message, "ESP " + op,
                        MessageBoxButtons.OK, MessageBoxIcon.Error);
                } else if (reply != null) {
                    string error = JsonText(reply, "error");
                    if (!String.IsNullOrEmpty(error))
                        MessageBox.Show(this, error, "ESP " + op,
                            MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    else if (op == "p2reveal" || op == "p1reveal" || op == "reveal") {
                        string platform = op == "p1reveal" ? "p1" :
                            op == "p2reveal" ? "p2" : "p3";
                        bool p2Bound = false;
                        if (platform == "p1") {
                            try { history.SaveVerifiedPin(platform,
                                JsonText(reply, "pin"), reply, p1Module.Text.Trim()); }
                            catch (Exception) { /* Reveal remains available without local storage. */ }
                        } else if (platform == "p2") {
                            string reported = JsonText(reply, "pin");
                            bool bound = P2ByteOrder.ConfirmedReveal(
                                p2FoundStatus, reply);
                            p2Bound = bound;
                            if (reported.Length != 12 ||
                                !System.Text.RegularExpressions.Regex.IsMatch(
                                    reported, "^[0-9]{12}$") ||
                                (Flag(reply, "identityBound") && !bound)) {
                                MessageBox.Show(this,
                                    "The P2 PIN reply did not match the saved checkpoint session and profile. The code was hidden.",
                                    "P2 identity mismatch", MessageBoxButtons.OK,
                                    MessageBoxIcon.Warning);
                                return;
                            }
                            if (bound) {
                                try {
                                    history.Observe(p2FoundStatus, "p2");
                                    history.SaveVerifiedPin("p2", reported,
                                        reply, JsonText(reply, "moduleLabel"));
                                } catch (Exception saveError) {
                                    summary.Text = "P2 PIN was reported, but its local history could not be saved: " +
                                        saveError.Message;
                                }
                            }
                        }
                        MessageBox.Show(this,
                            (platform == "p2" ?
                                P2ByteOrder.SavedRevealLabel(p2Bound) :
                                platform == "p1" ?
                                P1DepthConfirmation.SavedRevealLabel(false) :
                                "Verified PIN: ") + JsonText(reply, "pin"),
                            "Saved PIN", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    }
                    else summary.Text = "ESP " + op + " accepted.";
                    Poll();
                }
            });
        });
    }

    private void SendPacing()
    {
        if (port == null || !pacingSupported || pacingChoice.SelectedIndex < 0) return;
        string platform = activePlatform;
        string op = platform == "p1" ? "p1pacing" :
            platform == "p2" ? "p2pacing" :
            platform == "p3" ? "p3pacing" : "";
        if (op.Length == 0) return;
        string mode = platform != "p3" ?
            new string[] { "auto", "turbo", "fast", "safe" }[pacingChoice.SelectedIndex] :
            pacingChoice.SelectedIndex == 0 ? "auto" : "safe";
        applyPacing.Enabled = false;
        activePacing.Text = "Active: APPLYING · awaiting ESP";
        ThreadPool.QueueUserWorkItem(delegate {
            Dictionary<string, object> reply = null;
            Exception failure = null;
            try {
                lock (portLock) {
                    if (port != null) reply = Query(op, 10000,
                        "{\"op\":\"" + op + "\",\"mode\":\"" + mode + "\"}");
                }
            } catch (Exception error) { failure = error; }
            if (closed || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (failure != null ||
                    !FirmwareConfirmation.IsPacingAck(reply, platform, mode)) {
                    activePacing.Text = "Active: UNCONFIRMED · refresh status";
                    tumbler.SetPacingBadge("UNCONFIRMED");
                    MessageBox.Show(this, failure != null ? failure.Message :
                        reply == null ? "No ESP reply." :
                        JsonText(reply, "error").Length > 0 ?
                            JsonText(reply, "error") :
                            "ESP did not echo the requested pacing mode.",
                        "Search pacing", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                } else {
                    Display(reply);
                    try { history.Event(platform, "pacing_applied", reply); }
                    catch (Exception) { }
                }
                Poll();
                UpdateButtons();
            });
        });
    }

    private Dictionary<string, object> Query(string op, int timeoutMs,
        string command = null)
    {
        port.WriteLine(command ?? "{\"op\":\"" + op + "\"}");
        var watch = Stopwatch.StartNew();
        long deadlineMs = timeoutMs;
        long hardDeadlineMs = Math.Max(timeoutMs, 45000);
        while (watch.ElapsedMilliseconds < deadlineMs) {
            port.ReadTimeout = Math.Max(1, Math.Min(400,
                (int)(deadlineMs - watch.ElapsedMilliseconds)));
            string line;
            try { line = port.ReadLine(); }
            catch (TimeoutException) { continue; }
            if (!line.TrimStart().StartsWith("{", StringComparison.Ordinal)) continue;
            try {
                var result = json.Deserialize<Dictionary<string, object>>(line);
                if (result != null && (JsonText(result, "op") == "p2catch" ||
                    JsonText(result, "op") == "p1catch")) {
                    int remainingMs;
                    if (Int32.TryParse(JsonText(result, "remainingMs"),
                        NumberStyles.Integer, CultureInfo.InvariantCulture,
                        out remainingMs)) {
                        if (JsonText(result, "op") == "p1catch")
                            ShowP1Catch(remainingMs, JsonText(result, "state"));
                        else ShowP2Catch(remainingMs, JsonText(result, "state"));
                    }
                    deadlineMs = Math.Min(hardDeadlineMs,
                        watch.ElapsedMilliseconds + 3500);
                    continue;
                }
                if (result != null && JsonText(result, "op") == "p1pulse" &&
                    op == "p1pulseaudit") {
                    ShowP1Pulse(JsonText(result, "index"));
                    deadlineMs = Math.Min(hardDeadlineMs,
                        watch.ElapsedMilliseconds + 3500);
                    continue;
                }
                if (result != null && JsonText(result, "op") == op) return result;
            } catch (ArgumentException) { }
              catch (InvalidOperationException) { }
        }
        throw new TimeoutException("No " + op + " response from " + port.PortName + ".");
    }

    private void ShowP2Catch(int remainingMs, string state)
    {
        if (closed || !IsHandleCreated) return;
        BeginInvoke((MethodInvoker)delegate {
            if (closed) return;
            int seconds = (Math.Max(0, remainingMs) + 999) / 1000;
            string message = state == "catch_identified" ?
                "CEM bootloader caught; verifying live identity." :
                state == "catch_timeout" ? "P2 cold-boot catch timed out." :
                "CATCHING BOOTLOADER · " + seconds +
                "s left — cycle the correct CEM +30 fuse now (ignition OFF).";
            summary.Text = message;
            activePacing.Text = "Cold-boot catch · " + seconds + "s";
            tumbler.SetP2("CEM-P2", "", "obd2", "CATCH " + seconds + "s",
                false, 0, 0, 0, 0, "");
            tumbler.SetPacingBadge("CATCH · " + seconds + "s");
            tumbler.SetTiming(null);
        });
    }

    private void ShowP1Pulse(string indexText)
    {
        if (closed || !IsHandleCreated) return;
        int index;
        if (!Int32.TryParse(indexText, NumberStyles.Integer,
            CultureInfo.InvariantCulture, out index)) return;
        BeginInvoke((MethodInvoker)delegate {
            if (!closed && p1DiagnosticBusy)
                summary.Text = "P1 timing audit: captured " +
                    (index + 1).ToString(CultureInfo.InvariantCulture) +
                    "/32 pulse records; checking frame association...";
        });
    }

    private void ShowP1Catch(int remainingMs, string state)
    {
        if (closed || !IsHandleCreated) return;
        BeginInvoke((MethodInvoker)delegate {
            if (closed) return;
            int seconds = (Math.Max(0, remainingMs) + 999) / 1000;
            summary.Text = state == "catch_identified" ?
                "P1 bootloader caught; verifying live identity." :
                state == "catch_timeout" ? "P1 cold-boot catch timed out." :
                "STREAMING FF 86 ON OBD2 · " + seconds +
                "s left — cycle CEM +30 fuse or battery negative (ignition OFF).";
            activePacing.Text = "Cold-boot catch · " + seconds + "s";
            tumbler.SetP1("", "obd2", "CATCH " + seconds + "s", false,
                0, 0, 0, 0, "");
            tumbler.SetPacingBadge("CATCH · " + seconds + "s");
            tumbler.SetTiming(null);
        });
    }

    private static string JsonText(Dictionary<string, object> row, string key)
    {
        object raw;
        return row != null && row.TryGetValue(key, out raw) && raw != null ?
            Convert.ToString(raw, CultureInfo.InvariantCulture) : "";
    }

    private static double Number(Dictionary<string, object> row, string key)
    {
        double value;
        return Double.TryParse(JsonText(row, key), NumberStyles.Float,
            CultureInfo.InvariantCulture, out value) ? value : 0;
    }

    private static bool Flag(Dictionary<string, object> row, string key)
    {
        object raw;
        return row != null && row.TryGetValue(key, out raw) && raw is bool && (bool)raw;
    }
}
