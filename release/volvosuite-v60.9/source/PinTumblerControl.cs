using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.Windows.Forms;

namespace VolvoSuiteVisuals
{
    // UI-only animation. Hardware polls remain at their normal interval.
    public sealed class PinTumblerControl : Control
    {
        private readonly Timer animation = new Timer();
        private readonly Stopwatch clock = Stopwatch.StartNew();
        private string platform = "P2";
        private string identity = "Waiting for CEM";
        private string topology = "BENCH";
        private string phase = "IDLE";
        private string pacingBadge = "";
        private string timingTitle = "ETA TO PIN";
        private string liveHex = "";
        private string dumpHex = "";
        private int lockedMask;
        private int activeMask;
        private int rankConf;
        private long candidate;
        private double rate;
        private long sampledAt;
        private bool running;
        private bool statusUnknown;
        private TimingReadout timing;
        private long timingSampleAt;

        public PinTumblerControl()
        {
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                     ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
            BackColor = Color.FromArgb(18, 26, 36);
            ForeColor = Color.FromArgb(226, 236, 245);
            MinimumSize = new Size(610, 310);
            Size = new Size(900, 320);
            animation.Interval = 16;
            animation.Tick += delegate { Invalidate(); };
        }

        public void SetP2(string moduleType, string part, string connMode,
            string phaseName, bool isRunning, double attemptsPerSecond,
            int locked, int active, int confidence, string usbLiveHex)
        {
            platform = "P2";
            identity = (String.IsNullOrEmpty(moduleType) ? "CEM" : moduleType) +
                (String.IsNullOrEmpty(part) ? "" : " · " + part);
            SetCommon(connMode, phaseName, isRunning, attemptsPerSecond);
            lockedMask = locked & 0x3f;
            activeMask = active & 0x3f;
            rankConf = Math.Max(0, Math.Min(100, confidence));
            liveHex = IsHex12(usbLiveHex) ? usbLiveHex.ToUpperInvariant() : "";
            dumpHex = "";
            sampledAt = clock.ElapsedMilliseconds;
            Invalidate();
        }

        public void SetDumpHex(byte[] bytes)
        {
            if (bytes == null || bytes.Length == 0) { dumpHex = ""; Invalidate(); return; }
            int start = Math.Max(0, bytes.Length - 16);
            var text = new System.Text.StringBuilder(3 * (bytes.Length - start));
            for (int i = start; i < bytes.Length; i++) {
                if (i > start) text.Append(' ');
                text.Append(bytes[i].ToString("X2", CultureInfo.InvariantCulture));
            }
            dumpHex = text.ToString();
            Invalidate();
        }

        public void SetP1(string part, string connMode, string phaseName,
            bool isRunning, double attemptsPerSecond, int locked, int active,
            int confidence, string usbLiveHex)
        {
            platform = "P1";
            identity = "CEM" + (String.IsNullOrEmpty(part) ? "" : " · " + part);
            SetCommon(connMode, phaseName, isRunning, attemptsPerSecond);
            lockedMask = locked & 0x3f;
            activeMask = active & 0x3f;
            if (isRunning && String.Equals(phaseName, "SWEEP",
                StringComparison.OrdinalIgnoreCase)) activeMask |= 0x30;
            rankConf = Math.Max(0, Math.Min(100, confidence));
            liveHex = IsHex12(usbLiveHex) ? usbLiveHex.ToUpperInvariant() : "";
            if (!phase.StartsWith("READING", StringComparison.Ordinal)) dumpHex = "";
            sampledAt = clock.ElapsedMilliseconds;
            Invalidate();
        }

        public void SetP3(string vin, string connMode, string state,
            bool isRunning, double attemptsPerSecond, long next)
        {
            platform = "P3";
            identity = String.IsNullOrEmpty(vin) ? "CEM" : vin;
            SetCommon(connMode, state, isRunning, attemptsPerSecond);
            candidate = Math.Max(0, next);
            lockedMask = 0;
            activeMask = isRunning ? 0x3ff : 0;
            rankConf = 0;
            liveHex = "";
            dumpHex = "";
            sampledAt = clock.ElapsedMilliseconds;
            Invalidate();
        }

        public void SetDisconnected()
        {
            running = false;
            statusUnknown = false;
            animation.Stop();
            phase = "DISCONNECTED";
            rate = 0;
            liveHex = "";
            dumpHex = "";
            lockedMask = 0;
            activeMask = 0;
            timing = null;
            Invalidate();
        }

        public void SetStatusUnknown()
        {
            // Losing USB status does not establish that the on-chip search stopped.
            running = false;
            statusUnknown = true;
            animation.Stop();
            phase = "SEARCH STATE UNKNOWN";
            rate = 0;
            activeMask = 0;
            timing = null;
            Invalidate();
        }

