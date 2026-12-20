using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;

// Host-side, durable ordering for P1 prefix alternatives. This class sends
// no USB/CAN commands. A firmware branch command must independently confirm
// live part, module token, profile, shuffle, and branch prefix before use.
internal sealed class P1BranchPlan
{
    internal enum Outcome : byte { Planned = 0, Running = 1, Exhausted = 2, Found = 3 }

    internal sealed class Identity
    {
        internal readonly uint Part;
        internal readonly string ModuleId;
        internal readonly uint RankSessionId;
        internal readonly string ProfileId;
        internal readonly uint ProfileFingerprint;
        internal readonly byte[] Shuffle;

        internal Identity(uint part, string moduleId, uint rankSessionId,
            string profileId, uint profileFingerprint, byte[] shuffle)
        {
            Part = part;
            ModuleId = moduleId;
            RankSessionId = rankSessionId;
            ProfileId = profileId;
            ProfileFingerprint = profileFingerprint;
            Shuffle = shuffle == null ? null : (byte[])shuffle.Clone();
            Validate();
        }

        internal string Folder(string dataRoot)
        {
            Validate();
            return ModuleSessionPaths.ForSession(dataRoot, "p1",
                Part.ToString(CultureInfo.InvariantCulture), ModuleId,
                ProfileId, ProfileFingerprint,
                RankSessionId.ToString(CultureInfo.InvariantCulture));
        }

        internal void Validate()
        {
            if (Part == 0 || RankSessionId == 0 ||
                ProfileFingerprint == 0 || Shuffle == null ||
                Shuffle.Length != 6)
                throw new ArgumentException("Incomplete P1 rank identity.");
            bool[] seen = new bool[6];
            foreach (byte value in Shuffle) {
                if (value > 5 || seen[value])
                    throw new ArgumentException("Invalid P1 byte order.");
                seen[value] = true;
            }
            // Reuse the host's platform/module/profile/session token policy.
            FolderWithoutRecursionCheck();
        }

        private void FolderWithoutRecursionCheck()
        {
            ModuleSessionPaths.ForSession(Path.GetTempPath(), "p1",
                Part.ToString(CultureInfo.InvariantCulture), ModuleId,
                ProfileId, ProfileFingerprint,
                RankSessionId.ToString(CultureInfo.InvariantCulture));
        }

        internal bool Matches(Identity other)
        {
            if (other == null || Part != other.Part ||
                ModuleId != other.ModuleId ||
                RankSessionId != other.RankSessionId ||
                ProfileId != other.ProfileId ||
                ProfileFingerprint != other.ProfileFingerprint)
                return false;
            for (int i = 0; i < 6; i++)
                if (Shuffle[i] != other.Shuffle[i]) return false;
            return true;
        }

        internal bool MatchesModule(uint part, string moduleId,
            byte[] shuffle)
        {
            if (Part != part || ModuleId != moduleId ||
                shuffle == null || shuffle.Length != 6) return false;
            for (int i = 0; i < 6; i++)
                if (Shuffle[i] != shuffle[i]) return false;
            return true;
        }
    }

    // Construct only from a firmware-confirmed start/status or terminal
    // reply. A host-entered module label alone cannot prove physical identity.
    internal sealed class FirmwareIdentity
    {
        internal readonly uint Part;
        internal readonly string ModuleId;
        internal readonly uint SessionId;
        internal readonly string ProfileId;
        internal readonly uint ProfileFingerprint;
        internal readonly byte[] Shuffle;

        internal FirmwareIdentity(uint part, string moduleId, uint sessionId,
            string profileId, uint profileFingerprint, byte[] shuffle)
        {
            Part = part;
            ModuleId = moduleId;
            SessionId = sessionId;
            ProfileId = profileId;
            ProfileFingerprint = profileFingerprint;
            Shuffle = shuffle == null ? null : (byte[])shuffle.Clone();
            if (Part == 0 || SessionId == 0 ||
                ProfileFingerprint == 0 || Shuffle == null ||
                Shuffle.Length != 6)
                throw new ArgumentException("Incomplete firmware identity.");
            bool[] seen = new bool[6];
            foreach (byte value in Shuffle) {
                if (value > 5 || seen[value])
                    throw new ArgumentException("Invalid byte order.");
                seen[value] = true;
            }
            ModuleSessionPaths.ForSession(Path.GetTempPath(), "p1",
                Part.ToString(CultureInfo.InvariantCulture), ModuleId,
                ProfileId, ProfileFingerprint,
                SessionId.ToString(CultureInfo.InvariantCulture));
        }
    }

