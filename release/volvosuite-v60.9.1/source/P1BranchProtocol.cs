using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;

// Host policy for ordered P1 suffix branches. The ESP owns all CAN trials;
// these helpers accept only its confirmed rank/session/profile receipts.
internal static class P1BranchProtocol
{
    private const string RankProfile = "P1-DEPTH-S2";
    private const string BranchProfile = "P1-BRANCH-S1";

    internal static P1BranchPlan CreatePlanFromRankStatus(string dataRoot,
        Dictionary<string, object> status)
    {
        P1BranchPlan.Identity key = RankIdentity(status);
        int depth = Integer(status, "prefixDepthActive");
        string terminal = Text(status, "searchState");
        if (!CleanRelease(status) ||
            (depth != 2 && depth != 3) ||
            terminal != (depth == 3 ? "prefix_exhausted" : "exhausted") ||
            Flag(status, "pinVerified") ||
            !ArrayFlag(status, "rankConfident", 0) ||
            !ArrayFlag(status, "rankConfident", 1) ||
            Integer(status, "rankCompletedCells") != 400 ||
            Integer(status, "rankPosition") < depth - 1)
            throw new InvalidDataException(
                "P1 rank exhaustion and complete, released evidence are required.");
        byte[] b0 = RankCandidates(status, 0, true);
        byte[] b1 = RankCandidates(status, 1, true);
        byte[] b2 = depth == 3 &&
            ArrayFlag(status, "rankConfident", 2) ?
            RankCandidates(status, 2, true) : new byte[0];
        if (depth == 3 && b2.Length == 0)
            throw new InvalidDataException(
                "Depth-three origin has no confirmed third-byte evidence.");
        string path = Path.Combine(key.Folder(dataRoot),
                                   "p1-branch-plan.dpapi");
        if (File.Exists(path)) return P1BranchPlan.Open(dataRoot, key);
        P1BranchPlan plan = P1BranchPlan.Create(dataRoot, key, b0, b1,
            b2, true);
        var origin = new P1BranchPlan.FirmwareIdentity(key.Part,
            key.ModuleId, key.RankSessionId, key.ProfileId,
            key.ProfileFingerprint, key.Shuffle);
        plan.RecordOriginExhausted(origin, terminal, (byte)depth,
            b0[0], b1[0], depth == 3 ? b2[0] : (byte)0,
            Flag(status, "canReleased"), !Flag(status, "rmtReady"),
            !Flag(status, "programmingMode"));
        return plan;
    }

    internal static P1BranchPlan OpenPlanFromBranchStatus(string dataRoot,
        Dictionary<string, object> status)
    {
        if (!Flag(status, "branchMode") ||
            Text(status, "platform") != "p1")
            throw new InvalidDataException("No P1 branch session is active.");
        uint part = Positive(status, "part");
        uint originSession = Positive(status, "originRankSessionId");
        uint originFingerprint = Positive(status,
            "originProfileFingerprint");
        string originProfile = Text(status, "originProfileId");
        if (originProfile != RankProfile)
            throw new InvalidDataException(
                "P1 branch origin profile is unconfirmed.");
        var key = new P1BranchPlan.Identity(part, Text(status, "moduleId"),
            originSession, originProfile, originFingerprint,
            Shuffle(status));
        return P1BranchPlan.Open(dataRoot, key);
    }

    internal static P1BranchPlan OpenPlanFromCheckpointStatus(
        string dataRoot, Dictionary<string, object> status)
    {
        if (Text(status, "platform") != "p1" ||
            !Flag(status, "depthCheckpointBranchMode") ||
            !Flag(status, "depthCheckpointBranchResumable") ||
            Text(status, "depthCheckpointProfileId") != BranchProfile)
            throw new InvalidDataException(
                "No resumable P1 branch checkpoint is confirmed.");
        uint part = Positive(status, "depthCheckpointPart");
        string module = Text(status, "depthCheckpointModule");
        var key = new P1BranchPlan.Identity(part, module,
            Positive(status, "depthCheckpointOriginRankSessionId"),
            RankProfile,
            Positive(status, "depthCheckpointOriginProfileFingerprint"),
            ShuffleField(status, "depthCheckpointShuffle"));
        P1BranchPlan plan = P1BranchPlan.Open(dataRoot, key);
        P1BranchPlan.Branch row = plan.Current;
        if (row == null || row.State != P1BranchPlan.Outcome.Running ||
            row.FirmwareSessionId !=
                Positive(status, "depthCheckpointSessionId") ||
            row.ExecutionProfileId != BranchProfile ||
            row.ExecutionFingerprint !=
                Positive(status, "depthCheckpointProfileFingerprint") ||
            Text(status, "depthCheckpointPrefixDepthRequested") !=
                row.Depth.ToString(CultureInfo.InvariantCulture) ||
            !PrefixMatches(status, "depthCheckpointBranchPrefix", row))
            throw new InvalidDataException(
                "Saved P1 branch checkpoint does not match its host plan.");
        return plan;
    }

