using System;
using System.Collections.Generic;

internal static class FirmwareConfirmationTests
{
    private static int checks;
    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }
    public static void Main()
    {
        var savedResult = new Dictionary<string, object> {
            {"op", "p1status"}, {"platform", "p1"},
            {"state", "found"}, {"hasPin", true},
            {"moduleId", "ID1000005524163"},
            {"part", 12345678u}, {"identified", false},
            {"liveIdentityConfirmed", false},
            {"pinOrigin", "saved_checkpoint"}
        };
        Check(!FirmwareConfirmation.SearchBoundToLive(savedResult) &&
            FirmwareConfirmation.SavedResultLabel(savedResult).Contains(
                "has not been rechecked"),
            "saved PIN after FF C8 remains visible without a live-CEM claim");
        savedResult["identified"] = true;
        savedResult["liveIdentityConfirmed"] = true;
        savedResult["identityFingerprint"] = "ID1000005524163";
        savedResult["serialCandidate"] = "000005524163";
        savedResult["identityRepeatConfirmed"] = true;
        savedResult["identitySource"] = "unverified_50_96";
        savedResult["identityConfidence"] = "fingerprint";
        Check(!FirmwareConfirmation.SearchBoundToLive(savedResult) &&
            FirmwareConfirmation.SavedResultLabel(savedResult).Contains(
                "PIN has not been reauthorized"),
            "matching ID1 after Identify does not reauthorize a hydrated PIN");
        savedResult["pinCurrentAuthorizationVerified"] = true;
        Check(FirmwareConfirmation.SearchBoundToLive(savedResult) &&
            FirmwareConfirmation.SavedResultLabel(savedResult).Contains(
                "PIN verified on the connected CEM"),
            "fresh matching ID1 plus current PIN authorization permits live wording");
        savedResult["serialCandidate"] = "000005524164";
        Check(!FirmwareConfirmation.SearchBoundToLive(savedResult),
            "same-part but different ID1 cannot be described as a live match");
        savedResult.Remove("pinCurrentAuthorizationVerified");
        savedResult["serialCandidate"] = "000005524163";
        Check(!FirmwareConfirmation.SearchBoundToLive(savedResult),
            "older firmware without a current authorization echo stays saved-only");
        var pacing = new Dictionary<string, object> {
            {"op", "p1pacing"}, {"platform", "p1"}, {"state", "idle"},
            {"pacingRequested", "fast"}, {"pacingActive", "safe"}
        };
        Check(FirmwareConfirmation.IsPacingAck(pacing, "p1", "fast"),
            "firmware echo accepts requested Fast with Safe fallback");
        Check(!FirmwareConfirmation.IsPacingAck(pacing, "p1", "turbo"),
            "mismatched pacing echo cannot confirm selection");
        pacing["op"] = "p1status";
        Check(!FirmwareConfirmation.IsPacingAck(pacing, "p1", "fast"),
            "stale status is not an Apply acknowledgement");
        var mode = new Dictionary<string, object> {
            {"op", "connmode"}, {"platform", "p2"}, {"connMode", "obd2"}
        };
        Check(FirmwareConfirmation.IsConnectionAck(mode, "p2", "obd2") &&
            !FirmwareConfirmation.IsConnectionAck(mode, "p1", "obd2"),
            "connection echo is platform bound");
        var shuffle = new Dictionary<string, object> {
            {"op", "p1shuffle"}, {"platform", "p1"},
            {"shuffleSource", "override"},
            {"p1Shuffle", new object[] { 2, 4, 5, 0, 3, 1 }}
        };
        Check(FirmwareConfirmation.IsP1ShuffleAck(shuffle,
            new int[] { 2, 4, 5, 0, 3, 1 }),
            "matching six-index shuffle confirmed");
        shuffle["shuffleSource"] = "manual_pending";
        Check(FirmwareConfirmation.IsP1ShuffleAck(shuffle,
            new int[] { 2, 4, 5, 0, 3, 1 }),
            "firmware pending manual shuffle confirms Apply");
        Check(!FirmwareConfirmation.IsP1ShuffleAck(shuffle,
            new int[] { 0, 1, 2, 3, 4, 5 }),
            "different byte order is not confirmed");
        var p2Checkpoint = new Dictionary<string, object> {
            {"op", "status"}, {"platform", "p2"},
            {"state", "resume_required"}, {"search", "idle"},
            {"part", 23456789u}, {"identified", true},
            {"checkpoint", true}, {"checkpointResumable", true},
            {"storageReady", true}, {"checkpointPart", 23456789u},
            {"moduleId", "ID1000005524163"},
            {"checkpointModule", "ID1000005524163"},
            {"sessionId", 321u}, {"checkpointSessionId", 321u},
            {"profileId", "P2-COMBINED-S4"},
            {"profileFingerprint", 987654321u},
            {"profileSchema", 8}, {"rankProfile", "standard"},
            {"connMode", "bench"}, {"checkpointConnMode", "bench"},
            {"checkpointShuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"checkpointShuffleSource", "default"},
            {"identityConfidence", "fingerprint"},
            {"identitySource", "unverified_50_96"},
            {"identityRepeatConfirmed", true},
            {"identityFingerprint", "ID1000005524163"},
            {"serialCandidate", "000005524163"}
        };
        Check(FirmwareConfirmation.CanResumeP2(p2Checkpoint),
            "live part, observed module, session, profile and saved order enable P2 Resume");
        p2Checkpoint["checkpointModule"] = "P2-ABCDEF01234567";
        p2Checkpoint["moduleId"] = "P2-ABCDEF01234567";
        Check(!FirmwareConfirmation.CanResumeP2(p2Checkpoint),
            "automatically generated P2 session labels cannot enable Resume");
        p2Checkpoint["checkpointModule"] = "P2-MANUAL-UNIT001";
        p2Checkpoint["moduleId"] = "P2-MANUAL-UNIT001";
        Check(FirmwareConfirmation.CanResumeP2(p2Checkpoint),
            "operator-labeled P2 checkpoint can Resume with confirmation");
        p2Checkpoint["checkpointModule"] = "ID1000005524163";
        p2Checkpoint["moduleId"] = "ID1000005524163";
        var p2Changed = new Dictionary<string, object>(p2Checkpoint);
        p2Changed["checkpointSessionId"] = 322u;
        Check(!FirmwareConfirmation.CanResumeP2(p2Changed),
            "different P2 session cannot enable Resume");
        p2Changed["checkpointSessionId"] = 321u;
        p2Changed["identityFingerprint"] = "ID1000007542510";
        Check(!FirmwareConfirmation.CanResumeP2(p2Changed),
            "same-part P2 module with different observed ID1 cannot Resume");
        p2Changed["identityFingerprint"] = "ID1000005524163";
        p2Changed["checkpointShuffle"] =
            new object[] { 2, 4, 5, 0, 3, 3 };
        Check(!FirmwareConfirmation.CanResumeP2(p2Changed),
            "invalid saved P2 byte order cannot enable Resume");
        p2Changed["checkpointShuffle"] =
            new object[] { 2, 4, 5, 0, 3, 1 };
        p2Changed["profileFingerprint"] = 987654322u;
        Check(FirmwareConfirmation.CanResumeP2(p2Changed) &&
            !FirmwareConfirmation.SameP2Checkpoint(p2Checkpoint, p2Changed),
            "changed profile fingerprint is rejected after explicit selection");
        p2Changed["profileFingerprint"] = 987654321u;
        p2Changed["search"] = "running";
        Check(!FirmwareConfirmation.CanResumeP2(p2Changed),
            "running P2 search cannot enable Resume");
        p2Changed["search"] = "idle";
        p2Changed["identified"] = false;
        Check(!FirmwareConfirmation.CanResumeP2(p2Changed),
            "saved part without a fresh P2 Identify cannot enable Resume");
        p2Changed["identified"] = true;
        Check(FirmwareConfirmation.SameP2Checkpoint(p2Checkpoint, p2Changed),
            "unchanged saved P2 checkpoint remains bound after Identify");
        var checkpoint = new Dictionary<string, object> {
            {"op", "p1status"}, {"platform", "p1"}, {"state", "stopped"},
            {"part", 23456789}, {"identified", true},
            {"checkpoint", true}, {"checkpointResumable", true},
            {"storageReady", true}, {"checkpointPart", 23456789},
            {"checkpointModule", "SHOP-CEM-UNIT-01"},
            {"sessionId", 12345}, {"checkpointSessionId", 12345},
            {"profileId", "P1-S3-ACK80"},
            {"checkpointProfileId", "P1-S3-ACK80"},
            {"profileFingerprint", 987654321u},
            {"checkpointProfileFingerprint", 987654321u},
            {"p1Shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"checkpointShuffle", new object[] { 2, 4, 5, 0, 3, 1 }}
        };
        Check(FirmwareConfirmation.CanResumeP1(checkpoint),
            "bound live part, token, shuffle, and resumable checkpoint enable Resume");
        checkpoint["checkpointModule"] = "P1-456789ABCDEF12";
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "automatically generated P1 session labels cannot enable Resume");
        checkpoint["checkpointModule"] = "SHOP-CEM-UNIT-01";
        checkpoint["identified"] = false;
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "historical part without fresh identity cannot enable Resume");
        checkpoint["identified"] = true;
        checkpoint["checkpointSessionId"] = 0;
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "missing firmware session nonce cannot enable Resume");
        checkpoint["checkpointSessionId"] = 12345;
        checkpoint["sessionId"] = 12346;
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "different active firmware session cannot enable Resume");
        checkpoint["sessionId"] = 12345;
        checkpoint["checkpointProfileFingerprint"] = 987654322u;
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "changed profile fingerprint cannot enable Resume");
        checkpoint["checkpointProfileFingerprint"] = 987654321u;
        checkpoint["checkpointShuffle"] = new object[] { 0, 1, 2, 3, 4, 5 };
        Check(FirmwareConfirmation.CanResumeP1(checkpoint),
            "saved resume order may differ from a fresh Start's active order");
        checkpoint["checkpointShuffle"] = new object[] { 0, 1, 2, 3, 3, 5 };
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "malformed saved byte order cannot enable Resume");
        checkpoint["checkpointShuffle"] =
            new object[] { 2, 4, 5, 0, 3, 1 };
        checkpoint["checkpointResumable"] = false;
        checkpoint["checkpointSessionId"] = 0;
        Check(!FirmwareConfirmation.CanResumeP1(checkpoint),
            "read-only v1 P1S3 checkpoint cannot resume");
        checkpoint["p1DepthCapable"] = true;
        checkpoint["depthCheckpoint"] = true;
        checkpoint["depthCheckpointResumable"] = true;
        checkpoint["depthCheckpointPart"] = 23456789;
        checkpoint["depthCheckpointModule"] = "SHOP-CEM-UNIT-01";
        checkpoint["depthCheckpointSessionId"] = 54321u;
        checkpoint["depthCheckpointProfileId"] = "P1-DEPTH-V1";
        checkpoint["depthCheckpointProfileFingerprint"] = 123456u;
        checkpoint["depthCheckpointPrefixDepthRequested"] = "3";
        checkpoint["depthCheckpointPacingRequested"] = "safe";
        checkpoint["depthCheckpointShuffle"] =
            new object[] { 0, 1, 2, 3, 4, 5 };
        checkpoint["identified"] = false;
        Check(FirmwareConfirmation.CanResumeP1Depth(checkpoint),
            "depth checkpoint discovered after reboot before live Identify");
        checkpoint["depthCheckpointModule"] = "P1-456789ABCDEF12";
        Check(!FirmwareConfirmation.CanResumeP1Depth(checkpoint),
            "automatically generated P1 depth labels cannot enable Resume");
        checkpoint["depthCheckpointModule"] = "SHOP-CEM-UNIT-01";
        checkpoint["depthCheckpointPrefixDepthRequested"] = "2";
        Check(FirmwareConfirmation.CanResumeP1Depth(checkpoint),
            "saved manual two-byte depth can resume after reboot");
        checkpoint["depthCheckpointShuffle"] =
            new object[] { 0, 0, 2, 3, 4, 5 };
        Check(!FirmwareConfirmation.CanResumeP1Depth(checkpoint),
            "invalid saved depth byte order cannot enable Resume");
        checkpoint["depthCheckpointShuffle"] =
            new object[] { 0, 1, 2, 3, 4, 5 };
        checkpoint["depthCheckpointPrefixDepthRequested"] = "4";
        Check(!FirmwareConfirmation.CanResumeP1Depth(checkpoint),
            "invalid saved depth policy cannot enable Resume");
        Console.WriteLine("Firmware confirmation checks passed: " + checks);
    }
}