    internal sealed class Branch
    {
        internal readonly byte Depth;
        internal readonly byte B0;
        internal readonly byte B1;
        internal readonly byte B2;
        internal readonly uint FirmwareSessionId;
        internal readonly string ExecutionProfileId;
        internal readonly uint ExecutionFingerprint;
        internal readonly Outcome State;

        internal Branch(byte depth, byte b0, byte b1, byte b2,
            uint firmwareSessionId, string executionProfileId,
            uint executionFingerprint, Outcome state)
        {
            Depth = depth;
            B0 = b0;
            B1 = b1;
            B2 = b2;
            FirmwareSessionId = firmwareSessionId;
            ExecutionProfileId = executionProfileId;
            ExecutionFingerprint = executionFingerprint;
            State = state;
        }

        internal Branch With(uint firmwareSessionId,
            string executionProfileId, uint executionFingerprint,
            Outcome state)
        {
            return new Branch(Depth, B0, B1, B2, firmwareSessionId,
                              executionProfileId, executionFingerprint,
                              state);
        }
    }

    private const uint Magic = 0x31425050u; // PPB1
    private const byte Version = 1;
    private static readonly byte[] Entropy = Encoding.UTF8.GetBytes(
        "VolvoSuite P1 branch plan v1");
    private readonly object gate = new object();
    private readonly string path;
    private readonly Identity identity;
    private readonly List<Branch> branches;
    private int cursor;
    private bool found;
    private uint generation;

    private P1BranchPlan(string path, Identity identity,
        List<Branch> branches, int cursor, bool found, uint generation)
    {
        this.path = path;
        this.identity = identity;
        this.branches = branches;
        this.cursor = cursor;
        this.found = found;
        this.generation = generation;
        ValidateState();
    }

    internal string FilePath { get { return path; } }
    internal Identity Key { get { return identity; } }
    internal int BranchCount { get { lock (gate) return branches.Count; } }
    internal int Cursor { get { lock (gate) return cursor; } }
    internal bool Found { get { lock (gate) return found; } }
    internal bool Complete { get { lock (gate) return found || cursor == branches.Count; } }

    internal Branch Current
    {
        get {
            lock (gate)
                return found || cursor == branches.Count ? null :
                    branches[cursor].With(branches[cursor].FirmwareSessionId,
                        branches[cursor].ExecutionProfileId,
                        branches[cursor].ExecutionFingerprint,
                        branches[cursor].State);
        }
    }

    internal Branch BranchAt(int index)
    {
        lock (gate) {
            if (index < 0 || index >= branches.Count)
                throw new ArgumentOutOfRangeException("index");
            Branch row = branches[index];
            return row.With(row.FirmwareSessionId, row.ExecutionProfileId,
                            row.ExecutionFingerprint, row.State);
        }
    }

    // Lists are already ordered by confirmed firmware combined scores. A
    // caller should pass only the selected Top-K/near-tie candidates; this
    // class never infers a PIN or silently expands an unbounded search.
    internal static P1BranchPlan Create(string dataRoot, Identity key,
        IList<byte> b0, IList<byte> b1, IList<byte> b2,
        bool includeDepth2Fallback)
    {
        if (key == null) throw new ArgumentNullException("key");
        byte[] first = CopyCandidates(b0, false, "b0");
        byte[] second = CopyCandidates(b1, false, "b1");
        byte[] third = CopyCandidates(b2, true, "b2");
        if (third.Length == 0 && !includeDepth2Fallback)
            throw new ArgumentException("No branch can be planned.");
        List<Branch> rows = BuildBranches(first, second, third,
                                          includeDepth2Fallback);
        string folder = key.Folder(dataRoot);
        string target = Path.Combine(folder, "p1-branch-plan.dpapi");
        var plan = new P1BranchPlan(target, key, rows, 0, false, 1);
        Directory.CreateDirectory(folder);
        using (LockFile(target))
            plan.WriteNew();
        return plan;
    }

    internal static P1BranchPlan Open(string dataRoot, Identity key)
    {
        if (key == null) throw new ArgumentNullException("key");
        string target = Path.Combine(key.Folder(dataRoot),
                                     "p1-branch-plan.dpapi");
        using (LockFile(target))
            return Read(target, key);
    }

