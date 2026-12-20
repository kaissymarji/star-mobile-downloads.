// Volvo Suite: one local entry point for the existing Windows Volvo modules.
// Each module retains its own transport, storage format, and checkpoint location.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.IO.Ports;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using System.Web.Script.Serialization;

internal static class VolvoSuiteProgram
{
    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length == 2 && args[0] == "--authorize" &&
            args[1] == "volvo_suite")
        {
            try { SuiteAccess.CheckEntitlement(); return 0; }
            catch { return 4; }
        }
        if (args.Length == 2 && args[0] == "--self-test")
        {
            string root = AppDomain.CurrentDomain.BaseDirectory;
            string report = CheckFiles(root);
            File.WriteAllText(args[1], report);
            return report.IndexOf("MISSING", StringComparison.Ordinal) >= 0 ? 2 : 0;
        }
        bool first;
        using (Mutex mutex = new Mutex(true, @"Local\VolvoSuiteWindowsLauncher", out first))
        {
            if (!first)
            {
                MessageBox.Show("Volvo Suite is already open.", "Volvo Suite",
                    MessageBoxButtons.OK, MessageBoxIcon.Information);
                return 1;
            }
            try { InstallCore(); }
            catch (Exception error)
            {
                MessageBox.Show("Could not install the account checker:\n" + error.Message,
                    "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return 2;
            }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new VolvoSuiteForm());
        }
        return 0;
    }

    internal static string CheckFiles(string root)
    {
        string[] required = {
            "VolvoSuite.exe", "EspFlash.ps1", "README.md",
            @"tools\V200P2Host.exe", @"tools\VolvoP2P3Monitor.exe",
            @"DIY\README.md", @"DIY\source\LICENSE",
            @"DIY\V200P2Host-source\LICENSE", @"DIY\SHA256SUMS.txt",
            @"DIY\firmware\ESP32S3_P1P2P3_v60_1_P2_Identity_Worker_Fix_APP_ONLY_0x10000.bin",
            @"DIY\hardware\ESP_P2_P3_Wiring.svg",
            @"DIY\print\P3_ESP32_Terminal_Carrier_Organizer.stl"
        };
        var lines = new List<string>();
        foreach (string relative in required)
        {
            bool present = File.Exists(Path.Combine(root, relative));
            lines.Add((present ? "OK " : "MISSING ") + relative);
        }
        string diy = Path.Combine(root, "DIY");
        bool kitPresent = Directory.Exists(diy) &&
            Directory.GetFiles(diy, "VolvoSuite_ESP_DIY_Kit_*.zip",
                SearchOption.TopDirectoryOnly).Length > 0;
        lines.Add((kitPresent ? "OK " : "MISSING ") +
            @"DIY\VolvoSuite_ESP_DIY_Kit_*.zip");
        return String.Join(Environment.NewLine, lines.ToArray()) + Environment.NewLine;
    }

    private static void InstallCore()
    {
        string folder = Path.Combine(SuiteAccess.DataRoot, "core");
        string source = System.Reflection.Assembly.GetExecutingAssembly().Location;
        string target = Path.Combine(folder, "VolvoSuite.exe");
        InstallCoreFile(source, target, 20, 150);
    }

    // Guarded modules invoke this fixed path. Never continue with a stale copy
    // when an update fails, and never overwrite a running executable in place.
    internal static void InstallCoreFile(string source, string target,
        int attempts, int retryDelayMs)
    {
        if (attempts < 1 || retryDelayMs < 0)
            throw new ArgumentOutOfRangeException("attempts");
        if (String.Equals(Path.GetFullPath(source), Path.GetFullPath(target),
            StringComparison.OrdinalIgnoreCase)) return;
        string folder = Path.GetDirectoryName(Path.GetFullPath(target));
        string staged = target + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            Directory.CreateDirectory(folder);
            if (File.Exists(target))
            {
                FileAttributes attributes = File.GetAttributes(target);
                if ((attributes & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("The account checker destination is a link, not a regular file.");
                try { if (SameContent(source, target)) return; }
                catch (IOException) { /* The old checker may still be exiting. */ }
                catch (UnauthorizedAccessException) { /* Try the safe replacement. */ }
                // Previous builds sometimes left this own-profile copy read-only.
                // Clear only that file attribute before replacing older bytes.
                if ((attributes & FileAttributes.ReadOnly) != 0)
                    File.SetAttributes(target, attributes & ~FileAttributes.ReadOnly);
            }
            File.Copy(source, staged, false);
            if (!SameContent(source, staged))
                throw new IOException("The staged account checker failed verification.");
            bool installed = false;
            for (int attempt = 0; attempt < attempts; attempt++)
            {
                try
                {
                    if (File.Exists(target)) File.Replace(staged, target, null);
                    else File.Move(staged, target);
                    installed = true;
                    break;
                }
                catch (IOException) { if (attempt + 1 == attempts) throw; }
                catch (UnauthorizedAccessException) { if (attempt + 1 == attempts) throw; }
                Thread.Sleep(retryDelayMs);
            }
            if (!installed || !SameContent(source, target))
                throw new IOException("The installed account checker failed verification.");
        }
        catch (IOException error)
        {
            throw InstallError(target, error);
        }
        catch (UnauthorizedAccessException error)
        {
            throw InstallError(target, error);
        }
        finally
        {
            try { if (File.Exists(staged)) File.Delete(staged); }
            catch (IOException) { /* A failed installation stays locked. */ }
            catch (UnauthorizedAccessException) { /* The next run uses a new name. */ }
        }
    }

    private static IOException InstallError(string target, Exception cause)
    {
        return new IOException("Windows could not update " + target +
            ". Close Volvo Suite and its CEM tool windows, then try again. " +
            "If it is still denied, check the folder's permissions and Windows security history.", cause);
    }

    private static bool SameContent(string left, string right)
    {
        if (new FileInfo(left).Length != new FileInfo(right).Length) return false;
        byte[] a;
        byte[] b;
        using (SHA256 sha = SHA256.Create())
        using (FileStream input = File.OpenRead(left)) a = sha.ComputeHash(input);
        using (SHA256 sha = SHA256.Create())
        using (FileStream input = File.OpenRead(right)) b = sha.ComputeHash(input);
        if (a.Length != b.Length) return false;
        for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false;
        return true;
    }
}

internal sealed class VolvoSuiteForm : Form
{
    private readonly Color ink = Color.FromArgb(30, 49, 67);
    private readonly Color blue = Color.FromArgb(28, 100, 174);
    private readonly Color green = Color.FromArgb(24, 119, 74);
    private readonly Color amber = Color.FromArgb(161, 91, 24);
    private readonly Label status = new Label();
    private readonly List<Button> launchButtons = new List<Button>();
    private readonly List<Button> localButtons = new List<Button>();
    private readonly Dictionary<string, SuiteModule> modules =
        new Dictionary<string, SuiteModule>(StringComparer.Ordinal);
    private Button signInButton;
    private Button signOutButton;
    private Button checkButton;
    private Button installButton;
    private Button resetCheckoutButton;
    private ComboBox p2ModeChoice;
    private TabControl platformTabs;
    private ComboBox vehicleModelChoice;
    private ComboBox vehicleYearChoice;
    private TextBox vehicleVinInput;
    private Label vehicleSummary;
    private VehicleResolution currentVehicleResolution;
    private bool entitled;
    private bool busy;
    private DateTime accessUntil;
    private Process active;
    private string activeName = "";
    private bool closing;
    private readonly System.Windows.Forms.Timer expiryTimer =
        new System.Windows.Forms.Timer();
    private readonly System.Windows.Forms.Timer p1ClipboardTimer =
        new System.Windows.Forms.Timer();
    private string p1ClipboardPin;
    private const string TermsVersion = "commercial-terms-v2-72h-pass";
    private static string TermsFile { get { return Path.Combine(SuiteAccess.DataRoot,
        "terms-accepted.dat"); } }

    internal VolvoSuiteForm()
    {
        Text = "Volvo Suite v60.9.1 | P1 · P2 · P3";
        AutoScaleMode = AutoScaleMode.Dpi;
        AutoScaleDimensions = new SizeF(96f, 96f);
        ClientSize = new Size(990, 826);
        MinimumSize = new Size(620, 480);
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Color.FromArgb(246, 249, 252);
        Font = new Font("Segoe UI", 10f);
        BuildUi();
        SetLaunchEnabled(false);
        Shown += delegate {
            if (!TermsAccepted() && !ShowTerms(true)) { Close(); return; }
            CheckSavedAccount();
        };
        expiryTimer.Interval = 30000;
        expiryTimer.Tick += delegate {
            if (entitled && DateTime.UtcNow >= accessUntil)
            {
                entitled = false;
                modules.Clear();
                status.Text = "Access period ended. Sign in or buy another pass to continue.";
                SetLaunchEnabled(true);
            }
        };
        expiryTimer.Start();
        p1ClipboardTimer.Interval = 60000;
        p1ClipboardTimer.Tick += delegate { ClearP1HandoffClipboard(); };
        FormClosing += delegate { closing = true; expiryTimer.Stop();
            ClearP1HandoffClipboard(); };
    }

