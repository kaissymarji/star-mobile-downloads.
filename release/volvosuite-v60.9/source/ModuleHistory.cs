using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;
using System.Web.Script.Serialization;

// Local history deliberately treats a hardware part number as non-unique.
// Each USB connection gets its own session ID. P1/P2 PIN records are stored
// by physical label, live part, profile and firmware session; a selected PIN
// still requires fresh authorization from the connected CEM.
internal sealed class ModuleHistory
{
    internal sealed class PinRecord
    {
        internal string Id, Platform, Part, Module, Session, VerifiedUtc;
        internal string ConnectionMode, Pacing, ByteOrder;
        internal string FirmwareSessionId, ProfileId, ProfileFingerprint;
        internal bool LegacyGlobal;
        public override string ToString()
        {
            return VerifiedUtc + "  " + Platform.ToUpperInvariant() + " part " +
                Part + "  " + Module + "  " + ConnectionMode + "  " + ByteOrder;
        }
    }

    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static readonly byte[] PinEntropy = Encoding.UTF8.GetBytes(
        "VolvoSuite verified module PIN record v1");
    private readonly string dataRoot;
    private readonly string root;
    private string session;
    private string sessionFolder;
    private string identityKey = "";
    private string lastEventSignature = "";
    private DateTime lastSnapshotUtc = DateTime.MinValue;
    private Dictionary<string, object> latest;
    private readonly object gate = new object();

    internal ModuleHistory(string dataRoot)
    {
        this.dataRoot = dataRoot;
        root = Path.Combine(dataRoot, "module-history");
        session = Guid.NewGuid().ToString("N");
        sessionFolder = Path.Combine(root, "sessions", session);
    }

    internal string SessionId { get { return session; } }

    internal string DumpFolder
    {
        get {
            lock (gate) {
                // A dump destination is chosen before the two hardware reads
                // confirm which verified credential and memory profile were
                // used. Never put it under a previous status's identity.
                string folder = Path.Combine(root, "dump-inbox", session);
                Directory.CreateDirectory(folder);
                return folder;
            }
        }
    }

    internal string NewDumpPath(string platform, uint part, string kind)
    {
        if (platform != "p1" || part == 0 ||
            (kind != "eeprom" && kind != "flash"))
            throw new ArgumentException("Invalid P1 dump identity or kind.");
        string name = "p1-" + part.ToString(CultureInfo.InvariantCulture) +
            "-" + kind + "-" + DateTime.UtcNow.ToString(
                "yyyyMMddHHmmssfff", CultureInfo.InvariantCulture) + "-" +
            Guid.NewGuid().ToString("N").Substring(0, 6) + ".bin";
        return Path.Combine(DumpFolder, name);
    }

    internal void RecordVerifiedDump(string platform,
        Dictionary<string, object> freshIdentify, P1UsbDumpResult result)
    {
        uint part;
        if (platform != "p1" || result == null || result.Part == 0 ||
            (result.Kind != "eeprom" && result.Kind != "flash") ||
            String.IsNullOrEmpty(result.BinaryPath) ||
            !Regex.IsMatch(result.Sha256 ?? "", "^[0-9a-fA-F]{64}$"))
            throw new ArgumentException("Invalid verified dump metadata.");
        if (Text(freshIdentify, "op") != "p1identify" ||
            Text(freshIdentify, "platform") != platform ||
            Text(freshIdentify, "identified") != "True" ||
            Text(freshIdentify, "error").Length != 0 ||
            !UInt32.TryParse(Text(freshIdentify, "part"),
                NumberStyles.None, CultureInfo.InvariantCulture, out part) ||
            part != result.Part)
            throw new InvalidDataException(
                "Verified dump lacks a matching fresh live P1 identify reply.");
        lock (gate) {
            uint fingerprint, firstSession, secondSession;
            bool complete =
                UInt32.TryParse(result.ProfileFingerprint,
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out fingerprint) && fingerprint != 0 &&
                UInt32.TryParse(result.ReadSessionId,
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out firstSession) && firstSession != 0 &&
                UInt32.TryParse(result.SecondReadSessionId,
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out secondSession) && secondSession != 0;
            string eventFolder = Path.Combine(root, "unattributed", session);
            if (complete) {
                try {
                    eventFolder = ModuleSessionPaths.ForSession(dataRoot,
                        platform, part.ToString(CultureInfo.InvariantCulture),
                        result.ModuleLabel, result.ProfileId, fingerprint,
                        result.ReadSessionId);
                } catch (ArgumentException) { complete = false; }
            }
            if (!complete)
                eventFolder = Path.Combine(root, "unattributed", session);
            var row = new Dictionary<string, object> {
                {"timestampUtc", DateTime.UtcNow.ToString("o",
                    CultureInfo.InvariantCulture)},
                {"action", "verified_dump"}, {"platform", platform},
                {"part", part}, {"kind", result.Kind},
                {"path", result.BinaryPath}, {"sha256", result.Sha256},
                {"session", session},
                {"attribution", complete ? "confirmed_read_tuple" : "unattributed"},
                {"firmwareSessionId", complete ? result.ReadSessionId : ""},
                {"secondReadSessionId", complete ? result.SecondReadSessionId : ""},
                {"profileId", complete ? result.ProfileId : ""},
                {"profileFingerprint", complete ? result.ProfileFingerprint : ""},
                {"moduleLabel", complete ? result.ModuleLabel : ""},
                {"moduleLabelSource", complete ?
                    result.ModuleLabelSource : ""},
                {"pinSource", complete ? result.PinSource : ""},
                {"credentialModuleLabel", complete ?
                    result.CredentialModuleLabel : ""},
                {"historyIdentityMatch", complete}
            };
            Append(Path.Combine(eventFolder, "events.jsonl"), row);
        }
    }