    internal void BindCurrent(FirmwareIdentity live)
    {
        if (live == null || !identity.MatchesModule(live.Part, live.ModuleId,
                                                    live.Shuffle))
            throw new InvalidOperationException(
                "Live part, module token, or shuffle changed.");
        Mutate(delegate {
            if (found || cursor >= branches.Count)
                throw new InvalidOperationException("Plan is complete.");
            Branch current = branches[cursor];
            if (current.State == Outcome.Running &&
                current.FirmwareSessionId == live.SessionId &&
                current.ExecutionProfileId == live.ProfileId &&
                current.ExecutionFingerprint == live.ProfileFingerprint)
                return false; // Idempotent acknowledgement.
            if (current.State != Outcome.Planned)
                throw new InvalidOperationException(
                    "Current branch is already bound.");
            foreach (Branch previous in branches)
                if (previous.FirmwareSessionId == live.SessionId)
                    throw new InvalidOperationException(
                        "A firmware session cannot be reused by another branch.");
            branches[cursor] = current.With(live.SessionId, live.ProfileId,
                live.ProfileFingerprint, Outcome.Running);
            return true;
        });
    }

    // The original rank session already swept its selected prefix. Mark
    // exactly that first branch complete only after its terminal receipt
    // confirms the same rank session, selected prefix, and bus release.
    internal void RecordOriginExhausted(FirmwareIdentity origin, string state,
        byte activeDepth, byte b0, byte b1, byte b2, bool canReleased,
        bool rmtReleased, bool programmingCleared)
    {
        if (origin == null || !identity.MatchesModule(origin.Part,
                origin.ModuleId, origin.Shuffle) ||
            origin.SessionId != identity.RankSessionId ||
            origin.ProfileId != identity.ProfileId ||
            origin.ProfileFingerprint != identity.ProfileFingerprint ||
            !canReleased || !rmtReleased || !programmingCleared ||
            (activeDepth != 2 && activeDepth != 3) ||
            state != (activeDepth == 3 ? "prefix_exhausted" : "exhausted"))
            throw new InvalidOperationException(
                "Original rank exhaustion is unconfirmed.");
        Mutate(delegate {
            if (found || cursor != 0 || branches.Count == 0)
                throw new InvalidOperationException(
                    "Original rank prefix is not the first branch.");
            Branch first = branches[0];
            if (first.State != Outcome.Planned || first.Depth != activeDepth ||
                first.B0 != b0 || first.B1 != b1 ||
                (activeDepth == 3 && first.B2 != b2))
                throw new InvalidOperationException(
                    "Original rank prefix differs from the plan.");
            branches[0] = first.With(origin.SessionId, origin.ProfileId,
                origin.ProfileFingerprint, Outcome.Exhausted);
            cursor++;
            return true;
        });
    }

    // Only a terminal firmware receipt with released CAN/RMT may advance the
    // host cursor. This never starts the next branch by itself.
    internal void RecordTerminal(FirmwareIdentity live, string state,
        bool pinVerified, bool canReleased, bool rmtReleased,
        bool programmingCleared)
    {
        if (live == null || !identity.MatchesModule(live.Part, live.ModuleId,
                                                    live.Shuffle))
            throw new InvalidOperationException(
                "Live part, module token, or shuffle changed.");
        Mutate(delegate {
            if (found || cursor >= branches.Count ||
                live.SessionId == 0)
                throw new InvalidOperationException("No active branch.");
            Branch current = branches[cursor];
            if (current.State != Outcome.Running ||
                current.FirmwareSessionId != live.SessionId ||
                current.ExecutionProfileId != live.ProfileId ||
                current.ExecutionFingerprint != live.ProfileFingerprint)
                throw new InvalidOperationException(
                    "Terminal reply does not match this branch session.");
            if (!canReleased || !rmtReleased || !programmingCleared)
                throw new InvalidOperationException(
                    "Transport release is unverified.");
            if (state == "found" && pinVerified) {
                branches[cursor] = current.With(live.SessionId,
                    live.ProfileId, live.ProfileFingerprint,
                                                Outcome.Found);
                found = true;
                return true;
            }
            bool exhausted = !pinVerified &&
                (current.Depth == 3 && state == "prefix_exhausted" ||
                 current.Depth == 2 && state == "exhausted");
            if (!exhausted)
                throw new InvalidOperationException(
                    "Branch did not end in verified exhaustion.");
            branches[cursor] = current.With(live.SessionId,
                live.ProfileId, live.ProfileFingerprint,
                                            Outcome.Exhausted);
            cursor++;
            return true;
        });
    }