    private void BuildUi()
    {
        var footer = new Panel { Dock = DockStyle.Bottom, Height = 52, BackColor = Color.White };
        status.Dock = DockStyle.Fill;
        status.Padding = new Padding(20, 0, 20, 0);
        status.TextAlign = ContentAlignment.MiddleLeft;
        status.ForeColor = ink;
        status.Text = "Sign in to your V200 account to check Volvo Suite access.";
        footer.Controls.Add(status);

        var header = new Panel { Dock = DockStyle.Top, Height = 352,
            BackColor = Color.FromArgb(235, 243, 251) };
        var title = new Label { Text = "Volvo Suite", AutoSize = true,
            Font = new Font("Segoe UI", 23f, FontStyle.Bold), ForeColor = ink,
            Location = new Point(20, 12) };
        var sub = new Label { Text = "Choose the Volvo platform, then the connected interface.",
            AutoSize = true, ForeColor = ink, Location = new Point(23, 61) };
        header.Controls.Add(title);
        header.Controls.Add(sub);

        var links = new FlowLayoutPanel { Location = new Point(19, 90), Height = 46,
            Width = 940, Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            WrapContents = false, FlowDirection = FlowDirection.LeftToRight };
        links.Controls.Add(LinkButton("Visit downloads page", 193, delegate { OpenAndroidPage(); }));
        links.Controls.Add(LinkButton("Save bundled APK", 173, delegate { SaveAndroidApk(); }));
        links.Controls.Add(LinkButton("Setup guide", 125, delegate { OpenGuide(); }));
        links.Controls.Add(LinkButton("DIY firmware + print", 180, delegate { OpenDiyGuide(); }));
        header.Controls.Add(links);
        var utilities = new FlowLayoutPanel { Location = new Point(19, 139), Height = 47,
            Width = 940, Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            WrapContents = false };
        utilities.Controls.Add(LinkButton("Terms & safety", 158, delegate { ShowTerms(false); }));
        utilities.Controls.Add(LinkButton("Flash / Update ESP32", 190,
            delegate { ShowEspFlashDialog(); }));
        utilities.Controls.Add(LinkButton("Separate ESP monitor", 183,
            delegate { OpenStandaloneMonitor(); }));
        utilities.Controls.Add(LinkButton("CEM Service Center", 183,
            delegate { ShowCemServiceCenter(); }));
        header.Controls.Add(utilities);
        var account = new FlowLayoutPanel { Location = new Point(19, 189), Height = 47,
            Width = 940, Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            WrapContents = false };
        signInButton = LinkButton("V200 account sign in", 181, delegate { ShowSignIn(); });
        signOutButton = LinkButton("Sign out", 101, delegate { SignOut(); });
        installButton = LinkButton("Install available tools", 208,
            delegate { InstallModules(); });
        account.Controls.Add(signInButton);
        account.Controls.Add(signOutButton);
        account.Controls.Add(LinkButton("Buy 72-hour pass · $50", 238,
            delegate { OpenSubscription(); }));
        checkButton = LinkButton("Check access", 125,
            delegate { RefreshAccount("Checking Volvo Suite access..."); });
        account.Controls.Add(checkButton);
        account.Controls.Add(installButton);
        header.Controls.Add(account);
        resetCheckoutButton = LinkButton("Reset pending PayPal checkout", 244,
            delegate { ResetPendingCheckout(); });
        resetCheckoutButton.Location = new Point(22, 236);
        header.Controls.Add(resetCheckoutButton);
        header.Controls.Add(new Label {
            Text = "Unlimited VINs for 72 hours. One payment; no automatic renewal.",
            Location = new Point(280, 245), Width = 570, Height = 24,
            ForeColor = ink
        });

        var tabs = new TabControl { Dock = DockStyle.Fill, Padding = new Point(20, 8) };
        platformTabs = tabs;
        tabs.TabPages.Add(CreatePage("P1", new Card[] {
            new Card("ESP32-S3", "P1 live monitor", "Shows live P1 CEM identity, an optional pulse audit, and experimental native P1 search when the installed ESP firmware supports it. Start and Resume check live RMT timing before searching.",
                "Bench or ignition-OFF OBD2 cold-boot catch uses HS-CAN pins 6/14. The separate V200 P1 reader below retains its validated bench recovery path.", blue,
                "Open P1 ESP monitor", delegate { OpenIntegratedEspMonitor("P1"); }),
            new Card("V200", "P1 CEM reader", "Bench or ignition-OFF OBD2 AKL PIN recovery and live right-MCU EEPROM / 256 KB flash read, with same-session part verification.",
                "OBD2 uses standard HS-CAN pins 6/14 at 500 kbps and a bounded 30-second manual cold-boot catch.", green,
                "Open P1 reader", delegate { LaunchP1(); })
        }));
        var p2Page = CreatePage("P2", new Card[] {
            new Card("ESP32-S3", "P2 live monitor", "Watch the P2 CEM search, saved checkpoint, speed, and result over the ESP USB port. Select Auto, Turbo, Fast, or Safe pacing while monitoring.",
                "Bench and ignition-OFF OBD2 cold-boot catch use ESP HS-CAN on pins 6/14 at 500 kbps.", blue,
                "Open live ESP monitor", delegate { OpenIntegratedEspMonitor("P2"); },
                "Reset && Start New Search", delegate { ShowP2ResetAndStartDialog(); })
            ,new Card("V200", "P2 direct CEM helper", "Identify a live P2 CEM, verify or unlock it using a known 12-digit BCD PIN, and send the FF C8 exit sequence through the native V200 J2534 driver.",
                "Optional known-PIN helper for a direct bench CEM; P2 search and OBD2 catch use the ESP.", green,
                "Open P2 V200 helper", delegate { OpenP2V200Helper(); })
        }, 75);
        p2Page.Controls.Add(CreateP2ModePanel());
        tabs.TabPages.Add(p2Page);
        tabs.TabPages.Add(CreatePage("P3", new Card[] {
            new Card("V200", "P3 direct CEM tools", "The latest working V200 Windows module contains P3 VIN-bound PIN search, verification, and E2 data flash read.",
                "Lookahead search keeps the established VIN-bound checkpoint format.", green,
                "Open P3 V200 reader", delegate { LaunchP3V200(); }),
            new Card("ESP32-S3", "P3 standalone monitor", "View P3 search progress or retest, show the saved ten-digit PIN over USB, and manage the ESP checkpoint.",
                "The ESP performs its own search; this Windows window monitors and controls it.", blue,
                "Open live ESP monitor", delegate { OpenIntegratedEspMonitor("P3"); })
        }));

        header.Controls.Add(CreateVehicleSelectorBar());

        Controls.Add(tabs);
        Controls.Add(footer);
        Controls.Add(header);
    }

    private Control CreateVehicleSelectorBar()
    {
        var bar = new Panel { Location = new Point(19, 278),
            Size = new Size(948, 64),
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            BackColor = Color.FromArgb(220, 235, 248) };
        vehicleModelChoice = new ComboBox { Location = new Point(8, 5),
            Width = 107, DropDownStyle = ComboBoxStyle.DropDownList };
        vehicleModelChoice.Items.AddRange(VehicleCatalog.GetModels());
        vehicleYearChoice = new ComboBox { Location = new Point(124, 5),
            Width = 76, DropDownStyle = ComboBoxStyle.DropDownList };
        vehicleModelChoice.SelectedIndexChanged += delegate {
            vehicleYearChoice.Items.Clear();
            foreach (int year in VehicleCatalog.GetYearsForModel(
                vehicleModelChoice.Text)) vehicleYearChoice.Items.Add(year);
        };
        vehicleVinInput = new TextBox { Location = new Point(210, 6),
            Width = 198, MaxLength = 17,
            CharacterCasing = CharacterCasing.Upper };
        var apply = new Button { Text = "Apply / Decode",
            Location = new Point(417, 4), Size = new Size(124, 29) };
        apply.Click += delegate { ApplyVehicleSelection(); };
        var wiring = new Button { Text = "Show wiring",
            Location = new Point(549, 4), Size = new Size(113, 29) };
        wiring.Click += delegate { ShowSelectedVehicleWiring(); };
        vehicleSummary = new Label { Text =
                "Optional: choose model/year or enter a VIN, then apply. Live CEM identity remains authoritative.",
            Location = new Point(9, 36), Size = new Size(931, 26),
            Anchor = AnchorStyles.Left | AnchorStyles.Right | AnchorStyles.Top,
            ForeColor = ink, Font = new Font("Segoe UI", 8.5f) };
        bar.Controls.AddRange(new Control[] { vehicleModelChoice,
            vehicleYearChoice, vehicleVinInput, apply, wiring, vehicleSummary });
        return bar;
    }

    private void ApplyVehicleSelection()
    {
        string model = vehicleModelChoice.Text;
        int year;
        bool usedVin = !String.IsNullOrWhiteSpace(vehicleVinInput.Text);
        VolvoPlatform decodedPlatform = VolvoPlatform.Unknown;
        if (usedVin)
        {
            if (!VehicleCatalog.TryDecodeVin(vehicleVinInput.Text,
                    out model, out year, out decodedPlatform))
            {
                MessageBox.Show(this,
                    "This VIN could not be mapped safely to a supported Volvo model/year. Select the model and year manually after checking the car.",
                    "VIN not resolved", MessageBoxButtons.OK,
                    MessageBoxIcon.Warning);
                return;
            }
            vehicleModelChoice.SelectedItem = model;
            vehicleYearChoice.SelectedItem = year;
        }
        else if (!Int32.TryParse(vehicleYearChoice.Text,
                NumberStyles.None, CultureInfo.InvariantCulture, out year) ||
            String.IsNullOrEmpty(model))
        {
            MessageBox.Show(this, "Choose a Volvo model and year first.",
                "Vehicle selection", MessageBoxButtons.OK,
                MessageBoxIcon.Information);
            return;
        }
        VehicleResolution resolved = usedVin ?
            VehicleCatalog.ResolveForDecodedVin(model, year, decodedPlatform) :
            VehicleCatalog.Resolve(model, year);
        currentVehicleResolution = resolved;
        vehicleSummary.Text = resolved.Model + " " +
            resolved.ModelYear.ToString(CultureInfo.InvariantCulture) +
            " · " + resolved.Platform +
            (resolved.Supported ?
                " · HS 6/14 " +
                (resolved.HsCanBaud / 1000).ToString(CultureInfo.InvariantCulture) +
                "k · auxiliary 3/11 " +
                (resolved.AuxCanBaud / 1000).ToString(CultureInfo.InvariantCulture) +
                "k · key type: verify on car" : " · tools unavailable") +
            " · " + resolved.Note;
        if (resolved.Supported && platformTabs != null)
            foreach (TabPage page in platformTabs.TabPages)
                if (page.Text == resolved.Platform.ToString())
                {
                    platformTabs.SelectedTab = page;
                    break;
                }
        SetLaunchEnabled((active == null || active.HasExited) &&
            !AnyExternalModuleOpen());
    }

    private void ShowSelectedVehicleWiring()
    {
        if (currentVehicleResolution == null ||
            String.IsNullOrEmpty(currentVehicleResolution.WiringDiagramRelativePath))
        {
            MessageBox.Show(this, "Apply a supported model and year first.",
                "Wiring reference", MessageBoxButtons.OK,
                MessageBoxIcon.Information);
            return;
        }
        string path = Path.Combine(Application.StartupPath,
            currentVehicleResolution.WiringDiagramRelativePath);
        if (!File.Exists(path))
        {
            MessageBox.Show(this, "The wiring reference is missing:\n" + path,
                "Wiring reference", MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            return;
        }
        try { Process.Start(new ProcessStartInfo(path) { UseShellExecute = true }); }
        catch (Exception error)
        {
            MessageBox.Show(this, "Could not open wiring reference:\n" +
                error.Message, "Wiring reference", MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
        }
    }

    private sealed class Card
    {
        internal readonly string Interface;
        internal readonly string Title;
        internal readonly string Description;
        internal readonly string Note;
        internal readonly Color Accent;
        internal readonly string ButtonText;
        internal readonly Action Run;
        internal readonly string SecondaryButtonText;
        internal readonly Action SecondaryRun;
        internal Card(string iface, string title, string description, string note,
            Color accent, string buttonText, Action run,
            string secondaryButtonText = null, Action secondaryRun = null)
        {
            Interface = iface; Title = title; Description = description; Note = note;
            Accent = accent; ButtonText = buttonText; Run = run;
            SecondaryButtonText = secondaryButtonText; SecondaryRun = secondaryRun;
        }
    }

    private TabPage CreatePage(string name, Card[] cards, int topOffset = 0)
    {
        var page = new TabPage(name) { BackColor = BackColor, AutoScroll = true };
        var stack = new TableLayoutPanel { ColumnCount = 1, RowCount = cards.Length,
            Padding = new Padding(14, 15, 14, 15), Location = new Point(0, topOffset),
            Height = cards.Length * 225 + 30, Width = 915,
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right };
        stack.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));
        for (int i = 0; i < cards.Length; i++)
        {
            stack.RowStyles.Add(new RowStyle(SizeType.Absolute, 225f));
            stack.Controls.Add(CreateCard(cards[i]), 0, i);
        }
        page.Controls.Add(stack);
        page.AutoScrollMinSize = new Size(0, topOffset + stack.Height);
        page.Resize += delegate {
            int width = Math.Max(520, page.ClientSize.Width - 10);
            if (stack.Width != width) stack.Width = width;
        };
        return page;
    }

