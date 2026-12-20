using System;
using System.Collections.Generic;

internal static class P2ByteOrderTests
{
    private static int checks;
    private static void Check(bool value, string message)
    {
        checks++;
        if (!value) throw new Exception(message);
    }

    public static void Main()
    {
        int[] selected;
        Check(P2ByteOrder.TryParse(" 2, 4,5,0,3,1 ", out selected) &&
            P2ByteOrder.Format(selected) == "2,4,5,0,3,1",
            "manual logical-to-wire order parses canonically");
        int[] unused;
        Check(!P2ByteOrder.TryParse("2,4,5,0,3,3", out unused) &&
            !P2ByteOrder.TryParse("2,4,5,0,3", out unused) &&
            !P2ByteOrder.TryParse("2,4,5,0,3,6", out unused) &&
            !P2ByteOrder.TryParse("2,4,5,0,3,1,0", out unused),
            "duplicate, truncated, and out-of-range orders fail closed");
        var reply = new Dictionary<string, object> {
            {"p2Shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"byteOrder", "2,4,5,0,3,1"},
            {"shuffleSource", "manual"}
        };
        Check(P2ByteOrder.Confirmed(reply, selected, true),
            "matching ESP manual echo is confirmed");
        Check(!P2ByteOrder.Confirmed(reply, selected, false),
            "manual selection cannot be mistaken for default");
        reply["byteOrder"] = "3,1,5,0,2,4";
        Check(!P2ByteOrder.Confirmed(reply, selected, true),
            "text and array echoes cannot drift");
        reply["byteOrder"] = "2,4,5,0,3,1";
        reply["p2Shuffle"] = new object[] { 2, 4, 5, 0, 3, 3 };
        Check(!P2ByteOrder.Confirmed(reply, selected, true),
            "malformed firmware echo fails closed");
        reply["p2Shuffle"] = new object[] { 2, 4, 5, 0, 3, 1 };
        reply["checkpointShuffle"] = new object[] { 2, 4, 5, 0, 3, 1 };
        reply["checkpointShuffleSource"] = "manual";
        int[] savedOrder;
        bool savedManual;
        Check(P2ByteOrder.TryCheckpointEcho(reply, out savedOrder,
                out savedManual) && savedManual &&
            P2ByteOrder.Same(savedOrder, selected),
            "saved manual order is read from the checkpoint echo");
        reply["checkpointShuffleSource"] = "unconfirmed";
        Check(!P2ByteOrder.TryCheckpointEcho(reply, out savedOrder,
                out savedManual),
            "unknown checkpoint source cannot authorize resume");
        reply["op"] = "p2start0";
        reply["platform"] = "p2";
        reply["part"] = 12345678;
        reply["moduleLabel"] = "P2-ABCDEF01234567";
        reply["connMode"] = "bench";
        reply["sessionId"] = 43;
        reply["profileId"] = "P2-COMBINED-S4";
        reply["rankProfile"] = "standard";
        reply["profileSchema"] = 8;
        reply["profileFingerprint"] = 12345;
        reply["error"] = "";
        reply["freshProfileSchema"] = 8;
        reply["freshProfileId"] = "P2-COMBINED-S4";
        reply["freshProfileFingerprint"] = 67890;
        Check(P2ByteOrder.ConfirmedFreshCapability(reply, "bench"),
            "fresh schema-eight capability is confirmed before reset");
        reply["profileSchema"] = 7;
        reply["profileId"] = "P2-COMBINED-S3";
        Check(P2ByteOrder.ConfirmedFreshCapability(reply, "bench"),
            "saved legacy checkpoint does not hide fresh capability");
        reply.Remove("freshProfileSchema");
        Check(!P2ByteOrder.ConfirmedFreshCapability(reply, "bench"),
            "old firmware without a fresh capability cannot replace FRAM");
        reply["freshProfileSchema"] = 7;
        Check(!P2ByteOrder.ConfirmedFreshCapability(reply, "bench"),
            "legacy fresh-capability schema is rejected");
        reply["freshProfileSchema"] = 8;
        reply["freshProfileId"] = "P2-COMBINED-R4";
        Check(!P2ByteOrder.ConfirmedFreshCapability(reply, "bench"),
            "wrong fresh profile ID is rejected");
        reply["freshProfileId"] = "P2-COMBINED-S4";
        reply["freshProfileFingerprint"] = 0;
        Check(!P2ByteOrder.ConfirmedFreshCapability(reply, "bench"),
            "unbound fresh capability is rejected");
        reply["freshProfileFingerprint"] = 67890;
        Check(!P2ByteOrder.ConfirmedFreshCapability(reply, "obd2"),
            "fresh capability belongs to the confirmed connection mode");
        reply["profileSchema"] = 8;
        reply["profileId"] = "P2-COMBINED-S4";
        Check(P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard"),
            "start response binds live part, physical label, session, profile and order");
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "robust"),
            "wrong rank profile cannot be accepted as confirmed");
        reply["profileSchema"] = 6;
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard"),
            "older profile schema cannot be accepted as confirmed");
        reply["profileSchema"] = 8;
        reply["rankProfile"] = "robust";
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "robust"),
            "rank profile and firmware profile ID must agree");
        reply["rankProfile"] = "standard";
        reply["profileFingerprint"] = 0;
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard"),
            "missing profile binding is rejected");
        reply["profileFingerprint"] = 12345;
        reply["profileId"] = "P2-COMBINED-S3";
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard"),
            "legacy ID paired with fresh schema is rejected");
        reply["profileSchema"] = 7;
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard"),
            "fresh start cannot silently use legacy ranking policy");
        reply["op"] = "p2resume";
        Check(P2ByteOrder.ConfirmedStart(reply, "p2resume", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard") &&
            P2ByteOrder.ConfirmedLegacyRankProfile(reply, "standard", "bench"),
            "explicit resume retains the legacy ranking policy");
        reply["profileId"] = "P2-COMBINED-S4";
        Check(!P2ByteOrder.ConfirmedStart(reply, "p2resume", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "standard"),
            "fresh ID paired with legacy schema is rejected on resume");
        reply["profileId"] = "P2-COMBINED-R3";
        reply["rankProfile"] = "robust";
        Check(P2ByteOrder.ConfirmedStart(reply, "p2resume", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "robust"),
            "legacy robust checkpoint remains explicitly resumable");
        reply["profileId"] = "P2-COMBINED-R4";
        reply["profileSchema"] = 8;
        reply["op"] = "p2start0";
        Check(P2ByteOrder.ConfirmedStart(reply, "p2start0", 12345678u,
                "P2-ABCDEF01234567", "bench", selected, true,
                "robust"),
            "fresh robust profile uses schema eight");
        var found = new Dictionary<string, object> {
            {"op", "p2status"}, {"platform", "p2"},
            {"state", "found"}, {"search", "verified"},
            {"part", 12345678}, {"checkpointPart", 12345678},
            {"moduleId", "P2-ABCDEF01234567"},
            {"checkpointModule", "P2-ABCDEF01234567"},
            {"sessionId", 43}, {"checkpointSessionId", 43},
            {"profileId", "P2-COMBINED-S4"},
            {"profileSchema", 8}, {"rankProfile", "standard"},
            {"connMode", "bench"},
            {"profileFingerprint", 12345},
            {"checkpointShuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"checkpointShuffleSource", "manual"}
        };
        var reveal = new Dictionary<string, object> {
            {"op", "p2reveal"}, {"platform", "p2"},
            {"identityBound", true}, {"verified", true},
            {"part", 12345678},
            {"moduleLabel", "P2-ABCDEF01234567"},
            {"sessionId", 43}, {"profileId", "P2-COMBINED-S4"},
            {"profileFingerprint", 12345},
            {"p2Shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
            {"shuffleSource", "manual"}
        };
        Check(P2ByteOrder.ConfirmedReveal(found, reveal),
            "fresh Found status and reveal have the same module tuple");
        Check(P2ByteOrder.SavedRevealLabel(true).Contains("ESP checkpoint") &&
            P2ByteOrder.SavedRevealLabel(true).Contains("not rechecked"),
            "bound reveal is labeled as saved checkpoint, not a live CEM check");
        Check(P2ByteOrder.SavedRevealLabel(false).Contains("identity unconfirmed") &&
            P2ByteOrder.SavedRevealLabel(false).Contains("not rechecked"),
            "legacy reveal is labeled as unbound and not live rechecked");
        found["profileSchema"] = 7;
        Check(!P2ByteOrder.ConfirmedReveal(found, reveal),
            "Found status with inconsistent schema and profile cannot reveal");
        found["profileSchema"] = 8;
        found["profileId"] = "P2-COMBINED-S3";
        found["profileSchema"] = 7;
        reveal["profileId"] = "P2-COMBINED-S3";
        Check(P2ByteOrder.ConfirmedReveal(found, reveal),
            "verified legacy checkpoint can still reveal its saved result");
        found["profileId"] = "P2-COMBINED-S4";
        found["profileSchema"] = 8;
        reveal["profileId"] = "P2-COMBINED-S4";
        reveal["sessionId"] = 44;
        Check(!P2ByteOrder.ConfirmedReveal(found, reveal),
            "PIN from another firmware session is rejected");
        reveal["sessionId"] = 43;
        reveal["p2Shuffle"] = new object[] { 3, 1, 5, 0, 2, 4 };
        Check(!P2ByteOrder.ConfirmedReveal(found, reveal),
            "PIN reply with different checkpoint byte order is rejected");
        Console.WriteLine("P2 byte-order confirmation checks passed: " + checks);
    }
}
