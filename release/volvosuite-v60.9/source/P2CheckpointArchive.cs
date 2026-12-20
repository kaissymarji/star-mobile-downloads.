using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;

// A complete P2 FRAM record can be recalled after a different module uses the
// one physical P2 journal. The record is encrypted for this Windows user; the
// ESP still checks its CRC, profile and fresh live part before accepting it.
internal sealed class P2CheckpointArchive
{
    internal sealed class Entry
    {
        internal uint Part, SessionId, ProfileFingerprint, RecordCrc;
        internal ulong Generation;
        internal string ModuleId, ProfileId, Path, Sha256, SavedUtc, ConnMode;
        internal int TotalBytes, RecordVersion;
        internal bool CheckpointResumable;
        internal byte[] Shuffle;
        internal bool ManualShuffle, ShuffleSourcePresent;
        internal bool LegacyPolicy { get { return
            ProfileId == "P2-COMBINED-S3" ||
            ProfileId == "P2-COMBINED-R3"; } }
        internal bool Resumable { get { return RecordVersion == 6 &&
            (ProfileId == "P2-COMBINED-S4" ||
             ProfileId == "P2-COMBINED-R4" || LegacyPolicy) &&
            (ConnMode == "bench" || ConnMode == "obd2") &&
            CheckpointResumable &&
            !CemModuleIdentity.IsGeneratedFallback(ModuleId); } }
        public override string ToString()
        {
            return "P2 " + Part.ToString(CultureInfo.InvariantCulture) +
                "  " + ModuleId + "  " + ProfileId + "  session " +
                SessionId.ToString(CultureInfo.InvariantCulture) +
                (ConnMode == null ? "" : "  " + ConnMode) +
                (LegacyPolicy ? "  · legacy rank policy" : "") +
                (Resumable ? "" : "  · archive only");
        }
    }

    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static readonly byte[] Entropy = Encoding.UTF8.GetBytes(
        "VolvoSuite P2 full checkpoint archive v1");
    private readonly string root;

    internal P2CheckpointArchive(string dataRoot)
    {
        if (String.IsNullOrWhiteSpace(dataRoot))
            throw new ArgumentException("Data root is required.", "dataRoot");
        root = dataRoot;
    }

    internal Entry Capture(Func<string, string, Dictionary<string, object>> send)
    {
        if (send == null) throw new ArgumentNullException("send");
        Dictionary<string, object> first = send("p2archivepage",
            "{\"op\":\"p2archivepage\",\"page\":0}");
        return Capture(send, first);
    }

    internal Entry Capture(Func<string, string, Dictionary<string, object>> send,
        Dictionary<string, object> first)
    {
        if (send == null) throw new ArgumentNullException("send");
        if (Text(first, "error") == "no_checkpoint") return null;
        CheckReply(first, "p2archivepage");
        Entry entry = ParsePageIdentity(first);
        byte[] record = new byte[entry.TotalBytes];
        int pages = (entry.TotalBytes + 127) / 128;
        for (int page = 0; page < pages; page++) {
            Dictionary<string, object> reply = page == 0 ? first :
                send("p2archivepage", "{\"op\":\"p2archivepage\",\"page\":" +
                    page.ToString(CultureInfo.InvariantCulture) + "}");
            CheckReply(reply, "p2archivepage");
            Entry seen = ParsePageIdentity(reply);
            if (!SameIdentity(entry, seen) ||
                Number(reply, "page") != (uint)page ||
                Number(reply, "offset") != (uint)(page * 128))
                throw new InvalidDataException(
                    "P2 checkpoint changed during export; stop and retry.");
            byte[] bytes = FromHex(Text(reply, "hex"));
            int offset = page * 128;
            if (bytes.Length != Math.Min(128, record.Length - offset) ||
                Number(reply, "pageBytes") != (uint)bytes.Length)
                throw new InvalidDataException("Incomplete P2 checkpoint page.");
            Buffer.BlockCopy(bytes, 0, record, offset, bytes.Length);
        }
        ValidateRecord(record, entry);
        entry.RecordVersion = record[5];
        entry.Sha256 = Sha256(record);
        entry.SavedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
        string folder = ModuleSessionPaths.ForSession(root, "p2",
            entry.Part.ToString(CultureInfo.InvariantCulture), entry.ModuleId,
            entry.ProfileId, entry.ProfileFingerprint,
            entry.SessionId.ToString(CultureInfo.InvariantCulture));
        Directory.CreateDirectory(folder);
        entry.Path = Path.Combine(folder, "p2-checkpoint.dpapi");
        byte[] encrypted = ProtectedData.Protect(record, Entropy,
            DataProtectionScope.CurrentUser);
        AtomicWrite(entry.Path, encrypted);
        AtomicWrite(Path.Combine(folder, "p2-checkpoint-archive.json"),
            Encoding.UTF8.GetBytes(Json.Serialize(Manifest(entry)) + "\n"));
        Dictionary<string, object> ack = send("p2archiveack",
            "{\"op\":\"p2archiveack\",\"generation\":" +
            entry.Generation.ToString(CultureInfo.InvariantCulture) +
            ",\"recordCrc\":" +
            entry.RecordCrc.ToString(CultureInfo.InvariantCulture) + "}");
        CheckReply(ack, "p2archiveack");
        if (Text(ack, "acknowledged") != "True" ||
            Number(ack, "recordCrc") != entry.RecordCrc ||
            ULong(ack, "generation") != entry.Generation)
            throw new InvalidDataException("ESP did not acknowledge the saved P2 archive.");
        return entry;
    }

