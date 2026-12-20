using System;
using VolvoSuiteVisuals;

internal static class IntegratedTimingTests
{
    private static int checks;

    private static void Check(bool condition, string name)
    {
        checks++;
        if (!condition) throw new Exception(name);
    }

    public static void Main()
    {
        TimingReadout rank = SearchTiming.ForP1(1, true, false, 120, true,
            1800, 0, 1000000, 600);
        Check(rank.ElapsedAt(2.5) == "0h 02m 02s", "P1 rank elapsed");
        Check(rank.EtaAt(0).Contains("Rank ≥~0m 03s"), "P1 rank lower bound");
        Check(rank.RateText() == "600/s", "P1 rank live rate");
        TimingReadout unknownRank = SearchTiming.ForP1(1, true, false, 120,
            true, 0, 0, 1000000, 600);
        Check(unknownRank.EtaAt(0) == "Ranking bytes · sweep rate pending",
            "P1 zero rank remaining must not imply instant PIN ETA");
        TimingReadout sweep = SearchTiming.ForP1(3, true, false, 140, true,
            0, 2000, 1000000, 800);
        Check(Math.Abs(sweep.AverageEtaSeconds - 623.75) < 0.001,
            "P1 sweep midpoint");
        Check(Math.Abs(sweep.MaximumEtaSeconds - 1247.5) < 0.001,
            "P1 sweep ceiling");
        TimingReadout paused = SearchTiming.ForP1(3, false, false, 150, true,
            0, 2000, 1000000, 0);
        Check(paused.ElapsedAt(10) == "0h 02m 30s", "P1 pause freezes elapsed");
        TimingReadout found = SearchTiming.ForP1(4, false, true, 180, true,
            0, 1000000, 1000000, 0);
        Check(found.EtaAt(100) == "PIN FOUND in 0h 03m 00s",
            "P1 found elapsed is exact");
        TimingReadout exhausted = SearchTiming.ForP1(5, false, false, 2023,
            true, 0, 1000000, 1000000, 0);
        Check(exhausted.EtaAt(20) == "Exhausted — no verified PIN",
            "P1 exhausted ETA is terminal");
        Check(exhausted.ElapsedAt(20) == "0h 33m 43s",
            "P1 exhausted elapsed is frozen");
        TimingReadout dump = SearchTiming.ForP1Dump(true, 180,
            1024, 3072, 1024);
        Check(dump.ElapsedAt(10) == "0h 03m 00s",
            "P1 dump preserves PIN total elapsed");
        Check(dump.RateText() == "1 KB/s", "P1 dump USB rate");
        Check(dump.EtaAt(0).Contains("~0m 02s"), "P1 dump ETA");
        Console.WriteLine("Integrated timing checks passed: " + checks);
    }
}
