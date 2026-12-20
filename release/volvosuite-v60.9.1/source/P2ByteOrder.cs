using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;

// P2 logical PIN byte -> 50 BE request byte. The UI only displays an active
// order after the ESP has echoed a complete permutation for this session.
internal static class P2ByteOrder
{
    internal static bool TryParse(string text, out int[] order)
    {
        order = null;
        if (String.IsNullOrWhiteSpace(text)) return false;
        string[] parts = text.Split(',');
        if (parts.Length != 6) return false;
        var parsed = new int[6];
        int seen = 0;
        for (int i = 0; i < parsed.Length; i++) {
            int value;
            if (!Int32.TryParse(parts[i].Trim(), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) ||
                value < 0 || value >= 6 || (seen & (1 << value)) != 0)
                return false;
            parsed[i] = value;
            seen |= 1 << value;
        }
        if (seen != 0x3f) return false;
        order = parsed;
        return true;
    }

    internal static bool TryEcho(Dictionary<string, object> reply,
        out int[] order)
    {
        order = null;
        object raw;
        if (reply == null || !reply.TryGetValue("p2Shuffle", out raw))
            return false;
        int[] parsed;
        if (!TryList(raw, out parsed)) return false;
        object rawText;
        if (reply.TryGetValue("byteOrder", out rawText)) {
            int[] textOrder;
            if (!TryParse(Convert.ToString(rawText,
                    CultureInfo.InvariantCulture), out textOrder) ||
                !Same(parsed, textOrder)) return false;
        }
        order = parsed;
        return true;
    }

    internal static bool TryCheckpointEcho(Dictionary<string, object> reply,
        out int[] order, out bool manual)
    {
        order = null;
        manual = false;
        object raw, source;
        if (reply == null ||
            !reply.TryGetValue("checkpointShuffle", out raw) ||
            !reply.TryGetValue("checkpointShuffleSource", out source) ||
            !TryList(raw, out order)) return false;
        string label = Convert.ToString(source,
            CultureInfo.InvariantCulture);
        if (label != "manual" && label != "default") return false;
        manual = label == "manual";
        return true;
    }

