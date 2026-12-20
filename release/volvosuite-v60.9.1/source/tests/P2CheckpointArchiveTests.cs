using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;

internal static class P2CheckpointArchiveTests
{
    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static int checks;
    private static void Check(bool pass, string message)
    {
        checks++;
        if (!pass) throw new Exception(message);
    }

    private sealed class FakeEsp
    {
        internal byte[] Record;
        internal uint Part, Session = 7, Fingerprint = 1234;
        internal string Module = "P2-TESTUNIT000001";
        internal string Profile = "P2-COMBINED-S3";
        internal string ConnMode = "bench";
        internal byte[] Shuffle;
        internal bool ManualShuffle;
        internal ulong Generation = 11;
        internal uint Crc;
        internal bool AlterSecondPage;
        internal bool FailChunk, Acked, Begun, Committed, Cancelled;
        internal bool CommitWrongShuffle, CommitWrongMode;
        internal byte[] Imported;
        internal int NextOffset;

        internal FakeEsp(uint part = 1, bool oldV4 = false,
            byte[] shuffle = null, bool manualShuffle = false,
            bool oldV5 = false, string connMode = "bench",
            string profile = "P2-COMBINED-S3", bool rank = false)
        {
            Part = part;
            Profile = profile;
            ConnMode = connMode;
            Shuffle = shuffle ?? new byte[] {3, 1, 5, 0, 2, 4};
            ManualShuffle = manualShuffle;
            Record = new byte[oldV4 ? (rank ? 1512 : 612) :
                oldV5 ? (rank ? 1519 : 619) :
                (rank ? 1520 : 620)];
            Record[0] = 0xa5;
            Record[1] = (byte)'P'; Record[2] = (byte)'2';
            Record[3] = (byte)'J'; Record[4] = (byte)'R';
            Record[5] = (byte)(oldV4 ? 4 : oldV5 ? 5 : 6);
            Record[6] = (byte)(Record.Length - 20);
            Record[7] = (byte)((Record.Length - 20) >> 8);
            for (int i = 0; i < 8; i++)
                Record[8 + i] = (byte)(Generation >> (8 * i));
            for (int i = 20; i < Record.Length; i++)
                Record[i] = (byte)(i * 17 + 3);
            Put32(Record, 20, 0x50324832u);
            Put32(Record, 24, Fingerprint);
            Encoding.ASCII.GetBytes(Module).CopyTo(Record, 28);
            Record[45] = (byte)(rank ? 1 : 2); // Rank or BruteForce.
            Record[92] = 1; // elapsedKnown.
            Put32(Record, 93, Part);
            Put32(Record, 97, Session);
            Array.Clear(Record, 101, 17);
            Encoding.ASCII.GetBytes(Profile).CopyTo(Record, 101);
            Record[118] = 1; // releaseVerified.
            Record[119] = 0; // manualCemType.
            Record[124] = 3; // rankDepth.
            Record[126] = 2; // verifyOrigin BruteForce.
            if (!oldV4) {
                Buffer.BlockCopy(Shuffle, 0, Record, 612, 6);
                Record[618] = (byte)(ManualShuffle ? 1 : 0);
            }
            if (!oldV4 && !oldV5)
                Record[619] = (byte)(ConnMode == "bench" ? 1 :
                    ConnMode == "obd2" ? 2 : 0);
            Crc = Crc32(Record);
            for (int i = 0; i < 4; i++) Record[16 + i] = (byte)(Crc >> (8 * i));
        }

        private static void Put32(byte[] bytes, int at, uint value)
        {
            for (int i = 0; i < 4; i++)
                bytes[at + i] = (byte)(value >> (8 * i));
        }

