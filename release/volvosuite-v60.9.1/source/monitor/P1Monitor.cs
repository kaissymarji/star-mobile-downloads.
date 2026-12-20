using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using VolvoSuiteVisuals;

namespace VolvoP3Monitor
{
    internal sealed partial class MonitorForm
    {
        private Button selectP1Button;
        private GroupBox p1Group;
        private Label p1PartValue, p1StateValue, p1PacingValue, p1ProgressValue;
        private Label p1TimingValue, p1NoticeValue, p1ReadValue, p1ShuffleStatus,
            p1ConnectionValue, p1DepthValue;
        private ComboBox p1ConnectionChoice, p1PacingChoice, p1ShuffleChoice,
            p1DepthChoice;
        private TextBox p1ModuleInput, p1ShuffleInput;
        private Button p1ConnectionButton, p1PacingButton, p1IdentifyButton;
        private Button p1ShuffleApplyButton;
        private Button p1StartButton, p1StopButton, p1KnownPinButton, p1RevealButton;
        private Button p1ResumeButton;
        private Button p1RestoreButton;
        private Button p1BranchButton;
        private Button p1EepromButton, p1FlashButton;
        private ProgressBar p1Progress;
        private long p1Part;
        private bool p1Identified, p1SearchRunning, p1SearchCapable;
        private bool p1DepthCapable, p1DepthStopPending;
        private uint p1DepthSessionId;
        private string p1DepthConfirmedModule = "";
        private bool p1Found;
        private bool p1SavedFound;
        private bool p1DirectFoundReady;
        private Dictionary<string, object> p1TerminalFoundDepth;
        private bool p1ReadBusy;
        private volatile bool p1ReadCancel;
        private string p1ReadOutputNotice = "";
        private string p1ConnectionMode = "bench", p1PacingRequested = "";
        private string p1ModuleSaved = "", p1State = "";
        private string p1GeneratedToken = "";
        private string p1ConfirmedModuleToken = "";
        private Dictionary<string, object> p1LastStatus;
        private Dictionary<string, object> p1ResumeStatus;
        private P1DepthRankArchiver p1RankArchiver;
        private P1BranchPlan p1BranchPlan;
        private Dictionary<string, object> p1BranchOriginStatus;
        private readonly Queue<Tuple<DateTime, long, long>> p1RateSamples =
            new Queue<Tuple<DateTime, long, long>>();

        private void BuildP1Ui()
        {
            p1RankArchiver = new P1DepthRankArchiver(history);
            p1Group = NewGroup("P1 CEM · ESP32-S3", 20, 132, 890, 596);
            Label intro = NewLabel(p1Group,
                "Search starts fresh on the connected P1 CEM. The ESP runs the PIN search on-chip; " +
                "Stop / exit safely leaves programming mode.",
                18, 27, 850, 47, 9.5f, FontStyle.Regular);
            intro.ForeColor = amber;
            NewCaption(p1Group, "Part number", 18, 80);
            p1PartValue = NewValue(p1Group, 158, 79, 270);
            NewCaption(p1Group, "State", 455, 80);
            p1StateValue = NewValue(p1Group, 540, 79, 305);

            NewCaption(p1Group, "Connection", 18, 118);
            p1ConnectionChoice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            p1ConnectionChoice.SetBounds(132, 115, 478, 30);
            p1ConnectionChoice.Items.AddRange(new object[] {
                "Bench Mode (Direct CEM Harness)",
                "OBD2 Mode (AKL · Ignition OFF Cold-Boot Catch · HS-CAN 6/14)" });
            p1ConnectionChoice.SelectedIndex = 0;
            p1Group.Controls.Add(p1ConnectionChoice);
            p1ConnectionButton = NewButton(p1Group, "Apply mode", 622, 114, 126, 32);
            p1ConnectionButton.Click += async delegate { await SetP1ConnectionMode(); };
            p1ConnectionValue = NewLabel(p1Group, "Unconfirmed", 755, 117,
                92, 28, 8f, FontStyle.Regular);

            NewCaption(p1Group, "Module label", 18, 159);
            p1ModuleInput = new TextBox();
            p1ModuleInput.SetBounds(132, 156, 183, 28);
            p1ModuleInput.MaxLength = 17;
            p1ModuleInput.CharacterCasing = CharacterCasing.Upper;
            p1ModuleInput.TextChanged += delegate { RenderPlatform(); };
            p1Group.Controls.Add(p1ModuleInput);
            NewCaption(p1Group, "Pacing", 338, 159);
            p1PacingChoice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            p1PacingChoice.SetBounds(410, 155, 206, 30);
            p1PacingChoice.Items.AddRange(new object[] {
                "Auto (Recommended)", "Turbo", "Fast", "Safe" });
            p1PacingChoice.SelectedIndex = 0;
            p1Group.Controls.Add(p1PacingChoice);
            p1PacingButton = NewButton(p1Group, "Apply", 622, 154, 126, 32);
            p1PacingButton.Click += async delegate { await SetPacing("p1"); };
            p1PacingValue = NewLabel(p1Group, "Pacing: waiting for ESP", 18, 193,
                300, 29, 9f, FontStyle.Bold);
            p1PacingValue.ForeColor = blue;
            p1ShuffleApplyButton = NewButton(p1Group, "Apply order", 335,
                190, 85, 30);
            p1ShuffleApplyButton.Click += async delegate { await ApplyP1Shuffle(); };
            p1ShuffleChoice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
            p1ShuffleChoice.SetBounds(425, 190, 148, 30);
            p1ShuffleChoice.Items.AddRange(new object[] {
                "Auto (part table)",
                "Custom",
                "Standard 0..5",
                "Early 2,4,5,0,3,1" });
            p1ShuffleChoice.SelectedIndex = 0;
            p1Group.Controls.Add(p1ShuffleChoice);
            p1ShuffleInput = new TextBox();
            p1ShuffleInput.SetBounds(580, 191, 125, 28);
            p1ShuffleInput.Text = "";
            p1ShuffleInput.Enabled = false;
            p1ShuffleChoice.SelectedIndexChanged += delegate {
                p1ShuffleInput.Enabled = p1ShuffleChoice.SelectedIndex == 1;
                if (p1ShuffleChoice.SelectedIndex == 2)
                    p1ShuffleInput.Text = "0,1,2,3,4,5";
                else if (p1ShuffleChoice.SelectedIndex == 3)
                    p1ShuffleInput.Text = "2,4,5,0,3,1";
            };
            p1Group.Controls.Add(p1ShuffleInput);
            p1ShuffleStatus = NewLabel(p1Group, "waiting", 715, 194,
                132, 26, 8.5f, FontStyle.Regular);

            NewCaption(p1Group, "Rank depth", 18, 231);
            p1DepthChoice = new ComboBox {
                DropDownStyle = ComboBoxStyle.DropDownList };
            p1DepthChoice.SetBounds(132, 224, 236, 30);
            p1DepthChoice.Items.AddRange(new object[] {
                "Auto (2 or 3)", "Force 3 ranked bytes",
                "Force 2 ranked bytes" });
            p1DepthChoice.SelectedIndex = 0;
            p1DepthChoice.Enabled = false;
            p1Group.Controls.Add(p1DepthChoice);
            p1BranchButton = NewButton(p1Group, "Next ranked prefix",
                380, 224, 164, 30);
            p1BranchButton.Click += async delegate { await RunP1Branch(); };
            p1DepthValue = NewLabel(p1Group,
                "Depth: waiting for ESP capability", 551, 229,
                297, 26, 8.5f, FontStyle.Regular);

            p1IdentifyButton = NewButton(p1Group, "Identify", 18, 267, 120, 36);
            p1StartButton = NewButton(p1Group, "Start fresh search", 146, 267, 155, 36);
            p1StopButton = NewButton(p1Group, "Stop / exit", 309, 267, 135, 36);
            p1KnownPinButton = NewButton(p1Group, "Known PIN unlock", 452, 267, 170, 36);
            p1RevealButton = NewButton(p1Group, "Reveal PIN", 630, 267, 130, 36);
            p1ResumeButton = NewButton(p1Group, "Resume", 766, 267, 82, 36);
            p1IdentifyButton.Click += async delegate { await RunP1Command("p1identify"); };
            p1StartButton.Click += async delegate { await StartP1Fresh(); };
            p1ResumeButton.Click += async delegate {
                if (p1ResumeStatus != null &&
                    GetBool(p1ResumeStatus, "depthCheckpointBranchMode"))
                    await RunP1Branch();
                else await ResumeP1Saved();
            };
            p1StopButton.Click += async delegate {
                if (p1DepthCapable && p1DepthSessionId != 0)
                    await StopP1Depth();
                else await RunP1Command("p1stop");
            };
            p1KnownPinButton.Click += async delegate { await UnlockP1KnownPin(); };
            p1RevealButton.Click += async delegate {
                if (p1DepthCapable && p1DepthSessionId != 0)
                    await RevealP1DepthPin();
                else await RevealP1Pin();
            };

            p1ProgressValue = NewLabel(p1Group, "Awaiting native P1 status", 18, 312,
                830, 42, 10f, FontStyle.Bold);
            p1ProgressValue.ForeColor = ink;
            p1Progress = new ProgressBar { Minimum = 0, Maximum = 10000 };
            p1Progress.SetBounds(18, 356, 830, 22);
            p1Progress.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            p1Group.Controls.Add(p1Progress);
            p1TimingValue = NewLabel(p1Group,
                "Total Elapsed: —  ·  Live Rate: —\nETA to PIN / Dump: waiting for search",
                18, 384, 830, 57, 11f, FontStyle.Bold);
            p1TimingValue.ForeColor = ink;
            p1NoticeValue = NewLabel(p1Group, "", 18, 442, 624, 45,
                9.5f, FontStyle.Regular);
            p1NoticeValue.ForeColor = amber;
            p1RestoreButton = NewButton(p1Group, "Restore P1 archive",
                650, 447, 198, 32);
            p1RestoreButton.Click += async delegate {
                await RestoreP1Archive();
            };

            p1EepromButton = NewButton(p1Group, "Save EEPROM 4 KB", 18, 492, 216, 32);
            p1FlashButton = NewButton(p1Group, "Read Full Flash", 242, 492, 180, 32);
            p1EepromButton.Click += async delegate { await ReadP1Memory("eeprom"); };
            p1FlashButton.Click += async delegate { await ReadP1Memory("flash"); };
            p1ReadValue = NewLabel(p1Group, "Memory read: waiting for verified P1 session",
                436, 493, 410, 31, 9f, FontStyle.Regular);
            p1ReadValue.ForeColor = muted;
            Label steps = NewLabel(p1Group,
                "OBD2 AKL: lower a window, latch doors, keep ignition OFF, connect 13.2–13.6 V maintainer. " +
                "During the 30s catch, cycle the correct CEM +30 fuse. HS-CAN uses standard OBD pins 6/14 at 500 kbps.",
                18, 532, 830, 48, 9f, FontStyle.Regular);
            steps.ForeColor = muted;
            p1Group.Visible = false;
        }

