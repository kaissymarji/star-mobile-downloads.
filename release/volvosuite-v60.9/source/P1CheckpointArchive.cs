using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;

// A complete P1 FRAM record can be recalled after a different module uses the
// one physical P1 journal. The record is encrypted for this Windows user; the
// ESP still checks its CRC, profile and fresh live part before accepting it.
internal sealed class P1CheckpointArchive
{
    internal sealed class Entry
    {
        internal uint Part, SessionId, ProfileFingerprint, RecordCrc;
        internal ulong Generation;
        internal string ModuleId, ProfileId, Path, Sha256, SavedUtc,
            ConnMode;
        internal int TotalBytes, RecordVersion;
        internal byte[] Shuffle;
        internal bool CheckpointResumable;
        internal bool HasBeamPlan;
        internal bool HasFoundPin;
        // The P1B7 footer is shared across ranking schedules. A proven
        // fingerprint identifies the schedule; v9's full tournament is
        // exportable but cannot resume under v10's adaptive ranking worker.
        internal bool HasTreePlan;
        internal int TreeProfileVersion;
        internal bool Resumable { get { return RecordVersion == 1 &&
            (ProfileId == "P1-DEPTH-S2" || ProfileId == "P1-BRANCH-S1") &&
            (ConnMode == "bench" || ConnMode == "obd2") &&
            CheckpointResumable &&
            !CemModuleIdentity.IsGeneratedFallback(ModuleId) &&
            TreeProfileVersion != 6 && TreeProfileVersion != 9 &&
            (!HasTreePlan || TreeProfileVersion == 7 ||
             TreeProfileVersion == 8 || TreeProfileVersion == 10); } }
        public override string ToString()
        {
            return "P1 " + Part.ToString(CultureInfo.InvariantCulture) +
                "  " + ModuleId + "  " + ProfileId + "  session " +
                SessionId.ToString(CultureInfo.InvariantCulture) +
                (ConnMode == null ? "" : "  " + ConnMode) +
                (Resumable ? "" : "  · archive only") +
                ((TreeProfileVersion == 6 || TreeProfileVersion == 9 ||
                  (HasTreePlan && TreeProfileVersion != 7 &&
                   TreeProfileVersion != 8 && TreeProfileVersion != 10)) ?
                    "  · older or unproven rank policy" : "") +
                (HasBeamPlan ? "  · automatic Top-3" : "") +
                (HasFoundPin ? "  · verified PIN archived" : "");
        }
    }

    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static readonly byte[] Entropy = Encoding.UTF8.GetBytes(
        "VolvoSuite P1 depth full checkpoint archive v1");
    private readonly string root;

    internal P1CheckpointArchive(string dataRoot)
    {
        if (String.IsNullOrWhiteSpace(dataRoot))
            throw new ArgumentException("Data root is required.", "dataRoot");
        root = dataRoot;
    }

