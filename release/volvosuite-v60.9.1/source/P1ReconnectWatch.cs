using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;

internal enum P1ReconnectDecision { Wait, Attach, Recover, Block }

// Created only from a confirmed, running worker in this host process. A
// checkpoint discovered at app launch never starts an automatic search.
internal sealed class P1ReconnectWatch
{
    internal readonly uint SessionId;
    internal readonly uint Part;
    internal readonly uint ProfileFingerprint;
    internal readonly string ModuleId;
    internal readonly string ProfileId;
    internal readonly string ConnectionMode;
    internal readonly string RequestedDepth;
    internal readonly string RequestedPacing;
    internal readonly int[] Shuffle;

    private P1ReconnectWatch(uint sessionId, uint part,
        uint profileFingerprint, string moduleId, string profileId,
        string connectionMode, string requestedDepth,
        string requestedPacing, int[] shuffle)
    {
        SessionId = sessionId;
        Part = part;
        ProfileFingerprint = profileFingerprint;
        ModuleId = moduleId;
        ProfileId = profileId;
        ConnectionMode = connectionMode;
        RequestedDepth = requestedDepth;
        RequestedPacing = requestedPacing;
        Shuffle = shuffle;
    }

    internal static P1ReconnectWatch Capture(
        Dictionary<string, object> status)
    {
        if (Text(status, "op") != "p1depthstatus" ||
            Text(status, "platform") != "p1" ||
            Text(status, "searchProfile") != "depth" ||
            !P1DepthConfirmation.Running(status) ||
            !Flag(status, "identified") ||
            !Flag(status, "checkpoint") ||
            !Flag(status, "checkpointResumable") ||
            Flag(status, "branchMode")) return null;
        string module = Text(status, "moduleId");
        string profile = Text(status, "profileId");
        string mode = Text(status, "connMode");
        string depth = Text(status, "prefixDepthRequested");
        string pacing = Text(status, "pacingRequested");
        uint session, part, fingerprint;
        int[] shuffle;
        if (!CemModuleIdentity.IsFingerprintToken(module) ||
            profile.Length == 0 || (mode != "bench" && mode != "obd2") ||
            !P1DepthConfirmation.ValidSavedResumePolicy(depth, pacing) ||
            !UInt(Text(status, "sessionId"), out session) || session == 0 ||
            !UInt(Text(status, "part"), out part) || part == 0 ||
            !UInt(Text(status, "profileFingerprint"), out fingerprint) ||
            fingerprint == 0 ||
            !ReadShuffle(status, "shuffle", out shuffle) ||
            !P1DepthConfirmation.ConfirmedStatus(status, module,
                session, part, depth)) return null;
        var watch = new P1ReconnectWatch(session, part, fingerprint,
            module, profile, mode, depth, pacing, shuffle);
        return watch.MatchesDepthCheckpoint(status, "checkpoint",
            false) ? watch : null;
    }

    internal bool MatchesRunning(Dictionary<string, object> status)
    {
        int[] order;
        return Text(status, "op") == "p1depthstatus" &&
            Text(status, "platform") == "p1" &&
            P1DepthConfirmation.Running(status) &&
            Text(status, "sessionId") == Num(SessionId) &&
            Text(status, "moduleId") == ModuleId &&
            Text(status, "part") == Num(Part) &&
            Text(status, "profileId") == ProfileId &&
            Text(status, "profileFingerprint") == Num(ProfileFingerprint) &&
            Text(status, "connMode") == ConnectionMode &&
            Text(status, "prefixDepthRequested") == RequestedDepth &&
            Text(status, "pacingRequested") == RequestedPacing &&
            !Flag(status, "branchMode") &&
            ReadShuffle(status, "shuffle", out order) && Same(Shuffle, order);
    }

    // These checkpoint fields are available before Identify, while the ESP
    // correctly marks the physical identity as unobserved.
    internal bool MatchesIdleCheckpoint(Dictionary<string, object> status)
    {
        string state = Text(status, "state");
        return Text(status, "op") == "p1status" &&
            Text(status, "platform") == "p1" &&
            Flag(status, "p1DepthCapable") &&
            Text(status, "error").Length == 0 &&
            (state == "idle" || state == "identified") &&
            Text(status, "search") != "running" &&
            MatchesDepthCheckpoint(status, "depthCheckpoint", true);
    }