        private void ResetP1UiState()
        {
            p1Part = 0;
            p1Identified = p1SearchRunning = p1SearchCapable = false;
            p1DepthCapable = p1DepthStopPending = false;
            p1DepthSessionId = 0;
            p1DepthConfirmedModule = "";
            p1DepthChoice.Enabled = false;
            p1DepthValue.Text = "Depth: waiting for ESP capability";
            p1Found = false;
            p1SavedFound = false;
            p1DirectFoundReady = false;
            p1TerminalFoundDepth = null;
            p1ConnectionMode = "bench";
            p1PacingRequested = p1ModuleSaved = p1State = "";
            p1ShuffleChoice.SelectedIndex = 0;
            p1ShuffleStatus.Text = "waiting";
            p1ConnectionValue.Text = "Unconfirmed";
            p1RateSamples.Clear();
            p1ReadBusy = p1ReadCancel = false;
            p1ReadOutputNotice = "";
            p1LastStatus = null;
            p1ResumeStatus = null;
            p1BranchPlan = null;
            p1BranchOriginStatus = null;
            p1GeneratedToken = "";
            p1ConfirmedModuleToken = "";
            if (p1ModuleInput != null) p1ModuleInput.Clear();
            if (p1NoticeValue != null) p1NoticeValue.Text = "";
        }

        private void RenderP1Controls()
        {
            if (p1Group == null) return;
            bool selected = currentPlatform == "p1" && port != null && !modeBusy;
            bool directActionsIdle = !p1SearchRunning || p1DirectFoundReady;
            p1ConnectionChoice.Enabled = selected && !p1SearchRunning;
            p1ConnectionButton.Enabled = p1ConnectionChoice.Enabled &&
                (p1ConnectionChoice.SelectedIndex == 1 ? "obd2" : "bench") != p1ConnectionMode;
            p1ShuffleApplyButton.Enabled = selected && !p1SearchRunning &&
                !p1ReadBusy;
            p1DepthChoice.Enabled = selected && p1DepthCapable &&
                !p1SearchRunning && !p1ReadBusy && !p1DepthStopPending;
            p1BranchButton.Enabled = selected && p1DepthCapable &&
                !p1SearchRunning && !p1ReadBusy && !p1DepthStopPending &&
                (p1BranchPlan != null && !p1BranchPlan.Complete ||
                 p1BranchPlan == null && p1BranchOriginStatus != null ||
                p1ResumeStatus != null &&
                !GetBool(p1ResumeStatus, "depthBeamActive") &&
                 GetBool(p1ResumeStatus, "depthCheckpointBranchResumable"));
            p1PacingChoice.Enabled = selected && p1PacingRequested.Length > 0;
            p1PacingButton.Enabled = p1PacingChoice.Enabled;
            p1IdentifyButton.Enabled = selected && !p1SearchRunning;
            p1StartButton.Enabled = selected &&
                !p1SearchRunning && !p1ReadBusy && !p1DepthStopPending;
            p1ResumeButton.Enabled = selected && !p1SearchRunning &&
                !p1ReadBusy && p1ResumeStatus != null &&
                !p1DepthStopPending;
            p1RestoreButton.Enabled = selected && p1DepthCapable &&
                !p1SearchRunning && !p1ReadBusy && !p1DepthStopPending;
            p1StopButton.Enabled = selected || p1ReadBusy;
            p1KnownPinButton.Enabled = selected && directActionsIdle && !p1ReadBusy;
            p1RevealButton.Enabled = selected && (p1Found || p1SavedFound) &&
                directActionsIdle &&
                !p1ReadBusy && (!p1DepthCapable ||
                    p1DepthConfirmedModule.Length > 0);
            p1EepromButton.Enabled = selected && directActionsIdle && !p1ReadBusy;
            p1FlashButton.Enabled = p1EepromButton.Enabled;
        }

        // A released verified result can remain available after the worker
        // stops, even when a generic status still carries a stale running bit.
        // Direct actions re-identify the connected module before transmission.
        private static bool ReleasedVerifiedP1Result(
            Dictionary<string, object> status)
        {
            return status != null && GetString(status, "platform") == "p1" &&
                GetLong(status, "part") > 0 &&
                GetLong(status, "part") <= UInt32.MaxValue &&
                GetString(status, "state") == "found" &&
                GetString(status, "search") == "verified" &&
                GetBool(status, "hasPin") &&
                GetString(status, "error").Length == 0 &&
                !GetBool(status, "canReady") &&
                !GetBool(status, "rmtReady") &&
                !GetBool(status, "programmingMode");
        }

