using System;
using System.Collections.Generic;
using System.Collections;
using System.Globalization;

internal static class FirmwareConfirmation
{
    // A saved, verified search result can outlive FF C8. An observed ID1
    // match proves neither uniqueness nor a new PIN authorization. Missing
    // authorization fields from older firmware therefore remain saved-only.
    internal static bool SearchBoundToLive(Dictionary<string, object> status)
    {
        if (Text(status, "liveIdentityConfirmed") != "True" ||
            Text(status, "pinCurrentAuthorizationVerified") != "True" ||
            Text(status, "identified") != "True") return false;
        string module = Text(status, "moduleId");
        if (module.Length == 0) module = Text(status, "moduleLabel");
        return !CemModuleIdentity.IsFingerprintToken(module) ||
            CemModuleIdentity.FingerprintFromReply(status) == module;
    }

    internal static string SavedResultLabel(Dictionary<string, object> status)
    {
        if (SearchBoundToLive(status))
            return "PIN verified on the connected CEM in this session.";
        string module = Text(status, "moduleId");
        if (module.Length == 0) module = Text(status, "moduleLabel");
        if (Text(status, "liveIdentityConfirmed") == "True" &&
            Text(status, "identified") == "True" &&
            CemModuleIdentity.IsFingerprintToken(module) &&
            CemModuleIdentity.FingerprintFromReply(status) == module)
            return "Saved verified PIN from a completed search; this CEM's observed identity matches, but the PIN has not been reauthorized.";
        return "Saved verified PIN from a completed search; the connected CEM has not been rechecked.";
    }

    internal static bool IsStatus(Dictionary<string, object> reply,
        string platform)
    {
        string op = Text(reply, "op");
        return Text(reply, "platform") == platform &&
            (op == "status" || op == "p1status" || op == "p2status") &&
            reply.ContainsKey("state");
    }

    internal static bool IsConnectionAck(Dictionary<string, object> reply,
        string platform, string requested)
    {
        return Text(reply, "op") == "connmode" &&
            Text(reply, "platform") == platform &&
            Text(reply, "error").Length == 0 &&
            Text(reply, "connMode") == requested;
    }

    internal static bool IsPacingAck(Dictionary<string, object> reply,
        string platform, string requested)
    {
        string key = platform == "p3" ? "p3PacingRequested" :
            "pacingRequested";
        string active = platform == "p1" ? "pacingActive" :
            platform == "p2" ? "p2Pacing" : "mode";
        return Text(reply, "op") == platform + "pacing" &&
            Text(reply, "platform") == platform &&
            Text(reply, "error").Length == 0 &&
            Text(reply, key) == requested &&
            Text(reply, active).Length > 0 && reply.ContainsKey("state");
    }