        public void SetTiming(TimingReadout readout)
        {
            timing = readout;
            timingSampleAt = clock.ElapsedMilliseconds;
            Invalidate();
        }

        public void SetTimingTitle(string title)
        {
            timingTitle = String.IsNullOrEmpty(title) ? "ETA TO PIN" : title;
            Invalidate();
        }

        public void SetPacingBadge(string badge)
        {
            pacingBadge = badge ?? "";
            Invalidate();
        }

        private void SetCommon(string connMode, string phaseName, bool isRunning,
            double attemptsPerSecond)
        {
            topology = String.Equals(connMode, "obd2", StringComparison.OrdinalIgnoreCase)
                ? "OBD2" : "BENCH";
            phase = String.IsNullOrEmpty(phaseName) ? "IDLE" : phaseName.ToUpperInvariant();
            rate = Math.Max(0, attemptsPerSecond);
            running = isRunning;
            statusUnknown = false;
            animation.Enabled = running && Visible;
        }

        protected override void OnVisibleChanged(EventArgs e)
        {
            base.OnVisibleChanged(e);
            animation.Enabled = running && Visible;
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing) animation.Dispose();
            base.Dispose(disposing);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.Clear(BackColor);
            int width = ClientSize.Width;
            if (width < 100) return;
            DrawText(g, statusUnknown ? "USB LINK LOST · RECONNECT TO CONFIRM" :
                "LIVE PIN SEARCH", new Font(Font.FontFamily, 10f, FontStyle.Bold),
                Color.FromArgb(118, 158, 181), new Rectangle(20, 13, width - 40, 24), false);
            if (pacingBadge.Length > 0)
                DrawText(g, pacingBadge, new Font(Font.FontFamily, 8f, FontStyle.Bold),
                    Color.FromArgb(79, 208, 221), new Rectangle(width - 270, 13, 250, 24), true);
            DrawText(g, platform + " " + identity, new Font(Font.FontFamily, 13f, FontStyle.Bold),
                ForeColor, new Rectangle(20, 38, width - 180, 30), false);
            DrawText(g, statusUnknown ? "ESP SEARCH STATE UNKNOWN" :
                topology + "  ·  " + phase + "  ·  " +
                rate.ToString("N0", CultureInfo.InvariantCulture) + "/s",
                new Font(Font.FontFamily, 9f, FontStyle.Bold), Color.FromArgb(79, 208, 221),
                new Rectangle(20, 69, width - 40, 24), false);

            int digits = platform == "P2" || platform == "P1" ? 6 : 10;
            int gap = digits == 6 ? 10 : 5;
            int tileWidth = Math.Max(25, (width - 40 - gap * (digits - 1)) / digits);
            int top = 102;
            long advance = running ? (long)Math.Max(0, (clock.ElapsedMilliseconds - sampledAt)
                * rate / 1000.0) : 0;
            string p3Digits = (candidate + advance).ToString("D10", CultureInfo.InvariantCulture);
            if (p3Digits.Length > 10) p3Digits = p3Digits.Substring(p3Digits.Length - 10);
            for (int i = 0; i < digits; i++)
            {
                bool bcdTiles = platform == "P2" || platform == "P1";
                bool locked = bcdTiles && (lockedMask & (1 << i)) != 0;
                bool active = bcdTiles ? (activeMask & (1 << i)) != 0 : running;
                string value = "--";
                if (platform == "P3") value = p3Digits.Substring(i, 1);
                else if (liveHex.Length == 12 && (locked || active))
                {
                    int baseValue;
                    if (Int32.TryParse(liveHex.Substring(i * 2, 2), NumberStyles.HexNumber,
                        CultureInfo.InvariantCulture, out baseValue))
                    {
                        // BCD bytes display as decimal pairs; only active tiles move between polls.
                        int decimalValue = (baseValue >> 4) * 10 + (baseValue & 15);
                        value = ((decimalValue + (active && !locked && platform != "P1" ? advance : 0)) % 100)
                            .ToString("D2", CultureInfo.InvariantCulture);
                    }
                }
                Color edge = locked ? Color.FromArgb(48, 220, 152) :
                    active ? Color.FromArgb(59, 202, 224) : Color.FromArgb(59, 76, 94);
                Color number = locked ? Color.FromArgb(57, 232, 160) :
                    active ? Color.FromArgb(197, 241, 249) : Color.FromArgb(99, 119, 138);
                Rectangle tile = new Rectangle(20 + i * (tileWidth + gap), top,
                    tileWidth, 88);
                using (Brush fill = new SolidBrush(Color.FromArgb(28, 40, 52))) g.FillRectangle(fill, tile);
                using (Pen pen = new Pen(edge, locked || active ? 2f : 1f)) g.DrawRectangle(pen, tile);
                DrawText(g, bcdTiles ? "B" + i : "D" + i,
                    new Font(Font.FontFamily, 8f, FontStyle.Bold), edge,
                    new Rectangle(tile.X + 4, tile.Y + 6, tile.Width - 8, 18), true);
                DrawText(g, value, new Font(Font.FontFamily,
                    Math.Min(22f, Math.Max(11f, tileWidth * (bcdTiles ? 0.32f : 0.45f))),
                    FontStyle.Bold), number,
                    new Rectangle(tile.X + 3, tile.Y + 26, tile.Width - 6, 38), true);
                DrawText(g, platform == "P1" ?
                    locked ? "RANKED" : active ? "PROVISIONAL" : "WAIT" :
                    locked ? "LOCKED" : active ? "LIVE" : "WAIT",
                    new Font(Font.FontFamily, 7f, FontStyle.Bold), edge,
                    new Rectangle(tile.X + 2, tile.Bottom - 21, tile.Width - 4, 17), true);
            }
            if ((platform == "P2" && phase == "RANK") ||
                (platform == "P1" && (phase == "RANK" || phase == "VALIDATE")))
            {
                DrawText(g, "SIGNAL LOCK CONFIDENCE " + rankConf + "%",
                    new Font(Font.FontFamily, 8f, FontStyle.Bold), Color.FromArgb(174, 195, 213),
                    new Rectangle(20, 199, width - 40, 17), false);
                using (Brush track = new SolidBrush(Color.FromArgb(43, 59, 74)))
                    g.FillRectangle(track, 20, 218, width - 40, 5);
                using (Brush fill = new SolidBrush(Color.FromArgb(48, 220, 152)))
                    g.FillRectangle(fill, 20, 218, (width - 40) * rankConf / 100, 5);
            }
            else if (platform == "P1" && phase.StartsWith("READING",
                StringComparison.Ordinal) && dumpHex.Length > 0)
                DrawText(g, "LIVE MEMORY HEX   " + dumpHex,
                    new Font(Font.FontFamily, 8f, FontStyle.Bold),
                    Color.FromArgb(79, 208, 221),
                    new Rectangle(20, 199, width - 40, 24), false);
            DrawTiming(g, width);
        }

