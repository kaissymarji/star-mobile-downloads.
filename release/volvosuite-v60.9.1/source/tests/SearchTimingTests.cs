using System;
using VolvoSuiteVisuals;

internal static class SearchTimingTests
{
    private static int checks;

    private static void Assert(bool condition, string label)
    {
        checks++;
        if (!condition) throw new Exception(label);
    }

    private static void Near(double actual, double expected, string label)
    {
        Assert(Math.Abs(actual - expected) < 0.001, label);
    }

    public static void Main()
    {
        TimingReadout rank = SearchTiming.ForP2(1, true, false, 3601, true,
            8000, 0, 1000000, 800, 800, 1100);
        Near(rank.AverageEtaSeconds, 10 + 500000.0 / 1100, "rank midpoint");
        Near(rank.MaximumEtaSeconds, 10 + 1000000.0 / 1100, "rank maximum");
        Assert(rank.ElapsedAt(2.2) == "1h 00m 03s", "active total elapsed");
        Assert(rank.RateText() == "800/s", "rolling rank rate");

        TimingReadout depthTwoRank = SearchTiming.ForP2(1, true, false,
            3601, true, 8000, 0, 300000000, 800, 800, 1100);
        Near(depthTwoRank.AverageEtaSeconds,
            10 + 150000000.0 / 1100, "depth-two beam rank midpoint");
        Near(depthTwoRank.MaximumEtaSeconds,
            10 + 300000000.0 / 1100, "depth-two beam rank ceiling");
        TimingReadout pendingPlan = SearchTiming.ForP2(1, true, false,
            3601, true, 8000, 0, 0, 800, 800, 1100);
        Assert(pendingPlan.AverageEtaSeconds < 0 &&
            pendingPlan.EtaAt(0).Contains("sweep size pending"),
            "rank does not promise a one-million sweep before depth selection");

        TimingReadout brute = SearchTiming.ForP2(2, true, false, 4100, true,
            0, 500000, 1000000, 1100, 800, 1100);
        Near(brute.AverageEtaSeconds, 500000.0 / 2 / 1100,
            "brute midpoint uses brute rate");
        Near(brute.MaximumEtaSeconds, 500000.0 / 1100,
            "brute maximum uses brute rate");
        Assert(brute.RateText() == "1,100/s", "phase rate switches immediately");
        TimingReadout depthTwoBrute = SearchTiming.ForP2(2, true, false,
            4100, true, 0, 100000000, 300000000, 1000, 800, 1100);
        Near(depthTwoBrute.AverageEtaSeconds, 100000,
            "depth-two beam brute midpoint");
        Near(depthTwoBrute.MaximumEtaSeconds, 200000,
            "depth-two beam brute ceiling");
        TimingReadout missingBrutePlan = SearchTiming.ForP2(2, true, false,
            4100, true, 0, 0, 0, 1000, 800, 1100);
        Assert(missingBrutePlan.EtaAt(0) == "Sweep size pending",
            "brute phase never invents one-million total");

        TimingReadout paused = SearchTiming.ForP2(1, false, false, 4200, true,
            100, 0, 1000000, 0, 0, 0);
        Assert(paused.ElapsedAt(100) == "1h 10m 00s", "paused total frozen");
        Assert(paused.EtaAt(0) == "Paused", "paused ETA");

        TimingReadout found = SearchTiming.ForP2(4, false, true, 4231, true,
            0, 0, 1000000, 0, 0, 0);
        Assert(found.ElapsedAt(100) == "1h 10m 31s", "found total frozen");
        Assert(found.EtaAt(100) == "PIN FOUND in 1h 10m 31s",
            "found message exact");

        TimingReadout p3 = SearchTiming.ForP3(true, false, 100, true,
            SearchTiming.P3CandidateTotal - 1000,
            SearchTiming.P3CandidateTotal, 100);
        Near(p3.AverageEtaSeconds, 5, "P3 midpoint");
        Near(p3.MaximumEtaSeconds, 10, "P3 maximum");
        Assert(p3.EtaAt(1).Contains("max ~0m 09s"), "P3 live countdown");

        TimingReadout unknown = SearchTiming.ForP2(1, true, false, 0, false,
            1000, 0, 1000000, 100, 100, 0);
        Assert(unknown.ElapsedAt(2) == "—", "legacy elapsed not invented");
        Assert(unknown.EtaAt(0).Contains("Measuring"),
            "missing expected brute rate not invented");

        TimingReadout p1Rank = SearchTiming.ForP1(1, true, false, 120, true,
            1800, 0, 1000000, 600);
        Assert(p1Rank.ElapsedAt(2) == "0h 02m 02s", "P1 total elapsed advances");
        Assert(p1Rank.EtaAt(0).Contains("Rank ≥~0m 03s"),
            "P1 rank lower bound without false PIN ETA");
        TimingReadout unknownP1Rank = SearchTiming.ForP1(1, true, false,
            120, true, 0, 0, 1000000, 600);
        Assert(unknownP1Rank.EtaAt(0) == "Ranking bytes · sweep rate pending",
            "zero rank remaining does not imply instant PIN ETA");
        TimingReadout p1Sweep = SearchTiming.ForP1(3, true, false, 140, true,
            0, 2000, 1000000, 800);
        Near(p1Sweep.AverageEtaSeconds, 623.75, "P1 sweep midpoint");
        Near(p1Sweep.MaximumEtaSeconds, 1247.5, "P1 sweep exhaustion");
        TimingReadout p1Branch = SearchTiming.ForP1(3, true, false, 140,
            true, 0, 2000, 1000000, 800, true);
        Assert(p1Branch.EtaAt(0).Contains("current branch midpoint") &&
            p1Branch.EtaAt(0).Contains("max"),
            "P1 tree ETA is qualified as the current branch only");
        Near(p1Branch.MaximumEtaSeconds, 1247.5,
            "P1 branch ceiling uses only known current suffix space");
        TimingReadout p1Paused = SearchTiming.ForP1(3, false, false, 150, true,
            0, 2000, 1000000, 0);
        Assert(p1Paused.ElapsedAt(20) == "0h 02m 30s", "P1 pause freezes time");
        TimingReadout p1Found = SearchTiming.ForP1(4, false, true, 180, true,
            0, 0, 1000000, 0);
        Assert(p1Found.EtaAt(50) == "PIN FOUND in 0h 03m 00s",
            "P1 found duration is fixed");
        TimingReadout p1Exhausted = SearchTiming.ForP1(5, false, false,
            2023, true, 0, 1000000, 1000000, 0);
        Assert(p1Exhausted.EtaAt(20) == "Exhausted — no verified PIN",
            "P1 exhausted ETA is terminal");
        Assert(p1Exhausted.ElapsedAt(20) == "0h 33m 43s",
            "P1 exhausted elapsed is fixed");
        TimingReadout p1Dump = new TimingReadout(180, true, 4096, 10, 10,
            "remaining", "", true, false, "/s", true);
        Assert(p1Dump.ElapsedAt(10) == "0h 03m 00s",
            "P1 dump does not alter found search duration");
        Assert(p1Dump.RateText() == "4,096/s", "P1 dump live USB rate");
        Console.WriteLine("Search timing checks passed: " + checks);
    }
}