    private Control CreateP2ModePanel()
    {
        var panel = new Panel { Location = new Point(14, 7), Size = new Size(900, 60),
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            BackColor = Color.FromArgb(235, 243, 251) };
        var label = new Label { Text = "P2 connection", Location = new Point(13, 17),
            AutoSize = true, Font = new Font("Segoe UI", 10f, FontStyle.Bold) };
        p2ModeChoice = new ComboBox { Location = new Point(135, 14), Width = 500,
            DropDownStyle = ComboBoxStyle.DropDownList };
        p2ModeChoice.Items.AddRange(new object[] {
            "Bench Mode (Direct CEM Harness)",
            "OBD2 Mode (In-Car · Ignition OFF Cold-Boot Catch — ESP32 Alone)"
        });
        p2ModeChoice.SelectedIndex = 0;
        var note = new Label { Text = "ESP HS-CAN 6/14 · 500 kbps",
            Location = new Point(650, 17), Size = new Size(225, 32),
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            ForeColor = blue };
        panel.Controls.AddRange(new Control[] { label, p2ModeChoice, note });
        return panel;
    }

    private GroupBox CreateCard(Card card)
    {
        var group = new GroupBox { Text = card.Interface + "  |  " + card.Title,
            Dock = DockStyle.Fill, BackColor = Color.White, ForeColor = ink,
            Font = new Font("Segoe UI", 11f, FontStyle.Bold), Margin = new Padding(0, 0, 0, 13) };
        var description = new Label { Text = card.Description,
            Location = new Point(20, 31), Size = new Size(826, 64),
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            Font = new Font("Segoe UI", 10f), ForeColor = ink };
        var note = new Label { Text = card.Note,
            Location = new Point(20, 104), Size = new Size(826, 45),
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right,
            Font = new Font("Segoe UI", 9f), ForeColor = card.Accent };
        group.Controls.Add(description);
        group.Controls.Add(note);
        group.SizeChanged += delegate {
            int labelWidth = Math.Max(200, group.ClientSize.Width - 42);
            description.Width = labelWidth;
            note.Width = labelWidth;
        };
        if (card.Run != null)
        {
            var button = new Button { Text = card.ButtonText, Location = new Point(20, 156),
                Size = new Size(240, 38), FlatStyle = FlatStyle.System,
                Font = new Font("Segoe UI", 10f) };
            button.Click += delegate { card.Run(); };
            group.Controls.Add(button);
            launchButtons.Add(button);
        }
        else
        {
            group.Controls.Add(new Label { Text = "Unavailable in this build",
                Location = new Point(20, 161), AutoSize = true,
                Font = new Font("Segoe UI", 10f, FontStyle.Italic), ForeColor = amber });
        }
        if (card.SecondaryRun != null)
        {
            var button = new Button { Text = card.SecondaryButtonText,
                Location = new Point(272, 156), Size = new Size(240, 38),
                FlatStyle = FlatStyle.System, Font = new Font("Segoe UI", 10f) };
            button.Click += delegate { card.SecondaryRun(); };
            group.Controls.Add(button);
            localButtons.Add(button);
        }
        return group;
    }

    private static Button LinkButton(string text, int width, Action action)
    {
        var button = new Button { Text = text, Size = new Size(width, 37),
            Margin = new Padding(3, 2, 7, 2), FlatStyle = FlatStyle.System };
        button.Click += delegate { action(); };
        return button;
    }

    private void CheckSavedAccount()
    {
        if (!SuiteAccess.HasSavedAccount)
        {
            status.Text = "Sign in to unlock Volvo Suite tools.";
            SetLaunchEnabled(true);
            return;
        }
        RefreshAccount("Checking your V200 account...");
    }

    private void RefreshAccount(string message)
    {
        RunNetwork(message, delegate {
            try {
                DateTime until = SuiteAccess.CheckEntitlement();
                List<SuiteModule> list = SuiteAccess.GetModulesForVerifiedSession();
                return (object)Tuple.Create(until, list);
            } catch (SuiteSubscriptionInactiveException) {
                return (object)Tuple.Create(DateTime.MinValue, new List<SuiteModule>());
            }
        }, delegate(object value) { AccountReady(
            (Tuple<DateTime, List<SuiteModule>>)value); });
    }

    private void AccountReady(Tuple<DateTime, List<SuiteModule>> result)
    {
        modules.Clear();
        if (result.Item1 == DateTime.MinValue) {
            accessUntil = DateTime.MinValue;
            entitled = false;
            status.Text = "No active Volvo Suite access. Buy a $50 72-hour pass, then select Check access.";
            SetLaunchEnabled(true);
            return;
        }
        foreach (SuiteModule module in result.Item2) modules[module.Id] = module;
        accessUntil = result.Item1;
        entitled = true;
        status.Text = "Access active through " +
            accessUntil.ToLocalTime().ToString("g") +
            ". Install tools if this is your first use.";
        SetLaunchEnabled(true);
    }