        private void DrawTiming(Graphics g, int width)
        {
            int available = width - 40;
            int first = available * 23 / 100;
            int second = available * 19 / 100;
            int third = available - first - second - 16;
            double sincePoll = Math.Max(0,
                (clock.ElapsedMilliseconds - timingSampleAt) / 1000.0);
            string elapsed = timing == null ? "—" : timing.ElapsedAt(sincePoll);
            string liveRate = timing == null ? "—" : timing.RateText();
            string eta = timing == null ?
                statusUnknown ? "Reconnect to confirm" : "Connect to ESP" :
                timing.EtaAt(sincePoll);
            DrawMetric(g, new Rectangle(20, 239, first, 65),
                "TOTAL ELAPSED", elapsed, Color.FromArgb(235, 243, 250));
            DrawMetric(g, new Rectangle(28 + first, 239, second, 65),
                "LIVE RATE", liveRate, Color.FromArgb(79, 208, 221));
            DrawMetric(g, new Rectangle(36 + first + second, 239, third, 65),
                timingTitle, eta, Color.FromArgb(57, 232, 160));
        }

        private void DrawMetric(Graphics g, Rectangle area, string title,
            string value, Color valueColor)
        {
            using (Brush fill = new SolidBrush(Color.FromArgb(27, 42, 55)))
                g.FillRectangle(fill, area);
            using (Pen border = new Pen(Color.FromArgb(57, 77, 96)))
                g.DrawRectangle(border, area);
            DrawText(g, title, new Font(Font.FontFamily, 7.5f, FontStyle.Bold),
                Color.FromArgb(140, 168, 186),
                new Rectangle(area.X + 9, area.Y + 6, area.Width - 18, 17), false);
            DrawText(g, value, new Font(Font.FontFamily,
                title.StartsWith("ETA TO", StringComparison.Ordinal) ? 9f : 11f,
                FontStyle.Bold), valueColor,
                new Rectangle(area.X + 9, area.Y + 26, area.Width - 18, 30), false);
        }

        private static void DrawText(Graphics g, string text, Font font, Color color,
            Rectangle area, bool center)
        {
            using (font)
                TextRenderer.DrawText(g, text, font, area, color,
                    TextFormatFlags.EndEllipsis | TextFormatFlags.VerticalCenter |
                    (center ? TextFormatFlags.HorizontalCenter : TextFormatFlags.Left));
        }

        private static bool IsHex12(string text)
        {
            if (String.IsNullOrEmpty(text) || text.Length != 12) return false;
            for (int i = 0; i < text.Length; i++)
                if (!Uri.IsHexDigit(text[i])) return false;
            return true;
        }
    }
}