    private delegate bool Change();

    private void Mutate(Change change)
    {
        lock (gate) {
            using (LockFile(path)) {
                P1BranchPlan onDisk = Read(path, identity);
                if (onDisk.generation != generation)
                    throw new InvalidOperationException(
                        "Branch plan changed in another process; reopen it.");
                var before = new List<Branch>(branches);
                int beforeCursor = cursor;
                bool beforeFound = found;
                uint beforeGeneration = generation;
                try {
                    if (!change()) return;
                    if (generation == UInt32.MaxValue)
                        throw new InvalidOperationException(
                            "Branch plan generation exhausted.");
                    generation++;
                    ValidateState();
                    AtomicWrite(path, Serialize());
                } catch {
                    branches.Clear();
                    branches.AddRange(before);
                    cursor = beforeCursor;
                    found = beforeFound;
                    generation = beforeGeneration;
                    throw;
                }
            }
        }
    }

    private static byte[] CopyCandidates(IList<byte> values, bool allowEmpty,
        string name)
    {
        if (values == null || values.Count > 3 ||
            (!allowEmpty && values.Count == 0))
            throw new ArgumentException("Expected up to three ordered candidates.",
                                        name);
        var result = new byte[values.Count];
        bool[] seen = new bool[100];
        for (int i = 0; i < values.Count; i++) {
            byte candidate = values[i];
            if (candidate > 99 || seen[candidate])
                throw new ArgumentException(
                    "Invalid or repeated prefix candidate.", name);
            seen[candidate] = true;
            result[i] = candidate;
        }
        return result;
    }

    private static List<Branch> BuildBranches(byte[] b0, byte[] b1,
        byte[] b2, bool includeDepth2Fallback)
    {
        var result = new List<Branch>();
        foreach (byte first in b0)
            foreach (byte second in b1)
                foreach (byte third in b2)
                    result.Add(new Branch(3, first, second, third, 0,
                                          "", 0, Outcome.Planned));
        if (includeDepth2Fallback)
            foreach (byte first in b0)
                foreach (byte second in b1)
                    result.Add(new Branch(2, first, second, 0, 0,
                                          "", 0, Outcome.Planned));
        if (result.Count == 0 || result.Count > 36)
            throw new ArgumentException("Invalid bounded branch count.");
        return result;
    }

    private void ValidateState()
    {
        identity.Validate();
        if (generation == 0 || branches.Count == 0 ||
            branches.Count > 36 || cursor < 0 || cursor > branches.Count ||
            (found && cursor == branches.Count))
            throw new InvalidDataException("Invalid branch-plan state.");
        var unique = new HashSet<string>(StringComparer.Ordinal);
        int foundCount = 0;
        for (int i = 0; i < branches.Count; i++) {
            Branch row = branches[i];
            if ((row.Depth != 2 && row.Depth != 3) ||
                row.B0 > 99 || row.B1 > 99 || row.B2 > 99 ||
                row.State > Outcome.Found ||
                (row.Depth == 2 && row.B2 != 0) ||
                (row.State == Outcome.Planned &&
                    (row.FirmwareSessionId != 0 ||
                     row.ExecutionProfileId != "" ||
                     row.ExecutionFingerprint != 0)) ||
                (row.State != Outcome.Planned &&
                    (row.FirmwareSessionId == 0 ||
                     row.ExecutionFingerprint == 0 ||
                     String.IsNullOrEmpty(row.ExecutionProfileId))))
                throw new InvalidDataException("Invalid branch entry.");
            string token = row.Depth + "|" + row.B0 + "|" +
                row.B1 + "|" + row.B2;
            if (!unique.Add(token))
                throw new InvalidDataException("Duplicate branch prefix.");
            if (i < cursor && row.State != Outcome.Exhausted ||
                i > cursor && row.State != Outcome.Planned)
                throw new InvalidDataException("Invalid branch cursor.");
            if (row.State == Outcome.Found) foundCount++;
        }
        if (found ? foundCount != 1 ||
                    branches[cursor].State != Outcome.Found :
                    foundCount != 0 ||
                    cursor < branches.Count &&
                    branches[cursor].State != Outcome.Planned &&
                    branches[cursor].State != Outcome.Running)
            throw new InvalidDataException("Invalid terminal branch state.");
    }