    internal void Observe(Dictionary<string, object> status, string platform)
    {
        if (status == null || !ValidPlatform(platform) ||
            Text(status, "platform") != platform) return;
        string op = Text(status, "op");
        if (op != "status" && op != "p1status" && op != "p1identify" &&
            op != "p2status" && op != "p2identify" &&
            op != "p1depthstatus") return;
        lock (gate) {
            // P2 profile archives use the identity echoed by firmware.
            // A user-editable display label is only a legacy fallback.
            string moduleId = platform == "p2" ?
                Text(status, "moduleId") : Text(status, "moduleToken");
            if (moduleId.Length == 0) moduleId = Text(status, "moduleLabel");
            if (moduleId.Length == 0) moduleId = Text(status, "moduleId");
            string firmwareSessionId = Text(status, "sessionId");
            if (firmwareSessionId == "0") firmwareSessionId = "";
            string profileId = Text(status, "profileId");
            string fingerprint = Text(status, "profileFingerprint");
            string profiledFolder = platform == "p2" ?
                ProfiledSessionFolder(platform, status, moduleId, profileId,
                    fingerprint, firmwareSessionId) : null;
            string identity = platform + "|" +
                Text(status, platform == "p3" ? "vin" : "part") + "|" +
                moduleId;
            if (platform == "p1" ||
                (platform == "p2" && profiledFolder != null))
                identity += "|" + profileId + "|" +
                    fingerprint + "|" + firmwareSessionId;
            if (Text(status, platform == "p3" ? "vin" : "part").Length > 0 ||
                moduleId.Length > 0) {
                if (identityKey.Length > 0 && identity != identityKey) {
                    session = Guid.NewGuid().ToString("N");
                    sessionFolder = Path.Combine(root, "unattributed", session);
                    lastEventSignature = "";
                    lastSnapshotUtc = DateTime.MinValue;
                    latest = null;
                }
                identityKey = identity;
            }
            // P1 direct known-PIN reads can lack a firmware session nonce.
            // Resolve their host-scoped path after a module change creates
            // the new host session ID.
            if (platform == "p1")
                profiledFolder = ProfiledSessionFolder(platform, status,
                    moduleId, profileId, fingerprint, firmwareSessionId);
            // A stale bound folder must never receive a reply that no longer
            // carries the complete module/session/profile tuple.
            sessionFolder = profiledFolder ?? Path.Combine(root,
                platform == "p3" ? "sessions" : "unattributed", session);
            var snapshot = SafeSnapshot(status, platform);
            if (platform == "p1" || platform == "p2") {
                snapshot["firmwareSessionId"] = firmwareSessionId;
                snapshot["historyKeyScope"] = profiledFolder != null ?
                    "module_profile_session" : "unattributed_connection";
            }
            Directory.CreateDirectory(sessionFolder);
            latest = snapshot;
            string signature = String.Join("|", new string[] {
                Text(snapshot, "part"), Text(snapshot, "vin"),
                Text(snapshot, "state"), Text(snapshot, "search"),
                Text(snapshot, "connMode"), Text(snapshot, "pacingRequested"),
                Text(snapshot, "pacingActive"), Text(snapshot, "byteOrder"),
                Text(snapshot, "profileId"),
                Text(snapshot, "profileFingerprint"),
                Text(snapshot, "firmwareSessionId"),
                Text(snapshot, "historyKeyScope"),
                Text(snapshot, "checkpointGeneration"),
                Text(snapshot, "checkpointSessionId"),
                Text(snapshot, "checkpointResumable"),
                Text(snapshot, "depthCheckpointGeneration"),
                Text(snapshot, "depthCheckpointSessionId"),
                Text(snapshot, "depthCheckpointResumable"),
                Text(snapshot, "prefixDepthActive"),
                Text(snapshot, "fault"), Text(snapshot, "lockout"),
                Text(snapshot, "result") });
            bool changed = signature != lastEventSignature;
            if (changed) {
                Append(Path.Combine(sessionFolder, "events.jsonl"), snapshot);
                lastEventSignature = signature;
            }
            if (!changed && (DateTime.UtcNow - lastSnapshotUtc).TotalSeconds < 3)
                return;
            object ranked;
            object live;
            // P1/P2 rank bytes are persisted only with a complete live
            // part/module/session/profile tuple. An unattributed connection
            // still gets its nonsensitive status and event log, but cannot
            // create a reusable ranked sidecar for another CEM.
            if ((platform == "p3" || profiledFolder != null) &&
                (status.TryGetValue("rankTop", out ranked) ||
                 status.TryGetValue("liveHex", out live))) {
                var sensitive = new Dictionary<string, object> {
                    {"session", session},
                    {"timestampUtc", DateTime.UtcNow.ToString("o",
                        CultureInfo.InvariantCulture)},
                    {"rankTopProvisional", Text(status, "rankTopProvisional")}
                };
                if (ranked != null) sensitive["rankTop"] = ranked;
                if (status.TryGetValue("liveHex", out live) && live != null)
                    sensitive["liveHex"] = live;
                byte[] encrypted = ProtectedData.Protect(
                    Encoding.UTF8.GetBytes(Json.Serialize(sensitive)),
                    PinEntropy, DataProtectionScope.CurrentUser);
                AtomicWriteBytes(Path.Combine(sessionFolder,
                    "latest-ranked.dpapi"), encrypted);
                snapshot["rankedSidecarProtected"] = true;
            }
            AtomicWrite(Path.Combine(sessionFolder, "latest.json"),
                Json.Serialize(snapshot) + Environment.NewLine);
            if (platform == "p1") ArchiveP1CheckpointManifest(status);
            if (platform == "p2" && profiledFolder != null)
                ArchiveP2CheckpointManifest(status, profiledFolder);
            lastSnapshotUtc = DateTime.UtcNow;
        }
    }