    internal static P1BranchPlan OpenPlanFromRankCheckpointStatus(
        string dataRoot, Dictionary<string, object> status)
    {
        if (Text(status, "platform") != "p1" ||
            !Flag(status, "depthCheckpoint") ||
            Flag(status, "depthCheckpointBranchMode") ||
            Text(status, "depthCheckpointProfileId") != RankProfile)
            throw new InvalidDataException(
                "No completed P1 rank checkpoint is confirmed.");
        var key = new P1BranchPlan.Identity(
            Positive(status, "depthCheckpointPart"),
            Text(status, "depthCheckpointModule"),
            Positive(status, "depthCheckpointSessionId"),
            RankProfile,
            Positive(status, "depthCheckpointProfileFingerprint"),
            ShuffleField(status, "depthCheckpointShuffle"));
        // The plan was created only after a released terminal receipt. A
        // checkpoint discovery alone must never create or reset it.
        return P1BranchPlan.Open(dataRoot, key);
    }

    internal static Dictionary<string, object> BuildCommand(
        P1BranchPlan plan)
    {
        // These requests require P1 branch firmware with a 512-byte command
        // buffer and an op field long enough for p1depthbranchresume.
        if (plan == null || plan.Complete || plan.Current == null)
            throw new InvalidOperationException("No P1 prefix branch remains.");
        P1BranchPlan.Branch row = plan.Current;
        P1BranchPlan.Identity key = plan.Key;
        bool resume = row.State == P1BranchPlan.Outcome.Running;
        if (!resume && row.State != P1BranchPlan.Outcome.Planned)
            throw new InvalidOperationException("P1 branch state is invalid.");
        var command = new Dictionary<string, object> {
            {"op", resume ? "p1depthbranchresume" : "p1depthbranchstart"},
            {"expectedPart", key.Part},
            {"moduleId", key.ModuleId},
            {"p1Shuffle", key.Shuffle},
            {"originRankSessionId", key.RankSessionId},
            {"originProfileId", key.ProfileId},
            {"originProfileFingerprint", key.ProfileFingerprint},
            {"prefixDepth", row.Depth.ToString(CultureInfo.InvariantCulture)},
            {"branchPrefix", PrefixText(row)},
            {"maxSuffixRequests", P1DepthConfirmation.DefaultSuffixSlice},
            {"confirm", true}
        };
        if (resume) {
            command.Add("sessionId", row.FirmwareSessionId);
            command.Add("profileFingerprint", row.ExecutionFingerprint);
        }
        return command;
    }

