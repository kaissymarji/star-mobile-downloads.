using System;
using System.Collections.Generic;

internal static class P1DepthConfirmationTests
{
    private static int checks;
    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    public static void Main()
    {
        Check(P1DepthConfirmation.RequestedMode(0) == "auto" &&
            P1DepthConfirmation.RequestedMode(1) == "3" &&
            P1DepthConfirmation.RequestedMode(2) == "2",
            "UI choices map to explicit firmware modes");
        var savedFound = new Dictionary<string, object> {
            {"searchState", "found"}, {"pinVerified", true},
            {"canReleased", true}, {"foundHydrated", true},
            {"pinCurrentAuthorizationVerified", false}
        };
        Check(P1DepthConfirmation.SavedFound(savedFound) &&
            !P1DepthConfirmation.CurrentFound(savedFound),
            "a cold hydrated Found record remains a saved result");
        savedFound["foundHydrated"] = false;
        savedFound["pinCurrentAuthorizationVerified"] = true;
        Check(P1DepthConfirmation.CurrentFound(savedFound) &&
            !P1DepthConfirmation.SavedFound(savedFound),
            "a verified in-session result remains current after CAN release");
        var terminalDepth = new Dictionary<string, object> {
            {"op", "p1depthstatus"}, {"platform", "p1"},
            {"searchProfile", "depth"}, {"searchState", "found"},
            {"part", 23456789u}, {"sessionId", 930814629u},
            {"moduleId", "SHOP-ANY-P1"}, {"profileId", "P1-DEPTH-S2"},
            {"profileFingerprint", 180573126u},
            {"prefixDepthRequested", "auto"}, {"prefixDepthActive", 3},
            {"shuffleConfirmed", true},
            {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"pinVerified", true}, {"pinCurrentAuthorizationVerified", true},
            {"foundHydrated", false}, {"canReleased", true},
            {"canReady", false}, {"rmtReady", false},
            {"programmingMode", false}, {"exitTxFault", false},
            {"releaseFault", false}
        };
        var staleGeneric = new Dictionary<string, object> {
            {"op", "p1status"}, {"platform", "p1"},
            {"searchProfile", "depth"}, {"p1DepthCapable", true},
            {"state", "searching"}, {"search", "running"},
            {"part", 23456789u}, {"sessionId", 930814629u},
            {"depthSessionId", 930814629u},
            {"moduleLabel", "SHOP-ANY-P1"},
            {"profileId", "P1-DEPTH-S2"},
            {"profileFingerprint", 180573126u}, {"canReady", true}
        };
        Check(P1DepthConfirmation.ConfirmedStatus(terminalDepth,
                "SHOP-ANY-P1", 930814629u, 23456789u, "auto") &&
            P1DepthConfirmation.ReadyForDirectActions(terminalDepth) &&
            P1DepthConfirmation.FoundOverridesGeneric(staleGeneric,
                terminalDepth),
            "released verified depth Found supersedes a stale generic running sample");
        terminalDepth["pinCurrentAuthorizationVerified"] = false;
        terminalDepth["foundHydrated"] = true;
        Check(P1DepthConfirmation.FoundOverridesGeneric(staleGeneric,
                terminalDepth),
            "saved verified Found result keeps direct controls available");
        staleGeneric["sessionId"] = 930814630u;
        Check(!P1DepthConfirmation.FoundOverridesGeneric(staleGeneric,
                terminalDepth), "a new session cannot inherit Found controls");
        staleGeneric["sessionId"] = 930814629u;
        staleGeneric["part"] = 87654321u;
        Check(!P1DepthConfirmation.FoundOverridesGeneric(staleGeneric,
                terminalDepth), "another part cannot inherit Found controls");
        staleGeneric["part"] = 23456789u;
        staleGeneric["moduleLabel"] = "SHOP-OTHER-P1";
        Check(!P1DepthConfirmation.FoundOverridesGeneric(staleGeneric,
                terminalDepth), "another physical label cannot inherit Found controls");
        staleGeneric["moduleLabel"] = "SHOP-ANY-P1";
        terminalDepth["releaseFault"] = true;
        Check(!P1DepthConfirmation.ReadyForDirectActions(terminalDepth),
            "release fault keeps direct controls disabled");
        terminalDepth["releaseFault"] = false;
        terminalDepth["canReady"] = true;
        Check(!P1DepthConfirmation.ReadyForDirectActions(terminalDepth),
            "live CAN ownership keeps direct controls disabled");
        terminalDepth["canReady"] = false;
        var idle = new Dictionary<string, object> {
            {"op", "p1status"}, {"platform", "p1"},
            {"p1DepthCapable", true}, {"error", ""}
        };
        Check(P1DepthConfirmation.Capable(idle),
            "only an ESP capability echo enables depth controls");
        idle["error"] = "can_bus_off";
        Check(P1DepthConfirmation.Capable(idle),
            "runtime fault does not hide a session-bound Stop capability");
        idle["error"] = "";
        idle["p1DepthCapable"] = false;
        Check(!P1DepthConfirmation.Capable(idle),
            "legacy firmware cannot silently receive a depth request");
        bool freshRejected = false;
        try { P1DepthConfirmation.RequireFreshSearchCapability(idle); }
        catch (InvalidOperationException ex) {
            freshRejected = ex.Message.Contains("current ESP firmware");
        }
        Check(freshRejected,
            "new P1 searches require the commercial two-pass firmware");
        idle["p1DepthCapable"] = true;
        P1DepthConfirmation.RequireFreshSearchCapability(idle);
        checks++;
        idle["p1DepthCapable"] = false;
        var start = new Dictionary<string, object> {
            {"op", "p1depthstart"}, {"platform", "p1"},
            {"started", true}, {"sessionId", 145u},
            {"moduleId", "P1-UNIT-A"},
            {"prefixDepthRequested", "auto"},
            {"pacingRequested", "safe"}, {"part", 0},
            {"error", ""}
        };
        uint session;
        Check(P1DepthConfirmation.StartAck(start, "P1-UNIT-A", "auto",
            "safe", out session) && session == 145u,
            "asynchronous start accepted before hardware Identify completes");
        Check(!P1DepthConfirmation.StartAck(start, "P1-UNIT-A", "auto",
            "fast", out session),
            "start ACK cannot silently change requested pacing");
        var rejectedStart = new Dictionary<string, object> {
            {"op", "p1depthstart"}, {"error", "p1_depth_start_failed"}
        };
        var failedWorker = new Dictionary<string, object> {
            {"op", "p1depthstatus"}, {"platform", "p1"},
            {"searchProfile", "depth"}, {"searchState", "error"},
            {"sessionId", 145u}, {"moduleId", "P1-UNIT-A"},
            {"part", 0u}, {"fault", "p1_depth_worker_create_failed"},
            {"canReady", false}, {"rmtReady", false}
        };
        uint recoverySession;
        Check(P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", 12345678u, 100u, 0u, out recoverySession) &&
            recoverySession == 145u &&
            !P1DepthConfirmation.Running(failedWorker) &&
            P1DepthConfirmation.StartFailureDetail(rejectedStart,
                failedWorker, true).Contains("p1_depth_worker_create_failed"),
            "failed ESP worker creation is shown instead of generic Start error");
        failedWorker["searchState"] = "ranking";
        failedWorker["part"] = 12345678u;
        Check(P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", 12345678u, 100u, 0u, out recoverySession) &&
            P1DepthConfirmation.Running(failedWorker),
            "a lost ACK can identify a new running session by its module label");
        failedWorker["moduleId"] = "ID1000005524163";
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", 12345678u, 100u, 0u, out recoverySession) &&
            P1DepthConfirmation.StartStatusBelongs(failedWorker,
                "P1-UNIT-A", 12345678u, 100u, 145u,
                out recoverySession),
            "identity-renamed session is accepted when the ACK supplied its ID");
        failedWorker["profileId"] = P1DepthConfirmation.FreshProfileId;
        failedWorker["profileFingerprint"] = 2427102581u;
        failedWorker["prefixDepthRequested"] = "auto";
        failedWorker["pacingRequested"] = "safe";
        failedWorker["branchMode"] = false;
        Check(P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession) &&
            recoverySession == 145u,
            "lost ACK can own a fresh ID1 session matching part and depth profile");
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524164", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession),
            "a different Identify fingerprint cannot own the running session");
        failedWorker["profileId"] = "P1-DEPTH-OLD";
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession),
            "a different depth profile cannot be stopped after a lost ACK");
        failedWorker["profileId"] = P1DepthConfirmation.FreshProfileId;
        failedWorker["profileFingerprint"] = 0u;
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession),
            "an unconfirmed profile fingerprint cannot own a new session");
        failedWorker["profileFingerprint"] = 2427102581u;
        failedWorker["pacingRequested"] = "fast";
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession),
            "changed pacing cannot be attributed to the lost Start ACK");
        failedWorker["pacingRequested"] = "safe";
        failedWorker["prefixDepthRequested"] = "3";
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession),
            "changed rank depth cannot be attributed to the lost Start ACK");
        failedWorker["prefixDepthRequested"] = "auto";
        failedWorker["part"] = 23456789u;
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            100u, 0u, "auto", "safe", out recoverySession),
            "a different live part cannot be stopped through ID1 fallback");
        failedWorker["part"] = 12345678u;
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", "ID1000005524163", 12345678u,
            145u, 0u, "auto", "safe", out recoverySession),
            "the previous session cannot be stopped through ID1 fallback");
        failedWorker["part"] = 23456789u;
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", 12345678u, 100u, 145u, out recoverySession),
            "different live CEM cannot be stopped as the failed Start");
        failedWorker["part"] = 12345678u;
        failedWorker["moduleId"] = "P1-UNIT-A";
        Check(!P1DepthConfirmation.StartStatusBelongs(failedWorker,
            "P1-UNIT-A", 12345678u, 145u, 0u, out recoverySession),
            "a preexisting session with the same label cannot be stopped");
        Check(P1DepthConfirmation.StartFailureDetail(rejectedStart,
            failedWorker, false).Contains("p1_depth_start_failed"),
            "unrelated status fault does not override the Start response");
        Check(P1DepthConfirmation.StartResponseSession(start,
            "P1-UNIT-A") == 145u &&
            P1DepthConfirmation.StartResponseSession(start,
                "ANOTHER-UNIT") == 0u,
            "only a Start ACK for the requested label supplies ownership");
        var stopAck = new Dictionary<string, object> {
            {"op", "p1depthstop"}, {"platform", "p1"},
            {"sessionId", 145u}, {"stopping", true}, {"error", ""}
        };
        Check(P1DepthConfirmation.StartStopAck(stopAck, 145u) &&
            !P1DepthConfirmation.StartStopAck(stopAck, 146u),
            "Start recovery accepts only its session-bound Stop ACK");
        failedWorker["searchState"] = "cancelled";
        failedWorker["canReleased"] = true;
        Check(P1DepthConfirmation.StartStopReleased(failedWorker, 145u),
            "Start recovery verifies terminal CAN/RMT release");
        failedWorker["rmtReady"] = true;
        Check(!P1DepthConfirmation.StartStopReleased(failedWorker, 145u),
            "a live RMT peripheral is not mistaken for clean release");
        var resume = new Dictionary<string, object> {
            {"op", "p1depthresume"}, {"platform", "p1"},
            {"started", true}, {"sessionId", 145u},
            {"moduleId", "P1-UNIT-A"}, {"checkpointPart", 12345678u},
            {"profileId", "P1-DEPTH-V1"},
            {"profileFingerprint", 90210u}, {"part", 0},
            {"prefixDepthRequested", "auto"},
            {"pacingRequested", "safe"},
            {"error", ""}
        };
        Check(P1DepthConfirmation.ResumeAck(resume, "P1-UNIT-A",
            145u, 12345678u, "P1-DEPTH-V1", 90210u, "auto", "safe"),
            "resume ACK confirms exact saved module/session/profile before live identify");
        resume["profileFingerprint"] = 90211u;
        Check(!P1DepthConfirmation.ResumeAck(resume, "P1-UNIT-A",
            145u, 12345678u, "P1-DEPTH-V1", 90210u, "auto", "safe"),
            "a changed profile cannot resume the saved search");
        resume["profileFingerprint"] = 90210u;
        resume["prefixDepthRequested"] = "3";
        Check(P1DepthConfirmation.ResumeAck(resume, "P1-UNIT-A",
            145u, 12345678u, "P1-DEPTH-V1", 90210u, "3", "safe"),
            "saved three-byte request resumes independently of current selector");
        resume["prefixDepthRequested"] = "2";
        Check(P1DepthConfirmation.ResumeAck(resume, "P1-UNIT-A",
            145u, 12345678u, "P1-DEPTH-V1", 90210u, "2", "safe"),
            "saved two-byte request resumes independently of current selector");
        Check(!P1DepthConfirmation.ResumeAck(resume, "P1-UNIT-A",
            145u, 12345678u, "P1-DEPTH-V1", 90210u, "3", "safe"),
            "resume cannot silently swap a saved manual depth");
        Check(P1DepthConfirmation.ValidSavedResumePolicy("2", "safe") &&
            P1DepthConfirmation.ValidSavedResumePolicy("3", "fast") &&
            P1DepthConfirmation.ValidSavedResumePolicy("auto", "turbo") &&
            !P1DepthConfirmation.ValidSavedResumePolicy("4", "fast"),
            "only explicit saved depth and pacing values are accepted");
        var status = new Dictionary<string, object> {
            {"op", "p1depthstatus"}, {"platform", "p1"},
            {"sessionId", 145u}, {"moduleId", "P1-UNIT-A"},
            {"part", 12345678u}, {"profileId", "P1-DEPTH-V1"},
            {"profileFingerprint", 90210u},
            {"prefixDepthRequested", "auto"},
            {"prefixDepthActive", 0},
            {"searchState", "ranking"},
            {"checkpointResumable", true},
            {"identitySource", "depth_live"},
            {"liveIdentity", "12345678"},
            {"shuffleConfirmed", true},
            {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"error", ""}
        };
        Check(P1DepthConfirmation.ConfirmedStatus(status, "P1-UNIT-A",
            145u, 12345678u, "auto"),
            "live part, session, profile and shuffle confirm firmware state");
        string confirmedModule;
        Check(P1DepthConfirmation.ConfirmedFreshStart(status, "P1-UNIT-A",
            "", 145u, 12345678u, "auto", out confirmedModule) &&
            confirmedModule == "P1-UNIT-A",
            "legacy manual label is confirmed only after live status");
        status["moduleId"] = "ID1000005524163";
        Check(P1DepthConfirmation.ConfirmedFreshStart(status, "P1-UNIT-A",
            "ID1000005524163", 145u, 12345678u, "auto",
            out confirmedModule) &&
            confirmedModule == "ID1000005524163",
            "depth status adopts an ID1 matching fresh Identify without raw 50 96 fields");
        Check(P1DepthConfirmation.WaitForFreshStart(delegate { return status; },
            "P1-UNIT-A", "ID1000005524163", 145u, 12345678u,
            "auto", 1000) == "ID1000005524163",
            "a live ranked session confirms the Identify fingerprint");
        Check(!P1DepthConfirmation.ConfirmedFreshStart(status, "P1-UNIT-A",
            "ID1000005524164", 145u, 12345678u, "auto",
            out confirmedModule),
            "P1 start rejects a different Identify ID1");
        status["searchState"] = "starting";
        status["checkpointResumable"] = false;
        Check(!P1DepthConfirmation.ConfirmedFreshStart(status, "P1-UNIT-A",
            "ID1000005524163", 145u, 12345678u, "auto",
            out confirmedModule),
            "queued Start is not confirmed before the worker has saved a checkpoint");
        status["searchState"] = "error";
        status["fault"] = "p1_depth_checkpoint_begin_failed";
        status["checkpointResumable"] = false;
        status["identitySource"] = "checkpoint_record";
        bool faultReported = false;
        try {
            P1DepthConfirmation.WaitForFreshStart(delegate { return status; },
                "P1-UNIT-A", "ID1000005524163", 145u, 12345678u,
                "auto", 1000);
        } catch (InvalidOperationException ex) {
            faultReported = ex.Message.StartsWith(
                    "ESP P1 start stopped: P1 fault: p1_depth_checkpoint_begin_failed",
                    StringComparison.Ordinal) &&
                !ex.Message.Contains("identity differs");
        }
        Check(faultReported,
            "terminal checkpoint fault is reported before an identity mismatch");
        status["moduleId"] = "P1-UNIT-A";
        status.Remove("fault");
        status["sessionId"] = 146u;
        Check(!P1DepthConfirmation.ConfirmedStatus(status, "P1-UNIT-A",
            145u, 12345678u, "auto"),
            "status from another session is rejected");
        status["sessionId"] = 145u;
        status["shuffle"] = new object[] { 2, 2, 5, 0, 3, 1 };
        Check(!P1DepthConfirmation.ConfirmedStatus(status, "P1-UNIT-A",
            145u, 12345678u, "auto"),
            "invalid firmware byte order is rejected");
        status["shuffle"] = new object[] { 2, 4, 5, 0, 3, 1 };
        status["prefixDepthActive"] = 2;
        status["fallbackReason"] = "b2_inconclusive";
        status["searchState"] = "incomplete";
        Check(P1DepthConfirmation.ConfirmedLabel(status).Contains(
                "2 ranked bytes") &&
            P1DepthConfirmation.Terminal(status) &&
            P1DepthConfirmation.FaultLabel(status).Contains("resume"),
            "bounded two-byte fallback is displayed as incomplete, never found");
        status["rankPosition"] = 1;
        status["rankCompletedCells"] = 100;
        status["rankConfident"] = new object[] { true, false, false };
        Check(P1DepthConfirmation.RankRemainingProbes(status) == 700000L &&
            P1DepthConfirmation.Phase(status) == 3,
            "rank remaining and phase derive from depth worker status");
        status["rankCallsPerPosition"] = 54400u;
        Check(P1DepthConfirmation.RankRemainingProbes(status) ==
                (100L * 96L + 35200L + 54400L),
            "v8 progressive rank remaining derives from 54400-call two-pass schedule");
        status.Remove("rankCallsPerPosition");
        status["beamActive"] = true;
        status["beamStage"] = 1;
        status["beamCursor"] = 1;
        status["beamCount"] = 3;
        Check(P1DepthConfirmation.BeamLabel(status) == "B1 rank 2/3" &&
            P1DepthConfirmation.ConfirmedLabel(status).Contains("B1 rank 2/3") &&
            P1DepthConfirmation.RankRemainingProbes(status) == 1900000L,
            "conditional beam rank shows its parent and remaining work");
        status["beamStage"] = 2;
        Check(P1DepthConfirmation.BeamLabel(status) == "B2 rank 2/3" &&
            P1DepthConfirmation.RankRemainingProbes(status) == 700000L,
            "second conditional rank tier keeps its own ETA");
        status["beamStage"] = 4;
        Check(P1DepthConfirmation.BeamLabel(status) == "prefix sweep 2/3" &&
            P1DepthConfirmation.RankRemainingProbes(status) == 0,
            "beam sweep is labeled without rank time distortion");
        status["beamStage"] = 2;
        status["beamCursor"] = 4;
        status["beamCount"] = 9;
        Check(P1DepthConfirmation.BeamLabel(status) == "B2 rank 5/9" &&
            P1DepthConfirmation.RankRemainingProbes(status) == 2300000L,
            "P1 tree B2 rank includes future parent work");
        status["beamStage"] = 3;
        status["beamCursor"] = 12;
        status["beamCount"] = 27;
        Check(P1DepthConfirmation.BeamLabel(status) ==
                "depth-2 branch 5/9" &&
            P1DepthConfirmation.RankRemainingProbes(status) == 0,
            "P1 tree depth-two sweep names its active branch");
        status["beamStage"] = 4;
        status["beamCursor"] = 17;
        Check(P1DepthConfirmation.BeamLabel(status) ==
                "depth-3 branch 18/27",
            "P1 tree depth-three sweep names its active branch");
        status["beamCursor"] = 27;
        Check(P1DepthConfirmation.BeamLabel(status) == "" &&
            P1DepthConfirmation.RankRemainingProbes(status) == -1,
            "out-of-range P1 tree cursor is rejected");
        status["beamStage"] = 1;
        status["beamCursor"] = 1;
        status["beamCount"] = 3;
        status["prefixDepthRequested"] = "2";
        Check(P1DepthConfirmation.RankRemainingProbes(status) == 700000L,
            "manual depth-two tree does not invent B2 rank work");
        status["prefixDepthRequested"] = "auto";
        status["beamActive"] = false;
        status["searchState"] = "ranking";
        int locked, active;
        P1DepthConfirmation.WireMasks(status, out locked, out active);
        Check(locked == 1 << 2 && active == 1 << 4,
            "confirmed logical rank positions map through the ESP shuffle");
        status["rankConfident"] = new object[] { false, true, true };
        status["rankDecision"] = new object[] {
            "selection_restored", "stable", "stable" };
        status["searchState"] = "sweeping";
        P1DepthConfirmation.WireMasks(status, out locked, out active);
        Check(locked == ((1 << 2) | (1 << 4) | (1 << 5)) &&
            active == ((1 << 0) | (1 << 1) | (1 << 3)),
            "a checkpoint-restored B0 is shown as ranked during sweep");
        status["searchState"] = "incomplete";
        status["prefixDepthRequested"] = "3";
        Check(P1DepthConfirmation.ConfirmedLabel(status).Contains(
                "REQUESTED 3 · active 2") &&
            P1DepthConfirmation.ConfirmedStatus(status, "P1-UNIT-A",
                145u, 12345678u, "3"),
            "manual three-byte request visibly reports automatic two-byte fallback");
        status["lockout"] = "can_bus_off";
        Check(P1DepthConfirmation.FaultLabel(status).Contains("lockout"),
            "firmware lockout is visible to the operator");
        status["lockout"] = "";
        status["searchState"] = "prefix_exhausted";
        Check(P1DepthConfirmation.Terminal(status) &&
            P1DepthConfirmation.FaultLabel(status).Contains("another prefix"),
            "one three-byte prefix exhaustion is not reported as global exhaustion");
        status["searchState"] = "inconclusive";
        Check(P1DepthConfirmation.Terminal(status) &&
            P1DepthConfirmation.FaultLabel(status).Contains("no suffix sweep"),
            "weak B0/B1 evidence stops before a suffix sweep");
        status["exitTxFault"] = true;
        Check(P1DepthConfirmation.FaultLabel(status).Contains(
            "exit transmission fault"),
            "CEM exit TX fault remains visible after ESP CAN release");
        var reveal = new Dictionary<string, object> {
            {"op", "p1depthreveal"}, {"platform", "p1"},
            {"sessionId", 145u}, {"moduleId", "P1-UNIT-A"},
            {"part", 12345678u}, {"profileId", "P1-DEPTH-V1"},
            {"profileFingerprint", 90210u},
            {"verified", true}, {"confirmationCount", 2},
            {"pinEncoding", "wire"},
            {"wirePin", "112233445566"},
            {"logicalPin", "033039155401"}, {"error", ""}
        };
        string pin;
        Check(P1DepthConfirmation.VerifiedWirePin(reveal, 145u,
            "P1-UNIT-A", 12345678u, out pin) &&
            pin == "112233445566",
            "only the verified wire-order PIN is returned for unlock");
        Check(P1DepthConfirmation.SavedRevealLabel(true).Contains("wire-order") &&
            P1DepthConfirmation.SavedRevealLabel(true).Contains("not rechecked"),
            "depth reveal is labeled as a saved result without a live CEM recheck");
        Check(P1DepthConfirmation.SavedRevealLabel(false).Contains("Saved P1 PIN") &&
            P1DepthConfirmation.SavedRevealLabel(false).Contains("not rechecked"),
            "legacy reveal is also labeled as a saved result");
        reveal["pinEncoding"] = "logical";
        Check(!P1DepthConfirmation.VerifiedWirePin(reveal, 145u,
            "P1-UNIT-A", 12345678u, out pin),
            "wrong PIN byte-order encoding cannot be displayed");
        Console.WriteLine("P1 depth confirmation checks passed: " + checks);
    }
}