    internal void Event(string platform, string action,
        Dictionary<string, object> confirmedReply)
    {
        if (!ValidPlatform(platform) || confirmedReply == null ||
            Text(confirmedReply, "error").Length > 0) return;
        var row = SafeSnapshot(confirmedReply, platform);
        row["action"] = action;
        lock (gate) {
            string folder = platform == "p3" ? sessionFolder :
                Path.Combine(root, "unattributed", session);
            string moduleId = Text(confirmedReply, "moduleId");
            if (moduleId.Length == 0)
                moduleId = Text(confirmedReply, "moduleToken");
            if (moduleId.Length == 0)
                moduleId = Text(confirmedReply, "moduleLabel");
            uint firmwareSession;
            string bound = UInt32.TryParse(Text(confirmedReply, "sessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out firmwareSession) && firmwareSession != 0 ?
                ProfiledSessionFolder(platform, confirmedReply, moduleId,
                    Text(confirmedReply, "profileId"),
                    Text(confirmedReply, "profileFingerprint"),
                    Text(confirmedReply, "sessionId")) : null;
            if (bound != null) folder = bound;
            if (platform != "p3")
                row["historyKeyScope"] = bound != null ?
                    "module_profile_session" : "unattributed_connection";
            Append(Path.Combine(folder, "events.jsonl"), row);
        }
    }

    // Preserve compact on-chip ranking evidence in an encrypted sidecar.
    // The status page must echo the firmware identity; a part number alone
    // cannot identify one physical CEM or one profile revision.
    internal string ArchiveP1RankPage(Dictionary<string, object> page)
    {
        uint part, sessionId, fingerprint, position, pageIndex, generation;
        if (Text(page, "op") != "p1depthrankpage" ||
            Text(page, "platform") != "p1" ||
            P1RankOrder(page).Length == 0 ||
            Text(page, "error").Length > 0 ||
            !UInt32.TryParse(Text(page, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0 ||
            !UInt32.TryParse(Text(page, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out sessionId) || sessionId == 0 ||
            !UInt32.TryParse(Text(page, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !UInt32.TryParse(Text(page, "position"), NumberStyles.None,
                CultureInfo.InvariantCulture, out position) || position > 2 ||
            !UInt32.TryParse(Text(page, "page"), NumberStyles.None,
                CultureInfo.InvariantCulture, out pageIndex) || pageIndex > 19 ||
            !UInt32.TryParse(Text(page, "checkpointGeneration"), NumberStyles.None,
                CultureInfo.InvariantCulture, out generation) ||
                generation == 0 || Text(page, "available") != "True")
            throw new InvalidDataException(
                "Rank page lacks confirmed module/session/profile metadata.");
        object rawRows;
        System.Collections.IList rows = page.TryGetValue("rows", out rawRows) ?
            rawRows as System.Collections.IList : null;
        if (rows == null || rows.Count != 5)
            throw new InvalidDataException("Rank page must contain five completed candidates.");
        var seen = new bool[100];
        foreach (object raw in rows) {
            var row = raw as Dictionary<string, object>;
            uint candidate;
            object scoresRaw;
            if (row == null ||
                !UInt32.TryParse(Text(row, "candidate"), NumberStyles.None,
                    CultureInfo.InvariantCulture, out candidate) ||
                candidate > 99 || seen[candidate] ||
                Text(row, "complete") != "True" ||
                !row.TryGetValue("blockScoresUs", out scoresRaw) ||
                !(scoresRaw is System.Collections.IList) ||
                ((System.Collections.IList)scoresRaw).Count != 4)
                throw new InvalidDataException("Rank page candidate summary is incomplete.");
            seen[candidate] = true;
        }
        // P1B7 can rank B1/B2 repeatedly under different prefix parents in
        // one session. The journal's current generation is not a stable page
        // identity, so use the run captured when that parent rank began.
        bool hasRun = page.ContainsKey("rankRunGeneration") ||
            page.ContainsKey("rankRunSeed") ||
            page.ContainsKey("rankPrefix");
        uint runGeneration = 0, runSeed = 0;
        int b0 = 0, b1 = 0;
        if (hasRun) {
            object rawPrefix;
            var prefix = page.TryGetValue("rankPrefix", out rawPrefix) ?
                rawPrefix as System.Collections.IList : null;
            if (!UInt32.TryParse(Text(page, "rankRunGeneration"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out runGeneration) || runGeneration == 0 ||
                !UInt32.TryParse(Text(page, "rankRunSeed"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out runSeed) || runSeed == 0 ||
                prefix == null || prefix.Count != 2 ||
                !Int32.TryParse(Convert.ToString(prefix[0],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out b0) ||
                !Int32.TryParse(Convert.ToString(prefix[1],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out b1) ||
                b0 < 0 || b0 > 99 || b1 < 0 || b1 > 99)
                throw new InvalidDataException(
                    "Rank page lacks a valid parent/run identity.");
        }
        string folder = ModuleSessionPaths.ForSession(dataRoot, "p1",
            part.ToString(CultureInfo.InvariantCulture),
            Text(page, "moduleId"), Text(page, "profileId"),
            fingerprint, sessionId.ToString(CultureInfo.InvariantCulture));
        string filename = hasRun ? String.Format(
            CultureInfo.InvariantCulture,
            "rank-p{0}-run{1}-seed{2}-b{3:D2}{4:D2}-page{5}.dpapi",
            position, runGeneration, runSeed, b0, b1, pageIndex) :
            String.Format(CultureInfo.InvariantCulture,
                "rank-p{0}-g{1}-page{2}.dpapi",
                position, generation, pageIndex);
        string path = Path.Combine(folder, filename);
        byte[] protectedPage = ProtectedData.Protect(
            Encoding.UTF8.GetBytes(Json.Serialize(page)), PinEntropy,
            DataProtectionScope.CurrentUser);
        lock (gate) {
            Directory.CreateDirectory(folder);
            AtomicWriteBytes(path, protectedPage);
        }
        return path;
    }

    // A rank page's profile fingerprint includes the shuffle, but the
    // explicit firmware echo prevents a mismatched page from being filed
    // under a different active byte order even if a hash collides.
    internal static string P1RankOrder(Dictionary<string, object> row)
    {
        object raw;
        var cells = row != null && row.TryGetValue("shuffle", out raw) ?
            raw as System.Collections.IList : null;
        if (cells == null || cells.Count != 6) return "";
        var order = new string[6];
        int seen = 0;
        for (int index = 0; index < 6; index++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(cells[index],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) ||
                value < 0 || value > 5 || (seen & (1 << value)) != 0)
                return "";
            order[index] = value.ToString(CultureInfo.InvariantCulture);
            seen |= 1 << value;
        }
        return String.Join(",", order);
    }

    internal PinRecord SaveVerifiedPin(string platform, string pin,
        Dictionary<string, object> verifiedReply, string module)
    {
        string pattern = platform == "p3" ? "^[0-9]{10}$" : "^[0-9]{12}$";
        bool depthReveal = platform == "p1" &&
            Text(verifiedReply, "op") == "p1depthreveal";
        bool directP1Unlock = platform == "p1" &&
            Text(verifiedReply, "op") == "p1unlock";
        bool p2Reveal = platform == "p2" &&
            Text(verifiedReply, "op") == "p2reveal" &&
            Text(verifiedReply, "identityBound") == "True" &&
            Text(verifiedReply, "verified") == "True";
        uint p2Session, p2Fingerprint;
        if (p2Reveal &&
            (!UInt32.TryParse(Text(verifiedReply, "sessionId"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out p2Session) || p2Session == 0 ||
             !UInt32.TryParse(Text(verifiedReply, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out p2Fingerprint) || p2Fingerprint == 0 ||
             !(Regex.IsMatch(Text(verifiedReply, "moduleLabel"),
                "^[A-Za-z0-9_-]{17}$") ||
               CemModuleIdentity.IsFingerprintToken(
                   Text(verifiedReply, "moduleLabel"))) ||
             Text(verifiedReply, "profileId").Length == 0))
            p2Reveal = false;
        string revealedP2ByteOrder = p2Reveal ?
            P2ByteOrder(verifiedReply, "p2Shuffle") : "";
        if (p2Reveal && revealedP2ByteOrder.Length == 0)
            p2Reveal = false;
        bool depthWireVerified = false;
        if (depthReveal) {
            uint partNumber, firmwareSession;
            string wirePin;
            depthWireVerified = UInt32.TryParse(Text(verifiedReply, "part"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out partNumber) &&
                UInt32.TryParse(Text(verifiedReply, "sessionId"),
                    NumberStyles.None, CultureInfo.InvariantCulture,
                    out firmwareSession) &&
                P1DepthConfirmation.VerifiedWirePin(verifiedReply,
                    firmwareSession, Text(verifiedReply, "moduleId"),
                    partNumber, out wirePin) && wirePin == pin;
        }
        if (!ValidPlatform(platform) ||
            !Regex.IsMatch(pin ?? "", pattern) ||
            verifiedReply == null || Text(verifiedReply, "error").Length > 0 ||
            (platform == "p2" && !p2Reveal) ||
            !(depthReveal ? depthWireVerified :
                Text(verifiedReply, "pin") == pin))
            throw new InvalidDataException("Only a complete verified ESP PIN reply can be stored.");
        string part = Text(verifiedReply, "part");
        string vin = Text(verifiedReply, "vin");
        if (platform == "p3" ? vin.Length != 17 :
            !Regex.IsMatch(part, "^[1-9][0-9]*$"))
            throw new InvalidDataException("Verified PIN reply lacks module identity.");
        uint directSession, directFingerprint;
        if (directP1Unlock &&
            (Text(verifiedReply, "verified") != "True" ||
             Text(verifiedReply, "hasPin") != "True" ||
             !UInt32.TryParse(Text(verifiedReply, "sessionId"),
                 NumberStyles.None, CultureInfo.InvariantCulture,
                 out directSession) || directSession == 0 ||
             !UInt32.TryParse(Text(verifiedReply, "profileFingerprint"),
                 NumberStyles.None, CultureInfo.InvariantCulture,
                 out directFingerprint) || directFingerprint == 0 ||
             !Regex.IsMatch(Text(verifiedReply, "moduleLabel"),
                 "^[A-Za-z0-9_-]{1,17}$") ||
             !Regex.IsMatch(Text(verifiedReply, "profileId"),
                 "^[A-Za-z0-9_-]{1,16}$")))
            throw new InvalidDataException(
                "P1 unlock reply lacks a firmware-confirmed module/session/profile tuple.");
        Dictionary<string, object> confirmed;
        string confirmedHostSession;
        lock (gate) {
            confirmed = latest;
            confirmedHostSession = session;
        }
        if (Text(confirmed, "platform") != platform ||
            Text(confirmed, platform == "p3" ? "vin" : "part") !=
                (platform == "p3" ? vin : part)) confirmed = null;
        if (depthReveal && (confirmed == null ||
            Text(confirmed, "moduleId") != Text(verifiedReply, "moduleId") ||
            Text(confirmed, "firmwareSessionId") !=
                Text(verifiedReply, "sessionId") ||
            Text(confirmed, "profileId") !=
                Text(verifiedReply, "profileId") ||
            Text(confirmed, "profileFingerprint") !=
                Text(verifiedReply, "profileFingerprint")))
            throw new InvalidDataException(
                "Verified P1 PIN belongs to another module session or profile.");
        if (p2Reveal && (confirmed == null ||
            Text(confirmed, "search") != "verified" ||
            Text(confirmed, "state") != "found" ||
            Text(confirmed, "checkpointPart") != part ||
            Text(confirmed, "moduleId") !=
                Text(verifiedReply, "moduleLabel") ||
            Text(confirmed, "checkpointModule") !=
                Text(verifiedReply, "moduleLabel") ||
            Text(confirmed, "firmwareSessionId") !=
                Text(verifiedReply, "sessionId") ||
            Text(confirmed, "checkpointSessionId") !=
                Text(verifiedReply, "sessionId") ||
            Text(confirmed, "profileId") !=
                Text(verifiedReply, "profileId") ||
            Text(confirmed, "profileFingerprint") !=
                Text(verifiedReply, "profileFingerprint") ||
            Text(confirmed, "byteOrder") != revealedP2ByteOrder ||
            Text(confirmed, "checkpointShuffleSource") !=
                Text(verifiedReply, "shuffleSource")))
            throw new InvalidDataException(
                "Verified P2 PIN belongs to another module session or profile.");
        var item = new PinRecord {
            Id = Guid.NewGuid().ToString("N"), Platform = platform,
            Part = platform == "p3" ? vin : part,
            Module = directP1Unlock ? Text(verifiedReply, "moduleLabel") :
                Text(verifiedReply, "moduleId").Length > 0 ?
                Text(verifiedReply, "moduleId") :
                Text(verifiedReply, "moduleLabel").Length > 0 ?
                    Text(verifiedReply, "moduleLabel") :
                    platform == "p1" ? "" : module ?? "",
            Session = confirmedHostSession,
            VerifiedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture),
            ConnectionMode = directP1Unlock ?
                Text(verifiedReply, "connMode") : Text(confirmed, "connMode"),
            Pacing = directP1Unlock ?
                Text(verifiedReply, "pacingActive") :
                Text(confirmed, "pacingActive").Length > 0 ?
                Text(confirmed, "pacingActive") :
                Text(confirmed, "p2Pacing").Length > 0 ?
                    Text(confirmed, "p2Pacing") : Text(confirmed, "mode"),
            ByteOrder = directP1Unlock ? Text(verifiedReply, "byteOrder") :
                platform == "p1" &&
                Text(confirmed, "verifiedByteOrder").Length > 0 ?
                    Text(confirmed, "verifiedByteOrder") :
                    Text(confirmed, "byteOrder"),
            FirmwareSessionId = platform == "p1" ?
                Text(verifiedReply, "sessionId") :
                Text(confirmed, "firmwareSessionId"),
            ProfileId = platform == "p1" ?
                Text(verifiedReply, "profileId") :
                Text(confirmed, "profileId"),
            ProfileFingerprint = platform == "p1" ?
                Text(verifiedReply, "profileFingerprint") :
                Text(confirmed, "profileFingerprint")
        };
        string pinFolder;
        string indexPath;
        if (platform == "p3") {
            // P3 keeps its existing VIN-scoped compatibility index.
            pinFolder = Path.Combine(root, "verified-pins");
            indexPath = Path.Combine(root, "verified-pins.jsonl");
        } else {
            string boundFolder;
            if (!TryBoundPinFolder(item, out boundFolder))
                throw new InvalidDataException(
                    "Verified P1/P2 PIN lacks a complete module/session/profile tuple.");
            pinFolder = Path.Combine(boundFolder, "verified-pins");
            indexPath = Path.Combine(boundFolder, "verified-pins.jsonl");
        }
        Directory.CreateDirectory(pinFolder);
        byte[] protectedPin = ProtectedData.Protect(Encoding.UTF8.GetBytes(pin),
            PinEntropy, DataProtectionScope.CurrentUser);
        string path = Path.Combine(pinFolder, item.Id + ".dat");
        string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try {
            File.WriteAllBytes(temp, protectedPin);
            File.Move(temp, path);
            var metadata = new Dictionary<string, object> {
                {"id", item.Id}, {"platform", item.Platform},
                {"part", item.Part}, {"module", item.Module},
                {"session", item.Session}, {"verifiedUtc", item.VerifiedUtc},
                {"connMode", item.ConnectionMode}, {"pacing", item.Pacing},
                {"byteOrder", item.ByteOrder},
                {"firmwareSessionId", item.FirmwareSessionId},
                {"profileId", item.ProfileId},
                {"profileFingerprint", item.ProfileFingerprint},
                {"partNonUnique", true}
            };
            lock (gate) Append(indexPath, metadata);
        } finally {
            if (File.Exists(temp)) File.Delete(temp);
        }
        return item;
    }

    private bool TryBoundPinFolder(PinRecord record, out string folder)
    {
        folder = null;
        uint fingerprint, firmwareSession;
        if (record == null ||
            (record.Platform != "p1" && record.Platform != "p2") ||
            !UInt32.TryParse(record.ProfileFingerprint, NumberStyles.None,
                CultureInfo.InvariantCulture, out fingerprint) ||
            fingerprint == 0 ||
            !UInt32.TryParse(record.FirmwareSessionId, NumberStyles.None,
                CultureInfo.InvariantCulture, out firmwareSession) ||
            firmwareSession == 0) return false;
        try {
            folder = ModuleSessionPaths.ForSession(dataRoot, record.Platform,
                record.Part, record.Module, record.ProfileId, fingerprint,
                firmwareSession.ToString(CultureInfo.InvariantCulture));
            return true;
        } catch (ArgumentException) { return false; }
    }

    private void ReadPinIndex(string index, string platform, string partOrVin,
        string moduleId, bool legacyGlobal, List<PinRecord> found)
    {
        if (!File.Exists(index)) return;
        string[] lines;
        try { lines = File.ReadAllLines(index); }
        catch (IOException) { return; }
        catch (UnauthorizedAccessException) { return; }
        foreach (string line in lines) {
            Dictionary<string, object> row;
            try { row = Json.Deserialize<Dictionary<string, object>>(line); }
            catch { continue; }
            if (Text(row, "platform") != platform ||
                Text(row, "part") != partOrVin ||
                (platform != "p3" && Text(row, "module") != moduleId))
                continue;
            var item = new PinRecord {
                Id = Text(row, "id"), Platform = platform, Part = partOrVin,
                Module = Text(row, "module"), Session = Text(row, "session"),
                VerifiedUtc = Text(row, "verifiedUtc"),
                ConnectionMode = Text(row, "connMode"),
                Pacing = Text(row, "pacing"), ByteOrder = Text(row, "byteOrder"),
                FirmwareSessionId = Text(row, "firmwareSessionId"),
                ProfileId = Text(row, "profileId"),
                ProfileFingerprint = Text(row, "profileFingerprint"),
                LegacyGlobal = legacyGlobal
            };
            if (!Regex.IsMatch(item.Id, "^[0-9a-f]{32}$")) continue;
            string pinFolder = Path.Combine(root, "verified-pins");
            if (platform != "p3") {
                string boundFolder;
                // Old global records are recall-only and must still contain a
                // complete tuple that matches this physical module label.
                if (!TryBoundPinFolder(item, out boundFolder)) continue;
                if (!legacyGlobal && !String.Equals(
                    Path.GetFullPath(boundFolder),
                    Path.GetFullPath(Path.GetDirectoryName(index)),
                    StringComparison.OrdinalIgnoreCase)) continue;
                if (!legacyGlobal)
                    pinFolder = Path.Combine(boundFolder, "verified-pins");
            }
            if (File.Exists(Path.Combine(pinFolder, item.Id + ".dat")))
                found.Add(item);
        }
    }

    internal IList<PinRecord> FindVerifiedPins(string platform, string partOrVin,
        string moduleId = null)
    {
        var found = new List<PinRecord>();
        if (!ValidPlatform(platform) || String.IsNullOrEmpty(partOrVin) ||
            (platform != "p3" &&
             !Regex.IsMatch(moduleId ?? "", "^[A-Za-z0-9_-]{1,17}$")))
            return found;
        if (platform != "p3") {
            string basePath = Path.Combine(root, "p");
            if (Directory.Exists(basePath)) {
                string[] indexes;
                try { indexes = Directory.GetFiles(basePath,
                    "verified-pins.jsonl", SearchOption.AllDirectories); }
                catch (IOException) { indexes = new string[0]; }
                catch (UnauthorizedAccessException) {
                    indexes = new string[0];
                }
                foreach (string index in indexes)
                    ReadPinIndex(index, platform, partOrVin, moduleId, false,
                        found);
            }
        }
        ReadPinIndex(Path.Combine(root, "verified-pins.jsonl"), platform,
            partOrVin, moduleId, true, found);
        found.Sort(delegate(PinRecord first, PinRecord second) {
            return String.Compare(second.VerifiedUtc, first.VerifiedUtc,
                StringComparison.Ordinal);
        });
        return found;
    }

    internal string RecallVerifiedPin(PinRecord selected, string platform,
        string livePartOrVin, string currentModuleId)
    {
        if (selected == null || !Regex.IsMatch(selected.Id ?? "", "^[0-9a-f]{32}$"))
            throw new ArgumentException("Select a verified PIN record.", "selected");
        if (selected.Platform != platform || selected.Part != livePartOrVin ||
            (platform != "p3" && selected.Module != currentModuleId))
            throw new InvalidDataException(
                "Saved PIN belongs to a different live module identity.");
        string pinFolder = Path.Combine(root, "verified-pins");
        if (selected.Platform != "p3") {
            string boundFolder;
            if (!TryBoundPinFolder(selected, out boundFolder))
                throw new InvalidDataException(
                    "Saved PIN lacks a complete module/session/profile tuple.");
            if (!selected.LegacyGlobal)
                pinFolder = Path.Combine(boundFolder, "verified-pins");
        }
        byte[] encrypted = File.ReadAllBytes(Path.Combine(pinFolder,
            selected.Id + ".dat"));
        string pin = Encoding.UTF8.GetString(ProtectedData.Unprotect(encrypted,
            PinEntropy, DataProtectionScope.CurrentUser));
        if (!Regex.IsMatch(pin, selected.Platform == "p3" ?
            "^[0-9]{10}$" : "^[0-9]{12}$"))
            throw new InvalidDataException("Saved verified PIN record is invalid.");
        return pin;
    }

    private Dictionary<string, object> SafeSnapshot(Dictionary<string, object> row,
        string platform)
    {
        var safe = new Dictionary<string, object> {
            {"timestampUtc", DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture)},
            {"session", session}, {"platform", platform},
            {"partNonUnique", true}
        };
        string[] keys = { "part", "vin", "moduleLabel", "moduleToken",
            "moduleId",
            "hardwareSerial", "serialCandidate", "serialSource",
            "identityFingerprint", "identityRepeatConfirmed",
            "identitySource", "identityConfidence",
            "liveIdentityConfirmed", "searchBoundToLive", "pinOrigin",
            "pinCurrentAuthorizationVerified",
            "checkpointModule", "checkpointPart", "checkpointGeneration",
            "checkpointResumable", "checkpointSessionId",
            "checkpointProfileId", "checkpointProfileFingerprint",
            "sessionId", "profileId", "profileFingerprint",
            "savedAttempts", "connMode", "checkpointConnMode",
            "rankProfile", "profileSchema",
            "p1DepthCapable", "prefixDepthRequested", "prefixDepthActive",
            "fallbackReason", "rankPosition", "rankCompletedCells",
            "suffixIndex", "suffixTotal", "suffixBudget",
            "searchState", "fault", "lockout", "canReleased",
            "exitTxFault", "pinVerified", "confirmationCount",
            "depthCheckpoint", "depthCheckpointResumable",
            "depthCheckpointGeneration", "depthCheckpointModule",
            "depthCheckpointPart", "depthCheckpointSessionId",
            "depthCheckpointProfileId",
            "depthCheckpointProfileFingerprint",
            "depthCheckpointPrefixDepthRequested",
            "depthCheckpointPacingRequested", "depthCheckpointNextSuffix",
            "savedAttemptsMinimum", "attemptsExact", "authorizationCalls",
            "pacingRequested", "pacingActive", "p2Pacing",
            "p3PacingRequested", "mode", "modeRequested", "shuffleSource",
            "checkpointShuffleSource",
            "byteOrder", "byteOrderSource", "rankTopProvisional",
            "state", "search", "phase", "position", "bruteIndex",
            "bruteTotal", "attempts", "totalElapsedSec", "result",
            "identified", "canReady", "error" };
        foreach (string key in keys) {
            string value = Text(row, key);
            if (value.Length > 0) safe[key] = value;
        }
        object shuffle;
        if (platform == "p2" && Text(row, "checkpoint") == "True" &&
            row.TryGetValue("checkpointShuffle", out shuffle) &&
            shuffle is System.Collections.IList)
            safe["byteOrder"] = P2ByteOrder(row, "checkpointShuffle");
        else if (row.TryGetValue("p1Shuffle", out shuffle) &&
            shuffle is System.Collections.IList)
            safe["byteOrder"] = Json.Serialize(shuffle);
        else if (row.TryGetValue("p2Shuffle", out shuffle) &&
            shuffle is System.Collections.IList)
            safe["byteOrder"] = Json.Serialize(shuffle);
        else if (row.TryGetValue("shuffle", out shuffle) &&
            shuffle is System.Collections.IList &&
            Text(row, "shuffleConfirmed") == "True")
            safe["byteOrder"] = Json.Serialize(shuffle);
        if (platform == "p1" &&
            (Text(row, "state") == "found" ||
             Text(row, "searchState") == "found")) {
            // The active order may already have returned to the next fresh
            // Start's default. Preserve the verified PIN's saved wire order
            // separately from that active selection.
            string verified = P2ByteOrder(row, "checkpointShuffle");
            if (verified.Length > 0)
                safe["verifiedByteOrder"] = verified;
        }
        return safe;
    }

    private static string P2ByteOrder(Dictionary<string, object> row,
        string key)
    {
        object raw;
        var items = row != null && row.TryGetValue(key, out raw) ?
            raw as System.Collections.IList : null;
        if (items == null || items.Count != 6) return "";
        var bytes = new int[6];
        int seen = 0;
        for (int i = 0; i < bytes.Length; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(items[i],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) || value > 5 ||
                (seen & (1 << value)) != 0) return "";
            bytes[i] = value;
            seen |= 1 << value;
        }
        return Json.Serialize(bytes);
    }

    // Archive only firmware-confirmed checkpoint metadata. The resume bytes
    // remain in the ESP FRAM; a host JSON snapshot is never presented as a
    // second, restorable checkpoint.
    private void ArchiveP1CheckpointManifest(Dictionary<string, object> status)
    {
        bool depth = Text(status, "depthCheckpointResumable") == "True";
        string prefix = depth ? "depthCheckpoint" : "checkpoint";
        if (Text(status, prefix + "Resumable") != "True") return;
        uint part, fingerprint, firmwareSession;
        if (!UInt32.TryParse(Text(status, prefix + "Part"),
                NumberStyles.None, CultureInfo.InvariantCulture, out part) ||
            part == 0 ||
            !UInt32.TryParse(Text(status, prefix + "ProfileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !UInt32.TryParse(Text(status, prefix + "SessionId"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out firmwareSession) || firmwareSession == 0) return;
        string module = Text(status, prefix + "Module");
        string profile = Text(status, prefix + "ProfileId");
        string folder;
        try {
            folder = ModuleSessionPaths.ForSession(dataRoot, "p1",
                part.ToString(CultureInfo.InvariantCulture), module, profile,
                fingerprint, firmwareSession.ToString(CultureInfo.InvariantCulture));
        } catch (ArgumentException) { return; }
        var manifest = new Dictionary<string, object> {
            {"timestampUtc", DateTime.UtcNow.ToString("o",
                CultureInfo.InvariantCulture)},
            {"platform", "p1"}, {"part", part}, {"moduleId", module},
            {"sessionId", firmwareSession}, {"profileId", profile},
            {"profileFingerprint", fingerprint},
            {"checkpointGeneration", Text(status, prefix + "Generation")},
            {"savedAttempts", Text(status, "savedAttempts")},
            {"phase", Text(status, "phase")},
            {"position", Text(status, "position")},
            {"suffixIndex", Text(status, "suffixIndex")},
            {"prefixDepthActive", Text(status, "prefixDepthActive")},
            {"prefixDepthRequested", Text(status,
                prefix + "PrefixDepthRequested")},
            {"pacingRequested", Text(status,
                prefix + "PacingRequested")},
            {"nextSuffix", Text(status, prefix + "NextSuffix")},
            {"firmwareStorage", "FRAM"},
            {"hostContainsResumeData", false}
        };
        object shuffle;
        if (status.TryGetValue(prefix + "Shuffle", out shuffle) &&
            shuffle is System.Collections.IList)
            manifest["checkpointShuffle"] = shuffle;
        Directory.CreateDirectory(folder);
        AtomicWrite(Path.Combine(folder, "checkpoint-manifest.json"),
            Json.Serialize(manifest) + Environment.NewLine);
    }

    private void ArchiveP2CheckpointManifest(
        Dictionary<string, object> status, string folder)
    {
        if (Text(status, "checkpoint") != "True" ||
            Text(status, "part") == "" || Text(status, "sessionId") == "" ||
            Text(status, "moduleId") == "" ||
            Text(status, "checkpointPart") != Text(status, "part") ||
            Text(status, "checkpointModule") != Text(status, "moduleId") ||
            Text(status, "checkpointSessionId") != Text(status, "sessionId"))
            return;
        // The manifest is informational: a complete or invalid checkpoint
        // may still be worth preserving, but must not appear resumable.
        bool checkpointResumable =
            Text(status, "checkpointResumable") == "True";
        var manifest = new Dictionary<string, object> {
            {"timestampUtc", DateTime.UtcNow.ToString("o",
                CultureInfo.InvariantCulture)},
            {"platform", "p2"},
            {"part", Text(status, "part")},
            {"moduleId", Text(status, "moduleId")},
            {"sessionId", Text(status, "sessionId")},
            {"profileId", Text(status, "profileId")},
            {"profileFingerprint", Text(status, "profileFingerprint")},
            {"rankProfile", Text(status, "rankProfile")},
            {"checkpointConnMode", Text(status, "checkpointConnMode")},
            {"checkpointGeneration", Text(status, "checkpointGeneration")},
            {"checkpointResumable", checkpointResumable},
            {"archiveOnly", !checkpointResumable},
            {"savedAttempts", Text(status, "savedAttempts")},
            {"phase", Text(status, "phase")},
            {"position", Text(status, "position")},
            {"bruteIndex", Text(status, "bruteIndex")},
            {"firmwareStorage", "FRAM"},
            {"hostContainsResumeData", false}
        };
        // The active p2Shuffle may differ from the saved checkpoint order.
        // Archive only the firmware's complete, validated checkpoint echo;
        // older status replies without it cannot supply trusted byte order.
        int[] checkpointShuffle;
        bool checkpointManual;
        if (global::P2ByteOrder.TryCheckpointEcho(status,
                out checkpointShuffle, out checkpointManual)) {
            manifest["checkpointShuffle"] = checkpointShuffle;
            manifest["checkpointShuffleSource"] = checkpointManual ?
                "manual" : "default";
        }
        Directory.CreateDirectory(folder);
        AtomicWrite(Path.Combine(folder, "checkpoint-manifest.json"),
            Json.Serialize(manifest) + Environment.NewLine);
    }

    private string ProfiledSessionFolder(string platform,
        Dictionary<string, object> status, string moduleId, string profileId,
        string fingerprint, string firmwareSessionId)
    {
        if (platform != "p1" && platform != "p2") return null;
        if (CemModuleIdentity.IsFingerprintToken(moduleId) &&
            CemModuleIdentity.FingerprintFromReply(status) != moduleId)
            return null;
        // Older P2 firmware has no session/profile echo. Keep its history
        // connection-scoped and visibly label it legacy; never synthesize a
        // profile or claim physical module isolation from a part alone.
        if (platform == "p2" &&
            (firmwareSessionId.Length == 0 || firmwareSessionId == "0" ||
             Text(status, "moduleId") != moduleId ||
             profileId.Length == 0)) return null;
        uint parsedFingerprint;
        if (!UInt32.TryParse(fingerprint, NumberStyles.None,
            CultureInfo.InvariantCulture, out parsedFingerprint) ||
            parsedFingerprint == 0) return null;
        try {
            // A known-PIN read may have no firmware search nonce. In that
            // case the connection-scoped host session is the archive key.
            string archiveSession = firmwareSessionId.Length > 0 &&
                firmwareSessionId != "0" ? firmwareSessionId : session;
            return ModuleSessionPaths.ForSession(dataRoot, platform,
                Text(status, "part"), moduleId, profileId,
                parsedFingerprint, archiveSession);
        } catch (ArgumentException) {
            return null;
        }
    }

    private static bool ValidPlatform(string platform)
    {
        return platform == "p1" || platform == "p2" || platform == "p3";
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }

    private static void Append(string path, Dictionary<string, object> row)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path));
        using (var file = new FileStream(path, FileMode.Append, FileAccess.Write,
            FileShare.Read))
        using (var writer = new StreamWriter(file, new UTF8Encoding(false))) {
            writer.WriteLine(Json.Serialize(row));
            writer.Flush();
            file.Flush(true);
        }
    }

    private static void AtomicWrite(string path, string content)
    {
        AtomicWriteBytes(path, new UTF8Encoding(false).GetBytes(content));
    }

    private static void AtomicWriteBytes(string path, byte[] content)
    {
        string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try {
            using (var file = new FileStream(temp, FileMode.CreateNew,
                FileAccess.Write, FileShare.None)) {
                file.Write(content, 0, content.Length);
                file.Flush(true);
            }
            if (File.Exists(path)) File.Replace(temp, path, null);
            else File.Move(temp, path);
        } finally {
            if (File.Exists(temp)) File.Delete(temp);
        }
    }
}

internal static class HistoryPinPicker
{
    internal static string Select(IWin32Window owner, ModuleHistory history,
        string platform, string livePartOrVin, string currentModuleId,
        Dictionary<string, object> freshIdentity = null)
    {
        if (platform != "p3") {
            string observed = CemModuleIdentity.FingerprintFromReply(freshIdentity);
            if (CemModuleIdentity.IsFingerprintToken(currentModuleId) &&
                observed != currentModuleId ||
                observed.Length > 0 && currentModuleId != observed)
                throw new InvalidDataException(
                    "The selected PIN record does not match the ESP's live observed fingerprint. Identify this CEM again.");
        }
        IList<ModuleHistory.PinRecord> records =
            history.FindVerifiedPins(platform, livePartOrVin, currentModuleId);
        if (records.Count == 0) {
            MessageBox.Show(owner, "No locally verified PIN records for this physical module label. Confirm the label and identify the live CEM.",
                "Recall PIN", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return null;
        }
        using (var dialog = new Form { Text = "Select a verified PIN record",
            Width = 760, Height = 310, StartPosition = FormStartPosition.CenterParent,
            FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false,
            MinimizeBox = false }) {
            var notice = new Label { Left = 14, Top = 12, Width = 715, Height = 42,
                Text = "Only records for this physical module label are shown. The live CEM must verify the selected PIN again." };
            var list = new ListBox { Left = 14, Top = 59, Width = 715, Height = 150 };
            foreach (ModuleHistory.PinRecord item in records) list.Items.Add(item);
            var use = new Button { Text = "Use selected PIN", Left = 480,
                Top = 220, Width = 130, DialogResult = DialogResult.OK };
            var cancel = new Button { Text = "Cancel", Left = 620,
                Top = 220, Width = 108, DialogResult = DialogResult.Cancel };
            dialog.Controls.AddRange(new Control[] { notice, list, use, cancel });
            dialog.AcceptButton = use;
            dialog.CancelButton = cancel;
            if (dialog.ShowDialog(owner) != DialogResult.OK ||
                list.SelectedItem == null) return null;
            if (platform != "p3" &&
                !CemModuleIdentity.IsFingerprintToken(currentModuleId) &&
                MessageBox.Show(owner,
                    "This older PIN record uses a manual module label. " +
                    "Part numbers and labels do not prove physical identity. " +
                    "Confirm this is the same CEM before loading its PIN. " +
                    "The ESP will verify the PIN on the live unit before use.",
                    "Confirm legacy module label", MessageBoxButtons.YesNo,
                    MessageBoxIcon.Warning) != DialogResult.Yes) return null;
            return history.RecallVerifiedPin(
                (ModuleHistory.PinRecord)list.SelectedItem, platform,
                livePartOrVin, currentModuleId);
        }
    }
}