    internal static bool CheckpointAllowsStart(P1BranchPlan plan,
        Dictionary<string, object> status)
    {
        if (plan == null || plan.Complete || plan.Current == null ||
            plan.Current.State != P1BranchPlan.Outcome.Planned ||
            plan.Cursor < 1 || !Flag(status, "depthCheckpoint") ||
            Text(status, "platform") != "p1" ||
            Text(status, "depthCheckpointPart") !=
                plan.Key.Part.ToString(CultureInfo.InvariantCulture) ||
            Text(status, "depthCheckpointModule") != plan.Key.ModuleId)
            return false;
        byte[] saved;
        try { saved = ShuffleField(status, "depthCheckpointShuffle"); }
        catch (InvalidDataException) { return false; }
        if (!plan.Key.MatchesModule(plan.Key.Part, plan.Key.ModuleId,
                saved)) return false;
        P1BranchPlan.Branch previous = plan.BranchAt(plan.Cursor - 1);
        if (previous.State != P1BranchPlan.Outcome.Exhausted ||
            Text(status, "depthCheckpointSessionId") !=
                previous.FirmwareSessionId.ToString(
                    CultureInfo.InvariantCulture) ||
            Text(status, "depthCheckpointProfileId") !=
                previous.ExecutionProfileId ||
            Text(status, "depthCheckpointProfileFingerprint") !=
                previous.ExecutionFingerprint.ToString(
                    CultureInfo.InvariantCulture))
            return false;
        if (previous.ExecutionProfileId == RankProfile)
            return !Flag(status, "depthCheckpointBranchMode") &&
                previous.FirmwareSessionId == plan.Key.RankSessionId &&
                previous.ExecutionFingerprint ==
                    plan.Key.ProfileFingerprint;
        return previous.ExecutionProfileId == BranchProfile &&
            Flag(status, "depthCheckpointBranchMode") &&
            Text(status, "depthCheckpointOriginRankSessionId") ==
                plan.Key.RankSessionId.ToString(
                    CultureInfo.InvariantCulture) &&
            Text(status, "depthCheckpointOriginProfileFingerprint") ==
                plan.Key.ProfileFingerprint.ToString(
                    CultureInfo.InvariantCulture) &&
            Text(status, "depthCheckpointPrefixDepthRequested") ==
                previous.Depth.ToString(CultureInfo.InvariantCulture) &&
            PrefixMatches(status, "depthCheckpointBranchPrefix", previous);
    }

