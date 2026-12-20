using System;
using System.Collections.Generic;

internal static class EspFlashDialogIdleTests
{
    private static int checks;

    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    private static void Reject(Action action, string expected, string message)
    {
        checks++;
        try { action(); }
        catch (InvalidOperationException error) {
            if (error.Message.IndexOf(expected, StringComparison.Ordinal) >= 0) return;
            throw new Exception(message + ": " + error.Message);
        }
        throw new Exception(message + ": accepted unexpectedly");
    }

    private static Dictionary<string, object> IdleP1(string op)
    {
        return new Dictionary<string, object> {
            {"op", op}, {"platform", "p1"}, {"state", "idle"},
            {"search", "idle"}, {"searchState", "idle"},
            {"depthSearchState", "idle"}, {"canReady", false},
            {"rmtReady", false}, {"programmingMode", false},
            {"dumpKind", ""}, {"dumpTotal", 0}, {"error", ""}
        };
    }

    public static void Main()
    {
        var status = IdleP1("status");
        var p1 = IdleP1("p1status");
        Check(EspFlashDialog.MatchingReply(status, "status") &&
            !EspFlashDialog.MatchingReply(status, "p1status"),
            "only a matching operation reply is accepted");
        EspFlashDialog.AssertIdleReply(status, "status");
        EspFlashDialog.AssertP1Idle(p1);

        status["error"] = "fram_unready";
        Check(EspFlashDialog.MatchingReply(status, "status"),
            "an error reply must be returned by Query, not discarded until timeout");
        Reject(delegate { EspFlashDialog.AssertIdleReply(status, "status"); },
            "fram_unready", "idle FRAM error must be reported accurately");
        status["error"] = "bus_fault";
        Reject(delegate { EspFlashDialog.AssertIdleReply(status, "status"); },
            "bus_fault", "other idle errors must be reported accurately");

        status["error"] = "p1_depth_checkpoint_present";
        p1["error"] = "p1_depth_checkpoint_present";
        EspFlashDialog.AssertIdleReply(status, "status");
        EspFlashDialog.AssertP1Idle(p1);
        status["search"] = "running";
        Reject(delegate { EspFlashDialog.AssertIdleReply(status, "status"); },
            "running/stopping", "checkpoint notice cannot bypass a running search");
        status["search"] = "idle";

        p1["error"] = "p1_depth_worker_create_failed";
        p1["state"] = "error";
        p1["depthSearchState"] = "error";
        EspFlashDialog.AssertP1Idle(p1);
        p1.Remove("rmtReady");
        Reject(delegate { EspFlashDialog.AssertP1Idle(p1); },
            "p1_depth_worker_create_failed",
            "init fault without released-transport evidence must be rejected");

        p1 = IdleP1("p1status");
        p1["depthSearchState"] = "sweeping";
        Reject(delegate { EspFlashDialog.AssertP1Idle(p1); },
            "running/stopping", "P1 depth sweep must block flash");
        p1 = IdleP1("p1status");
        p1["canReady"] = true;
        Reject(delegate { EspFlashDialog.AssertP1Idle(p1); },
            "running/stopping", "active CAN must block flash");
        p1 = IdleP1("p1status");
        p1["dumpTotal"] = 4096;
        Reject(delegate { EspFlashDialog.AssertP1Idle(p1); },
            "memory read", "active P1 dump must block flash");
        p1 = IdleP1("p1status");
        p1.Remove("dumpTotal");
        Reject(delegate { EspFlashDialog.AssertP1Idle(p1); },
            "dump length", "missing P1 dump length must fail closed");

        Console.WriteLine("EspFlashDialogIdleTests: " + checks + " checks passed");
    }
}