        private void ApplyP1Status(Dictionary<string, object> data)
        {
            p1LastStatus = data;
            p1ResumeStatus = FirmwareConfirmation.IsStatus(data, "p1") &&
                (FirmwareConfirmation.CanResumeP1Depth(data) ||
                 FirmwareConfirmation.CanResumeP1(data) ||
                 GetBool(data, "depthCheckpointBranchMode") &&
                 GetBool(data, "depthCheckpointBranchResumable")) ?
                data : null;
            if (data.ContainsKey("part"))
            {
                long newPart = Math.Max(0, GetLong(data, "part"));
                if (p1Part > 0 && newPart > 0 && newPart != p1Part)
                {
                    p1ModuleSaved = "";
                    p1ConfirmedModuleToken = "";
                    p1ModuleInput.Clear();
                    p1DepthConfirmedModule = "";
                    p1SavedFound = false;
                    p1DirectFoundReady = false;
                    p1TerminalFoundDepth = null;
                    p1BranchPlan = null;
                    p1BranchOriginStatus = null;
                }
                p1Part = newPart;
            }
            p1Identified = GetBool(data, "identified") && p1Part > 0;
            p1SearchCapable = GetBool(data, "p1SearchCapable");
            p1DepthCapable = P1DepthConfirmation.Capable(data);
            if (p1BranchPlan == null &&
                GetBool(data, "depthCheckpointBranchMode") &&
                GetBool(data, "depthCheckpointBranchResumable")) {
                try {
                    p1BranchPlan =
                        P1BranchProtocol.OpenPlanFromCheckpointStatus(
                            P1BranchDataRoot(), data);
                } catch (Exception ex) {
                    p1NoticeValue.Text =
                        "P1 branch checkpoint needs its matching host plan: " +
                        ex.Message;
                    p1NoticeValue.ForeColor = red;
                }
            } else if (p1BranchPlan == null &&
                GetBool(data, "depthCheckpoint") &&
                !GetBool(data, "depthCheckpointBranchMode") &&
                GetString(data, "depthCheckpointProfileId") ==
                    "P1-DEPTH-S2") {
                try {
                    p1BranchPlan =
                        P1BranchProtocol.OpenPlanFromRankCheckpointStatus(
                            P1BranchDataRoot(), data);
                } catch (FileNotFoundException) {
                    // A normal rank run has no host branch plan yet.
                } catch (InvalidDataException ex) {
                    p1DepthValue.Text = "Branch plan unavailable: " +
                        ex.Message;
                }
            }
            p1DepthValue.Text = p1DepthCapable ?
                "Depth: waiting for session confirmation" :
                "Depth: legacy firmware · no depth control";
            uint depthSession;
            if (UInt32.TryParse(GetString(data, "depthSessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out depthSession)) {
                if (depthSession != p1DepthSessionId) {
                    p1DepthConfirmedModule = "";
                    p1SavedFound = false;
                    p1DirectFoundReady = false;
                    p1TerminalFoundDepth = null;
                }
                p1DepthSessionId = depthSession;
            } else if (!p1DepthCapable) {
                p1DepthSessionId = 0;
                p1DepthConfirmedModule = "";
                p1SavedFound = false;
                p1DirectFoundReady = false;
                p1TerminalFoundDepth = null;
            }
            string shuffleSource = GetString(data, "shuffleSource");
            string activeShuffle = P1ShuffleStatusText(data);
            p1ShuffleStatus.Text = activeShuffle.Length > 0 ?
                shuffleSource + " · " + activeShuffle : "waiting";
            string search = GetString(data, "search");
            bool confirmedDepthFound =
                P1DepthConfirmation.FoundOverridesGeneric(data,
                    p1TerminalFoundDepth);
            p1State = confirmedDepthFound ? "found" :
                GetString(data, "state");
            p1DirectFoundReady = ReleasedVerifiedP1Result(data) ||
                confirmedDepthFound;
            p1SearchRunning = !p1DirectFoundReady &&
                (search == "running" || p1State == "searching" ||
                p1State == "catching_bootloader" ||
                p1DepthCapable && P1DepthConfirmation.Running(data));
            p1Found = confirmedDepthFound ?
                P1DepthConfirmation.CurrentFound(p1TerminalFoundDepth) :
                p1DepthCapable ? p1DirectFoundReady &&
                    GetBool(data, "pinCurrentAuthorizationVerified") :
                p1State == "found" || search == "verified" ||
                    GetLong(data, "phase") == 4;
            p1SavedFound = confirmedDepthFound ?
                P1DepthConfirmation.SavedFound(p1TerminalFoundDepth) :
                p1DepthCapable ? p1DirectFoundReady && !p1Found : false;
            bool exhausted = !p1Found && (p1DepthCapable ?
                GetString(data, "searchState") == "exhausted" :
                GetLong(data, "phase") == 5 || p1State == "exhausted" ||
                GetString(data, "result") == "exhausted");
            bool incomplete = GetString(data, "searchState") == "incomplete";
            bool prefixExhausted = GetString(data, "searchState") ==
                "prefix_exhausted";
            bool inconclusive = GetString(data, "searchState") ==
                "inconclusive";
            string reportedConnection = GetString(data, "connMode");
            if (reportedConnection == "bench" || reportedConnection == "obd2")
                p1ConnectionMode = reportedConnection;
            p1ConnectionValue.Text = reportedConnection == "bench" ||
                reportedConnection == "obd2" ?
                p1ConnectionMode.ToUpperInvariant() + " · ESP" : "Unconfirmed";
            if (!p1ConnectionChoice.Focused)
                p1ConnectionChoice.SelectedIndex = p1ConnectionMode == "obd2" ? 1 : 0;
            p1PacingRequested = GetString(data, "pacingRequested").ToLowerInvariant();
            if (p1PacingRequested != "auto" && p1PacingRequested != "turbo" &&
                p1PacingRequested != "fast" && p1PacingRequested != "safe")
                p1PacingRequested = "";
            if (!p1PacingChoice.Focused && p1PacingRequested.Length > 0)
                p1PacingChoice.SelectedIndex = p1PacingRequested == "turbo" ? 1 :
                    p1PacingRequested == "fast" ? 2 : p1PacingRequested == "safe" ? 3 : 0;
            string active = GetString(data, "pacingActive").ToUpperInvariant();
            string badge = p1PacingRequested.Length > 0 && active.Length > 0 ?
                (p1PacingRequested == "auto" ? "AUTO" : "MANUAL") + " · " + active :
                "PACING UPDATE NEEDED";
            p1PacingValue.Text = badge;
            string module = GetString(data, "moduleLabel");
            if (p1Identified && GetLong(data, "sessionId") > 0 &&
                ValidP1Module(module))
                p1ConfirmedModuleToken = module;
            if (module.Length > 0 && p1ModuleSaved.Length > 0 &&
                module != p1ModuleSaved) {
                p1BranchPlan = null;
                p1BranchOriginStatus = null;
            }
            if (module.Length > 0) p1ModuleSaved = module;
            if (ValidP1Module(p1ModuleSaved) &&
                (p1ModuleInput.TextLength == 0 ||
                 (CemModuleIdentity.IsFingerprintToken(p1ModuleSaved) &&
                  !p1ModuleInput.Focused)))
                p1ModuleInput.Text = p1ModuleSaved;
            else if (p1Identified && p1Part > 0 && p1ModuleInput.TextLength == 0) {
                p1GeneratedToken = NewP1ModuleToken(p1Part);
                p1ModuleInput.Text = p1GeneratedToken;
            }
            p1PartValue.Text = p1Identified ?
                p1Part.ToString(CultureInfo.InvariantCulture) :
                p1Part > 0 ? "Saved part " +
                    p1Part.ToString(CultureInfo.InvariantCulture) +
                    " · not live identified" : "Not identified";
            string liveFingerprint = p1Identified ?
                CemModuleIdentity.FingerprintFromReply(data) : "";
            if (liveFingerprint.Length > 0)
                p1PartValue.Text += " · observed " + liveFingerprint +
                    " (not a serial)";
            p1StateValue.Text = p1SavedFound ? "Saved PIN" :
                prefixExhausted ? "Prefix exhausted" :
                inconclusive ? "Rank inconclusive" :
                incomplete ? "Slice incomplete" :
                exhausted ? "Search exhausted" :
                p1State.Length > 0 ? p1State : search.Length > 0 ? search : "Idle";
            p1StateValue.ForeColor = p1Found ? green : p1SearchRunning ? blue : ink;
            long phase = GetLong(data, "phase");
            long position = Math.Max(0, GetLong(data, "position"));
            long round = Math.Max(0, GetLong(data, "round"));
            long attempts = Math.Max(0, GetLong(data, "attempts"));
            long sweepIndex = Math.Max(0, GetLong(data, "bruteIndex"));
            long sweepTotal = Math.Max(1, GetLong(data, "bruteTotal"));
            long activeDepth = GetLong(data, "prefixDepthActive");
            string phaseName = phase == 1 ? "Rank step " + (Math.Min(2, position) + 1) +
                (p1DepthCapable ? " (depth pending)" : "/3") :
                phase == 2 ? "Prepare sweep" : phase == 3 ?
                "Sweep " + (activeDepth == 2 || activeDepth == 3 ?
                    (6 - activeDepth).ToString(CultureInfo.InvariantCulture) : "3") +
                " remaining bytes" :
                phase == 4 ? "Found" : phase == 5 ? "Exhausted" : "Idle";
            string attemptsText = (data.ContainsKey("attemptsExact") &&
                !GetBool(data, "attemptsExact") ? "at least " : "") +
                attempts.ToString("N0", CultureInfo.InvariantCulture);
            p1ProgressValue.Text = p1SavedFound ?
                "SAVED PIN RECORD — press ESP BOOT to reveal; current CEM not reauthorized." :
                p1Found ?
                "SAVED PIN FOUND — press the ESP button, then click Reveal PIN." :
                prefixExhausted ?
                "RANKED PREFIX EXHAUSTED — PIN may be under another prefix." :
                inconclusive ?
                "RANK INCONCLUSIVE — no suffix sweep was started." :
                incomplete ? "BOUNDED SLICE COMPLETE — resume this module/profile · " +
                sweepIndex + "/" + sweepTotal + " suffix positions" :
                exhausted ? "SEARCH EXHAUSTED — no verified PIN · " +
                attemptsText + " probes. Search for PIN starts fresh." :
                phaseName + " · round " + round +
                " · " + attemptsText +
                " probes" + (phase == 3 ? " · sweep " + sweepIndex + "/" + sweepTotal : "");
            p1Progress.Value = (int)Math.Max(0, Math.Min(p1Progress.Maximum,
                phase == 3 ? sweepIndex * p1Progress.Maximum / sweepTotal :
                phase == 4 || phase == 5 ? p1Progress.Maximum : position * 3333));
            long firmwareRate = Math.Max(0, GetLong(data, "rate"));
            double liveRate = P1RollingRate(attempts, phase, p1SearchRunning, firmwareRate);
            bool elapsedKnown = GetBool(data, "elapsedKnown") && data.ContainsKey("totalElapsedSec");
            timingSnapshot = SearchTiming.ForP1(phase, p1SearchRunning, p1Found,
                Math.Max(0, GetLong(data, "totalElapsedSec")), elapsedKnown,
                data.ContainsKey("rankRemainingProbes") ?
                    Math.Max(0, GetLong(data, "rankRemainingProbes")) : -1,
                sweepIndex, sweepTotal, liveRate);
            timingSampleAt = timingClock.ElapsedMilliseconds;
            RefreshTimingText();
            string error = GetString(data, "error");
            p1NoticeValue.Text = error.Length > 0 ? "ESP: " + error :
                p1SavedFound ? "Saved verified PIN from a completed search; the connected CEM has not been reauthorized." :
                p1Found ? FirmwareConfirmation.SavedResultLabel(data) +
                    " Press the ESP button, then Reveal PIN; tumbler bytes are provisional." :
                incomplete ? "Suffix budget reached. Resume this exact module and profile; only one P1 FRAM checkpoint is active." :
                exhausted ? "Search exhausted — no verified PIN. Search for PIN starts a fresh run." :
                p1ReadOutputNotice.Length > 0 ? p1ReadOutputNotice :
                !p1SearchCapable ? (!p1Identified ?
                    "Start fresh re-identifies the connected P1 CEM automatically." :
                    "The connected ESP firmware does not support native P1 search.") : "";
            string depthFault = p1DepthCapable ?
                P1DepthConfirmation.FaultLabel(data) : "";
            if (depthFault.Length > 0) p1NoticeValue.Text = depthFault;
            p1NoticeValue.ForeColor = error.Length > 0 ? red :
                p1ReadOutputNotice.Length > 0 ? green : amber;
            string readState = GetString(data, "dumpKind");
            if (p1ReadOutputNotice.Length > 0 && !p1ReadBusy)
                p1ReadValue.Text = p1ReadOutputNotice;
            else if (readState.Length > 0)
                p1ReadValue.Text = "Memory read: " + readState +
                    " · " + GetLong(data, "dumpDone").ToString("N0", CultureInfo.InvariantCulture) +
                    "/" + GetLong(data, "dumpTotal").ToString("N0", CultureInfo.InvariantCulture) + " bytes";
            else if (GetString(data, "p1MemorySupport") == "unsupported")
                p1ReadValue.Text = "EEPROM/Flash unsupported for MCU " +
                    GetString(data, "p1MemoryMcuId") + "; PIN search remains available.";
            else if (GetString(data, "p1MemorySupport") == "unconfirmed")
                p1ReadValue.Text = "Memory MCU unconfirmed; a controlled read checks loader support.";
            if (vault != null)
            {
                vault.SetP1(p1Part > 0 ? p1Part.ToString(CultureInfo.InvariantCulture) : "",
                    p1ConnectionMode, phaseName, p1SearchRunning, liveRate,
                    (int)GetLong(data, "lockedMask"), (int)GetLong(data, "activeMask"),
                    (int)GetLong(data, "signalLockPct"),
                    p1Found || exhausted ? "" : GetString(data, "liveHex"));
                vault.SetPacingBadge(badge);
                vault.SetTiming(timingSnapshot);
            }
            RenderPlatform();
        }

        private void ApplyP1DepthStatus(Dictionary<string, object> row)
        {
            uint session;
            if (!UInt32.TryParse(GetString(row, "sessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out session) || session == 0 || session != p1DepthSessionId) {
                p1DepthValue.Text = "Depth: firmware session unconfirmed";
                return;
            }
            bool branchMode = GetBool(row, "branchMode");
            try {
                if (!ObserveP1BranchStatus(row)) {
                    p1DepthValue.Text =
                        "Branch: waiting for live part/profile confirmation";
                    RenderPlatform();
                    return;
                }
            } catch (Exception ex) {
                p1DepthValue.Text = "Branch: identity mismatch";
                p1NoticeValue.Text = "P1 branch blocked: " + ex.Message;
                p1NoticeValue.ForeColor = red;
                RenderPlatform();
                return;
            }
            string requested = GetString(row, "prefixDepthRequested");
            uint expectedPart = p1Part > 0 && p1Part <= UInt32.MaxValue ?
                (uint)p1Part : 0;
            if (P1DepthConfirmation.ConfirmedStatus(row,
                    GetString(row, "moduleId"), session, expectedPart,
                    requested)) {
                p1DepthConfirmedModule = GetString(row, "moduleId");
                p1DepthValue.Text = branchMode && p1BranchPlan != null ?
                    P1BranchProtocol.BranchLabel(p1BranchPlan) :
                    P1DepthConfirmation.ConfirmedLabel(row);
                string state = GetString(row, "searchState");
                p1SearchRunning = P1DepthConfirmation.Running(row);
                p1Part = Math.Max(0, GetLong(row, "part"));
                p1PartValue.Text = p1Part.ToString(CultureInfo.InvariantCulture);
                p1Found = P1DepthConfirmation.CurrentFound(row);
                p1SavedFound = P1DepthConfirmation.SavedFound(row);
                p1DirectFoundReady =
                    P1DepthConfirmation.ReadyForDirectActions(row);
                p1TerminalFoundDepth = p1DirectFoundReady ? row : null;
                int phase = P1DepthConfirmation.Phase(row);
                int lockedMask, activeMask;
                P1DepthConfirmation.WireMasks(row, out lockedMask,
                    out activeMask);
                long suffixIndex = Math.Max(0, GetLong(row, "suffixIndex"));
                long suffixTotal = Math.Max(0, GetLong(row, "suffixTotal"));
                long elapsed = Math.Max(0, GetLong(row, "totalElapsedSec"));
                long liveRate = Math.Max(0, GetLong(row, "rate"));
                timingSnapshot = SearchTiming.ForP1(phase, p1SearchRunning,
                    p1Found, elapsed, true,
                    P1DepthConfirmation.RankRemainingProbes(row),
                    suffixIndex, suffixTotal, liveRate,
                    GetBool(row, "beamActive"));
                timingSampleAt = timingClock.ElapsedMilliseconds;
                RefreshTimingText();
                string phaseLabel = state == "ranking" ? "RANK" :
                    state == "sweeping" ? "SWEEP" :
                    p1SavedFound ? "SAVED PIN" :
                    state.ToUpperInvariant();
                string beamLabel = P1DepthConfirmation.BeamLabel(row);
                if (beamLabel.Length > 0) phaseLabel += " · " + beamLabel;
                p1StateValue.Text = state == "prefix_exhausted" ?
                    "Prefix exhausted" : state == "incomplete" ?
                    "Slice incomplete" : state == "inconclusive" ?
                    "Rank inconclusive" : phaseLabel;
                p1StateValue.ForeColor = p1Found ? green :
                    p1SavedFound ? amber :
                    p1SearchRunning ? blue : ink;
                long rankPosition = Math.Max(0, GetLong(row, "rankPosition"));
                long rankCells = Math.Max(0, GetLong(row,
                    "rankCompletedCells"));
                p1ProgressValue.Text = state == "ranking" ?
                    "RANK " + (rankPosition + 1) + " · " + rankCells +
                    "/400 score cells · " + liveRate + "/s live" +
                    (beamLabel.Length > 0 ? " · " + beamLabel : "") :
                    state == "sweeping" || state == "incomplete" ?
                    "SUFFIX " + suffixIndex + "/" + suffixTotal +
                    " · slice " + GetString(row, "suffixBudget") +
                    " requests · " + liveRate + "/s live" +
                    (beamLabel.Length > 0 ? " · " + beamLabel : "") :
                    p1SavedFound ?
                        "Saved PIN record; connected CEM not reauthorized. Press ESP BOOT to reveal." :
                    p1Found ? FirmwareConfirmation.SavedResultLabel(row) +
                        " Reveal wire-order PIN." :
                    P1DepthConfirmation.FaultLabel(row);
                p1Progress.Value = (int)Math.Max(0,
                    Math.Min(p1Progress.Maximum,
                        state == "sweeping" && suffixTotal > 0 ?
                        suffixIndex * p1Progress.Maximum / suffixTotal :
                        state == "ranking" ?
                        rankCells * p1Progress.Maximum / 400 : 0));
                string pacingLabel = GetString(row,
                    "pacingRequested").ToUpperInvariant() +
                    " · rank " + GetString(row, "rankSpacingUs") +
                    " µs · sweep " + GetString(row, "sweepSpacingUs") +
                    " µs";
                p1PacingValue.Text = pacingLabel;
                if (vault != null) {
                    vault.SetP1(p1Part.ToString(CultureInfo.InvariantCulture),
                        GetString(row, "connMode"), phaseLabel,
                        p1SearchRunning, liveRate, lockedMask, activeMask,
                        (int)Math.Max(0, Math.Min(100, rankCells / 4)), "");
                    vault.SetPacingBadge(pacingLabel);
                    vault.SetTiming(timingSnapshot);
                }
                string fault = P1DepthConfirmation.FaultLabel(row);
                if (fault.Length > 0) {
                    p1NoticeValue.Text = fault;
                    p1NoticeValue.ForeColor = red;
                }
                if (state == "incomplete")
                    p1ProgressValue.Text =
                        "BOUNDED SLICE COMPLETE — resume this module/profile · " +
                        GetString(row, "suffixIndex") + "/" +
                        GetString(row, "suffixTotal") + " suffix positions";
                if (GetBool(row, "beamActive") && state == "exhausted") {
                    p1NoticeValue.Text = "Selected on-chip Top-K prefixes " +
                        "were exhausted; other prefixes remain possible.";
                    p1NoticeValue.ForeColor = amber;
                } else if (branchMode && p1BranchPlan != null &&
                    (state == "prefix_exhausted" || state == "exhausted") &&
                    P1BranchProtocol.CleanRelease(row)) {
                    p1NoticeValue.Text = p1BranchPlan.Complete ?
                        "All planned P1 prefix branches were exhausted." :
                        "This prefix was exhausted. " +
                        P1BranchProtocol.BranchLabel(p1BranchPlan) +
                        " is ready; click Next ranked prefix.";
                    p1NoticeValue.ForeColor = amber;
                } else if (!branchMode &&
                    p1BranchOriginStatus != null &&
                    (state == "prefix_exhausted" || state == "exhausted")) {
                    p1NoticeValue.Text =
                        "Original ranked prefix exhausted. Click Next ranked prefix to use the confirmed alternatives.";
                    p1NoticeValue.ForeColor = amber;
                }
            } else p1DepthValue.Text =
                "Depth: waiting for live part, profile and byte-order confirmation";
            if (p1DepthStopPending && P1DepthConfirmation.Terminal(row)) {
                if (GetBool(row, "canReleased") &&
                    !GetBool(row, "canReady") &&
                    !GetBool(row, "rmtReady")) {
                    p1DepthStopPending = false;
                    p1SearchRunning = false;
                    p1NoticeValue.Text = GetBool(row, "exitTxFault") ?
                        "ESP CAN/RMT released; CEM exit transmission fault was reported." :
                        "Stopped; ESP CAN and RMT are released.";
                    p1NoticeValue.ForeColor = GetBool(row, "exitTxFault") ?
                        red : green;
                } else {
                    p1NoticeValue.Text =
                        "P1 ended, but ESP CAN/RMT release is unconfirmed.";
                    p1NoticeValue.ForeColor = red;
                }
            }
            RenderPlatform();
        }

        private bool ObserveP1BranchStatus(
            Dictionary<string, object> row)
        {
            if (!GetBool(row, "branchMode")) {
                string state = GetString(row, "searchState");
                if (!GetBool(row, "beamActive") &&
                    (state == "prefix_exhausted" || state == "exhausted") &&
                    GetString(row, "profileId") == "P1-DEPTH-S2" &&
                    P1BranchProtocol.CleanRelease(row) &&
                    HasP1BranchRankEvidence(row))
                    p1BranchOriginStatus = row;
                return true;
            }
            if (p1BranchPlan == null) {
                if (GetLong(row, "part") <= 0 ||
                    GetLong(row, "profileFingerprint") <= 0)
                    return false;
                p1BranchPlan = P1BranchProtocol.OpenPlanFromBranchStatus(
                    P1BranchDataRoot(), row);
            }
            uint echoedSession;
            if (UInt32.TryParse(GetString(row, "sessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out echoedSession) && p1BranchPlan.Cursor > 0) {
                P1BranchPlan.Branch previous =
                    p1BranchPlan.BranchAt(p1BranchPlan.Cursor - 1);
                if (previous.FirmwareSessionId == echoedSession &&
                    (p1BranchPlan.Complete ||
                     p1BranchPlan.Current.State ==
                        P1BranchPlan.Outcome.Planned))
                    return true; // Already recorded this terminal receipt.
            }
            if (p1BranchPlan.Complete) return true;
            P1BranchPlan.FirmwareIdentity live;
            if (!P1BranchProtocol.ConfirmedBranchStatus(row,
                    p1BranchPlan, out live))
                return false;
            P1BranchProtocol.ObserveBranchStatus(p1BranchPlan, row);
            return true;
        }

        private static bool HasP1BranchRankEvidence(
            Dictionary<string, object> row)
        {
            int depth = (int)GetLong(row, "prefixDepthActive");
            if ((depth != 2 && depth != 3) ||
                GetLong(row, "rankCompletedCells") != 400 ||
                GetLong(row, "rankPosition") < depth - 1)
                return false;
            object rawTop, rawCount, rawConfidence;
            if (!row.TryGetValue("rankTop3", out rawTop) ||
                !row.TryGetValue("rankTopCount", out rawCount) ||
                !row.TryGetValue("rankConfident", out rawConfidence))
                return false;
            var top = rawTop as System.Collections.IList;
            var count = rawCount as System.Collections.IList;
            var confident = rawConfidence as System.Collections.IList;
            if (top == null || count == null || confident == null ||
                top.Count != 3 || count.Count != 3 ||
                confident.Count != 3) return false;
            for (int pos = 0; pos < depth; pos++) {
                var candidates = top[pos] as System.Collections.IList;
                int selected;
                if (candidates == null || candidates.Count != 3 ||
                    !Int32.TryParse(Convert.ToString(count[pos],
                        CultureInfo.InvariantCulture), out selected) ||
                    selected < 1 || selected > 3) return false;
            }
            return depth != 3 ||
                confident[2] is bool && (bool)confident[2];
        }

        private double P1RollingRate(long attempts, long phase, bool running, long firmwareRate)
        {
            if (!running) { p1RateSamples.Clear(); return 0; }
            DateTime now = DateTime.UtcNow;
            if (p1RateSamples.Count > 0 &&
                (p1RateSamples.Peek().Item3 != phase || attempts < p1RateSamples.Peek().Item2))
                p1RateSamples.Clear();
            p1RateSamples.Enqueue(Tuple.Create(now, attempts, phase));
            while (p1RateSamples.Count > 2 &&
                (now - p1RateSamples.Peek().Item1).TotalSeconds > 3.0)
                p1RateSamples.Dequeue();
            Tuple<DateTime, long, long> first = p1RateSamples.Peek();
            double seconds = (now - first.Item1).TotalSeconds;
            return firmwareRate > 0 ? firmwareRate : p1RateSamples.Count >= 2 && seconds > .4 ?
                Math.Max(0, attempts - first.Item2) / seconds : firmwareRate;
        }

        private static bool ValidP1Module(string value)
        {
            if (String.IsNullOrEmpty(value) || value.Length > 17) return false;
            foreach (char c in value)
                if (!(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') &&
                    c != '-' && c != '_') return false;
            return true;
        }

        private static string DefaultP1Module(long part)
        {
            if (part <= 0 || part > UInt32.MaxValue)
                throw new InvalidOperationException("P1 part number is invalid for a module label.");
            // Recognize an older UI-generated label and replace it with a
            // fresh token at the next Start. Firmware no longer uses this
            // deterministic default for a new physical CEM.
            return "P1-" + part.ToString("D10", CultureInfo.InvariantCulture) + "-001";
        }

        private static string NewP1ModuleToken(long part)
        {
            if (part <= 0 || part > UInt32.MaxValue)
                throw new InvalidOperationException(
                    "A live nonzero P1 part is required for automatic labeling.");
            return ModuleSessionPaths.NewAutomaticP1ModuleToken((uint)part);
        }

        private async Task SetP1ConnectionMode()
        {
            if (port == null || modeBusy || currentPlatform != "p1" || p1SearchRunning) return;
            string desired = p1ConnectionChoice.SelectedIndex == 1 ? "obd2" : "bench";
            if (desired == p1ConnectionMode) return;
            if (desired == "obd2" && MessageBox.Show(this,
                "P1 OBD2 ALL KEYS LOST · IGNITION OFF\n\n" +
                "Lower a window, latch all doors, and keep ignition OFF. Use a 13.2–13.6 V maintainer. " +
                "Connect HS-CAN to OBD pins 6 and 14 at 500 kbps. During the 30-second catch, cycle the correct CEM +30 fuse.\n\nSelect OBD2 mode?",
                "P1 OBD2 preflight", MessageBoxButtons.YesNo,
                MessageBoxIcon.Information) != DialogResult.Yes) return;
            modeBusy = true;
            p1ConnectionValue.Text = "Applying…";
            RenderPlatform();
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate { return Query("connmode", desired); });
                string error = GetString(reply, "error");
                if (!FirmwareConfirmation.IsConnectionAck(reply, "p1", desired)) {
                    p1ConnectionValue.Text = "Unconfirmed";
                    MessageBox.Show(this, error.Length > 0 ? error : "ESP did not confirm P1 connection mode.",
                        "P1 connection", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                else { ApplyStatus(reply); p1ConnectionValue.Text =
                    desired.ToUpperInvariant() + " · ESP"; }
            }
            catch (Exception ex) { p1NoticeValue.Text = ex.Message;
                p1NoticeValue.ForeColor = red;
                p1ConnectionValue.Text = "Unconfirmed"; }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task ApplyP1Shuffle()
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                p1SearchRunning || p1ReadBusy) return;
            int[] requested;
            try {
                requested = p1ShuffleChoice.SelectedIndex == 1 ?
                    ParseP1Shuffle(p1ShuffleInput.Text) :
                    p1ShuffleChoice.SelectedIndex == 2 ?
                        new int[] { 0, 1, 2, 3, 4, 5 } :
                    p1ShuffleChoice.SelectedIndex == 3 ?
                        new int[] { 2, 4, 5, 0, 3, 1 } : null;
            }
            catch (FormatException ex) {
                p1NoticeValue.Text = ex.Message;
                p1NoticeValue.ForeColor = red;
                return;
            }
            modeBusy = true;
            p1ShuffleStatus.Text = "pending";
            RenderPlatform();
            try {
                var command = new Dictionary<string, object> {
                    {"op", "p1shuffle"}
                };
                if (requested == null) command.Add("mode", "auto");
                else {
                    Dictionary<string, object> identity = await Task.Run(delegate {
                        return Query("p1identify");
                    });
                    string error = GetString(identity, "error");
                    long livePart = GetLong(identity, "part");
                    if (error.Length > 0 || livePart <= 0 ||
                        livePart > UInt32.MaxValue)
                        throw new InvalidOperationException(error.Length > 0 ?
                            error : "P1 byte order needs a live nonzero part.");
                    command.Add("p1Shuffle", requested);
                    command.Add("expectedPart", livePart);
                }
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return QueryRaw("p1shuffle",
                        new JavaScriptSerializer().Serialize(command));
                });
                if (!FirmwareConfirmation.IsP1ShuffleAck(reply, requested))
                    throw new InvalidOperationException(
                        GetString(reply, "error").Length > 0 ?
                        GetString(reply, "error") :
                        "ESP did not echo the selected P1 byte order.");
                ApplyStatus(reply);
                p1NoticeValue.Text = "Active P1 search order confirmed by ESP: " +
                    P1ShuffleStatusText(reply);
                p1NoticeValue.ForeColor = green;
            } catch (Exception ex) {
                p1ShuffleStatus.Text = "UNCONFIRMED";
                p1NoticeValue.Text = "P1 byte order: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            } finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task StopP1Depth()
        {
            uint session = p1DepthSessionId;
            if (port == null || session == 0) return;
            p1DepthStopPending = true;
            p1NoticeValue.Text =
                "Stopping this P1 session; waiting for ESP CAN/RMT release…";
            p1NoticeValue.ForeColor = amber;
            RenderPlatform();
            try {
                var command = new Dictionary<string, object> {
                    {"op", "p1depthstop"}, {"sessionId", session}
                };
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return QueryRaw("p1depthstop",
                        new JavaScriptSerializer().Serialize(command));
                });
                if (GetString(reply, "op") != "p1depthstop" ||
                    GetString(reply, "sessionId") != session.ToString(
                        CultureInfo.InvariantCulture) ||
                    GetString(reply, "error").Length > 0 ||
                    !GetBool(reply, "stopping"))
                    throw new InvalidDataException(
                        "ESP did not acknowledge this P1 session Stop.");
            } catch (Exception ex) {
                p1NoticeValue.Text = "P1 Stop acknowledgement failed: " +
                    ex.Message + " · checking live release state.";
                p1NoticeValue.ForeColor = red;
            }
            await PollOnce();
        }

        private async Task RevealP1DepthPin()
        {
            uint session = p1DepthSessionId;
            string module = p1DepthConfirmedModule;
            uint part = p1Part > 0 && p1Part <= UInt32.MaxValue ?
                (uint)p1Part : 0;
            if (port == null || session == 0 || module.Length == 0 || part == 0) {
                p1NoticeValue.Text =
                    "P1 reveal requires a confirmed saved module session.";
                p1NoticeValue.ForeColor = red;
                return;
            }
            modeBusy = true;
            RenderPlatform();
            try {
                var command = new Dictionary<string, object> {
                    {"op", "p1depthreveal"}, {"sessionId", session}
                };
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return QueryRaw("p1depthreveal",
                        new JavaScriptSerializer().Serialize(command));
                });
                string wirePin;
                if (!P1DepthConfirmation.VerifiedWirePin(reply, session,
                        module, part, out wirePin))
                    throw new InvalidDataException(
                        "ESP did not return a saved session PIN with two recorded positive replies.");
                string saveError = null;
                try { history.SaveVerifiedPin("p1", wirePin, reply, module); }
                catch (Exception ex) { saveError = ex.Message; }
                MessageBox.Show(this, "P1 part " + part +
                    "\n" + P1DepthConfirmation.SavedRevealLabel(true) + wirePin,
                    "Saved P1 PIN", MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
                p1NoticeValue.Text = saveError == null ?
                    "P1 search PIN saved under its module/session/profile; current CEM not rechecked." :
                    "Saved PIN returned; local record could not be saved: " + saveError;
                p1NoticeValue.ForeColor = saveError == null ? green : amber;
            } catch (Exception ex) {
                p1NoticeValue.Text = "P1 PIN reveal: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            } finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private static string P1BranchDataRoot()
        {
            return Path.Combine(Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData), "VolvoSuite");
        }

        private async Task RunP1Branch()
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                p1SearchRunning || p1ReadBusy) return;
            try {
                if (p1BranchPlan == null) {
                    if (p1ResumeStatus != null &&
                        GetBool(p1ResumeStatus,
                            "depthCheckpointBranchResumable"))
                        p1BranchPlan =
                            P1BranchProtocol.OpenPlanFromCheckpointStatus(
                                P1BranchDataRoot(), p1ResumeStatus);
                    else if (p1BranchOriginStatus != null &&
                             !GetBool(p1BranchOriginStatus, "beamActive"))
                        p1BranchPlan =
                            P1BranchProtocol.CreatePlanFromRankStatus(
                                P1BranchDataRoot(), p1BranchOriginStatus);
                }
                if (p1BranchPlan == null || p1BranchPlan.Complete)
                    throw new InvalidOperationException(
                        "No verified ranked prefix remains. Start a fresh P1 rank session to create a new plan.");
                P1BranchPlan.Branch next = p1BranchPlan.Current;
                string action = next.State == P1BranchPlan.Outcome.Running ?
                    "Resume" : "Start";
                string description = P1BranchProtocol.BranchLabel(p1BranchPlan);
                if (MessageBox.Show(this, action + " " + description +
                    " on the same physical CEM?\n\nPart: " +
                    p1BranchPlan.Key.Part.ToString(
                        CultureInfo.InvariantCulture) +
                    "\nModule token: " + p1BranchPlan.Key.ModuleId +
                    "\nRank session: " +
                    p1BranchPlan.Key.RankSessionId.ToString(
                        CultureInfo.InvariantCulture) +
                    "\nThe ESP verifies the live identity and byte order before transmitting trials.",
                    "Confirm P1 ranked prefix", MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning) != DialogResult.Yes) return;
            } catch (Exception ex) {
                p1NoticeValue.Text = "P1 branch plan: " + ex.Message;
                p1NoticeValue.ForeColor = red;
                RenderPlatform();
                return;
            }
            modeBusy = true;
            p1NoticeValue.Text =
                "Re-identifying this P1 CEM before the ranked prefix…";
            p1NoticeValue.ForeColor = amber;
            RenderPlatform();
            try {
                Dictionary<string, object> identity = await Task.Run(
                    delegate { return Query("p1identify"); });
                string error = GetString(identity, "error");
                if (error.Length > 0 ||
                    GetString(identity, "part") !=
                    p1BranchPlan.Key.Part.ToString(
                        CultureInfo.InvariantCulture))
                    throw new InvalidDataException(error.Length > 0 ? error :
                        "Live P1 part differs from this branch plan.");
                Dictionary<string, object> checkpoint = await Task.Run(
                    delegate { return Query("p1status"); });
                P1BranchPlan.Branch selected = p1BranchPlan.Current;
                if (selected.State == P1BranchPlan.Outcome.Planned) {
                    if (!P1BranchProtocol.CheckpointAllowsStart(
                            p1BranchPlan, checkpoint))
                        throw new InvalidDataException(
                            "The ESP FRAM predecessor differs from the released prefix in this host plan.");
                } else {
                    P1BranchPlan confirmed =
                        P1BranchProtocol.OpenPlanFromCheckpointStatus(
                            P1BranchDataRoot(), checkpoint);
                    if (confirmed.FilePath != p1BranchPlan.FilePath ||
                        confirmed.Cursor != p1BranchPlan.Cursor ||
                        confirmed.Current == null ||
                        confirmed.Current.FirmwareSessionId !=
                            selected.FirmwareSessionId ||
                        confirmed.Current.ExecutionFingerprint !=
                            selected.ExecutionFingerprint)
                        throw new InvalidDataException(
                            "The saved ESP branch differs from this host plan.");
                }
                if (selected.State == P1BranchPlan.Outcome.Planned) {
                    var archive = new P1CheckpointArchive(P1BranchDataRoot());
                    var saved = await Task.Run(delegate {
                        return archive.Capture(delegate(string operation,
                            string commandText) {
                            return QueryRaw(operation, commandText);
                        });
                    });
                    if (saved == null)
                        throw new InvalidDataException(
                            "The predecessor P1 checkpoint could not be archived.");
                }
                Dictionary<string, object> command =
                    P1BranchProtocol.BuildCommand(p1BranchPlan);
                string op = GetString(command, "op");
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return QueryRaw(op,
                        new JavaScriptSerializer().Serialize(command));
                });
                error = GetString(reply, "error");
                if (error == "unknown_op")
                    throw new InvalidOperationException(
                        "P1 ranked-prefix branches require the updated ESP firmware.");
                if (error.Length > 0)
                    throw new InvalidOperationException("ESP: " + error);
                uint session;
                if (!P1BranchProtocol.StartAck(reply, p1BranchPlan,
                        out session))
                    throw new InvalidDataException(
                        "ESP did not confirm the requested branch prefix and origin.");
                p1DepthSessionId = session;
                p1DepthConfirmedModule = "";
                p1SavedFound = false;
                p1DirectFoundReady = false;
                p1SearchRunning = true;
                p1DepthValue.Text =
                    "Branch: waiting for live part, profile and byte-order confirmation";
                p1NoticeValue.Text = "ESP accepted " +
                    P1BranchProtocol.BranchLabel(p1BranchPlan) +
                    "; waiting for live session confirmation.";
            } catch (Exception ex) {
                p1NoticeValue.Text = "P1 branch blocked: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            } finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task RestoreP1Archive()
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                p1SearchRunning || p1ReadBusy || !p1DepthCapable) return;
            modeBusy = true;
            RenderPlatform();
            try {
                Dictionary<string, object> identified = await Task.Run(
                    delegate { return Query("p1identify"); });
                string error = GetString(identified, "error");
                long part = GetLong(identified, "part");
                if (error.Length != 0 || part <= 0 || part > UInt32.MaxValue)
                    throw new InvalidOperationException(error.Length > 0 ?
                        error : "The ESP did not identify a live P1 CEM.");
                var archive = new P1CheckpointArchive(P1BranchDataRoot());
                List<P1CheckpointArchive.Entry> entries = archive.FindArchives(
                    (uint)part, CemModuleIdentity.FingerprintFromReply(
                        identified)).FindAll(delegate(P1CheckpointArchive.Entry item) {
                        return item.Resumable;
                    });
                if (entries.Count == 0) {
                    MessageBox.Show(this,
                        "No resumable P1 checkpoint archive matches the live electronic part.",
                        "Restore P1", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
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
                        list.SelectedItem == null) return;
                    selected = (P1CheckpointArchive.Entry)list.SelectedItem;
                }
                if (MessageBox.Show(this,
                    "Confirm this archive belongs to the SAME physical P1 CEM now connected. " +
                    "The ESP will re-identify the live part before restoring. " +
                    "Any current P1 FRAM checkpoint will be archived first. Continue?",
                    "Confirm same P1 CEM", MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning) != DialogResult.Yes) return;
                Dictionary<string, object> current = await Task.Run(
                    delegate { return Query("p1status"); });
                if (P1DepthConfirmation.Running(current))
                    throw new InvalidOperationException(
                        "Stop the active P1 search before restoring an archive.");
                bool unarchivableCurrent = false;
                bool replaceCurrent = false;
                await Task.Run(delegate {
                    Func<string, string, Dictionary<string, object>> send =
                        delegate(string operation, string command) {
                            return QueryRaw(operation, command);
                        };
                    Dictionary<string, object> archiveProbe = send(
                        "p1deptharchivepage",
                        "{\"op\":\"p1deptharchivepage\",\"page\":0}");
                    unarchivableCurrent = GetString(archiveProbe, "error") ==
                        "p1_depth_archive_mismatch";
                    if (!unarchivableCurrent)
                        replaceCurrent = archive.Capture(send) != null;
                });
                Dictionary<string, object> restored;
                bool retryWithDiscard = false;
                try {
                    restored = await Task.Run(delegate {
                        return archive.Restore(selected,
                            delegate(string operation, string command) {
                                return QueryRaw(operation, command);
                            }, replaceCurrent);
                    });
                } catch (InvalidOperationException ex) {
                    if (!unarchivableCurrent ||
                        ex.Message != "P1 p1deptharchivebegin failed: " +
                            "p1_depth_archive_mismatch") throw;
                    if (MessageBox.Show(this,
                        "The current P1 FRAM record is legacy or corrupt " +
                        "and cannot be archived. Discard that P1 resume " +
                        "state to restore the selected archive?\n\n" +
                        "This cannot be undone. P2/P3 storage is untouched.",
                        "Discard unarchivable P1 checkpoint",
                        MessageBoxButtons.YesNo,
                        MessageBoxIcon.Warning) != DialogResult.Yes) {
                        p1NoticeValue.Text =
                            "Restore cancelled; current P1 FRAM state retained.";
                        return;
                    }
                    retryWithDiscard = true;
                    restored = null;
                }
                if (retryWithDiscard) {
                    restored = await Task.Run(delegate {
                        return archive.Restore(selected,
                            delegate(string operation, string command) {
                                return QueryRaw(operation, command);
                            }, true);
                    });
                }
                p1NoticeValue.Text = "P1 checkpoint restored for " +
                    selected.ModuleId + ". Resume only on this same CEM.";
                p1NoticeValue.ForeColor = green;
                if (restored.ContainsKey("state")) ApplyStatus(restored);
            } catch (Exception ex) {
                p1NoticeValue.Text = "P1 restore: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            } finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task StartP1Fresh()
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                p1SearchRunning || p1ReadBusy) return;
            int[] shuffleOverride;
            string enteredToken = p1ModuleInput.Text.Trim().ToUpperInvariant();
            string requestedDepth = P1DepthConfirmation.RequestedMode(
                p1DepthChoice.SelectedIndex);
            try {
                shuffleOverride = p1ShuffleChoice.SelectedIndex == 1 ?
                    ParseP1Shuffle(p1ShuffleInput.Text) :
                    p1ShuffleChoice.SelectedIndex == 2 ?
                        new int[] { 0, 1, 2, 3, 4, 5 } :
                    p1ShuffleChoice.SelectedIndex == 3 ?
                        new int[] { 2, 4, 5, 0, 3, 1 } : null;
            }
            catch (FormatException ex) {
                p1NoticeValue.Text = ex.Message;
                p1NoticeValue.ForeColor = red;
                return;
            }
            modeBusy = true;
            RenderPlatform();
            p1NoticeValue.Text = "Identifying the live P1 CEM, then starting a fresh on-chip search…";
            p1NoticeValue.ForeColor = muted;
            try
            {
                p1RateSamples.Clear();
                Dictionary<string, object> identity = await Task.Run(delegate {
                    return Query("p1identify");
                });
                history.Observe(identity, "p1");
                string error = GetString(identity, "error");
                long livePart = GetLong(identity, "part");
                if (error.Length > 0 || livePart <= 0)
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "Fresh P1 identify returned no valid part number.");
                string identifiedFingerprint =
                    CemModuleIdentity.FingerprintFromReply(identity);
                Dictionary<string, object> capability = await Task.Run(delegate {
                    return Query("p1status");
                });
                P1DepthConfirmation.RequireFreshSearchCapability(capability);
                string confirmedPacing =
                    P1DepthConfirmation.ConfirmedPacingMode(capability);
                bool discardUnarchivableP1 = false;
                var archive = new P1CheckpointArchive(P1BranchDataRoot());
                Dictionary<string, object> archiveProbe = await Task.Run(
                    delegate {
                        return QueryRaw("p1deptharchivepage",
                            "{\"op\":\"p1deptharchivepage\",\"page\":0}");
                    });
                if (GetString(archiveProbe, "error") ==
                    "p1_depth_archive_mismatch") {
                    if (MessageBox.Show(this,
                        "The saved P1 FRAM record is legacy or corrupt " +
                        "and cannot be archived. Discard this P1 resume " +
                        "state and start a fresh search?\n\n" +
                        "This cannot be undone. P2/P3 storage is untouched.",
                        "Discard unarchivable P1 checkpoint",
                        MessageBoxButtons.YesNo,
                        MessageBoxIcon.Warning) != DialogResult.Yes) {
                        p1NoticeValue.Text =
                            "Fresh P1 start cancelled; saved state retained.";
                        return;
                    }
                    discardUnarchivableP1 = true;
                } else {
                    await Task.Run(delegate {
                        return archive.Capture(delegate(string operation,
                            string commandText) {
                            return QueryRaw(operation, commandText);
                        });
                    });
                }
                p1NoticeValue.Text = "Fresh part " + livePart + " identified; starting P1 search…";
                p1Part = livePart;
                bool generated = enteredToken.Length == 0 ||
                    enteredToken == DefaultP1Module(livePart) ||
                    enteredToken == p1GeneratedToken ||
                    CemModuleIdentity.HasReservedIdentityPrefix(enteredToken);
                string label = generated ?
                    NewP1ModuleToken(livePart) : enteredToken;
                if (!ValidP1Module(label))
                    throw new InvalidOperationException(
                        "Use a 1–17 character module token (A–Z, 0–9, - or _).");
                p1ModuleInput.Text = label;
                p1GeneratedToken = generated ? label : "";
                Dictionary<string, object> command = new Dictionary<string, object>();
                command.Add("op", "p1depthstart");
                command.Add("moduleId", label);
                command.Add("expectedPart", livePart);
                command.Add("platform", "p1");
                command.Add("prefixDepth", requestedDepth);
                command.Add("pacingMode", confirmedPacing);
                if (discardUnarchivableP1)
                    command.Add("discardArchive", true);
                if (shuffleOverride != null)
                    command.Add("p1Shuffle", shuffleOverride);
                Dictionary<string, object> beforeStart = await Task.Run(
                    delegate { return Query("p1depthstatus"); });
                if (GetString(beforeStart, "platform") != "p1" ||
                    GetString(beforeStart, "searchProfile") != "depth")
                    throw new InvalidDataException(
                        "ESP P1 session status is unavailable before Start.");
                uint previousSession =
                    P1DepthConfirmation.SessionId(beforeStart);
                Dictionary<string, object> started = null;
                uint depthSession = 0;
                Exception startError = null;
                try {
                    started = await Task.Run(delegate {
                        return QueryRaw("p1depthstart",
                            new JavaScriptSerializer().Serialize(command));
                    });
                    if (!P1DepthConfirmation.StartAck(started, label,
                            requestedDepth, confirmedPacing,
                            out depthSession))
                        startError = new InvalidDataException(
                            "ESP did not confirm the P1 depth session.");
                } catch (Exception ex) { startError = ex; }
                if (startError != null) {
                    string detail = await RecoverFailedP1Start(
                        started, label, identifiedFingerprint, (uint)livePart,
                        previousSession, requestedDepth, confirmedPacing,
                        startError);
                    throw new InvalidDataException(detail, startError);
                }
                string confirmedModule = "";
                Dictionary<string, object> confirmedStatus = null;
                Exception identityFailure = null;
                try {
                    confirmedModule = await Task.Run(delegate {
                        return P1DepthConfirmation.WaitForFreshStart(
                            delegate {
                                confirmedStatus = QueryRaw("p1depthstatus",
                                    new JavaScriptSerializer().Serialize(
                                        new Dictionary<string, object> {
                                            {"op", "p1depthstatus"},
                                            {"sessionId", depthSession}
                                        }));
                                return confirmedStatus;
                            }, label, identifiedFingerprint,
                            depthSession, (uint)livePart,
                            requestedDepth, 45000);
                    });
                    history.Observe(confirmedStatus, "p1");
                } catch (Exception ex) {
                    identityFailure = ex;
                }
                if (identityFailure != null) {
                    try {
                        await Task.Run(delegate {
                            return QueryRaw("p1depthstop",
                                new JavaScriptSerializer().Serialize(
                                    new Dictionary<string, object> {
                                        {"op", "p1depthstop"},
                                        {"sessionId", depthSession}
                                    }));
                        });
                    } catch (Exception) { /* Preserve the identity failure. */ }
                    throw identityFailure;
                }
                p1ModuleInput.Text = confirmedModule;
                p1DepthSessionId = depthSession;
                p1BranchPlan = null;
                p1BranchOriginStatus = null;
                p1DepthValue.Text =
                    "Depth: live module, profile and byte order confirmed";
                p1NoticeValue.Text =
                    CemModuleIdentity.IsGeneratedFallback(confirmedModule) ?
                    "P1 search started. This automatic session label cannot authorize Resume; use a physical-module label for the next fresh run." :
                    "P1 Top-K search started with confirmed ESP identity. Earlier module checkpoints are archived for same-CEM restore.";
            }
            catch (Exception ex)
            {
                p1NoticeValue.Text = "P1 start: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        // A missing Start ACK does not prove that the ESP stayed idle. Only
        // stop a new session that matches this fresh Identify and profile.
        private async Task<string> RecoverFailedP1Start(
            Dictionary<string, object> reply, string requestedModule,
            string identifiedFingerprint, uint expectedPart,
            uint previousSession, string requestedDepth,
            string requestedPacing, Exception startError)
        {
            Dictionary<string, object> status = null;
            string cleanup = "";
            try {
                status = await Task.Run(delegate { return Query("p1depthstatus"); });
            } catch (Exception ex) {
                cleanup = "Live ESP status check failed: " + ex.Message;
            }
            uint session;
            uint acknowledged = P1DepthConfirmation.StartResponseSession(
                reply, requestedModule);
            bool belongs = P1DepthConfirmation.StartStatusBelongs(
                status, requestedModule, identifiedFingerprint,
                expectedPart, previousSession, acknowledged,
                requestedDepth, requestedPacing, out session);
            if (belongs && P1DepthConfirmation.Running(status)) {
                try {
                    var stopCommand = new Dictionary<string, object> {
                        {"op", "p1depthstop"}, {"sessionId", session}
                    };
                    Dictionary<string, object> stopped = await Task.Run(
                        delegate { return QueryRaw("p1depthstop",
                            new JavaScriptSerializer().Serialize(
                                stopCommand)); });
                    if (!P1DepthConfirmation.StartStopAck(stopped, session))
                        throw new InvalidDataException(
                            "ESP did not acknowledge a Stop for this P1 session: " +
                            GetString(stopped, "error"));
                    var statusCommand = new Dictionary<string, object> {
                        {"op", "p1depthstatus"}, {"sessionId", session}
                    };
                    for (int i = 0; i < 60; ++i) {
                        status = await Task.Run(delegate {
                            return QueryRaw("p1depthstatus",
                                new JavaScriptSerializer().Serialize(
                                    statusCommand));
                        });
                        if (P1DepthConfirmation.StartStopReleased(
                                status, session)) {
                            cleanup = "This P1 session was stopped; ESP CAN/RMT released.";
                            break;
                        }
                        await Task.Delay(250);
                    }
                    if (cleanup.Length == 0)
                        cleanup = "Stop was requested for this P1 session, " +
                            "but ESP CAN/RMT release is unconfirmed.";
                } catch (Exception ex) {
                    cleanup = "This P1 session may still be running; " +
                        "session-bound Stop failed: " + ex.Message;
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

        private async Task ResumeP1Saved()
        {
            Dictionary<string, object> saved = p1ResumeStatus;
            if (port == null || modeBusy || currentPlatform != "p1" ||
                p1SearchRunning || p1ReadBusy || saved == null ||
                !(FirmwareConfirmation.CanResumeP1Depth(saved) ||
                  FirmwareConfirmation.CanResumeP1(saved))) return;
            bool resumeDepth = FirmwareConfirmation.CanResumeP1Depth(saved);
            string keyPrefix = resumeDepth ? "depthCheckpoint" : "checkpoint";
            string module = GetString(saved, keyPrefix + "Module");
            string part = GetString(saved, keyPrefix + "Part");
            string profile = GetString(saved, keyPrefix + "ProfileId");
            uint sessionId = UInt32.Parse(GetString(saved,
                keyPrefix + "SessionId"), CultureInfo.InvariantCulture);
            object shuffle = saved[keyPrefix + "Shuffle"];
            if (MessageBox.Show(this,
                "Resume only on the same physical P1 CEM. Part numbers are not unique.\n\n" +
                "Saved part: " + part + "\nModule token: " + module +
                "\nProfile: " + profile + "\nSession: " + sessionId +
                "\nSaved byte order: " +
                new JavaScriptSerializer().Serialize(shuffle) +
                "\n\nOnly the most recent P1 session remains in ESP FRAM. " +
                "Confirm this exact CEM is connected?",
                "Resume saved P1 search", MessageBoxButtons.YesNo,
                MessageBoxIcon.Warning) != DialogResult.Yes) return;
            modeBusy = true;
            p1NoticeValue.Text = "Re-identifying the physical P1 CEM before resume…";
            RenderPlatform();
            try {
                Dictionary<string, object> identity = await Task.Run(delegate {
                    return Query("p1identify");
                });
                string error = GetString(identity, "error");
                if (error.Length > 0 || !GetBool(identity, "identified") ||
                    GetString(identity, "part") != part)
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "Live part differs from the saved P1 checkpoint.");
                CemModuleIdentity.RequireMatch(identity, module);
                Dictionary<string, object> capability = await Task.Run(delegate {
                    return Query("p1status");
                });
                bool useDepth = resumeDepth;
                if (resumeDepth && !P1DepthConfirmation.Capable(capability))
                    throw new InvalidOperationException(
                        "ESP no longer advertises P1 depth resume capability.");
                string savedDepth = GetString(saved,
                    keyPrefix + "PrefixDepthRequested");
                string savedPacing = GetString(saved,
                    keyPrefix + "PacingRequested");
                if (useDepth && !P1DepthConfirmation.ValidSavedResumePolicy(
                        savedDepth, savedPacing))
                    throw new InvalidDataException(
                        "Saved P1 depth/pacing profile is missing or invalid.");
                var command = new Dictionary<string, object> {
                    {"op", useDepth ? "p1depthresume" : "p1resume"},
                    {useDepth ? "moduleId" : "module", module},
                    {"expectedPart", UInt32.Parse(part,
                        CultureInfo.InvariantCulture)},
                    {"sessionId", sessionId}
                };
                if (useDepth) {
                    command.Add("platform", "p1");
                    command.Add("confirm", true);
                    command.Add("p1Shuffle", shuffle);
                    command.Add("profileFingerprint", UInt32.Parse(
                        GetString(saved, keyPrefix + "ProfileFingerprint"),
                        CultureInfo.InvariantCulture));
                } else {
                    command.Add("confirm", true);
                    command.Add("p1Shuffle", shuffle);
                }
                Dictionary<string, object> resumed = await Task.Run(delegate {
                    return QueryRaw(useDepth ? "p1depthresume" : "p1resume",
                        new JavaScriptSerializer().Serialize(command));
                });
                error = GetString(resumed, "error");
                if (error.Length > 0 || GetString(resumed, "platform") != "p1")
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "ESP did not confirm the P1 resume.");
                if (useDepth) {
                    if (!P1DepthConfirmation.ResumeAck(resumed, module,
                            sessionId, UInt32.Parse(part,
                                CultureInfo.InvariantCulture), profile,
                            UInt32.Parse(GetString(saved,
                                keyPrefix + "ProfileFingerprint"),
                                CultureInfo.InvariantCulture),
                            savedDepth, savedPacing))
                        throw new InvalidDataException(
                            "ESP did not confirm this saved P1 depth session.");
                    p1DepthSessionId = sessionId;
                    p1NoticeValue.Text =
                        "P1 depth resume accepted; waiting for live part, profile and byte-order confirmation.";
                } else p1NoticeValue.Text =
                    "P1 checkpoint resumed on the re-identified CEM.";
            } catch (Exception ex) {
                p1NoticeValue.Text = "P1 resume blocked: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            } finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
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

        private async Task RunP1Command(string op)
        {
            if (op == "p1stop" && p1ReadBusy)
            {
                p1ReadCancel = true;
                p1ReadValue.Text = "Stopping P1 memory read safely…";
                return;
            }
            if (port == null || modeBusy || currentPlatform != "p1") return;
            modeBusy = true;
            RenderPlatform();
            p1NoticeValue.Text = "Sending " + op + "…";
            p1NoticeValue.ForeColor = muted;
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return Query(op);
                });
                string error = GetString(reply, "error");
                if (error.Length > 0)
                {
                    p1NoticeValue.Text = "ESP: " + error;
                    p1NoticeValue.ForeColor = red;
                }
                else if (reply.ContainsKey("state") && GetString(reply, "platform") == "p1")
                    ApplyStatus(reply);
                else if (op == "p1identify")
                {
                    if (GetLong(reply, "part") > 0)
                    {
                        p1Part = GetLong(reply, "part");
                        p1Identified = true;
                        p1PartValue.Text = p1Part.ToString(CultureInfo.InvariantCulture);
                        p1NoticeValue.Text = "Identified P1 part " + p1PartValue.Text + ".";
                        p1NoticeValue.ForeColor = green;
                    }
                }
                else p1NoticeValue.Text = "P1 command accepted; refreshing status.";
            }
            catch (Exception ex) { p1NoticeValue.Text = ex.Message; p1NoticeValue.ForeColor = red; }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task UnlockP1KnownPin()
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                (p1SearchRunning && !p1DirectFoundReady) || p1ReadBusy) return;
            string pin;
            using (var dialog = new Form { Text = "P1 known PIN unlock",
                ClientSize = new Size(395, 205), StartPosition = FormStartPosition.CenterParent,
                FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false,
                MinimizeBox = false, Font = Font })
            {
                var prompt = new Label { Text = "Verified PIN (wire B0–B5; no shuffle):",
                    Location = new Point(17, 14), AutoSize = true };
                var input = new TextBox { Location = new Point(17, 43), Width = 260,
                    MaxLength = 12, UseSystemPasswordChar = true };
                var show = new CheckBox { Text = "Show", Location = new Point(290, 45),
                    AutoSize = true };
                show.CheckedChanged += delegate { input.UseSystemPasswordChar = !show.Checked; };
                var validation = new Label { ForeColor = Color.DarkRed,
                    Location = new Point(17, 76), Size = new Size(365, 20) };
                var recall = new Button { Text = "Recall verified record...",
                    Location = new Point(17, 105), Size = new Size(180, 30) };
                recall.Click += delegate {
                    if (!p1Identified || p1Part <= 0) {
                        validation.Text = "Identify the live CEM first.";
                        return;
                    }
                    try {
                        string recalled = HistoryPinPicker.Select(dialog, history,
                            "p1", p1Part.ToString(CultureInfo.InvariantCulture),
                            p1ModuleInput.Text.Trim().ToUpperInvariant(),
                            p1LastStatus);
                        if (recalled != null) input.Text = recalled;
                    } catch (Exception ex) { validation.Text = ex.Message; }
                };
                var unlock = new Button { Text = "Verify PIN", Location = new Point(174, 155),
                    Size = new Size(104, 32) };
                var cancel = new Button { Text = "Cancel", Location = new Point(286, 155),
                    Size = new Size(92, 32), DialogResult = DialogResult.Cancel };
                unlock.Click += delegate {
                    if (!System.Text.RegularExpressions.Regex.IsMatch(input.Text,
                        "^[0-9]{12}$")) {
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
                pin = input.Text;
                input.Clear();
            }
            modeBusy = true;
            RenderPlatform();
            p1NoticeValue.Text = "Identifying P1 CEM before known PIN verification…";
            p1NoticeValue.ForeColor = muted;
            try
            {
                Dictionary<string, object> identified = await Task.Run(delegate {
                    return Query("p1identify");
                });
                string error = GetString(identified, "error");
                long livePart = GetLong(identified, "part");
                if (error.Length > 0 || livePart <= 0)
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "P1 identify returned no valid live part number.");
                Dictionary<string, object> command = new Dictionary<string, object>();
                command.Add("op", "p1unlock");
                command.Add("pin", pin);
                command.Add("expectedPart", livePart);
                string enteredModule = p1ModuleInput.Text.Trim().ToUpperInvariant();
                bool explicitModule = ValidP1Module(enteredModule) &&
                    enteredModule != p1GeneratedToken &&
                    enteredModule != DefaultP1Module(livePart);
                string requestedModule = explicitModule ||
                    enteredModule == p1ConfirmedModuleToken &&
                    p1ConfirmedModuleToken.Length > 0 ? enteredModule : "";
                if (requestedModule.Length > 0)
                    command.Add("module", requestedModule);
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return QueryRaw("p1unlock", new JavaScriptSerializer().Serialize(command));
                });
                error = GetString(reply, "error");
                if (error.Length > 0 || !GetBool(reply, "verified") ||
                    !GetBool(reply, "hasPin"))
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "The ESP did not confirm a verified P1 unlock.");
                string confirmedModule = GetString(reply, "moduleLabel");
                if (requestedModule.Length > 0 &&
                    confirmedModule != requestedModule)
                    throw new InvalidDataException(
                        "P1 unlock confirmed a different module label.");
                try {
                    var verified = new Dictionary<string, object>(reply);
                    verified["pin"] = pin;
                    history.SaveVerifiedPin("p1", pin, verified,
                        requestedModule);
                } catch (Exception ex) {
                    p1ReadOutputNotice = "Local PIN history unavailable: " + ex.Message;
                }
                if (ValidP1Module(confirmedModule)) {
                    p1ConfirmedModuleToken = confirmedModule;
                    if (p1ResumeStatus == null) {
                        p1ModuleInput.Text = confirmedModule;
                        p1ModuleSaved = confirmedModule;
                        p1GeneratedToken = "";
                    }
                }
                p1NoticeValue.Text = "Known P1 PIN verified on part " + livePart +
                    " · module " + (ValidP1Module(confirmedModule) ?
                        confirmedModule : "unconfirmed") + ".";
                p1NoticeValue.ForeColor = green;
            }
            catch (Exception ex)
            {
                p1NoticeValue.Text = "Known PIN: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            }
            finally { pin = null; modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task RevealP1Pin()
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                !(p1Found || p1SavedFound) ||
                (p1SearchRunning && !p1DirectFoundReady) || p1ReadBusy) return;
            if (MessageBox.Show(this,
                "Hold the ESP's physical PIN reveal button, then click OK to display the saved PIN. The connected CEM is not rechecked.",
                "Reveal saved P1 PIN", MessageBoxButtons.OKCancel,
                MessageBoxIcon.Information) != DialogResult.OK) return;
            modeBusy = true;
            RenderPlatform();
            try
            {
                Dictionary<string, object> reply = await Task.Run(delegate {
                    return Query("p1reveal");
                });
                string error = GetString(reply, "error");
                string pin = GetString(reply, "pin");
                long part = GetLong(reply, "part");
                if (error.Length > 0 ||
                    !System.Text.RegularExpressions.Regex.IsMatch(pin, "^[0-9]{12}$") ||
                    part <= 0 || p1Part > 0 && p1Part != part)
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "ESP did not return a saved PIN matching the reported P1 part.");
                try { history.SaveVerifiedPin("p1", pin, reply,
                    p1ModuleInput.Text.Trim()); }
                catch (Exception) { /* Reveal remains available without history. */ }
                MessageBox.Show(this, "P1 part " + part + "\n" +
                    P1DepthConfirmation.SavedRevealLabel(false) + pin,
                    "Saved P1 PIN", MessageBoxButtons.OK, MessageBoxIcon.Information);
            }
            catch (Exception ex)
            {
                p1NoticeValue.Text = "P1 reveal: " + ex.Message;
                p1NoticeValue.ForeColor = red;
            }
            finally { modeBusy = false; RenderPlatform(); }
            await PollOnce();
        }

        private async Task ReadP1Memory(string kind)
        {
            if (port == null || modeBusy || currentPlatform != "p1" ||
                (p1SearchRunning && !p1DirectFoundReady) ||
                (kind != "eeprom" && kind != "flash")) return;
            modeBusy = true;
            RenderPlatform();
            p1NoticeValue.Text = kind == "eeprom" ?
                "Read the right-MCU EEPROM twice; verify both passes before saving." :
                "Identifying the live P1 CEM before " + kind + " read…";
            p1NoticeValue.ForeColor = muted;
            long livePart;
            Dictionary<string, object> freshIdentity = null;
            try
            {
                freshIdentity = await Task.Run(delegate {
                    return Query("p1identify");
                });
                string error = GetString(freshIdentity, "error");
                livePart = GetLong(freshIdentity, "part");
                if (error.Length > 0 || livePart <= 0 || livePart > UInt32.MaxValue)
                    throw new InvalidOperationException(error.Length > 0 ? error :
                        "P1 memory read requires a valid live part number.");
                p1Part = livePart;
                p1Identified = true;
                p1PartValue.Text = livePart.ToString(CultureInfo.InvariantCulture);
            }
            catch (Exception ex)
            {
                p1NoticeValue.Text = "P1 identify: " + ex.Message;
                p1NoticeValue.ForeColor = red;
                modeBusy = false;
                RenderPlatform();
                return;
            }
            string currentModule = p1ModuleInput.Text.Trim().ToUpperInvariant();
            if (currentModule.Length > 0 && !ValidP1Module(currentModule))
            {
                p1NoticeValue.Text = "Enter a valid current P1 module label or leave it blank for a fresh session token.";
                p1NoticeValue.ForeColor = red;
                modeBusy = false;
                RenderPlatform();
                return;
            }
            string filename = "P1_" + livePart.ToString(CultureInfo.InvariantCulture) +
                "_" + (kind == "eeprom" ? "RightMCU_EEPROM" : "RightMCU_Flash") +
                "_" + DateTime.Now.ToString("yyyyMMdd_HHmmss", CultureInfo.InvariantCulture) + ".bin";
            string destination;
            using (var chooser = new SaveFileDialog())
            {
                chooser.Title = "Save verified P1 " + kind + " dump";
                chooser.Filter = "Binary image (*.bin)|*.bin";
                chooser.FileName = filename;
                chooser.InitialDirectory = history.DumpFolder;
                chooser.OverwritePrompt = false;
                if (chooser.ShowDialog(this) != DialogResult.OK)
                {
                    modeBusy = false;
                    RenderPlatform();
                    return;
                }
                destination = chooser.FileName;
            }
            if (File.Exists(destination) || File.Exists(destination + ".json"))
            {
                p1NoticeValue.Text = "A dump or report already exists at that name. Choose a new filename.";
                p1NoticeValue.ForeColor = red;
                modeBusy = false;
                RenderPlatform();
                return;
            }
            p1ReadBusy = true;
            p1ReadCancel = false;
            p1ReadOutputNotice = "";
            p1StopButton.Text = "Cancel read";
            RenderPlatform();
            long baseElapsed = timingSnapshot != null ? timingSnapshot.TotalElapsedSeconds : 0;
            DateTime started = DateTime.UtcNow;
            bool completed = false;
            P1UsbDumpResult completedResult = null;
            try
            {
                P1UsbDumpResult result = await Task.Run(delegate {
                    lock (serialGate)
                    {
                        return P1UsbDumpReceiver.Read(port, kind, destination,
                            (uint)livePart, delegate (long done, long total) {
                                if (closing || !IsHandleCreated) return;
                                BeginInvoke((MethodInvoker)delegate {
                                    if (closing) return;
                                    double seconds = Math.Max(0.001,
                                        (DateTime.UtcNow - started).TotalSeconds);
                                    double bytesPerSecond = done / seconds;
                                    double eta = bytesPerSecond > 0 ?
                                        Math.Max(0, total - done) / bytesPerSecond : 0;
                                    p1Progress.Value = MemoryReadProgress.Calculate(
                                        done, total, p1Progress.Maximum);
                                    p1ReadValue.Text = "Reading " + kind + ": " +
                                        MemoryReadProgress.PercentText(done, total) + " · " +
                                        done.ToString("N0", CultureInfo.InvariantCulture) + "/" +
                                        total.ToString("N0", CultureInfo.InvariantCulture) +
                                        " bytes · dump " + SearchTiming.FormatElapsed((long)seconds) +
                                        " · ETA " + SearchTiming.FormatEta(eta);
                                    p1TimingValue.Text = "Total Elapsed: " +
                                        SearchTiming.FormatElapsed(baseElapsed) +
                                        "  ·  USB Rate: " +
                                        bytesPerSecond.ToString("N0", CultureInfo.InvariantCulture) +
                                        " B/s\nETA to Dump: " + SearchTiming.FormatEta(eta);
                                    if (vault != null)
                                    {
                                        vault.SetP1(livePart.ToString(CultureInfo.InvariantCulture),
                                            p1ConnectionMode, "Read", true, bytesPerSecond,
                                            0x0f, 0x30, 0, "");
                                        vault.SetPacingBadge("USB DUMP · " + kind.ToUpperInvariant());
                                        vault.SetTiming(new TimingReadout(
                                            baseElapsed, true, bytesPerSecond,
                                            eta, eta, "remaining", "", true, false, true));
                                    }
                                });
                            }, delegate { return p1ReadCancel || closing; },
                            null, currentModule);
                    }
                });
                history.RecordVerifiedDump("p1", freshIdentity, result);
                completedResult = result;
                completed = true;
                bool xEeprom = result.McuPartId == "0xc411" ||
                    result.McuPartId == "0xc410" ||
                    result.McuPartId == "0xc001" ||
                    result.McuPartId == "0xc000";
                p1ReadOutputNotice = "Saved " + kind + " · " + result.Bytes.ToString("N0",
                    CultureInfo.InvariantCulture) + " bytes · SHA-256 verified: " +
                    result.BinaryPath + (kind == "eeprom" ?
                    xEeprom ? " · all 4,096 bytes read live" :
                    " · first 1,024 bytes FF fill; 3,072 live" : "");
                p1ReadValue.Text = p1ReadOutputNotice;
                p1NoticeValue.Text = "Two independent reads matched. Dump: " +
                    result.BinaryPath + " · backup: " + result.BackupPath;
                p1NoticeValue.ForeColor = green;
            }
            catch (OperationCanceledException)
            {
                p1ReadValue.Text = "P1 memory read cancelled; no partial image published.";
            }
            catch (Exception ex)
            {
                p1ReadValue.Text = "P1 memory read failed; no partial image published.";
                p1NoticeValue.Text = ex.Message;
                p1NoticeValue.ForeColor = red;
            }
            finally
            {
                p1ReadBusy = false;
                p1StopButton.Text = "Stop safely";
            }
            if (!completed && port != null && !closing)
            {
                try { await Task.Run(delegate { return Query("p1stop"); }); }
                catch { }
            }
            modeBusy = false;
            RenderPlatform();
            if (completedResult != null &&
                File.Exists(completedResult.BinaryPath))
                VerifiedDumpHexDialog.ShowDump(this,
                    completedResult.BinaryPath,
                    "P1 " + kind.ToUpperInvariant() + " · " +
                    completedResult.Part.ToString(CultureInfo.InvariantCulture),
                    completedResult.Sha256);
            await PollOnce();
        }

        private void ReportP1Catch(long remainingMs, string state)
        {
            if (closing || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                if (closing) return;
                long seconds = (remainingMs + 999) / 1000;
                string message = state == "catch_identified" ?
                    "P1 bootloader caught; verifying identity." :
                    state == "catch_timeout" ? "P1 cold-boot catch timed out." :
                    "STREAMING FF 86 ON HS-CAN · " + seconds +
                    "s left — cycle CEM +30 fuse. Ignition OFF.";
                p1ProgressValue.Text = message;
                p1NoticeValue.Text = message;
                if (vault != null)
                {
                    vault.SetP1(p1Part > 0 ? p1Part.ToString(CultureInfo.InvariantCulture) : "",
                        "obd2", "CATCH " + seconds + "s", false, 0, 0, 0, 0, "");
                    vault.SetPacingBadge("CATCH · " + seconds + "s");
                    vault.SetTiming(null);
                }
            });
        }
    }
}