    internal Entry Capture(Func<string, string, Dictionary<string, object>> send)
    {
        if (send == null) throw new ArgumentNullException("send");
        Dictionary<string, object> first = send("p1deptharchivepage",
            "{\"op\":\"p1deptharchivepage\",\"page\":0}");
        if (Text(first, "error") == "no_checkpoint") return null;
        CheckReply(first, "p1deptharchivepage");
        Entry entry = ParsePageIdentity(first);
        byte[] record = new byte[entry.TotalBytes];
        int pages = (entry.TotalBytes + 127) / 128;
        for (int page = 0; page < pages; page++) {
            Dictionary<string, object> reply = page == 0 ? first :
                send("p1deptharchivepage", "{\"op\":\"p1deptharchivepage\",\"page\":" +
                    page.ToString(CultureInfo.InvariantCulture) + "}");
            CheckReply(reply, "p1deptharchivepage");
            Entry seen = ParsePageIdentity(reply);
            if (!SameIdentity(entry, seen) ||
                Number(reply, "page") != (uint)page ||
                Number(reply, "offset") != (uint)(page * 128))
                throw new InvalidDataException(
                    "P1 depth checkpoint changed during export; stop and retry.");
            byte[] bytes = FromHex(Text(reply, "hex"));
            int offset = page * 128;
            if (bytes.Length != Math.Min(128, record.Length - offset) ||
                Number(reply, "pageBytes") != (uint)bytes.Length)
                throw new InvalidDataException("Incomplete P1 depth checkpoint page.");
            Buffer.BlockCopy(bytes, 0, record, offset, bytes.Length);
        }
        entry.HasBeamPlan = RecordHasBeamPlan(record);
        entry.HasFoundPin = RecordHasFoundPin(record);
        ValidateRecord(record, entry);
        ClassifyTreeProfile(record, entry);
        // The mode comes from the ESP's fingerprint-validated checkpoint,
        // never from the current UI selection or an unbound part number.
        entry.RecordVersion = record[5];
        entry.Sha256 = Sha256(record);
        entry.SavedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
        string folder = ModuleSessionPaths.ForSession(root, "p1",
            entry.Part.ToString(CultureInfo.InvariantCulture), entry.ModuleId,
            entry.ProfileId, entry.ProfileFingerprint,
            entry.SessionId.ToString(CultureInfo.InvariantCulture));
        Directory.CreateDirectory(folder);
        entry.Path = Path.Combine(folder, "p1-depth-checkpoint.dpapi");
        byte[] encrypted = ProtectedData.Protect(record, Entropy,
            DataProtectionScope.CurrentUser);
        AtomicWrite(entry.Path, encrypted);
        AtomicWrite(Path.Combine(folder, "p1-depth-checkpoint-archive.json"),
            Encoding.UTF8.GetBytes(Json.Serialize(Manifest(entry)) + "\n"));
        Dictionary<string, object> ack = send("p1deptharchiveack",
            "{\"op\":\"p1deptharchiveack\",\"generation\":" +
            entry.Generation.ToString(CultureInfo.InvariantCulture) +
            ",\"recordCrc\":" +
            entry.RecordCrc.ToString(CultureInfo.InvariantCulture) + "}");
        CheckReply(ack, "p1deptharchiveack");
        if (Text(ack, "acknowledged") != "True" ||
            Number(ack, "recordCrc") != entry.RecordCrc ||
            ULong(ack, "generation") != entry.Generation)
            throw new InvalidDataException("ESP did not acknowledge the saved P1 depth archive.");
        return entry;
    }

    internal List<Entry> FindArchives(uint livePart)
    {
        return FindArchives(livePart, "");
    }

