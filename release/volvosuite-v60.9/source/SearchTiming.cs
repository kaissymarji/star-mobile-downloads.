using System;
using System.Globalization;

namespace VolvoSuiteVisuals
{
    // The firmware supplies active time and a phase-local three-second rate.
    // This class only projects between USB status polls; it never drives CAN.
    public sealed class TimingReadout
    {
        public readonly long TotalElapsedSeconds;
        public readonly bool ElapsedKnown;
        public readonly double LiveRate;
        public readonly double AverageEtaSeconds;
        public readonly double MaximumEtaSeconds;
        public readonly string AverageKind;
        public readonly string StateText;
        public readonly bool Running;
        public readonly bool Found;
        public readonly string RateUnit;
        public readonly bool FreezeElapsed;

        internal TimingReadout(long elapsed, bool known, double rate, double average,
            double maximum, string kind, string message, bool running, bool found,
            string rateUnit = "/s", bool freezeElapsed = false)
        {
            TotalElapsedSeconds = Math.Max(0, elapsed);
            ElapsedKnown = known;
            LiveRate = Math.Max(0, rate);
            AverageEtaSeconds = average;
            MaximumEtaSeconds = maximum;
            AverageKind = kind;
            StateText = message;
            Running = running;
            Found = found;
            RateUnit = rateUnit;
            FreezeElapsed = freezeElapsed;
        }

        public string ElapsedAt(double secondsSincePoll)
        {
            if (!ElapsedKnown) return "—";
            long advance = Running && !Found && !FreezeElapsed ?
                (long)Math.Max(0, Math.Floor(secondsSincePoll)) : 0;
            return SearchTiming.FormatElapsed(TotalElapsedSeconds + advance);
        }

        public string RateText()
        {
            return Running && LiveRate > 0 ?
                LiveRate.ToString("N0", CultureInfo.InvariantCulture) + RateUnit : "—";
        }

        public string EtaAt(double secondsSincePoll)
        {
            if (Found) return ElapsedKnown ?
                "PIN FOUND in " + SearchTiming.FormatElapsed(TotalElapsedSeconds) :
                "PIN FOUND";
            if (AverageEtaSeconds < 0 || MaximumEtaSeconds < 0) return StateText;
            double advance = Running ? Math.Max(0, secondsSincePoll) : 0;
            return SearchTiming.FormatEta(Math.Max(0, AverageEtaSeconds - advance)) +
                " (" + AverageKind + ") · max " +
                SearchTiming.FormatEta(Math.Max(0, MaximumEtaSeconds - advance));
        }
    }

    public static class SearchTiming
    {
        public const long P3CandidateTotal = 16777216;
        public const long P1SweepTotal = 1000000;

        public static TimingReadout ForP1(long phase, bool running, bool found,
            long totalElapsedSeconds, bool elapsedKnown, long rankRemainingProbes,
            long sweepIndex, long sweepTotal, double rollingRate,
            bool selectedBranchOnly = false)
        {
            if (found) return new TimingReadout(totalElapsedSeconds, elapsedKnown,
                0, -1, -1, "", "", false, true);
            if (phase == 5) return Pending(totalElapsedSeconds, elapsedKnown,
                "Exhausted — no verified PIN");
            if (!running) return Pending(totalElapsedSeconds, elapsedKnown, "Paused");
            if (phase == 3) {
                if (rollingRate <= 0) return PendingRunning(totalElapsedSeconds,
                    elapsedKnown, rollingRate, selectedBranchOnly ?
                        "Measuring current branch sweep rate…" :
                        "Measuring P1 sweep rate…");
                long total = sweepTotal > 0 ? sweepTotal : P1SweepTotal;
                double remaining = Math.Max(0, total - Math.Max(0, sweepIndex));
                return Estimated(totalElapsedSeconds, elapsedKnown, rollingRate,
                    remaining / 2.0 / rollingRate, remaining / rollingRate,
                    selectedBranchOnly ? "current branch midpoint" : "midpoint");
            }
            if (phase == 1 && rollingRate > 0 && rankRemainingProbes > 0)
                return PendingRunning(totalElapsedSeconds, elapsedKnown,
                    rollingRate, "Rank ≥" + FormatEta(rankRemainingProbes / rollingRate) +
                    " · sweep rate pending");
            return PendingRunning(totalElapsedSeconds, elapsedKnown, rollingRate,
                phase == 2 ? "Preparing sweep · rate pending" :
                "Ranking bytes · sweep rate pending");
        }

        public static TimingReadout ForP1Dump(bool reading, long elapsedSeconds,
            long completedBytes, long totalBytes, double bytesPerSecond)
        {
            if (!reading || totalBytes <= 0) return Pending(elapsedSeconds, true,
                "Dump waiting");
            if (bytesPerSecond <= 0) return PendingRunning(elapsedSeconds, true,
                0, "Measuring dump rate…");
            double remaining = Math.Max(0, totalBytes - completedBytes);
            return new TimingReadout(elapsedSeconds, true,
                bytesPerSecond / 1024.0, remaining / bytesPerSecond,
                remaining / bytesPerSecond, "dump", "", true, false,
                " KB/s", true);
        }

