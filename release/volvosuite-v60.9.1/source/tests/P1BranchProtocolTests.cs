using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Web.Script.Serialization;

internal static class P1BranchProtocolTests
{
    private static int checks;

    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    private static void Reject(Action action, string message)
    {
        bool rejected = false;
        try { action(); }
        catch (InvalidDataException) { rejected = true; }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected, message);
    }

    private static Dictionary<string, object> Rank()
    {
        return new Dictionary<string, object> {
            {"op", "p1depthstatus"}, {"platform", "p1"},
            {"branchMode", false}, {"part", 23456789},
            {"moduleId", "P1-TEST-MODULE-01"}, {"sessionId", 41},
            {"profileId", "P1-DEPTH-S2"}, {"profileFingerprint", 77},
            {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"shuffleConfirmed", true}, {"prefixDepthActive", 3},
            {"searchState", "prefix_exhausted"},
            {"canReleased", true}, {"canReady", false},
            {"rmtReady", false}, {"programmingMode", false},
            {"releaseFault", false}, {"exitTxFault", false},
            {"pinVerified", false}, {"rankCompletedCells", 400},
            {"rankPosition", 2},
            {"rankConfident", new object[] { true, true, true }},
            {"rankTopCount", new object[] { 2, 1, 2 }},
            {"rankTop3", new object[] {
                new object[] { 15, 16, 17 },
                new object[] { 54, 55, 56 },
                new object[] { 22, 23, 24 }
            }}
        };
    }

    private static Dictionary<string, object> RankCheckpoint()
    {
        return new Dictionary<string, object> {
            {"platform", "p1"}, {"depthCheckpoint", true},
            {"depthCheckpointBranchMode", false},
            {"depthCheckpointPart", 23456789},
            {"depthCheckpointModule", "P1-TEST-MODULE-01"},
            {"depthCheckpointSessionId", 41},
            {"depthCheckpointProfileId", "P1-DEPTH-S2"},
            {"depthCheckpointProfileFingerprint", 77},
            {"depthCheckpointShuffle",
                new object[] { 2, 4, 5, 0, 3, 1 }}
        };
    }

    private static Dictionary<string, object> BranchStatus(
        string state, bool released)
    {
        return new Dictionary<string, object> {
            {"op", "p1depthstatus"}, {"platform", "p1"},
            {"branchMode", true}, {"part", 23456789},
            {"moduleId", "P1-TEST-MODULE-01"}, {"sessionId", 7001},
            {"profileId", "P1-BRANCH-S1"}, {"profileFingerprint", 901},
            {"originRankSessionId", 41},
            {"originProfileId", "P1-DEPTH-S2"},
            {"originProfileFingerprint", 77},
            {"prefixDepthActive", 3},
            {"branchPrefix", new object[] { 15, 54, 23 }},
            {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"shuffleConfirmed", true}, {"searchState", state},
            {"pinVerified", false},
            {"canReleased", released}, {"canReady", !released},
            {"rmtReady", !released}, {"programmingMode", !released},
            {"releaseFault", false}, {"exitTxFault", false}
        };
    }

    public static void Main()
    {
        string root = Path.Combine(Path.GetTempPath(), "p1-protocol-" +
            Guid.NewGuid().ToString("N"));
        try {
            var rank = Rank();
            var plan = P1BranchProtocol.CreatePlanFromRankStatus(root,
                rank);
            Check(plan.Cursor == 1 && plan.BranchCount == 6 &&
                plan.BranchAt(0).State ==
                    P1BranchPlan.Outcome.Exhausted &&
                plan.Current.Depth == 3 && plan.Current.B0 == 15 &&
                plan.Current.B1 == 54 && plan.Current.B2 == 23,
                "released original prefix is skipped once");
            Check(P1BranchProtocol.CreatePlanFromRankStatus(root,
                rank).Cursor == 1, "repeated rank status does not reset plan");
            var rankSaved = RankCheckpoint();
            Check(P1BranchProtocol.CheckpointAllowsStart(plan, rankSaved),
                "fresh branch requires exact original rank checkpoint");
            Check(P1BranchProtocol.OpenPlanFromRankCheckpointStatus(root,
                rankSaved).Cursor == 1,
                "reconnect opens existing released plan");
            rankSaved["depthCheckpointModule"] = "OTHER-MODULE";
            Check(!P1BranchProtocol.CheckpointAllowsStart(plan, rankSaved),
                "same-part second module cannot start this plan");
            rankSaved["depthCheckpointModule"] = "P1-TEST-MODULE-01";
            var command = P1BranchProtocol.BuildCommand(plan);
            Check((string)command["op"] == "p1depthbranchstart" &&
                (bool)command["confirm"] &&
                (string)command["branchPrefix"] == "155423" &&
                (string)command["prefixDepth"] == "3" &&
                (uint)command["originRankSessionId"] == 41,
                "fresh command binds rank origin and exact prefix");
            var ack = new Dictionary<string, object> {
                {"op", "p1depthbranchstart"}, {"platform", "p1"},
                {"error", ""}, {"started", true},
                {"branchMode", true}, {"moduleId", "P1-TEST-MODULE-01"},
                {"expectedPart", 23456789},
                {"originRankSessionId", 41},
                {"originProfileId", "P1-DEPTH-S2"},
                {"originProfileFingerprint", 77},
                {"profileId", "P1-BRANCH-S1"},
                {"prefixDepthActive", 3},
                {"branchPrefix", new object[] { 15, 54, 23 }},
                {"sessionId", 7001}, {"identityPending", true},
                {"part", 0}, {"profileFingerprint", 0}
            };
            uint session;
            Check(P1BranchProtocol.StartAck(ack, plan, out session) &&
                session == 7001, "provisional branch ack matched");
            var live = BranchStatus("sweeping", false);
            Check(!P1BranchProtocol.ObserveBranchStatus(plan, live) &&
                plan.Current.State == P1BranchPlan.Outcome.Running &&
                plan.Current.FirmwareSessionId == 7001,
                "confirmed live branch binds durable plan");
            command = P1BranchProtocol.BuildCommand(plan);
            Check((string)command["op"] == "p1depthbranchresume" &&
                (bool)command["confirm"] &&
                (uint)command["sessionId"] == 7001 &&
                (uint)command["profileFingerprint"] == 901,
                "incomplete branch resumes same session and offset");
            live["searchState"] = "incomplete";
            live["canReleased"] = true;
            live["canReady"] = false;
            live["rmtReady"] = false;
            live["programmingMode"] = false;
            Check(!P1BranchProtocol.ObserveBranchStatus(plan, live) &&
                plan.Cursor == 1,
                "released incomplete slice never advances cursor");
            var branchSaved = RankCheckpoint();
            branchSaved["depthCheckpointBranchMode"] = true;
            branchSaved["depthCheckpointBranchResumable"] = true;
            branchSaved["depthCheckpointSessionId"] = 7001;
            branchSaved["depthCheckpointProfileId"] = "P1-BRANCH-S1";
            branchSaved["depthCheckpointProfileFingerprint"] = 901;
            branchSaved["depthCheckpointOriginRankSessionId"] = 41;
            branchSaved["depthCheckpointOriginProfileFingerprint"] = 77;
            branchSaved["depthCheckpointPrefixDepthRequested"] = "3";
            branchSaved["depthCheckpointBranchPrefix"] =
                new object[] { 15, 54, 23 };
            Check(P1BranchProtocol.OpenPlanFromCheckpointStatus(root,
                branchSaved).Cursor == 1,
                "reconnect restores exact branch resume identity");
            live["searchState"] = "prefix_exhausted";
            live["canReleased"] = false;
            Check(!P1BranchProtocol.ObserveBranchStatus(plan, live) &&
                plan.Cursor == 1, "unreleased terminal cannot advance");
            live["canReleased"] = true;
            Check(P1BranchProtocol.ObserveBranchStatus(plan, live) &&
                plan.Cursor == 2,
                "released terminal advances exactly one branch");
            Check(!P1BranchProtocol.ObserveBranchStatus(plan, live) &&
                plan.Cursor == 2,
                "repeated old terminal cannot advance again");
            Check(P1BranchProtocol.CheckpointAllowsStart(plan,
                branchSaved), "next branch requires exact prior branch");
            branchSaved["depthCheckpointProfileFingerprint"] = 902;
            Check(!P1BranchProtocol.CheckpointAllowsStart(plan,
                branchSaved), "wrong saved branch profile cannot start next");
            var incompleteRank = Rank();
            incompleteRank["sessionId"] = 42;
            incompleteRank["searchState"] = "incomplete";
            Reject(delegate {
                P1BranchProtocol.CreatePlanFromRankStatus(root,
                    incompleteRank);
            }, "incomplete origin never starts branch plan");
            var maximum = new P1BranchPlan.Identity(UInt32.MaxValue,
                "ABCDEFGHIJKLMNOPQ", UInt32.MaxValue,
                "P1-DEPTH-S2", UInt32.MaxValue,
                new byte[] { 2, 4, 5, 0, 3, 1 });
            var maxPlan = P1BranchPlan.Create(root, maximum,
                new byte[] { 99 }, new byte[] { 98 },
                new byte[] { 97 }, false);
            var serializer = new JavaScriptSerializer();
            Check(serializer.Serialize(P1BranchProtocol.BuildCommand(
                maxPlan)).Length < 512,
                "worst-case branch start fits new firmware command buffer");
            maxPlan.BindCurrent(new P1BranchPlan.FirmwareIdentity(
                UInt32.MaxValue, "ABCDEFGHIJKLMNOPQ", UInt32.MaxValue,
                "P1-BRANCH-S1", UInt32.MaxValue,
                new byte[] { 2, 4, 5, 0, 3, 1 }));
            Check(serializer.Serialize(P1BranchProtocol.BuildCommand(
                maxPlan)).Length < 512,
                "worst-case branch resume fits new firmware command buffer");
        } finally {
            if (Directory.Exists(root)) Directory.Delete(root, true);
        }
        Console.WriteLine("P1 branch protocol checks passed: " + checks);
    }
}