    private void ShowSignIn()
    {
        using (var dialog = new Form {
            Text = "V200 account sign in", ClientSize = new Size(420, 345),
            StartPosition = FormStartPosition.CenterParent,
            FormBorderStyle = FormBorderStyle.FixedDialog,
            MaximizeBox = false, MinimizeBox = false,
            Font = new Font("Segoe UI", 10f)
        })
        {
            var emailLabel = new Label { Text = "Email", Location = new Point(20, 19),
                AutoSize = true };
            var email = new TextBox { Location = new Point(20, 43), Width = 380,
                Text = SuiteAccess.RememberedEmail };
            var passwordLabel = new Label { Text = "Password", Location = new Point(20, 83),
                AutoSize = true };
            var password = new TextBox { Location = new Point(20, 107), Width = 380,
                UseSystemPasswordChar = true };
            var confirmLabel = new Label { Text = "Confirm password",
                Location = new Point(20, 147), AutoSize = true };
            var confirm = new TextBox { Location = new Point(20, 171), Width = 380,
                UseSystemPasswordChar = true };
            var showPassword = new CheckBox { Text = "Show password",
                Location = new Point(20, 210), AutoSize = true };
            showPassword.CheckedChanged += delegate {
                password.UseSystemPasswordChar = !showPassword.Checked;
                confirm.UseSystemPasswordChar = !showPassword.Checked;
            };
            var hint = new Label { Location = new Point(20, 239),
                Size = new Size(380, 40), ForeColor = ink };
            var create = new Button { Text = "Create new account",
                Location = new Point(20, 291), Width = 155 };
            var forgot = new Button { Text = "Forgot password?",
                Location = new Point(181, 291), Width = 126 };
            var back = new Button { Text = "Back to sign in",
                Location = new Point(20, 291), Width = 155 };
            var cancel = new Button { Text = "Cancel", Location = new Point(211, 291),
                Width = 86, DialogResult = DialogResult.Cancel };
            var button = new Button { Text = "Sign in", Location = new Point(303, 291),
                Width = 97 };
            string mode = "signin";
            Action updateMode = delegate {
                bool registration = mode == "register";
                bool recovery = mode == "recover";
                dialog.Text = registration ? "Create V200 account" :
                    (recovery ? "Reset V200 password" : "V200 account sign in");
                passwordLabel.Visible = !recovery;
                password.Visible = !recovery;
                confirmLabel.Visible = registration;
                confirm.Visible = registration;
                showPassword.Visible = !recovery;
                create.Visible = mode == "signin";
                forgot.Visible = mode == "signin";
                back.Visible = mode != "signin";
                cancel.Visible = mode != "signin";
                button.Text = registration ? "Create" :
                    (recovery ? "Send link" : "Sign in");
                hint.Text = registration ?
                    "Use at least 8 characters. We will ask you to confirm your email." :
                    (recovery ? "A single-use password reset link will be sent to your email." :
                    "Use your V200 account email and password.");
            };
            create.Click += delegate { mode = "register"; password.Clear(); updateMode(); };
            forgot.Click += delegate { mode = "recover"; password.Clear(); updateMode(); };
            back.Click += delegate {
                mode = "signin"; password.Clear(); confirm.Clear(); updateMode();
            };
            button.Click += delegate {
                string validation = "";
                if (mode == "register")
                    validation = SuiteAccess.RegistrationInputError(
                        email.Text, password.Text, confirm.Text);
                else if (mode == "recover" &&
                    !SuiteAccess.ValidAccountEmail(email.Text))
                    validation = "Enter a valid email address.";
                else if (mode == "signin" &&
                    (String.IsNullOrWhiteSpace(email.Text) ||
                     String.IsNullOrEmpty(password.Text)))
                    validation = "Enter your V200 account email and password.";
                if (validation.Length != 0) {
                    MessageBox.Show(dialog, validation, dialog.Text,
                        MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                dialog.DialogResult = DialogResult.OK;
            };
            dialog.Controls.AddRange(new Control[] {
                emailLabel, email, passwordLabel, password, confirmLabel, confirm,
                showPassword, hint, create, forgot, back, cancel, button
            });
            dialog.AcceptButton = button;
            dialog.CancelButton = cancel;
            updateMode();
            if (dialog.ShowDialog(this) != DialogResult.OK) return;
            string address = email.Text.Trim();
            string secret = password.Text;
            string repeated = confirm.Text;
            password.Clear();
            confirm.Clear();
            try { SuiteAccess.RememberEmail(address); }
            catch (IOException) { /* A storage error must not block sign-in. */ }
            catch (UnauthorizedAccessException) { /* Sign-in can still proceed. */ }
            catch (System.Security.Cryptography.CryptographicException) {
                /* Sign-in can still proceed if Windows cannot protect the email. */
            }
            if (mode == "register") {
                RunNetwork("Creating your V200 account...", delegate {
                    return (object)SuiteAccess.RegisterAccount(address, secret, repeated);
                }, delegate(object value) {
                    if ((bool)value) {
                        RefreshAccount("Checking your new account...");
                    } else {
                        status.Text = "Account request received. Confirm your email, then sign in.";
                        MessageBox.Show(this,
                            "Check your Inbox and Spam for the account confirmation link. After confirming your email, return here and sign in.",
                            "Confirm your V200 account", MessageBoxButtons.OK,
                            MessageBoxIcon.Information);
                    }
                }, true);
                return;
            }
            if (mode == "recover") {
                RunNetwork("Requesting a password reset link...", delegate {
                    SuiteAccess.RequestPasswordReset(address);
                    return (object)true;
                }, delegate(object value) {
                    status.Text = "If that account exists, a password reset link has been sent.";
                    MessageBox.Show(this,
                        "Check your Inbox and Spam for a password reset link. Open the link to set a new password, then sign in here.",
                        "Password reset requested", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                    BeginInvoke((MethodInvoker)delegate { ShowSignIn(); });
                }, true);
                return;
            }
            RunNetwork("Signing in...", delegate {
                SuiteAccess.SignIn(address, secret);
                try {
                    DateTime until = SuiteAccess.CheckEntitlementAfterSignIn();
                    List<SuiteModule> list = SuiteAccess.GetModulesForVerifiedSession();
                    return (object)Tuple.Create(until, list);
                } catch (SuiteSubscriptionInactiveException) {
                    return (object)Tuple.Create(DateTime.MinValue, new List<SuiteModule>());
                }
            }, delegate(object value) { AccountReady(
                (Tuple<DateTime, List<SuiteModule>>)value); });
        }
    }

    private void SignOut()
    {
        if (busy) return;
        SuiteAccess.SignOut();
        entitled = false;
        modules.Clear();
        accessUntil = DateTime.MinValue;
        status.Text = "Signed out. Tools are locked.";
        SetLaunchEnabled(true);
    }

    private void InstallModules()
    {
        if (!entitled) return;
        var list = new List<SuiteModule>(modules.Values);
        RunNetwork("Installing four available tools...", delegate {
            foreach (SuiteModule module in list)
            {
                if (!closing && IsHandleCreated)
                    BeginInvoke((MethodInvoker)delegate {
                        status.Text = "Downloading " + module.Id + "...";
                    });
                SuiteAccess.Install(module);
            }
            return (object)true;
        }, delegate {
            status.Text = "Available tools installed and SHA-256 verified.";
            SetLaunchEnabled(true);
        });
    }

    private void RunNetwork(string message, Func<object> work, Action<object> success,
        bool preserveEntitlementOnError = false)
    {
        if (busy) return;
        busy = true;
        status.Text = message;
        SetLaunchEnabled(false);
        ThreadPool.QueueUserWorkItem(delegate {
            object result = null;
            Exception error = null;
            try { result = work(); }
            catch (Exception caught) { error = caught; }
            if (closing || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                busy = false;
                if (error != null)
                {
                    if (!preserveEntitlementOnError) {
                        entitled = false;
                        modules.Clear();
                    }
                    status.Text = error.Message;
                    SetLaunchEnabled(true);
                    MessageBox.Show(this, error.Message, "Volvo Suite account",
                        MessageBoxButtons.OK, MessageBoxIcon.Information);
                }
                else
                {
                    success(result);
                    SetLaunchEnabled(true);
                }
            });
        });
    }

    private string ResolveP1V200Script(out string workingDir)
    {
        workingDir = null;
        if (!entitled)
        {
            MessageBox.Show(this, "Sign in and check Volvo Suite access first.",
                "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return null;
        }
        string bundledRoot = Path.Combine(Application.StartupPath, @"tools\P1Reader");
        string bundledScript = Path.Combine(bundledRoot, "CEM-Reader-Windows.ps1");
        if (File.Exists(bundledScript))
        {
            workingDir = bundledRoot;
            return bundledScript;
        }
        string installedRoot = ModuleFolder("p1_v200");
        if (installedRoot == null) return null;
        string directScript = Path.Combine(installedRoot, "CEM-Reader-Windows.ps1");
        if (File.Exists(directScript))
        {
            workingDir = installedRoot;
            return directScript;
        }
        string legacyRoot = Path.Combine(installedRoot, "CEM-Reader-Windows-20261129_223534");
        string legacyScript = Path.Combine(legacyRoot, "CEM-Reader-Windows.ps1");
        workingDir = legacyRoot;
        return legacyScript;
    }

    private void LaunchP1()
    {
        string root;
        string script = ResolveP1V200Script(out root);
        if (script == null) return;
        Launch("P1 reader", "powershell.exe",
            "-NoProfile -ExecutionPolicy Bypass -STA -File \"" + script + "\"", root,
            script);
    }

    private void LaunchP3V200()
    {
        string root = ModuleFolder("p3_v200");
        if (root == null) return;
        string exe = Path.Combine(root, "CemV200ReaderLookahead.exe");
        Launch("P3 V200", exe, "", root, exe);
    }

    private sealed class P2ResetOutcome
    {
        internal bool Cancelled;
        internal ulong Part;
        internal string CemType;
        internal string ModuleLabel;
        internal string BrutePacing;
        internal string ConnectionMode;
        internal string RankProfile;
        internal bool CheckpointArchived;
        internal bool CheckpointDiscarded;
        internal string ByteOrder;
    }

    private void ShowP2ResetAndStartDialog()
    {
        if (currentVehicleResolution != null &&
            (currentVehicleResolution.Platform != VolvoPlatform.P2 ||
             !currentVehicleResolution.Supported ||
             currentVehicleResolution.HsCanBaud != 500000))
        {
            MessageBox.Show(this,
                "The selected vehicle does not match the 500 kbps P2 ESP search in this build. " +
                currentVehicleResolution.Note,
                "P2 workflow blocked", MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            return;
        }
        if (!entitled) {
            MessageBox.Show(this, "Sign in and check Volvo Suite access before starting a P2 search.",
                "Access pass required", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        string connectionMode = p2ModeChoice != null && p2ModeChoice.SelectedIndex == 1 ?
            "obd2" : "bench";
        if (busy) return;
        if (AnyExternalModuleOpen() || (active != null && !active.HasExited))
        {
            MessageBox.Show(this, "Close the open ESP monitor or Volvo module window before using the USB COM port.",
                "COM port in use", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        using (var dialog = new Form { Text = "Reset & Start New P2 Search",
            ClientSize = new Size(510, 601), StartPosition = FormStartPosition.CenterParent,
            FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false,
            MinimizeBox = false, Font = new Font("Segoe UI", 10f) })
        {
            var portLabel = new Label { Text = "ESP32-S3 USB COM port", AutoSize = true,
                Location = new Point(20, 18) };
            var ports = new ComboBox { Location = new Point(20, 45), Width = 347,
                DropDownStyle = ComboBoxStyle.DropDownList };
            var refreshButton = new Button { Text = "Refresh", Location = new Point(379, 43),
                Size = new Size(110, 31) };
            Action refreshPorts = delegate {
                string previous = ports.Text;
                string[] names = SerialPort.GetPortNames();
                Array.Sort(names, StringComparer.OrdinalIgnoreCase);
                ports.Items.Clear();
                foreach (string name in names) ports.Items.Add(name);
                if (Array.IndexOf(names, previous) >= 0) ports.SelectedItem = previous;
                else if (Array.IndexOf(names, "COM14") >= 0) ports.SelectedItem = "COM14";
                else if (names.Length > 0) ports.SelectedIndex = names.Length - 1;
            };
            refreshButton.Click += delegate { refreshPorts(); };
            var labelCaption = new Label { Text = "Module label (optional, 17 characters)",
                AutoSize = true, Location = new Point(20, 89) };
            var moduleLabel = new TextBox { Location = new Point(20, 116), Width = 469,
                MaxLength = 17, CharacterCasing = CharacterCasing.Upper };
            var hint = new Label {
                Text = "ESP fingerprint binds a new session when available; otherwise this label is used.",
                AutoSize = true, Location = new Point(20, 148), ForeColor = blue };
            var typeCaption = new Label { Text = "CEM variant label / PIN byte order",
                AutoSize = true, Location = new Point(20, 179) };
            var typeChoice = new ComboBox { Location = new Point(20, 206), Width = 469,
                DropDownStyle = ComboBoxStyle.DropDownList };
            typeChoice.Items.AddRange(new object[] {
                "Auto (ESP part table)",
                "Force CEM-H label (order unchanged)",
                "Force CEM-L label (order unchanged)",
                "Custom six-byte order (changes search)"
            });
            typeChoice.SelectedIndex = 0;
            var orderCaption = new Label { Text = "Custom order: logical PIN byte → wire slot (0–5, each once)",
                AutoSize = true, Location = new Point(20, 244) };
            var orderInput = new TextBox { Location = new Point(20, 270), Width = 469,
                MaxLength = 24, Enabled = false };
            typeChoice.SelectedIndexChanged += delegate {
                orderInput.Enabled = typeChoice.SelectedIndex == 3;
            };
            var profileCaption = new Label { Text = "P2 timing rank profile",
                AutoSize = true, Location = new Point(20, 307) };
            var profileChoice = new ComboBox { Location = new Point(20, 334),
                Width = 469, DropDownStyle = ComboBoxStyle.DropDownList };
            profileChoice.Items.AddRange(new object[] {
                "Standard (default)", "Robust (more rank samples)" });
            profileChoice.SelectedIndex = 0;
            var modeNotice = new Label {
                Text = connectionMode == "obd2" ?
                    "OBD2 AKL: Window down; doors latched; ignition OFF. Use a 13.2–13.6 V maintainer. Connect ESP to OBD pins 6/14. During the 30-second catch, cycle the correct CEM +30 fuse. A battery negative cycle works only if it truly removes CEM +30 power." :
                    "BENCH: Use the direct CEM harness and a regulated supply. Keep the same physical CEM connected through identify, search, and resume.",
                Location = new Point(20, 366), Size = new Size(469, 108),
                Font = new Font("Segoe UI", 9f),
                ForeColor = connectionMode == "obd2" ? amber : blue };
            var resetNotice = new Label {
                Text = "This stops the current P2 search and disarms auto-resume.\nA new run replaces its saved P2 checkpoint.",
                Location = new Point(20, 485), Size = new Size(469, 48),
                ForeColor = ink };
            var startButton = new Button { Text = "Reset & Start New",
                Location = new Point(258, 547), Size = new Size(149, 36) };
            var cancelButton = new Button { Text = "Cancel", Location = new Point(414, 547),
                Size = new Size(75, 36), DialogResult = DialogResult.Cancel };
            string selectedPort = null;
            string selectedLabel = null;
            string selectedCemType = null;
            string selectedRankProfile = null;
            int[] selectedShuffle = null;
            startButton.Click += delegate {
                if (String.IsNullOrEmpty(ports.Text))
                {
                    MessageBox.Show(dialog, "Select the ESP USB COM port, then try again.",
                        "COM port required", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                string entered = moduleLabel.Text.Trim();
                if (!ValidP2ModuleLabel(entered))
                {
                    MessageBox.Show(dialog, "The module label must be exactly 17 characters using A-Z, 0-9, - or _.",
                        "Invalid module label", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
                selectedPort = ports.Text;
                selectedLabel = entered;
                selectedCemType = typeChoice.SelectedIndex == 1 ? "CEM-H" :
                    typeChoice.SelectedIndex == 2 ? "CEM-L" : "";
                selectedRankProfile = profileChoice.SelectedIndex == 1 ?
                    "robust" : "standard";
                if (typeChoice.SelectedIndex == 3 &&
                    !P2ByteOrder.TryParse(orderInput.Text, out selectedShuffle)) {
                    MessageBox.Show(dialog,
                        "Enter six different wire slots from 0 to 5, separated by commas (for example 2,4,5,0,3,1).",
                        "Invalid P2 byte order", MessageBoxButtons.OK,
                        MessageBoxIcon.Warning);
                    return;
                }
                dialog.DialogResult = DialogResult.OK;
            };
            dialog.Controls.AddRange(new Control[] { portLabel, ports, refreshButton,
                labelCaption, moduleLabel, hint, typeCaption, typeChoice,
                orderCaption, orderInput, profileCaption, profileChoice,
                modeNotice, resetNotice,
                startButton, cancelButton });
            dialog.AcceptButton = startButton;
            dialog.CancelButton = cancelButton;
            refreshPorts();
            if (dialog.ShowDialog(this) == DialogResult.OK)
                ExecuteP2ResetAndStart(selectedPort, selectedLabel, selectedCemType,
                    connectionMode, selectedShuffle, selectedRankProfile);
        }
    }

    private static bool ValidP2ModuleLabel(string label)
    {
        if (label.Length == 0) return true;
        if (label.Length != 17) return false;
        foreach (char c in label)
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_')) return false;
        return true;
    }

    private void ExecuteP2ResetAndStart(string portName, string customLabel,
        string requestedCemType, string connectionMode, int[] requestedShuffle,
        string rankProfile)
    {
        VehicleResolution selectedVehicle = currentVehicleResolution;
        if (selectedVehicle != null &&
            (selectedVehicle.Platform != VolvoPlatform.P2 ||
             !selectedVehicle.Supported ||
             selectedVehicle.HsCanBaud != 500000))
        {
            MessageBox.Show(this,
                "The selected vehicle is incompatible with this 500 kbps P2 search. " +
                selectedVehicle.Note, "P2 workflow blocked",
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }
        if (busy) return;
        if (AnyExternalModuleOpen() || (active != null && !active.HasExited))
        {
            MessageBox.Show(this, "Close the open ESP monitor or Volvo module window before using the USB COM port.",
                "COM port in use", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        busy = true;
        status.Text = "Stopping the old P2 search and identifying the live CEM on " + portName + "...";
        SetLaunchEnabled(false);
        ThreadPool.QueueUserWorkItem(delegate {
            P2ResetOutcome outcome = null;
            Exception failure = null;
            try {
                SuiteAccess.CheckEntitlement();
                outcome = ResetAndStartP2OnPort(portName, customLabel,
                    requestedCemType, connectionMode, requestedShuffle,
                    rankProfile, selectedVehicle);
            }
            catch (Exception caught) { failure = caught; }
            if (closing || !IsHandleCreated) return;
            BeginInvoke((MethodInvoker)delegate {
                busy = false;
                SetLaunchEnabled(true);
                if (failure != null)
                {
                    status.Text = "P2 reset failed: " + failure.Message;
                    MessageBox.Show(this, failure.Message, "P2 reset failed",
                        MessageBoxButtons.OK, MessageBoxIcon.Error);
                }
                else if (outcome.Cancelled)
                    status.Text = "P2 reset cancelled. The search was stopped and auto-resume disarmed; its checkpoint was retained.";
                else
                {
                    status.Text = "P2 " + outcome.ConnectionMode.ToUpperInvariant() +
                        " search restarted from 0 for " + outcome.CemType +
                        " part " + outcome.Part + " (" + outcome.ModuleLabel +
                        "). ESP byte order: " + outcome.ByteOrder + "." +
                        " Rank profile: " + outcome.RankProfile + "." +
                        (outcome.CheckpointArchived ?
                        " Previous checkpoint archived under its module session." : "") +
                        (outcome.CheckpointDiscarded ?
                        " Unsupported legacy checkpoint discarded with your confirmation." : "") +
                        (String.IsNullOrEmpty(outcome.BrutePacing) ? "" :
                        " Calibrated brute pacing: " + outcome.BrutePacing + ".");
                    MessageBox.Show(this, "P2 search restarted from 0 (" +
                        outcome.ConnectionMode.ToUpperInvariant() + ").\nCEM type: " +
                        outcome.CemType + "\nLive CEM part: " + outcome.Part +
                        "\nModule label: " + outcome.ModuleLabel +
                        "\nConfirmed ESP byte order: " + outcome.ByteOrder +
                        "\nRank profile: " + outcome.RankProfile +
                        (outcome.CheckpointArchived ?
                        "\nPrevious checkpoint archived for later same-module restore." : "") +
                        (outcome.CheckpointDiscarded ?
                        "\nUnsupported legacy checkpoint discarded with your confirmation." : "") +
                        (String.IsNullOrEmpty(outcome.BrutePacing) ? "" :
                        "\nCalibrated brute pacing: " + outcome.BrutePacing),
                        "P2 search started", MessageBoxButtons.OK, MessageBoxIcon.Information);
                }
            });
        });
    }

    private P2ResetOutcome ResetAndStartP2OnPort(string portName, string customLabel,
        string requestedCemType, string connectionMode, int[] requestedShuffle,
        string rankProfile, VehicleResolution selectedVehicle)
    {
        P2ByteOrder.ProfileIdFor(rankProfile);
        using (var port = new SerialPort(portName, 115200, Parity.None, 8, StopBits.One))
        {
            port.DtrEnable = true;
            port.RtsEnable = false;
            port.NewLine = "\n";
            port.Encoding = Encoding.ASCII;
            port.WriteTimeout = 2000;
            port.Open();
            port.DiscardInBuffer();
            var json = new JavaScriptSerializer();
            Dictionary<string, object> reply = SendP2Command(port, json, "status",
                "{\"op\":\"status\"}", 3000);
            if (!P2PlatformSelected(reply))
            {
                if (JsonBool(reply, "armed"))
                    SendP2Command(port, json, "disarm", "{\"op\":\"disarm\"}", 4000);
                reply = SendP2Command(port, json, "platform",
                    "{\"op\":\"platform\",\"value\":\"p2\"}", 4000);
                CheckP2CommandError(reply, "platform");
                if (!P2PlatformSelected(reply))
                    throw new InvalidOperationException("The ESP did not select the P2 platform.");
            }
            reply = SendP2Command(port, json, "p2stop", "{\"op\":\"p2stop\"}", 20000);
            CheckP2TransportError(reply, "p2stop");
            bool hadPin = JsonBool(reply, "hasPin");
            bool hadCheckpoint = JsonBool(reply, "checkpoint");
            bool stopped = false;
            for (int attempt = 0; attempt < 15; attempt++)
            {
                reply = SendP2Command(port, json, "p2status",
                    "{\"op\":\"p2status\"}", 4000);
                CheckP2TransportError(reply, "p2status");
                hadPin |= JsonBool(reply, "hasPin");
                hadCheckpoint |= JsonBool(reply, "checkpoint");
                if (JsonText(reply, "state") != "stopping" &&
                    JsonText(reply, "state") != "searching" &&
                    JsonText(reply, "search") != "running")
                {
                    stopped = true;
                    break;
                }
                if (attempt < 14) Thread.Sleep(400);
            }
            if (!stopped)
                throw new TimeoutException("The active P2 search did not stop. Its checkpoint was retained.");
            Dictionary<string, object> checkpointBeforeArchive = reply;
            reply = SendP2Command(port, json, "connmode",
                "{\"op\":\"connmode\",\"value\":\"" + connectionMode + "\"}", 4000);
            CheckP2CommandError(reply, "connmode");
            if (JsonText(reply, "connMode") != connectionMode)
                throw new InvalidOperationException("The ESP did not select the requested P2 connection mode.");
            reply = SendP2Command(port, json, "p2identify",
                "{\"op\":\"p2identify\"}", 65000, ReportP2Catch);
            CheckP2CommandError(reply, "p2identify");
            ulong part;
            if (!UInt64.TryParse(JsonText(reply, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0)
                throw new InvalidOperationException("The ESP did not report a valid live P2 CEM part number.");
            VolvoPlatform livePlatform;
            string effectiveProtocol, mismatchMessage;
            if (!VehicleCatalog.VerifyLivePartAgainstSelection(selectedVehicle,
                    part, out livePlatform, out effectiveProtocol,
                    out mismatchMessage))
                throw new InvalidOperationException(mismatchMessage);
            if (selectedVehicle != null &&
                (effectiveProtocol != "P2" ||
                 (livePlatform != VolvoPlatform.Unknown &&
                  livePlatform != VolvoPlatform.P2)))
                throw new InvalidOperationException(
                    "The live CEM identity does not match the selected P2 workflow.");
            int[] identifiedOrder;
            if (!P2ByteOrder.TryEcho(reply, out identifiedOrder))
                throw new InvalidOperationException(
                    "The ESP did not confirm its P2 byte order on Identify. Update the ESP firmware before starting a new search.");
            string offeredRankProfile = JsonText(reply, "rankProfile");
            if (!P2ByteOrder.ConfirmedRankProfile(reply,
                    offeredRankProfile, connectionMode, true))
                throw new InvalidOperationException(
                    "The ESP did not confirm the current P2 rank-profile schema. Update its firmware before replacing a checkpoint.");
            if (!P2ByteOrder.ConfirmedFreshCapability(reply, connectionMode))
                throw new InvalidOperationException(
                    "The ESP did not confirm fresh P2 schema-8 search support. Update its firmware before replacing a checkpoint.");
            bool priorRankPolicy = P2ByteOrder.ConfirmedLegacyRankProfile(
                reply, offeredRankProfile, connectionMode);
            int[] selectedOrder = requestedShuffle ?? identifiedOrder;
            string detectedCemType = JsonText(reply, "cemType");
            if (!ValidP2CemType(detectedCemType))
                throw new InvalidOperationException("The ESP did not report a valid P2 module classification. Update its P2 firmware before resetting the checkpoint.");
            string selectedCemType = SelectP2CemType(detectedCemType,
                requestedCemType);
            string manualLabel = customLabel.Length == 0 ?
                ModuleSessionPaths.NewAutomaticP2ModuleToken() : customLabel;
            if (CemModuleIdentity.HasReservedIdentityPrefix(manualLabel))
                throw new InvalidOperationException(
                    "ID1 and SN1 are reserved for firmware-confirmed identities.");
            string identifiedFingerprint =
                CemModuleIdentity.FingerprintFromReply(reply);
            string previewKey = identifiedFingerprint.Length > 0 ?
                identifiedFingerprint : manualLabel;
            bool fingerprintBound = identifiedFingerprint.Length > 0;
            bool confirmed = false;
            if (closing || !IsHandleCreated)
                throw new OperationCanceledException("The Volvo Suite window closed.");
            Invoke((MethodInvoker)delegate {
                if (closing) return;
                string message = "Live ESP classification: " + detectedCemType +
                    (detectedCemType == "CEM-P2" ? " (L/H not reported)" : "") +
                    "\nSelected byte order: " +
                    (requestedShuffle != null ?
                        "Custom " + P2ByteOrder.Format(requestedShuffle) :
                        requestedCemType.Length == 0 ?
                        "Auto (ESP Identify " + P2ByteOrder.Format(identifiedOrder) + ")" :
                        "ESP Identify " + P2ByteOrder.Format(identifiedOrder) +
                            " (CEM label only)") +
                    "\nConnection: " + connectionMode.ToUpperInvariant() + " via ESP HS-CAN" +
                    (priorRankPolicy ?
                        "\nSaved search policy: LEGACY " +
                        offeredRankProfile.ToUpperInvariant() +
                        " (schema 7; earlier B2 decision)" : "") +
                    "\nNew rank profile: " + rankProfile +
                    " (schema 8)" +
                    "\nLive P2 CEM part: " + part +
                    "\nExpected module key: " + previewKey +
                    (fingerprintBound ?
                        " (two matching 50 96 observations; uniqueness unverified)" :
                        customLabel.Length > 0 ?
                        " (operator label; confirm the same physical CEM on Resume)" :
                        " (automatic session label; this checkpoint cannot Resume without a physical-module label)") +
                    (customLabel.Length > 0 && fingerprintBound ?
                        "\nYour optional label will not replace the observed fingerprint key." : "") +
                    (requestedCemType.Length == 0 ? "" :
                    "\n\nForce CEM-H/L changes the variant label only. Custom six-byte order changes the search order; the ESP must echo its active order.") +
                    "\n\nArchive any saved P2 checkpoint, then start a new search from 0?" +
                    (hadCheckpoint ?
                        " If the ESP confirms an unsupported legacy checkpoint, you will be asked separately before it is discarded." : "") +
                    (hadPin ? "\n\nThe verified PIN record will be archived before FRAM replacement. Press ESP BOOT for the archive when prompted." : "") +
                    "\n\nP3 VIN records and PINs remain untouched.";
                confirmed = MessageBox.Show(this, message, "Confirm P2 reset",
                    MessageBoxButtons.YesNo, MessageBoxIcon.Warning) == DialogResult.Yes;
            });
            if (!confirmed)
            {
                reply = SendP2Command(port, json, "p2stop",
                    "{\"op\":\"p2stop\"}", 20000);
                CheckP2TransportError(reply, "p2stop");
                return new P2ResetOutcome { Cancelled = true };
            }
            if (hadPin) Invoke((MethodInvoker)delegate {
                MessageBox.Show(this,
                    "Press ESP BOOT on the ESP now, then click OK. The verified P2 checkpoint archive must finish within the 30-second reveal window.",
                    "Authorize verified PIN archive", MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
            });
            // Archive the full CRC-checked FRAM state before any fresh start
            // replaces it. A failed archive leaves the old checkpoint intact.
            var archive = new P2CheckpointArchive(SuiteAccess.DataRoot);
            Func<string, string, Dictionary<string, object>> sendArchive =
                delegate(string operation, string command) {
                return SendP2Command(port, json, operation, command, 15000);
            };
            Dictionary<string, object> firstArchivePage = sendArchive(
                "p2archivepage", "{\"op\":\"p2archivepage\",\"page\":0}");
            bool checkpointArchived = false;
            bool checkpointDiscarded = false;
            if (JsonText(firstArchivePage, "op") == "p2archivepage" &&
                JsonText(firstArchivePage, "error") == "p2_archive_mismatch")
            {
                // Only a CRC-loaded legacy record with no part/session binding
                // may be explicitly replaced. A timeout, partial export, or
                // resumable record still fails closed.
                Dictionary<string, object> stopReply = SendP2Command(port, json,
                    "p2stop", "{\"op\":\"p2stop\"}", 20000);
                CheckP2TransportError(stopReply, "p2stop");
                Dictionary<string, object> freshStatus = SendP2Command(port,
                    json, "p2status", "{\"op\":\"p2status\"}", 4000);
                CheckP2TransportError(freshStatus, "p2status");
                if (!hadCheckpoint || hadPin ||
                    !P2CheckpointArchive.CanOfferLegacyDiscard(
                        checkpointBeforeArchive, firstArchivePage, freshStatus))
                    throw new InvalidOperationException(
                        "The P2 checkpoint cannot be archived, and its unchanged legacy state could not be verified. It was retained.");
                bool discardConfirmed = false;
                if (closing || !IsHandleCreated)
                    throw new OperationCanceledException("The Volvo Suite window closed.");
                Invoke((MethodInvoker)delegate {
                    if (closing) return;
                    discardConfirmed = MessageBox.Show(this,
                        "The ESP confirmed an old P2 checkpoint with " +
                        JsonText(freshStatus, "savedAttempts") +
                        " saved attempts. Its journal passed the ESP checksum, but this older format has no module/session binding and cannot be exported or resumed by this version.\n\nDiscard this checkpoint permanently and start a fresh search from 0? P1 and P3 records are unaffected.",
                        "Discard unsupported legacy P2 checkpoint?",
                        MessageBoxButtons.YesNo, MessageBoxIcon.Warning) ==
                        DialogResult.Yes;
                });
                if (!discardConfirmed)
                    return new P2ResetOutcome { Cancelled = true };
                checkpointDiscarded = true;
            }
            else
                checkpointArchived = archive.Capture(sendArchive,
                    firstArchivePage) != null;
            if (hadCheckpoint && !checkpointArchived && !checkpointDiscarded)
                throw new InvalidOperationException(
                    "The ESP reported a checkpoint but did not provide an archivable record.");
            if (closing || !IsHandleCreated)
                throw new OperationCanceledException("The Volvo Suite window closed.");
            Invoke((MethodInvoker)delegate {
                status.Text = "Calibrating P2 speed on the live CEM and starting a new search...";
            });
            string cemTypeField = requestedCemType.Length == 0 ? "" :
                ",\"cemType\":\"" + requestedCemType + "\"";
            string shuffleField = requestedShuffle == null ? "" :
                ",\"p2Shuffle\":[" + P2ByteOrder.Format(requestedShuffle) + "]";
            string discardField = checkpointDiscarded ?
                ",\"discardArchive\":true" : "";
            reply = SendP2Command(port, json, "p2start0",
                "{\"op\":\"p2start0\",\"module\":\"" + manualLabel +
                "\",\"expectedPart\":" + part.ToString(CultureInfo.InvariantCulture) +
                cemTypeField + shuffleField + ",\"rankProfile\":\"" +
                rankProfile + "\",\"force\":true" + discardField + "}",
                150000, ReportP2Catch);
            CheckP2CommandError(reply, "p2start0");
            ulong startedPart;
            string startedCemType = JsonText(reply, "cemType");
            string startedLabel = JsonText(reply, "moduleLabel");
            string startedFingerprint =
                CemModuleIdentity.FingerprintFromReply(reply);
            bool boundFingerprint = startedFingerprint.Length > 0 &&
                startedFingerprint == startedLabel;
            int[] startedOrder = null;
            uint startedSession, startedProfileFingerprint;
            bool orderConfirmed = requestedShuffle != null ?
                P2ByteOrder.Confirmed(reply, requestedShuffle, true) :
                requestedCemType.Length == 0 ?
                P2ByteOrder.Confirmed(reply, identifiedOrder, false) :
                P2ByteOrder.TryEcho(reply, out startedOrder) &&
                    JsonText(reply, "shuffleSource") == "default";
            if (!UInt64.TryParse(JsonText(reply, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out startedPart) || startedPart != part ||
                startedCemType != selectedCemType ||
                JsonText(reply, "connMode") != connectionMode ||
                !P2ByteOrder.ConfirmedRankProfile(reply, rankProfile,
                    connectionMode) ||
                !(boundFingerprint ||
                  String.Equals(startedLabel, manualLabel,
                      StringComparison.Ordinal)) ||
                (identifiedFingerprint.Length > 0 &&
                 startedFingerprint != identifiedFingerprint) ||
                (CemModuleIdentity.HasReservedIdentityPrefix(startedLabel) &&
                 !boundFingerprint) ||
                !orderConfirmed ||
                !UInt32.TryParse(JsonText(reply, "sessionId"), NumberStyles.None,
                    CultureInfo.InvariantCulture, out startedSession) ||
                startedSession == 0 ||
                !UInt32.TryParse(JsonText(reply, "profileFingerprint"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out startedProfileFingerprint) || startedProfileFingerprint == 0 ||
                JsonText(reply, "profileId").Length == 0)
            {
                Dictionary<string, object> stopReply = SendP2Command(port, json, "p2stop",
                    "{\"op\":\"p2stop\"}", 20000);
                CheckP2TransportError(stopReply, "p2stop");
                throw new InvalidOperationException(
                    "The ESP did not confirm the selected CEM identity, session, profile, mode, or byte order. The P2 search was stopped.");
            }
            return new P2ResetOutcome { Part = part, CemType = startedCemType,
                ModuleLabel = startedLabel,
                ConnectionMode = connectionMode,
                RankProfile = rankProfile,
                CheckpointArchived = checkpointArchived,
                CheckpointDiscarded = checkpointDiscarded,
                BrutePacing = JsonText(reply, "brutePacing"),
                ByteOrder = JsonText(reply, "byteOrder").Length > 0 ?
                    JsonText(reply, "byteOrder") :
                    P2ByteOrder.Format(requestedCemType.Length == 0 ?
                        selectedOrder : startedOrder) };
        }
    }

    private static bool ValidP2CemType(string cemType)
    {
        return cemType == "CEM-P2" || cemType == "CEM-L" ||
            cemType == "CEM-H";
    }

    private static string SelectP2CemType(string detectedCemType,
        string requestedCemType)
    {
        if (!ValidP2CemType(detectedCemType) ||
            (requestedCemType.Length != 0 &&
             requestedCemType != "CEM-L" && requestedCemType != "CEM-H"))
            throw new ArgumentException("Invalid P2 CEM selection.");
        return requestedCemType.Length == 0 ?
            detectedCemType : requestedCemType;
    }

    private void ReportP2Catch(int remainingMs)
    {
        if (closing || !IsHandleCreated) return;
        BeginInvoke((MethodInvoker)delegate {
            if (!closing)
                status.Text = "P2 OBD2: catching CEM bootloader on ESP HS-CAN · " +
                    ((Math.Max(0, remainingMs) + 999) / 1000).ToString(
                        CultureInfo.InvariantCulture) + "s remaining. Cycle the CEM +30 fuse now.";
        });
    }

    private static Dictionary<string, object> SendP2Command(SerialPort port,
        JavaScriptSerializer json, string op, string command, int timeoutMs,
        Action<int> catchCountdown = null)
    {
        port.WriteLine(command);
        var clock = Stopwatch.StartNew();
        while (clock.ElapsedMilliseconds < timeoutMs)
        {
            port.ReadTimeout = Math.Max(1, Math.Min(500,
                timeoutMs - (int)clock.ElapsedMilliseconds));
            string line;
            try { line = port.ReadLine(); }
            catch (TimeoutException) { continue; }
            if (!line.TrimStart().StartsWith("{", StringComparison.Ordinal)) continue;
            Dictionary<string, object> reply;
            try { reply = json.Deserialize<Dictionary<string, object>>(line); }
            catch (ArgumentException) { continue; }
            catch (InvalidOperationException) { continue; }
            if (reply != null && JsonText(reply, "op") == "p2catch")
            {
                int remainingMs;
                if (catchCountdown != null && Int32.TryParse(JsonText(reply, "remainingMs"),
                    NumberStyles.Integer, CultureInfo.InvariantCulture, out remainingMs))
                    catchCountdown(remainingMs);
                continue;
            }
            if (reply != null && JsonText(reply, "op") == op) return reply;
        }
        throw new TimeoutException("No " + op + " response arrived from the ESP on " +
            port.PortName + ".");
    }

    private static string JsonText(Dictionary<string, object> reply, string key)
    {
        object value;
        return reply != null && reply.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }

    private static bool JsonBool(Dictionary<string, object> reply, string key)
    {
        object value;
        return reply != null && reply.TryGetValue(key, out value) &&
            value is bool && (bool)value;
    }

    private static bool P2PlatformSelected(Dictionary<string, object> reply)
    {
        // The compact P2 status response in older firmware omits this flag.
        return JsonText(reply, "platform") == "p2" &&
            (!reply.ContainsKey("platformSelected") || JsonBool(reply, "platformSelected"));
    }

    private static void CheckP2CommandError(Dictionary<string, object> reply, string op)
    {
        string error = JsonText(reply, "error");
        if (!String.IsNullOrEmpty(error))
            throw new InvalidOperationException("ESP " + op + " failed: " + error);
    }

    private static void CheckP2TransportError(Dictionary<string, object> reply, string op)
    {
        // A status response can report a previous P2 search error after a
        // successful stop. Protocol errors have no state field.
        if (!reply.ContainsKey("state")) CheckP2CommandError(reply, op);
    }

    private void LaunchEsp(string platform)
    {
        string root = ModuleFolder(platform == "P2" ? "p2_esp" : "p3_esp");
        if (root == null) return;
        string exe = Path.Combine(root, "VolvoP2P3_Turbo_Retest_Preview.exe");
        Launch(platform + " ESP", exe, "", root, exe);
    }

    private void OpenStandaloneMonitor()
    {
        string exe = Path.Combine(Application.StartupPath,
            @"tools\VolvoP2P3Monitor.exe");
        Launch("ESP monitor", exe, "", Path.GetDirectoryName(exe), exe);
    }

    private void ShowCemServiceCenter()
    {
        if (!entitled)
        {
            MessageBox.Show(this,
                "Sign in and check Volvo Suite access before opening CEM tools.",
                "Access required", MessageBoxButtons.OK,
                MessageBoxIcon.Information);
            return;
        }
        if (busy || AnyExternalModuleOpen() ||
            (active != null && !active.HasExited))
        {
            MessageBox.Show(this,
                "Close the current Volvo module or ESP monitor first.",
                "One workflow at a time", MessageBoxButtons.OK,
                MessageBoxIcon.Information);
            return;
        }
        RunNetwork("Checking access before CEM Service Center...",
            delegate { return (object)SuiteAccess.CheckEntitlement(); },
            delegate(object value) {
                accessUntil = (DateTime)value;
                VehicleResolution selected = currentVehicleResolution;
                bool openTool;
                using (var dialog = new CemServiceCenterDialog(selected))
                    openTool = dialog.ShowDialog(this) == DialogResult.OK;
                if (!openTool || selected == null) return;
                if (selected.Platform == VolvoPlatform.P1) LaunchP1();
                else if (selected.Platform == VolvoPlatform.P2)
                {
                    if (selected.HsCanBaud == 250000)
                        OpenP2V200Helper();
                    else if (selected.HsCanBaud == 500000)
                        OpenIntegratedEspMonitor("P2");
                }
                else if (selected.Platform == VolvoPlatform.P3)
                    LaunchP3V200();
            });
    }

    private void OpenIntegratedEspMonitor(string platform)
    {
        if (AnyExternalModuleOpen() || (active != null && !active.HasExited)) {
            MessageBox.Show(this, "Close the other Volvo module or ESP monitor first.",
                "One workflow at a time", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        RunNetwork("Checking access before opening the live monitor...",
            delegate { return (object)SuiteAccess.CheckEntitlement(); },
            delegate(object value) {
                accessUntil = (DateTime)value;
                string p1HandoffPin = null;
                using (var dialog = new EspMonitorDialog(platform,
                    delegate { BeginInvoke((MethodInvoker)delegate {
                        ShowP2ResetAndStartDialog();
                    }); })) {
                    dialog.ShowDialog(this);
                    p1HandoffPin = dialog.TakeP1HandoffPin();
                }
                if (!String.IsNullOrEmpty(p1HandoffPin)) {
                    p1ClipboardPin = p1HandoffPin;
                    string v200Root;
                    string v200Script = ResolveP1V200Script(out v200Root);
                    if (v200Root == null || String.IsNullOrEmpty(v200Script) || !File.Exists(v200Script)) {
                        ClearP1HandoffClipboard();
                        if (v200Root != null)
                            MessageBox.Show(this, "Installed P1 V200 reader is incomplete.",
                                "P1 V200 handoff", MessageBoxButtons.OK,
                                MessageBoxIcon.Warning);
                        return;
                    }
                    p1ClipboardTimer.Interval = 60000;
                    p1ClipboardTimer.Start();
                    LaunchP1();
                    MessageBox.Show(this,
                        "Verified P1 PIN copied for 60 seconds. In the V200 reader, " +
                        "select Known PIN and paste. The clipboard clears automatically " +
                        "if it still contains this PIN.",
                        "P1 V200 handoff", MessageBoxButtons.OK,
                        MessageBoxIcon.Information);
                }
            });
    }

    private void ClearP1HandoffClipboard()
    {
        p1ClipboardTimer.Stop();
        if (String.IsNullOrEmpty(p1ClipboardPin)) return;
        try {
            if (Clipboard.ContainsText(TextDataFormat.UnicodeText) &&
                String.Equals(Clipboard.GetText(TextDataFormat.UnicodeText),
                    p1ClipboardPin, StringComparison.Ordinal))
                Clipboard.Clear();
            p1ClipboardPin = null;
        } catch (System.Runtime.InteropServices.ExternalException) {
            p1ClipboardTimer.Interval = 5000;
            p1ClipboardTimer.Start();
        }
    }

    private void OpenP2V200Helper()
    {
        if (p2ModeChoice != null && p2ModeChoice.SelectedIndex == 1) {
            MessageBox.Show(this, "The optional V200 P2 helper is for known-PIN bench verification. Select the ESP P2 workflow for ignition-OFF OBD2 cold-boot catch.",
                "Use the ESP P2 workflow", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        if (AnyExternalModuleOpen() || (active != null && !active.HasExited)) {
            MessageBox.Show(this, "Close the other Volvo module before using the V200.",
                "One workflow at a time", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        string helper = Path.Combine(Application.StartupPath, @"tools\V200P2Host.exe");
        if (!File.Exists(helper)) {
            MessageBox.Show(this, "The V200 P2 helper is missing from this installation.",
                "P2 V200", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return;
        }
        RunNetwork("Checking access before P2 V200...",
            delegate { return (object)SuiteAccess.CheckEntitlement(); },
            delegate(object value) {
                accessUntil = (DateTime)value;
                using (var dialog = new V200P2Dialog(helper)) dialog.ShowDialog(this);
            });
    }

    private string ModuleFolder(string id)
    {
        SuiteModule module;
        if (!entitled || !modules.TryGetValue(id, out module))
        {
            MessageBox.Show(this, "Sign in and install the available tools first.",
                "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return null;
        }
        string folder = SuiteAccess.InstalledPath(module);
        if (!Directory.Exists(folder))
        {
            MessageBox.Show(this, "This tool is not installed. Choose Install available tools.",
                "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return null;
        }
        return folder;
    }

    private void Launch(string name, string program, string args, string workingDirectory,
        string required)
    {
        if (active != null && !active.HasExited)
        {
            MessageBox.Show(this, "Close " + activeName + " before opening another workflow.",
                "One workflow at a time", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        if (AnyExternalModuleOpen())
        {
            MessageBox.Show(this, "A Volvo module window is already open. Close it before opening another.",
                "One workflow at a time", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        if (!File.Exists(required))
        {
            MessageBox.Show(this, "Module file is missing:\n" + required,
                "Incomplete Volvo Suite folder", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return;
        }
        RunNetwork("Checking access before " + name + "...",
            delegate { return SuiteAccess.CheckEntitlement(); },
            delegate(object result) {
                accessUntil = (DateTime)result;
                StartModule(name, program, args, workingDirectory);
            });
    }

    private void StartModule(string name, string program, string args, string workingDirectory)
    {
        try {
            var info = new ProcessStartInfo(program, args) { WorkingDirectory = workingDirectory,
                UseShellExecute = false, CreateNoWindow = false };
            info.EnvironmentVariables["VOLVOSUITE_CORE_EXE"] = Application.ExecutablePath;
            var process = new Process { StartInfo = info, EnableRaisingEvents = true };
            process.Exited += delegate {
                if (!closing && IsHandleCreated)
                    BeginInvoke((MethodInvoker)delegate { ModuleExited(process); });
            };
            if (!process.Start()) throw new InvalidOperationException("The module did not start.");
            active = process;
            activeName = name;
            status.Text = name + " is open. Close its window before choosing another workflow.";
            SetLaunchEnabled(false);
        } catch (Exception error) {
            MessageBox.Show(this, "Could not open " + name + ":\n" + error.Message,
                "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    private void ModuleExited(Process process)
    {
        if (active != process) return;
        string name = activeName;
        active = null;
        activeName = "";
        process.Dispose();
        status.Text = name + " closed. Access valid until " +
            accessUntil.ToLocalTime().ToString("g") + ".";
        SetLaunchEnabled(true);
    }

    private void SetLaunchEnabled(bool enabled)
    {
        bool vehicleAllowsTools = currentVehicleResolution == null ||
            currentVehicleResolution.Supported;
        bool workflowIdle = active == null || active.HasExited;
        foreach (Button button in launchButtons)
            button.Enabled = enabled && entitled && !busy &&
                vehicleAllowsTools && workflowIdle;
        foreach (Button button in localButtons)
            button.Enabled = !busy;
        if (installButton != null) installButton.Enabled = enabled && entitled && !busy;
        if (signInButton != null) signInButton.Enabled = enabled && !busy;
        if (signOutButton != null) signOutButton.Enabled = enabled && !busy &&
            SuiteAccess.HasSavedAccount;
        if (checkButton != null) checkButton.Enabled = enabled && !busy &&
            SuiteAccess.HasSavedAccount;
        if (resetCheckoutButton != null) {
            resetCheckoutButton.Visible = SuiteAccess.HasSavedAccount && !entitled;
            resetCheckoutButton.Enabled = enabled && !busy &&
                SuiteAccess.HasSavedAccount && !entitled;
        }
    }

    private static bool AnyExternalModuleOpen()
    {
        string[] names = { "CemV200ReaderLookahead", "VolvoP2P3_Turbo_Retest_Preview",
            "VolvoP2P3AutoPreview", "VolvoP2P3Monitor" };
        foreach (string name in names)
        {
            Process[] processes = Process.GetProcessesByName(name);
            if (processes.Length > 0)
            {
                foreach (Process p in processes) p.Dispose();
                return true;
            }
        }
        return false;
    }

    private static bool TermsAccepted()
    {
        try { return SuiteAccess.ReadProtectedEmail(TermsFile) == TermsVersion; }
        catch (IOException) { return false; }
        catch (UnauthorizedAccessException) { return false; }
        catch (CryptographicException) { return false; }
    }

    private bool ShowTerms(bool firstRun)
    {
        using (var dialog = new Form { Text = "Commercial terms & bench/OBD2 safety",
            ClientSize = new Size(650, 515), MinimumSize = new Size(550, 450),
            StartPosition = FormStartPosition.CenterParent,
            Font = new Font("Segoe UI", 10f) })
        {
            var terms = new TextBox { Multiline = true, ReadOnly = true,
                ScrollBars = ScrollBars.Vertical, Dock = DockStyle.Fill,
                BackColor = Color.White, BorderStyle = BorderStyle.FixedSingle,
                Text = "VOLVO SUITE COMMERCIAL TERMS & SAFETY\r\n\r\n" +
                "Use these tools only on vehicles you own or are authorized to service. " +
                "Professional locksmiths must verify vehicle ownership and customer authorization before using PIN, memory, unlock, or programming functions.\r\n\r\n" +
                "BENCH MODE: Use a regulated 12.2 V–13.8 V bench supply and the correct isolated CEM harness. Turn power off before changing CAN wiring.\r\n\r\n" +
                "OBD2 MODE: Use a 13.2 V–13.6 V battery maintainer. Leave ignition OFF, latch the doors, and keep a window down. " +
                "Connect the ESP HS-CAN interface to standard OBD pins 6/14. Cycle the correct CEM +30 fuse only during the bounded cold-boot catch; a battery negative cycle must actually remove CEM +30 power. " +
                "Do not hot-swap a CEM, V200, ESP32-S3, or CAN leads while the system is armed or searching.\r\n\r\n" +
                "Stop and investigate bus errors or unexpected traffic. A firmware update must be performed with the search idle, CEM power off, and CAN disconnected.\r\n\r\n" +
                "New access passes cost $50 USD and provide 72 hours of use across unlimited VINs from verified payment. They are one-time purchases and do not renew automatically. " +
                "Offline access requires a fresh online entitlement check within the previous 72 hours and always ends when the paid period ends.\r\n\r\n" +
                "The software is supplied AS IS, without a guarantee of uninterrupted operation or suitability for a particular vehicle. " +
                "To the extent permitted by applicable law, the provider's total liability is limited to the amount paid for the affected access period. " +
                "This limit does not restrict rights that cannot legally be excluded.\r\n\r\n" +
                "By accepting, you confirm that you will follow these authorization and safety requirements."
            };
            var actions = new Panel { Dock = DockStyle.Bottom, Height = 89,
                BackColor = Color.FromArgb(246, 249, 252) };
            var acceptBox = new CheckBox { Text = "I understand and accept these terms",
                Location = new Point(15, 9), AutoSize = true,
                Checked = !firstRun };
            var accept = new Button { Text = firstRun ? "Accept & continue" : "Close",
                Size = new Size(150, 34), Anchor = AnchorStyles.Right | AnchorStyles.Bottom,
                Location = new Point(405, 47) };
            var decline = new Button { Text = firstRun ? "Exit" : "Cancel",
                Size = new Size(74, 34), Anchor = AnchorStyles.Right | AnchorStyles.Bottom,
                Location = new Point(563, 47), DialogResult = DialogResult.Cancel };
            accept.Click += delegate {
                if (firstRun && !acceptBox.Checked) {
                    MessageBox.Show(dialog, "Select the acceptance checkbox to continue.",
                        "Terms & safety", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                if (firstRun) {
                    try { SuiteAccess.WriteProtectedEmail(TermsFile, TermsVersion); }
                    catch (Exception error) {
                        MessageBox.Show(dialog, "Could not save terms acceptance: " + error.Message,
                            "Terms & safety", MessageBoxButtons.OK, MessageBoxIcon.Error);
                        return;
                    }
                }
                dialog.DialogResult = DialogResult.OK;
            };
            actions.Controls.AddRange(new Control[] { acceptBox, accept, decline });
            dialog.Controls.Add(terms);
            dialog.Controls.Add(actions);
            dialog.AcceptButton = accept;
            dialog.CancelButton = decline;
            return dialog.ShowDialog(this) == DialogResult.OK;
        }
    }

    private void ShowEspFlashDialog()
    {
        if (busy || (active != null && !active.HasExited) || AnyExternalModuleOpen()) {
            MessageBox.Show(this, "Close the active Volvo tool or ESP monitor before using its COM port.",
                "COM port in use", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        using (var dialog = new EspFlashDialog()) dialog.ShowDialog(this);
    }

    private void OpenAndroidPage()
    {
        string url = SuiteAccess.DownloadPage;
        Uri parsed;
        if (!Uri.TryCreate(url, UriKind.Absolute, out parsed) || parsed.Scheme != "https")
        {
            MessageBox.Show(this, "Android download page is not configured. Use Save bundled APK instead.",
                "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        try { Process.Start(new ProcessStartInfo(parsed.AbsoluteUri) { UseShellExecute = true }); }
        catch (Exception error) { MessageBox.Show(this, error.Message, "Open download page"); }
    }

    private void OpenSubscription()
    {
        RunNetwork("Preparing account-linked PayPal checkout...",
            delegate { return (object)SuiteAccess.BeginSubscriptionCheckout(); },
            delegate(object value) {
                try {
                    Process.Start(new ProcessStartInfo((string)value) {
                        UseShellExecute = true });
                    status.Text = "One-time PayPal checkout opened. Return here after payment.";
                } catch (Exception error) {
                    status.Text = "PayPal checkout link could not be opened.";
                    MessageBox.Show(this, error.Message, "PayPal checkout");
                }
            });
    }

    private void ResetPendingCheckout()
    {
        if (busy || entitled || !SuiteAccess.HasSavedAccount) return;
        if (MessageBox.Show(this,
            "Check this account's PayPal checkout now? If its approval link is still open, Volvo Suite will reopen that link. Expired checkouts can be cleared. Active paid access will not be canceled.",
            "Reset pending PayPal checkout", MessageBoxButtons.YesNo,
            MessageBoxIcon.Question) != DialogResult.Yes) return;
        RunNetwork("Checking live entitlement and pending PayPal checkout...",
            delegate { return (object)SuiteAccess.ResetPendingCheckout(); },
            delegate(object value) {
                var result = (CheckoutResetResult)value;
                if (result.Status == "active" || result.Status == "activated") {
                    status.Text = "Paid access is active. Nothing was reset.";
                    RefreshAccount("Refreshing active Volvo Suite access...");
                } else if (result.Status == "pending" ||
                           result.Status == "pending_reopen") {
                    try {
                        Process.Start(new ProcessStartInfo(result.ApprovalUrl) {
                            UseShellExecute = true });
                        status.Text = "Your existing PayPal approval page is open. Return here after payment, then select Check access.";
                    } catch (Exception error) {
                        status.Text = "Your PayPal approval is still open, but the browser could not launch.";
                        MessageBox.Show(this, error.Message, "PayPal checkout");
                    }
                } else if (result.Status == "reset") {
                    status.Text = "Expired pending checkout cleared. You can start a new PayPal checkout.";
                } else {
                    status.Text = "No pending PayPal checkout. You can buy a pass when ready.";
                }
            }, true);
    }

    private void OpenDiyGuide()
    {
        string path = Path.Combine(Application.StartupPath, @"DIY\README.md");
        if (!File.Exists(path)) return;
        try { Process.Start(new ProcessStartInfo(path) { UseShellExecute = true }); }
        catch (Exception error) { MessageBox.Show(this, error.Message, "DIY guide"); }
    }

    private void SaveAndroidApk()
    {
        string source = Path.Combine(Application.StartupPath, @"downloads\VolvoSuite.apk");
        if (!File.Exists(source))
        {
            MessageBox.Show(this, "The combined Android APK has not been added to this folder yet. Open the Android download page for the current build.",
                "Volvo Suite", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        using (var picker = new SaveFileDialog { Title = "Save Android Volvo Suite APK",
            Filter = "Android app (*.apk)|*.apk", FileName = "VolvoSuite.apk" })
        {
            if (picker.ShowDialog(this) != DialogResult.OK) return;
            File.Copy(source, picker.FileName, true);
            status.Text = "Android APK saved to " + picker.FileName;
        }
    }

    private void OpenGuide()
    {
        string path = Path.Combine(Application.StartupPath, "README.md");
        if (!File.Exists(path)) return;
        try { Process.Start(new ProcessStartInfo(path) { UseShellExecute = true }); }
        catch (Exception error) { MessageBox.Show(this, error.Message, "Open setup guide"); }
    }
}
