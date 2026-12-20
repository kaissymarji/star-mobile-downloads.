using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;

internal static class P1CheckpointArchiveTests
{
    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static int checks;

    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    private static uint Crc(byte[] bytes, int start, int length)
    {
        uint crc = 0xffffffffu;
        for (int i = start; i < start + length; i++) {
            crc ^= bytes[i];
            for (int bit = 0; bit < 8; bit++)
                crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xedb88320u : 0u);
        }
        return ~crc;
    }

    private static void Put16(byte[] bytes, int at, ushort value)
    {
        bytes[at] = (byte)value;
        bytes[at + 1] = (byte)(value >> 8);
    }

    private static void Put32(byte[] bytes, int at, uint value)
    {
        for (int i = 0; i < 4; i++) bytes[at + i] = (byte)(value >> (8 * i));
    }

    private static uint UInt(Dictionary<string, object> row, string key)
    {
        return Convert.ToUInt32(row[key], CultureInfo.InvariantCulture);
    }

    private static ushort PinCrcByte(ushort crc, byte value)
    {
        crc ^= (ushort)(value << 6);
        for (int bit = 0; bit < 8; bit++)
            crc = (ushort)(((crc & 0x2000) != 0 ?
                (crc << 1) ^ 0x0805 : crc << 1) & 0x3fff);
        return crc;
    }

    private sealed class FakeEsp
    {
        internal readonly uint Part, Session = 7, Fingerprint;
        internal readonly string Module = "P1-UNIT-A";
        internal readonly byte[] Shuffle = { 2, 4, 5, 0, 3, 1 };
        internal string Profile;
        internal byte[] Record;
        internal uint RecordCrc;
        internal uint Generation = 11;
        internal bool Resumable = true;
        internal string ConnMode = "bench", LiveMode = "bench";
        internal bool IncludeMode = true, ChangeSecondMode;
        internal bool AlterSecondPage, FailChunk, WrongCommitShuffle,
            WrongCommitMode;
        internal bool Acked, Begun, Committed, Cancelled;
        internal byte[] Imported;
        internal int Next;

        internal FakeEsp(bool branch, bool beam, bool depthTwo,
            bool found = false, uint part = 1, bool tree = false,
            uint treeFingerprint = 640231589u)
        {
            Part = part;
            Fingerprint = tree ? treeFingerprint : 1234u;
            if (branch && beam) throw new ArgumentException("A branch cannot carry a beam.");
            if (tree && !beam) throw new ArgumentException("A tree needs a beam footer.");
            Profile = branch ? "P1-BRANCH-S1" : "P1-DEPTH-S2";
            int cells = branch ? 0 : 400;
            Record = new byte[92 + cells * 4 + (beam ? 64 : 0) +
                (found ? 7 : 0)];
            Resumable = !found;
            Record[0] = 0xa7;
            Record[1] = (byte)'P'; Record[2] = (byte)'1';
            Record[3] = (byte)'S'; Record[4] = (byte)'5';
            Record[5] = 1;
            Put32(Record, 6, Generation);
            Record[10] = (byte)(found ? 4 : branch ? 2 : 1);
            Record[11] = (byte)(branch ? 0x83 : 0); // Branch depth three.
            Record[12] = (byte)(branch ? 3 : beam ?
                (depthTwo ? 2 : 3) : 0);
            // A branch B2 value may naturally carry bit 6; it is not a beam
            // marker because the independent BranchModeBit is set.
            Record[13] = (byte)(branch ? 0x45 : beam ? 0x42 : 0);
            if (beam && !found) Record[10] = 2; // Checkpointed beam sweep.
            Put16(Record, 14, (ushort)cells);
            Put32(Record, 16, Session);
            Put32(Record, 20, Part);
            Put32(Record, 24, Fingerprint);
            Encoding.ASCII.GetBytes(Module).CopyTo(Record, 28);
            Encoding.ASCII.GetBytes(Profile).CopyTo(Record, 46);
            Buffer.BlockCopy(Shuffle, 0, Record, 63, Shuffle.Length);
            Record[69] = 0x12; Record[70] = 0x34;
            Put32(Record, 71, branch ? 98u : 1u);
            if (branch) {
                // Branch score_crc carries the origin profile fingerprint.
                Put32(Record, 75, 999u);
            } else {
                ushort tag = (ushort)(Session ^ 1u);
                for (int i = 0; i < cells; i++) {
                    Put16(Record, 92 + 4 * i, (ushort)(i * 3));
                    Put16(Record, 92 + 4 * i + 2, tag);
                }
                Put32(Record, 75, Crc(Record, 92, cells * 4));
            }
            Put32(Record, 87, Crc(Record, 1, 86));
            if (beam) {
                int at = 92 + cells * 4;
                Record[at] = 0xb6;
                Put32(Record, at + 1, tree ? 0x37423150u : 0x36423150u);
                Record[at + 5] = (byte)(tree ? 2 : 1);
                Put32(Record, at + 6, 3);
                Put32(Record, at + 10, Part);
                Put32(Record, at + 14, Session);
                Put32(Record, at + 18, Fingerprint);
                uint hash = 2166136261u;
                for (int i = 28; i < 69; i++)
                    hash = unchecked((hash ^ Record[i]) * 16777619u);
                Put32(Record, at + 22, hash == 0 ? 1u : hash);
                Record[at + 26] = (byte)(depthTwo ? 3 : 4);
                Record[at + 27] = 0;
                Record[at + 28] = tree ? (byte)0 : (byte)2;
                Record[at + 29] = 0;
                if (tree) {
                    Record[at + 30] = (byte)(depthTwo ? 1 : 3);
                    byte[] choices = {0x12, 0x34, 0x56, 0x11, 0x22,
                        0x33, 0x45, 0x46, 0x47};
                    Buffer.BlockCopy(choices, 0, Record, at + 31,
                        choices.Length);
                } else {
                    Record[at + 30] = 0x12;
                    Record[at + 31] = 0x34;
                    Record[at + 32] = (byte)(depthTwo ? 0 : 0x56);
                    Record[at + 35] = 0x12;
                    Record[at + 36] = 0x34;
                    Record[at + 37] = (byte)(depthTwo ? 0 : 0x57);
                }
                Put32(Record, at + 60, Crc(Record, at + 1, 59));
            }
            if (found) {
                int at = 92 + cells * 4 + (beam ? 64 : 0);
                ushort crc = 0x29a7;
                int[] numericStarts = {20, 16, 24};
                foreach (int start in numericStarts)
                    for (int i = 0; i < 4; i++)
                        crc = PinCrcByte(crc, Record[start + i]);
                for (int i = 28; i < 69; i++)
                    crc = PinCrcByte(crc, Record[i]);
                byte[] decimals = {12, 34, 56, 78, 90, 1};
                ulong packed = 0;
                for (int i = 0; i < decimals.Length; i++) {
                    packed |= (ulong)decimals[i] << (i * 7);
                    crc = PinCrcByte(crc, decimals[i]);
                }
                packed |= (ulong)crc << 42;
                for (int i = 0; i < 7; i++)
                    Record[at + i] = (byte)(packed >> (i * 8));
            }
            RecordCrc = Crc(Record, 0, Record.Length);
        }

        internal Dictionary<string, object> Send(string op, string command)
        {
            Dictionary<string, object> request =
                Json.Deserialize<Dictionary<string, object>>(command);
            Check(Convert.ToString(request["op"]) == op, "USB op matches");
            if (op == "p1deptharchivepage") {
                int page = Convert.ToInt32(request["page"]);
                int offset = page * 128;
                int count = Math.Min(128, Record.Length - offset);
                byte[] pageData = new byte[count];
                Buffer.BlockCopy(Record, offset, pageData, 0, count);
                if (AlterSecondPage && page == 1) pageData[0] ^= 1;
                var reply = new Dictionary<string, object> {
                    {"op", op}, {"platform", "p1"}, {"part", Part},
                    {"moduleId", Module}, {"sessionId", Session},
                    {"profileId", Profile}, {"profileFingerprint", Fingerprint},
                    {"shuffle", Shuffle.Select(b => (int)b).ToArray()},
                    {"generation", Generation}, {"totalBytes", Record.Length},
                    {"recordCrc", RecordCrc}, {"resumable", Resumable},
                    {"page", page}, {"offset", offset}, {"pageBytes", count},
                    {"hex", BitConverter.ToString(pageData).Replace("-", "").ToLowerInvariant()}
                };
                if (IncludeMode) reply["checkpointConnMode"] =
                    ChangeSecondMode && page == 1 ? "obd2" : ConnMode;
                return reply;
            }
            if (op == "p1status")
                return new Dictionary<string, object> {
                    {"op", op}, {"platform", "p1"}, {"connMode", LiveMode}
                };
            if (op == "p1deptharchiveack") {
                Acked = UInt(request, "generation") == Generation &&
                    UInt(request, "recordCrc") == RecordCrc;
                return new Dictionary<string, object> {
                    {"op", op}, {"acknowledged", Acked},
                    {"generation", Generation}, {"recordCrc", RecordCrc}
                };
            }
            if (op == "p1deptharchivebegin") {
                var received = request["shuffle"] as IList;
                Begun = UInt(request, "part") == Part &&
                    Convert.ToString(request["moduleId"]) == Module &&
                    UInt(request, "sessionId") == Session &&
                    Convert.ToString(request["profileId"]) == Profile &&
                    UInt(request, "profileFingerprint") == Fingerprint &&
                    received != null && received.Count == 6 &&
                    Enumerable.Range(0, 6).All(i => Convert.ToInt32(received[i]) == Shuffle[i]) &&
                    Convert.ToBoolean(request["confirm"]);
                Imported = new byte[Record.Length];
                Next = 0;
                return new Dictionary<string, object> { {"op", op}, {"ready", Begun} };
            }
            if (op == "p1deptharchivechunk") {
                if (FailChunk)
                    return new Dictionary<string, object> {
                        {"op", op}, {"error", "test_chunk_failure"} };
                int offset = Convert.ToInt32(request["offset"]);
                string hex = Convert.ToString(request["hex"]);
                Check(offset == Next, "ordered USB page import");
                for (int i = 0; i < hex.Length / 2; i++)
                    Imported[offset + i] = Byte.Parse(hex.Substring(i * 2, 2),
                        NumberStyles.HexNumber, CultureInfo.InvariantCulture);
                Next += hex.Length / 2;
                return new Dictionary<string, object> { {"op", op}, {"nextOffset", Next} };
            }
            if (op == "p1deptharchivecommit") {
                Committed = Begun && Record.SequenceEqual(Imported);
                byte[] confirmed = (byte[])Shuffle.Clone();
                if (WrongCommitShuffle) confirmed[0] ^= 1;
                var reply = new Dictionary<string, object> {
                    {"op", op}, {"checkpoint", Committed}, {"part", Part},
                    {"moduleId", Module}, {"sessionId", Session},
                    {"profileId", Profile}, {"profileFingerprint", Fingerprint},
                    {"shuffle", confirmed.Select(b => (int)b).ToArray()}
                };
                if (IncludeMode) reply["checkpointConnMode"] =
                    WrongCommitMode ? "obd2" : ConnMode;
                return reply;
            }
            if (op == "p1deptharchivecancel") {
                Cancelled = true;
                return new Dictionary<string, object> { {"op", op}, {"cancelled", true} };
            }
            throw new InvalidOperationException(op);
        }
    }

    private static void RunCase(string dataRoot, bool branch, bool beam,
        bool depthTwo, bool tree = false)
    {
        var archive = new P1CheckpointArchive(dataRoot);
        var esp = new FakeEsp(branch, beam, depthTwo, false, 1, tree);
        P1CheckpointArchive.Entry entry = archive.Capture(esp.Send);
        Check(entry != null && entry.Resumable && esp.Acked,
            "full P1S5 record is archived and acknowledged");
        if (tree)
            Check(entry.HasTreePlan && entry.TreeProfileVersion == 7,
                "current P1B7 fingerprint proves version-seven resume policy");
        Check(entry.TotalBytes == (branch ? 92 : beam ? 1756 : 1692) &&
            entry.HasBeamPlan == beam,
            "branch header and maximum rank log lengths are preserved");
        Check(File.Exists(entry.Path) &&
            !File.ReadAllBytes(entry.Path).SequenceEqual(esp.Record),
            "DPAPI ciphertext differs from P1 FRAM record");
        List<P1CheckpointArchive.Entry> saved = archive.FindArchives(esp.Part);
        Check(saved.Count >= 1 &&
            archive.FindArchives(esp.Part + 1).Count == 0,
            "archive list filters live part");
        P1CheckpointArchive.Entry fromDisk = saved.First(delegate(
            P1CheckpointArchive.Entry item) {
            return item.ProfileId == esp.Profile && item.SessionId == esp.Session;
        });
        Check(fromDisk.HasBeamPlan == beam &&
            fromDisk.TotalBytes == esp.Record.Length &&
            fromDisk.ConnMode == "bench",
            "manifest round-trip retains beam format, mode and full length");
        if (tree)
            Check(fromDisk.Resumable && fromDisk.TreeProfileVersion == 7,
                "version-seven tree remains resumable after disk discovery");
        var restored = archive.Restore(fromDisk, esp.Send, true);
        Check(esp.Begun && esp.Committed && Convert.ToBoolean(restored["checkpoint"]),
            "all P1 pages restored with exact identity confirmation");
        esp.LiveMode = "obd2";
        esp.Begun = false;
        bool rejected = false;
        try { archive.Restore(entry, esp.Send, true); }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected && !esp.Begun,
            "wrong P1 connection mode rejects import before staging");
        esp.LiveMode = "bench";
        esp.WrongCommitShuffle = true;
        rejected = false;
        try { archive.Restore(entry, esp.Send, true); }
        catch (InvalidDataException) { rejected = true; }
        Check(rejected && esp.Cancelled,
            "wrong firmware-confirmed shuffle fails restore");
        esp.WrongCommitShuffle = false;
        esp.WrongCommitMode = true;
        esp.Cancelled = false;
        rejected = false;
        try { archive.Restore(entry, esp.Send, true); }
        catch (InvalidDataException) { rejected = true; }
        Check(rejected && esp.Cancelled,
            "wrong firmware-confirmed mode fails restore");
        esp.WrongCommitMode = false;
        esp.Cancelled = false;
        esp.FailChunk = true;
        rejected = false;
        try { archive.Restore(entry, esp.Send, true); }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected && esp.Cancelled,
            "failed USB chunk cancels staged import");
        if (!branch) {
            esp.ChangeSecondMode = true;
            rejected = false;
            try { archive.Capture(esp.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected,
                "changed P1 checkpoint mode between pages is rejected");
            esp.ChangeSecondMode = false;
            esp.AlterSecondPage = true;
            rejected = false;
            try { archive.Capture(esp.Send); }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected, "changed P1 score page fails CRC before acknowledgement");
            if (beam) {
                esp.AlterSecondPage = false;
                int at = 92 + 400 * 4;
                byte[] original = (byte[])esp.Record.Clone();
                uint originalCrc = esp.RecordCrc;
                esp.Record[at + 30] ^= 1;
                esp.RecordCrc = Crc(esp.Record, 0, esp.Record.Length);
                rejected = false;
                try { archive.Capture(esp.Send); }
                catch (InvalidDataException) { rejected = true; }
                Check(rejected, "beam CRC catches tamper even with a new outer record CRC");
                esp.Record = (byte[])original.Clone();
                esp.RecordCrc = originalCrc;
                esp.Record[at + 10] ^= 1;
                Put32(esp.Record, at + 60,
                    Crc(esp.Record, at + 1, 59));
                esp.RecordCrc = Crc(esp.Record, 0, esp.Record.Length);
                rejected = false;
                try { archive.Capture(esp.Send); }
                catch (InvalidDataException) { rejected = true; }
                Check(rejected, "beam identity binding catches recomputed CRC tamper");
                if (tree) {
                    esp.Record = (byte[])original.Clone();
                    esp.Record[at + 28] = 3; // Invalid B1 cursor.
                    Put32(esp.Record, at + 60,
                        Crc(esp.Record, at + 1, 59));
                    esp.RecordCrc = Crc(esp.Record, 0,
                        esp.Record.Length);
                    rejected = false;
                    try { archive.Capture(esp.Send); }
                    catch (InvalidDataException) { rejected = true; }
                    Check(rejected,
                        "P1 tree rejects invalid cursor despite valid CRC");
                    esp.Record = (byte[])original.Clone();
                    esp.Record[at + 32] = esp.Record[at + 31];
                    Put32(esp.Record, at + 60,
                        Crc(esp.Record, at + 1, 59));
                    esp.RecordCrc = Crc(esp.Record, 0,
                        esp.Record.Length);
                    rejected = false;
                    try { archive.Capture(esp.Send); }
                    catch (InvalidDataException) { rejected = true; }
                    Check(rejected,
                        "P1 tree rejects duplicate prefix despite valid CRC");
                }
                esp.Record = original.Take(original.Length - 64).ToArray();
                esp.RecordCrc = Crc(esp.Record, 0, esp.Record.Length);
                rejected = false;
                try { archive.Capture(esp.Send); }
                catch (InvalidDataException) { rejected = true; }
                Check(rejected,
                    "marked beam checkpoint cannot export without its footer");
                esp.Record = original;
                esp.RecordCrc = originalCrc;
            }
        }
        byte[] ciphertext = File.ReadAllBytes(entry.Path);
        ciphertext[ciphertext.Length / 2] ^= 1;
        File.WriteAllBytes(entry.Path, ciphertext);
        rejected = false;
        try { archive.Restore(entry, esp.Send, true); }
        catch (CryptographicException) { rejected = true; }
        catch (InvalidDataException) { rejected = true; }
        Check(rejected, "tampered DPAPI archive cannot restore");
    }

    private static void RunLegacyModeCase(string dataRoot)
    {
        var archive = new P1CheckpointArchive(dataRoot);
        var esp = new FakeEsp(false, false, false);
        esp.IncludeMode = false;
        P1CheckpointArchive.Entry saved = archive.Capture(esp.Send);
        Check(saved != null && !saved.Resumable && esp.Acked,
            "older P1 archive without a mode remains archive-only");
        bool rejected = false;
        try { archive.Restore(saved, esp.Send, true); }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected && !esp.Begun,
            "mode-unbound P1 archive cannot stage a restore");
        esp.IncludeMode = true;
        esp.ConnMode = "unknown";
        saved = archive.Capture(esp.Send);
        Check(saved != null && !saved.Resumable,
            "unproven P1 checkpoint mode is preserved as archive-only");
    }

    private static void RunReadOnlyPolicyCase(string dataRoot)
    {
        var archive = new P1CheckpointArchive(dataRoot);
        var esp = new FakeEsp(false, false, false);
        // A previous v6 tree has a valid in-progress Rank phase and record,
        // but the revised v7 decision policy must not resume those cells.
        esp.Resumable = false;
        P1CheckpointArchive.Entry saved = archive.Capture(esp.Send);
        Check(saved != null && esp.Acked && !saved.Resumable &&
            saved.ToString().Contains("archive only"),
            "in-progress legacy-policy journal exports as archive-only");
        Check(archive.FindArchives(esp.Part).Any(item =>
            item.Path == saved.Path && !item.Resumable),
            "read-only legacy policy remains discoverable from disk");
        bool rejected = false;
        try { archive.Restore(saved, esp.Send, true); }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected && !esp.Begun,
            "read-only legacy policy cannot stage an import");
    }

    private static void RunPreviousTreeManifestCase(string dataRoot)
    {
        var archive = new P1CheckpointArchive(dataRoot);
        // These two fixed values come from the firmware profile constructor
        // with the same bench/Auto/depth-zero settings and shuffle below.
        var oldEsp = new FakeEsp(false, true, false, false, 1, true,
            608460552u); // v6 P1B7: old decision policy.
        P1CheckpointArchive.Entry old = archive.Capture(oldEsp.Send);
        Check(old != null && oldEsp.Acked && old.HasTreePlan &&
            old.TreeProfileVersion == 6 && !old.Resumable,
            "old P1B7 tree is exported but cannot resume under v7");
        string manifestPath = Path.Combine(Path.GetDirectoryName(old.Path),
            "p1-depth-checkpoint-archive.json");
        var manifest = Json.Deserialize<Dictionary<string, object>>(
            File.ReadAllText(manifestPath));
        manifest["checkpointResumable"] = true;
        manifest["resumableCurrentProfile"] = true;
        manifest["treeProfileVersion"] = 7;
        File.WriteAllText(manifestPath, Json.Serialize(manifest));
        P1CheckpointArchive.Entry rediscovered = archive.FindArchives(
            oldEsp.Part).First(item => item.Path == old.Path);
        Check(rediscovered.TreeProfileVersion == 6 &&
            !rediscovered.Resumable &&
            rediscovered.ToString().Contains("older or unproven rank policy"),
            "old false-resumable manifest cannot mislabel a v6 archive");
        bool rejected = false;
        try { archive.Restore(rediscovered, oldEsp.Send, true); }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected && !oldEsp.Begun,
            "v6 tree restore fails before FRAM staging");

        var unprovenEsp = new FakeEsp(false, true, false, false, 2,
            true, 1234u);
        P1CheckpointArchive.Entry unproven = archive.Capture(
            unprovenEsp.Send);
        Check(unproven.HasTreePlan && unproven.TreeProfileVersion == 0 &&
            !unproven.Resumable,
            "unknown P1B7 fingerprint fails closed without a v7 proof");
    }

    private static void RunFoundCase(string dataRoot, bool branch, bool beam,
        bool tree = false)
    {
        var archive = new P1CheckpointArchive(dataRoot);
        var esp = new FakeEsp(branch, beam, false, true, 1, tree);
        P1CheckpointArchive.Entry entry = archive.Capture(esp.Send);
        Check(entry.HasFoundPin && entry.HasBeamPlan == beam &&
            !entry.Resumable && esp.Acked,
            "verified Found PIN is protected in a terminal archive");
        Check(entry.TotalBytes == (branch ? 99 : beam ? 1763 : 1699),
            "Found PIN tail follows the base and optional beam footer");
        bool rejected = false;
        try { archive.Restore(entry, esp.Send, true); }
        catch (InvalidOperationException) { rejected = true; }
        Check(rejected && !esp.Begun,
            "terminal Found archive cannot resume as a new sweep");
        int at = esp.Record.Length - 7;
        byte[] original = (byte[])esp.Record.Clone();
        uint originalCrc = esp.RecordCrc;
        esp.Record[at] ^= 1;
        esp.RecordCrc = Crc(esp.Record, 0, esp.Record.Length);
        rejected = false;
        try { archive.Capture(esp.Send); }
        catch (InvalidDataException) { rejected = true; }
        Check(rejected,
            "PIN binding tag catches tamper even with a new outer CRC");
        esp.Record = original;
        esp.RecordCrc = originalCrc;
    }

    public static void Main()
    {
        string automaticToken = ModuleSessionPaths.NewAutomaticP1ModuleToken(1);
        var autoLabeled = new P1CheckpointArchive.Entry {
            RecordVersion = 1, ProfileId = "P1-DEPTH-S2",
            ConnMode = "bench", CheckpointResumable = true,
            ModuleId = automaticToken
        };
        Check(!autoLabeled.Resumable,
            "an archived automatic P1 session label cannot authorize Resume");
        Check(automaticToken.Length <= 17 &&
            automaticToken.StartsWith("P1-", StringComparison.Ordinal),
            "automatic P1 module token fits the firmware's 17-character limit");
        string root = Path.Combine(Path.GetTempPath(), "volvo-p1-archive-" +
            Guid.NewGuid().ToString("N"));
        try {
            RunCase(root, false, false, false);
            RunCase(root, false, true, false);
            RunCase(root, false, true, true);
            RunCase(root, false, true, false, true);
            RunCase(root, false, true, true, true);
            RunCase(root, true, false, false);
            RunFoundCase(root, false, false);
            RunFoundCase(root, false, true);
            RunFoundCase(root, false, true, true);
            RunFoundCase(root, true, false);
            RunLegacyModeCase(root);
            RunReadOnlyPolicyCase(Path.Combine(root, "read-only-policy"));
            RunPreviousTreeManifestCase(Path.Combine(root,
                "previous-tree-policy"));
            uint v8Fp = P1CheckpointArchive.TreeProfileFingerprint(
                8, 0, 3, "bench", new byte[] { 2, 4, 5, 0, 3, 1 });
            var v8Tree = new FakeEsp(false, true, false, false, 99u, true, v8Fp);
            v8Tree.Record[11] = (byte)(3 << 5); // requested_depth=0 (auto), pacing=3 (turbo) in bits 5..6.
            Put32(v8Tree.Record, 87, Crc(v8Tree.Record, 1, 86));
            int v8Slot = 92 + 400 * 4;
            uint v8Hash = 2166136261u;
            for (int i = 28; i < 69; i++)
                v8Hash = unchecked((v8Hash ^ v8Tree.Record[i]) * 16777619u);
            Put32(v8Tree.Record, v8Slot + 22, v8Hash == 0 ? 1u : v8Hash);
            v8Tree.Record[v8Slot + 48] = 3;
            v8Tree.Record[v8Slot + 49] = 0x12;
            v8Tree.Record[v8Slot + 50] = 0x34;
            v8Tree.Record[v8Slot + 51] = 0x56;
            Put32(v8Tree.Record, v8Slot + 60, Crc(v8Tree.Record, v8Slot + 1, 59));
            v8Tree.RecordCrc = Crc(v8Tree.Record, 0, v8Tree.Record.Length);
            var v8Saved = new P1CheckpointArchive(root).Capture(v8Tree.Send);
            Check(v8Saved != null && v8Saved.HasTreePlan &&
                v8Saved.TreeProfileVersion == 8 && v8Saved.Resumable,
                "version-eight progressive turbo P1B7 tree with sweep pre-order is resumable");
            var restoredV8 = new P1CheckpointArchive(root).Restore(v8Saved, v8Tree.Send, true);
            Check(v8Tree.Committed && Convert.ToBoolean(restoredV8["checkpoint"]),
                "restored version-eight tree preserves exact sweep pre-order bytes");
            uint v9Fp = P1CheckpointArchive.TreeProfileFingerprint(
                9, 0, 3, "bench", new byte[] { 2, 4, 5, 0, 3, 1 });
            Check(v9Fp != v8Fp,
                "v9 full tournament must not alias the v8 rank schedule");
            var v9Tree = new FakeEsp(false, true, false, false, 100u,
                true, v9Fp);
            v9Tree.Record[11] = (byte)(3 << 5);
            Put32(v9Tree.Record, 87, Crc(v9Tree.Record, 1, 86));
            int v9Slot = 92 + 400 * 4;
            uint v9Hash = 2166136261u;
            for (int i = 28; i < 69; i++)
                v9Hash = unchecked((v9Hash ^ v9Tree.Record[i]) * 16777619u);
            Put32(v9Tree.Record, v9Slot + 22, v9Hash == 0 ? 1u : v9Hash);
            v9Tree.RecordCrc = Crc(v9Tree.Record, 0, v9Tree.Record.Length);
            var v9Saved = new P1CheckpointArchive(root).Capture(v9Tree.Send);
            Check(v9Saved != null && v9Saved.HasTreePlan &&
                v9Saved.TreeProfileVersion == 9 && !v9Saved.Resumable,
                "v9 full tournament remains exportable but cannot resume under adaptive v10");
            var v9Rank = new FakeEsp(false, true, false, false, 102u,
                true, v9Fp);
            v9Rank.Record = v9Rank.Record.Take(92 + 400 * 4).ToArray();
            v9Rank.Record[10] = 1; // Rank before any tree footer exists.
            v9Rank.Record[11] = (byte)(3 << 5);
            v9Rank.Record[12] = 0;
            v9Rank.Record[13] = 0;
            Put32(v9Rank.Record, 87, Crc(v9Rank.Record, 1, 86));
            v9Rank.RecordCrc = Crc(v9Rank.Record, 0, v9Rank.Record.Length);
            var v9RankSaved = new P1CheckpointArchive(
                Path.Combine(root, "old-v9-rank")).Capture(v9Rank.Send);
            Check(v9RankSaved != null && !v9RankSaved.HasTreePlan &&
                v9RankSaved.TreeProfileVersion == 9 && !v9RankSaved.Resumable,
                "v9 rank checkpoint without a tree footer is archive-only");
            uint v10Fp = P1CheckpointArchive.TreeProfileFingerprint(
                10, 0, 3, "bench", new byte[] { 2, 4, 5, 0, 3, 1 });
            Check(v10Fp != v9Fp && v10Fp != v8Fp,
                "v10 adaptive profile must not alias earlier rank schedules");
            var v10Tree = new FakeEsp(false, true, false, false, 101u,
                true, v10Fp);
            v10Tree.Record[11] = (byte)(3 << 5);
            Put32(v10Tree.Record, 87, Crc(v10Tree.Record, 1, 86));
            int v10Slot = 92 + 400 * 4;
            uint v10Hash = 2166136261u;
            for (int i = 28; i < 69; i++)
                v10Hash = unchecked((v10Hash ^ v10Tree.Record[i]) * 16777619u);
            Put32(v10Tree.Record, v10Slot + 22,
                v10Hash == 0 ? 1u : v10Hash);
            v10Tree.RecordCrc = Crc(v10Tree.Record, 0, v10Tree.Record.Length);
            var v10Saved = new P1CheckpointArchive(
                Path.Combine(root, "adaptive-v10")).Capture(v10Tree.Send);
            Check(v10Saved != null && v10Saved.HasTreePlan &&
                v10Saved.TreeProfileVersion == 10 && v10Saved.Resumable,
                "v10 adaptive tree has a distinct resumable fingerprint");
            v8Tree.Record[v8Slot + 50] = 0x12; // Duplicate byte in b3_top.
            Put32(v8Tree.Record, v8Slot + 60, Crc(v8Tree.Record, v8Slot + 1, 59));
            v8Tree.RecordCrc = Crc(v8Tree.Record, 0, v8Tree.Record.Length);
            bool dupRejected = false;
            try { new P1CheckpointArchive(root).Capture(v8Tree.Send); }
            catch (InvalidDataException) { dupRejected = true; }
            Check(dupRejected, "duplicate byte in sweep pre-order list fails closed");
            var arbitrary = new FakeEsp(false, false, false,
                false, UInt32.MaxValue);
            var maximum = new P1CheckpointArchive(root).Capture(
                arbitrary.Send);
            Check(maximum.Part == UInt32.MaxValue && maximum.Resumable &&
                arbitrary.Acked,
                "any live nonzero P1 part can bind an encrypted archive");
            Console.WriteLine("Passed " + checks + " P1 archive checks");
        } finally {
            if (Directory.Exists(root)) Directory.Delete(root, true);
        }
    }
}
