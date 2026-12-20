using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Text.RegularExpressions;
using System.Threading;

// Host policy for the bounded ranked-prefix worker. Only an ESP echo can
// confirm its current depth, profile, shuffle, and physical module session.
internal static class P1DepthConfirmation
{
    internal const uint DefaultSuffixSlice = 1000000;
    internal const string FreshProfileId = "P1-DEPTH-S2";

    internal static string RequestedMode(int selectedIndex)
    {
        switch (selectedIndex) {
            case 0: return "auto";
            case 1: return "3";
            case 2: return "2";
            default: throw new ArgumentOutOfRangeException("selectedIndex");
        }
    }

    internal static string ConfirmedPacingMode(Dictionary<string, object> status)
    {
        if (Text(status, "platform") != "p1")
            throw new InvalidOperationException("P1 pacing state is unconfirmed.");
        string requested = Text(status, "pacingRequested");
        if (requested == "auto" || requested == "fast" ||
            requested == "safe" || requested == "turbo") return requested;
        throw new InvalidOperationException("P1 pacing state is unconfirmed.");
    }

    internal static bool ValidSavedResumePolicy(string depth, string pacing)
    {
        return (depth == "auto" || depth == "2" || depth == "3") &&
            (pacing == "auto" || pacing == "fast" || pacing == "safe" ||
             pacing == "turbo");
    }

    internal static bool Capable(Dictionary<string, object> status)
    {
        return Text(status, "platform") == "p1" &&
            Flag(status, "p1DepthCapable");
    }

    internal static void RequireFreshSearchCapability(
        Dictionary<string, object> status)
    {
        if (!Capable(status))
            throw new InvalidOperationException(
                "The ESP has not confirmed the P1 two-pass search engine. " +
                "Install the current ESP firmware before starting a new P1 search. " +
                "Saved legacy searches can still be resumed separately.");
    }