        internal Dictionary<string, object> Send(string op, string command)
        {
            Dictionary<string, object> request =
                Json.Deserialize<Dictionary<string, object>>(command);
            Check(Convert.ToString(request["op"]) == op, "command op matches");
            if (op == "p2status") return new Dictionary<string, object> {
                {"op", op}, {"platform", "p2"}, {"connMode", ConnMode},
                {"error", ""}
            };
            if (op == "p2archivepage") {
                int page = Convert.ToInt32(request["page"]);
                int offset = page * 128;
                int size = Math.Min(128, Record.Length - offset);
                byte[] pageData = new byte[size];
                Buffer.BlockCopy(Record, offset, pageData, 0, size);
                if (AlterSecondPage && page == 1) pageData[0] ^= 1;
                return new Dictionary<string, object> {
                    {"op", op}, {"platform", "p2"}, {"part", Part},
                    {"moduleId", Module}, {"sessionId", Session},
                    {"profileId", Profile}, {"profileFingerprint", Fingerprint},
                    {"checkpointConnMode", Record[5] == 6 ? ConnMode : "unknown"},
                    {"generation", Generation}, {"totalBytes", Record.Length},
                    {"recordCrc", Crc}, {"page", page}, {"offset", offset},
                    {"resumable", true},
                    {"p2Shuffle", Shuffle.Select(b => (int)b).ToArray()},
                    {"shuffleSource", ManualShuffle ? "manual" : "default"},
                    {"pageBytes", size}, {"hex", BitConverter.ToString(pageData)
                        .Replace("-", "").ToLowerInvariant()}
                };
            }
            if (op == "p2archiveack") {
                Acked = Convert.ToUInt64(request["generation"]) == Generation &&
                    Convert.ToUInt32(request["recordCrc"]) == Crc;
                return new Dictionary<string, object> {
                    {"op", op}, {"acknowledged", Acked},
                    {"generation", Generation}, {"recordCrc", Crc}
                };
            }
            if (op == "p2archivebegin") {
                Begun = Convert.ToUInt32(request["part"]) == Part &&
                    Convert.ToString(request["module"]) == Module &&
                    Convert.ToUInt32(request["sessionId"]) == Session &&
                    Convert.ToString(request["profileId"]) == Profile &&
                    ((System.Collections.IList)request["p2Shuffle"]).Cast<object>()
                        .Select(v => Convert.ToByte(v))
                        .SequenceEqual(Shuffle) &&
                    Convert.ToBoolean(request["confirm"]);
                Imported = new byte[Record.Length];
                NextOffset = 0;
                return new Dictionary<string, object> { {"op", op},
                    {"ready", Begun} };
            }
            if (op == "p2archivechunk") {
                if (FailChunk) return new Dictionary<string, object> {
                    {"op", op}, {"error", "test_chunk_failure"} };
                int offset = Convert.ToInt32(request["offset"]);
                string hex = Convert.ToString(request["hex"]);
                Check(offset == NextOffset, "sequential restore offset");
                for (int i = 0; i < hex.Length / 2; i++)
                    Imported[offset + i] = Byte.Parse(hex.Substring(2 * i, 2),
                        NumberStyles.HexNumber, CultureInfo.InvariantCulture);
                NextOffset += hex.Length / 2;
                return new Dictionary<string, object> { {"op", op},
                    {"nextOffset", NextOffset} };
            }
            if (op == "p2archivecommit") {
                Committed = Begun && Record.SequenceEqual(Imported);
                return new Dictionary<string, object> { {"op", op},
                    {"checkpoint", Committed}, {"part", Part},
                    {"moduleId", Module}, {"sessionId", Session},
                    {"profileId", Profile},
                    {"profileFingerprint", Fingerprint},
                    {"checkpointConnMode", CommitWrongMode ? "obd2" : ConnMode},
                    {"checkpointShuffle", (CommitWrongShuffle ?
                        new byte[] {5, 2, 1, 4, 0, 3} : Shuffle)
                        .Select(b => (int)b).ToArray()},
                    {"checkpointShuffleSource", ManualShuffle ?
                        "manual" : "default"} };
            }
            if (op == "p2archivecancel") {
                Cancelled = true;
                return new Dictionary<string, object> { {"op", op},
                    {"cancelled", true} };
            }
            throw new InvalidOperationException(op);
        }
    }

    private static uint Crc32(byte[] bytes)
    {
        uint crc = 0xffffffffu;
        for (int i = 1; i < 16; i++) crc = CrcByte(crc, bytes[i]);
        for (int i = 20; i < bytes.Length; i++) crc = CrcByte(crc, bytes[i]);
        return ~crc;
    }