    // A loaded checkpoint with no part/session binding is an old journal that
    // passed the firmware's CRC check but cannot be exported by current code.
    // Never infer this from an archive timeout, storage fault, or a resumable
    // record. The caller must also obtain a fresh status and ask the operator.
    internal static bool CanOfferLegacyDiscard(
        Dictionary<string, object> before,
        Dictionary<string, object> archiveReply,
        Dictionary<string, object> after)
    {
        if (Text(archiveReply, "op") != "p2archivepage" ||
            Text(archiveReply, "error") != "p2_archive_mismatch") return false;
        if (!SafeLegacyStatus(before) || !SafeLegacyStatus(after)) return false;
        foreach (string key in new[] { "checkpointPart", "checkpointSessionId",
            "checkpointModule", "profileId", "profileFingerprint",
            "savedAttempts", "bruteIndex", "phase", "position", "round" })
            if (!SameField(before, after, key)) return false;
        return true;
    }

    private static bool SafeLegacyStatus(Dictionary<string, object> row)
    {
        if (Text(row, "op") != "p2status" || Text(row, "platform") != "p2" ||
            Text(row, "checkpoint") != "True" ||
            Text(row, "checkpointResumable") != "False" ||
            Text(row, "storageReady") != "True" ||
            Text(row, "autoResume") != "False" ||
            Text(row, "hasPin") != "False" ||
            Text(row, "search") == "running" ||
            Text(row, "state") == "searching" ||
            Text(row, "state") == "stopping" ||
            Text(row, "canReady") != "False" ||
            Text(row, "rmtReady") != "False" ||
            Text(row, "programmingMode") != "False" ||
            Text(row, "checkpointPart") != "0" ||
            Text(row, "checkpointSessionId") != "0") return false;
        uint phase;
        ulong attempts;
        return UInt32.TryParse(Text(row, "phase"), NumberStyles.None,
                   CultureInfo.InvariantCulture, out phase) && phase < 4 &&
               UInt64.TryParse(Text(row, "savedAttempts"), NumberStyles.None,
                   CultureInfo.InvariantCulture, out attempts) && attempts > 0;
    }