    internal static bool StartAck(Dictionary<string, object> reply,
        string moduleId, string requested, string pacing,
        out uint sessionId)
    {
        sessionId = 0;
        if (Text(reply, "op") != "p1depthstart" ||
            Text(reply, "platform") != "p1" ||
            Text(reply, "moduleId") != moduleId ||
            Text(reply, "prefixDepthRequested") != requested ||
            Text(reply, "pacingRequested") != pacing ||
            Text(reply, "error").Length != 0 ||
            !Flag(reply, "started") ||
            !UInt32.TryParse(Text(reply, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out sessionId) ||
            sessionId == 0) return false;
        return true;
    }

    // A failed or lost Start acknowledgement can leave a worker running. A
    // status is attributable to this request only if it names a new session
    // and either echoes the Start session or retains our requested label.
    // The label-only case covers a lost reply before the ESP reads identity.
    internal static uint SessionId(Dictionary<string, object> status)
    {
        uint value;
        return UInt32.TryParse(Text(status, "sessionId"), NumberStyles.None,
            CultureInfo.InvariantCulture, out value) ? value : 0;
    }

    internal static uint StartResponseSession(
        Dictionary<string, object> reply, string moduleId)
    {
        return Text(reply, "op") == "p1depthstart" &&
            Text(reply, "platform") == "p1" &&
            Text(reply, "moduleId") == moduleId &&
            Flag(reply, "started") ? SessionId(reply) : 0;
    }

    internal static bool StartStatusBelongs(
        Dictionary<string, object> status, string requestedModule,
        string identifiedFingerprint, uint expectedPart,
        uint previousSession, uint acknowledgedSession,
        string requestedDepth, string requestedPacing,
        out uint currentSession)
    {
        currentSession = SessionId(status);
        uint part, fingerprint;
        string module = Text(status, "moduleId");
        bool acknowledged = acknowledgedSession != 0 &&
            currentSession == acknowledgedSession;
        bool provisional = acknowledgedSession == 0 &&
            module == requestedModule;
        // A lost Start ACK may arrive after the worker has replaced its
        // temporary label with the ID1 observed in this same Identify. In
        // that case, require the current depth profile and exact requested
        // settings as well as the newly observed part and session.
        bool liveFingerprint = acknowledgedSession == 0 &&
            CemModuleIdentity.IsFingerprintToken(identifiedFingerprint) &&
            module == identifiedFingerprint &&
            Text(status, "profileId") == FreshProfileId &&
            UInt32.TryParse(Text(status, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) && fingerprint != 0 &&
            Text(status, "prefixDepthRequested") == requestedDepth &&
            Text(status, "pacingRequested") == requestedPacing &&
            !Flag(status, "branchMode");
        if (Text(status, "op") != "p1depthstatus" ||
            Text(status, "platform") != "p1" ||
            Text(status, "searchProfile") != "depth" ||
            currentSession == 0 || currentSession == previousSession ||
            !(acknowledged || provisional || liveFingerprint) ||
            !UInt32.TryParse(Text(status, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) ||
            (part != 0 && expectedPart != 0 && part != expectedPart) ||
            (liveFingerprint && (expectedPart == 0 ||
                part != expectedPart)))
            return false;
        return true;
    }

    internal static bool StartStatusBelongs(
        Dictionary<string, object> status, string requestedModule,
        uint expectedPart, uint previousSession, uint acknowledgedSession,
        out uint currentSession)
    {
        return StartStatusBelongs(status, requestedModule, "",
            expectedPart, previousSession, acknowledgedSession,
            "", "", out currentSession);
    }

    internal static string StartFailureDetail(
        Dictionary<string, object> reply,
        Dictionary<string, object> status, bool statusBelongs)
    {
        if (statusBelongs) {
            string fault = FaultLabel(status);
            if (fault.Length > 0) return fault;
        }
        string responseError = Text(reply, "error");
        if (responseError.Length > 0)
            return "P1 start error: " + responseError;
        if (statusBelongs && Text(status, "searchState") == "error")
            return "P1 start ended in an unspecified ESP error state.";
        return "ESP did not confirm the P1 depth session.";
    }

    internal static bool StartStopAck(
        Dictionary<string, object> reply, uint sessionId)
    {
        return Text(reply, "op") == "p1depthstop" &&
            Text(reply, "platform") == "p1" &&
            SessionId(reply) == sessionId &&
            Text(reply, "error").Length == 0 && Flag(reply, "stopping");
    }

    internal static bool StartStopReleased(
        Dictionary<string, object> status, uint sessionId)
    {
        return Text(status, "op") == "p1depthstatus" &&
            Text(status, "platform") == "p1" &&
            SessionId(status) == sessionId &&
            !Running(status) && Flag(status, "canReleased") &&
            !Flag(status, "canReady") && !Flag(status, "rmtReady") &&
            !Flag(status, "programmingMode");
    }

    internal static bool ResumeAck(Dictionary<string, object> reply,
        string moduleId, uint sessionId, uint expectedPart,
        string profileId, uint profileFingerprint,
        string savedDepth, string savedPacing)
    {
        return Text(reply, "op") == "p1depthresume" &&
            Text(reply, "platform") == "p1" &&
            Text(reply, "error").Length == 0 &&
            Flag(reply, "started") &&
            Text(reply, "moduleId") == moduleId &&
            Text(reply, "sessionId") == sessionId.ToString(
                CultureInfo.InvariantCulture) &&
            Text(reply, "checkpointPart") == expectedPart.ToString(
                CultureInfo.InvariantCulture) &&
            Text(reply, "prefixDepthRequested") == savedDepth &&
            Text(reply, "pacingRequested") == savedPacing &&
            Text(reply, "profileId") == profileId &&
            Text(reply, "profileFingerprint") ==
                profileFingerprint.ToString(CultureInfo.InvariantCulture);
    }

    internal static bool ConfirmedStatus(Dictionary<string, object> status,
        string moduleId, uint sessionId, uint expectedPart,
        string requested)
    {
        uint part, echoedSession, fingerprint;
        int active;
        if (Text(status, "op") != "p1depthstatus" ||
            Text(status, "platform") != "p1" ||
            Text(status, "moduleId") != moduleId ||
            Text(status, "prefixDepthRequested") != requested ||
            !UInt32.TryParse(Text(status, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out echoedSession) ||
            echoedSession != sessionId ||
            !UInt32.TryParse(Text(status, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) ||
            part == 0 || (expectedPart != 0 && part != expectedPart) ||
            Text(status, "profileId").Length == 0 ||
            !UInt32.TryParse(Text(status, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !Int32.TryParse(Text(status, "prefixDepthActive"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out active) || (active != 0 && active != 2 && active != 3) ||
            (requested == "2" && active == 3) ||
            !Flag(status, "shuffleConfirmed")) return false;
        object raw;
        return status.TryGetValue("shuffle", out raw) && ValidShuffle(raw);
    }

    // A queued fresh Start still echoes the operator's temporary label.
    // The worker may replace it with the observed ID1 from its own live
    // identify. Depth status does not repeat the raw 50 96 evidence, so
    // compare the worker's token with the immediately preceding Identify.
    internal static bool ConfirmedFreshStart(Dictionary<string, object> status,
        string requestedModule, string identifiedFingerprint,
        uint sessionId, uint expectedPart,
        string requestedDepth, out string confirmedModule)
    {
        confirmedModule = "";
        string state = Text(status, "searchState");
        bool started = (state == "ranking" || state == "sweeping") &&
            Flag(status, "checkpointResumable");
        bool found = state == "found" && Flag(status, "pinVerified") &&
            Flag(status, "canReleased");
        if (!started && !found) return false;
        string module = Text(status, "moduleId");
        if (!ConfirmedStatus(status, module, sessionId, expectedPart,
                requestedDepth)) return false;
        if (Text(status, "liveIdentity") !=
                expectedPart.ToString(CultureInfo.InvariantCulture) ||
            (started && Text(status, "identitySource") != "depth_live"))
            return false;
        if (CemModuleIdentity.IsFingerprintToken(module)) {
            // A fresh Identify supplies independent same-session evidence
            // when available. If it did not, the worker's ID1 is still
            // usable: the firmware creates that token only after two
            // matching live replies on this part.
            if (!String.IsNullOrEmpty(identifiedFingerprint) &&
                identifiedFingerprint != module) return false;
        } else if (module != requestedModule ||
                   CemModuleIdentity.HasReservedIdentityPrefix(module) ||
                   !String.IsNullOrEmpty(identifiedFingerprint)) return false;
        confirmedModule = module;
        return true;
    }

    internal static string WaitForFreshStart(
        Func<Dictionary<string, object>> poll, string requestedModule,
        string identifiedFingerprint, uint sessionId, uint expectedPart,
        string requestedDepth,
        int timeoutMilliseconds)
    {
        if (poll == null) throw new ArgumentNullException("poll");
        var timer = System.Diagnostics.Stopwatch.StartNew();
        do {
            Dictionary<string, object> status = poll();
            string state = Text(status, "searchState");
            string module = Text(status, "moduleId");
            if (Text(status, "error").Length > 0 ||
                Text(status, "fault").Length > 0 ||
                Text(status, "lockout").Length > 0 ||
                state == "error" || state == "lockout" ||
                state == "cancelled" || state == "inconclusive" ||
                state == "exhausted" || state == "prefix_exhausted" ||
                state == "incomplete") {
                string fault = FaultLabel(status);
                throw new InvalidOperationException(
                    "ESP P1 start stopped: " +
                    (fault.Length > 0 ? fault : state));
            }
            string confirmed;
            if (ConfirmedFreshStart(status, requestedModule,
                    identifiedFingerprint, sessionId, expectedPart, requestedDepth,
                    out confirmed))
                return confirmed;
            if ((state == "ranking" || state == "sweeping" ||
                    state == "found") &&
                ConfirmedStatus(status, module, sessionId, expectedPart,
                    requestedDepth))
                throw new InvalidOperationException(
                    "ESP P1 start identity differs from its confirmed fingerprint or requested module label.");
            Thread.Sleep(400);
        } while (timer.ElapsedMilliseconds < timeoutMilliseconds);
        throw new TimeoutException(
            "ESP did not confirm the live P1 module, profile and byte order after Start.");
    }

    internal static string ConfirmedLabel(Dictionary<string, object> status)
    {
        if (status == null) return "Depth: waiting for ESP";
        string requested = Text(status, "prefixDepthRequested");
        string active = Text(status, "prefixDepthActive");
        string profile = Text(status, "profileId");
        if (requested != "auto" && requested != "2" && requested != "3")
            return "Depth: waiting for ESP";
        string label = requested == "auto" ? "AUTO" :
            "REQUESTED " + requested;
        label += active == "2" || active == "3" ?
            " · active " + active + " ranked bytes" : " · ranking";
        string beam = BeamLabel(status);
        if (beam.Length > 0) label += " · " + beam;
        string fallback = Text(status, "fallbackReason");
        if (fallback.Length > 0) label += " · " + fallback;
        return label + (profile.Length > 0 ? " · " + profile : "");
    }

    internal static string BeamLabel(Dictionary<string, object> status)
    {
        if (!Flag(status, "beamActive")) return "";
        int stage, cursor, count;
        if (!Int32.TryParse(Text(status, "beamStage"), NumberStyles.None,
                CultureInfo.InvariantCulture, out stage) ||
            !Int32.TryParse(Text(status, "beamCursor"), NumberStyles.None,
                CultureInfo.InvariantCulture, out cursor) ||
            !Int32.TryParse(Text(status, "beamCount"), NumberStyles.None,
                CultureInfo.InvariantCulture, out count) ||
            stage < 1 || stage > 4 || count < 1 ||
            (count > 3 && count != 9 && count != 27) ||
            cursor < 0 || cursor >= count) return "";
        if (count == 27 && stage == 3)
            return "depth-2 branch " + (cursor / 3 + 1).ToString(
                CultureInfo.InvariantCulture) + "/9";
        if (count == 27 && stage == 4)
            return "depth-3 branch " + (cursor + 1).ToString(
                CultureInfo.InvariantCulture) + "/27";
        string step = stage == 1 ? "B1 rank" : stage == 2 ? "B2 rank" :
            "prefix sweep";
        return step + " " + (cursor + 1).ToString(
            CultureInfo.InvariantCulture) + "/" +
            count.ToString(CultureInfo.InvariantCulture);
    }

    internal static bool Terminal(Dictionary<string, object> status)
    {
        string state = Text(status, "searchState");
        return state == "found" || state == "incomplete" ||
            state == "exhausted" || state == "error" ||
            state == "lockout" || state == "cancelled" ||
            state == "prefix_exhausted" || state == "inconclusive";
    }

    internal static bool Running(Dictionary<string, object> status)
    {
        string state = Text(status, "searchState");
        return state == "starting" || state == "ranking" ||
            state == "sweeping" || state == "stopping";
    }

    internal static bool CurrentFound(Dictionary<string, object> status)
    {
        return Text(status, "searchState") == "found" &&
            Flag(status, "pinVerified") && Flag(status, "canReleased") &&
            Flag(status, "pinCurrentAuthorizationVerified") &&
            !Flag(status, "foundHydrated");
    }

    internal static bool SavedFound(Dictionary<string, object> status)
    {
        return Text(status, "searchState") == "found" &&
            Flag(status, "pinVerified") && Flag(status, "canReleased") &&
            !CurrentFound(status);
    }

    // A completed depth search can release CAN before the generic status
    // poll catches up. Direct PIN verification and memory reads start with a
    // fresh Identify, so a confirmed, fully released Found result may use
    // those controls without waiting for a stale "running" flag to clear.
    internal static bool ReadyForDirectActions(
        Dictionary<string, object> status)
    {
        return Text(status, "op") == "p1depthstatus" &&
            Text(status, "platform") == "p1" &&
            Text(status, "searchProfile") == "depth" &&
            (CurrentFound(status) || SavedFound(status)) &&
            !Flag(status, "canReady") && !Flag(status, "rmtReady") &&
            !Flag(status, "programmingMode") &&
            !Flag(status, "exitTxFault") &&
            !Flag(status, "releaseFault");
    }

    // A generic p1status sample can lag behind the depth worker's terminal
    // result. A fully released Found result wins only for the same exact
    // module/session/profile tuple. A different CEM or new run never inherits
    // the old result's idle controls.
    internal static bool FoundOverridesGeneric(
        Dictionary<string, object> generic,
        Dictionary<string, object> depth)
    {
        if (!ReadyForDirectActions(depth) ||
            Text(generic, "op") != "p1status" ||
            Text(generic, "platform") != "p1" ||
            Text(generic, "searchProfile") != "depth" ||
            !Flag(generic, "p1DepthCapable")) return false;
        string part = Text(depth, "part");
        string session = Text(depth, "sessionId");
        string profile = Text(depth, "profileId");
        string fingerprint = Text(depth, "profileFingerprint");
        string module = Text(depth, "moduleId");
        return part.Length > 0 && part != "0" &&
            session.Length > 0 && session != "0" &&
            profile.Length > 0 && fingerprint.Length > 0 &&
            fingerprint != "0" && module.Length > 0 &&
            Text(generic, "part") == part &&
            Text(generic, "sessionId") == session &&
            Text(generic, "depthSessionId") == session &&
            Text(generic, "profileId") == profile &&
            Text(generic, "profileFingerprint") == fingerprint &&
            Text(generic, "moduleLabel") == module;
    }

    internal static int Phase(Dictionary<string, object> status)
    {
        string state = Text(status, "searchState");
        if (state == "ranking") return 1;
        if (state == "sweeping" || state == "incomplete") return 3;
        if (state == "found") return 4;
        if (state == "exhausted") return 5;
        if (state == "error" || state == "inconclusive" ||
            state == "prefix_exhausted") return 6;
        return 0;
    }

    // A rank cell is 250 interleaved ABBA duos (1,000 CAN trials).
    // This is only the time to complete ranking; the suffix rate is measured
    // after the worker enters Sweep and must never be inferred from rank.
    private static long PositionRemainingCalls(int doneCells, uint callsPerPos)
    {
        int clamped = Math.Max(0, Math.Min(400, doneCells));
        if (callsPerPos == 54400u) {
            return clamped <= 200 ?
                (200L - clamped) * 96L + 35200L :
                (400L - clamped) * 176L;
        }
        long perPos = callsPerPos > 0 ? (long)callsPerPos : 400000L;
        return ((400L - clamped) * perPos) / 400L;
    }

    internal static long RankRemainingProbes(Dictionary<string, object> status)
    {
        uint callsPerPos;
        if (!UInt32.TryParse(Text(status, "rankCallsPerPosition"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out callsPerPos))
            callsPerPos = 0;
        long perPos = callsPerPos > 0 ? (long)callsPerPos : 400000L;
        if (Flag(status, "beamActive")) {
            int stage, cursor, count, done;
            if (!Int32.TryParse(Text(status, "beamStage"), out stage) ||
                !Int32.TryParse(Text(status, "beamCursor"), out cursor) ||
                !Int32.TryParse(Text(status, "beamCount"), out count) ||
                !Int32.TryParse(Text(status, "rankCompletedCells"), out done) ||
                count < 1 || (count > 3 && count != 9 && count != 27) ||
                cursor < 0 || cursor >= count)
                return -1;
            if (stage == 3 || stage == 4) return 0;
            if (stage != 1 && stage != 2) return -1;
            long futurePositions = Math.Max(0, count - cursor - 1);
            if (stage == 1 && Text(status, "prefixDepthRequested") != "2")
                futurePositions += 3;
            if (stage == 2 && count == 9)
                futurePositions += (2 - cursor / 3);
            return PositionRemainingCalls(done, callsPerPos) +
                futurePositions * perPos;
        }
        string requested = Text(status, "prefixDepthRequested");
        int positions = requested == "2" ? 2 : 3;
        int position, completed;
        if (!Int32.TryParse(Text(status, "rankPosition"), out position) ||
            !Int32.TryParse(Text(status, "rankCompletedCells"), out completed))
            return -1;
        position = Math.Max(0, Math.Min(positions, position));
        if (position >= positions) return 0;
        long future = Math.Max(0, positions - position - 1);
        return PositionRemainingCalls(completed, callsPerPos) +
            future * perPos;
    }

    internal static void WireMasks(Dictionary<string, object> status,
        out int locked, out int active)
    {
        locked = 0;
        active = 0;
        object rawShuffle, rawConfidence, rawDecision;
        if (status == null || !status.TryGetValue("shuffle", out rawShuffle) ||
            !status.TryGetValue("rankConfident", out rawConfidence) ||
            !ValidShuffle(rawShuffle)) return;
        IList shuffle = rawShuffle as IList;
        IList confident = rawConfidence as IList;
        IList decisions = status.TryGetValue("rankDecision", out rawDecision) ?
            rawDecision as IList : null;
        if (confident == null || confident.Count < 3) return;
        int rankPosition;
        if (!Int32.TryParse(Text(status, "rankPosition"), out rankPosition))
            return;
        for (int logical = 0; logical < 3; ++logical) {
            int wire = Convert.ToInt32(shuffle[logical], CultureInfo.InvariantCulture);
            bool selectedFromSavedRank = decisions != null &&
                decisions.Count > logical && String.Equals(
                    Convert.ToString(decisions[logical], CultureInfo.InvariantCulture),
                    "selection_restored", StringComparison.OrdinalIgnoreCase);
            if (String.Equals(Convert.ToString(confident[logical],
                    CultureInfo.InvariantCulture), "True",
                    StringComparison.OrdinalIgnoreCase) || selectedFromSavedRank)
                locked |= 1 << wire;
            else if (Text(status, "searchState") == "ranking" &&
                logical == rankPosition) active |= 1 << wire;
        }
        if (Text(status, "searchState") == "sweeping")
            active = 0x3f & ~locked;
    }

    internal static bool VerifiedWirePin(Dictionary<string, object> reply,
        uint sessionId, string moduleId, uint part, out string wirePin)
    {
        wirePin = "";
        uint echoedSession, echoedPart, fingerprint, confirmations;
        string candidate = Text(reply, "wirePin");
        if (Text(reply, "op") != "p1depthreveal" ||
            Text(reply, "platform") != "p1" ||
            Text(reply, "error").Length != 0 ||
            Text(reply, "moduleId") != moduleId ||
            Text(reply, "pinEncoding") != "wire" ||
            !Flag(reply, "verified") ||
            !UInt32.TryParse(Text(reply, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out echoedSession) ||
            echoedSession != sessionId ||
            !UInt32.TryParse(Text(reply, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out echoedPart) ||
            echoedPart != part || part == 0 ||
            !UInt32.TryParse(Text(reply, "confirmationCount"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out confirmations) || confirmations < 2 ||
            Text(reply, "profileId").Length == 0 ||
            !UInt32.TryParse(Text(reply, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !Regex.IsMatch(candidate, "^[0-9]{12}$")) return false;
        wirePin = candidate;
        return true;
    }

    // A Found P1 depth record can be hydrated from FRAM after restart.
    // Reveal checks that saved session, but sends no new CAN PIN trial.
    internal static string SavedRevealLabel(bool wireOrder)
    {
        return wireOrder ?
            "Saved verified wire-order PIN (not rechecked on connected CEM): " :
            "Saved P1 PIN (not rechecked on connected CEM): ";
    }

    internal static string FaultLabel(Dictionary<string, object> status)
    {
        string lockout = Text(status, "lockout");
        string fault = Text(status, "fault");
        if (lockout.Length > 0) return "P1 lockout: " + lockout;
        if (fault.Length > 0) return "P1 fault: " + fault;
        if (Text(status, "error").Length > 0)
            return "P1 error: " + Text(status, "error");
        if (Flag(status, "exitTxFault"))
            return "CEM exit transmission fault; ESP CAN was released but CEM exit is unconfirmed.";
        if (Text(status, "searchState") == "incomplete")
            return "Bounded suffix slice ended; resume the same module/profile to continue.";
        if (Text(status, "searchState") == "prefix_exhausted")
            return "This ranked three-byte prefix was exhausted; the PIN may be under another prefix.";
        if (Text(status, "searchState") == "inconclusive")
            return "Timing rank was inconclusive; no suffix sweep was authorized.";
        return "";
    }

    private static bool ValidShuffle(object raw)
    {
        IList order = raw as IList;
        if (order == null || order.Count != 6) return false;
        var seen = new bool[6];
        foreach (object cell in order) {
            int value;
            if (!Int32.TryParse(Convert.ToString(cell,
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) ||
                value < 0 || value > 5 || seen[value]) return false;
            seen[value] = true;
        }
        return true;
    }

    private static bool Flag(Dictionary<string, object> row, string key)
    {
        return String.Equals(Text(row, key), "True",
            StringComparison.OrdinalIgnoreCase);
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }
}
