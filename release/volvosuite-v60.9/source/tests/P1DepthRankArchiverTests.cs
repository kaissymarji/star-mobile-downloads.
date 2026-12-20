using System;
using System.Collections.Generic;
using System.IO;

internal static class P1DepthRankArchiverTests
{
    private static int checks;
    private static void Check(bool ok, string message)
    {
        checks++;
        if (!ok) throw new Exception(message);
    }

    public static void Main()
    {
        string root = Path.Combine(Path.GetTempPath(), "p1-rank-pages-" +
            Guid.NewGuid().ToString("N"));
        try {
            var history = new ModuleHistory(root);
            var archive = new P1DepthRankArchiver(history);
            var status = new Dictionary<string, object> {
                {"op", "p1depthstatus"}, {"platform", "p1"},
                {"part", 12345678}, {"moduleId", "UNIT-X"},
                {"sessionId", 29}, {"profileId", "P1-DEPTH-V1"},
                {"profileFingerprint", 77},
                {"shuffleConfirmed", true},
                {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
                {"rankPosition", 1}, {"rankCompletedCells", 0},
                {"rankEvidenceMask", 1}
            };
            int queries = 0;
            Func<uint, int, int, Dictionary<string, object>> fetch =
                delegate(uint session, int position, int page) {
                    queries++;
                    return new Dictionary<string, object> {
                        {"op", "p1depthrankpage"}, {"platform", "p1"},
                        {"part", 12345678}, {"moduleId", "UNIT-X"},
                        {"sessionId", session}, {"profileId", "P1-DEPTH-V1"},
                        {"profileFingerprint", 77}, {"position", position},
                        {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
                        {"page", page}, {"checkpointGeneration", 1},
                        {"available", true},
                        {"rows", new object[] { Row(0), Row(1), Row(2),
                            Row(3), Row(4) }}
                    };
                };
            Check(archive.Poll(status, fetch) == 5 && queries == 5,
                "one poll reads at most five completed firmware pages");
            Check(archive.Poll(status, fetch) == 5 && queries == 10,
                "later poll continues without re-querying archived pages");
            Check(File.Exists(Path.Combine(ModuleSessionPaths.ForSession(root,
                    "p1", "12345678", "UNIT-X", "P1-DEPTH-V1", 77,
                    "29"), "rank-p0-g1-page0.dpapi")),
                "rank evidence is keyed to firmware module/profile/session");
            status["rankPosition"] = 0;
            status["rankCompletedCells"] = 0;
            Check(archive.Poll(status, fetch) == 0 && queries == 10,
                "unfinished rank position never triggers page fetch");
            status["rankPosition"] = 1;
            status["rankEvidenceMask"] = 0;
            var restoredSelection = new P1DepthRankArchiver(history);
            Check(restoredSelection.Poll(status, fetch) == 0 && queries == 10 &&
                restoredSelection.MissingPages == 0,
                "restored selection without RAM scores does not report missing pages");
            status["rankEvidenceMask"] = 1;
            bool wrongPageRejected = false;
            try { new P1DepthRankArchiver(history).Poll(status,
                delegate(uint session, int position, int page) {
                    var wrong = fetch(session, position, page);
                    wrong["moduleId"] = "OTHER-CEM";
                    return wrong;
                }); }
            catch (InvalidOperationException) { wrongPageRejected = true; }
            Check(wrongPageRejected,
                "reply from another physical module cannot enter archive");
            bool wrongOrderRejected = false;
            try { new P1DepthRankArchiver(history).Poll(status,
                delegate(uint session, int position, int page) {
                    var wrong = fetch(session, position, page);
                    wrong["shuffle"] = new object[] { 0, 1, 2, 3, 4, 5 };
                    return wrong;
                }); }
            catch (InvalidOperationException) { wrongOrderRejected = true; }
            Check(wrongOrderRejected,
                "rank page byte order must match the confirmed firmware status");
            var afterReboot = new P1DepthRankArchiver(history);
            int afterRebootQueries = 0;
            int archivedAfterLoss = afterReboot.Poll(status,
                delegate(uint session, int position, int page) {
                    afterRebootQueries++;
                    var result = fetch(session, position, page);
                    if (page == 0) result["available"] = false;
                    return result;
                });
            Check(archivedAfterLoss == 4 && afterRebootQueries == 5 &&
                afterReboot.MissingPages == 1,
                "lost ESP RAM page is reported without blocking later pages");
            // P1B7 re-ranks B1 under each selected B0 root in one firmware
            // session. Each parent must get its own archive pages.
            var treeStatus = new Dictionary<string, object>(status);
            treeStatus["rankPosition"] = 2;
            treeStatus["rankEvidenceMask"] = 2;
            treeStatus["rankRunGeneration"] = new object[] { 12u, 101u, 0u };
            treeStatus["rankRunSeed"] = new object[] { 120u, 201u, 0u };
            treeStatus["rankPrefix"] = new object[] {
                new object[] { 0, 0 }, new object[] { 15, 0 },
                new object[] { 0, 0 }
            };
            var treeArchive = new P1DepthRankArchiver(history);
            Func<uint, int, int, uint, uint, Dictionary<string, object>>
                treeFetch = delegate(uint session, int position, int page,
                                     uint generation, uint seed) {
                    var parent = (System.Collections.IList)
                        ((System.Collections.IList)treeStatus["rankPrefix"])[position];
                    return new Dictionary<string, object> {
                        {"op", "p1depthrankpage"}, {"platform", "p1"},
                        {"part", 12345678}, {"moduleId", "UNIT-X"},
                        {"sessionId", session},
                        {"profileId", "P1-DEPTH-V1"},
                        {"profileFingerprint", 77}, {"position", position},
                        {"shuffle", new object[] { 2, 4, 5, 0, 3, 1 }},
                        {"page", page}, {"checkpointGeneration", 200u},
                        {"rankRunGeneration", generation},
                        {"rankRunSeed", seed},
                        {"rankPrefix", new object[] { parent[0], parent[1] }},
                        {"available", true},
                        {"rows", new object[] { Row(page * 5), Row(page * 5 + 1),
                            Row(page * 5 + 2), Row(page * 5 + 3),
                            Row(page * 5 + 4) }}
                    };
                };
            Check(treeArchive.Poll(treeStatus, treeFetch) == 5,
                "first B1 parent pages are archived");
            treeStatus["rankRunGeneration"] = new object[] { 12u, 102u, 0u };
            treeStatus["rankRunSeed"] = new object[] { 120u, 202u, 0u };
            treeStatus["rankPrefix"] = new object[] {
                new object[] { 0, 0 }, new object[] { 39, 0 },
                new object[] { 0, 0 }
            };
            Check(treeArchive.Poll(treeStatus, treeFetch) == 5,
                "second B1 parent is not suppressed by first parent's key");
            string treeFolder = ModuleSessionPaths.ForSession(root, "p1",
                "12345678", "UNIT-X", "P1-DEPTH-V1", 77, "29");
            Check(File.Exists(Path.Combine(treeFolder,
                    "rank-p1-run101-seed201-b1500-page0.dpapi")) &&
                File.Exists(Path.Combine(treeFolder,
                    "rank-p1-run102-seed202-b3900-page0.dpapi")),
                "different B1 parents have distinct encrypted files");
            treeStatus["rankRunGeneration"] = new object[] { 12u, 103u, 0u };
            treeStatus["rankRunSeed"] = new object[] { 120u, 203u, 0u };
            treeStatus["rankPrefix"] = new object[] {
                new object[] { 0, 0 }, new object[] { 64, 0 },
                new object[] { 0, 0 }
            };
            int missingBeforeChange = treeArchive.MissingPages;
            Check(treeArchive.Poll(treeStatus,
                    delegate(uint session, int position, int page,
                             uint generation, uint seed) {
                        return new Dictionary<string, object> {
                            {"available", false}, {"contextChanged", true}
                        };
                    }) == 0 &&
                treeArchive.MissingPages == missingBeforeChange,
                "parent change during USB query is retried without marking loss");
            Check(treeArchive.Poll(treeStatus,
                    delegate(uint session, int position, int page,
                             uint generation, uint seed) {
                        var wrong = treeFetch(session, position, page,
                            generation, seed);
                        wrong["rankPrefix"] = new object[] { 39, 0 };
                        return wrong;
                    }) == 0 &&
                treeArchive.MissingPages == missingBeforeChange,
                "available page from another parent is never archived");
            Check(treeArchive.Poll(treeStatus, treeFetch) == 5,
                "new parent pages remain fetchable after a context race");
            status["part"] = 87654321;
            int changedPartQueries = 0;
            int changedPartPages = archive.Poll(status,
                delegate(uint session, int position, int page) {
                    changedPartQueries++;
                    var changed = fetch(session, position, page);
                    changed["part"] = 87654321;
                    return changed;
                });
            Check(changedPartPages == 5 && changedPartQueries == 5 &&
                File.Exists(Path.Combine(ModuleSessionPaths.ForSession(root,
                    "p1", "87654321", "UNIT-X", "P1-DEPTH-V1", 77,
                    "29"), "rank-p0-g1-page0.dpapi")),
                "same session/module/profile on another part fetches its own pages");
        } finally {
            if (Directory.Exists(root)) Directory.Delete(root, true);
        }
        Console.WriteLine("P1 rank archive checks passed: " + checks);
    }

    private static Dictionary<string, object> Row(int candidate)
    {
        return new Dictionary<string, object> {
            {"candidate", candidate},
            {"blockScoresUs", new object[] { 0.1, 0.2, 0.3, 0.4 }},
            {"complete", true}
        };
    }
}
