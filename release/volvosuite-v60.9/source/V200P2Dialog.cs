// Native Autel V200 P2 bench helper UI. No J2534 pin-mux or OBD2 routing is attempted.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using System.Web.Script.Serialization;

internal sealed class V200P2Dialog : Form
{
    private readonly string helper;
    private readonly Label result = new Label();
    private readonly TextBox pin = new TextBox();
    private readonly Button identify = new Button();
    private readonly Button verify = new Button();
    private readonly Button exit = new Button();
    private bool busy;
    private readonly JavaScriptSerializer json = new JavaScriptSerializer();

    internal V200P2Dialog(string helperPath)
    {
        helper = helperPath;
        Text = "P2 CEM | V200 Bench helper";
        ClientSize = new Size(600, 350);
        MinimumSize = new Size(520, 330);
        StartPosition = FormStartPosition.CenterParent;
        Font = new Font("Segoe UI", 10f);
        var introduction = new Label { Text =
            "Connect the native-driver V200 to an isolated P2 CEM HS-CAN bench harness at 500 kbps. " +
            "This helper does not use the unverified OBD2 LS-CAN pin mux.",
            Location = new Point(20, 18), Size = new Size(555, 54),
            Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right };
        identify.Text = "Identify live CEM";
        identify.Location = new Point(20, 85);
        identify.Size = new Size(174, 35);
        identify.Click += delegate { Run("--identify", null); };
        var pinLabel = new Label { Text = "Known 12-digit BCD PIN", AutoSize = true,
            Location = new Point(20, 142) };
        pin.Location = new Point(20, 169);
        pin.Size = new Size(220, 30);
        pin.MaxLength = 12;
        pin.UseSystemPasswordChar = true;
        verify.Text = "Verify / unlock";
        verify.Location = new Point(252, 166);
        verify.Size = new Size(174, 35);
        verify.Click += delegate {
            string code = pin.Text.Trim();
            pin.Clear();
            if (code.Length != 12) {
                MessageBox.Show(this, "Enter exactly 12 decimal digits.", "Known PIN",
                    MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }
            foreach (char c in code) if (c < '0' || c > '9') {
                MessageBox.Show(this, "Use decimal BCD digits 0–9 only.", "Known PIN",
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            Run("--verify-stdin", code);
        };
        exit.Text = "Send FF C8 / wake";
        exit.Location = new Point(20, 224);
        exit.Size = new Size(174, 35);
        exit.Click += delegate { Run("--exit", null); };
        result.Text = "Ready. Identify reports the live part; CEM-L/H is an operator-selected label.";
        result.Location = new Point(20, 281);
        result.Size = new Size(555, 47);
        result.Anchor = AnchorStyles.Left | AnchorStyles.Right | AnchorStyles.Bottom;
        Controls.AddRange(new Control[] { introduction, identify, pinLabel, pin,
            verify, exit, result });
        FormClosing += delegate(object sender, FormClosingEventArgs e) {
            if (busy) {
                e.Cancel = true;
                MessageBox.Show(this, "Wait for the current V200 operation and bus exit to finish.",
                    "V200 busy", MessageBoxButtons.OK, MessageBoxIcon.Information);
            }
        };
    }

    private void Run(string operation, string knownPin)
    {
        if (busy) return;
        busy = true;
        identify.Enabled = verify.Enabled = exit.Enabled = false;
        result.Text = operation == "--identify" ? "Identifying the live CEM..." :
            operation == "--verify-stdin" ? "Checking known PIN in fresh CEM sessions..." :
            "Sending the P2 bus exit sequence...";
        ThreadPool.QueueUserWorkItem(delegate {
            string summary = "";
            Exception failure = null;
            try { summary = Execute(operation, knownPin); }
            catch (Exception error) { failure = error; }
            if (!IsHandleCreated || IsDisposed) return;
            BeginInvoke((MethodInvoker)delegate {
                busy = false;
                identify.Enabled = verify.Enabled = exit.Enabled = true;
                result.Text = failure == null ? summary : failure.Message;
                result.ForeColor = failure == null ? Color.FromArgb(20, 113, 69) : Color.DarkRed;
                if (failure != null) MessageBox.Show(this, failure.Message,
                    "P2 V200", MessageBoxButtons.OK, MessageBoxIcon.Error);
            });
        });
    }

    private string Execute(string operation, string knownPin)
    {
        var info = new ProcessStartInfo(helper, operation) {
            WorkingDirectory = Path.GetDirectoryName(helper), UseShellExecute = false,
            CreateNoWindow = true, RedirectStandardInput = knownPin != null,
            RedirectStandardOutput = true, RedirectStandardError = true
        };
        using (var process = new Process { StartInfo = info }) {
            if (!process.Start()) throw new IOException("Could not start the V200 helper.");
            if (knownPin != null) {
                process.StandardInput.WriteLine(knownPin);
                process.StandardInput.Close();
            }
            if (!process.WaitForExit(90000)) {
                process.Kill();
                throw new TimeoutException("V200 operation timed out. Check CEM power and use FF C8 / wake before disconnecting.");
            }
            string output = process.StandardOutput.ReadToEnd();
            string errors = process.StandardError.ReadToEnd();
            string identity = "";
            bool verified = false;
            bool exitSent = false;
            string reason = "";
            foreach (string line in output.Split(new[] { '\r', '\n' },
                StringSplitOptions.RemoveEmptyEntries)) {
                Dictionary<string, object> row;
                try { row = json.Deserialize<Dictionary<string, object>>(line); }
                catch (ArgumentException) { continue; }
                catch (InvalidOperationException) { continue; }
                if (row == null) continue;
                string evt = JsonText(row, "event");
                if (evt == "identity") identity = "Live CEM: " + JsonText(row, "cemType") +
                    " part " + JsonText(row, "part") + ".";
                if (evt == "result" && JsonText(row, "status") == "verified") verified = true;
                if (evt == "exit" && JsonText(row, "status") == "sent") exitSent = true;
                if (evt == "error") reason = JsonText(row, "reason");
            }
            if (process.ExitCode != 0)
                throw new IOException(String.IsNullOrEmpty(reason) ?
                    (String.IsNullOrWhiteSpace(errors) ? "V200 helper failed with code " +
                        process.ExitCode + "." : errors.Trim()) : reason);
            if (operation == "--identify" && !String.IsNullOrEmpty(identity)) return identity;
            if (operation == "--verify-stdin" && verified)
                return "Known PIN verified by two fresh-session accepted replies. " + identity;
            if (operation == "--exit" && exitSent) return "FF C8 bus exit/wake sent.";
            throw new InvalidDataException("The V200 helper completed without the expected result event.");
        }
    }

    private static string JsonText(Dictionary<string, object> row, string key)
    {
        object value;
        return row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }
}