    private static bool TryList(object raw, out int[] order)
    {
        order = null;
        IList list = raw as IList;
        if (list == null || list.Count != 6) return false;
        var parsed = new int[6];
        int seen = 0;
        for (int i = 0; i < parsed.Length; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(list[i],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) ||
                value < 0 || value >= 6 || (seen & (1 << value)) != 0)
                return false;
            parsed[i] = value;
            seen |= 1 << value;
        }
        if (seen != 0x3f) return false;
        order = parsed;
        return true;
    }

    internal static bool Same(int[] a, int[] b)
    {
        if (a == null || b == null || a.Length != 6 || b.Length != 6)
            return false;
        for (int i = 0; i < 6; i++) if (a[i] != b[i]) return false;
        return true;
    }

    internal static string Format(int[] order)
    {
        if (order == null || order.Length != 6)
            throw new ArgumentException("Six P2 shuffle bytes are required.",
                "order");
        return String.Join(",", Array.ConvertAll(order,
            delegate(int value) { return value.ToString(
                CultureInfo.InvariantCulture); }));
    }

    internal static string ProfileIdFor(string rankProfile)
    {
        if (rankProfile == "standard") return "P2-COMBINED-S4";
        if (rankProfile == "robust") return "P2-COMBINED-R4";
        throw new ArgumentException("Unknown P2 rank profile.", "rankProfile");
    }

    internal static string LegacyProfileIdFor(string rankProfile)
    {
        if (rankProfile == "standard") return "P2-COMBINED-S3";
        if (rankProfile == "robust") return "P2-COMBINED-R3";
        throw new ArgumentException("Unknown P2 rank profile.", "rankProfile");
    }

    internal static bool ConfirmedRankProfile(
        Dictionary<string, object> reply, string expectedRankProfile,
        string expectedConnMode, bool allowLegacy = false)
    {
        if (expectedRankProfile != "standard" &&
            expectedRankProfile != "robust") return false;
        uint fingerprint;
        string schema = Text(reply, "profileSchema");
        string id = Text(reply, "profileId");
        bool matchingPolicy = (schema == "8" &&
            id == ProfileIdFor(expectedRankProfile)) ||
            (allowLegacy && schema == "7" &&
            id == LegacyProfileIdFor(expectedRankProfile));
        return matchingPolicy &&
            Text(reply, "rankProfile") == expectedRankProfile &&
            Text(reply, "connMode") == expectedConnMode &&
            UInt32.TryParse(Text(reply, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) && fingerprint != 0;
    }

    internal static bool ConfirmedLegacyRankProfile(
        Dictionary<string, object> reply, string expectedRankProfile,
        string expectedConnMode)
    {
        return Text(reply, "profileSchema") == "7" &&
            ConfirmedRankProfile(reply, expectedRankProfile,
                expectedConnMode, true);
    }

    // An Identify can describe a saved schema-7 checkpoint even when the
    // attached ESP supports fresh schema-8 searches. Confirm that separate
    // capability before a Reset workflow archives or replaces any FRAM state.
    internal static bool ConfirmedFreshCapability(
        Dictionary<string, object> reply, string expectedConnMode)
    {
        uint fingerprint;
        return Text(reply, "platform") == "p2" &&
            Text(reply, "connMode") == expectedConnMode &&
            Text(reply, "freshProfileSchema") == "8" &&
            Text(reply, "freshProfileId") == ProfileIdFor("standard") &&
            UInt32.TryParse(Text(reply, "freshProfileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) && fingerprint != 0;
    }

    internal static bool Confirmed(Dictionary<string, object> reply,
        int[] expected, bool manual)
    {
        int[] actual;
        object rawSource;
        return TryEcho(reply, out actual) && Same(expected, actual) &&
            reply.TryGetValue("shuffleSource", out rawSource) &&
            String.Equals(Convert.ToString(rawSource,
                CultureInfo.InvariantCulture), manual ? "manual" : "default",
                StringComparison.Ordinal);
    }

    internal static bool ConfirmedStart(Dictionary<string, object> reply,
        string op, uint expectedPart, string module, string connMode,
        int[] expectedOrder, bool manual, string rankProfile)
    {
        string echoedModule = Text(reply, "moduleLabel");
        bool observedFingerprint = op != "p2resume" &&
            CemModuleIdentity.IsFingerprintToken(echoedModule) &&
            CemModuleIdentity.FingerprintFromReply(reply) == echoedModule;
        if (reply == null ||
            Text(reply, "op") != op || Text(reply, "platform") != "p2" ||
            Text(reply, "error").Length != 0 ||
            (echoedModule != module && !observedFingerprint) ||
            (op == "p2resume" &&
             CemModuleIdentity.IsFingerprintToken(module) &&
             CemModuleIdentity.FingerprintFromReply(reply) != module) ||
            !ConfirmedRankProfile(reply, rankProfile, connMode,
                op == "p2resume")) return false;
        uint part, session, fingerprint;
        if (!UInt32.TryParse(Text(reply, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0 ||
            (expectedPart != 0 && part != expectedPart) ||
            !UInt32.TryParse(Text(reply, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out session) || session == 0 ||
            !UInt32.TryParse(Text(reply, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0) return false;
        if (expectedOrder != null) return Confirmed(reply, expectedOrder, manual);
        int[] echoed;
        return !manual && TryEcho(reply, out echoed) &&
            Text(reply, "shuffleSource") == "default";
    }

    internal static bool ConfirmedReveal(Dictionary<string, object> status,
        Dictionary<string, object> reveal)
    {
        if (Text(reveal, "op") != "p2reveal" ||
            Text(reveal, "platform") != "p2" ||
            Text(reveal, "identityBound") != "True" ||
            Text(reveal, "verified") != "True" ||
            Text(status, "op") != "p2status" ||
            Text(status, "platform") != "p2" ||
            Text(status, "state") != "found" ||
            Text(status, "search") != "verified" ||
            Text(status, "part") != Text(reveal, "part") ||
            Text(status, "checkpointPart") != Text(reveal, "part") ||
            Text(status, "moduleId") != Text(reveal, "moduleLabel") ||
            Text(status, "checkpointModule") !=
                Text(reveal, "moduleLabel") ||
            Text(status, "sessionId") != Text(reveal, "sessionId") ||
            Text(status, "checkpointSessionId") !=
                Text(reveal, "sessionId") ||
            Text(status, "profileId") != Text(reveal, "profileId") ||
            Text(status, "profileFingerprint") !=
                Text(reveal, "profileFingerprint") ||
            !ConfirmedRankProfile(status, Text(status, "rankProfile"),
                Text(status, "connMode"), true)) return false;
        uint part, session, fingerprint;
        int[] savedOrder, revealedOrder;
        bool savedManual;
        return TryCheckpointEcho(status, out savedOrder,
                   out savedManual) &&
            TryEcho(reveal, out revealedOrder) &&
            Same(savedOrder, revealedOrder) &&
            Text(reveal, "shuffleSource") ==
                (savedManual ? "manual" : "default") &&
            UInt32.TryParse(Text(reveal, "part"), NumberStyles.None,
                   CultureInfo.InvariantCulture, out part) && part != 0 &&
            UInt32.TryParse(Text(reveal, "sessionId"), NumberStyles.None,
                   CultureInfo.InvariantCulture, out session) && session != 0 &&
            UInt32.TryParse(Text(reveal, "profileFingerprint"),
                   NumberStyles.None, CultureInfo.InvariantCulture,
                   out fingerprint) && fingerprint != 0 &&
            Text(reveal, "profileId").Length != 0 &&
            (Text(reveal, "moduleLabel").Length == 17 ||
             CemModuleIdentity.IsFingerprintToken(
                 Text(reveal, "moduleLabel")));
    }

    // p2reveal reads the completed ESP checkpoint. Its saved session tuple
    // authenticates that record, but it does not re-identify or recheck the
    // physical CEM currently attached to CAN.
    internal static string SavedRevealLabel(bool checkpointBound)
    {
        return checkpointBound ?
            "Saved PIN from ESP checkpoint (not rechecked on connected CEM): " :
            "Legacy saved PIN (module identity unconfirmed; not rechecked on connected CEM): ";
    }

    private static string Text(Dictionary<string, object> reply, string key)
    {
        object value;
        return reply != null && reply.TryGetValue(key, out value) &&
            value != null ? Convert.ToString(value,
                CultureInfo.InvariantCulture) : "";
    }
}