    internal P1ReconnectDecision Decide(Dictionary<string, object> status,
        Dictionary<string, object> depthStatus)
    {
        if (depthStatus != null && P1DepthConfirmation.Running(depthStatus))
            return MatchesRunning(depthStatus) ?
                P1ReconnectDecision.Attach : P1ReconnectDecision.Block;
        if (status == null ||
            !FirmwareConfirmation.IsStatus(status, "p1") ||
            Text(status, "search") == "running")
            return P1ReconnectDecision.Wait;
        return MatchesIdleCheckpoint(status) ?
            P1ReconnectDecision.Recover : P1ReconnectDecision.Block;
    }

    internal bool MatchesReadyCheckpoint(Dictionary<string, object> status)
    {
        return MatchesIdleCheckpoint(status) &&
            Flag(status, "identified") &&
            Text(status, "part") == Num(Part) &&
            Text(status, "connMode") == ConnectionMode &&
            FirmwareConfirmation.CanResumeP1Depth(status);
    }

    internal bool MatchesIdentity(Dictionary<string, object> identity)
    {
        return Text(identity, "op") == "p1identify" &&
            Text(identity, "platform") == "p1" &&
            Text(identity, "error").Length == 0 &&
            Flag(identity, "identified") &&
            Text(identity, "part") == Num(Part) &&
            Text(identity, "connMode") == ConnectionMode &&
            CemModuleIdentity.FingerprintFromReply(identity) == ModuleId;
    }

    internal Dictionary<string, object> ResumeCommand()
    {
        return new Dictionary<string, object> {
            {"op", "p1depthresume"}, {"platform", "p1"},
            {"confirm", true}, {"moduleId", ModuleId},
            {"expectedPart", Part}, {"sessionId", SessionId},
            {"p1Shuffle", (int[])Shuffle.Clone()},
            {"profileFingerprint", ProfileFingerprint}
        };
    }

    internal bool MatchesResumeAck(Dictionary<string, object> reply)
    {
        return P1DepthConfirmation.ResumeAck(reply, ModuleId, SessionId,
            Part, ProfileId, ProfileFingerprint, RequestedDepth,
            RequestedPacing);
    }

    private bool MatchesDepthCheckpoint(Dictionary<string, object> status,
        string key, bool requireSaved)
    {
        int[] order;
        if (requireSaved && !Flag(status, key)) return false;
        return Text(status, key + "Module") == ModuleId &&
            Text(status, key + "Part") == Num(Part) &&
            Text(status, key + "SessionId") == Num(SessionId) &&
            Text(status, key + "ProfileId") == ProfileId &&
            Text(status, key + "ProfileFingerprint") ==
                Num(ProfileFingerprint) &&
            Text(status, key + "PrefixDepthRequested") == RequestedDepth &&
            Text(status, key + "PacingRequested") == RequestedPacing &&
            !Flag(status, key + "BranchMode") &&
            ReadShuffle(status, key + "Shuffle", out order) &&
            Same(Shuffle, order);
    }

    private static bool ReadShuffle(Dictionary<string, object> row,
        string key, out int[] order)
    {
        order = null;
        object raw;
        if (row == null || !row.TryGetValue(key, out raw)) return false;
        IList values = raw as IList;
        if (values == null || values.Count != 6) return false;
        var parsed = new int[6];
        var seen = new bool[6];
        for (int i = 0; i < 6; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(values[i],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) ||
                value < 0 || value > 5 || seen[value]) return false;
            seen[value] = true;
            parsed[i] = value;
        }
        order = parsed;
        return true;
    }

    private static bool Same(int[] first, int[] second)
    {
        if (first == null || second == null || first.Length != second.Length)
            return false;
        for (int i = 0; i < first.Length; i++)
            if (first[i] != second[i]) return false;
        return true;
    }

    private static bool UInt(string value, out uint result)
    {
        return UInt32.TryParse(value, NumberStyles.None,
            CultureInfo.InvariantCulture, out result);
    }

    private static string Num(uint value)
    {
        return value.ToString(CultureInfo.InvariantCulture);
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }

    private static bool Flag(Dictionary<string, object> row, string key)
    {
        return Text(row, key) == "True";
    }
}