    internal static bool IsP1ShuffleAck(Dictionary<string, object> reply,
        int[] requested)
    {
        if (Text(reply, "op") != "p1shuffle" ||
            Text(reply, "platform") != "p1" ||
            Text(reply, "error").Length > 0) return false;
        object raw;
        if (!reply.TryGetValue("p1Shuffle", out raw)) return false;
        IList indices = raw as IList;
        if (indices == null || indices.Count != 6) return false;
        var seen = new bool[6];
        for (int i = 0; i < 6; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(indices[i],
                CultureInfo.InvariantCulture), out value) || value < 0 ||
                value > 5 || seen[value]) return false;
            seen[value] = true;
            if (requested != null && requested[i] != value) return false;
        }
        string source = Text(reply, "shuffleSource");
        return requested == null ? source == "table" || source == "default" :
            source == "manual_pending" || source == "override";
    }

    // P2 Resume is an explicit choice. A matching part alone cannot bind a
    // checkpoint: the saved module, session, profile, mode and byte order
    // must all be present in a fresh ESP status before the button is enabled.
    internal static bool CanResumeP2(Dictionary<string, object> status)
    {
        uint part, session, fingerprint;
        int[] savedOrder;
        bool savedManual;
        string module = Text(status, "checkpointModule");
        string mode = Text(status, "connMode");
        string rankProfile = Text(status, "rankProfile");
        if (!IsStatus(status, "p2") ||
            Text(status, "checkpoint") != "True" ||
            Text(status, "checkpointResumable") != "True" ||
            Text(status, "storageReady") != "True" ||
            Text(status, "identified") != "True" ||
            Text(status, "search") == "running" ||
            Text(status, "state") != "resume_required" ||
            (module.Length != 17 &&
             !CemModuleIdentity.IsFingerprintToken(module)) ||
            CemModuleIdentity.IsGeneratedFallback(module) ||
            Text(status, "moduleId") != module ||
            Text(status, "checkpointConnMode") != mode ||
            (mode != "bench" && mode != "obd2") ||
            !UInt32.TryParse(Text(status, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0 ||
            Text(status, "checkpointPart") != Text(status, "part") ||
            !UInt32.TryParse(Text(status, "checkpointSessionId"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out session) || session == 0 ||
            Text(status, "sessionId") != Text(status, "checkpointSessionId") ||
            !UInt32.TryParse(Text(status, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !P2ByteOrder.ConfirmedRankProfile(status, rankProfile,
                mode, true) ||
            !P2ByteOrder.TryCheckpointEcho(status, out savedOrder,
                out savedManual)) return false;
        return !CemModuleIdentity.IsFingerprintToken(module) ||
            CemModuleIdentity.FingerprintFromReply(status) == module;
    }

    internal static bool SameP2Checkpoint(Dictionary<string, object> saved,
        Dictionary<string, object> current)
    {
        int[] firstOrder, secondOrder;
        bool firstManual, secondManual;
        return CanResumeP2(saved) && CanResumeP2(current) &&
            Text(saved, "part") == Text(current, "part") &&
            Text(saved, "checkpointModule") ==
                Text(current, "checkpointModule") &&
            Text(saved, "checkpointSessionId") ==
                Text(current, "checkpointSessionId") &&
            Text(saved, "profileId") == Text(current, "profileId") &&
            Text(saved, "profileFingerprint") ==
                Text(current, "profileFingerprint") &&
            Text(saved, "rankProfile") == Text(current, "rankProfile") &&
            Text(saved, "checkpointConnMode") ==
                Text(current, "checkpointConnMode") &&
            P2ByteOrder.TryCheckpointEcho(saved, out firstOrder,
                out firstManual) &&
            P2ByteOrder.TryCheckpointEcho(current, out secondOrder,
                out secondManual) &&
            firstManual == secondManual &&
            P2ByteOrder.Same(firstOrder, secondOrder);
    }

    internal static bool CanResumeP1(Dictionary<string, object> status)
    {
        uint sessionId;
        if (!UInt32.TryParse(Text(status, "checkpointSessionId"),
            NumberStyles.None, CultureInfo.InvariantCulture,
            out sessionId) || sessionId == 0) return false;
        if (!IsStatus(status, "p1") ||
            Text(status, "checkpoint") != "True" ||
            Text(status, "checkpointResumable") != "True" ||
            Text(status, "storageReady") != "True" ||
            Text(status, "identified") != "True" ||
            Text(status, "search") == "running" ||
            Text(status, "checkpointModule").Length < 1 ||
            Text(status, "checkpointModule").Length > 17 ||
            CemModuleIdentity.IsGeneratedFallback(
                Text(status, "checkpointModule")) ||
            Text(status, "sessionId") != Text(status, "checkpointSessionId") ||
            Text(status, "checkpointProfileId").Length == 0 ||
            Text(status, "checkpointProfileId") != Text(status, "profileId") ||
            Text(status, "checkpointProfileFingerprint").Length == 0 ||
            Text(status, "checkpointProfileFingerprint") == "0" ||
            Text(status, "checkpointProfileFingerprint") !=
                Text(status, "profileFingerprint") ||
            Text(status, "part") != Text(status, "checkpointPart") ||
            Text(status, "part") == "0") return false;
        object active, saved;
        if (!status.TryGetValue("p1Shuffle", out active) ||
            !status.TryGetValue("checkpointShuffle", out saved)) return false;
        // An idle Identify reports the order a fresh Start would use. Resume
        // explicitly sends the saved checkpoint order, so it can differ from
        // that active default without weakening the live part/session check.
        return ValidShuffle(active) && ValidShuffle(saved);
    }

    internal static bool CanResumeP1Depth(Dictionary<string, object> status)
    {
        uint part, sessionId, fingerprint;
        object shuffle;
        if (!IsStatus(status, "p1") ||
            Text(status, "p1DepthCapable") != "True" ||
            Text(status, "depthCheckpoint") != "True" ||
            Text(status, "depthCheckpointResumable") != "True" ||
            Text(status, "search") == "running" ||
            Text(status, "depthCheckpointModule").Length < 1 ||
            Text(status, "depthCheckpointModule").Length > 17 ||
            CemModuleIdentity.IsGeneratedFallback(
                Text(status, "depthCheckpointModule")) ||
            Text(status, "depthCheckpointProfileId").Length == 0 ||
            !UInt32.TryParse(Text(status, "depthCheckpointPart"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out part) || part == 0 ||
            !UInt32.TryParse(Text(status, "depthCheckpointSessionId"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out sessionId) || sessionId == 0 ||
            !UInt32.TryParse(Text(status, "depthCheckpointProfileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !P1DepthConfirmation.ValidSavedResumePolicy(
                Text(status, "depthCheckpointPrefixDepthRequested"),
                Text(status, "depthCheckpointPacingRequested")) ||
            !status.TryGetValue("depthCheckpointShuffle", out shuffle))
            return false;
        // The worker reapplies this saved order after fresh Identify. The
        // currently selected table/default order may differ before Resume.
        return ValidShuffle(shuffle);
    }

    private static bool ValidShuffle(object raw)
    {
        IList indices = raw as IList;
        if (indices == null || indices.Count != 6) return false;
        var seen = new bool[6];
        for (int i = 0; i < 6; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(indices[i],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) || value < 0 ||
                value > 5 || seen[value]) return false;
            seen[value] = true;
        }
        return true;
    }

    internal static bool SameShuffle(object first, object second)
    {
        IList a = first as IList;
        IList b = second as IList;
        if (a == null || b == null || a.Count != 6 || b.Count != 6)
            return false;
        for (int i = 0; i < 6; i++)
            if (Convert.ToString(a[i], CultureInfo.InvariantCulture) !=
                Convert.ToString(b[i], CultureInfo.InvariantCulture)) return false;
        return true;
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }
}
