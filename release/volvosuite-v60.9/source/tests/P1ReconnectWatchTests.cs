using System;
using System.Collections.Generic;

internal static class P1ReconnectWatchTests
{
    private static int checks;
    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    private static Dictionary<string, object> Copy(
        Dictionary<string, object> original)
    {
        return new Dictionary<string, object>(original);
    }

    public static void Main()
    {
        const uint part = 12345678;
        const uint session = 7654321;
        const uint fingerprint = 1357911;
        const string module = "ID1000005524163";
        const string profile = "P1-DEPTH-S2";
        int[] order = {2, 4, 5, 0, 3, 1};
        var running = new Dictionary<string, object> {
            {"op", "p1depthstatus"}, {"platform", "p1"},
            {"searchProfile", "depth"}, {"searchState", "ranking"},
            {"identified", true}, {"checkpoint", true},
            {"checkpointResumable", true}, {"branchMode", false},
            {"sessionId", session}, {"part", part}, {"moduleId", module},
            {"profileId", profile}, {"profileFingerprint", fingerprint},
            {"connMode", "bench"}, {"prefixDepthRequested", "auto"},
            {"prefixDepthActive", 0}, {"pacingRequested", "auto"},
            {"shuffleConfirmed", true}, {"shuffle", order},
            {"checkpointModule", module}, {"checkpointPart", part},
            {"checkpointSessionId", session},
            {"checkpointProfileId", profile},
            {"checkpointProfileFingerprint", fingerprint},
            {"checkpointPrefixDepthRequested", "auto"},
            {"checkpointPacingRequested", "auto"},
            {"checkpointShuffle", order}
        };
        P1ReconnectWatch watch = P1ReconnectWatch.Capture(running);
        Check(watch != null && watch.MatchesRunning(running),
            "a confirmed running session can be watched");
        Check(watch.Decide(null, running) == P1ReconnectDecision.Attach,
            "a continuing worker attaches without Resume");
        var changedRunning = Copy(running);
        changedRunning["sessionId"] = session + 1;
        Check(!watch.MatchesRunning(changedRunning),
            "another live session cannot attach as the old worker");
        Check(watch.Decide(null, changedRunning) ==
            P1ReconnectDecision.Block,
            "a different running session is never resumed");
        var unverified = Copy(running);
        unverified["moduleId"] = "P1-OPERATOR-0001";
        Check(P1ReconnectWatch.Capture(unverified) == null,
            "unobserved labels cannot authorize automatic recovery");
        var terminal = Copy(running);
        terminal["searchState"] = "cancelled";
        Check(P1ReconnectWatch.Capture(terminal) == null,
            "an idle or stopped checkpoint cannot create a watch token");

        var idle = new Dictionary<string, object> {
            {"op", "p1status"}, {"platform", "p1"},
            {"p1DepthCapable", true}, {"state", "idle"},
            {"search", "idle"},
            {"depthCheckpoint", true}, {"depthCheckpointResumable", false},
            {"depthCheckpointModule", module},
            {"depthCheckpointPart", part},
            {"depthCheckpointSessionId", session},
            {"depthCheckpointProfileId", profile},
            {"depthCheckpointProfileFingerprint", fingerprint},
            {"depthCheckpointPrefixDepthRequested", "auto"},
            {"depthCheckpointPacingRequested", "auto"},
            {"depthCheckpointBranchMode", false},
            {"depthCheckpointShuffle", order},
            {"identified", false}, {"part", 0u}, {"connMode", "bench"}
        };
        Check(watch.MatchesIdleCheckpoint(idle) &&
            !watch.MatchesReadyCheckpoint(idle),
            "post-reset checkpoint is eligible for Identify, not direct Resume");
        Check(watch.Decide(idle, null) == P1ReconnectDecision.Recover &&
            watch.Decide(null, null) == P1ReconnectDecision.Wait,
            "only the watched idle checkpoint triggers recovery");
        var wrongModule = Copy(idle);
        wrongModule["depthCheckpointModule"] = "ID1000007542510";
        Check(!watch.MatchesIdleCheckpoint(wrongModule),
            "a different checkpoint module is blocked before Identify");
        Check(watch.Decide(wrongModule, null) ==
            P1ReconnectDecision.Block,
            "a mismatched checkpoint cannot auto-resume");
        var wrongOrder = Copy(idle);
        wrongOrder["depthCheckpointShuffle"] =
            new int[] {0, 1, 2, 3, 4, 5};
        Check(!watch.MatchesIdleCheckpoint(wrongOrder),
            "a changed saved byte order blocks automatic recovery");

        var identity = new Dictionary<string, object> {
            {"op", "p1identify"}, {"platform", "p1"},
            {"error", ""}, {"identified", true}, {"part", part},
            {"connMode", "bench"}, {"identityConfidence", "fingerprint"},
            {"identitySource", "unverified_50_96"},
            {"identityRepeatConfirmed", true},
            {"identityFingerprint", module},
            {"serialCandidate", "000005524163"}
        };
        Check(watch.MatchesIdentity(identity),
            "fresh Identify must repeat the same part and observed ID1");
        var wrongIdentity = Copy(identity);
        wrongIdentity["serialCandidate"] = "000007542510";
        Check(!watch.MatchesIdentity(wrongIdentity),
            "a changed raw ID1 response blocks automatic recovery");
        var ready = Copy(idle);
        ready["identified"] = true;
        ready["part"] = part;
        ready["depthCheckpointResumable"] = true;
        Check(watch.MatchesReadyCheckpoint(ready),
            "fresh Identify plus exact checkpoint enables Resume");
        ready["connMode"] = "obd2";
        Check(!watch.MatchesReadyCheckpoint(ready),
            "connection mode changes cannot silently resume");

        Dictionary<string, object> command = watch.ResumeCommand();
        Check((string)command["op"] == "p1depthresume" &&
            (uint)command["sessionId"] == session &&
            (uint)command["expectedPart"] == part &&
            (string)command["moduleId"] == module &&
            (uint)command["profileFingerprint"] == fingerprint &&
            ((int[])command["p1Shuffle"])[0] == 2,
            "Resume sends the exact watched session and byte order");
        var ack = new Dictionary<string, object> {
            {"op", "p1depthresume"}, {"platform", "p1"},
            {"error", ""}, {"started", true}, {"moduleId", module},
            {"sessionId", session}, {"checkpointPart", part},
            {"prefixDepthRequested", "auto"}, {"pacingRequested", "auto"},
            {"profileId", profile},
            {"profileFingerprint", fingerprint}
        };
        Check(watch.MatchesResumeAck(ack),
            "firmware must acknowledge the same session before UI attaches");
        ack["profileFingerprint"] = fingerprint + 1;
        Check(!watch.MatchesResumeAck(ack),
            "mismatched firmware acknowledgement cannot be accepted");
        Console.WriteLine("P1 reconnect watch: " + checks + " checks passed.");
    }
}