    private byte[] Serialize()
    {
        using (var stream = new MemoryStream()) {
            using (var writer = new BinaryWriter(stream, Encoding.UTF8)) {
                writer.Write(Magic);
                writer.Write(Version);
                writer.Write(generation);
                writer.Write(identity.Part);
                writer.Write(identity.ModuleId);
                writer.Write(identity.RankSessionId);
                writer.Write(identity.ProfileId);
                writer.Write(identity.ProfileFingerprint);
                writer.Write(identity.Shuffle);
                writer.Write(cursor);
                writer.Write(found);
                writer.Write((byte)branches.Count);
                foreach (Branch row in branches) {
                    writer.Write(row.Depth);
                    writer.Write(row.B0);
                    writer.Write(row.B1);
                    writer.Write(row.B2);
                    writer.Write(row.FirmwareSessionId);
                    writer.Write(row.ExecutionProfileId);
                    writer.Write(row.ExecutionFingerprint);
                    writer.Write((byte)row.State);
                }
                writer.Flush();
                return ProtectedData.Protect(stream.ToArray(), Entropy,
                                             DataProtectionScope.CurrentUser);
            }
        }
    }

    private static P1BranchPlan Read(string target, Identity expected)
    {
        if (!File.Exists(target))
            throw new FileNotFoundException("No P1 branch plan.", target);
        byte[] plain;
        try {
            plain = ProtectedData.Unprotect(File.ReadAllBytes(target),
                                            Entropy,
                                            DataProtectionScope.CurrentUser);
        } catch (CryptographicException ex) {
            throw new InvalidDataException("P1 branch plan is corrupt.", ex);
        }
        using (var stream = new MemoryStream(plain))
        using (var reader = new BinaryReader(stream, Encoding.UTF8)) {
            try {
                if (reader.ReadUInt32() != Magic ||
                    reader.ReadByte() != Version)
                    throw new InvalidDataException(
                        "Unknown P1 branch-plan format.");
                uint generation = reader.ReadUInt32();
                uint part = reader.ReadUInt32();
                string module = reader.ReadString();
                uint rankSession = reader.ReadUInt32();
                string profile = reader.ReadString();
                uint fingerprint = reader.ReadUInt32();
                byte[] shuffle = reader.ReadBytes(6);
                var stored = new Identity(part, module, rankSession,
                                          profile, fingerprint, shuffle);
                if (!stored.Matches(expected))
                    throw new InvalidDataException(
                        "Branch plan module/session/profile changed.");
                int cursor = reader.ReadInt32();
                bool found = reader.ReadBoolean();
                int count = reader.ReadByte();
                if (count < 1 || count > 36)
                    throw new InvalidDataException(
                        "Invalid branch-plan length.");
                var branches = new List<Branch>(count);
                for (int i = 0; i < count; i++) {
                    branches.Add(new Branch(reader.ReadByte(),
                        reader.ReadByte(), reader.ReadByte(),
                        reader.ReadByte(), reader.ReadUInt32(),
                        reader.ReadString(), reader.ReadUInt32(),
                        (Outcome)reader.ReadByte()));
                }
                if (stream.Position != stream.Length)
                    throw new InvalidDataException(
                        "Trailing branch-plan data.");
                return new P1BranchPlan(target, stored, branches, cursor,
                                        found, generation);
            } catch (EndOfStreamException ex) {
                throw new InvalidDataException(
                    "Truncated P1 branch plan.", ex);
            }
        }
    }

    private void WriteNew()
    {
        if (File.Exists(path))
            throw new InvalidOperationException(
                "A branch plan already exists for this rank session.");
        AtomicWrite(path, Serialize());
    }

    private static FileStream LockFile(string target)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(target));
        return new FileStream(target + ".lock", FileMode.OpenOrCreate,
            FileAccess.ReadWrite, FileShare.None);
    }

    private static void AtomicWrite(string target, byte[] data)
    {
        string temp = target + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try {
            using (var file = new FileStream(temp, FileMode.CreateNew,
                FileAccess.Write, FileShare.None, 4096,
                FileOptions.WriteThrough)) {
                file.Write(data, 0, data.Length);
                file.Flush(true);
            }
            if (File.Exists(target))
                File.Replace(temp, target, target + ".bak", true);
            else
                File.Move(temp, target);
        } finally {
            if (File.Exists(temp)) File.Delete(temp);
        }
    }
}
