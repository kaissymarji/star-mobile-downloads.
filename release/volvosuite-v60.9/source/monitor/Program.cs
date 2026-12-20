// Volvo P2/P3 CEM Monitor — offline USB serial companion for the ESP32-S3 bench firmware.
// This GUI can explicitly stop, arm, resume, and select the FRAM checkpoint
// mode. It never formats storage or replays an uncertain key.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.IO.Ports;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using VolvoSuiteVisuals;

namespace VolvoP3Monitor
{
    internal static class SuiteModuleGate
    {
        private static readonly object Sync = new object();
        private static DateTime cachedUntil = DateTime.MinValue;

        internal static bool Authorize()
        {
            lock (Sync) return CheckNow();
        }

        // Polling status every two seconds must not issue a new remote auth
        // request each time. An active operation always calls Authorize().
        internal static bool AuthorizeCached()
        {
            lock (Sync)
            {
                if (DateTime.UtcNow < cachedUntil) return true;
                return CheckNow();
            }
        }

        private static bool CheckNow()
        {
            cachedUntil = DateTime.MinValue;
            string path = System.IO.Path.GetFullPath(System.IO.Path.Combine(
                AppDomain.CurrentDomain.BaseDirectory, "..", "VolvoSuite.exe"));
            if (!System.IO.File.Exists(path))
                path = System.IO.Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    @"VolvoSuite\core\VolvoSuite.exe");
            if (!System.IO.File.Exists(path)) { cachedUntil = DateTime.MinValue; return false; }
            try
            {
                using (var process = new System.Diagnostics.Process())
                {
                    process.StartInfo = new System.Diagnostics.ProcessStartInfo(path, "--authorize volvo_suite")
                    { UseShellExecute = false, CreateNoWindow = true };
                    if (!process.Start()) return false;
                    if (!process.WaitForExit(30000))
                    {
                        process.Kill();
                        process.WaitForExit();
                        return false;
                    }
                    if (process.ExitCode == 0)
                    {
                        cachedUntil = DateTime.UtcNow.AddMinutes(5);
                        return true;
                    }
                    cachedUntil = DateTime.MinValue;
                    return false;
                }
            }
            catch { cachedUntil = DateTime.MinValue; return false; }
        }
    }

    internal static class Program
    {
        [STAThread]
        private static void Main()
        {
            if (!SuiteModuleGate.Authorize())
            {
                MessageBox.Show("Sign in to Volvo Suite and activate paid access before opening this tool.",
                    "Volvo Suite access required", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new MonitorForm());
        }
    }

    internal sealed partial class MonitorForm : Form
    {
        private const long CandidateLimit = 16777216L;
        private const long P2ProfileTrialTotal = 1000L;
        private const long P2RankTrialTotal = 2205000L;
        private static readonly long[] P2RoundTrialCounts =
            { 100000L, 100000L, 125000L, 120000L, 120000L, 90000L, 80000L };
        private readonly object serialGate = new object();
        private readonly ModuleHistory history = new ModuleHistory(
            System.IO.Path.Combine(Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData), "VolvoSuite"));
        private static string P2ArchiveDataRoot {
            get { return System.IO.Path.Combine(Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData), "VolvoSuite"); }
        }
        private SerialPort port;
        private readonly System.Windows.Forms.Timer pollTimer = new System.Windows.Forms.Timer();
        private readonly System.Windows.Forms.Timer pinTimer = new System.Windows.Forms.Timer();
        private readonly System.Windows.Forms.Timer timingTimer = new System.Windows.Forms.Timer();
        private readonly System.Diagnostics.Stopwatch timingClock =
            System.Diagnostics.Stopwatch.StartNew();
        private TimingReadout timingSnapshot;
        private long timingSampleAt;
        private string p2TimingContext = "";
        private int pollBusy;
        private bool closing;

        private ComboBox portPicker;
        private Button refreshButton;
        private Button connectButton;
        private Button disconnectButton;
        private Button revealButton;
        private Button pinShortcutButton;
        private Button vaultButton;
        private Form vaultWindow;
        private PinTumblerControl vault;
        private Button copyPinButton;
        private Button verifySavedButton;
        private Button retryButton;
        private Button hideButton;
        private Button retestButton;
        private Button restoreRetestButton;
        private Button safeModeButton;
        private Button fastModeButton;
        private Button turboModeButton;
        private ComboBox p3PacingChoice;
        private Button p3PacingApplyButton;
        private Button stopButton;
        private Button resumeButton;
        private Button armButton;
        private Label connectionValue;
        private Label vinValue;
        private Label stateValue;
        private Label storageValue;
        private Label armedValue;
        private Label errorValue;
        private Label countValue;
        private Label percentValue;
        private Label rateValue;
        private Label etaValue;
        private Label verificationValue;
        private Label pinValue;
        private Label noteValue;
        private Label modeValue;
        private ProgressBar progress;
        private GroupBox p3CemGroup;
        private GroupBox p3SearchGroup;
        private GroupBox p3VerifyGroup;
        private GroupBox p2Group;
        private GroupBox autoGroup;
        private Label autoStateValue;
        private Label autoDetectedValue;
        private Label autoIdentityValue;
        private Label autoProfileValue;
        private Label autoCheckpointValue;
        private Label autoReasonValue;
        private Label autoNoteValue;
        private Button autoArmButton;
        private Button autoDisarmButton;
        private Label footerValue;
        private Label platformValue;
        private Label p2PartValue;
        private Label p2IntroValue;
        private Label p2StateValue;
        private Label p2BusValue;
        private Label p2TimingValue;
        private Label p2ErrorValue;
        private TextBox p2ModuleInput;
        private ComboBox p2ShuffleChoice;
        private TextBox p2ShuffleInput;
        private Label p2ShuffleConfirmedValue;
        private Label p2SearchStateValue;
        private Label p2SearchRateValue;
        private Label p2SearchResultValue;
        private Label p2ReportedPinValue;
        private ProgressBar p2SearchProgress;
        private Button p2StartButton;
        private Button p2ResumeButton;
        private Button p2SearchStopButton;
        private Button p2FreshButton;
        private Button p2RestoreButton;
        private Button p2RevealButton;
        private Button p2HideButton;
        private Button selectP3Button;
        private Button selectP2Button;
        private Button selectAutoButton;
        private Button disarmButton;
        private Button p2IdentifyButton;
        private Button p2TimingButton;
        private Button p2StopButton;
        private ComboBox p2ConnectionChoice;
        private Button p2ConnectionApplyButton;
        private Label p2ConnectionValue;
        private ComboBox p2RankProfileChoice;
        private Label p2RankProfileConfirmedValue;
        private ComboBox p2PacingChoice;
        private Button p2PacingApplyButton;
        private Label p2PacingBadgeValue;
        private Panel scrollHost;
        private Panel contentCanvas;
        private int minimumCanvasWidth;
        private int minimumCanvasHeight;
        private float layoutScale;
        private bool layoutBusy;
        private readonly Dictionary<Control, Rectangle> initialBounds = new Dictionary<Control, Rectangle>();
        private readonly Dictionary<Control, Size> initialClientSizes = new Dictionary<Control, Size>();

        private long previousNext = -1;
        private DateTime previousSampleUtc = DateTime.MinValue;
        private DateTime lastAdvanceUtc = DateTime.MinValue;
        private string previousVin = "";
        private double recentRate;
        private bool confirmedFound;
        private bool savedPinPresent;
        private string pinSourceVin = "";
        private string p3PendingPin = "";
        private string p3PendingPinVin = "";
        private string p3SavedLocallyVin = "";
        private bool p3RetestCapable;
        private bool retestActive;
        private long mainNext = -1;
        private bool verifySavedCapable;
        private bool verifySavedAllowed;
        private string savedVerificationResult = "";
        private string savedVerificationVin = "";
        private bool savedVerificationSuccess;
        private bool pendingConfirmation;
        private bool retryAllowed;
        private bool retryInFlight;
        private bool modeBusy;
        private bool modeSupported;
        private bool turboCapable;
        private bool modeChangeAllowed;
        private string requestedMode = "";
        private int checkpointWindow;
        private int replayMax;
        private long durableNext = -1;
        private long replayCount;
        private long p3Rate;
        private int batchFrames;
        private long p3TxFailed;
        private long p3RxMissed;
        private long p3RxOverrun;
        private string currentPlatform = "p3";
        private bool platformSupported;
        private bool platformSelected;
        private bool currentArmed;
        private bool p2Identified;
        private bool p2CanReady;
        private long p2Part;
        private string p2CemType = "";
        private string p2LastByteOrder = "";
        private int[] p2ActiveOrder;
        private int[] p2CheckpointOrder;
        private bool p2CheckpointOrderManual;
        private bool p2StorageReady;
        private bool p2SearchSupported;
        private bool p2SearchRunning;
        private bool p2Checkpoint;
        private bool p2HasPin;
        private string p2SearchState = "";
        private string p2SavedModule = "";
        private string p2CommandNotice = "";
        private bool migrationDisarmNeeded;
        private bool autoArmed;
        private bool autoStatusValid;
        private string p2ConnectionMode = "bench";
        private string p2ConfirmedRankProfile = "";
        private string p2CheckpointRankProfile = "";
        private string p2CheckpointConnMode = "";
        private bool p2ProfileSchemaConfirmed;
        private bool p2LegacyProfileConfirmed;
        private bool p2FreshProfileConfirmed;
        private string p2PacingRequested = "";
        private string p3PacingRequested = "";

        private readonly Color ink = Color.FromArgb(30, 49, 67);
        private readonly Color muted = Color.FromArgb(92, 106, 119);
        private readonly Color blue = Color.FromArgb(27, 102, 179);
        private readonly Color green = Color.FromArgb(25, 132, 79);
        private readonly Color amber = Color.FromArgb(176, 108, 13);
        private readonly Color red = Color.FromArgb(173, 43, 54);

        public MonitorForm()
        {
            Text = "Volvo P1/P2/P3 CEM Monitor";
            AutoScaleMode = AutoScaleMode.Dpi;
            AutoScaleDimensions = new SizeF(96f, 96f);
            ClientSize = new Size(930, 780);
            MinimumSize = new Size(450, 320);
            MaximizeBox = true;
            BackColor = Color.FromArgb(246, 249, 252);
            Font = new Font("Segoe UI", 10f);
            StartPosition = FormStartPosition.CenterScreen;
            BuildUi();
            Shown += delegate {
                minimumCanvasWidth = contentCanvas.Width;
                minimumCanvasHeight = contentCanvas.Height;
                layoutScale = minimumCanvasWidth / 930f;
                RememberLayout(contentCanvas);
                Rectangle workArea = Screen.FromControl(this).WorkingArea;
                if (Width > workArea.Width || Height > workArea.Height)
                    Size = new Size(Math.Min(Width, workArea.Width), Math.Min(Height, workArea.Height));
                LayoutCanvas();
            };
            scrollHost.Resize += delegate { LayoutCanvas(); };
            RefreshPorts();
            pollTimer.Interval = 2000;
            pollTimer.Tick += async delegate { await PollOnce(); };
            pinTimer.Interval = 30000;
            pinTimer.Tick += delegate { HidePin(); };
            timingTimer.Interval = 1000;
            timingTimer.Tick += delegate { RefreshTimingText(); };
            FormClosing += OnFormClosing;
            Deactivate += delegate { HidePin(); };
        }

        private void BuildUi()
        {
            scrollHost = new Panel();
            scrollHost.Dock = DockStyle.Fill;
            scrollHost.AutoScroll = true;
            Controls.Add(scrollHost);
            contentCanvas = new Panel();
            contentCanvas.SetBounds(0, 0, 930, 810);
            scrollHost.Controls.Add(contentCanvas);

            Label title = NewLabel(contentCanvas, "Volvo P1/P2/P3 CEM Monitor", 24, 15, 440, 40, 22f, FontStyle.Bold);
            title.ForeColor = ink;
            Label sub = NewLabel(contentCanvas, "Offline P1/P2/P3 progress and AUTO detection", 26, 52, 555, 24, 9.5f, FontStyle.Regular);
            sub.ForeColor = muted;

            pinShortcutButton = NewButton(contentCanvas, "Saved PIN", 470, 23, 112, 32);
            pinShortcutButton.Enabled = false;
            pinShortcutButton.Click += async delegate {
                await RevealPin();
                if (p3VerifyGroup.Visible) scrollHost.ScrollControlIntoView(p3VerifyGroup);
            };
            vaultButton = NewButton(contentCanvas, "Live vault", 470, 57, 112, 26);
            vaultButton.Click += delegate { ShowVault(); };

            platformValue = NewLabel(contentCanvas, "Platform: connect ESP", 610, 13, 285, 24, 9.5f, FontStyle.Bold);
            platformValue.ForeColor = muted;
            platformValue.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            selectAutoButton = NewButton(contentCanvas, "AUTO", 610, 43, 65, 30);
            selectP3Button = NewButton(contentCanvas, "P3", 679, 43, 50, 30);
            selectP2Button = NewButton(contentCanvas, "P2", 733, 43, 50, 30);
            selectP1Button = NewButton(contentCanvas, "P1", 787, 43, 50, 30);
            disarmButton = NewButton(contentCanvas, "Disarm", 841, 43, 53, 30);
            selectAutoButton.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            selectP3Button.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            selectP2Button.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            selectP1Button.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            disarmButton.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            selectAutoButton.Enabled = false;
            selectP3Button.Enabled = false;
            selectP2Button.Enabled = false;
            selectP1Button.Enabled = false;
            disarmButton.Enabled = false;
            selectAutoButton.Click += async delegate { await SelectPlatform("auto"); };
            selectP3Button.Click += async delegate { await SelectPlatform("p3"); };
            selectP2Button.Click += async delegate { await SelectPlatform("p2"); };
            selectP1Button.Click += async delegate { await SelectPlatform("p1"); };
            disarmButton.Click += async delegate { await RunSearchCommand("disarm"); };

            Label portCaption = NewLabel(contentCanvas, "ESP USB port", 26, 89, 120, 28, 10f, FontStyle.Bold);
            portCaption.ForeColor = ink;
            portPicker = new ComboBox();
            portPicker.DropDownStyle = ComboBoxStyle.DropDownList;
            portPicker.SetBounds(140, 86, 120, 30);
            contentCanvas.Controls.Add(portPicker);
            refreshButton = NewButton(contentCanvas, "Refresh", 270, 85, 88, 32);
            connectButton = NewButton(contentCanvas, "Connect", 367, 85, 100, 32);
            disconnectButton = NewButton(contentCanvas, "Disconnect", 477, 85, 115, 32);
            disconnectButton.Enabled = false;
            connectionValue = NewLabel(contentCanvas, "Disconnected", 610, 87, 292, 28, 10f, FontStyle.Bold);
            connectionValue.ForeColor = muted;
            connectionValue.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            refreshButton.Click += delegate { RefreshPorts(); };
            connectButton.Click += async delegate { await Connect(); };
            disconnectButton.Click += async delegate { await Disconnect("Disconnected. The ESP keeps running if it has power."); };

            GroupBox cem = p3CemGroup = NewGroup("P3 live CEM status", 20, 132, 890, 200);
            NewCaption(cem, "VIN", 18, 31); vinValue = NewValue(cem, 116, 30, 290);
            NewCaption(cem, "State", 18, 66); stateValue = NewValue(cem, 116, 65, 290);
            NewCaption(cem, "Storage", 18, 101); storageValue = NewValue(cem, 116, 100, 290);
            NewCaption(cem, "Armed", 445, 31); armedValue = NewValue(cem, 538, 30, 310);
            NewCaption(cem, "Last error", 445, 66); errorValue = NewValue(cem, 538, 65, 310);
            NewCaption(cem, "Mode", 445, 101); modeValue = NewValue(cem, 522, 100, 135);
            safeModeButton = NewButton(cem, "Safe", 660, 98, 58, 30);
            fastModeButton = NewButton(cem, "Fast", 722, 98, 58, 30);
            turboModeButton = NewButton(cem, "Turbo", 784, 98, 76, 30);
            safeModeButton.Enabled = false;
            fastModeButton.Enabled = false;
            turboModeButton.Enabled = false;
            turboModeButton.Visible = false;
            safeModeButton.Click += async delegate { await SetMode("safe"); };
            fastModeButton.Click += async delegate { await SetMode("fast"); };
            turboModeButton.Click += async delegate { await SetMode("turbo"); };
            stopButton = NewButton(cem, "Stop", 18, 145, 74, 32);
            resumeButton = NewButton(cem, "Resume", 100, 145, 90, 32);
            armButton = NewButton(cem, "Arm", 198, 145, 72, 32);
            stopButton.Enabled = false;
            resumeButton.Enabled = false;
            armButton.Enabled = false;
            stopButton.Click += async delegate { await RunSearchCommand("stop"); };
            resumeButton.Click += async delegate { await RunSearchCommand("resume"); };
            armButton.Click += async delegate { await RunSearchCommand("arm"); };
            noteValue = NewLabel(cem, "Auto/Lookahead and Standard Safe use the live selector below. Legacy Fast/Turbo buttons require Stop.", 285, 138, 580, 42, 9.3f, FontStyle.Regular);
            noteValue.ForeColor = muted;
            noteValue.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;

            GroupBox search = p3SearchGroup = NewGroup("P3 search progress", 20, 348, 890, 176);
            countValue = NewLabel(search, "— / 16,777,216 candidates", 18, 27, 625, 31, 15f, FontStyle.Bold);
            countValue.ForeColor = ink;
            percentValue = NewLabel(search, "—", 714, 29, 150, 30, 13f, FontStyle.Bold);
            percentValue.TextAlign = ContentAlignment.MiddleRight;
            percentValue.ForeColor = blue;
            percentValue.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            progress = new ProgressBar();
            progress.Minimum = 0;
            progress.Maximum = 10000;
            progress.Style = ProgressBarStyle.Continuous;
            progress.SetBounds(18, 67, 850, 25);
            progress.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            search.Controls.Add(progress);
            Label liveCaption = NewCaption(search, "Live rate / elapsed", 18, 101);
            liveCaption.Width = 154;
            rateValue = NewValue(search, 178, 100, 254);
            rateValue.Font = new Font(Font.FontFamily, 8.5f, FontStyle.Bold);
            NewCaption(search, "ETA to PIN (mid/max)", 446, 101);
            etaValue = NewValue(search, 625, 100, 240);
            etaValue.Font = new Font(Font.FontFamily, 8.5f, FontStyle.Bold);
            retestButton = NewButton(search, "Retest this CEM from zero", 18, 130, 231, 30);
            restoreRetestButton = NewButton(search, "Return to saved result", 258, 130, 214, 30);
            retestButton.Enabled = false;
            restoreRetestButton.Enabled = false;
            retestButton.Click += async delegate { await StartP3Retest(); };
            restoreRetestButton.Click += async delegate { await RestoreP3Retest(); };
            p3PacingChoice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            p3PacingChoice.SetBounds(500, 130, 220, 30);
            p3PacingChoice.Items.AddRange(new object[] {
                "Auto / Lookahead", "Standard Safe" });
            search.Controls.Add(p3PacingChoice);
            p3PacingApplyButton = NewButton(search, "Apply pacing", 730, 130, 125, 30);
            p3PacingApplyButton.Click += async delegate { await SetPacing("p3"); };

            GroupBox verify = p3VerifyGroup = NewGroup("P3 PIN confirmation", 20, 541, 890, 177);
            verificationValue = NewLabel(verify, "Waiting for a confirmed result from the CEM.", 18, 29, 850, 29, 11f, FontStyle.Bold);
            verificationValue.ForeColor = muted;
            verificationValue.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            Label pinCaption = NewCaption(verify, "Saved code", 18, 74);
            pinCaption.Width = 98;
            pinValue = NewLabel(verify, "••••••••••", 125, 66, 230, 42, 18f, FontStyle.Bold);
            pinValue.ForeColor = ink;
            pinValue.BackColor = Color.FromArgb(241, 247, 252);
            pinValue.BorderStyle = BorderStyle.FixedSingle;
            pinValue.TextAlign = ContentAlignment.MiddleCenter;
            revealButton = NewButton(verify, "Show saved PIN", 365, 68, 151, 38);
            hideButton = NewButton(verify, "Hide", 524, 68, 76, 38);
            copyPinButton = NewButton(verify, "Copy PIN", 608, 68, 111, 38);
            verifySavedButton = NewButton(verify, "Verify saved PIN", 727, 68, 137, 38);
            retryButton = NewButton(verify, "Retry pending", 18, 120, 145, 32);
            revealButton.Enabled = false;
            verifySavedButton.Enabled = false;
            retryButton.Enabled = false;
            hideButton.Enabled = false;
            copyPinButton.Enabled = false;
            revealButton.Click += async delegate { await RevealPin(); };
            verifySavedButton.Click += async delegate { await VerifySavedPin(); };
            retryButton.Click += async delegate { await RetryConfirmation(); };
            hideButton.Click += delegate { HidePin(); };
            copyPinButton.Click += delegate {
                if (pinValue.Text.Length == 10 && AllDigits(pinValue.Text))
                    Clipboard.SetText(pinValue.Text);
            };
            Label revealHint = NewLabel(verify, "Show a saved PIN without BOOT. It stays visible until Hide or this window loses focus.", 176, 122, 688, 26, 9f, FontStyle.Regular);
            revealHint.ForeColor = muted;
            revealHint.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;

            p2Group = NewGroup("P2 CEM tools · search", 20, 132, 890, 620);
            p2IntroValue = NewLabel(p2Group,
                "500 kbit/s P2 CEM tools. Confirm a recovered PIN against the same module.",
                18, 34, 850, 48, 10f, FontStyle.Regular);
            p2IntroValue.ForeColor = muted;
            NewCaption(p2Group, "Part number", 18, 99); p2PartValue = NewValue(p2Group, 165, 98, 285);
            NewCaption(p2Group, "Identity", 18, 136); p2StateValue = NewValue(p2Group, 165, 135, 285);
            NewCaption(p2Group, "CAN and FRAM", 18, 173); p2BusValue = NewValue(p2Group, 165, 172, 680);
            TabControl p2Tabs = new TabControl();
            p2Tabs.SetBounds(18, 211, 850, 390);
            p2Tabs.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            p2Group.Controls.Add(p2Tabs);
            TabPage diagnosticPage = new TabPage("Diagnostics");
            TabPage searchPage = new TabPage("Search");
            p2Tabs.TabPages.Add(diagnosticPage);
            p2Tabs.TabPages.Add(searchPage);
            p2IdentifyButton = NewButton(diagnosticPage, "Identify CEM", 14, 18, 160, 38);
            p2TimingButton = NewButton(diagnosticPage, "Measure 16 trials", 183, 18, 190, 38);
            p2StopButton = NewButton(diagnosticPage, "Stop / release CAN", 382, 18, 185, 38);
            p2IdentifyButton.Click += async delegate { await RunP2Diagnostic("p2identify"); };
            p2TimingButton.Click += async delegate { await RunP2Diagnostic("p2timing"); };
            p2StopButton.Click += async delegate { await RunP2Diagnostic("p2stop"); };
            NewCaption(diagnosticPage, "Connection", 14, 65);
            p2ConnectionChoice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            p2ConnectionChoice.SetBounds(127, 60, 430, 30);
            p2ConnectionChoice.Items.AddRange(new object[] {
                "Bench Mode (Direct CEM Harness)",
                "OBD2 Mode (In-Car · Ignition OFF Cold-Boot Catch — ESP32 Alone)" });
            p2ConnectionChoice.SelectedIndex = 0;
            diagnosticPage.Controls.Add(p2ConnectionChoice);
            p2ConnectionApplyButton = NewButton(diagnosticPage, "Apply mode", 568, 60, 130, 30);
            p2ConnectionApplyButton.Click += async delegate { await SetP2ConnectionMode(); };
            p2ConnectionValue = NewLabel(diagnosticPage, "Unconfirmed", 706,
                63, 136, 26, 8.5f, FontStyle.Regular);
            p2TimingValue = NewLabel(diagnosticPage,
                "No timing measurement yet. Identify the CEM, then measure.",
                14, 100, 810, 74, 12f, FontStyle.Regular);
            p2TimingValue.ForeColor = ink;
            p2ErrorValue = NewLabel(diagnosticPage, "", 14, 179, 810, 48, 10f, FontStyle.Regular);
            p2ErrorValue.ForeColor = red;
            Label p2Note = NewLabel(diagnosticPage,
                "A valid CAN reply and RXD capture prove the timing path works. A PIN result still needs live validation against the CEM.",
                14, 234, 810, 45, 9.5f, FontStyle.Regular);
            p2Note.ForeColor = muted;
            NewCaption(diagnosticPage, "Rank profile", 14, 298);
            p2RankProfileChoice = new ComboBox {
                DropDownStyle = ComboBoxStyle.DropDownList };
            p2RankProfileChoice.SetBounds(143, 294, 237, 30);
            p2RankProfileChoice.Items.AddRange(new object[] {
                "Standard (default)", "Robust (more samples)" });
            p2RankProfileChoice.SelectedIndex = 0;
            diagnosticPage.Controls.Add(p2RankProfileChoice);
            p2RankProfileConfirmedValue = NewLabel(diagnosticPage,
                "ESP profile: unconfirmed", 390, 297, 420, 28,
                9f, FontStyle.Bold);
            p2RankProfileConfirmedValue.ForeColor = amber;

            NewCaption(searchPage, "Module label", 14, 13);
            p2ModuleInput = new TextBox();
            p2ModuleInput.SetBounds(139, 11, 203, 27);
            p2ModuleInput.MaxLength = 17;
            p2ModuleInput.CharacterCasing = CharacterCasing.Upper;
            p2ModuleInput.TextChanged += delegate { RenderPlatform(); };
            searchPage.Controls.Add(p2ModuleInput);
            Label moduleHint = NewLabel(searchPage,
                "optional", 354, 14, 103, 25, 9f, FontStyle.Regular);
            moduleHint.ForeColor = muted;
            NewCaption(searchPage, "Pacing", 462, 14);
            p2PacingChoice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            p2PacingChoice.SetBounds(530, 10, 190, 29);
            p2PacingChoice.Items.AddRange(new object[] {
                "Auto (Recommended)", "Turbo", "Fast", "Safe" });
            p2PacingChoice.SelectedIndex = 0;
            searchPage.Controls.Add(p2PacingChoice);
            p2PacingApplyButton = NewButton(searchPage, "Apply", 730, 9, 91, 31);
            p2PacingApplyButton.Click += async delegate { await SetPacing("p2"); };
            p2PacingBadgeValue = NewLabel(searchPage, "Active pacing: waiting for ESP",
                675, 49, 150, 32, 8.5f, FontStyle.Bold);
            p2PacingBadgeValue.ForeColor = blue;
            p2StartButton = NewButton(searchPage, "Start", 14, 48, 100, 32);
            p2ResumeButton = NewButton(searchPage, "Resume", 122, 48, 100, 32);
            p2SearchStopButton = NewButton(searchPage, "Stop", 230, 48, 100, 32);
            p2FreshButton = NewButton(searchPage, "Start fresh", 338, 48, 115, 32);
            p2RevealButton = NewButton(searchPage, "Reveal result", 461, 48, 122, 32);
            p2HideButton = NewButton(searchPage, "Hide", 591, 48, 70, 32);
            p2StartButton.Click += async delegate { await RunP2SearchCommand("p2start"); };
            p2ResumeButton.Click += async delegate { await RunP2SearchCommand("p2resume"); };
            p2SearchStopButton.Click += async delegate { await RunP2Diagnostic("p2stop"); };
            p2FreshButton.Click += async delegate { await RunP2SearchCommand("p2start0"); };
            p2RevealButton.Click += async delegate { await RevealP2Result(); };
            p2HideButton.Click += delegate { HideP2Pin(); };
            p2SearchStateValue = NewLabel(searchPage, "Waiting for search status.",
                14, 91, 810, 43, 10.5f, FontStyle.Bold);
            p2SearchStateValue.ForeColor = ink;
            p2SearchProgress = new ProgressBar();
            p2SearchProgress.Minimum = 0;
            p2SearchProgress.Maximum = 10000;
            p2SearchProgress.SetBounds(14, 139, 810, 23);
            p2SearchProgress.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            searchPage.Controls.Add(p2SearchProgress);
            p2SearchRateValue = NewLabel(searchPage, "No search session yet.",
                14, 166, 810, 65, 9.5f, FontStyle.Regular);
            p2SearchRateValue.ForeColor = ink;
            p2SearchResultValue = NewLabel(searchPage,
                "Blank label starts a new session. Add a physical label for Resume if ID1 is unavailable.",
                14, 232, 810, 30, 9f, FontStyle.Regular);
            p2SearchResultValue.ForeColor = amber;
            p2ReportedPinValue = NewLabel(searchPage, "Reported code: hidden",
                14, 263, 810, 26, 11f, FontStyle.Bold);
            p2ReportedPinValue.ForeColor = ink;
            p2RestoreButton = NewButton(searchPage,
                "Restore archived checkpoint", 14, 293, 232, 27);
            p2RestoreButton.Click += async delegate { await RestoreP2Archive(); };
            NewCaption(searchPage, "PIN byte order", 14, 331);
            p2ShuffleChoice = new ComboBox {
                DropDownStyle = ComboBoxStyle.DropDownList };
            p2ShuffleChoice.SetBounds(143, 328, 230, 29);
            p2ShuffleChoice.Items.AddRange(new object[] {
                "Auto (ESP order)", "Custom (changes search order)" });
            p2ShuffleChoice.SelectedIndex = 0;
            p2ShuffleChoice.SelectedIndexChanged += delegate {
                p2ShuffleInput.Enabled = p2ShuffleChoice.SelectedIndex == 1 &&
                    !p2SearchRunning && !modeBusy;
            };
            searchPage.Controls.Add(p2ShuffleChoice);
            p2ShuffleInput = new TextBox { MaxLength = 24, Enabled = false };
            p2ShuffleInput.SetBounds(383, 329, 147, 27);
            searchPage.Controls.Add(p2ShuffleInput);
            p2ShuffleConfirmedValue = NewLabel(searchPage,
                "ESP order: unconfirmed", 540, 328, 284, 30,
                8.5f, FontStyle.Bold);
            p2ShuffleConfirmedValue.ForeColor = amber;
            p2Group.Visible = false;
            BuildP1Ui();

            autoGroup = NewGroup("AUTO detection · read only", 20, 132, 890, 554);
            Label autoIntro = NewLabel(autoGroup,
                "Detection only. A VIN or part number does not identify one physical CEM. Search starts only after a verified CEM marker and checkpoint binding are available.",
                18, 31, 850, 52, 10f, FontStyle.Regular);
            autoIntro.ForeColor = amber;
            NewCaption(autoGroup, "Detection state", 18, 101); autoStateValue = NewValue(autoGroup, 194, 100, 650);
            NewCaption(autoGroup, "Platform seen", 18, 140); autoDetectedValue = NewValue(autoGroup, 194, 139, 650);
            NewCaption(autoGroup, "CEM identity", 18, 179); autoIdentityValue = NewValue(autoGroup, 194, 178, 650);
            NewCaption(autoGroup, "Search profile", 18, 218); autoProfileValue = NewValue(autoGroup, 194, 217, 650);
            NewCaption(autoGroup, "Checkpoint", 18, 257); autoCheckpointValue = NewValue(autoGroup, 194, 256, 650);
            NewCaption(autoGroup, "Reason", 18, 296); autoReasonValue = NewValue(autoGroup, 194, 295, 650);
            autoArmButton = NewButton(autoGroup, "Arm read-only detection", 18, 352, 240, 38);
            autoDisarmButton = NewButton(autoGroup, "Disarm detection", 269, 352, 180, 38);
            autoArmButton.Enabled = false;
            autoDisarmButton.Enabled = false;
            autoArmButton.Click += async delegate { await RunAutoCommand("autoarm"); };
            autoDisarmButton.Click += async delegate { await RunAutoCommand("autodisarm"); };
            autoNoteValue = NewLabel(autoGroup,
                "AUTO search remains blocked without a verified CEM binding.",
                18, 414, 850, 86, 10f, FontStyle.Regular);
            autoNoteValue.ForeColor = muted;
            autoGroup.Visible = false;

            footerValue = NewLabel(contentCanvas,
                "Independent 5 V keeps searching. USB-only unplug pauses it; FRAM resumes unless a key exchange is uncertain.",
                26, 773, 870, 26, 8.8f, FontStyle.Regular);
            footerValue.ForeColor = muted;
            footerValue.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        }

        private void LayoutCanvas()
        {
            if (scrollHost == null || contentCanvas == null || layoutScale <= 0 || layoutBusy) return;
            layoutBusy = true;
            try
            {
                bool p3 = currentPlatform != "p1" && currentPlatform != "p2" && currentPlatform != "auto";
                int available = Math.Max(0, scrollHost.ClientSize.Width - SystemInformation.VerticalScrollBarWidth);
                int width = Math.Max(p3 ? S(450) : minimumCanvasWidth, available);
                if (contentCanvas.Width != width) contentCanvas.Width = width;
                if (p3 && width < S(910)) LayoutCompactP3();
                else
                {
                    if (contentCanvas.Height != minimumCanvasHeight) contentCanvas.Height = minimumCanvasHeight;
                    RestoreWideLayout(contentCanvas);
                    percentValue.TextAlign = ContentAlignment.MiddleRight;
                }
            }
            finally { layoutBusy = false; }
        }

        private int S(int value) { return (int)Math.Round(value * layoutScale); }

        private void RememberLayout(Control parent)
        {
            initialClientSizes[parent] = parent.ClientSize;
            foreach (Control child in parent.Controls)
            {
                initialBounds[child] = child.Bounds;
                RememberLayout(child);
            }
        }

        private void RestoreWideLayout(Control parent)
        {
            Size originalParent = initialClientSizes[parent];
            int extraWidth = parent.ClientSize.Width - originalParent.Width;
            int extraHeight = parent.ClientSize.Height - originalParent.Height;
            foreach (Control child in parent.Controls)
            {
                Rectangle bounds = initialBounds[child];
                bool left = (child.Anchor & AnchorStyles.Left) != 0;
                bool right = (child.Anchor & AnchorStyles.Right) != 0;
                bool top = (child.Anchor & AnchorStyles.Top) != 0;
                bool bottom = (child.Anchor & AnchorStyles.Bottom) != 0;
                if (left && right) bounds.Width += extraWidth;
                else if (right) bounds.X += extraWidth;
                if (top && bottom) bounds.Height += extraHeight;
                else if (bottom) bounds.Y += extraHeight;
                if (child.Bounds != bounds) child.Bounds = bounds;
                RestoreWideLayout(child);
            }
        }

        private static Control Caption(Control parent, string text)
        {
            foreach (Control control in parent.Controls)
                if (control is Label && control.Text == text) return control;
            throw new InvalidOperationException("Missing caption: " + text);
        }

        private void Place(Control control, int x, int y, int width, int height)
        {
            control.SetBounds(S(x), S(y), Math.Max(S(width), 1), Math.Max(S(height), 1));
        }

        private void LayoutCompactP3()
        {
            int canvasWidth = contentCanvas.Width;
            int groupWidth = canvasWidth - S(40);
            contentCanvas.Height = S(1355);
            Place(Caption(contentCanvas, "Volvo P1/P2/P3 CEM Monitor"), 20, 12, 410, 42);
            Caption(contentCanvas, "Volvo P1/P2/P3 CEM Monitor").Width = canvasWidth - S(40);
            Place(Caption(contentCanvas, "Offline P1/P2/P3 progress and AUTO detection"), 22, 54, 400, 24);
            Caption(contentCanvas, "Offline P1/P2/P3 progress and AUTO detection").Width = canvasWidth - S(44);
            Place(pinShortcutButton, 20, 85, 112, 32);
            platformValue.SetBounds(S(145), S(88), canvasWidth - S(165), S(28));
            Place(selectAutoButton, 20, 126, 65, 30);
            Place(selectP3Button, 91, 126, 50, 30);
            Place(selectP2Button, 147, 126, 50, 30);
            Place(selectP1Button, 203, 126, 50, 30);
            Place(disarmButton, 259, 126, 63, 30);
            Place(Caption(contentCanvas, "ESP USB port"), 20, 174, 100, 28);
            Place(portPicker, 125, 171, 98, 30);
            Place(refreshButton, 230, 170, 82, 32);
            Place(connectButton, 319, 170, 104, 32);
            Place(disconnectButton, 20, 211, 115, 32);
            connectionValue.SetBounds(S(145), S(213), canvasWidth - S(165), S(28));

            p3CemGroup.SetBounds(S(20), S(257), groupWidth, S(398));
            string[] cemCaptions = { "VIN", "State", "Storage", "Armed", "Last error", "Mode" };
            Label[] cemValues = { vinValue, stateValue, storageValue, armedValue, errorValue, modeValue };
            for (int i = 0; i < cemCaptions.Length; ++i)
            {
                int y = 30 + i * 34;
                Place(Caption(p3CemGroup, cemCaptions[i]), 18, y, 94, 28);
                cemValues[i].SetBounds(S(116), S(y), groupWidth - S(134), S(28));
            }
            Place(safeModeButton, 18, 236, 70, 30);
            Place(fastModeButton, 96, 236, 70, 30);
            Place(turboModeButton, 174, 236, 80, 30);
            Place(stopButton, 18, 274, 74, 32);
            Place(resumeButton, 100, 274, 90, 32);
            Place(armButton, 198, 274, 72, 32);
            noteValue.SetBounds(S(18), S(312), groupWidth - S(36), S(70));

            p3SearchGroup.SetBounds(S(20), S(669), groupWidth, S(305));
            countValue.SetBounds(S(18), S(28), groupWidth - S(36), S(35));
            percentValue.SetBounds(S(18), S(65), groupWidth - S(36), S(30));
            percentValue.TextAlign = ContentAlignment.MiddleLeft;
            progress.SetBounds(S(18), S(102), groupWidth - S(36), S(25));
            Place(Caption(p3SearchGroup, "Live rate / elapsed"), 18, 137, 175, 27);
            rateValue.SetBounds(S(200), S(137), groupWidth - S(218), S(28));
            Place(Caption(p3SearchGroup, "ETA to PIN (mid/max)"), 18, 169, 175, 27);
            etaValue.SetBounds(S(200), S(169), groupWidth - S(218), S(28));
            Place(retestButton, 18, 207, 231, 32);
            Place(restoreRetestButton, 18, 249, 214, 32);
            Place(p3PacingChoice, 260, 207, 135, 30);
            Place(p3PacingApplyButton, 260, 249, 135, 32);

            p3VerifyGroup.SetBounds(S(20), S(990), groupWidth, S(295));
            verificationValue.SetBounds(S(18), S(28), groupWidth - S(36), S(52));
            Place(Caption(p3VerifyGroup, "Saved code"), 18, 91, 98, 27);
            Place(pinValue, 125, 83, 230, 42);
            Place(revealButton, 18, 141, 151, 38);
            Place(hideButton, 177, 141, 76, 38);
            Place(copyPinButton, 261, 141, 111, 38);
            Place(verifySavedButton, 18, 189, 137, 38);
            Place(retryButton, 163, 189, 145, 38);
            Control hint = Caption(p3VerifyGroup,
                "Show a saved PIN without BOOT. It stays visible until Hide or this window loses focus.");
            hint.SetBounds(S(18), S(237), groupWidth - S(36), S(48));

            footerValue.SetBounds(S(20), S(1301), canvasWidth - S(40), S(42));
        }

        private GroupBox NewGroup(string text, int x, int y, int w, int h)
        {
            GroupBox box = new GroupBox();
            box.Text = text;
            box.SetBounds(x, y, w, h);
            box.ForeColor = ink;
            box.BackColor = Color.White;
            box.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            contentCanvas.Controls.Add(box);
            return box;
        }

        private Label NewCaption(Control parent, string text, int x, int y)
        {
            Label label = NewLabel(parent, text, x, y, 175, 27, 9.5f, FontStyle.Bold);
            label.ForeColor = muted;
            return label;
        }

        private Label NewValue(Control parent, int x, int y, int w)
        {
            Label label = NewLabel(parent, "—", x, y, w, 28, 10f, FontStyle.Regular);
            label.ForeColor = ink;
            return label;
        }

        private static Label NewLabel(Control parent, string text, int x, int y, int w, int h, float size, FontStyle style)
        {
            Label label = new Label();
            label.Text = text;
            label.SetBounds(x, y, w, h);
            label.Font = new Font("Segoe UI", size, style);
            label.TextAlign = ContentAlignment.MiddleLeft;
            parent.Controls.Add(label);
            return label;
        }

        private static Button NewButton(Control parent, string text, int x, int y, int w, int h)
        {
            Button button = new Button();
            button.Text = text;
            button.SetBounds(x, y, w, h);
            button.FlatStyle = FlatStyle.System;
            parent.Controls.Add(button);
            return button;
        }

        private void RefreshPorts()
        {
            string prior = portPicker.SelectedItem as string;
            string[] names = SerialPort.GetPortNames();
            Array.Sort(names, StringComparer.OrdinalIgnoreCase);
            portPicker.Items.Clear();
            foreach (string name in names) portPicker.Items.Add(name);
            if (prior != null && portPicker.Items.Contains(prior)) portPicker.SelectedItem = prior;
            else if (portPicker.Items.Contains("COM14")) portPicker.SelectedItem = "COM14";
            else if (portPicker.Items.Count > 0) portPicker.SelectedIndex = 0;
            if (portPicker.Items.Count == 0 && port == null)
                connectionValue.Text = "No COM ports found";
        }

        private async Task Connect()
        {
            if (port != null) return;
            if (!SuiteModuleGate.Authorize())
            {
                MessageBox.Show(this, "Volvo Suite access check failed; sign in while online.",
                    "Volvo Suite access required", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            string name = portPicker.SelectedItem as string;
            if (String.IsNullOrEmpty(name))
            {
                MessageBox.Show(this, "Choose the ESP USB COM port and click Connect.", "No port selected");
                return;
            }
            SerialPort next = null;
            try
            {
                next = new SerialPort(name, 115200, Parity.None, 8, StopBits.One);
                next.Handshake = Handshake.None;
                next.NewLine = "\n";
                next.Encoding = Encoding.UTF8;
                next.ReadTimeout = 800;
                next.WriteTimeout = 1500;
                next.DtrEnable = false;
                next.RtsEnable = false;
                next.Open();
                port = next;
                connectButton.Enabled = false;
                disconnectButton.Enabled = true;
                portPicker.Enabled = false;
                refreshButton.Enabled = false;
                connectionValue.Text = "Connected to " + name;
                connectionValue.ForeColor = green;
                pollTimer.Start();
                await PollOnce();
            }
            catch (Exception ex)
            {
                if (next != null && port == null) try { next.Dispose(); } catch { }
                connectionValue.Text = "Connect failed";
                connectionValue.ForeColor = red;
                MessageBox.Show(this, "Could not open " + name + ": " + ex.Message,
                    "Serial connection", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
        }

        private async Task Disconnect(string message)
        {
            pollTimer.Stop();
            timingTimer.Stop();
            timingSnapshot = null;
            if (vault != null) vault.SetDisconnected();
            SerialPort old = port;
            port = null;
            connectButton.Enabled = true;
            disconnectButton.Enabled = false;
            portPicker.Enabled = true;
            refreshButton.Enabled = true;
            revealButton.Enabled = false;
            pinShortcutButton.Enabled = false;
            copyPinButton.Enabled = false;
            verifySavedButton.Enabled = false;
            retryButton.Enabled = false;
            safeModeButton.Enabled = false;
            fastModeButton.Enabled = false;
            turboModeButton.Enabled = false;
            turboModeButton.Visible = false;
            stopButton.Enabled = false;
            resumeButton.Enabled = false;
            armButton.Enabled = false;
            retestButton.Enabled = false;
            restoreRetestButton.Enabled = false;
            selectAutoButton.Enabled = false;
            selectP3Button.Enabled = false;
            selectP2Button.Enabled = false;
            selectP1Button.Enabled = false;
            disarmButton.Enabled = false;
            autoArmButton.Enabled = false;
            autoDisarmButton.Enabled = false;
            p2IdentifyButton.Enabled = false;
            p2TimingButton.Enabled = false;
            p2StopButton.Enabled = false;
            p2StartButton.Enabled = false;
            p2ResumeButton.Enabled = false;
            p2SearchStopButton.Enabled = false;
            p2FreshButton.Enabled = false;
            p2RevealButton.Enabled = false;
            p2HideButton.Enabled = false;
            modeSupported = false;
            turboCapable = false;
            savedPinPresent = false;
            p3RetestCapable = false;
            retestActive = false;
            mainNext = -1;
            verifySavedCapable = false;
            verifySavedAllowed = false;
            savedVerificationResult = "";
            savedVerificationVin = "";
            modeChangeAllowed = false;
            requestedMode = "";
            checkpointWindow = replayMax = 0;
            durableNext = -1;
            replayCount = p3Rate = p3TxFailed = p3RxMissed = p3RxOverrun = 0;
            batchFrames = 0;
            platformSupported = false;
            platformSelected = false;
            currentArmed = false;
            p2Identified = false;
            p2CanReady = false;
            p2Part = 0;
            p2CemType = "";
            p2LastByteOrder = "";
            p2ActiveOrder = null;
            p2CheckpointOrder = null;
            p2CheckpointOrderManual = false;
            p2ConfirmedRankProfile = "";
            p2CheckpointRankProfile = "";
            p2CheckpointConnMode = "";
            p2ProfileSchemaConfirmed = false;
            p2LegacyProfileConfirmed = false;
            p2FreshProfileConfirmed = false;
            if (p2RankProfileChoice != null) p2RankProfileChoice.SelectedIndex = 0;
            if (p2RankProfileConfirmedValue != null)
                p2RankProfileConfirmedValue.Text = "ESP profile: unconfirmed";
            p2StorageReady = false;
            p2SearchSupported = false;
            p2SearchRunning = false;
            p2Checkpoint = false;
            p2HasPin = false;
            p2SearchState = "";
            p2SavedModule = "";
            p2CommandNotice = "";
            p2ModuleInput.Clear();
            ResetP1UiState();
            migrationDisarmNeeded = false;
            autoArmed = false;
            autoStatusValid = false;
            currentPlatform = "p3";
            RenderPlatform();
            modeValue.Text = "—";
            HidePin();
            connectionValue.Text = message;
            connectionValue.ForeColor = muted;
            if (old != null)
            {
                await Task.Run(delegate
                {
                    lock (serialGate)
                    {
                        try { old.Close(); } catch { }
                        try { old.Dispose(); } catch { }
                    }
                });
            }
        }

        private Dictionary<string, object> Query(string op)
        {
            return Query(op, null, null, false);
        }

        private Dictionary<string, object> Query(string op, string value)
        {
            return Query(op, value, null, false);
        }

        private Dictionary<string, object> QueryP2Search(string op, string module,
            bool sameCem, uint expectedPart, int[] manualShuffle,
            string rankProfile)
        {
            var command = new Dictionary<string, object> {
                {"op", op}, {"module", module}
            };
            if (sameCem) command.Add("confirm", true);
            if (op == "p2start0") command.Add("force", true);
            if (expectedPart != 0) command.Add("expectedPart", expectedPart);
            if (manualShuffle != null)
                command.Add("p2Shuffle", manualShuffle);
            if (op != "p2resume") command.Add("rankProfile", rankProfile);
            return QueryRaw(op, new JavaScriptSerializer().Serialize(command));
        }

        private Dictionary<string, object> QueryPacing(string op, string mode)
        {
            if ((op != "p1pacing" && op != "p2pacing" && op != "p3pacing") ||
                (mode != "auto" && mode != "turbo" && mode != "fast" && mode != "safe"))
                throw new ArgumentException("Invalid pacing command");
            return QueryRaw(op, "{\"op\":\"" + op + "\",\"mode\":\"" + mode + "\"}");
        }

        private Dictionary<string, object> Query(string op, string value,
            string module, bool sameCem)
        {
            return QueryRaw(op, BuildCommand(op, value, module, sameCem));
        }

        private Dictionary<string, object> QueryIndex(string op, int index)
        {
            return QueryRaw(op, BuildIndexCommand(op, index));
        }

        private static string BuildIndexCommand(string op, int index)
        {
            if ((op != "list" && op != "pin") || index < 0 || index >= 64)
                throw new ArgumentOutOfRangeException("index");
            return "{\"op\":\"" + op + "\",\"i\":" + index + "}";
        }

        private Dictionary<string, object> QueryRaw(string op, string command)
        {
            bool statusPoll = op == "status" || op == "p1status" ||
                op == "p1depthstatus" || op == "p1depthrankpage" ||
                op == "p2status";
            if (!(statusPoll ? SuiteModuleGate.AuthorizeCached() : SuiteModuleGate.Authorize()))
                throw new InvalidOperationException("Volvo Suite access check failed; reconnect while online");
            lock (serialGate)
            {
                SerialPort active = port;
                if (active == null || !active.IsOpen) throw new InvalidOperationException("ESP port disconnected");
                JavaScriptSerializer json = new JavaScriptSerializer();
                active.WriteLine(command);
                int timeoutSeconds = op == "p2start" || op == "p2start0" ||
                    op == "p2resume" || op == "p1start0" || op == "p1resume" ||
                    op == "p1depthstart" || op == "p1depthresume" ||
                    op == "p1depthbranchstart" ||
                    op == "p1depthbranchresume" ? 150 :
                    op == "p2identify" || op == "p1identify" ? 65 :
                    op.StartsWith("p1", StringComparison.Ordinal) ||
                    op.StartsWith("p2", StringComparison.Ordinal) ||
                    op == "platform" ? 25 :
                    op == "p3verify_saved" || op == "p3retest" ? 12 : 6;
                DateTime deadline = DateTime.UtcNow.AddSeconds(timeoutSeconds);
                DateTime hardDeadline = DateTime.UtcNow.AddSeconds(
                    Math.Max(timeoutSeconds, 45));
                while (DateTime.UtcNow < deadline)
                {
                    string line;
                    try { line = active.ReadLine(); }
                    catch (TimeoutException) { continue; }
                    Dictionary<string, object> reply;
                    try { reply = json.Deserialize<Dictionary<string, object>>(line); }
                    catch { continue; }
                    if (GetString(reply, "op") == "p2catch")
                    {
                        long remainingMs = Math.Max(0, GetLong(reply, "remainingMs"));
                        ReportP2Catch(remainingMs, GetString(reply, "state"));
                        DateTime extended = DateTime.UtcNow.AddSeconds(4);
                        deadline = extended < hardDeadline ? extended : hardDeadline;
                        continue;
                    }
                    if (GetString(reply, "op") == "p1catch")
                    {
                        long remainingMs = Math.Max(0, GetLong(reply, "remainingMs"));
                        ReportP1Catch(remainingMs, GetString(reply, "state"));
                        DateTime extended = DateTime.UtcNow.AddSeconds(4);
                        deadline = extended < hardDeadline ? extended : hardDeadline;
                        continue;
                    }
                    if (GetLong(reply, "proto") != 1 || GetString(reply, "op") != op) continue;
                    if ((op == "status" || op == "p1status") && !StatusReplyComplete(reply)) continue;
                    return reply;
                }
                throw new TimeoutException("No " + op + " reply from ESP within " +
                    timeoutSeconds + " seconds");
            }
        }

        private void ReportP2Catch(long remainingMs, string state)
        {
            if (closing || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (closing) return;
                long seconds = (remainingMs + 999) / 1000;
                string message = state == "catch_identified" ?
                    "CEM bootloader caught; verifying live identity." :
                    state == "catch_timeout" ? "P2 cold-boot catch timed out." :
                    "CATCHING BOOTLOADER · " + seconds +
                    "s left — cycle the correct CEM +30 fuse now. Ignition OFF.";
                p2TimingValue.Text = message;
                p2SearchStateValue.Text = message;
                p2PacingBadgeValue.Text = "CATCH · " + seconds + "s";
                if (vault != null)
                {
                    vault.SetP2(p2CemType, p2Part > 0 ? p2Part.ToString() : "",
                        "obd2", "CATCH " + seconds + "s", false, 0, 0, 0, 0, "");
                    vault.SetPacingBadge("CATCH · " + seconds + "s");
                    vault.SetTiming(null);
                }
            });
        }

        private static string BuildCommand(string op, string value,
            string module, bool sameCem)
        {
            Dictionary<string, object> command = new Dictionary<string, object>();
            command.Add("op", op);
            if (value != null) command.Add("value", value);
            if (module != null) command.Add("module", module);
            if (sameCem) command.Add("confirm", true);
            if (op == "p2start0") command.Add("force", true);
            if (op == "p3retest") command.Add("confirm", "same_vin");
            return new JavaScriptSerializer().Serialize(command);
        }

        private static bool StatusReplyComplete(Dictionary<string, object> reply)
        {
            if (reply == null || !reply.ContainsKey("state")) return false;
            string platform = GetString(reply, "platform").ToLowerInvariant();
            if (platform == "p1" || platform == "p2") return true;
            if (platform == "auto")
            {
                Dictionary<string, object> auto = GetObject(reply, "auto");
                return auto != null && auto.ContainsKey("state") &&
                    auto.ContainsKey("armed");
            }
            return reply.ContainsKey("storageReady") && reply.ContainsKey("next");
        }

        private async Task PollOnce()
        {
            if (port == null || modeBusy || Interlocked.Exchange(ref pollBusy, 1) != 0) return;
            string disconnectReason = null;
            try
            {
                string statusOp = currentPlatform == "p1" ? "p1status" :
                    currentPlatform == "p2" ? "p2status" : "status";
                Dictionary<string, object> reply = await Task.Run(delegate {
                    Dictionary<string, object> observed = Query(statusOp);
                    try { history.Observe(observed, GetString(observed, "platform")); }
                    catch (System.IO.IOException) { }
                    catch (UnauthorizedAccessException) { }
                    return observed;
                });
                Dictionary<string, object> depth = null;
                string rankArchiveError = null;
                uint depthSession;
                if (currentPlatform == "p1" &&
                    P1DepthConfirmation.Capable(reply) &&
                    UInt32.TryParse(GetString(reply, "depthSessionId"),
                        NumberStyles.None, CultureInfo.InvariantCulture,
                        out depthSession) && depthSession != 0) {
                    depth = await Task.Run(delegate {
                        var request = new Dictionary<string, object> {
                            {"op", "p1depthstatus"},
                            {"sessionId", depthSession}
                        };
                        var observed = QueryRaw("p1depthstatus",
                            new JavaScriptSerializer().Serialize(request));
                        try { history.Observe(observed, "p1"); }
                        catch (System.IO.IOException) { }
                        catch (UnauthorizedAccessException) { }
                        try {
                            if (!GetBool(observed, "branchMode"))
                                p1RankArchiver.Poll(observed,
                                delegate(uint session, int position, int page,
                                         uint runGeneration, uint runSeed) {
                                    var requestPage = new Dictionary<string, object> {
                                        {"op", "p1depthrankpage"},
                                        {"sessionId", session},
                                        {"position", position}, {"page", page}
                                    };
                                    if (runGeneration != 0) {
                                        requestPage.Add("rankRunGeneration",
                                            runGeneration);
                                        requestPage.Add("rankRunSeed", runSeed);
                                    }
                                    return QueryRaw("p1depthrankpage",
                                        new JavaScriptSerializer().Serialize(
                                            requestPage));
                                });
                        } catch (Exception error) {
                            rankArchiveError = error.Message;
                        }
                        return observed;
                    });
                }
                if (!closing && port != null) {
                    ApplyStatus(reply);
                    if (depth != null) ApplyP1DepthStatus(depth);
                    if (rankArchiveError != null) {
                        p1NoticeValue.Text +=
                            " · Rank archive: " + rankArchiveError;
                        p1NoticeValue.ForeColor = red;
                    } else if (p1RankArchiver.MissingPages > 0) {
                        p1NoticeValue.Text += " · " +
                            p1RankArchiver.MissingPages +
                            " rank evidence pages unavailable from ESP RAM";
                    }
                }
            }
            catch (Exception ex)
            {
                if (!closing && port != null) disconnectReason = "Disconnected: " + ex.Message;
            }
            finally { Interlocked.Exchange(ref pollBusy, 0); }
            if (disconnectReason != null) await Disconnect(disconnectReason);
        }

        private void RenderPlatform()
        {
            bool p2 = currentPlatform == "p2";
            bool p1 = currentPlatform == "p1";
            bool auto = currentPlatform == "auto";
            p3CemGroup.Visible = !p1 && !p2 && !auto;
            p3SearchGroup.Visible = !p1 && !p2 && !auto;
            p3VerifyGroup.Visible = !p1 && !p2 && !auto;
            pinShortcutButton.Visible = !p1 && !p2 && !auto;
            p2Group.Visible = p2;
            p1Group.Visible = p1;
            autoGroup.Visible = auto;
            string p2TypeLabel = ValidP2CemType(p2CemType) &&
                p2CemType != "CEM-P2" ? p2CemType : "CEM";
            platformValue.Text = !platformSupported ? "Platform: P3 firmware" :
                "Platform: " + (auto ? "AUTO detection" : p1 ? "P1 CEM" : p2 ? "P2 " + p2TypeLabel : "P3 CEM") +
                (platformSelected ? "" : " (select first)");
            p2Group.Text = "P2 " + p2TypeLabel + " tools · search";
            p2IntroValue.Text = (p2Part > 0 ?
                "Part " + p2Part.ToString() +
                    (p2CemType == "CEM-P2" ?
                        " identified; L/H variant not reported" :
                        ValidP2CemType(p2CemType) ?
                        " identified as " + p2CemType : "") +
                    " at 500 kbit/s. " : "500 kbit/s P2 CEM tools. ") +
                "CEM-H/L is a variant label; Custom order changes PIN search. Confirm a recovered PIN on the same module.";
            if (p2Part > 0 && p2LastByteOrder.Length > 0)
                p2IntroValue.Text += " ESP byte order " + p2LastByteOrder + ".";
            platformValue.ForeColor = platformSelected ? ink : amber;
            bool canSelect = port != null && platformSupported && !modeBusy &&
                !currentArmed && !autoArmed && !migrationDisarmNeeded &&
                !p1SearchRunning && !p2SearchRunning;
            selectAutoButton.Enabled = canSelect && !auto;
            selectP3Button.Enabled = canSelect && (p1 || p2 || auto || !platformSelected);
            selectP2Button.Enabled = canSelect && !p2;
            selectP1Button.Enabled = canSelect && !p1;
            disarmButton.Enabled = port != null && platformSupported && !modeBusy &&
                !p1 && !p2 && !auto && (currentArmed || migrationDisarmNeeded);
            RenderP1Controls();
            autoArmButton.Enabled = auto && port != null && !modeBusy &&
                autoStatusValid && !autoArmed;
            autoDisarmButton.Enabled = auto && port != null && !modeBusy &&
                autoStatusValid && autoArmed;
            p2IdentifyButton.Enabled = p2 && port != null && !modeBusy && !p2SearchRunning;
            p2TimingButton.Enabled = p2 && port != null && !modeBusy &&
                p2Identified && !p2SearchRunning;
            p2StopButton.Enabled = p2 && port != null && !modeBusy &&
                (p2CanReady || p2SearchRunning);
            p2ConnectionChoice.Enabled = p2 && port != null && !modeBusy && !p2SearchRunning;
            p2ConnectionApplyButton.Enabled = p2ConnectionChoice.Enabled &&
                p2ConnectionChoice.SelectedIndex >= 0 &&
                (p2ConnectionChoice.SelectedIndex == 1 ? "obd2" : "bench") !=
                    p2ConnectionMode;
            p2PacingChoice.Enabled = p2 && port != null && !modeBusy &&
                p2PacingRequested.Length > 0;
            p2PacingApplyButton.Enabled = p2PacingChoice.Enabled &&
                p2PacingChoice.SelectedIndex >= 0;
            p2ShuffleChoice.Enabled = p2 && port != null && !modeBusy &&
                !p2SearchRunning;
            p2ShuffleInput.Enabled = p2ShuffleChoice.Enabled &&
                p2ShuffleChoice.SelectedIndex == 1;
            p2RankProfileChoice.Enabled = p2 && port != null && !modeBusy &&
                !p2SearchRunning;
            p3PacingChoice.Enabled = !p1 && !p2 && !auto && port != null && !modeBusy &&
                p3PacingRequested.Length > 0;
            p3PacingApplyButton.Enabled = p3PacingChoice.Enabled &&
                p3PacingChoice.SelectedIndex >= 0;
            bool canSearch = p2 && port != null && !modeBusy &&
                p2SearchSupported && p2FreshProfileConfirmed &&
                p2ConfirmedRankProfile.Length > 0 &&
                p2StorageReady && p2Identified &&
                !p2SearchRunning && !p2HasPin &&
                CemModuleIdentity.CanStartFreshP2(p2ModuleInput.Text);
            p2StartButton.Enabled = canSearch && !p2Checkpoint;
            bool canRecover = p2 && port != null && !modeBusy &&
                p2SearchSupported && p2ConfirmedRankProfile.Length > 0 &&
                p2StorageReady && p2Checkpoint &&
                !p2SearchRunning && !p2HasPin && ValidP2Module(p2SavedModule) &&
                !CemModuleIdentity.IsGeneratedFallback(p2SavedModule) &&
                (p2ModuleInput.TextLength == 0 ||
                 p2ModuleInput.Text.Trim() == p2SavedModule);
            p2ResumeButton.Enabled = canRecover &&
                p2CheckpointConnMode == p2ConnectionMode &&
                p2CheckpointRankProfile.Length > 0 &&
                (p2SearchState == "resume_required" || p2SearchState == "error");
            p2FreshButton.Enabled = p2 && port != null && !modeBusy &&
                p2SearchSupported && p2FreshProfileConfirmed &&
                p2ConfirmedRankProfile.Length > 0 &&
                p2StorageReady && p2Identified &&
                !p2SearchRunning &&
                CemModuleIdentity.CanStartFreshP2(p2ModuleInput.Text);
            p2RestoreButton.Enabled = p2 && port != null && !modeBusy &&
                p2SearchSupported && p2StorageReady && !p2SearchRunning;
            p2SearchStopButton.Enabled = p2 && port != null && !modeBusy &&
                p2SearchRunning;
            p2RevealButton.Enabled = p2 && port != null && !modeBusy &&
                p2SearchSupported && p2HasPin && ValidP2Module(p2SavedModule);
            p2HideButton.Enabled = p2 && p2ReportedPinValue.Text != "Reported code: hidden";
            footerValue.Text = p1 ?
                "P1 Search starts fresh from zero on the live CEM. Stop / exit safely leaves programming mode." : auto ?
                "AUTO recognition is read-only. A VIN alone does not authorize a search or resume." : p2 ?
                p2SearchSupported ?
                    "An ESP-reported P2 result needs live confirmation; checkpoints are in FRAM." :
                    "This P2 firmware reports search blocked. Diagnostics remain available; P3 records stay in FRAM." :
                "Independent 5 V keeps P3 searching. USB-only unplug pauses it; FRAM resumes unless a key exchange is uncertain.";
            LayoutCanvas();
        }

        private void ApplyP2Status(Dictionary<string, object> data)
        {
            string reportedConnection = GetString(data, "connMode");
            if (reportedConnection == "bench" || reportedConnection == "obd2")
                p2ConnectionMode = reportedConnection;
            string reportedRankProfile = GetString(data, "rankProfile");
            p2ProfileSchemaConfirmed = P2ByteOrder.ConfirmedRankProfile(data,
                reportedRankProfile, p2ConnectionMode, true);
            p2LegacyProfileConfirmed = p2ProfileSchemaConfirmed &&
                P2ByteOrder.ConfirmedLegacyRankProfile(data,
                    reportedRankProfile, p2ConnectionMode);
            p2FreshProfileConfirmed = ConfirmFreshP2Profile(data,
                p2ConnectionMode);
            p2ConfirmedRankProfile = p2ProfileSchemaConfirmed ?
                reportedRankProfile : "";
            p2CheckpointConnMode = GetString(data, "checkpointConnMode");
            p2CheckpointRankProfile = GetBool(data, "checkpoint") &&
                p2ConfirmedRankProfile.Length > 0 ?
                p2ConfirmedRankProfile : "";
            p2RankProfileConfirmedValue.Text = p2ConfirmedRankProfile.Length > 0 ?
                "ESP profile: " + (p2LegacyProfileConfirmed ? "LEGACY " : "") +
                p2ConfirmedRankProfile.ToUpperInvariant() +
                (GetBool(data, "checkpoint") ?
                    " · saved " + p2CheckpointConnMode : "") :
                "ESP profile: unconfirmed";
            p2RankProfileConfirmedValue.ForeColor =
                p2ConfirmedRankProfile.Length > 0 ? green : amber;
            p2ConnectionValue.Text = reportedConnection == "bench" ||
                reportedConnection == "obd2" ?
                    p2ConnectionMode.ToUpperInvariant() + " · ESP" : "Unconfirmed";
            if (!p2ConnectionChoice.Focused)
                p2ConnectionChoice.SelectedIndex = p2ConnectionMode == "obd2" ? 1 : 0;
            p2PacingRequested = GetString(data, "pacingRequested").ToLowerInvariant();
            if (p2PacingRequested != "auto" && p2PacingRequested != "turbo" &&
                p2PacingRequested != "fast" && p2PacingRequested != "safe")
                p2PacingRequested = "";
            if (p2PacingRequested.Length > 0 && !p2PacingChoice.Focused)
                p2PacingChoice.SelectedIndex = p2PacingRequested == "turbo" ? 1 :
                    p2PacingRequested == "fast" ? 2 :
                    p2PacingRequested == "safe" ? 3 : 0;
            string activeP2Pacing = GetString(data, "p2Pacing").ToUpperInvariant();
            string pacingControl = GetString(data, "pacingControl");
            if (pacingControl != "auto" && pacingControl != "manual")
                pacingControl = p2PacingRequested == "auto" ? "auto" : "manual";
            string p2Badge = p2PacingRequested.Length > 0 && activeP2Pacing.Length > 0 ?
                pacingControl.ToUpperInvariant() + " · " + activeP2Pacing :
                "PACING UPDATE NEEDED";
            p2PacingBadgeValue.Text = p2Badge;
            if (data.ContainsKey("part")) {
                long incomingPart = GetLong(data, "part");
                if (p2Part > 0 && incomingPart > 0 &&
                    incomingPart != p2Part) {
                    p2ModuleInput.Clear();
                    p2ShuffleChoice.SelectedIndex = 0;
                    p2ShuffleInput.Clear();
                }
                p2Part = incomingPart;
            }
            if (data.ContainsKey("cemType")) p2CemType = GetString(data, "cemType");
            if (data.ContainsKey("identified")) p2Identified = GetBool(data, "identified");
            UpdateP2OrderEcho(data);
            if (data.ContainsKey("canReady")) p2CanReady = GetBool(data, "canReady");
            if (data.ContainsKey("storageReady")) p2StorageReady = GetBool(data, "storageReady");
            string search = GetString(data, "search");
            if (data.ContainsKey("search"))
                p2SearchSupported = search == "idle" || search == "running" ||
                    search == "verified";
            p2SearchState = GetString(data, "state");
            p2SearchRunning = p2SearchState == "searching" ||
                p2SearchState == "stopping" || p2SearchState == "catching_bootloader";
            if (data.ContainsKey("checkpoint")) p2Checkpoint = GetBool(data, "checkpoint");
            if (!p2Checkpoint || !P2ByteOrder.TryCheckpointEcho(data,
                    out p2CheckpointOrder, out p2CheckpointOrderManual)) {
                p2CheckpointOrder = null;
                p2CheckpointOrderManual = false;
            }
            if (data.ContainsKey("hasPin")) p2HasPin = GetBool(data, "hasPin");
            string savedModule = GetString(data, "moduleLabel");
            if (savedModule != p2SavedModule) HideP2Pin();
            p2SavedModule = savedModule;
            p2PartValue.Text = p2Part > 0 ? p2Part.ToString() : "Not identified";
            p2StateValue.Text = p2SearchState == "catching_bootloader" ?
                "Catching bootloader · ignition OFF" : p2HasPin ?
                FirmwareConfirmation.SavedResultLabel(data) : p2Identified ?
                "Verified in current session" : "Waiting for an identity read";
            string liveFingerprint = p2Identified ?
                CemModuleIdentity.FingerprintFromReply(data) : "";
            if (liveFingerprint.Length > 0)
                p2StateValue.Text += " · confirmed " + liveFingerprint +
                    " (not a serial)";
            p2StateValue.ForeColor = p2HasPin ?
                (FirmwareConfirmation.SearchBoundToLive(data) ? green : amber) :
                p2Identified ? green : amber;
            p2BusValue.Text = "CAN " + (p2CanReady ? "ready" : "idle") +
                "  ·  FRAM " + (p2StorageReady ? "ready" : "unavailable") +
                "  ·  Search " + (p2SearchSupported ? "available" : "blocked");
            string error = GetString(data, "error");
            p2ErrorValue.Text = error.Length > 0 ? "ESP: " + error : "";
            RenderP2SearchStatus(data);
            if (vault != null)
            {
                long rawPhase = GetLong(data, "phase");
                string phaseLabel = rawPhase == 0 ? "Profile" : rawPhase == 1 ? "Rank" :
                    rawPhase == 2 ? "Brute" : rawPhase == 3 ? "Verify" : "Idle";
                vault.SetP2(p2CemType, p2Part > 0 ? p2Part.ToString() : "",
                    p2ConnectionMode, p2SearchState == "catching_bootloader" ?
                        "Catching bootloader" : phaseLabel, p2SearchRunning,
                    Math.Max(0, GetLong(data, "rate")),
                    (int)Math.Max(0, GetLong(data, "lockedMask")),
                    (int)Math.Max(0, GetLong(data, "activeMask")),
                    (int)Math.Max(0, GetLong(data, "rankConf")),
                    GetString(data, "liveHex"));
                vault.SetPacingBadge(p2Badge);
                vault.SetTiming(P2Timing(data));
            }
            RenderPlatform();
        }

        private void RenderP2SearchStatus(Dictionary<string, object> data)
        {
            long phase = GetLong(data, "phase");
            string phaseName = phase == 0 ? "profile" : phase == 1 ? "rank" :
                phase == 2 ? "brute" : phase == 3 ? "verify" :
                phase == 4 ? "complete" : "unknown";
            long position = Math.Max(0, GetLong(data, "position"));
            long round = Math.Max(0, GetLong(data, "round"));
            long attempts = Math.Max(0, GetLong(data, "attempts"));
            long savedAttempts = Math.Max(0, GetLong(data, "savedAttempts"));
            long bruteIndex = Math.Max(0, GetLong(data, "bruteIndex"));
            long bruteTotal = Math.Max(0, GetLong(data, "bruteTotal"));
            string pacingText = P2PacingText(data);
            TimingReadout timing = P2Timing(data);
            string attemptsText = data.ContainsKey("savedAttempts") ?
                "Attempts live / saved: " + attempts.ToString("N0") + " / " +
                    savedAttempts.ToString("N0") :
                "Attempts: " + attempts.ToString("N0");
            p2SearchStateValue.Text = "State: " +
                (p2SearchState.Length == 0 ? "unknown" : p2SearchState) +
                "  ·  Phase: " + phaseName + "  ·  Round: " + round.ToString("N0") +
                "  ·  Position: " + position.ToString("N0") + "\n" +
                (CemModuleIdentity.IsGeneratedFallback(p2SavedModule) ?
                    "Session token: " :
                    CemModuleIdentity.IsFingerprintToken(p2SavedModule) ?
                        "Observed ID1: " : "Module: ") +
                (p2SavedModule.Length == 0 ? "none saved" : p2SavedModule) +
                (p2Checkpoint ? "  ·  FRAM checkpoint saved" : "");
            p2SearchStateValue.ForeColor = p2HasPin ? amber :
                p2SearchRunning ? blue : ink;
            string phaseProgress;
            if (phase == 2 && bruteTotal > 0)
            {
                double ratio = Math.Max(0, Math.Min(1, (double)bruteIndex / bruteTotal));
                p2SearchProgress.Value = (int)Math.Round(ratio * p2SearchProgress.Maximum);
                phaseProgress = "Brute phase: " + bruteIndex.ToString("N0") +
                    " / " + bruteTotal.ToString("N0") + " (" +
                    (ratio * 100).ToString("0.00") + "%).";
            }
            else
            {
                p2SearchProgress.Value = phase == 4 ? p2SearchProgress.Maximum : 0;
                if (phase == 1)
                {
                    long rankTotal = GetLong(data, "rankTotalSamples");
                    long rankRemaining = GetLong(data, "rankRemainingSamples");
                    if (rankTotal > 0 && rankRemaining >= 0 &&
                        rankRemaining <= rankTotal) {
                        long ranked = rankTotal - rankRemaining;
                        double ratio = (double)ranked / rankTotal;
                        p2SearchProgress.Value = (int)Math.Round(
                            ratio * p2SearchProgress.Maximum);
                        phaseProgress = "Rank samples (upper bound): " +
                            ranked.ToString("N0") + " / " +
                            rankTotal.ToString("N0") + " (" +
                            (ratio * 100.0).ToString("0.0") + "%).";
                    } else {
                        bool robust = p2ConfirmedRankProfile == "robust";
                        long estimatedTotal = P2RankTrialTotal *
                            (robust ? 2L : 1L);
                        long ranked = P2RankCompleted(position, round,
                            attempts, robust);
                        phaseProgress = "Ranking samples ~" + ranked.ToString("N0") +
                            " / " + estimatedTotal.ToString("N0") + " (" +
                            (100.0 * ranked / estimatedTotal).ToString("0.0") +
                            "%).";
                    }
                }
                else
                    phaseProgress = phase == 0 ? "Timing profile in progress." :
                        phase == 3 ? "Verifying a candidate." :
                        phase == 4 ?
                            (GetString(data, "result") == "exhausted" ?
                            "Selected ranked prefixes exhausted; no PIN was verified." :
                            "Search complete.") : "Brute bar starts later.";
            }
            if (pacingText.Length > 0)
                phaseProgress = phaseProgress.TrimEnd('.') + "  ·  " + pacingText;
            p2TimingContext = attemptsText + "  ·  " + phaseProgress;
            timingSnapshot = timing;
            timingSampleAt = timingClock.ElapsedMilliseconds;
            RefreshTimingText();
            string error = GetString(data, "error");
            if (error.Length > 0)
            {
                p2SearchResultValue.Text = "ESP error: " + error +
                    (p2Checkpoint && p2SearchState == "error" ?
                    ". Resume requires the saved module, connection mode and rank profile." : "") +
                    (GetBool(data, "autoResumeRequiresConfirmation") ?
                    " Automatic resume awaits same-CEM confirmation; use Resume." : "");
                p2SearchResultValue.ForeColor = red;
            }
            else if (p2CommandNotice.Length > 0)
            {
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
            }
            else if (p2HasPin)
            {
                p2SearchResultValue.Text =
                    FirmwareConfirmation.SavedResultLabel(data) +
                    " Reveal reads the saved result; it does not verify the connected CEM again.";
                p2SearchResultValue.ForeColor = amber;
            }
            else if (!p2ProfileSchemaConfirmed)
            {
                p2SearchResultValue.Text =
                    "ESP P2 rank-profile schema is unconfirmed. Update the ESP firmware before starting or resuming a search.";
                p2SearchResultValue.ForeColor = amber;
            }
            else if (p2SearchState == "complete")
            {
                p2SearchResultValue.Text =
                    "Selected ranked prefixes were exhausted without a verified PIN. Other byte prefixes remain possible.";
                p2SearchResultValue.ForeColor = amber;
            }
            else if (p2SearchState == "error")
            {
                p2SearchResultValue.Text = p2Checkpoint ?
                    "Search stopped on an error. Check the saved module, connection mode and rank profile before Resume, or Start fresh." +
                    (GetBool(data, "autoResumeRequiresConfirmation") ?
                    " Automatic resume waits for same-CEM confirmation; use Resume." : "") :
                    "Search stopped on an error. Inspect the CEM and connection before starting again.";
                p2SearchResultValue.ForeColor = red;
            }
            else if (p2Checkpoint && !p2SearchRunning &&
                p2CheckpointConnMode != "bench" &&
                p2CheckpointConnMode != "obd2")
            {
                p2SearchResultValue.Text =
                    "Legacy P2 checkpoint has no connection-mode binding. Archive it; Start fresh under the current profile.";
                p2SearchResultValue.ForeColor = amber;
            }
            else if (p2Checkpoint && !p2SearchRunning &&
                p2CheckpointConnMode != p2ConnectionMode)
            {
                p2SearchResultValue.Text =
                    "Saved P2 checkpoint used " + p2CheckpointConnMode.ToUpperInvariant() +
                    ". Select that connection mode before Resume.";
                p2SearchResultValue.ForeColor = amber;
            }
            else if (p2Checkpoint && !p2SearchRunning)
            {
                p2SearchResultValue.Text =
                    (GetBool(data, "autoResumeRequiresConfirmation") ?
                    "Automatic resume is waiting for same-CEM confirmation. Use Resume on the saved physical module label." :
                    "Checkpoint saved. Resume only on the same physical CEM with the saved module label.") +
                    (p2LegacyProfileConfirmed ?
                    " This saved search uses the earlier B2 ranking policy (schema 7)." : "");
                p2SearchResultValue.ForeColor = amber;
            }
            else
            {
                p2SearchResultValue.Text = p2SearchSupported ?
                    p2SearchRunning ?
                        "ETA assumes correct ranked bytes and a steady rate; a PIN may be absent. A result still needs live validation." :
                        "P2 search has no confirmed PIN result yet." :
                    "This firmware blocks P2 search; diagnostics remain available.";
                p2SearchResultValue.ForeColor = p2SearchSupported ? amber : muted;
            }
            if (p2ProfileSchemaConfirmed && !p2FreshProfileConfirmed &&
                !p2SearchRunning)
                p2SearchResultValue.Text +=
                    " Update ESP firmware before Start or Start fresh; the ESP has not confirmed schema 8 fresh-start support." +
                    (p2Checkpoint ? " Saved legacy Resume remains available on the same physical CEM." : "");
            if (!p2HasPin) HideP2Pin();
        }

        private void ApplyP2Result(Dictionary<string, object> data)
        {
            string op = GetString(data, "op");
            string error = GetString(data, "error");
            if (data.ContainsKey("part")) {
                long incomingPart = GetLong(data, "part");
                if (p2Part > 0 && incomingPart > 0 &&
                    incomingPart != p2Part) {
                    p2ModuleInput.Clear();
                    p2ShuffleChoice.SelectedIndex = 0;
                    p2ShuffleInput.Clear();
                }
                p2Part = incomingPart;
            }
            if (data.ContainsKey("cemType")) p2CemType = GetString(data, "cemType");
            if (data.ContainsKey("identified")) p2Identified = GetBool(data, "identified");
            string resultConnection = GetString(data, "connMode");
            if (resultConnection == "bench" || resultConnection == "obd2")
                p2ConnectionMode = resultConnection;
            UpdateP2OrderEcho(data);
            if (data.ContainsKey("rankProfile")) {
                string profile = GetString(data, "rankProfile");
                p2ProfileSchemaConfirmed =
                    P2ByteOrder.ConfirmedRankProfile(data,
                    profile, p2ConnectionMode, true);
                p2LegacyProfileConfirmed = p2ProfileSchemaConfirmed &&
                    P2ByteOrder.ConfirmedLegacyRankProfile(data,
                        profile, p2ConnectionMode);
                p2FreshProfileConfirmed = ConfirmFreshP2Profile(data,
                    p2ConnectionMode);
                p2ConfirmedRankProfile = p2ProfileSchemaConfirmed ? profile : "";
                p2RankProfileConfirmedValue.Text =
                    p2ConfirmedRankProfile.Length > 0 ?
                    "ESP profile: " +
                    (p2LegacyProfileConfirmed ? "LEGACY " : "") +
                    profile.ToUpperInvariant() :
                    "ESP profile: unconfirmed";
                p2RankProfileConfirmedValue.ForeColor =
                    p2ConfirmedRankProfile.Length > 0 ? green : amber;
            }
            p2PartValue.Text = p2Part > 0 ? p2Part.ToString() : "Not identified";
            p2StateValue.Text = p2Identified ? "Verified in current session" : "Not identified";
            string identifiedFingerprint = p2Identified ?
                CemModuleIdentity.FingerprintFromReply(data) : "";
            if (identifiedFingerprint.Length > 0)
                p2StateValue.Text += " · confirmed " + identifiedFingerprint +
                    " (not a serial)";
            p2StateValue.ForeColor = p2Identified ? green : amber;
            if (op == "p2timing")
            {
                long attempted = GetLong(data, "attempted");
                long paired = GetLong(data, "paired");
                long captured = GetLong(data, "captured");
                long valid = GetLong(data, "valid");
                if (attempted >= 0 && paired >= 0 && captured >= 0 && valid >= 0)
                {
                    p2TimingValue.Text = String.Format(
                        "Paired CAN replies: {0}/{1}     RXD captures: {2}/{1}     Valid: {3}/{1}\n" +
                        "Gap min / median / max: {4:0.0} / {5:0.0} / {6:0.0} µs     CAN bus errors: {7}",
                        paired, attempted, captured, valid,
                        GetLong(data, "minNs") / 1000.0,
                        GetLong(data, "medianNs") / 1000.0,
                        GetLong(data, "maxNs") / 1000.0,
                        GetLong(data, "busErrors"));
                }
            }
            else if (op == "p2identify" && p2Identified)
            {
                p2TimingValue.Text = "CEM identity verified. Measure 16 trials to check the timing signal.";
            }
            if (error.Length > 0)
            {
                p2ErrorValue.Text = "ESP: " + error;
                p2ErrorValue.ForeColor = red;
            }
            else
            {
                p2ErrorValue.Text = op == "p2timing" ?
                    "Timing path measured. A PIN has not been recovered or verified." : "";
                p2ErrorValue.ForeColor = muted;
            }
            RenderPlatform();
        }

        private void UpdateP2OrderEcho(Dictionary<string, object> data)
        {
            int[] echoed;
            string source = GetString(data, "shuffleSource");
            if (p2Part > 0 && P2ByteOrder.TryEcho(data, out echoed) &&
                (source == "manual" || source == "default")) {
                p2ActiveOrder = echoed;
                p2LastByteOrder = P2ByteOrder.Format(echoed);
                p2ShuffleConfirmedValue.Text = "ESP " + source + ": " +
                    p2LastByteOrder;
                p2ShuffleConfirmedValue.ForeColor = green;
            } else {
                p2ActiveOrder = null;
                p2LastByteOrder = "";
                p2ShuffleConfirmedValue.Text = "ESP order: unconfirmed";
                p2ShuffleConfirmedValue.ForeColor = amber;
            }
        }

        private void ApplyAutoStatus(Dictionary<string, object> data)
        {
            Dictionary<string, object> auto = GetObject(data, "auto");
            Dictionary<string, object> identity = GetObject(auto, "identity");
            Dictionary<string, object> profile = GetObject(auto, "profile");
            Dictionary<string, object> checkpoint = GetObject(auto, "checkpoint");
            autoStatusValid = auto != null && auto.ContainsKey("armed") &&
                auto.ContainsKey("state");
            autoArmed = GetBool(auto, "armed");
            string state = GetString(auto, "state");
            string detected = GetString(auto, "detectedPlatform");
            string display = GetString(identity, "display");
            string confidence = GetString(identity, "confidence");
            autoStateValue.Text = state.Length == 0 ? "No detection status" : state;
            autoStateValue.ForeColor = state == "storage_fault" ? red :
                state == "other_tool_busy" || state == "wait_identity" ? amber : ink;
            autoDetectedValue.Text = detected.Length == 0 ? "No platform confirmed" : detected;
            autoIdentityValue.Text = display.Length == 0 ? "None" : display +
                (confidence.Length == 0 ? "" : " · " + confidence);
            if (!GetBool(identity, "bindingVerified"))
                autoIdentityValue.Text += " · physical CEM unverified";
            autoProfileValue.Text = GetBool(profile, "searchValidated") ?
                "Validated for this module" : "Search profile unverified";
            string savedState = GetString(checkpoint, "state");
            autoCheckpointValue.Text = (savedState.Length == 0 ? "None" : savedState) +
                (GetBool(checkpoint, "resumeAllowed") ? " · resume allowed" :
                 " · resume blocked");
            string reason = GetString(auto, "reason");
            autoReasonValue.Text = reason.Length == 0 ? "No reason reported" : reason;
            autoNoteValue.Text = GetBool(auto, "autoStartAllowed") ?
                "The ESP reports that an enrolled CEM may start. Confirm its physical identity before relying on the checkpoint." :
                "AUTO search remains blocked. Detection alone cannot start a PIN search or resume a saved checkpoint.";
            HidePin();
        }

        private void ApplyStatus(Dictionary<string, object> data)
        {
            string reportedPlatform = GetString(data, "platform").ToLowerInvariant();
            if (reportedPlatform == "p1" || reportedPlatform == "p2" || reportedPlatform == "p3" ||
                reportedPlatform == "auto")
            {
                currentPlatform = reportedPlatform;
                platformSupported = data.ContainsKey("platformSelected") ||
                    reportedPlatform == "p1" || reportedPlatform == "p2";
                if (data.ContainsKey("platformSelected"))
                    platformSelected = GetBool(data, "platformSelected");
                else if (reportedPlatform == "p1" || reportedPlatform == "p2") platformSelected = true;
            }
            else
            {
                currentPlatform = "p3";
                platformSupported = false;
                platformSelected = false;
            }
            currentArmed = reportedPlatform == "auto" ? false : GetBool(data, "armed");
            migrationDisarmNeeded = GetString(data, "error") == "migration_rearm_required";
            if (currentPlatform == "auto")
            {
                p2SearchRunning = false;
                ApplyAutoStatus(data);
                RenderPlatform();
                return;
            }
            autoArmed = false;
            autoStatusValid = false;
            if (currentPlatform == "p1")
            {
                p2SearchRunning = false;
                ApplyP1Status(data);
                return;
            }
            if (currentPlatform == "p2")
            {
                ApplyP2Status(data);
                RenderPlatform();
                return;
            }
            p2SearchRunning = false;
            RenderPlatform();
            string vin = GetString(data, "vin");
            string state = GetString(data, "state");
            string liveConnection = GetString(data, "connMode");
            connectionValue.Text = port == null ? "Disconnected" :
                "Connected to " + port.PortName + " · " +
                (liveConnection == "bench" || liveConnection == "obd2" ?
                    liveConnection.ToUpperInvariant() + " (ESP)" :
                    "connection UNCONFIRMED");
            string error = GetString(data, "error");
            bool storage = GetBool(data, "storageReady");
            bool armed = GetBool(data, "armed");
            bool hasPin = GetBool(data, "hasPin");
            savedPinPresent = hasPin;
            p3RetestCapable = GetBool(data, "p3RetestCapable");
            retestActive = GetBool(data, "retestActive");
            mainNext = data.ContainsKey("mainNext") ? GetLong(data, "mainNext") : -1;
            verifySavedCapable = GetBool(data, "p3VerifySavedCapable");
            verifySavedAllowed = port != null && platformSelected && armed && storage &&
                hasPin && verifySavedCapable;
            if (!hasPin || vin != savedVerificationVin)
            {
                savedVerificationResult = "";
                savedVerificationVin = "";
            }
            long next = GetLong(data, "next");
            long inFlight = GetLong(data, "inFlight");

            vinValue.Text = vin.Length == 0 ? "Waiting for CEM" : vin;
            stateValue.Text = state.Length == 0 ? "Unknown" : state;
            stateValue.ForeColor = state == "found" ? green :
                state == "error" || state == "uncertain" ? red :
                state == "confirming" ? amber : ink;
            storageValue.Text = storage ? "Ready (FRAM)" : "Unavailable";
            storageValue.ForeColor = storage ? green : red;
            armedValue.Text = armed ? "Yes — autonomous search allowed" : "No";
            errorValue.Text = error.Length == 0 ? "None" : error;
            errorValue.ForeColor = error.Length == 0 ? muted : red;
            string effectiveMode = GetString(data, "mode").ToLowerInvariant();
            requestedMode = GetString(data, "modeRequested").ToLowerInvariant();
            p3PacingRequested = GetString(data, "p3PacingRequested").ToLowerInvariant();
            if (p3PacingRequested != "auto" && p3PacingRequested != "safe" &&
                p3PacingRequested != "manual")
                p3PacingRequested = "";
            if (p3PacingRequested.Length > 0 && !p3PacingChoice.Focused)
                p3PacingChoice.SelectedIndex = p3PacingRequested == "safe" ? 1 :
                    p3PacingRequested == "manual" ? -1 : 0;
            string p3Badge = p3PacingRequested.Length == 0 ? "PACING UPDATE NEEDED" :
                p3PacingRequested == "manual" ?
                    "MANUAL · " + effectiveMode.ToUpperInvariant() :
                p3PacingRequested == "auto" ?
                    "AUTO · " + (effectiveMode == "fast" ? "LOOKAHEAD" :
                        effectiveMode.ToUpperInvariant()) : "MANUAL · SAFE";
            if (vault != null) vault.SetPacingBadge(p3Badge);
            p3PacingChoice.Enabled = port != null && !modeBusy &&
                p3PacingRequested.Length > 0;
            p3PacingApplyButton.Enabled = p3PacingChoice.Enabled &&
                p3PacingChoice.SelectedIndex >= 0;
            turboCapable = GetBool(data, "turboCapable");
            checkpointWindow = (int)Math.Max(0, GetLong(data, "checkpointWindow"));
            replayMax = (int)Math.Max(0, GetLong(data, "replayMax"));
            durableNext = data.ContainsKey("durableNext") ? GetLong(data, "durableNext") : -1;
            replayCount = Math.Max(0, GetLong(data, "replayCount"));
            p3Rate = Math.Max(0, GetLong(data, "p3Rate"));
            if (vault != null)
                vault.SetP3(vin, GetString(data, "connMode"), state,
                    state == "searching" || state == "in_flight", p3Rate, next);
            batchFrames = (int)Math.Max(0, GetLong(data, "batchFrames"));
            p3TxFailed = Math.Max(0, GetLong(data, "p3TxFailed"));
            p3RxMissed = Math.Max(0, GetLong(data, "p3RxMissed"));
            p3RxOverrun = Math.Max(0, GetLong(data, "p3RxOverrun"));
            modeSupported = IsReportedMode(effectiveMode) && IsReportedMode(requestedMode);
            modeChangeAllowed = state == "stopped" && !hasPin && !retestActive;
            if (modeSupported)
            {
                string label = ModeLabel(effectiveMode);
                long i2cHz = GetLong(data, "i2cHz");
                if (i2cHz > 0) label += " · " + (i2cHz / 1000).ToString("N0") + " kHz";
                if (requestedMode != effectiveMode) label += " (fallback)";
                modeValue.Text = label;
                modeValue.ForeColor = requestedMode == effectiveMode ? ink : amber;
            }
            else
            {
                modeValue.Text = "Firmware update needed";
                modeValue.ForeColor = muted;
            }
            safeModeButton.Enabled = port != null && storage && modeSupported && modeChangeAllowed &&
                !modeBusy && requestedMode != "safe";
            fastModeButton.Enabled = port != null && storage && modeSupported && modeChangeAllowed &&
                !modeBusy && requestedMode != "fast";
            turboModeButton.Visible = turboCapable;
            turboModeButton.Enabled = port != null && storage && modeSupported && turboCapable &&
                modeChangeAllowed && !modeBusy && requestedMode != "turbo";
            stopButton.Enabled = port != null && storage && !modeBusy &&
                (state == "searching" || state == "in_flight");
            resumeButton.Enabled = port != null && storage && armed && !modeBusy && state == "stopped" &&
                (!hasPin || retestActive);
            armButton.Enabled = port != null && storage && !armed && !hasPin && !modeBusy &&
                (!platformSupported || platformSelected);
            retestButton.Enabled = port != null && storage && armed && hasPin &&
                p3RetestCapable && !retestActive && !modeBusy && vin.Length == 17;
            retestButton.Visible = p3RetestCapable;
            restoreRetestButton.Enabled = port != null && retestActive && !modeBusy;
            restoreRetestButton.Visible = p3RetestCapable && retestActive;
            confirmedFound = state == "found" && hasPin;
            pendingConfirmation = state == "confirming";
            retryAllowed = pendingConfirmation && armed && storage;

            if (state == "searching" || state == "in_flight")
            {
                if (next < 0) next = 0;
                if (next > CandidateLimit) next = CandidateLimit;
                DateTime now = DateTime.UtcNow;
                double seconds = (now - previousSampleUtc).TotalSeconds;
                if (vin == previousVin && previousNext >= 0 && next >= previousNext && seconds >= 0.8)
                {
                    double instant = (next - previousNext) / seconds;
                    if (instant > 0)
                    {
                        recentRate = recentRate <= 0 ? instant :
                            recentRate * 0.65 + instant * 0.35;
                        lastAdvanceUtc = now;
                    }
                }
                else if (vin != previousVin || next < previousNext)
                {
                    recentRate = 0;
                    lastAdvanceUtc = now;
                }
                if (lastAdvanceUtc == DateTime.MinValue) lastAdvanceUtc = now;
                bool stalled = (now - lastAdvanceUtc).TotalSeconds > 10;
                if (stalled) recentRate = 0;
                previousNext = next;
                previousSampleUtc = now;
                previousVin = vin;
                double percent = next * 100.0 / CandidateLimit;
                progress.Value = (int)Math.Max(0, Math.Min(10000, Math.Round(percent * 100)));
                countValue.Text = (retestActive ? "Retest " : "") +
                    next.ToString("N0") + " / 16,777,216 candidates";
                percentValue.Text = percent.ToString("0.000") + "%";
                double displayedRate = p3Rate > 0 ? p3Rate : recentRate;
                rateValue.Text = stalled ? "No advance for 10s" :
                    displayedRate > 0 ? (p3Rate > 0 ? "ESP " : "Recent ") +
                        displayedRate.ToString("N0") + "/s" +
                        (batchFrames > 0 ? " · CAN N=" + batchFrames : "") : "Measuring…";
                etaValue.Text = stalled ? "—" :
                    displayedRate > 0 ? FormatDuration((CandidateLimit - next) / displayedRate) : "Calculating…";
            }
            else if (confirmedFound)
            {
                progress.Value = progress.Maximum;
                countValue.Text = retestActive ? "Retest found the saved PIN" :
                    "Saved result confirmed during search";
                percentValue.Text = "Found";
                rateValue.Text = "Search complete";
                etaValue.Text = "—";
                recentRate = 0;
                previousNext = -1;
            }
            else
            {
                if (next >= 0 && next <= CandidateLimit)
                {
                    double percent = next * 100.0 / CandidateLimit;
                    progress.Value = (int)Math.Max(0, Math.Min(10000, Math.Round(percent * 100)));
                    countValue.Text = next.ToString("N0") + " / 16,777,216 candidates";
                    percentValue.Text = percent.ToString("0.000") + "%";
                }
                rateValue.Text = "Paused";
                etaValue.Text = "—";
                previousNext = -1;
                recentRate = 0;
            }

            if (confirmedFound)
            {
                verificationValue.Text = "Saved result was confirmed during search in a fresh CEM challenge-response session.";
                verificationValue.ForeColor = green;
            }
            else if (pendingConfirmation)
            {
                verificationValue.Text = "Candidate found; fresh-session confirmation is pending. Use Retry confirmation deliberately.";
                verificationValue.ForeColor = amber;
            }
            else if (state == "uncertain")
            {
                verificationValue.Text = "Uncertain key exchange at candidate " + inFlight.ToString("N0") + ". Review before any replay.";
                verificationValue.ForeColor = red;
            }
            else if (retestActive)
            {
                verificationValue.Text = "Same-CEM retest uses a separate checkpoint; the original saved PIN is retained.";
                verificationValue.ForeColor = blue;
            }
            else if (hasPin)
            {
                verificationValue.Text = "A saved PIN exists. Show it or run a separate same-CEM retest without replacing the original result.";
                verificationValue.ForeColor = amber;
            }
            else if (state == "in_flight")
            {
                verificationValue.Text = "Key exchange in progress at candidate " + inFlight.ToString("N0") + "; the checkpoint is saved.";
                verificationValue.ForeColor = amber;
            }
            else
            {
                verificationValue.Text = "Waiting for a confirmed result from the CEM.";
                verificationValue.ForeColor = muted;
            }
            if (savedVerificationResult.Length > 0)
            {
                verificationValue.Text = savedVerificationResult;
                verificationValue.ForeColor = savedVerificationSuccess ? green : red;
            }
            if (pinSourceVin.Length == 17 && pinValue.Text.Length == 10 && AllDigits(pinValue.Text))
            {
                verificationValue.Text = "Showing the saved PIN for VIN " + pinSourceVin + ".";
                verificationValue.ForeColor = green;
            }
            // A saved-record PIN works with ESP USB alone; the CEM may be off.
            revealButton.Enabled = port != null && !modeBusy;
            pinShortcutButton.Enabled = revealButton.Enabled;
            verifySavedButton.Enabled = verifySavedAllowed && !modeBusy;
            retryButton.Enabled = port != null && retryAllowed && !retryInFlight;
            noteValue.Text = retestActive ?
                "Retest active. Original saved checkpoint " + (mainNext >= 0 ?
                    mainNext.ToString("N0") : "—") + " and PIN remain available. Return to saved result when done." :
                hasPin && !confirmedFound ?
                "Saved PIN is available. Retest uses separate FRAM storage and keeps the original record." :
                !modeSupported ?
                "This firmware does not report search modes. Update the ESP before selecting a mode." :
                state == "searching" ?
                    effectiveMode == "turbo" ?
                        "Turbo: durable next " + (durableNext >= 0 ? durableNext.ToString("N0") : "—") +
                        ", live next " + next.ToString("N0") + ". Checkpoint every " +
                        (checkpointWindow > 0 ? checkpointWindow : 16) +
                        "; power loss may repeat up to " + (replayMax > 0 ? replayMax : 16) +
                        ". Known replays this boot: " + replayCount.ToString("N0") + "." :
                    effectiveMode == "fast" ?
                        "Fast is active. Power loss may repeat one candidate. " +
                        (p3PacingRequested.Length > 0 ?
                            "Use the live Auto/Safe selector below." : "Stop before changing modes.") :
                        "Safe is active. Every rejection is saved. " +
                        (p3PacingRequested.Length > 0 ?
                            "Use the live Auto/Safe selector below." : "Stop before changing modes.") :
                state == "uncertain" ?
                "Search paused after an ambiguous key exchange. Follow the firmware recovery status." :
                state == "stopped" ?
                    effectiveMode == "turbo" ?
                        "Turbo paused: durable next " + (durableNext >= 0 ? durableNext.ToString("N0") : "—") +
                        ", live next " + next.ToString("N0") + ". Checkpoint every " +
                        (checkpointWindow > 0 ? checkpointWindow : 16) +
                        "; a power cut may repeat up to " + (replayMax > 0 ? replayMax : 16) +
                        ". Known replays this boot: " + replayCount.ToString("N0") + "." :
                        "Choose a supported mode, then Resume. Turbo may replay up to 16 attempts after power loss." :
                    "Last status: " + DateTime.Now.ToString("h:mm:ss tt");
            if ((p3TxFailed + p3RxMissed + p3RxOverrun) > 0)
                noteValue.Text += " CAN errors: TX " + p3TxFailed +
                    ", missed RX " + p3RxMissed + ", overrun " + p3RxOverrun + ".";
            double rateForTiming = p3Rate > 0 ? p3Rate : recentRate;
            if ((state == "searching" || state == "in_flight") &&
                lastAdvanceUtc != DateTime.MinValue &&
                (DateTime.UtcNow - lastAdvanceUtc).TotalSeconds > 10)
                rateForTiming = 0;
            timingSnapshot = P3Timing(data, rateForTiming);
            timingSampleAt = timingClock.ElapsedMilliseconds;
            RefreshTimingText();
            if (vault != null) vault.SetTiming(timingSnapshot);
        }

        private async Task SelectPlatform(string desired)
        {
            if (port == null || modeBusy || !platformSupported || currentArmed ||
                autoArmed || p1SearchRunning || p2SearchRunning || migrationDisarmNeeded ||
                (desired != "p1" && desired != "p2" && desired != "p3" && desired != "auto") ||
                (desired == currentPlatform && platformSelected)) return;
            modeBusy = true;
            RenderPlatform();
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate
                {
                    return Query("platform", desired);
                });
                string error = GetString(reply, "error");
                if (GetString(reply, "platform") != desired || error.Length > 0 ||
                    !GetBool(reply, "platformSelected"))
                {
                    MessageBox.Show(this,
                        error.Length == 0 ? "The ESP did not confirm the platform change." : error,
                        "Platform", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else
                {
                    HidePin();
                    p2TimingValue.Text = "No timing measurement yet. Identify the CEM, then measure.";
                    p2ErrorValue.Text = "";
                    p2ModuleInput.Clear();
                    p2SavedModule = "";
                    p2CommandNotice = "";
                    ResetP1UiState();
                    ApplyStatus(reply);
                }
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Platform", MessageBoxButtons.OK,
                    MessageBoxIcon.Warning);
            }
            finally
            {
                modeBusy = false;
                RenderPlatform();
            }
            await PollOnce();
        }

        private async Task RunAutoCommand(string op)
        {
            if (port == null || modeBusy || currentPlatform != "auto" ||
                (op != "autoarm" && op != "autodisarm")) return;
            modeBusy = true;
            RenderPlatform();
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query(op); });
                string error = GetString(reply, "error");
                if (error.Length > 0 || GetString(reply, "platform") != "auto" ||
                    !reply.ContainsKey("auto"))
                    MessageBox.Show(this,
                        error.Length == 0 ? "The ESP did not confirm AUTO mode." : error,
                        "AUTO detection", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "AUTO detection",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally
            {
                modeBusy = false;
                RenderPlatform();
            }
            await PollOnce();
        }

        private async Task RunP2Diagnostic(string op)
        {
            if (port == null || modeBusy || currentPlatform != "p2" ||
                (op != "p2identify" && op != "p2timing" && op != "p2stop") ||
                (op == "p2timing" && !p2Identified)) return;
            modeBusy = true;
            RenderPlatform();
            p2ErrorValue.Text = "Running " + op + "…";
            p2ErrorValue.ForeColor = muted;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query(op); });
                if (op == "p2stop" && reply.ContainsKey("state")) ApplyStatus(reply);
                else ApplyP2Result(reply);
                if (op == "p2stop" && !reply.ContainsKey("state"))
                {
                    p2CommandNotice = "ESP error: " + GetString(reply, "error");
                    p2SearchResultValue.Text = p2CommandNotice;
                    p2SearchResultValue.ForeColor = red;
                }
                else if (op == "p2stop") p2CommandNotice = "";
            }
            catch (Exception ex)
            {
                p2ErrorValue.Text = "P2 check: " + ex.Message;
                p2ErrorValue.ForeColor = red;
            }
            finally
            {
                modeBusy = false;
                RenderPlatform();
            }
            await PollOnce();
        }

        private async Task SetP2ConnectionMode()
        {
            if (port == null || modeBusy || currentPlatform != "p2" ||
                p2SearchRunning || p2ConnectionChoice.SelectedIndex < 0) return;
            string desired = p2ConnectionChoice.SelectedIndex == 1 ? "obd2" : "bench";
            if (desired == p2ConnectionMode) return;
            if (desired == "obd2" && MessageBox.Show(this,
                "P2 OBD2 ALL KEYS LOST · ESP32-S3 ALONE\n\n" +
                "1. Lower a window, latch all doors, and keep ignition OFF.\n" +
                "2. Use a 13.2–13.6 V battery maintainer.\n" +
                "3. Connect ESP HS-CAN to standard OBD pins 6 and 14 at 500 kbps.\n" +
                "4. After Start/Identify, cycle the correct CEM +30 fuse within the 30-second catch. A battery negative cycle only works if it truly removes CEM +30 power.\n\n" +
                "Select this connection mode?",
                "P2 OBD2 AKL preflight", MessageBoxButtons.YesNo,
                MessageBoxIcon.Information) != DialogResult.Yes) return;
            modeBusy = true;
            p2ConnectionValue.Text = "Applying…";
            RenderPlatform();
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return Query("connmode", desired);
                });
                string error = GetString(reply, "error");
                if (!FirmwareConfirmation.IsConnectionAck(reply, "p2", desired)) {
                    p2ConnectionValue.Text = "Unconfirmed";
                    MessageBox.Show(this, error.Length > 0 ? error :
                        "The ESP did not confirm the connection mode.",
                        "P2 connection", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                p2ConnectionValue.Text = "Unconfirmed";
                MessageBox.Show(this, ex.Message, "P2 connection",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task SetPacing(string platform)
        {
            if (port == null || modeBusy || currentPlatform != platform) return;
            string mode;
            string op;
            if (platform == "p1")
            {
                if (p1PacingChoice.SelectedIndex < 0 || p1PacingRequested.Length == 0) return;
                mode = new string[] { "auto", "turbo", "fast", "safe" }[p1PacingChoice.SelectedIndex];
                op = "p1pacing";
            }
            else if (platform == "p2")
            {
                if (p2PacingChoice.SelectedIndex < 0 || p2PacingRequested.Length == 0) return;
                mode = new string[] { "auto", "turbo", "fast", "safe" }[p2PacingChoice.SelectedIndex];
                op = "p2pacing";
            }
            else
            {
                if (p3PacingChoice.SelectedIndex < 0 || p3PacingRequested.Length == 0) return;
                mode = p3PacingChoice.SelectedIndex == 0 ? "auto" : "safe";
                op = "p3pacing";
            }
            modeBusy = true;
            if (platform == "p1") p1PacingValue.Text = "PACING · awaiting ESP";
            else if (platform == "p2") p2PacingBadgeValue.Text = "PACING · awaiting ESP";
            else modeValue.Text = "PACING · awaiting ESP";
            RenderPlatform();
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return QueryPacing(op, mode);
                });
                string error = GetString(reply, "error");
                if (!FirmwareConfirmation.IsPacingAck(reply, platform, mode)) {
                    if (platform == "p1") p1PacingValue.Text = "PACING UNCONFIRMED";
                    else if (platform == "p2") p2PacingBadgeValue.Text = "PACING UNCONFIRMED";
                    else modeValue.Text = "PACING UNCONFIRMED";
                    MessageBox.Show(this, error.Length > 0 ? error :
                        "The ESP did not confirm pacing.",
                        "Search pacing", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                if (platform == "p1") p1PacingValue.Text = "PACING UNCONFIRMED";
                else if (platform == "p2") p2PacingBadgeValue.Text = "PACING UNCONFIRMED";
                else modeValue.Text = "PACING UNCONFIRMED";
                MessageBox.Show(this, ex.Message, "Search pacing",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task RunP2SearchCommand(string op)
        {
            if (port == null || modeBusy || currentPlatform != "p2" ||
                !p2SearchSupported || p2ConfirmedRankProfile.Length == 0 ||
                !p2StorageReady ||
                (op == "p2start" && !p2Identified) ||
                p2SearchRunning || (p2HasPin && op != "p2start0") ||
                (op != "p2start" && op != "p2resume" && op != "p2start0")) return;
            if (op != "p2resume" && !p2FreshProfileConfirmed) {
                p2CommandNotice =
                    "ESP has not confirmed schema 8 fresh-start support. Update the ESP firmware before Start or Start fresh; saved legacy Resume remains available.";
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = amber;
                return;
            }
            string enteredModule = p2ModuleInput.Text.Trim();
            bool automaticSession = op != "p2resume" &&
                enteredModule.Length == 0;
            string module = op == "p2resume" ?
                (enteredModule.Length == 0 ? p2SavedModule : enteredModule) :
                CemModuleIdentity.CanStartFreshP2(enteredModule) ?
                    CemModuleIdentity.FreshP2RequestLabel(enteredModule) : "";
            if (!ValidP2Module(module))
            {
                p2CommandNotice =
                    "Enter a valid 17-character physical-module label, leave it blank for a fresh session, or use the saved ID1 for Resume. ID1, SN1 and automatic session tokens cannot be entered as physical labels.";
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
                return;
            }
            if ((op == "p2start" && p2Checkpoint) ||
                (op == "p2resume" && !p2Checkpoint)) return;
            if (op == "p2resume" && p2Checkpoint && module != p2SavedModule)
            {
                p2CommandNotice = "Label does not match the saved checkpoint: " +
                    p2SavedModule;
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
                return;
            }
            if (op == "p2resume" &&
                CemModuleIdentity.IsGeneratedFallback(module)) {
                p2CommandNotice = "This checkpoint has an automatic session label. Start fresh with a physical-module label to enable future Resume.";
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
                return;
            }
            string rankProfile = op == "p2resume" ?
                p2CheckpointRankProfile :
                p2RankProfileChoice.SelectedIndex == 1 ? "robust" : "standard";
            if (op == "p2resume" &&
                (rankProfile.Length == 0 ||
                 p2CheckpointConnMode != p2ConnectionMode)) {
                p2SearchResultValue.Text =
                    "Saved P2 rank profile or connection mode is unconfirmed. Archive this checkpoint or select its original mode.";
                p2SearchResultValue.ForeColor = red;
                return;
            }
            int[] selectedOrder = null;
            bool selectedManual = false;
            if (op == "p2resume") {
                selectedOrder = p2CheckpointOrder;
                selectedManual = p2CheckpointOrderManual;
                if (selectedOrder == null) {
                    p2SearchResultValue.Text =
                        "Saved P2 byte order is unconfirmed. Update the ESP and refresh status before resuming.";
                    p2SearchResultValue.ForeColor = red;
                    return;
                }
            } else if (p2ShuffleChoice.SelectedIndex == 1) {
                if (!P2ByteOrder.TryParse(p2ShuffleInput.Text,
                        out selectedOrder)) {
                    p2SearchResultValue.Text =
                        "Enter six different wire slots 0–5, separated by commas (for example 2,4,5,0,3,1).";
                    p2SearchResultValue.ForeColor = red;
                    return;
                }
                selectedManual = true;
            } else if (op == "p2start") {
                selectedOrder = p2ActiveOrder;
                if (selectedOrder == null) {
                    p2SearchResultValue.Text =
                        "ESP byte order is unconfirmed. Identify this CEM with updated firmware before starting.";
                    p2SearchResultValue.ForeColor = red;
                    return;
                }
            }
            uint expectedPart = op == "p2start0" ? 0 :
                p2Part > 0 && p2Part <= UInt32.MaxValue ?
                (uint)p2Part : 0;
            string prompt = op == "p2resume" ?
                "Resume the saved search only on the SAME physical CEM? The label must be " + module + "." :
                op == "p2start0" ?
                "Archive the saved P2 checkpoint (if any), then start a fresh search for " + module + "?" :
                automaticSession ?
                "Start a P2 search on the identified CEM with session token " + module + "?" :
                "Start a P2 search on the identified CEM labeled " + module + "? The result has not yet been independently live validated.";
            if (automaticSession)
                prompt += "\n\n" + module +
                    " is an automatic session token, not a physical-module label. If the ESP cannot confirm ID1, this session cannot be resumed after a stop. Enter your own physical label before Start if Resume is needed.";
            prompt += "\n\nByte order: " + (op == "p2resume" ?
                "saved " + P2ByteOrder.Format(selectedOrder) :
                selectedManual ? "custom " +
                    P2ByteOrder.Format(selectedOrder) :
                selectedOrder == null ? "ESP default, confirmed on Start" :
                    "ESP Identify " + P2ByteOrder.Format(selectedOrder));
            prompt += "\nRank profile: " + rankProfile +
                " · Connection: " + p2ConnectionMode;
            if (p2ConnectionMode == "obd2")
                prompt += "\n\nOBD2 AKL: Keep the window down, doors latched, ignition OFF, and a 13.2–13.6 V maintainer connected. If the 30-second catch appears, cycle the correct CEM +30 fuse. A battery negative cycle must actually remove CEM +30 power.";
            if (op == "p2start0" && p2HasPin)
                prompt += "\n\nThe saved verified PIN archive requires pressing ESP BOOT before capture.";
            if (MessageBox.Show(this, prompt, "P2 search",
                MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes) return;
            if (op == "p2start0" && p2HasPin)
                MessageBox.Show(this,
                    "Press ESP BOOT on the ESP now, then click OK. The verified P2 checkpoint archive must finish within 30 seconds.",
                    "Authorize verified PIN archive", MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
            modeBusy = true;
            RenderPlatform();
            p2CommandNotice = "";
            p2SearchResultValue.Text = op == "p2start0" ?
                "Archiving the saved checkpoint before starting fresh…" :
                "Sending " + op + "…";
            p2SearchResultValue.ForeColor = muted;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate
                {
                    if (op == "p2resume" &&
                        CemModuleIdentity.HasReservedIdentityPrefix(module)) {
                        Dictionary<string, object> fresh = Query("p2identify");
                        CemModuleIdentity.RequireMatch(fresh, module);
                    }
                    if (op == "p2start0") {
                        var archive = new P2CheckpointArchive(P2ArchiveDataRoot);
                        var saved = archive.Capture(delegate(string operation,
                            string command) {
                            return QueryRaw(operation, command);
                        });
                        if (p2Checkpoint && saved == null)
                            throw new InvalidOperationException(
                                "The ESP reported a checkpoint but did not provide an archivable record.");
                    }
                    Dictionary<string, object> started = QueryP2Search(op,
                        module, op == "p2resume", expectedPart,
                        op == "p2resume" || !selectedManual ? null :
                            selectedOrder, rankProfile);
                    if (started.ContainsKey("state") &&
                        !P2ByteOrder.ConfirmedStart(started, op,
                            expectedPart, module, p2ConnectionMode,
                            selectedOrder, selectedManual, rankProfile)) {
                        try {
                            Dictionary<string, object> stopped = QueryRaw(
                                "p2stop", "{\"op\":\"p2stop\"}");
                            string stopError = GetString(stopped, "error");
                            if (stopError.Length > 0)
                                throw new InvalidDataException(stopError);
                        } catch (Exception stopFailure) {
                            throw new InvalidDataException(
                                "ESP P2 identity, profile or byte order was unconfirmed; Stop/release also failed: " +
                                stopFailure.Message);
                        }
                        throw new InvalidDataException(
                            "ESP P2 identity, profile or byte order did not match the selected module. Search was stopped.");
                    }
                    return started;
                });
                if (reply.ContainsKey("state")) ApplyStatus(reply);
                else
                {
                    string error = GetString(reply, "error");
                    p2CommandNotice = "ESP error: " +
                        (error.Length == 0 ? "command not confirmed" : error);
                    p2SearchResultValue.Text = p2CommandNotice;
                    p2SearchResultValue.ForeColor = red;
                }
            }
            catch (Exception ex)
            {
                p2CommandNotice = "P2 search: " + ex.Message;
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
            }
            finally
            {
                modeBusy = false;
                RenderPlatform();
            }
            await PollOnce();
        }

        private async Task RestoreP2Archive()
        {
            if (port == null || modeBusy || currentPlatform != "p2" ||
                p2SearchRunning || !p2StorageReady) return;
            modeBusy = true;
            RenderPlatform();
            try
            {
                Dictionary<string, object> identified = await Task.Run(
                    delegate { return Query("p2identify"); });
                string error = GetString(identified, "error");
                long part = GetLong(identified, "part");
                if (error.Length != 0 || part <= 0 || part > UInt32.MaxValue)
                    throw new InvalidOperationException(error.Length != 0 ?
                        error : "The ESP did not identify a live P2 CEM.");
                var archive = new P2CheckpointArchive(P2ArchiveDataRoot);
                List<P2CheckpointArchive.Entry> entries = archive.FindArchives(
                    (uint)part, CemModuleIdentity.FingerprintFromReply(
                        identified)).FindAll(delegate(P2CheckpointArchive.Entry item) {
                        return item.Resumable;
                    });
                if (entries.Count == 0) {
                    MessageBox.Show(this,
                        "No resumable checkpoint archive matches the live electronic part.",
                        "Restore P2", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    return;
                }
                P2CheckpointArchive.Entry selected = null;
                using (var picker = new Form { Text = "Select P2 module checkpoint",
                    Width = 770, Height = 320,
                    StartPosition = FormStartPosition.CenterParent,
                    FormBorderStyle = FormBorderStyle.FixedDialog,
                    MaximizeBox = false, MinimizeBox = false }) {
                    var notice = new Label { Left = 14, Top = 12, Width = 725,
                        Height = 45, Text = "Select the archive for this exact physical CEM. " +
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
                        list.SelectedItem == null) return;
                    selected = (P2CheckpointArchive.Entry)list.SelectedItem;
                }
                if (MessageBox.Show(this,
                    "Confirm this archive belongs to the SAME physical CEM now connected. " +
                    "The ESP will re-identify its live electronic part before restoring. " +
                    (p2Checkpoint ? "The current FRAM checkpoint will be archived first. " : "") +
                    "Continue?", "Confirm same P2 CEM",
                    MessageBoxButtons.YesNo, MessageBoxIcon.Warning) !=
                    DialogResult.Yes) return;
                bool replaceCurrent = p2Checkpoint;
                Dictionary<string, object> result = await Task.Run(delegate {
                    Func<string, string, Dictionary<string, object>> send =
                        delegate(string operation, string command) {
                            return QueryRaw(operation, command);
                        };
                    if (replaceCurrent && archive.Capture(send) == null)
                        throw new InvalidOperationException(
                            "The current FRAM checkpoint could not be archived.");
                    return archive.Restore(selected, send, replaceCurrent);
                });
                p2CommandNotice = "P2 checkpoint restored for " + selected.ModuleId +
                    ". Confirm the same physical CEM, then click Resume.";
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = green;
                if (result.ContainsKey("state")) ApplyStatus(result);
            }
            catch (Exception ex)
            {
                p2CommandNotice = "P2 restore: " + ex.Message;
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
            }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task RevealP2Result()
        {
            if (port == null || currentPlatform != "p2" || !p2HasPin ||
                !ValidP2Module(p2SavedModule)) return;
            try
            {
                Tuple<Dictionary<string, object>, Dictionary<string, object>>
                    result = await Task.Run(delegate
                {
                    lock (serialGate) {
                        Dictionary<string, object> status = Query("p2status");
                        Dictionary<string, object> revealed = Query("p2reveal");
                        return Tuple.Create(status, revealed);
                    }
                });
                Dictionary<string, object> foundStatus = result.Item1;
                Dictionary<string, object> reply = result.Item2;
                string pin = GetString(reply, "pin");
                bool bound = P2ByteOrder.ConfirmedReveal(foundStatus, reply);
                if (GetBool(reply, "identityBound") && !bound) {
                    HideP2Pin();
                    p2CommandNotice = "P2 PIN reply did not match the saved checkpoint session and profile; the code was hidden.";
                    p2SearchResultValue.Text = p2CommandNotice;
                    p2SearchResultValue.ForeColor = red;
                    return;
                }
                if (pin.Length == 12 && AllDigits(pin) &&
                    GetString(reply, "moduleLabel") == p2SavedModule)
                {
                    string saveWarning = "";
                    if (bound) {
                        try {
                            history.Observe(foundStatus, "p2");
                            history.SaveVerifiedPin("p2", pin, reply,
                                p2SavedModule);
                        } catch (Exception saveError) {
                            saveWarning = "P2 PIN was reported, but local history could not be saved: " +
                                saveError.Message;
                            p2SearchResultValue.Text = saveWarning;
                            p2SearchResultValue.ForeColor = red;
                        }
                    }
                    p2CommandNotice = saveWarning;
                    p2ReportedPinValue.Text =
                        P2ByteOrder.SavedRevealLabel(bound) + pin;
                    p2ReportedPinValue.ForeColor = amber;
                    p2HideButton.Enabled = true;
                    pinTimer.Stop();
                    pinTimer.Start();
                }
                else
                {
                    HideP2Pin();
                    string error = GetString(reply, "error");
                    p2CommandNotice = error == "button_required" ?
                        "Press ESP BOOT once after startup, then click Reveal result within 30 seconds." :
                        "ESP did not return a matching 12-digit result (" +
                        (error.Length == 0 ? "unknown response" : error) + ").";
                    p2SearchResultValue.Text = p2CommandNotice;
                    p2SearchResultValue.ForeColor = amber;
                }
            }
            catch (Exception ex)
            {
                HideP2Pin();
                p2CommandNotice = "P2 reveal: " + ex.Message;
                p2SearchResultValue.Text = p2CommandNotice;
                p2SearchResultValue.ForeColor = red;
            }
        }

        private bool IsReportedMode(string value)
        {
            return value == "safe" || value == "fast" || (turboCapable && value == "turbo");
        }

        private static string ModeLabel(string value)
        {
            return value == "turbo" ? "Turbo" : value == "fast" ? "Fast" : "Safe";
        }

        private async Task SetMode(string desired)
        {
            if (port == null || !modeSupported || !modeChangeAllowed || modeBusy ||
                desired == requestedMode ||
                !IsReportedMode(desired)) return;
            modeBusy = true;
            modeValue.Text = "Mode · awaiting ESP";
            safeModeButton.Enabled = false;
            fastModeButton.Enabled = false;
            turboModeButton.Enabled = false;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query("mode", desired); });
                if (!reply.ContainsKey("state") ||
                    GetString(reply, "modeRequested") != desired ||
                    !IsReportedMode(GetString(reply, "mode")))
                {
                    modeValue.Text = "Mode UNCONFIRMED";
                    string code = GetString(reply, "error");
                    MessageBox.Show(this,
                        code.Length == 0 ? "The ESP did not confirm the requested mode." : code,
                        "Search mode", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else
                {
                    ApplyStatus(reply);
                    if (GetString(reply, "mode") != desired)
                        MessageBox.Show(this,
                            "The ESP saved the mode request but stayed in " +
                            GetString(reply, "mode") + ". Check FRAM status before resuming.",
                            "Search mode fallback", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
            }
            catch (Exception ex)
            {
                modeValue.Text = "Mode UNCONFIRMED";
                MessageBox.Show(this, ex.Message, "Search mode", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally
            {
                modeBusy = false;
            }
            await PollOnce();
        }

        private async Task RunSearchCommand(string op)
        {
            if (port == null || modeBusy || currentPlatform != "p3" ||
                (op != "stop" && op != "resume" && op != "arm" && op != "disarm")) return;
            if (savedPinPresent && (op == "arm" ||
                (op == "resume" && !retestActive))) return;
            if (op == "arm" && MessageBox.Show(this,
                "Arming permits the ESP to search this CEM. If this is a new VIN, it may start when identified. Continue?",
                "Arm ESP", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            modeBusy = true;
            stopButton.Enabled = false;
            resumeButton.Enabled = false;
            armButton.Enabled = false;
            safeModeButton.Enabled = false;
            fastModeButton.Enabled = false;
            turboModeButton.Enabled = false;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query(op); });
                if (!reply.ContainsKey("state"))
                {
                    string code = GetString(reply, "error");
                    MessageBox.Show(this,
                        code.Length == 0 ? "The ESP did not confirm the command." : code,
                        "Search control", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Search control", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally
            {
                modeBusy = false;
                RenderPlatform();
            }
            await PollOnce();
        }

        private async Task StartP3Retest()
        {
            if (port == null || modeBusy || currentPlatform != "p3" ||
                !p3RetestCapable || retestActive || !savedPinPresent ||
                vinValue.Text.Length != 17) return;
            if (MessageBox.Show(this,
                "Start a new search from zero on this same P3 CEM? The ESP will verify the VIN first. Its original saved PIN and checkpoint stay in place; the test uses a separate FRAM checkpoint.",
                "Retest same CEM", MessageBoxButtons.YesNo,
                MessageBoxIcon.Question) != DialogResult.Yes) return;
            modeBusy = true;
            retestButton.Enabled = false;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query("p3retest"); });
                if (!GetBool(reply, "retestActive") || GetString(reply, "error").Length > 0)
                {
                    string code = GetString(reply, "error");
                    MessageBox.Show(this, code.Length > 0 ? code : "The ESP did not start the retest.",
                        "Retest same CEM", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Retest same CEM",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally { modeBusy = false; }
            await PollOnce();
        }

        private async Task RestoreP3Retest()
        {
            if (port == null || modeBusy || currentPlatform != "p3" || !retestActive) return;
            if (MessageBox.Show(this,
                "Stop this test and return to the original saved PIN and checkpoint? The test checkpoint will remain available on the ESP.",
                "Return to saved result", MessageBoxButtons.YesNo,
                MessageBoxIcon.Question) != DialogResult.Yes) return;
            modeBusy = true;
            restoreRetestButton.Enabled = false;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query("p3restore"); });
                if (GetBool(reply, "retestActive") || GetString(reply, "error").Length > 0)
                {
                    string code = GetString(reply, "error");
                    MessageBox.Show(this, code.Length > 0 ? code : "The ESP did not exit retest mode.",
                        "Return to saved result", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Return to saved result",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally { modeBusy = false; }
            await PollOnce();
        }

        private sealed class PinRecordOption
        {
            internal int Index;
            internal string Vin;
            public override string ToString() { return Vin; }
        }

        private PinRecordOption ChoosePinRecord(List<PinRecordOption> records)
        {
            if (records.Count == 0) return null;
            if (records.Count == 1) return records[0];
            using (Form picker = new Form())
            {
                picker.Text = "Choose saved CEM PIN";
                picker.ClientSize = new Size(370, 260);
                picker.StartPosition = FormStartPosition.CenterParent;
                picker.FormBorderStyle = FormBorderStyle.FixedDialog;
                picker.MaximizeBox = false;
                picker.MinimizeBox = false;
                Label prompt = new Label();
                prompt.Text = "Choose the VIN whose saved PIN you want to show:";
                prompt.SetBounds(14, 14, 340, 28);
                picker.Controls.Add(prompt);
                ListBox list = new ListBox();
                list.SetBounds(14, 46, 340, 150);
                foreach (PinRecordOption record in records) list.Items.Add(record);
                list.SelectedIndex = 0;
                picker.Controls.Add(list);
                Button show = new Button();
                show.Text = "Show PIN";
                show.DialogResult = DialogResult.OK;
                show.SetBounds(180, 210, 82, 31);
                picker.Controls.Add(show);
                Button cancel = new Button();
                cancel.Text = "Cancel";
                cancel.DialogResult = DialogResult.Cancel;
                cancel.SetBounds(272, 210, 82, 31);
                picker.Controls.Add(cancel);
                picker.AcceptButton = show;
                picker.CancelButton = cancel;
                return picker.ShowDialog(this) == DialogResult.OK ?
                    list.SelectedItem as PinRecordOption : null;
            }
        }

        private async Task RevealPin()
        {
            if (port == null || modeBusy || currentPlatform != "p3") return;
            modeBusy = true;
            revealButton.Enabled = false;
            pinShortcutButton.Enabled = false;
            try
            {
                // Journal-index lookup works with ESP USB and FRAM powered,
                // even when the CEM is disconnected or its state is InFlight.
                List<PinRecordOption> records = await Task.Run(delegate
                {
                    List<PinRecordOption> found = new List<PinRecordOption>();
                    Dictionary<string, object> first = QueryIndex("list", 0);
                    int total = (int)Math.Min(64, Math.Max(0, GetLong(first, "total")));
                    for (int i = 0; i < total; ++i)
                    {
                        Dictionary<string, object> row = i == 0 ? first : QueryIndex("list", i);
                        string recordVin = GetString(row, "vin");
                        if (recordVin.Length == 17 && GetBool(row, "hasPin"))
                            found.Add(new PinRecordOption { Index = i, Vin = recordVin });
                    }
                    return found;
                });
                if (records.Count == 0)
                {
                    HidePin();
                    MessageBox.Show(this, "No saved P3 PIN was found on this ESP.",
                        "Show PIN", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                PinRecordOption selected = null;
                if (vinValue.Text.Length == 17)
                    foreach (PinRecordOption record in records)
                        if (record.Vin == vinValue.Text) { selected = record; break; }
                if (selected == null) selected = ChoosePinRecord(records);
                if (selected == null) return;
                Dictionary<string, object> reply = await Task.Run(delegate
                {
                    return QueryIndex("pin", selected.Index);
                });
                string pin = GetString(reply, "pin");
                if (pin.Length != 10 || !AllDigits(pin) ||
                    GetString(reply, "vin") != selected.Vin)
                {
                    HidePin();
                    string code = GetString(reply, "error");
                    MessageBox.Show(this, code == "button_required" ?
                        "Install the updated ESP firmware to show a P3 PIN without BOOT." :
                        "The ESP did not return this saved PIN (" +
                            (code.Length == 0 ? "invalid response" : code) + ").",
                        "Show PIN", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
                pinSourceVin = selected.Vin;
                p3PendingPin = pin;
                p3PendingPinVin = selected.Vin;
                TryStoreP3VerifiedPin();
                pinTimer.Stop();
                pinValue.Text = pin;
                hideButton.Enabled = true;
                copyPinButton.Enabled = true;
                verificationValue.Text = "Showing the saved PIN for VIN " + pinSourceVin + ".";
                verificationValue.ForeColor = green;
            }
            catch (Exception ex)
            {
                HidePin();
                MessageBox.Show(this, ex.Message, "Show PIN", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally
            {
                modeBusy = false;
                revealButton.Enabled = port != null;
                pinShortcutButton.Enabled = revealButton.Enabled;
            }
        }

        private async Task VerifySavedPin()
        {
            if (port == null || modeBusy || currentPlatform != "p3" ||
                !verifySavedAllowed) return;
            modeBusy = true;
            verifySavedButton.Enabled = false;
            verificationValue.Text = "Checking the saved PIN against this live CEM…";
            verificationValue.ForeColor = amber;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate
                {
                    return Query("p3verify_saved");
                });
                string error = GetString(reply, "error");
                string result = GetString(reply, "result");
                long nrc = GetLong(reply, "nrc");
                savedVerificationSuccess = error.Length == 0 && result == "positive";
                savedVerificationVin = vinValue.Text;
                if (savedVerificationSuccess)
                    savedVerificationResult = "Saved PIN accepted by this CEM in a fresh live handshake.";
                else if (error.Length > 0)
                    savedVerificationResult = "Saved PIN verification could not run: " + error + ".";
                else if (result == "rejected" || result == "negative")
                    savedVerificationResult = "Saved PIN was not accepted by this CEM" +
                        (nrc >= 0 && nrc <= 255 ? " (NRC 0x" + nrc.ToString("X2") + ")" : "") + ".";
                else if (result == "bus_off" || result == "timeout")
                    savedVerificationResult = "Saved PIN verification could not finish: " + result + ".";
                else
                    savedVerificationResult = "Unexpected saved PIN verification response.";
                verificationValue.Text = savedVerificationResult;
                verificationValue.ForeColor = savedVerificationSuccess ? green : red;
                if (savedVerificationSuccess) TryStoreP3VerifiedPin();
            }
            catch (Exception ex)
            {
                savedVerificationSuccess = false;
                savedVerificationVin = vinValue.Text;
                savedVerificationResult = "Saved PIN verification could not finish: " + ex.Message;
                verificationValue.Text = savedVerificationResult;
                verificationValue.ForeColor = red;
            }
            finally
            {
                modeBusy = false;
                verifySavedButton.Enabled = port != null && verifySavedAllowed;
            }
            await PollOnce();
        }

        private async Task RetryConfirmation()
        {
            if (!retryAllowed || port == null) return;
            if (MessageBox.Show(this,
                "The ESP will request a fresh CEM challenge to confirm its pending result. Continue?",
                "Retry confirmation", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return;
            retryInFlight = true;
            retryButton.Enabled = false;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query("retry"); });
                if (!reply.ContainsKey("state"))
                {
                    string error = GetString(reply, "error");
                    MessageBox.Show(this, error.Length == 0 ? "The ESP did not return a status." : error,
                        "Retry confirmation", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    await PollOnce();
                }
                else ApplyStatus(reply);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Retry confirmation", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            finally
            {
                retryInFlight = false;
                retryButton.Enabled = port != null && retryAllowed;
            }
        }

        private void HidePin()
        {
            pinTimer.Stop();
            pinSourceVin = "";
            p3PendingPin = "";
            p3PendingPinVin = "";
            pinValue.Text = "••••••••••";
            hideButton.Enabled = false;
            copyPinButton.Enabled = false;
            HideP2Pin();
        }

        private void TryStoreP3VerifiedPin()
        {
            if (!savedVerificationSuccess ||
                p3PendingPinVin != savedVerificationVin ||
                p3PendingPinVin.Length != 17 ||
                p3PendingPinVin == p3SavedLocallyVin ||
                p3PendingPin.Length != 10) return;
            try {
                var verified = new Dictionary<string, object> {
                    {"op", "p3verify_saved"}, {"platform", "p3"},
                    {"vin", p3PendingPinVin}, {"pin", p3PendingPin}
                };
                history.SaveVerifiedPin("p3", p3PendingPin, verified,
                    p3PendingPinVin);
                p3SavedLocallyVin = p3PendingPinVin;
            } catch (Exception) { /* Live verification is still valid. */ }
        }

        private void HideP2Pin()
        {
            p2ReportedPinValue.Text = "Reported code: hidden";
            p2ReportedPinValue.ForeColor = ink;
            p2HideButton.Enabled = false;
        }

        private static bool AllDigits(string text)
        {
            foreach (char ch in text) if (ch < '0' || ch > '9') return false;
            return true;
        }

        private static bool ValidP2Module(string value)
        {
            if (CemModuleIdentity.IsFingerprintToken(value) ||
                CemModuleIdentity.IsSerialToken(value)) return true;
            if (value == null || value.Length != 17) return false;
            foreach (char ch in value)
                if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                      ch == '-' || ch == '_')) return false;
            return true;
        }

        private static bool ValidP2CemType(string value)
        {
            return value == "CEM-P2" || value == "CEM-L" ||
                value == "CEM-H";
        }

        private static string P2PacingText(Dictionary<string, object> data)
        {
            string rank = GetString(data, "rankPacing");
            string brute = GetString(data, "brutePacing");
            List<string> parts = new List<string>();
            if (rank == "turbo" || rank == "fast" || rank == "safe")
                parts.Add("Rank pacing: " + ModeLabel(rank));
            if (brute == "turbo" || brute == "fast" || brute == "safe")
                parts.Add("Brute pacing: " + ModeLabel(brute));
            return String.Join("  ·  ", parts.ToArray());
        }

        private static TimingReadout P2Timing(Dictionary<string, object> data)
        {
            long phase = GetLong(data, "phase");
            bool running = GetString(data, "search") == "running";
            bool found = GetString(data, "state") == "found";
            bool known = data.ContainsKey("totalElapsedSec") &&
                GetBool(data, "elapsedKnown");
            long remaining = data.ContainsKey("rankRemainingSamples") ?
                Math.Max(0, GetLong(data, "rankRemainingSamples")) :
                phase == 1 ? Math.Max(0, P2RankTrialTotal *
                    (GetString(data, "rankProfile") == "robust" ? 2L : 1L) -
                    P2RankCompleted(Math.Max(0, GetLong(data, "position")),
                        Math.Max(0, GetLong(data, "round")),
                        Math.Max(0, GetLong(data, "attempts")),
                        GetString(data, "rankProfile") == "robust")) : -1;
            return SearchTiming.ForP2(phase, running, found,
                Math.Max(0, GetLong(data, "totalElapsedSec")), known,
                remaining, Math.Max(0, GetLong(data, "bruteIndex")),
                Math.Max(0, GetLong(data, "bruteTotal")),
                Math.Max(0, GetLong(data, "rate")),
                Math.Max(0, GetLong(data, "rankRate")),
                Math.Max(0, GetLong(data, "expectedBruteRate")));
        }

        private static TimingReadout P3Timing(Dictionary<string, object> data,
            double liveRate)
        {
            string state = GetString(data, "state");
            bool running = state == "searching";
            bool known = data.ContainsKey("totalElapsedSec") &&
                (!data.ContainsKey("elapsedKnown") || GetBool(data, "elapsedKnown"));
            return SearchTiming.ForP3(running, state == "found",
                Math.Max(0, GetLong(data, "totalElapsedSec")), known,
                Math.Max(0, GetLong(data, "next")),
                Math.Max(0, GetLong(data, "totalSpace")), liveRate);
        }

        private void RefreshTimingText()
        {
            if (timingSnapshot == null) {
                timingTimer.Stop();
                return;
            }
            double seconds = Math.Max(0,
                (timingClock.ElapsedMilliseconds - timingSampleAt) / 1000.0);
            if (currentPlatform == "p2" && p2SearchRateValue != null) {
                p2SearchRateValue.Text = "Total Elapsed: " +
                    timingSnapshot.ElapsedAt(seconds) + "  ·  Live Rate: " +
                    timingSnapshot.RateText() + "\nETA to PIN: " +
                    timingSnapshot.EtaAt(seconds) + "\n" + p2TimingContext;
            } else if (currentPlatform == "p1" && p1TimingValue != null) {
                p1TimingValue.Text = "Total Elapsed: " +
                    timingSnapshot.ElapsedAt(seconds) + "  ·  Live Rate: " +
                    timingSnapshot.RateText() + "\nETA to PIN / Dump: " +
                    timingSnapshot.EtaAt(seconds);
            } else if (currentPlatform == "p3" && rateValue != null &&
                etaValue != null) {
                rateValue.Text = timingSnapshot.RateText() + " · " +
                    timingSnapshot.ElapsedAt(seconds) +
                    (batchFrames > 0 ? " · N=" + batchFrames : "");
                if (timingSnapshot.AverageEtaSeconds >= 0 &&
                    timingSnapshot.MaximumEtaSeconds >= 0) {
                    double advance = timingSnapshot.Running ? seconds : 0;
                    etaValue.Text = SearchTiming.FormatEta(Math.Max(0,
                        timingSnapshot.AverageEtaSeconds - advance)) + " / " +
                        SearchTiming.FormatEta(Math.Max(0,
                            timingSnapshot.MaximumEtaSeconds - advance));
                    etaValue.AccessibleDescription = "ETA to PIN: " +
                        timingSnapshot.EtaAt(seconds);
                } else {
                    etaValue.Text = timingSnapshot.EtaAt(seconds);
                    etaValue.AccessibleDescription = etaValue.Text;
                }
            }
            timingTimer.Enabled = timingSnapshot.Running && !timingSnapshot.Found;
        }

        // Attempt counts may include a repeated candidate after interruption,
        // so this is a bounded progress estimate within the reported round.
        private static long P2RankCompleted(long position, long round,
            long attempts, bool robust)
        {
            long multiplier = robust ? 2L : 1L;
            long total = P2RankTrialTotal * multiplier;
            if (position >= 3) return total;
            long boundedPosition = Math.Max(0, position);
            int boundedRound = (int)Math.Max(0,
                Math.Min(P2RoundTrialCounts.Length - 1, round));
            long floor = boundedPosition * (total / 3);
            for (int i = 0; i < boundedRound; ++i)
                floor += P2RoundTrialCounts[i] * multiplier;
            long ceiling = floor + P2RoundTrialCounts[boundedRound] * multiplier;
            long byAttempts = Math.Max(0, attempts - P2ProfileTrialTotal);
            return Math.Max(floor, Math.Min(ceiling, byAttempts));
        }

        private static string GetString(Dictionary<string, object> data, string key)
        {
            object value;
            return data != null && data.TryGetValue(key, out value) && value != null ?
                Convert.ToString(value) : "";
        }

        private static bool ConfirmFreshP2Profile(
            Dictionary<string, object> data, string connectionMode)
        {
            uint fingerprint;
            string reportedMode = GetString(data, "connMode");
            return (reportedMode == "bench" || reportedMode == "obd2") &&
                reportedMode == connectionMode &&
                GetString(data, "freshProfileSchema") == "8" &&
                GetString(data, "freshProfileId") ==
                    P2ByteOrder.ProfileIdFor("standard") &&
                UInt32.TryParse(GetString(data, "freshProfileFingerprint"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out fingerprint) && fingerprint != 0;
        }

        private static Dictionary<string, object> GetObject(
            Dictionary<string, object> data, string key)
        {
            object value;
            return data != null && data.TryGetValue(key, out value) ?
                value as Dictionary<string, object> : null;
        }

        private static bool GetBool(Dictionary<string, object> data, string key)
        {
            object value;
            return data != null && data.TryGetValue(key, out value) && value is bool && (bool)value;
        }

        private static long GetLong(Dictionary<string, object> data, string key)
        {
            object value;
            if (data == null || !data.TryGetValue(key, out value) || value == null) return -1;
            try { return Convert.ToInt64(value); }
            catch { return -1; }
        }

        private static string FormatDuration(double seconds)
        {
            if (Double.IsNaN(seconds) || Double.IsInfinity(seconds) || seconds < 0) return "—";
            TimeSpan time = TimeSpan.FromSeconds(Math.Min(seconds, TimeSpan.MaxValue.TotalSeconds));
            if (time.TotalDays >= 1) return String.Format("~{0}d {1}h", (int)time.TotalDays, time.Hours);
            if (time.TotalHours >= 1) return String.Format("~{0}h {1}m", (int)time.TotalHours, time.Minutes);
            if (time.TotalMinutes >= 1) return String.Format("~{0}m {1}s", (int)time.TotalMinutes, time.Seconds);
            return "~" + Math.Ceiling(time.TotalSeconds).ToString("N0") + "s";
        }

        private void OnFormClosing(object sender, FormClosingEventArgs e)
        {
            closing = true;
            if (vaultWindow != null) vaultWindow.Close();
            pollTimer.Stop();
            pinTimer.Stop();
            timingTimer.Stop();
            SerialPort old = port;
            port = null;
            if (old != null)
            {
                try { old.Close(); } catch { }
                try { old.Dispose(); } catch { }
            }
        }

        private void ShowVault()
        {
            if (vaultWindow != null && !vaultWindow.IsDisposed)
            {
                vaultWindow.Activate();
                return;
            }
            vaultWindow = new Form();
            vaultWindow.Text = "Volvo Suite · Live Vault";
            vaultWindow.StartPosition = FormStartPosition.CenterParent;
            vaultWindow.MinimumSize = new Size(650, 365);
            vaultWindow.Size = new Size(980, 380);
            vaultWindow.BackColor = Color.FromArgb(18, 26, 36);
            vault = new PinTumblerControl();
            vault.Dock = DockStyle.Fill;
            vaultWindow.Controls.Add(vault);
            vaultWindow.FormClosed += delegate { vault = null; vaultWindow = null; };
            vaultWindow.Show(this);
            if (port == null) vault.SetDisconnected();
            else if (currentPlatform == "p1" && p1LastStatus != null)
                ApplyP1Status(p1LastStatus);
        }
    }
}