    private static uint CrcByte(uint crc, byte value)
    {
        crc ^= value;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xedb88320u : 0u);
        return crc;
    }

    private static Dictionary<string, object> LegacyStatus()
    {
        return new Dictionary<string, object> {
            {"op", "p2status"}, {"platform", "p2"},
            {"checkpoint", true}, {"checkpointResumable", false},
            {"storageReady", true}, {"autoResume", false},
            {"hasPin", false}, {"search", "idle"},
            {"state", "resume_required"}, {"canReady", false},
            {"rmtReady", false}, {"programmingMode", false},
            {"checkpointPart", 0}, {"checkpointSessionId", 0},
            {"checkpointModule", ""}, {"profileId", ""},
            {"profileFingerprint", 0}, {"savedAttempts", 13000},
            {"bruteIndex", 0}, {"phase", 1}, {"position", 0},
            {"round", 0}
        };
    }

    public static void Main()
    {
        var autoLabeled = new P2CheckpointArchive.Entry {
            RecordVersion = 6, ProfileId = "P2-COMBINED-S4",
            ConnMode = "bench", CheckpointResumable = true,
            ModuleId = ModuleSessionPaths.NewAutomaticP2ModuleToken()
        };
        Check(!autoLabeled.Resumable,
            "an archived automatic P2 session label cannot authorize Resume");
        var legacyBefore = LegacyStatus();
        var legacyAfter = LegacyStatus();
        var archiveMismatch = new Dictionary<string, object> {
            {"op", "p2archivepage"}, {"error", "p2_archive_mismatch"}
        };
        Check(P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            archiveMismatch, legacyAfter),
            "stable CRC-loaded legacy journal can offer explicit discard");
        var timeoutReply = new Dictionary<string, object> {
            {"op", "p2archivepage"}, {"error", "storage_unavailable"}
        };
        Check(!P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            timeoutReply, legacyAfter),
            "storage and transport errors never authorize discard");
        legacyAfter["savedAttempts"] = 13001;
        Check(!P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            archiveMismatch, legacyAfter),
            "checkpoint change during archive blocks discard");
        legacyAfter = LegacyStatus();
        legacyAfter["checkpointResumable"] = true;
        Check(!P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            archiveMismatch, legacyAfter),
            "resumable checkpoint cannot enter legacy discard flow");
        legacyAfter = LegacyStatus();
        legacyAfter["checkpointPart"] = 12345678;
        Check(!P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            archiveMismatch, legacyAfter),
            "module-bound checkpoint cannot enter legacy discard flow");
        legacyAfter = LegacyStatus();
        legacyAfter["hasPin"] = true;
        Check(!P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            archiveMismatch, legacyAfter),
            "verified PIN record cannot enter legacy discard flow");
        legacyAfter = LegacyStatus();
        legacyAfter["canReady"] = true;
        Check(!P2CheckpointArchive.CanOfferLegacyDiscard(legacyBefore,
            archiveMismatch, legacyAfter),
            "CAN must be released before offering irreversible discard");
        string dataRoot = Path.Combine(Path.GetTempPath(), "volvo-p2-archive-" +
            Guid.NewGuid().ToString("N"));
        try {
            var archive = new P2CheckpointArchive(dataRoot);
            var esp = new FakeEsp();
            P2CheckpointArchive.Entry entry = archive.Capture(esp.Send);
            Check(entry != null && esp.Acked && entry.Resumable,
                "complete record encrypted and acknowledged");
            Check(entry.LegacyPolicy && entry.ToString().Contains("legacy rank policy"),
                "schema-seven journal remains visible as a legacy resume");
            Check(File.Exists(entry.Path) &&
                !File.ReadAllBytes(entry.Path).SequenceEqual(esp.Record),
                "checkpoint bytes are not stored in plaintext");
            Check(archive.FindArchives(esp.Part).Count == 1 &&
                archive.FindArchives(esp.Part + 1).Count == 0,
                "archive picker filters live part but keeps a module token");
            Check(entry.RecordVersion == 6 && entry.ConnMode == "bench" &&
                entry.Shuffle.SequenceEqual(esp.Shuffle),
                "current archive binds connection mode and six-byte order");
            var result = archive.Restore(entry, esp.Send, true);
            Check(esp.Begun && esp.Committed &&
                Convert.ToBoolean(result["checkpoint"]),
                "complete checkpoint restored through ordered USB pages");
            esp.ConnMode = "obd2";
            esp.Begun = false;
            bool wrongLiveMode = false;
            try { archive.Restore(entry, esp.Send, true); }
            catch (InvalidOperationException) { wrongLiveMode = true; }
            Check(wrongLiveMode && !esp.Begun,
                "wrong live connection mode blocks restore before staged import");
            esp.ConnMode = "bench";
            esp.CommitWrongShuffle = true;
            bool wrongCommitOrder = false;
            try { archive.Restore(entry, esp.Send, true); }
            catch (InvalidDataException) { wrongCommitOrder = true; }
            Check(wrongCommitOrder && esp.Cancelled,
                "restore rejects a firmware commit with another byte order");
            esp.CommitWrongShuffle = false;
            esp.CommitWrongMode = true;
            bool wrongCommitMode = false;
            try { archive.Restore(entry, esp.Send, true); }
            catch (InvalidDataException) { wrongCommitMode = true; }
            Check(wrongCommitMode && esp.Cancelled,
                "restore rejects a firmware commit with another connection mode");
            esp.CommitWrongMode = false;
            esp.FailChunk = true;
            bool rejected = false;
            try { archive.Restore(entry, esp.Send, true); }
            catch (InvalidOperationException) { rejected = true; }
            Check(rejected && esp.Cancelled,
                "failed restore cancels staged ESP import without FRAM commit");
            esp.FailChunk = false;
            esp.AlterSecondPage = true;
            rejected = false;
            try { archive.Capture(esp.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected, "CRC rejects a changed export page");
            esp.AlterSecondPage = false;
            byte[] encrypted = File.ReadAllBytes(entry.Path);
            encrypted[encrypted.Length / 2] ^= 1;
            File.WriteAllBytes(entry.Path, encrypted);
            rejected = false;
            try { archive.Restore(entry, esp.Send, true); }
            catch (CryptographicException) { rejected = true; }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected, "tampered encrypted archive cannot restore");
            Check(!archive.FindArchives(esp.Part).Any(item =>
                item.Path == entry.Path),
                "tampered archive is absent from the Resume picker");
            foreach (uint part in new uint[] {23456789u, UInt32.MaxValue}) {
                var other = new FakeEsp(part);
                var saved = archive.Capture(other.Send);
                Check(saved.Part == part && saved.Resumable &&
                    archive.FindArchives(part).Count == 1,
                    "unlisted nonzero P2 parts have separate resumable archives");
            }
            var legacy = new FakeEsp(87654321u, true);
            var older = archive.Capture(legacy.Send);
            Check(older.RecordVersion == 4 && !older.Resumable &&
                older.Shuffle.SequenceEqual(legacy.Shuffle),
                "v4 archive retains historical order but cannot resume without mode binding");
            string legacyManifest = Path.Combine(
                Path.GetDirectoryName(older.Path),
                "p2-checkpoint-archive.json");
            var legacyRow = Json.Deserialize<Dictionary<string, object>>(
                File.ReadAllText(legacyManifest));
            legacyRow.Remove("p2Shuffle");
            legacyRow.Remove("shuffleSource");
            File.WriteAllText(legacyManifest, Json.Serialize(legacyRow));
            var oldListed = archive.FindArchives(legacy.Part).Single();
            Check(oldListed.Shuffle.SequenceEqual(legacy.Shuffle) &&
                !oldListed.Resumable,
                "older v4 archive recovers its protected order but stays archive-only");
            var oldV5 = new FakeEsp(87654320u, false,
                null, false, true);
            var oldV5Entry = archive.Capture(oldV5.Send);
            Check(oldV5Entry.RecordVersion == 5 && !oldV5Entry.Resumable &&
                oldV5Entry.ConnMode == "unknown",
                "v5 journal without mode binding is archive-only");
            var custom = new FakeEsp(22334455u, false,
                new byte[] {5, 2, 1, 4, 0, 3}, true);
            var customEntry = archive.Capture(custom.Send);
            Check(customEntry.ManualShuffle &&
                customEntry.Shuffle.SequenceEqual(custom.Shuffle) &&
                Convert.ToBoolean(archive.Restore(customEntry, custom.Send,
                    true)["checkpoint"]),
                "v6 manual byte order survives archive and restore");
            var obd2 = new FakeEsp(22334456u, false,
                null, false, false, "obd2", "P2-COMBINED-R3");
            var obd2Entry = archive.Capture(obd2.Send);
            Check(obd2Entry.Resumable && obd2Entry.ConnMode == "obd2" &&
                obd2Entry.ProfileId == "P2-COMBINED-R3" &&
                obd2Entry.LegacyPolicy &&
                Convert.ToBoolean(archive.Restore(obd2Entry, obd2.Send,
                    true)["checkpoint"]),
                "robust OBD2 journal restores only with its bound mode/profile");
            var freshStandard = new FakeEsp(22334458u, false,
                null, false, false, "bench", "P2-COMBINED-S4");
            var freshStandardEntry = archive.Capture(freshStandard.Send);
            Check(freshStandardEntry.Resumable &&
                !freshStandardEntry.LegacyPolicy &&
                Convert.ToBoolean(archive.Restore(freshStandardEntry,
                    freshStandard.Send, true)["checkpoint"]),
                "schema-eight standard journal archives and restores");
            var freshRobust = new FakeEsp(22334459u, false,
                null, false, false, "obd2", "P2-COMBINED-R4");
            var freshRobustEntry = archive.Capture(freshRobust.Send);
            Check(freshRobustEntry.Resumable &&
                !freshRobustEntry.LegacyPolicy &&
                Convert.ToBoolean(archive.Restore(freshRobustEntry,
                    freshRobust.Send, true)["checkpoint"]),
                "schema-eight robust OBD2 journal archives and restores");
            var rankRecord = new FakeEsp(22334457u, false,
                null, false, false, "bench", "P2-COMBINED-S3", true);
            var rankEntry = archive.Capture(rankRecord.Send);
            Check(rankEntry.TotalBytes == 1520 && rankEntry.Resumable &&
                Convert.ToBoolean(archive.Restore(rankEntry,
                    rankRecord.Send, true)["checkpoint"]),
                "full v6 rank journal archives and restores with its mode");
            custom.Begun = false;
            customEntry.SessionId++;
            rejected = false;
            try { archive.Restore(customEntry, custom.Send, true); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected && !custom.Begun,
                "wrong-session manifest cannot start a P2 restore");
            customEntry.SessionId--;
            var wrongPart = new FakeEsp(34567891u);
            wrongPart.Part = 34567892u; // Metadata changed; CRC bytes did not.
            rejected = false;
            try { archive.Capture(wrongPart.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected && !wrongPart.Acked,
                "host rejects a part mismatch before acknowledging export");
            var wrongModule = new FakeEsp(45678912u);
            wrongModule.Module = "P2-OTHERUNIT00001";
            rejected = false;
            try { archive.Capture(wrongModule.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected && !wrongModule.Acked,
                "same-part module-label mismatch cannot be archived");
            var wrongShuffle = new FakeEsp(56789123u);
            wrongShuffle.Shuffle = new byte[] {0, 1, 2, 3, 4, 5};
            rejected = false;
            try { archive.Capture(wrongShuffle.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected && !wrongShuffle.Acked,
                "v6 wire-order metadata must match the protected record");
            var wrongMode = new FakeEsp(56789124u);
            wrongMode.ConnMode = "obd2"; // Page metadata changed, record remains bench.
            rejected = false;
            try { archive.Capture(wrongMode.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected && !wrongMode.Acked,
                "v6 mode metadata must match the protected record");
            entry.ProfileId = "P2-WEIGHTED-S2";
            rejected = false;
            try { archive.Restore(entry, esp.Send, true); }
            catch (InvalidOperationException) { rejected = true; }
            Check(rejected, "old P2 ranking profile is archive-only");
            Console.WriteLine("Passed " + checks + " P2 archive checks");
        } finally {
            if (Directory.Exists(dataRoot)) Directory.Delete(dataRoot, true);
        }
    }
}
