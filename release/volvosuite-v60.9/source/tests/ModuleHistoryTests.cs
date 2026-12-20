using System;
using System.Collections.Generic;
using System.IO;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

internal static class ModuleHistoryTests
{
    private static int checks;
    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    public static void Main()
    {
        string root = Path.Combine(Path.GetTempPath(), "volvo-history-" +
            Guid.NewGuid().ToString("N"));
        try {
            string automaticA = ModuleSessionPaths.NewAutomaticP1ModuleToken(1);
            string automaticB = ModuleSessionPaths.NewAutomaticP1ModuleToken(
                UInt32.MaxValue);
            string automaticC = ModuleSessionPaths.NewAutomaticP1ModuleToken(
                1000001u);
            Check(automaticA.Length == 17 && automaticB.Length == 17 &&
                automaticC.Length == 17 && automaticA != automaticB &&
                automaticA.StartsWith("P1-0000001") &&
                automaticB.StartsWith("P1-1Z141Z3") &&
                automaticC.StartsWith("P1-000LFLT") &&
                Regex.IsMatch(automaticA, "^P1-[0-9A-Z]{14}$") &&
                Regex.IsMatch(automaticB, "^P1-[0-9A-Z]{14}$"),
                "full P1 part and session nonce fit distinct safe tokens");
            string p2TokenA = ModuleSessionPaths.NewAutomaticP2ModuleToken();
            string p2TokenB = ModuleSessionPaths.NewAutomaticP2ModuleToken();
            Check(p2TokenA.Length == 17 && p2TokenB.Length == 17 &&
                p2TokenA != p2TokenB &&
                Regex.IsMatch(p2TokenA, "^P2-[0-9A-F]{14}$") &&
                Regex.IsMatch(p2TokenB, "^P2-[0-9A-F]{14}$"),
                "P2 new-search tokens are fresh, valid, and independent of part");
            var history = new ModuleHistory(root);
            var status = new Dictionary<string, object> {
                {"op", "p1status"}, {"platform", "p1"},
                {"part", 23456789}, {"state", "searching"},
                {"connMode", "bench"}, {"pacingRequested", "auto"},
                {"pacingActive", "safe"},
                {"p1Shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
                {"rankTop", new object[] { 97, 64, 31, 22, 10 }},
                {"rankTopProvisional", true},
                {"liveHex", "123456789012"}, {"pin", "123456789012"},
                {"attempts", 77}, {"savedAttempts", 64},
                {"checkpointGeneration", 3}
            };
            history.Observe(status, "p1");
            string sessionDir = Path.Combine(root, "module-history", "unattributed",
                history.SessionId);
            string events = File.ReadAllText(Path.Combine(sessionDir, "events.jsonl"));
            string latest = File.ReadAllText(Path.Combine(sessionDir, "latest.json"));
            Check(events.Contains("23456789") && latest.Contains("23456789"),
                "per-session event and atomic snapshot written");
            Check(!events.Contains("123456789012") &&
                !latest.Contains("123456789012") &&
                !events.Contains("\"rankTop\":") &&
                !latest.Contains("\"rankTop\":"),
                "provisional and PIN bytes absent from plaintext history");
            Check(!File.Exists(Path.Combine(sessionDir, "latest-ranked.dpapi")) &&
                !latest.Contains("rankedSidecarProtected") &&
                latest.Contains("savedAttempts"),
                "unbound rank bytes are not persisted; nonsensitive progress remains");
            string snapshotPath = Path.Combine(sessionDir, "latest.json");
            history.Observe(status, "p1");
            Check(File.ReadAllText(snapshotPath) == latest,
                "unchanged status snapshot is throttled");
            var reply = new Dictionary<string, object> {
                {"op", "p1reveal"}, {"platform", "p1"},
                {"part", 23456789}, {"pin", "123456789012"},
                {"moduleLabel", "TEST-CEM-001"}, {"sessionId", 877u},
                {"profileId", "P1-S3-BENCH-V2"},
                {"profileFingerprint", 717u}
            };
            ModuleHistory.PinRecord record = history.SaveVerifiedPin("p1",
                "123456789012", reply, "TEST-CEM-001");
            Check(history.FindVerifiedPins("p1", "23456789",
                    "TEST-CEM-001").Count == 1 &&
                history.FindVerifiedPins("p1", "23456789", "OTHER-CEM").Count == 0 &&
                history.FindVerifiedPins("p1", "23456789").Count == 0,
                "verified PIN lookup requires this physical module label");
            Check(history.RecallVerifiedPin(record, "p1", "23456789",
                    "TEST-CEM-001") == "123456789012",
                "explicit selected record decrypts");
            bool wrongRecallModule = false;
            try { history.RecallVerifiedPin(record, "p1", "23456789",
                "OTHER-CEM"); }
            catch (InvalidDataException) { wrongRecallModule = true; }
            Check(wrongRecallModule,
                "direct PIN recall rejects a different physical module label");
            var directUnlock = new Dictionary<string, object> {
                {"op", "p1unlock"}, {"platform", "p1"},
                {"part", 23456789}, {"pin", "123456789012"},
                {"verified", true}, {"hasPin", true},
                {"moduleLabel", "FIRMWARE-MODULE"},
                {"sessionId", 891u}, {"profileId", "P1-KNOWNPIN-V1"},
                {"profileFingerprint", 718u}, {"error", ""}
            };
            ModuleHistory.PinRecord directRecord = history.SaveVerifiedPin(
                "p1", "123456789012", directUnlock, "STALE-UI-LABEL");
            Check(directRecord.Module == "FIRMWARE-MODULE" &&
                directRecord.FirmwareSessionId == "891" &&
                directRecord.ProfileId == "P1-KNOWNPIN-V1" &&
                directRecord.ProfileFingerprint == "718" &&
                directRecord.ByteOrder == "",
                "direct unlock PIN history uses firmware tuple, not stale UI status");
            directUnlock.Remove("sessionId");
            bool unboundUnlockRejected = false;
            try { history.SaveVerifiedPin("p1", "123456789012",
                directUnlock, "STALE-UI-LABEL"); }
            catch (InvalidDataException) { unboundUnlockRejected = true; }
            Check(unboundUnlockRejected,
                "direct unlock without confirmed session cannot be misattributed");
            string pinPath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "TEST-CEM-001", "P1-S3-BENCH-V2", 717u,
                "877");
            string index = File.ReadAllText(Path.Combine(pinPath,
                "verified-pins.jsonl"));
            Check(!index.Contains("123456789012") && index.Contains("partNonUnique"),
                "module/session/profile index contains metadata only");
            Check(!File.Exists(Path.Combine(root, "module-history",
                "verified-pins.jsonl")) &&
                File.Exists(Path.Combine(pinPath, "verified-pins", record.Id +
                    ".dat")),
                "new P1 PIN is never written to the global legacy store");
            string oldPinDir = Path.Combine(root, "module-history",
                "verified-pins");
            Directory.CreateDirectory(oldPinDir);
            string oldId = Guid.NewGuid().ToString("N");
            File.Copy(Path.Combine(pinPath, "verified-pins", record.Id + ".dat"),
                Path.Combine(oldPinDir, oldId + ".dat"));
            string oldIndex = Path.Combine(root, "module-history",
                "verified-pins.jsonl");
            var oldRow = new Dictionary<string, object> {
                {"id", oldId}, {"platform", "p1"}, {"part", "23456789"},
                {"module", "TEST-CEM-001"}, {"session", "old-host-session"},
                {"verifiedUtc", "2026-01-01T00:00:00Z"},
                {"firmwareSessionId", "877"},
                {"profileId", "P1-S3-BENCH-V2"},
                {"profileFingerprint", "717"}
            };
            var oldJson = new JavaScriptSerializer();
            File.WriteAllText(oldIndex, oldJson.Serialize(oldRow) +
                Environment.NewLine);
            ModuleHistory.PinRecord oldRecord = null;
            foreach (ModuleHistory.PinRecord candidate in
                history.FindVerifiedPins("p1", "23456789", "TEST-CEM-001"))
                if (candidate.Id == oldId) oldRecord = candidate;
            Check(oldRecord != null && oldRecord.LegacyGlobal &&
                history.RecallVerifiedPin(oldRecord, "p1", "23456789",
                    "TEST-CEM-001") == "123456789012" &&
                history.FindVerifiedPins("p1", "23456789", "OTHER-CEM").Count == 0,
                "complete old global record is recall-only for its matching module");
            oldRow["id"] = Guid.NewGuid().ToString("N");
            oldRow.Remove("profileFingerprint");
            File.AppendAllText(oldIndex, oldJson.Serialize(oldRow) +
                Environment.NewLine);
            Check(history.FindVerifiedPins("p1", "23456789",
                    "TEST-CEM-001").Count == 2,
                "unbound old global record is never offered for recall");
            bool rejected = false;
            try { history.SaveVerifiedPin("p1", "123456789012",
                new Dictionary<string, object> { {"part", 23456789} }, "BAD"); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected, "unverified or masked response cannot be stored");
            var parser = new JavaScriptSerializer();
            Check(parser.Deserialize<Dictionary<string, object>>(latest)
                .ContainsKey("byteOrder"), "confirmed byte order recorded");
            string firstSession = history.SessionId;
            status["part"] = 7654321;
            history.Observe(status, "p1");
            Check(history.SessionId != firstSession &&
                File.Exists(Path.Combine(root, "module-history", "unattributed",
                    firstSession, "events.jsonl")),
                "different live module identity opens a separate append-only history");
            status["part"] = 23456789;
            status["moduleLabel"] = "UNIT-A";
            status["sessionId"] = 12345;
            status["profileId"] = "P1-S3-BENCH-V2";
            status["profileFingerprint"] = 987654321u;
            history.Observe(status, "p1");
            string profilePath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "UNIT-A", "P1-S3-BENCH-V2", 987654321u,
                "12345");
            Check(File.Exists(Path.Combine(profilePath, "latest.json")),
                "P1 snapshot keyed by physical token, profile and firmware session");
            string profiledSnapshot = File.ReadAllText(Path.Combine(profilePath,
                "latest.json"));
            Check(profiledSnapshot.Contains("\"profileId\":\"P1-S3-BENCH-V2\"") &&
                profiledSnapshot.Contains("\"firmwareSessionId\":\"12345\"") &&
                profiledSnapshot.Contains("rankedSidecarProtected") &&
                File.Exists(Path.Combine(profilePath, "latest-ranked.dpapi")),
                "rank bytes persist only with a module, profile and firmware session");
            var unboundApply = new Dictionary<string, object> {
                {"op", "p1connection"}, {"platform", "p1"},
                {"part", 23456789}, {"moduleId", "UNIT-A"}, {"error", ""}
            };
            history.Event("p1", "connection_applied", unboundApply);
            string unboundApplyPath = Path.Combine(root, "module-history",
                "unattributed", history.SessionId, "events.jsonl");
            Check(File.ReadAllText(unboundApplyPath).Contains(
                    "connection_applied") &&
                !File.ReadAllText(Path.Combine(profilePath,
                    "events.jsonl")).Contains("connection_applied"),
                "apply reply without complete tuple cannot inherit prior module log path");
            var boundApply = new Dictionary<string, object>(unboundApply) {
                {"sessionId", 12345u}, {"profileId", "P1-S3-BENCH-V2"},
                {"profileFingerprint", 987654321u}
            };
            history.Event("p1", "byte_order_applied", boundApply);
            Check(File.ReadAllText(Path.Combine(profilePath,
                    "events.jsonl")).Contains("byte_order_applied"),
                "complete apply reply is logged under its own confirmed tuple");
            status["checkpointResumable"] = true;
            status["checkpointPart"] = 23456789;
            status["checkpointModule"] = "UNIT-A";
            status["checkpointSessionId"] = 12345;
            status["checkpointProfileId"] = "P1-S3-BENCH-V2";
            status["checkpointProfileFingerprint"] = 987654321u;
            status["checkpointShuffle"] = new object[] { 2, 4, 5, 0, 3, 1 };
            history.Observe(status, "p1");
            string manifest = File.ReadAllText(Path.Combine(profilePath,
                "checkpoint-manifest.json"));
            Check(manifest.Contains("\"firmwareStorage\":\"FRAM\"") &&
                manifest.Contains("\"hostContainsResumeData\":false") &&
                manifest.Contains("\"moduleId\":\"UNIT-A\""),
                "checkpoint manifest is keyed by module/profile/session without claiming a host-restorable image");
            status["depthCheckpoint"] = true;
            status["depthCheckpointResumable"] = true;
            status["depthCheckpointGeneration"] = 7;
            status["depthCheckpointPart"] = 23456789;
            status["depthCheckpointModule"] = "UNIT-DEPTH";
            status["depthCheckpointSessionId"] = 2323u;
            status["depthCheckpointProfileId"] = "P1-DEPTH-V1";
            status["depthCheckpointProfileFingerprint"] = 123456u;
            status["depthCheckpointPrefixDepthRequested"] = "2";
            status["depthCheckpointPacingRequested"] = "fast";
            status["depthCheckpointShuffle"] =
                new object[] { 0, 1, 2, 3, 4, 5 };
            status["depthCheckpointNextSuffix"] = 123u;
            history.Observe(status, "p1");
            string depthPath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "UNIT-DEPTH", "P1-DEPTH-V1", 123456u,
                "2323");
            string depthManifest = File.ReadAllText(Path.Combine(depthPath,
                "checkpoint-manifest.json"));
            Check(depthManifest.Contains("\"nextSuffix\":\"123\"") &&
                depthManifest.Contains("\"prefixDepthRequested\":\"2\"") &&
                depthManifest.Contains("\"hostContainsResumeData\":false"),
                "additive depth checkpoint metadata archives separately from legacy journal");
            var rankPage = new Dictionary<string, object> {
                {"op", "p1depthrankpage"}, {"platform", "p1"},
                {"part", 23456789}, {"moduleId", "UNIT-A"},
                {"sessionId", 12345}, {"profileId", "P1-S3-BENCH-V2"},
                {"profileFingerprint", 987654321u},
                {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
                {"position", 0}, {"checkpointGeneration", 1},
                {"page", 0}, {"available", true},
                {"rows", new object[] {
                    RankRow(0), RankRow(1), RankRow(2), RankRow(3), RankRow(4) }}
            };
            string rankedPath = history.ArchiveP1RankPage(rankPage);
            Check(rankedPath.StartsWith(profilePath,
                    StringComparison.OrdinalIgnoreCase) &&
                !File.ReadAllText(rankedPath).Contains("blockScoresUs"),
                "firmware rank page is encrypted and keyed to exact session");
            rankPage["sessionId"] = 12346;
            Check(history.ArchiveP1RankPage(rankPage) != rankedPath &&
                File.Exists(rankedPath),
                "a second session cannot overwrite the first rank evidence");
            var originalOrder = rankPage["shuffle"];
            rankPage["shuffle"] = new object[] { 0, 0, 2, 3, 4, 5 };
            bool invalidRankOrderRejected = false;
            try { history.ArchiveP1RankPage(rankPage); }
            catch (InvalidDataException) { invalidRankOrderRejected = true; }
            Check(invalidRankOrderRejected,
                "rank archive rejects an invalid firmware byte order");
            rankPage["shuffle"] = originalOrder;
            string profileHostSession = history.SessionId;
            status["sessionId"] = 12346;
            history.Observe(status, "p1");
            string nextPath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "UNIT-A", "P1-S3-BENCH-V2", 987654321u,
                "12346");
            Check(history.SessionId != profileHostSession &&
                File.Exists(Path.Combine(profilePath, "events.jsonl")) &&
                File.Exists(Path.Combine(nextPath, "events.jsonl")),
                "new firmware session cannot overwrite previous P1 history");
            status["profileFingerprint"] = 987654322u;
            history.Observe(status, "p1");
            string changedProfilePath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "UNIT-A", "P1-S3-BENCH-V2", 987654322u,
                "12346");
            Check(File.Exists(Path.Combine(changedProfilePath, "latest.json")) &&
                File.Exists(Path.Combine(nextPath, "latest.json")),
                "changed profile fingerprint opens a distinct host history");
            string dumpPath = history.NewDumpPath("p1", 23456789, "eeprom");
            Check(Path.GetDirectoryName(dumpPath) == history.DumpFolder &&
                !dumpPath.StartsWith(changedProfilePath,
                    StringComparison.OrdinalIgnoreCase),
                "dump destination does not borrow a prior status identity");
            var freshIdentify = new Dictionary<string, object> {
                {"op", "p1identify"}, {"platform", "p1"},
                {"part", 23456789}, {"identified", true}, {"error", ""}
            };
            var dumpResult = new P1UsbDumpResult {
                Part = 23456789, Kind = "eeprom", BinaryPath = dumpPath,
                Sha256 = new String('a', 64), ModuleLabel = "UNIT-B",
                ProfileId = "P1-MEMORY-V1", ProfileFingerprint = "715",
                ReadSessionId = "5678", SecondReadSessionId = "5679",
                PinSource = "saved", CredentialModuleLabel = "UNIT-A",
                ModuleLabelSource = "host_supplied_token"
            };
            history.RecordVerifiedDump("p1", freshIdentify, dumpResult);
            string readPath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "UNIT-B", "P1-MEMORY-V1", 715u, "5678");
            string verifiedEvent = File.ReadAllText(Path.Combine(
                readPath, "events.jsonl"));
            Check(verifiedEvent.Contains("verified_dump") &&
                verifiedEvent.Contains("confirmed_read_tuple") &&
                verifiedEvent.Contains("UNIT-B") &&
                verifiedEvent.Contains("\"credentialModuleLabel\":\"UNIT-A\"") &&
                verifiedEvent.Contains("\"moduleLabel\":\"UNIT-B\"") &&
                verifiedEvent.Contains("5679") &&
                !File.ReadAllText(Path.Combine(changedProfilePath,
                    "events.jsonl")).Contains("verified_dump"),
                "two confirmed read manifests bind history despite stale same-part status");
            dumpResult.ModuleLabel = "";
            dumpResult.ProfileId = "";
            dumpResult.ProfileFingerprint = "";
            dumpResult.ReadSessionId = "0";
            dumpResult.SecondReadSessionId = "0";
            history.RecordVerifiedDump("p1", freshIdentify, dumpResult);
            string unattributed = File.ReadAllText(Path.Combine(root,
                "module-history", "unattributed", history.SessionId,
                "events.jsonl"));
            Check(unattributed.Contains("unattributed") &&
                unattributed.Contains("\"moduleLabel\":\"\"") &&
                unattributed.Contains("\"profileId\":\"\"") &&
                !unattributed.Contains("UNIT-A") &&
                !unattributed.Contains("UNIT-B"),
                "known-PIN read without firmware tuple never borrows a label");
            bool wrongDumpPartRejected = false;
            freshIdentify["part"] = 7654321;
            try { history.RecordVerifiedDump("p1", freshIdentify, dumpResult); }
            catch (InvalidDataException) { wrongDumpPartRejected = true; }
            Check(wrongDumpPartRejected,
                "dump history requires matching fresh live electronic part");
            freshIdentify["part"] = 23456789;
            status["sessionId"] = 0;
            status["moduleLabel"] = "UNIT-B";
            history.Observe(status, "p1");
            string directReadPath = ModuleSessionPaths.ForSession(root, "p1",
                "23456789", "UNIT-B", "P1-S3-BENCH-V2", 987654322u,
                history.SessionId);
            Check(File.Exists(Path.Combine(directReadPath, "latest.json")),
                "known-PIN direct read can use a host session without search nonce");
            var depthStatus = new Dictionary<string, object> {
                {"op", "p1depthstatus"}, {"platform", "p1"},
                {"part", 7654321}, {"moduleId", "KNOWN-A"},
                {"sessionId", 2244}, {"profileId", "P1-DEPTH-V1"},
                {"profileFingerprint", 718u},
                {"prefixDepthRequested", "auto"},
                {"prefixDepthActive", 3}, {"searchState", "found"},
                {"shuffle", new object[] { 0, 1, 2, 3, 4, 5 }},
                {"checkpointShuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
                {"shuffleConfirmed", true}
            };
            history.Observe(depthStatus, "p1");
            var depthReveal = new Dictionary<string, object> {
                {"op", "p1depthreveal"}, {"platform", "p1"},
                {"part", 7654321}, {"moduleId", "KNOWN-A"},
                {"sessionId", 2244}, {"profileId", "P1-DEPTH-V1"},
                {"profileFingerprint", 718u},
                {"verified", true}, {"confirmationCount", 2},
                {"pinEncoding", "wire"}, {"wirePin", "112233445566"},
                {"logicalPin", "033039155401"}, {"error", ""}
            };
            ModuleHistory.PinRecord depthRecord = history.SaveVerifiedPin(
                "p1", "112233445566", depthReveal, "KNOWN-A");
            Check(depthRecord.Module == "KNOWN-A" &&
                depthRecord.FirmwareSessionId == "2244" &&
                depthRecord.ByteOrder == "[2,4,5,0,3,1]" &&
                history.RecallVerifiedPin(depthRecord, "p1", "7654321",
                    "KNOWN-A") == "112233445566",
                "confirmed depth PIN retains its saved order when active order differs");
            depthReveal["sessionId"] = 2245;
            bool wrongSessionRejected = false;
            try { history.SaveVerifiedPin("p1", "112233445566",
                depthReveal, "KNOWN-A"); }
            catch (InvalidDataException) { wrongSessionRejected = true; }
            Check(wrongSessionRejected,
                "depth PIN from another firmware session cannot enter history");
            var p2Status = new Dictionary<string, object> {
                {"op", "p2status"}, {"platform", "p2"},
                {"part", 34567890}, {"moduleId", "P2-TESTUNIT000001"},
                {"moduleLabel", "DISPLAY-OTHER"},
                {"sessionId", 441u}, {"profileId", "P2-RANK-V2"},
                {"profileFingerprint", 981u},
                {"state", "found"}, {"search", "verified"},
                {"p2Shuffle", new object[] {5, 2, 1, 4, 0, 3}},
                {"checkpointShuffle", new object[] {3, 1, 5, 0, 2, 4}},
                {"shuffleSource", "default"},
                {"checkpointShuffleSource", "manual"},
                {"checkpoint", true}, {"checkpointResumable", true},
                {"checkpointGeneration", 9u},
                {"checkpointPart", 34567890},
                {"checkpointModule", "P2-TESTUNIT000001"},
                {"checkpointSessionId", 441u},
                {"phase", 2}, {"position", 1}, {"bruteIndex", 123u},
                {"savedAttempts", 456u}
            };
            history.Observe(p2Status, "p2");
            string p2Path = ModuleSessionPaths.ForSession(root, "p2",
                "34567890", "P2-TESTUNIT000001", "P2-RANK-V2", 981u, "441");
            string p2Latest = File.ReadAllText(Path.Combine(p2Path, "latest.json"));
            var p2Snapshot = parser.Deserialize<Dictionary<string, object>>(p2Latest);
            Check(Convert.ToString(p2Snapshot["historyKeyScope"]) ==
                    "module_profile_session" &&
                Convert.ToString(p2Snapshot["firmwareSessionId"]) == "441" &&
                Convert.ToString(p2Snapshot["moduleId"]) == "P2-TESTUNIT000001",
                "P2 snapshot uses confirmed firmware module, profile and session");
            string p2Manifest = File.ReadAllText(Path.Combine(p2Path,
                "checkpoint-manifest.json"));
            var p2Checkpoint =
                parser.Deserialize<Dictionary<string, object>>(p2Manifest);
            Check(Convert.ToString(p2Checkpoint["hostContainsResumeData"]) ==
                    "False" &&
                Convert.ToString(p2Checkpoint["checkpointResumable"]) ==
                    "True" &&
                Convert.ToString(p2Checkpoint["archiveOnly"]) == "False" &&
                Convert.ToString(p2Checkpoint["sessionId"]) == "441" &&
                Convert.ToString(p2Checkpoint["moduleId"]) == "P2-TESTUNIT000001",
                "P2 checkpoint metadata is archived under its exact profile path");
            Check(parser.Serialize(p2Checkpoint["checkpointShuffle"]) ==
                    "[3,1,5,0,2,4]" &&
                Convert.ToString(p2Checkpoint["checkpointShuffleSource"]) ==
                    "manual",
                "P2 manifest records the saved checkpoint order and source, not the active order");
            p2Status["checkpointResumable"] = false;
            p2Status["fault"] = "checkpoint_profile_mismatch";
            history.Observe(p2Status, "p2");
            p2Checkpoint = parser.Deserialize<Dictionary<string, object>>(
                File.ReadAllText(Path.Combine(p2Path,
                    "checkpoint-manifest.json")));
            Check(Convert.ToString(p2Checkpoint["checkpointResumable"]) ==
                    "False" &&
                Convert.ToString(p2Checkpoint["archiveOnly"]) == "True",
                "invalid P2 profile is archived without implying resume eligibility");
            p2Status.Remove("fault");
            p2Status["phase"] = 4;
            history.Observe(p2Status, "p2");
            p2Checkpoint = parser.Deserialize<Dictionary<string, object>>(
                File.ReadAllText(Path.Combine(p2Path,
                    "checkpoint-manifest.json")));
            Check(Convert.ToString(p2Checkpoint["phase"]) == "4" &&
                Convert.ToString(p2Checkpoint["archiveOnly"]) == "True",
                "completed P2 checkpoints retain an archive-only manifest");
            p2Status["phase"] = 2;
            p2Status["checkpointResumable"] = true;
            history.Observe(p2Status, "p2");
            p2Status["checkpointShuffle"] = new object[] {3, 1, 5, 0, 2, 2};
            history.Observe(p2Status, "p2");
            p2Checkpoint = parser.Deserialize<Dictionary<string, object>>(
                File.ReadAllText(Path.Combine(p2Path,
                    "checkpoint-manifest.json")));
            Check(!p2Checkpoint.ContainsKey("checkpointShuffle") &&
                !p2Checkpoint.ContainsKey("checkpointShuffleSource"),
                "P2 manifest excludes an invalid saved permutation and source");
            p2Status.Remove("checkpointShuffle");
            p2Status["shuffle"] = new object[] {5, 2, 1, 4, 0, 3};
            history.Observe(p2Status, "p2");
            p2Checkpoint = parser.Deserialize<Dictionary<string, object>>(
                File.ReadAllText(Path.Combine(p2Path,
                    "checkpoint-manifest.json")));
            Check(!p2Checkpoint.ContainsKey("checkpointShuffle") &&
                !p2Checkpoint.ContainsKey("checkpointShuffleSource"),
                "legacy shuffle field cannot masquerade as checkpoint order");
            p2Status.Remove("shuffle");
            p2Status["checkpointShuffle"] = new object[] {3, 1, 5, 0, 2, 4};
            history.Observe(p2Status, "p2");
            var p2Reveal = new Dictionary<string, object> {
                {"op", "p2reveal"}, {"platform", "p2"},
                {"identityBound", true}, {"verified", true},
                {"part", 34567890}, {"moduleLabel", "P2-TESTUNIT000001"},
                {"sessionId", 441u}, {"profileId", "P2-RANK-V2"},
                {"profileFingerprint", 981u},
                {"p2Shuffle", new object[] {3, 1, 5, 0, 2, 4}},
                {"shuffleSource", "manual"},
                {"pin", "123456789012"}
            };
            var p2Pin = history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001");
            Check(history.FindVerifiedPins("p2", "34567890",
                    "P2-TESTUNIT000001").Count == 1 &&
                history.RecallVerifiedPin(p2Pin, "p2", "34567890",
                    "P2-TESTUNIT000001") == "123456789012" &&
                p2Pin.ByteOrder == "[3,1,5,0,2,4]",
                "P2 accepted PIN uses the verified checkpoint order, not idle default");
            Check(File.Exists(Path.Combine(p2Path, "verified-pins.jsonl")) &&
                File.Exists(Path.Combine(p2Path, "verified-pins",
                    p2Pin.Id + ".dat")) &&
                !File.ReadAllText(oldIndex).Contains("34567890"),
                "new P2 PIN uses its module/session/profile store, not legacy global index");
            p2Reveal["p2Shuffle"] = new object[] {5, 2, 1, 4, 0, 3};
            bool wrongP2Shuffle = false;
            try { history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001"); }
            catch (InvalidDataException) { wrongP2Shuffle = true; }
            Check(wrongP2Shuffle,
                "P2 reveal with a different checkpoint byte order is rejected");
            p2Reveal["p2Shuffle"] = new object[] {3, 1, 5, 0, 2, 4};
            p2Reveal["shuffleSource"] = "default";
            bool wrongP2ShuffleSource = false;
            try { history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001"); }
            catch (InvalidDataException) { wrongP2ShuffleSource = true; }
            Check(wrongP2ShuffleSource,
                "P2 reveal with a different checkpoint shuffle source is rejected");
            p2Reveal["shuffleSource"] = "manual";
            p2Reveal["sessionId"] = 442u;
            bool wrongP2Session = false;
            try { history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001"); }
            catch (InvalidDataException) { wrongP2Session = true; }
            Check(wrongP2Session,
                "same-part P2 PIN from another session is rejected");
            p2Reveal["sessionId"] = 441u;
            p2Reveal["moduleLabel"] = "P2-OTHERUNIT00001";
            bool wrongP2Module = false;
            try { history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001"); }
            catch (InvalidDataException) { wrongP2Module = true; }
            Check(wrongP2Module,
                "same-part P2 PIN from another physical label is rejected");
            p2Reveal["moduleLabel"] = "P2-TESTUNIT000001";
            p2Reveal["identityBound"] = false;
            bool unboundP2 = false;
            try { history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001"); }
            catch (InvalidDataException) { unboundP2 = true; }
            Check(unboundP2,
                "legacy unbound P2 reveal cannot enter verified history");
            p2Reveal["identityBound"] = true;
            p2Reveal["profileFingerprint"] = 0u;
            bool missingP2Profile = false;
            try { history.SaveVerifiedPin("p2", "123456789012",
                p2Reveal, "P2-TESTUNIT000001"); }
            catch (InvalidDataException) { missingP2Profile = true; }
            Check(missingP2Profile,
                "P2 reveal without a nonzero profile fingerprint is rejected");
            p2Status["sessionId"] = 442u;
            history.Observe(p2Status, "p2");
            string p2NextPath = ModuleSessionPaths.ForSession(root, "p2",
                "34567890", "P2-TESTUNIT000001", "P2-RANK-V2", 981u, "442");
            Check(File.Exists(Path.Combine(p2NextPath, "latest.json")) &&
                File.Exists(Path.Combine(p2Path, "latest.json")),
                "different P2 firmware sessions cannot overwrite each other");
            Check(!File.Exists(Path.Combine(p2NextPath,
                    "checkpoint-manifest.json")),
                "a stale checkpoint is never indexed under a new session");
            p2Status["profileFingerprint"] = 982u;
            history.Observe(p2Status, "p2");
            string p2ProfilePath = ModuleSessionPaths.ForSession(root, "p2",
                "34567890", "P2-TESTUNIT000001", "P2-RANK-V2", 982u, "442");
            Check(File.Exists(Path.Combine(p2ProfilePath, "latest.json")) &&
                File.Exists(Path.Combine(p2NextPath, "latest.json")),
                "changed P2 profile fingerprint opens a distinct history path");
            p2Status["part"] = 34567891;
            history.Observe(p2Status, "p2");
            string p2SwappedPath = ModuleSessionPaths.ForSession(root, "p2",
                "34567891", "P2-TESTUNIT000001", "P2-RANK-V2", 982u, "442");
            Check(File.Exists(Path.Combine(p2SwappedPath, "latest.json")) &&
                !File.Exists(Path.Combine(p2SwappedPath,
                    "checkpoint-manifest.json")),
                "a stale checkpoint is never indexed under a new live part");
            p2Status.Remove("sessionId");
            p2Status.Remove("profileId");
            p2Status.Remove("profileFingerprint");
            history.Observe(p2Status, "p2");
            string legacyP2 = Path.Combine(root, "module-history",
                "unattributed", history.SessionId, "latest.json");
            var p2LegacySnapshot = parser.Deserialize<Dictionary<string, object>>(
                File.ReadAllText(legacyP2));
            Check(Convert.ToString(p2LegacySnapshot["historyKeyScope"]) ==
                "unattributed_connection",
                "older P2 responses are labeled connection-scoped, not profile-isolated");
            const string vin = "YV1TEST0000000001";
            var p3Status = new Dictionary<string, object> {
                {"op", "status"}, {"platform", "p3"},
                {"vin", vin}, {"state", "idle"}
            };
            history.Observe(p3Status, "p3");
            string p3SessionPath = Path.Combine(root, "module-history",
                "sessions", history.SessionId, "latest.json");
            Check(File.Exists(p3SessionPath),
                "P3 connection history keeps its existing session folder");
            var p3Reveal = new Dictionary<string, object> {
                {"op", "reveal"}, {"platform", "p3"},
                {"vin", vin}, {"pin", "0123456789"}, {"error", ""}
            };
            ModuleHistory.PinRecord p3Pin = history.SaveVerifiedPin("p3",
                "0123456789", p3Reveal, "P3-BENCH");
            Check(File.Exists(Path.Combine(root, "module-history",
                    "verified-pins", p3Pin.Id + ".dat")) &&
                history.FindVerifiedPins("p3", vin).Count == 1 &&
                history.RecallVerifiedPin(p3Pin, "p3", vin, null) ==
                    "0123456789",
                "P3 verified PIN compatibility store and recall remain available");
        } finally {
            if (Directory.Exists(root)) Directory.Delete(root, true);
        }
        Console.WriteLine("Module history checks passed: " + checks);
    }

    private static Dictionary<string, object> RankRow(int candidate)
    {
        return new Dictionary<string, object> {
            {"candidate", candidate},
            {"blockScoresUs", new object[] { 0.1, 0.2, 0.3, 0.4 }},
            {"complete", true}
        };
    }
}