    // Start replies are provisional (part and fingerprint are zero). A
    // confirmed live status must bind the branch before any plan advancement.
    internal static bool StartAck(Dictionary<string, object> reply,
        P1BranchPlan plan, out uint sessionId)
    {
        sessionId = 0;
        if (reply == null || plan == null || plan.Current == null)
            return false;
        P1BranchPlan.Branch row = plan.Current;
        P1BranchPlan.Identity key = plan.Key;
        bool resume = row.State == P1BranchPlan.Outcome.Running;
        uint echoed;
        if (Text(reply, "op") != (resume ?
                "p1depthbranchresume" : "p1depthbranchstart") ||
            Text(reply, "platform") != "p1" ||
            Text(reply, "error") != "" ||
            !Flag(reply, "started") || !Flag(reply, "branchMode") ||
            Text(reply, "moduleId") != key.ModuleId ||
            Text(reply, "expectedPart") !=
                key.Part.ToString(CultureInfo.InvariantCulture) ||
            Text(reply, "originRankSessionId") !=
                key.RankSessionId.ToString(CultureInfo.InvariantCulture) ||
            Text(reply, "originProfileId") != key.ProfileId ||
            Text(reply, "originProfileFingerprint") !=
                key.ProfileFingerprint.ToString(CultureInfo.InvariantCulture) ||
            Text(reply, "profileId") != BranchProfile ||
            Integer(reply, "prefixDepthActive") != row.Depth ||
            !PrefixMatches(reply, "branchPrefix", row) ||
            !UInt32.TryParse(Text(reply, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out echoed) || echoed == 0 ||
            (resume && (echoed != row.FirmwareSessionId ||
                Text(reply, "profileFingerprint") !=
                    row.ExecutionFingerprint.ToString(
                        CultureInfo.InvariantCulture))) ||
            (!resume && (!Flag(reply, "identityPending") ||
                Text(reply, "part") != "0")))
            return false;
        sessionId = echoed;
        return true;
    }

    internal static bool ConfirmedBranchStatus(
        Dictionary<string, object> status, P1BranchPlan plan,
        out P1BranchPlan.FirmwareIdentity live)
    {
        live = null;
        if (status == null || plan == null || plan.Current == null ||
            Text(status, "op") != "p1depthstatus" ||
            Text(status, "platform") != "p1" ||
            !Flag(status, "branchMode"))
            throw new InvalidDataException("P1 branch status is missing.");
        if (!Flag(status, "shuffleConfirmed"))
            throw new InvalidDataException(
                "ESP has not confirmed the active P1 byte order.");
        P1BranchPlan.Identity key = plan.Key;
        P1BranchPlan.Branch row = plan.Current;
        if (Text(status, "moduleId") != key.ModuleId ||
            Text(status, "originRankSessionId") !=
                key.RankSessionId.ToString(CultureInfo.InvariantCulture) ||
            Text(status, "originProfileId") != key.ProfileId ||
            Text(status, "originProfileFingerprint") !=
                key.ProfileFingerprint.ToString(CultureInfo.InvariantCulture) ||
            Text(status, "profileId") != BranchProfile ||
            Integer(status, "prefixDepthActive") != row.Depth ||
            !PrefixMatches(status, "branchPrefix", row))
            throw new InvalidDataException(
                "P1 branch module, origin, or prefix changed.");
        uint part, fingerprint, session;
        if (!UInt32.TryParse(Text(status, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) ||
            !UInt32.TryParse(Text(status, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) ||
            !UInt32.TryParse(Text(status, "sessionId"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out session) || session == 0)
            throw new InvalidDataException(
                "P1 branch firmware session is invalid.");
        if (part == 0 || fingerprint == 0) return false;
        if (part != key.Part)
            throw new InvalidDataException("Live P1 part changed.");
        live = new P1BranchPlan.FirmwareIdentity(part, key.ModuleId,
            session, BranchProfile, fingerprint, Shuffle(status));
        if (!key.MatchesModule(live.Part, live.ModuleId, live.Shuffle) ||
            row.State == P1BranchPlan.Outcome.Running &&
            (row.FirmwareSessionId != session ||
             row.ExecutionFingerprint != fingerprint ||
             row.ExecutionProfileId != BranchProfile))
            throw new InvalidDataException(
                "P1 branch session, profile, or shuffle changed.");
        return true;
    }

    // Returns true only when a verified terminal receipt advances the plan.
    internal static bool ObserveBranchStatus(P1BranchPlan plan,
        Dictionary<string, object> status)
    {
        if (plan == null)
            throw new ArgumentNullException("plan");
        if (plan.Complete) return false;
        uint previousSession;
        if (UInt32.TryParse(Text(status, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out previousSession) &&
            previousSession != 0) {
            for (int i = 0; i < plan.Cursor; i++) {
                P1BranchPlan.Branch previous = plan.BranchAt(i);
                if (previous.State == P1BranchPlan.Outcome.Exhausted &&
                    previous.FirmwareSessionId == previousSession &&
                    Text(status, "profileId") ==
                        previous.ExecutionProfileId)
                    return false;
            }
        }
        P1BranchPlan.FirmwareIdentity live;
        if (!ConfirmedBranchStatus(status, plan, out live)) return false;
        plan.BindCurrent(live);
        string state = Text(status, "searchState");
        if (state != "prefix_exhausted" && state != "exhausted" &&
            state != "found") return false;
        if (!CleanRelease(status)) return false;
        plan.RecordTerminal(live, state, Flag(status, "pinVerified"),
            Flag(status, "canReleased"), !Flag(status, "rmtReady"),
            !Flag(status, "programmingMode"));
        return true;
    }

    internal static bool CleanRelease(Dictionary<string, object> status)
    {
        return Flag(status, "canReleased") &&
            !Flag(status, "canReady") && !Flag(status, "rmtReady") &&
            !Flag(status, "programmingMode") &&
            !Flag(status, "releaseFault") && !Flag(status, "exitTxFault");
    }

    internal static string BranchLabel(P1BranchPlan plan)
    {
        if (plan == null) return "No ranked-prefix plan";
        if (plan.Found) return "P1 PIN verified";
        if (plan.Complete) return "All ranked prefixes exhausted";
        return "Prefix " + (plan.Cursor + 1).ToString(
            CultureInfo.InvariantCulture) + "/" +
            plan.BranchCount.ToString(CultureInfo.InvariantCulture) +
            " · B0/B1" + (plan.Current.Depth == 3 ? "/B2" : "") +
            " " + PrefixText(plan.Current);
    }

    private static P1BranchPlan.Identity RankIdentity(
        Dictionary<string, object> status)
    {
        if (Text(status, "op") != "p1depthstatus" ||
            Text(status, "platform") != "p1" ||
            Flag(status, "branchMode") ||
            Text(status, "profileId") != RankProfile ||
            !Flag(status, "shuffleConfirmed"))
            throw new InvalidDataException(
                "P1 rank session is not confirmed.");
        return new P1BranchPlan.Identity(Positive(status, "part"),
            Text(status, "moduleId"), Positive(status, "sessionId"),
            RankProfile, Positive(status, "profileFingerprint"),
            Shuffle(status));
    }

    private static byte[] RankCandidates(
        Dictionary<string, object> status, int position, bool required)
    {
        IList counts = List(status, "rankTopCount", 3);
        int count = Convert.ToInt32(counts[position],
            CultureInfo.InvariantCulture);
        if (count < 0 || count > 3 || required && count == 0)
            throw new InvalidDataException(
                "P1 ranked candidate count is invalid.");
        IList all = List(status, "rankTop3", 3);
        IList values = all[position] as IList;
        if (values == null || values.Count != 3)
            throw new InvalidDataException("P1 ranked candidates are missing.");
        var result = new byte[count];
        var seen = new bool[100];
        for (int i = 0; i < count; i++) {
            int candidate = Convert.ToInt32(values[i],
                CultureInfo.InvariantCulture);
            if (candidate < 0 || candidate > 99 || seen[candidate])
                throw new InvalidDataException(
                    "P1 ranked candidates are invalid.");
            result[i] = (byte)candidate;
            seen[candidate] = true;
        }
        return result;
    }

    private static bool ArrayFlag(Dictionary<string, object> row,
        string field, int index)
    {
        IList values = List(row, field, 3);
        return Convert.ToBoolean(values[index],
            CultureInfo.InvariantCulture);
    }

    private static byte[] Shuffle(Dictionary<string, object> status)
    {
        return ShuffleField(status, "shuffle");
    }

    private static byte[] ShuffleField(
        Dictionary<string, object> status, string field)
    {
        IList values = List(status, field, 6);
        var result = new byte[6];
        var seen = new bool[6];
        for (int i = 0; i < 6; i++) {
            int value = Convert.ToInt32(values[i],
                CultureInfo.InvariantCulture);
            if (value < 0 || value > 5 || seen[value])
                throw new InvalidDataException(
                    "P1 byte order is invalid.");
            result[i] = (byte)value;
            seen[value] = true;
        }
        return result;
    }

    private static bool PrefixMatches(Dictionary<string, object> status,
        string field, P1BranchPlan.Branch row)
    {
        IList values = List(status, field, 3);
        return Convert.ToInt32(values[0],
                   CultureInfo.InvariantCulture) == row.B0 &&
               Convert.ToInt32(values[1],
                   CultureInfo.InvariantCulture) == row.B1 &&
               Convert.ToInt32(values[2],
                   CultureInfo.InvariantCulture) == row.B2;
    }

    private static string PrefixText(P1BranchPlan.Branch row)
    {
        string text = row.B0.ToString("D2", CultureInfo.InvariantCulture) +
            row.B1.ToString("D2", CultureInfo.InvariantCulture);
        if (row.Depth == 3)
            text += row.B2.ToString("D2", CultureInfo.InvariantCulture);
        return text;
    }

    private static IList List(Dictionary<string, object> row,
        string key, int count)
    {
        object raw;
        IList list = row != null && row.TryGetValue(key, out raw) ?
            raw as IList : null;
        if (list == null || list.Count != count)
            throw new InvalidDataException(
                "P1 " + key + " field is missing or invalid.");
        return list;
    }

    private static uint Positive(Dictionary<string, object> row,
        string key)
    {
        uint value;
        if (!UInt32.TryParse(Text(row, key), NumberStyles.None,
                CultureInfo.InvariantCulture, out value) || value == 0)
            throw new InvalidDataException(
                "P1 " + key + " is missing or invalid.");
        return value;
    }

    private static int Integer(Dictionary<string, object> row,
        string key)
    {
        int value;
        if (!Int32.TryParse(Text(row, key), NumberStyles.Integer,
                CultureInfo.InvariantCulture, out value))
            throw new InvalidDataException(
                "P1 " + key + " is missing or invalid.");
        return value;
    }

    private static bool Flag(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) &&
            value != null && Convert.ToBoolean(value,
                CultureInfo.InvariantCulture);
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) &&
            value != null ? Convert.ToString(value,
                CultureInfo.InvariantCulture) : "";
    }
}
