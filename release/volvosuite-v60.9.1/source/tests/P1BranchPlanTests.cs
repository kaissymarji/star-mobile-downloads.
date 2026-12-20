using System;
using System.IO;

internal static class P1BranchPlanTests
{
    private static int checks;

    private static void Check(bool condition, string message)
    {
        checks++;
        if (!condition) throw new Exception(message);
    }

    private static void Reject(Action action, string message)
    {
        bool rejected = false;
        try { action(); }
        catch (ArgumentException) { rejected = true; }
        catch (InvalidOperationException) { rejected = true; }
        catch (InvalidDataException) { rejected = true; }
        catch (FileNotFoundException) { rejected = true; }
        Check(rejected, message);
    }

    private static P1BranchPlan.FirmwareIdentity Live(uint part,
        string module, uint session, string profile, uint fingerprint)
    {
        return new P1BranchPlan.FirmwareIdentity(part, module, session,
            profile, fingerprint, new byte[] { 0, 1, 2, 3, 4, 5 });
    }

    public static void Main()
    {
        string root = Path.Combine(Path.GetTempPath(), "p1-branches-" +
                                   Guid.NewGuid().ToString("N"));
        try {
            byte[] shuffle = { 0, 1, 2, 3, 4, 5 };
            var key = new P1BranchPlan.Identity(1001, "PHYSICAL_A", 41,
                                                "P1-DEPTH-S2", 77, shuffle);
            var plan = P1BranchPlan.Create(root, key,
                new byte[] { 15, 16 }, new byte[] { 54 },
                new byte[] { 1, 2 }, true);
            Check(File.Exists(plan.FilePath) && plan.BranchCount == 6 &&
                  plan.Cursor == 0 && !plan.Complete,
                  "atomic keyed plan created with bounded branches");
            Check(plan.BranchAt(0).Depth == 3 &&
                  plan.BranchAt(0).B0 == 15 &&
                  plan.BranchAt(0).B1 == 54 &&
                  plan.BranchAt(0).B2 == 1 &&
                  plan.BranchAt(1).B2 == 2 &&
                  plan.BranchAt(2).B0 == 16 &&
                  plan.BranchAt(4).Depth == 2 &&
                  plan.BranchAt(4).B0 == 15 &&
                  plan.BranchAt(5).B0 == 16,
                  "ranked depth-three combinations precede depth-two fallback");
            Check(P1BranchPlan.Open(root, key).BranchCount == 6,
                  "plan survives host restart");
            Reject(delegate {
                P1BranchPlan.Create(root, key,
                    new byte[] { 15 }, new byte[] { 54 },
                    new byte[] { 1 }, false);
            }, "creating same session cannot reset cursor");
            var otherPhysical = new P1BranchPlan.Identity(1001, "PHYSICAL_B",
                41, "P1-DEPTH-S2", 77, shuffle);
            var otherSession = new P1BranchPlan.Identity(1001, "PHYSICAL_A",
                42, "P1-DEPTH-S2", 77, shuffle);
            var otherProfile = new P1BranchPlan.Identity(1001, "PHYSICAL_A",
                41, "P1-DEPTH-S3", 77, shuffle);
            Check(plan.FilePath != Path.Combine(otherPhysical.Folder(root),
                    "p1-branch-plan.dpapi") &&
                  plan.FilePath != Path.Combine(otherSession.Folder(root),
                    "p1-branch-plan.dpapi") &&
                  plan.FilePath != Path.Combine(otherProfile.Folder(root),
                    "p1-branch-plan.dpapi"),
                  "module, session and profile have separate paths");
            Reject(delegate { P1BranchPlan.Open(root, otherPhysical); },
                   "same-part second physical unit has no matching plan");
            var wrongShuffle = new P1BranchPlan.Identity(1001,
                "PHYSICAL_A", 41, "P1-DEPTH-S2", 77,
                new byte[] { 1, 0, 2, 3, 4, 5 });
            Reject(delegate { P1BranchPlan.Open(root, wrongShuffle); },
                   "same path rejects different byte order");

            plan.BindCurrent(Live(1001, "PHYSICAL_A", 7001,
                                  "P1-BRANCH-S1", 901));
            var resumed = P1BranchPlan.Open(root, key);
            Check(resumed.Current.State == P1BranchPlan.Outcome.Running &&
                  resumed.Current.FirmwareSessionId == 7001,
                  "bound branch session survives restart");
            Reject(delegate { plan.BindCurrent(Live(1001, "PHYSICAL_A",
                7002, "P1-BRANCH-S1", 901)); },
                   "running branch cannot silently switch session");
            Reject(delegate {
                resumed.RecordTerminal(Live(1001, "PHYSICAL_A", 7002,
                    "P1-BRANCH-S1", 901), "prefix_exhausted",
                    false, true, true, true);
            }, "wrong firmware session cannot advance");
            Reject(delegate {
                resumed.RecordTerminal(Live(1001, "PHYSICAL_B", 7001,
                    "P1-BRANCH-S1", 901), "prefix_exhausted",
                    false, true, true, true);
            }, "same-part second module cannot advance");
            Reject(delegate {
                resumed.RecordTerminal(Live(1001, "PHYSICAL_A", 7001,
                    "P1-BRANCH-S2", 901), "prefix_exhausted",
                    false, true, true, true);
            }, "wrong execution profile cannot advance");
            Reject(delegate {
                resumed.RecordTerminal(Live(1001, "PHYSICAL_A", 7001,
                    "P1-BRANCH-S1", 901), "prefix_exhausted",
                    false, true, false, true);
            }, "CAN/RMT must both be released");
            Reject(delegate {
                resumed.RecordTerminal(Live(1001, "PHYSICAL_A", 7001,
                    "P1-BRANCH-S1", 901), "prefix_exhausted",
                    false, true, true, false);
            }, "programming mode must be cleared");
            Reject(delegate {
                resumed.RecordTerminal(Live(1001, "PHYSICAL_A", 7001,
                    "P1-BRANCH-S1", 901), "found",
                    false, true, true, true);
            }, "unverified found cannot complete plan");
            Check(resumed.Cursor == 0 &&
                  P1BranchPlan.Open(root, key).Cursor == 0,
                  "rejected receipts leave durable cursor unchanged");
            resumed.RecordTerminal(Live(1001, "PHYSICAL_A", 7001,
                "P1-BRANCH-S1", 901), "prefix_exhausted",
                                   false, true, true, true);
            Check(P1BranchPlan.Open(root, key).Cursor == 1 &&
                  P1BranchPlan.Open(root, key).BranchAt(0).State ==
                      P1BranchPlan.Outcome.Exhausted,
                  "verified prefix exhaustion advances one branch");
            Reject(delegate { plan.BindCurrent(Live(1001, "PHYSICAL_A",
                7003, "P1-BRANCH-S1", 901)); },
                   "stale object cannot overwrite newer generation");
            var next = P1BranchPlan.Open(root, key);
            Reject(delegate { next.BindCurrent(Live(1001, "PHYSICAL_A",
                7001, "P1-BRANCH-S1", 901)); },
                   "firmware session cannot be reused on next prefix");
            next.BindCurrent(Live(1001, "PHYSICAL_A", 7003,
                "P1-BRANCH-S1", 901));
            next.RecordTerminal(Live(1001, "PHYSICAL_A", 7003,
                "P1-BRANCH-S1", 901), "found", true, true, true, true);
            Check(P1BranchPlan.Open(root, key).Found &&
                  P1BranchPlan.Open(root, key).Complete &&
                  P1BranchPlan.Open(root, key).Cursor == 1,
                  "double-confirmed found closes the host plan");
            Reject(delegate { next.BindCurrent(Live(1001, "PHYSICAL_A",
                7004, "P1-BRANCH-S1", 901)); },
                   "found plan cannot start another branch");

            var shallowKey = new P1BranchPlan.Identity(1002,
                "PHYSICAL_C", 55, "P1-DEPTH-S2", 77, shuffle);
            var shallow = P1BranchPlan.Create(root, shallowKey,
                new byte[] { 15, 16 }, new byte[] { 54 },
                new byte[0], true);
            Check(shallow.BranchCount == 2 &&
                  shallow.Current.Depth == 2,
                  "weak B2 can choose depth-two branches directly");
            shallow.BindCurrent(Live(1002, "PHYSICAL_C", 8001,
                "P1-BRANCH-S2", 902));
            Reject(delegate {
                shallow.RecordTerminal(Live(1002, "PHYSICAL_C", 8001,
                    "P1-BRANCH-S2", 902), "prefix_exhausted",
                    false, true, true, true);
            }, "depth-two branch requires full exhaustion");
            shallow.RecordTerminal(Live(1002, "PHYSICAL_C", 8001,
                "P1-BRANCH-S2", 902), "exhausted", false, true, true,
                true);
            Check(P1BranchPlan.Open(root, shallowKey).Cursor == 1,
                  "depth-two exhaustion advances safely");
            Reject(delegate {
                P1BranchPlan.Create(root,
                    new P1BranchPlan.Identity(0, "PHYSICAL_D", 55,
                        "P1-DEPTH-S2", 77, shuffle),
                    new byte[] { 15 }, new byte[] { 54 },
                    new byte[] { 1 }, false);
            }, "zero live part is rejected without a part allowlist");
            Reject(delegate {
                P1BranchPlan.Create(root, shallowKey,
                    new byte[] { 15, 15 }, new byte[] { 54 },
                    new byte[] { 1 }, false);
            }, "duplicate ranking candidates are rejected");

            byte[] damaged = File.ReadAllBytes(shallow.FilePath);
            damaged[damaged.Length / 2] ^= 0x5a;
            File.WriteAllBytes(shallow.FilePath, damaged);
            Reject(delegate { P1BranchPlan.Open(root, shallowKey); },
                   "corrupt plan cannot be treated as a new plan");
        } finally {
            if (Directory.Exists(root)) Directory.Delete(root, true);
        }
        Console.WriteLine("P1 branch-plan checks passed: " + checks);
    }
}
