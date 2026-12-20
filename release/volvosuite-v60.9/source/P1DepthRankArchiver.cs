using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;

// Fetch only completed on-chip score pages, in small USB batches. No host
// candidate trial is sent; these pages are evidence, not ranking decisions.
internal sealed class P1DepthRankArchiver
{
    private struct RankRun
    {
        internal bool Present;
        internal uint Generation, Seed;
        internal int B0, B1;
    }

    private readonly ModuleHistory history;
    private readonly HashSet<string> archived = new HashSet<string>();
    private readonly HashSet<string> unavailable = new HashSet<string>();

    internal int MissingPages { get { return unavailable.Count; } }

    internal P1DepthRankArchiver(ModuleHistory history)
    {
        if (history == null) throw new ArgumentNullException("history");
        this.history = history;
    }

    internal int Poll(Dictionary<string, object> status,
        Func<uint, int, int, Dictionary<string, object>> fetch)
    {
        if (fetch == null) return 0;
        return Poll(status,
            delegate(uint session, int position, int page,
                     uint generation, uint seed) {
                return fetch(session, position, page);
            });
    }

    // New firmware accepts an expected run generation and seed in the page
    // request. This prevents a page from another B1/B2 parent being archived
    // if the worker advances between the status poll and the USB query.
    internal int Poll(Dictionary<string, object> status,
        Func<uint, int, int, uint, uint,
             Dictionary<string, object>> fetch)
    {
        if (fetch == null || status == null ||
            Text(status, "op") != "p1depthstatus") return 0;
        uint session, part, fingerprint;
        int rankPosition, completedCells, evidenceMask = 0;
        bool hasEvidenceMask = status.ContainsKey("rankEvidenceMask");
        if (hasEvidenceMask &&
            (!Int32.TryParse(Text(status, "rankEvidenceMask"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out evidenceMask) || evidenceMask < 0 || evidenceMask > 7))
            return 0;
        if (!UInt32.TryParse(Text(status, "sessionId"), NumberStyles.None,
                CultureInfo.InvariantCulture, out session) || session == 0 ||
            !UInt32.TryParse(Text(status, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0 ||
            !UInt32.TryParse(Text(status, "profileFingerprint"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out fingerprint) || fingerprint == 0 ||
            !Int32.TryParse(Text(status, "rankPosition"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out rankPosition) || rankPosition < 0 || rankPosition > 3 ||
            !Int32.TryParse(Text(status, "rankCompletedCells"),
                NumberStyles.None, CultureInfo.InvariantCulture,
                out completedCells) || completedCells < 0 ||
            completedCells > 400 ||
            Text(status, "moduleId").Length == 0 ||
            Text(status, "profileId").Length == 0) return 0;
        string activeOrder = ModuleHistory.P1RankOrder(status);
        if (activeOrder.Length == 0 ||
            Text(status, "shuffleConfirmed") != "True") return 0;
        int count = 0;
        int queries = 0;
        for (int position = 0; position < 3; position++) {
            // A restored prefix remains selected in the firmware HUD, but
            // its earlier raw score pages no longer exist in ESP RAM.
            if (hasEvidenceMask && (evidenceMask & (1 << position)) == 0)
                continue;
            bool complete = position < rankPosition ||
                position == rankPosition && completedCells == 400;
            if (!complete) continue;
            RankRun run;
            if (!TryRankRun(status, position, out run)) continue;
            for (int page = 0; page < 20; page++) {
                string key = String.Join("|", new string[] {
                    part.ToString(CultureInfo.InvariantCulture),
                    session.ToString(CultureInfo.InvariantCulture),
                    Text(status, "moduleId"), Text(status, "profileId"),
                    fingerprint.ToString(CultureInfo.InvariantCulture),
                    activeOrder,
                    position.ToString(CultureInfo.InvariantCulture),
                    run.Present ? run.Generation.ToString(
                        CultureInfo.InvariantCulture) : "legacy",
                    run.Present ? run.Seed.ToString(
                        CultureInfo.InvariantCulture) : "legacy",
                    run.Present ? run.B0.ToString(
                        CultureInfo.InvariantCulture) : "legacy",
                    run.Present ? run.B1.ToString(
                        CultureInfo.InvariantCulture) : "legacy",
                    page.ToString(CultureInfo.InvariantCulture) });
                if (archived.Contains(key) || unavailable.Contains(key)) continue;
                if (queries == 5) return count;
                Dictionary<string, object> reply = fetch(session, position,
                    page, run.Generation, run.Seed);
                queries++;
                if (reply == null) continue;
                if (Text(reply, "contextChanged") == "True")
                    return count;
                if (Text(reply, "available") != "True") {
                    unavailable.Add(key); // ESP reported a lost RAM page.
                    continue;
                }
                if (run.Present && !MatchesRun(reply, run))
                    return count;
                if (Text(reply, "sessionId") != session.ToString(
                        CultureInfo.InvariantCulture) ||
                    Text(reply, "part") != part.ToString(
                        CultureInfo.InvariantCulture) ||
                    Text(reply, "moduleId") != Text(status, "moduleId") ||
                    Text(reply, "profileId") != Text(status, "profileId") ||
                    Text(reply, "profileFingerprint") != fingerprint.ToString(
                        CultureInfo.InvariantCulture) ||
                    ModuleHistory.P1RankOrder(reply) != activeOrder ||
                    Text(reply, "position") != position.ToString(
                        CultureInfo.InvariantCulture) ||
                    Text(reply, "page") != page.ToString(
                        CultureInfo.InvariantCulture))
                    throw new InvalidOperationException(
                        "Rank page identity changed during host archive.");
                history.ArchiveP1RankPage(reply);
                archived.Add(key);
                count++;
                if (count == 5) return count;
            }
        }
        return count;
    }

    private static bool TryRankRun(Dictionary<string, object> status,
        int position, out RankRun run)
    {
        run = new RankRun();
        object rawGenerations, rawSeeds, rawPrefixes;
        bool hasGenerations = status.TryGetValue("rankRunGeneration",
            out rawGenerations);
        bool hasSeeds = status.TryGetValue("rankRunSeed", out rawSeeds);
        bool hasPrefixes = status.TryGetValue("rankPrefix", out rawPrefixes);
        bool hasAny = hasGenerations || hasSeeds || hasPrefixes;
        if (!hasAny) return true; // Legacy firmware's position-only archive.
        var generations = rawGenerations as IList;
        var seeds = rawSeeds as IList;
        var prefixes = rawPrefixes as IList;
        if (generations == null || generations.Count != 3 ||
            seeds == null || seeds.Count != 3 ||
            prefixes == null || prefixes.Count != 3) return false;
        var prefix = prefixes[position] as IList;
        uint generation, seed;
        int b0, b1;
        if (prefix == null || prefix.Count != 2 ||
            !UInt32.TryParse(Convert.ToString(generations[position],
                CultureInfo.InvariantCulture), NumberStyles.None,
                CultureInfo.InvariantCulture, out generation) ||
            !UInt32.TryParse(Convert.ToString(seeds[position],
                CultureInfo.InvariantCulture), NumberStyles.None,
                CultureInfo.InvariantCulture, out seed) ||
            !Int32.TryParse(Convert.ToString(prefix[0],
                CultureInfo.InvariantCulture), NumberStyles.None,
                CultureInfo.InvariantCulture, out b0) ||
            !Int32.TryParse(Convert.ToString(prefix[1],
                CultureInfo.InvariantCulture), NumberStyles.None,
                CultureInfo.InvariantCulture, out b1) ||
            generation == 0 || seed == 0 || b0 < 0 || b0 > 99 ||
            b1 < 0 || b1 > 99) return false;
        run.Present = true;
        run.Generation = generation;
        run.Seed = seed;
        run.B0 = b0;
        run.B1 = b1;
        return true;
    }

    private static bool MatchesRun(Dictionary<string, object> reply,
        RankRun run)
    {
        object rawPrefix;
        var prefix = reply.TryGetValue("rankPrefix", out rawPrefix) ?
            rawPrefix as IList : null;
        return prefix != null && prefix.Count == 2 &&
            Text(reply, "rankRunGeneration") == run.Generation.ToString(
                CultureInfo.InvariantCulture) &&
            Text(reply, "rankRunSeed") == run.Seed.ToString(
                CultureInfo.InvariantCulture) &&
            Convert.ToString(prefix[0], CultureInfo.InvariantCulture) ==
                run.B0.ToString(CultureInfo.InvariantCulture) &&
            Convert.ToString(prefix[1], CultureInfo.InvariantCulture) ==
                run.B1.ToString(CultureInfo.InvariantCulture);
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }
}