    internal List<Entry> FindArchives(uint livePart, string liveFingerprint)
    {
        var found = new List<Entry>();
        if (livePart == 0) return found;
        string basePath = Path.Combine(root, "module-history", "p");
        if (!Directory.Exists(basePath)) return found;
        foreach (string path in Directory.GetFiles(basePath,
            "p1-depth-checkpoint-archive.json", SearchOption.AllDirectories)) {
            try {
                var row = Json.Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(path, Encoding.UTF8));
                Entry entry = ParseManifest(row);
                entry.Path = Path.Combine(Path.GetDirectoryName(path),
                    "p1-depth-checkpoint.dpapi");
                if (entry.Part != livePart || !File.Exists(entry.Path) ||
                    (CemModuleIdentity.HasReservedIdentityPrefix(entry.ModuleId) &&
                     entry.ModuleId != liveFingerprint))
                    continue;
                // Old manifests trusted a boolean from the firmware that
                // wrote them. Re-check the encrypted bytes before the picker
                // offers Resume; v6 and v7 use the same visible profile ID.
                byte[] record = ProtectedData.Unprotect(
                    File.ReadAllBytes(entry.Path), Entropy,
                    DataProtectionScope.CurrentUser);
                if (Sha256(record) != entry.Sha256) continue;
                ValidateRecord(record, entry);
                ClassifyTreeProfile(record, entry);
                found.Add(entry);
            } catch (Exception) {
                // A damaged archive must not prevent intact modules loading.
            }
        }
        return found.OrderByDescending(e => e.SavedUtc,
            StringComparer.Ordinal).ToList();
    }

    internal Dictionary<string, object> Restore(Entry entry,
        Func<string, string, Dictionary<string, object>> send,
        bool discardCurrent)
    {
        if (entry == null || send == null)
            throw new ArgumentNullException(entry == null ? "entry" : "send");
        byte[] record = ProtectedData.Unprotect(File.ReadAllBytes(entry.Path),
            Entropy, DataProtectionScope.CurrentUser);
        if (Sha256(record) != entry.Sha256)
            throw new InvalidDataException("P1 depth archive hash does not match its manifest.");
        ValidateRecord(record, entry);
        ClassifyTreeProfile(record, entry);
        if (!entry.Resumable)
            throw new InvalidOperationException(
                "This complete checkpoint or incompatible P1 profile is preserved as an archive but cannot resume under the current ranking engine.");
        Dictionary<string, object> live = send("p1status",
            "{\"op\":\"p1status\"}");
        CheckReply(live, "p1status");
        if (Text(live, "platform") != "p1" ||
            Text(live, "connMode") != entry.ConnMode)
            throw new InvalidOperationException(
                "Select the saved P1 " + entry.ConnMode +
                " connection mode before restoring this checkpoint.");
        if (CemModuleIdentity.HasReservedIdentityPrefix(entry.ModuleId)) {
            Dictionary<string, object> identity = send("p1identify",
                "{\"op\":\"p1identify\"}");
            CheckReply(identity, "p1identify");
            if (Number(identity, "part") != entry.Part)
                throw new InvalidOperationException(
                    "The live P1 part differs from this saved checkpoint.");
            CemModuleIdentity.RequireMatch(identity, entry.ModuleId);
        }
        var begin = new Dictionary<string, object> {
            {"op", "p1deptharchivebegin"}, {"part", entry.Part},
            {"moduleId", entry.ModuleId}, {"sessionId", entry.SessionId},
            {"profileId", entry.ProfileId},
            {"profileFingerprint", entry.ProfileFingerprint},
            {"shuffle", entry.Shuffle.Select(b => (int)b).ToArray()},
            {"totalBytes", entry.TotalBytes}, {"recordCrc", entry.RecordCrc},
            {"confirm", true}, {"discardArchive", discardCurrent}
        };
        try {
        CheckReply(send("p1deptharchivebegin", Json.Serialize(begin)), "p1deptharchivebegin");
        for (int offset = 0; offset < record.Length; offset += 128) {
            int size = Math.Min(128, record.Length - offset);
            var chunk = new Dictionary<string, object> {
                {"op", "p1deptharchivechunk"}, {"offset", offset},
                {"hex", ToHex(record, offset, size)}
            };
            Dictionary<string, object> reply = send("p1deptharchivechunk",
                Json.Serialize(chunk));
            CheckReply(reply, "p1deptharchivechunk");
            if (Number(reply, "nextOffset") != (uint)(offset + size))
                throw new InvalidDataException("ESP did not accept the complete P1 page.");
        }
        Dictionary<string, object> committed = send("p1deptharchivecommit",
            "{\"op\":\"p1deptharchivecommit\"}");
        CheckReply(committed, "p1deptharchivecommit");
        if (Text(committed, "checkpoint") != "True" ||
            Number(committed, "part") != entry.Part ||
            Number(committed, "sessionId") != entry.SessionId ||
            Number(committed, "profileFingerprint") != entry.ProfileFingerprint ||
            Text(committed, "moduleId") != entry.ModuleId ||
            Text(committed, "profileId") != entry.ProfileId ||
            Text(committed, "checkpointConnMode") != entry.ConnMode ||
            !SameShuffle(ShuffleOf(committed), entry.Shuffle))
            throw new InvalidDataException(
                "ESP did not confirm the restored module, session and profile.");
        return committed;
        } catch {
            try { send("p1deptharchivecancel", "{\"op\":\"p1deptharchivecancel\"}"); }
            catch { /* Original transport or validation error is authoritative. */ }
            throw;
        }
    }

    private static Entry ParsePageIdentity(Dictionary<string, object> row)
    {
        var entry = new Entry {
            Part = Number(row, "part"), SessionId = Number(row, "sessionId"),
            ProfileFingerprint = Number(row, "profileFingerprint"),
            RecordCrc = Number(row, "recordCrc"),
            Generation = ULong(row, "generation"),
            ModuleId = Text(row, "moduleId"),
            ProfileId = Text(row, "profileId"),
            ConnMode = Text(row, "checkpointConnMode"),
            TotalBytes = checked((int)Number(row, "totalBytes"))
        };
        entry.Shuffle = ShuffleOf(row);
        entry.CheckpointResumable = Text(row, "resumable") == "True";
        if (entry.Part == 0 || entry.SessionId == 0 ||
            entry.ProfileFingerprint == 0 || entry.RecordCrc == 0 ||
            entry.Generation == 0 || entry.TotalBytes < 92 ||
            entry.TotalBytes > 1763 || entry.ModuleId.Length < 1 ||
            entry.ModuleId.Length > 17 || entry.ProfileId.Length == 0 ||
            entry.Shuffle == null)
            throw new InvalidDataException("P1 depth archive has invalid identity metadata.");
        if (entry.ConnMode.Length != 0 && entry.ConnMode != "bench" &&
            entry.ConnMode != "obd2" && entry.ConnMode != "unknown")
            throw new InvalidDataException("P1 depth archive has an invalid connection mode.");
        return entry;
    }

    private static bool SameIdentity(Entry a, Entry b)
    {
        return a.Part == b.Part && a.SessionId == b.SessionId &&
            a.ProfileFingerprint == b.ProfileFingerprint &&
            a.RecordCrc == b.RecordCrc && a.Generation == b.Generation &&
            a.TotalBytes == b.TotalBytes && a.ModuleId == b.ModuleId &&
            a.ProfileId == b.ProfileId && a.ConnMode == b.ConnMode &&
            SameShuffle(a.Shuffle, b.Shuffle) &&
            a.CheckpointResumable == b.CheckpointResumable;
    }

    private static void ValidateRecord(byte[] bytes, Entry entry)
    {
        int scoreBytes = bytes != null && bytes.Length >= 92 ?
            4 * (bytes[14] | bytes[15] << 8) : -1;
        int baseBytes = 92 + scoreBytes;
        int trailingBytes = bytes == null ? -1 : bytes.Length - baseBytes;
        bool hasBeamPlan = trailingBytes == 64 || trailingBytes == 71;
        bool hasFoundPin = trailingBytes == 7 || trailingBytes == 71;
        if (bytes == null || bytes.Length != entry.TotalBytes ||
            bytes.Length < 92 || bytes.Length > 1763 ||
            bytes[0] != 0xa7 || bytes[1] != 'P' || bytes[2] != '1' ||
            bytes[3] != 'S' || bytes[4] != '5' || bytes[5] != 1 ||
            scoreBytes < 0 || scoreBytes > 1600 ||
            (trailingBytes != 0 && trailingBytes != 7 &&
             trailingBytes != 64 && trailingBytes != 71) ||
            entry.HasBeamPlan != hasBeamPlan ||
            entry.HasFoundPin != hasFoundPin ||
            (hasFoundPin && bytes[10] != 4))
            throw new InvalidDataException("P1 depth archive record header is invalid.");
        uint generation = ReadU32(bytes, 6);
        uint scoreCrc = ReadU32(bytes, 75);
        bool branch = (bytes[11] & 0x80) != 0;
        bool beamMarked = !branch &&
            (bytes[12] == 4 || (bytes[13] & 0x40) != 0);
        bool canResume = bytes[10] == 1 || bytes[10] == 2 || bytes[10] == 3;
        if (generation != entry.Generation ||
            ReadU32(bytes, 16) != entry.SessionId ||
            ReadU32(bytes, 20) != entry.Part ||
            ReadU32(bytes, 24) != entry.ProfileFingerprint ||
            Encoding.ASCII.GetString(bytes, 28, 18).TrimEnd('\0') != entry.ModuleId ||
            Encoding.ASCII.GetString(bytes, 46, 17).TrimEnd('\0') != entry.ProfileId ||
            !SameShuffle(bytes.Skip(63).Take(6).ToArray(), entry.Shuffle) ||
            // Rank/Sweep describes the stored phase; the current firmware
            // policy can still make an older profile archive-only.
            (entry.CheckpointResumable && !canResume) ||
            ReadU32(bytes, 87) != CrcRange(bytes, 1, 86) ||
            (beamMarked && !hasBeamPlan) ||
            (branch ? (hasBeamPlan || baseBytes != 92 || scoreCrc == 0) :
                scoreCrc != (scoreBytes == 0 ? 0 :
                    CrcRange(bytes, 92, scoreBytes))) ||
            ComputeCrc(bytes) != entry.RecordCrc ||
            (entry.RecordVersion != 0 && entry.RecordVersion != 1))
            throw new InvalidDataException("P1 depth archive CRC or generation changed.");
        if (hasBeamPlan) ValidateBeamPlan(bytes, baseBytes, entry);
        if (hasFoundPin) ValidateFoundPin(bytes,
            baseBytes + (hasBeamPlan ? 64 : 0));
    }

    private static void ClassifyTreeProfile(byte[] record, Entry entry)
    {
        entry.HasTreePlan = false;
        entry.TreeProfileVersion = 0;
        if (entry.ProfileId != "P1-DEPTH-S2" ||
            (record[11] & 0x80) != 0) return;
        int depth = record[11] & 3;
        int pacing = (record[11] >> 5) & 3;
        if ((depth != 0 && depth != 2 && depth != 3) || pacing > 3)
            return;
        int matches = 0;
        for (int version = 6; version <= 10; version++) {
            if (version <= 7 && pacing > 2) continue;
            foreach (string mode in new[] { "bench", "obd2" }) {
                if (TreeProfileFingerprint(version, depth, pacing,
                        mode, entry.Shuffle) != entry.ProfileFingerprint)
                    continue;
                matches++;
                if (mode == entry.ConnMode)
                    entry.TreeProfileVersion = version;
            }
        }
        // A missing mode, unrecognized fingerprint, or ambiguous hash is
        // archive-only. The protected record is the sole policy evidence.
        if (matches != 1) entry.TreeProfileVersion = 0;
        // A rank checkpoint can precede creation of the tree footer. Its
        // fingerprint still identifies an incompatible v9 schedule.
        if (!entry.HasBeamPlan) return;
        int footer = 92 + 4 * (record[14] | record[15] << 8);
        entry.HasTreePlan = ReadU32(record, footer + 1) == 0x37423150u &&
            record[footer + 5] == 2;
    }

    internal static uint TreeProfileFingerprint(int version, int depth,
        int pacing, string mode, byte[] shuffle)
    {
        // The version distinguishes ranking schedules even when their
        // maximum request budgets are identical (v9 full vs. v10 adaptive).
        uint hash = 2166136261u;
        byte[] id = new byte[17];
        Encoding.ASCII.GetBytes("P1-DEPTH-S2").CopyTo(id, 0);
        foreach (byte value in id) HashByte(ref hash, value);
        HashByte(ref hash, 1); // P1 platform.
        HashByte(ref hash, (byte)(mode == "obd2" ? 2 : 1));
        HashWord(ref hash, (uint)version);
        HashWord(ref hash, 500000u);
        HashWord(ref hash, 0xffffeu);
        HashWord(ref hash, 3u);
        HashWord(ref hash, 80000000u);
        if (version >= 8) {
            HashWord(ref hash, pacing == 0 ? 0u :
                pacing == 3 ? 80u : pacing == 2 ? 250u : 2500u);
            HashWord(ref hash, pacing == 1 ? 2500u :
                pacing == 2 ? 250u : 0u);
            HashWord(ref hash, 26u * (version >= 9 ? 144000u : 54400u) + 65u);
        } else {
            HashWord(ref hash, pacing == 0 ? 0u :
                pacing == 2 ? 1000u : 5000u);
            HashWord(ref hash, pacing == 1 ? 5000u : 1000u);
            HashWord(ref hash, 26u * 400000u + 65u);
        }
        HashWord(ref hash, 9u * 100000000u + 66u);
        HashByte(ref hash, (byte)(mode == "obd2" ? 1 : 3));
        HashByte(ref hash, (byte)(40 + depth + 4 * pacing));
        foreach (byte value in shuffle) HashByte(ref hash, value);
        return hash == 0 ? 1u : hash;
    }

    private static void HashByte(ref uint hash, byte value)
    {
        hash = unchecked((hash ^ value) * 16777619u);
    }

    private static void HashWord(ref uint hash, uint value)
    {
        for (int i = 0; i < 4; i++)
            HashByte(ref hash, (byte)(value >> (8 * i)));
    }

    private static bool RecordHasBeamPlan(byte[] bytes)
    {
        if (bytes == null || bytes.Length < 92) return false;
        int extra = bytes.Length - 92 - 4 * (bytes[14] | bytes[15] << 8);
        return extra == 64 || extra == 71;
    }

    private static bool RecordHasFoundPin(byte[] bytes)
    {
        if (bytes == null || bytes.Length < 92 || bytes[10] != 4)
            return false;
        int extra = bytes.Length - 92 - 4 * (bytes[14] | bytes[15] << 8);
        return extra == 7 || extra == 71;
    }

    private static ushort PinCrcByte(ushort crc, byte value)
    {
        crc ^= (ushort)(value << 6);
        for (int bit = 0; bit < 8; bit++)
            crc = (ushort)(((crc & 0x2000) != 0 ?
                (crc << 1) ^ 0x0805 : crc << 1) & 0x3fff);
        return crc;
    }

    private static void ValidateFoundPin(byte[] record, int offset)
    {
        ulong packed = 0;
        for (int i = 0; i < 7; i++)
            packed |= (ulong)record[offset + i] << (i * 8);
        ushort crc = 0x29a7;
        int[] numericStarts = {20, 16, 24}; // part, session, profile fingerprint.
        foreach (int start in numericStarts)
            for (int i = 0; i < 4; i++)
                crc = PinCrcByte(crc, record[start + i]);
        for (int i = 28; i < 69; i++)
            crc = PinCrcByte(crc, record[i]);
        for (int i = 0; i < 6; i++) {
            byte value = (byte)((packed >> (i * 7)) & 0x7f);
            if (value > 99)
                throw new InvalidDataException("P1 verified PIN archive has invalid BCD data.");
            crc = PinCrcByte(crc, value);
        }
        if ((ushort)(packed >> 42) != crc)
            throw new InvalidDataException("P1 verified PIN archive binding checksum failed.");
    }

    private static void ValidateBeamPlan(byte[] record, int offset, Entry entry)
    {
        uint magic = ReadU32(record, offset + 1);
        bool tree = magic == 0x37423150u && record[offset + 5] == 2;
        bool beam = magic == 0x36423150u && record[offset + 5] == 1;
        if (record[offset] != 0xb6 || (!tree && !beam) ||
            ReadU32(record, offset + 6) == 0 ||
            ReadU32(record, offset + 10) != entry.Part ||
            ReadU32(record, offset + 14) != entry.SessionId ||
            ReadU32(record, offset + 18) != entry.ProfileFingerprint ||
            ReadU32(record, offset + 22) != BeamIdentityHash(record) ||
            ReadU32(record, offset + 60) != CrcRange(record, offset + 1, 59))
            throw new InvalidDataException("P1 automatic beam plan identity or CRC is invalid.");
        if (tree) {
            int treeStage = record[offset + 26];
            int root = record[offset + 27];
            int b1 = record[offset + 28];
            int b2 = record[offset + 29];
            int flags = record[offset + 30];
            bool b1Ready = (flags & 1) != 0;
            bool b2Ready = (flags & 2) != 0;
            if (treeStage < 1 || treeStage > 4 || root >= 3 || b1 >= 3 ||
                b2 >= 3 || (flags & ~3) != 0 ||
                (treeStage == 1 && flags != 0) ||
                (treeStage == 2 && (!b1Ready || b2Ready)) ||
                (treeStage == 3 && (!b1Ready || b2Ready)) ||
                (treeStage == 4 && (!b1Ready || !b2Ready)) ||
                (!b1Ready && b1 != 0) ||
                (!b2Ready && b2 != 0))
                throw new InvalidDataException("P1 automatic tree state is invalid.");
            for (int i = 0; i < 9; i++)
                if (!ValidBcd(record[offset + 31 + i]))
                    throw new InvalidDataException("P1 automatic tree prefix is invalid.");
            int b3TopCount = record[offset + 48];
            if (b3TopCount > 11 || ((treeStage == 1 || treeStage == 2) && b3TopCount != 0))
                throw new InvalidDataException("P1 automatic tree sweep pre-order count is invalid.");
            for (int i = 0; i < 11; i++) {
                byte b3Val = record[offset + 49 + i];
                if (i < b3TopCount ? !ValidBcd(b3Val) : b3Val != 0)
                    throw new InvalidDataException("P1 automatic tree sweep pre-order list is invalid.");
                for (int j = 0; j < i && i < b3TopCount; j++)
                    if (record[offset + 49 + j] == b3Val)
                        throw new InvalidDataException("P1 automatic tree sweep pre-order contains duplicate bytes.");
            }
            for (int group = 0; group < 3; group++) {
                if (group == 1 && !b1Ready || group == 2 && !b2Ready)
                    continue;
                int at = offset + 31 + group * 3;
                if (record[at] == record[at + 1] ||
                    record[at] == record[at + 2] ||
                    record[at + 1] == record[at + 2])
                    throw new InvalidDataException(
                        "P1 automatic tree contains duplicate candidates.");
            }
            return;
        }
        int stage = record[offset + 26];
        int cursor = record[offset + 27];
        int beamCount = record[offset + 28];
        int nextCount = record[offset + 29];
        if (stage < 1 || stage > 4 || beamCount < 1 || beamCount > 3 ||
            nextCount > 3 || cursor > beamCount ||
            (stage >= 3 && nextCount != 0))
            throw new InvalidDataException("P1 automatic beam plan state is invalid.");
        int beamBytes = stage == 1 ? 1 : stage == 4 ? 3 : 2;
        int nextBytes = stage == 1 ? 2 : stage == 2 ? 3 : 0;
        for (int i = 0; i < beamCount; i++)
            for (int b = 0; b < beamBytes; b++)
                if (!ValidBcd(record[offset + 30 + i * 5 + b]))
                    throw new InvalidDataException("P1 automatic beam prefix is invalid.");
        for (int i = 0; i < nextCount; i++)
            for (int b = 0; b < nextBytes; b++)
                if (!ValidBcd(record[offset + 45 + i * 5 + b]))
                    throw new InvalidDataException("P1 automatic next prefix is invalid.");
    }

    private static uint BeamIdentityHash(byte[] record)
    {
        uint hash = 2166136261u;
        for (int i = 28; i < 69; i++)
            hash = unchecked((hash ^ record[i]) * 16777619u);
        return hash == 0 ? 1u : hash;
    }

    private static bool ValidBcd(byte value)
    {
        return (value >> 4) <= 9 && (value & 15) <= 9;
    }

    private static uint ComputeCrc(byte[] record)
    {
        return CrcRange(record, 0, record.Length);
    }

    private static uint CrcRange(byte[] record, int offset, int length)
    {
        uint crc = 0xffffffffu;
        for (int i = offset; i < offset + length; i++)
            crc = CrcByte(crc, record[i]);
        return ~crc;
    }

    private static uint ReadU32(byte[] bytes, int at)
    {
        return (uint)bytes[at] | (uint)bytes[at + 1] << 8 |
            (uint)bytes[at + 2] << 16 | (uint)bytes[at + 3] << 24;
    }

    private static uint CrcByte(uint crc, byte value)
    {
        crc ^= value;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xedb88320u : 0u);
        return crc;
    }

    private static Dictionary<string, object> Manifest(Entry e)
    {
        return new Dictionary<string, object> {
            {"schema", e.HasBeamPlan || e.HasFoundPin ? 2 : 1},
            {"hasBeamPlan", e.HasBeamPlan},
            {"hasFoundPin", e.HasFoundPin},
            {"platform", "p1"}, {"part", e.Part},
            {"moduleId", e.ModuleId}, {"sessionId", e.SessionId},
            {"profileId", e.ProfileId},
            {"checkpointConnMode", e.ConnMode},
            {"shuffle", e.Shuffle.Select(b => (int)b).ToArray()},
            {"profileFingerprint", e.ProfileFingerprint},
            {"generation", e.Generation.ToString(CultureInfo.InvariantCulture)},
            {"recordCrc", e.RecordCrc}, {"totalBytes", e.TotalBytes},
            {"recordVersion", e.RecordVersion}, {"sha256", e.Sha256},
            {"savedUtc", e.SavedUtc}, {"hostContainsResumeData", true},
            {"checkpointResumable", e.CheckpointResumable},
            {"treeProfileVersion", e.TreeProfileVersion},
            {"resumableCurrentProfile", e.Resumable}
        };
    }

    private static Entry ParseManifest(Dictionary<string, object> row)
    {
        string schema = Text(row, "schema");
        if ((schema != "1" && schema != "2") ||
            Text(row, "platform") != "p1")
            throw new InvalidDataException("Unsupported P1 depth archive manifest.");
        Entry e = ParsePageIdentity(row);
        e.HasBeamPlan = Text(row, "hasBeamPlan") == "True";
        e.HasFoundPin = Text(row, "hasFoundPin") == "True";
        e.RecordVersion = checked((int)Number(row, "recordVersion"));
        e.CheckpointResumable = Text(row, "checkpointResumable") == "True";
        e.Sha256 = Text(row, "sha256");
        e.SavedUtc = Text(row, "savedUtc");
        if (e.RecordVersion != 1 ||
            (schema == "2") != (e.HasBeamPlan || e.HasFoundPin) ||
            (e.ConnMode.Length != 0 && e.ConnMode != "bench" &&
             e.ConnMode != "obd2" && e.ConnMode != "unknown") ||
            e.Sha256.Length != 64 || e.SavedUtc.Length == 0)
            throw new InvalidDataException("Invalid P1 depth archive manifest.");
        return e;
    }

    private static void CheckReply(Dictionary<string, object> row, string op)
    {
        string error = Text(row, "error");
        if (error == "button_required")
            throw new InvalidOperationException(
                "Press ESP BOOT, then retry the P1 depth archive within 30 seconds.");
        if (row == null || Text(row, "op") != op || error.Length != 0)
            throw new InvalidOperationException("P1 " + op + " failed: " +
                (error.Length == 0 ? "invalid firmware reply" : error));
    }

    private static byte[] ShuffleOf(Dictionary<string, object> row)
    {
        object raw;
        var list = row != null && row.TryGetValue("shuffle", out raw) ?
            raw as System.Collections.IList : null;
        if (list == null || list.Count != 6) return null;
        var shuffle = new byte[6];
        var seen = new bool[6];
        for (int i = 0; i < 6; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(list[i],
                CultureInfo.InvariantCulture), NumberStyles.None,
                CultureInfo.InvariantCulture, out value) ||
                value < 0 || value >= 6 || seen[value]) return null;
            seen[value] = true;
            shuffle[i] = (byte)value;
        }
        return shuffle;
    }

    private static bool SameShuffle(byte[] a, byte[] b)
    {
        return a != null && b != null && a.Length == 6 && b.Length == 6 &&
            a.SequenceEqual(b);
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }

    private static uint Number(Dictionary<string, object> row, string key)
    {
        uint value;
        return UInt32.TryParse(Text(row, key), NumberStyles.None,
            CultureInfo.InvariantCulture, out value) ? value : 0;
    }

    private static ulong ULong(Dictionary<string, object> row, string key)
    {
        ulong value;
        return UInt64.TryParse(Text(row, key), NumberStyles.None,
            CultureInfo.InvariantCulture, out value) ? value : 0;
    }

    private static byte[] FromHex(string hex)
    {
        if (hex.Length == 0 || (hex.Length & 1) != 0 || hex.Length > 256)
            throw new InvalidDataException("Invalid P1 depth archive page data.");
        byte[] bytes = new byte[hex.Length / 2];
        for (int i = 0; i < bytes.Length; i++)
            bytes[i] = Byte.Parse(hex.Substring(i * 2, 2),
                NumberStyles.HexNumber, CultureInfo.InvariantCulture);
        return bytes;
    }

    private static string ToHex(byte[] data, int offset, int size)
    {
        var text = new StringBuilder(size * 2);
        for (int i = 0; i < size; i++)
            text.Append(data[offset + i].ToString("x2", CultureInfo.InvariantCulture));
        return text.ToString();
    }

    private static string Sha256(byte[] data)
    {
        using (SHA256 sha = SHA256.Create()) {
            byte[] digest = sha.ComputeHash(data);
            var text = new StringBuilder(digest.Length * 2);
            foreach (byte value in digest)
                text.Append(value.ToString("x2", CultureInfo.InvariantCulture));
            return text.ToString();
        }
    }

    private static void AtomicWrite(string path, byte[] bytes)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path));
        string temporary = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try {
            using (var stream = new FileStream(temporary, FileMode.CreateNew,
                FileAccess.Write, FileShare.None)) {
                stream.Write(bytes, 0, bytes.Length);
                stream.Flush(true);
            }
            if (File.Exists(path)) File.Replace(temporary, path, null);
            else File.Move(temporary, path);
        } finally {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }
}
