using System;
using VolvoSuiteVisuals;

internal static class MonitorSearchTimingTests
{
    private static void Near(double actual, double expected, string message)
    {
        if (Math.Abs(actual - expected) > 0.001)
            throw new Exception(message);
    }

    public static void Main()
    {
        TimingReadout pending = SearchTiming.ForP2(1, true, false,
            60, true, 8000, 0, 0, 800, 800, 1100);
        if (pending.AverageEtaSeconds >= 0 ||
            !pending.EtaAt(0).Contains("sweep size pending"))
            throw new Exception("rank ETA must wait for selected sweep size");

        TimingReadout selected = SearchTiming.ForP2(2, true, false,
            60, true, 0, 100000000, 300000000, 1000, 800, 1100);
        Near(selected.AverageEtaSeconds, 100000,
            "monitor midpoint must use selected depth-two beam");
        Near(selected.MaximumEtaSeconds, 200000,
            "monitor ceiling must use selected depth-two beam");
        Console.WriteLine("Monitor P2 timing checks passed");
    }
}