    private static bool SameField(Dictionary<string, object> a,
        Dictionary<string, object> b, string key)
    {
        return a.ContainsKey(key) && b.ContainsKey(key) &&
            String.Equals(Text(a, key), Text(b, key), StringComparison.Ordinal);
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
            "p2-checkpoint-archive.json", SearchOption.AllDirectories)) {
            try {
                var row = Json.Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(path, Encoding.UTF8));
                Entry entry = ParseManifest(row);
                entry.Path = Path.Combine(Path.GetDirectoryName(path),
                    "p2-checkpoint.dpapi");
                if (entry.Part != livePart || !File.Exists(entry.Path) ||
                    (CemModuleIdentity.HasReservedIdentityPrefix(entry.ModuleId) &&
                     entry.ModuleId != liveFingerprint))
                    continue;
                // The picker must only offer a checkpoint proven by its
                // protected bytes, not an outdated or edited manifest.
                byte[] record = ProtectedData.Unprotect(
                    File.ReadAllBytes(entry.Path), Entropy,
                    DataProtectionScope.CurrentUser);
                if (Sha256(record) != entry.Sha256) continue;
                ValidateRecord(record, entry);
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
        if (!entry.Resumable)
            throw new InvalidOperationException(
                "This complete checkpoint or incompatible P2 profile is preserved as an archive but cannot resume under the current ranking engine.");
        byte[] record = ProtectedData.Unprotect(File.ReadAllBytes(entry.Path),
            Entropy, DataProtectionScope.CurrentUser);
        if (Sha256(record) != entry.Sha256)
            throw new InvalidDataException("P2 archive hash does not match its manifest.");
        ValidateRecord(record, entry);
        Dictionary<string, object> live = send("p2status",
            "{\"op\":\"p2status\"}");
        CheckReply(live, "p2status");
        if (Text(live, "connMode") != entry.ConnMode)
            throw new InvalidOperationException(
                "Select the saved P2 " + entry.ConnMode +
                " connection mode before restoring this checkpoint.");
        if (CemModuleIdentity.HasReservedIdentityPrefix(entry.ModuleId)) {
            Dictionary<string, object> identity = send("p2identify",
                "{\"op\":\"p2identify\"}");
            CheckReply(identity, "p2identify");
            if (Number(identity, "part") != entry.Part)
                throw new InvalidOperationException(
                    "The live P2 part differs from this saved checkpoint.");
            CemModuleIdentity.RequireMatch(identity, entry.ModuleId);
        }
        var begin = new Dictionary<string, object> {
            {"op", "p2archivebegin"}, {"part", entry.Part},
            {"module", entry.ModuleId}, {"sessionId", entry.SessionId},
            {"profileId", entry.ProfileId},
            {"profileFingerprint", entry.ProfileFingerprint},
            {"totalBytes", entry.TotalBytes}, {"recordCrc", entry.RecordCrc},
            {"p2Shuffle", entry.Shuffle.Select(b => (int)b).ToArray()},
            {"confirm", true}, {"discardArchive", discardCurrent}
        };
        try {
        CheckReply(send("p2archivebegin", Json.Serialize(begin)), "p2archivebegin");
        for (int offset = 0; offset < record.Length; offset += 128) {
            int size = Math.Min(128, record.Length - offset);
            var chunk = new Dictionary<string, object> {
                {"op", "p2archivechunk"}, {"offset", offset},
                {"hex", ToHex(record, offset, size)}
            };
            Dictionary<string, object> reply = send("p2archivechunk",
                Json.Serialize(chunk));
            CheckReply(reply, "p2archivechunk");
            if (Number(reply, "nextOffset") != (uint)(offset + size))
                throw new InvalidDataException("ESP did not accept the complete P2 page.");
        }
        Dictionary<string, object> committed = send("p2archivecommit",
            "{\"op\":\"p2archivecommit\"}");
        CheckReply(committed, "p2archivecommit");
        if (Text(committed, "checkpoint") != "True" ||
            Number(committed, "part") != entry.Part ||
            Number(committed, "sessionId") != entry.SessionId ||
            Number(committed, "profileFingerprint") != entry.ProfileFingerprint ||
            Text(committed, "moduleId") != entry.ModuleId ||
            Text(committed, "profileId") != entry.ProfileId ||
            Text(committed, "checkpointConnMode") != entry.ConnMode ||
            !SameShuffle(ShuffleOf(committed, "checkpointShuffle"),
                entry.Shuffle) ||
            Text(committed, "checkpointShuffleSource") !=
                (entry.ManualShuffle ? "manual" : "default"))
            throw new InvalidDataException(
                "ESP did not confirm the restored module, session, profile and byte order.");
        return committed;
        } catch {
            try { send("p2archivecancel", "{\"op\":\"p2archivecancel\"}"); }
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
        entry.CheckpointResumable = Text(row, "resumable") == "True";
        entry.Shuffle = ShuffleOf(row);
        string source = Text(row, "shuffleSource");
        entry.ShuffleSourcePresent = source.Length != 0;
        if (entry.ShuffleSourcePresent && source != "manual" &&
            source != "default" && source != "auto")
            throw new InvalidDataException("P2 archive has an invalid shuffle source.");
        if (entry.ConnMode.Length != 0 && entry.ConnMode != "bench" &&
            entry.ConnMode != "obd2" && entry.ConnMode != "unknown")
            throw new InvalidDataException("P2 archive has an invalid connection mode.");
        entry.ManualShuffle = source == "manual";
        if (entry.Part == 0 || entry.SessionId == 0 ||
            entry.ProfileFingerprint == 0 || entry.RecordCrc == 0 ||
            entry.Generation == 0 || entry.TotalBytes < 20 ||
            entry.TotalBytes > 2048 ||
            (entry.ModuleId.Length != 17 &&
             !CemModuleIdentity.IsFingerprintToken(entry.ModuleId) &&
             !CemModuleIdentity.IsSerialToken(entry.ModuleId)) ||
            entry.ProfileId.Length == 0 ||
            (row.ContainsKey("p2Shuffle") && entry.Shuffle == null))
            throw new InvalidDataException("P2 archive has invalid identity metadata.");
        return entry;
    }

    private static bool SameIdentity(Entry a, Entry b)
    {
        return a.Part == b.Part && a.SessionId == b.SessionId &&
            a.ProfileFingerprint == b.ProfileFingerprint &&
            a.RecordCrc == b.RecordCrc && a.Generation == b.Generation &&
            a.TotalBytes == b.TotalBytes && a.ModuleId == b.ModuleId &&
            a.ProfileId == b.ProfileId &&
            a.ConnMode == b.ConnMode &&
            SameShuffle(a.Shuffle, b.Shuffle) &&
            a.ManualShuffle == b.ManualShuffle &&
            a.ShuffleSourcePresent == b.ShuffleSourcePresent &&
            a.CheckpointResumable == b.CheckpointResumable;
    }

    private static void ValidateRecord(byte[] bytes, Entry entry)
    {
        int version = bytes != null && bytes.Length >= 20 ? bytes[5] : 0;
        int baseBytes = version == 3 ? 120 : version == 4 ? 612 :
            version == 5 ? 619 : version == 6 ? 620 : 0;
        int rankBytes = version == 3 ? 1020 : version == 4 ? 1512 :
            version == 5 ? 1519 : version == 6 ? 1520 : 0;
        if (bytes == null || bytes.Length != entry.TotalBytes ||
            bytes.Length < 20 || bytes[0] != 0xa5 || bytes[1] != 'P' ||
            bytes[2] != '2' || bytes[3] != 'J' || bytes[4] != 'R' ||
            (bytes.Length != baseBytes && bytes.Length != rankBytes) ||
            bytes[6] + (bytes[7] << 8) + 20 != bytes.Length)
            throw new InvalidDataException("P2 archive record header is invalid.");
        ulong generation = 0;
        for (int i = 0; i < 8; i++) generation |= ((ulong)bytes[8 + i]) << (8 * i);
        uint storedCrc = (uint)bytes[16] | (uint)bytes[17] << 8 |
            (uint)bytes[18] << 16 | (uint)bytes[19] << 24;
        if (generation != entry.Generation || storedCrc != entry.RecordCrc ||
            ComputeCrc(bytes) != storedCrc ||
            (entry.RecordVersion != 0 && bytes[5] != entry.RecordVersion))
            throw new InvalidDataException("P2 archive CRC or generation changed.");
        // FRAM serializes the binding inside the CRC-protected payload. The
        // page metadata and local manifest are never substitutes for it.
        byte stage = bytes[45];
        if (ReadU32(bytes, 24) != entry.ProfileFingerprint ||
            Encoding.ASCII.GetString(bytes, 28, 17).TrimEnd('\0') !=
                entry.ModuleId ||
            ReadU32(bytes, 93) != entry.Part ||
            ReadU32(bytes, 97) != entry.SessionId ||
            Encoding.ASCII.GetString(bytes, 101, 17).TrimEnd('\0') !=
                entry.ProfileId ||
            stage > 4 || (stage != 4) != entry.CheckpointResumable ||
            bytes[118] > 1 || bytes[119] > 1 ||
            (stage == 1) != (bytes.Length == rankBytes))
            throw new InvalidDataException(
                "P2 archive record belongs to another module, session or profile.");
        byte[] storedShuffle = version >= 5 ?
            bytes.Skip(612).Take(6).ToArray() :
            new byte[] {3, 1, 5, 0, 2, 4};
        bool manualShuffle = version >= 5 && bytes[618] == 1;
        if (!ValidShuffle(storedShuffle) ||
            (version >= 5 && (bytes[618] > 1 ||
                entry.Shuffle == null || !entry.ShuffleSourcePresent)) ||
            (entry.Shuffle != null && !SameShuffle(entry.Shuffle,
                storedShuffle)) ||
            (entry.ShuffleSourcePresent &&
                entry.ManualShuffle != manualShuffle))
            throw new InvalidDataException(
                "P2 archive byte order does not match its module profile.");
        entry.Shuffle = storedShuffle;
        entry.ManualShuffle = manualShuffle;
        if (version == 6) {
            string storedMode = bytes[619] == 1 ? "bench" :
                bytes[619] == 2 ? "obd2" : "";
            if (storedMode.Length == 0 || entry.ConnMode != storedMode)
                throw new InvalidDataException(
                    "P2 archive connection mode does not match its journal.");
        } else {
            if (entry.ConnMode.Length != 0 && entry.ConnMode != "unknown")
                throw new InvalidDataException(
                    "Legacy P2 archive falsely claims a bound connection mode.");
            entry.ConnMode = "unknown";
        }
    }

    private static uint ReadU32(byte[] bytes, int at)
    {
        return (uint)bytes[at] | (uint)bytes[at + 1] << 8 |
            (uint)bytes[at + 2] << 16 | (uint)bytes[at + 3] << 24;
    }

    private static byte[] ShuffleOf(Dictionary<string, object> row,
        string key = "p2Shuffle")
    {
        object raw;
        var items = row != null && row.TryGetValue(key, out raw) ?
            raw as System.Collections.IList : null;
        if (items == null) return null;
        if (items.Count != 6) return null;
        var shuffle = new byte[6];
        for (int i = 0; i < 6; i++) {
            int value;
            if (!Int32.TryParse(Convert.ToString(items[i],
                    CultureInfo.InvariantCulture), NumberStyles.None,
                    CultureInfo.InvariantCulture, out value) ||
                value < 0 || value > 5) return null;
            shuffle[i] = (byte)value;
        }
        return ValidShuffle(shuffle) ? shuffle : null;
    }

    private static bool ValidShuffle(byte[] shuffle)
    {
        if (shuffle == null || shuffle.Length != 6) return false;
        int seen = 0;
        foreach (byte value in shuffle) {
            if (value > 5 || (seen & (1 << value)) != 0) return false;
            seen |= 1 << value;
        }
        return seen == 63;
    }

    private static bool SameShuffle(byte[] a, byte[] b)
    {
        return a == null ? b == null : b != null && a.SequenceEqual(b);
    }

    private static uint ComputeCrc(byte[] record)
    {
        uint crc = 0xffffffffu;
        for (int i = 1; i < 16; i++) crc = CrcByte(crc, record[i]);
        for (int i = 20; i < record.Length; i++) crc = CrcByte(crc, record[i]);
        return ~crc;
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
            {"schema", 1}, {"platform", "p2"}, {"part", e.Part},
            {"moduleId", e.ModuleId}, {"sessionId", e.SessionId},
            {"profileId", e.ProfileId},
            {"checkpointConnMode", e.ConnMode},
            {"profileFingerprint", e.ProfileFingerprint},
            {"generation", e.Generation.ToString(CultureInfo.InvariantCulture)},
            {"recordCrc", e.RecordCrc}, {"totalBytes", e.TotalBytes},
            {"recordVersion", e.RecordVersion}, {"sha256", e.Sha256},
            {"p2Shuffle", e.Shuffle.Select(b => (int)b).ToArray()},
            {"shuffleSource", e.ManualShuffle ? "manual" : "default"},
            {"savedUtc", e.SavedUtc}, {"hostContainsResumeData", true},
            {"checkpointResumable", e.CheckpointResumable},
            {"resumableCurrentProfile", e.Resumable}
        };
    }

    private static Entry ParseManifest(Dictionary<string, object> row)
    {
        if (Text(row, "schema") != "1" || Text(row, "platform") != "p2")
            throw new InvalidDataException("Unsupported P2 archive manifest.");
        Entry e = ParsePageIdentity(row);
        e.RecordVersion = checked((int)Number(row, "recordVersion"));
        e.CheckpointResumable = Text(row, "checkpointResumable") == "True";
        e.Sha256 = Text(row, "sha256");
        e.SavedUtc = Text(row, "savedUtc");
        if ((e.RecordVersion != 3 && e.RecordVersion != 4 &&
             e.RecordVersion != 5 && e.RecordVersion != 6) ||
            (e.RecordVersion == 6 && e.ConnMode != "bench" &&
             e.ConnMode != "obd2") ||
            e.Sha256.Length != 64 || e.SavedUtc.Length == 0)
            throw new InvalidDataException("Invalid P2 archive manifest.");
        return e;
    }

    private static void CheckReply(Dictionary<string, object> row, string op)
    {
        string error = Text(row, "error");
        if (error == "button_required")
            throw new InvalidOperationException(
                "Press ESP BOOT, then retry the P2 archive within 30 seconds.");
        if (row == null || Text(row, "op") != op || error.Length != 0)
            throw new InvalidOperationException("P2 " + op + " failed: " +
                (error.Length == 0 ? "invalid firmware reply" : error));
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
            throw new InvalidDataException("Invalid P2 archive page data.");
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