        public static TimingReadout ForP2(long phase, bool running, bool found,
            long totalElapsedSeconds, bool elapsedKnown, long rankRemainingSamples,
            long bruteIndex, long bruteTotal, double liveRate, double rankRate,
            double expectedBruteRate)
        {
            if (found) return new TimingReadout(totalElapsedSeconds, elapsedKnown,
                0, -1, -1, "", "", false, true);
            if (!running) return Pending(totalElapsedSeconds, elapsedKnown, "Paused");
            if (phase == 1) {
                double rank = rankRate > 0 ? rankRate : liveRate;
                if (rank <= 0 || rankRemainingSamples < 0)
                    return PendingRunning(totalElapsedSeconds, elapsedKnown,
                        liveRate, "Measuring Rank and Brute rates…");
                double rankSeconds = rankRemainingSamples / rank;
                if (bruteTotal <= 0)
                    return PendingRunning(totalElapsedSeconds, elapsedKnown,
                        liveRate, "Rank ≥" + FormatEta(rankSeconds) +
                        " · sweep size pending");
                if (expectedBruteRate <= 0)
                    return PendingRunning(totalElapsedSeconds, elapsedKnown,
                        liveRate, "Measuring Rank and Brute rates…");
                return Estimated(totalElapsedSeconds, elapsedKnown, liveRate,
                    rankSeconds + bruteTotal / 2.0 / expectedBruteRate,
                    rankSeconds + bruteTotal / expectedBruteRate, "avg");
            }
            if (phase == 2) {
                if (bruteTotal <= 0) return PendingRunning(totalElapsedSeconds,
                    elapsedKnown, liveRate, "Sweep size pending");
                if (liveRate <= 0) return PendingRunning(totalElapsedSeconds,
                    elapsedKnown, liveRate, "Measuring Brute rate…");
                double remaining = Math.Max(0, bruteTotal - Math.Max(0, bruteIndex));
                return Estimated(totalElapsedSeconds, elapsedKnown, liveRate,
                    remaining / 2.0 / liveRate, remaining / liveRate, "midpoint");
            }
            return PendingRunning(totalElapsedSeconds, elapsedKnown, liveRate,
                phase == 0 ? "Timing profile in progress" :
                phase == 3 ? "Verifying candidate" : "ETA unavailable");
        }

        public static TimingReadout ForP3(bool running, bool found,
            long totalElapsedSeconds, bool elapsedKnown, long next,
            long totalSpace, double rollingRate)
        {
            if (found) return new TimingReadout(totalElapsedSeconds, elapsedKnown,
                0, -1, -1, "", "", false, true);
            if (!running) return Pending(totalElapsedSeconds, elapsedKnown, "Paused");
            if (rollingRate <= 0) return PendingRunning(totalElapsedSeconds,
                elapsedKnown, 0, "Measuring P3 rate…");
            long total = totalSpace > 0 ? totalSpace : P3CandidateTotal;
            double remaining = Math.Max(0, total - Math.Max(0, next));
            return Estimated(totalElapsedSeconds, elapsedKnown, rollingRate,
                remaining / 2.0 / rollingRate, remaining / rollingRate, "midpoint");
        }

        public static string FormatElapsed(long seconds)
        {
            long safe = Math.Max(0, seconds);
            return String.Format(CultureInfo.InvariantCulture,
                "{0}h {1:00}m {2:00}s", safe / 3600, (safe / 60) % 60, safe % 60);
        }

        public static string FormatEta(double seconds)
        {
            if (Double.IsNaN(seconds) || Double.IsInfinity(seconds) || seconds < 0)
                return "—";
            long rounded = (long)Math.Min(Int64.MaxValue / 2,
                Math.Ceiling(seconds));
            if (rounded >= 3600) return String.Format(CultureInfo.InvariantCulture,
                "~{0}h {1:00}m {2:00}s", rounded / 3600,
                (rounded / 60) % 60, rounded % 60);
            return String.Format(CultureInfo.InvariantCulture, "~{0}m {1:00}s",
                rounded / 60, rounded % 60);
        }

        private static TimingReadout Pending(long elapsed, bool known,
            string message)
        {
            return new TimingReadout(elapsed, known, 0, -1, -1, "",
                message, false, false);
        }

        private static TimingReadout PendingRunning(long elapsed, bool known,
            double rate, string message)
        {
            return new TimingReadout(elapsed, known, rate, -1, -1, "",
                message, true, false);
        }

        private static TimingReadout Estimated(long elapsed, bool known,
            double rate, double average, double maximum, string kind)
        {
            return new TimingReadout(elapsed, known, rate, average, maximum,
                kind, "", true, false);
        }
    }
}
