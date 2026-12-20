using System;
using System.Collections.Generic;
using System.IO;

internal static class CemModuleIdentityTests
{
    private static void Check(bool value, string message)
    {
        if (!value) throw new Exception(message);
    }

    private static bool Throws<T>(Action action) where T : Exception
    {
        try { action(); return false; }
        catch (T) { return true; }
    }

    public static void Main()
    {
        var candidate = new Dictionary<string, object> {
            {"op", "p2identify"}, {"part", 12345678u}, {"error", ""},
            {"serialCandidate", "000005524163"},
            {"serialSource", "unverified_50_96"},
            {"identityConfidence", "candidate"},
            {"hardwareSerial", ""}
        };
        Check(CemModuleIdentity.TokenFromReply(candidate) == "",
            "A 50 96 candidate must not become a checkpoint key.");
        Check(CemModuleIdentity.SelectNewToken(candidate, "MANUAL-UNIT-01") ==
            "MANUAL-UNIT-01", "Keep the physical module label.");
        candidate["hardwareSerial"] = "000005524163";
        Check(CemModuleIdentity.TokenFromReply(candidate) == "",
            "A candidate source cannot claim a verified serial.");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.RequireMatch(candidate, "SN1000005524163");
        }), "Serial-keyed resume must fail closed on unverified evidence.");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.SelectNewToken(candidate, "SN1000005524163");
        }), "User labels must not occupy the reserved SN1 namespace.");

        var fingerprint = new Dictionary<string, object>(candidate);
        fingerprint["identityConfidence"] = "fingerprint";
        fingerprint["identitySource"] = "unverified_50_96";
        fingerprint["identityRepeatConfirmed"] = true;
        fingerprint["identityFingerprint"] = "ID1000005524163";
        Check(CemModuleIdentity.FingerprintFromReply(fingerprint) ==
            "ID1000005524163", "Two-repeat fingerprint token format.");
        fingerprint["connMode"] = "obd2";
        Check(CemModuleIdentity.FingerprintFromReply(fingerprint) ==
            "ID1000005524163", "OBD2 P2 Identify uses the same observed ID1 evidence.");
        var p1Obd = new Dictionary<string, object>(fingerprint);
        p1Obd["op"] = "p1identify";
        Check(CemModuleIdentity.FingerprintFromReply(p1Obd) ==
            "ID1000005524163", "OBD2 P1 Identify uses the same observed ID1 evidence.");
        CemModuleIdentity.RequireMatch(p1Obd, "ID1000005524163");
        Check(!CemModuleIdentity.IsFingerprintToken("ID1000000000000") &&
              !CemModuleIdentity.IsSerialToken("SN1000000000000"),
            "All-zero observed identities are invalid.");
        Check(!CemModuleIdentity.IsFingerprintToken("ID1000005524163\n"),
            "A trailing line break cannot extend a firmware identity token.");
        Check(CemModuleIdentity.SelectNewToken(fingerprint,
            "MANUAL-UNIT-01") == "ID1000005524163",
            "Use a confirmed raw fingerprint for new module archives.");
        string freshSession = CemModuleIdentity.FreshP2RequestLabel("");
        Check(CemModuleIdentity.CanStartFreshP2(" ") &&
              CemModuleIdentity.IsGeneratedFallback(freshSession) &&
              freshSession.Length == 17 &&
              CemModuleIdentity.SelectNewToken(fingerprint, freshSession) ==
                  "ID1000005524163",
            "Blank fresh Start creates a session token that a repeated ID1 can replace.");
        Check(CemModuleIdentity.CanStartFreshP2("shop-cem-unit-001") &&
              CemModuleIdentity.FreshP2RequestLabel("shop-cem-unit-001") ==
                  "SHOP-CEM-UNIT-001",
            "A physical label remains an explicit fresh-start choice.");
        Check(!CemModuleIdentity.CanStartFreshP2(freshSession) &&
              !CemModuleIdentity.CanStartFreshP2("ID1000005524163") &&
              !CemModuleIdentity.CanStartFreshP2("SHORT") &&
              Throws<ArgumentException>(delegate {
                  CemModuleIdentity.FreshP2RequestLabel(freshSession);
              }),
            "Generated and firmware-reserved tokens cannot masquerade as operator labels.");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.RequireMatch(candidate, freshSession);
        }), "An unpromoted fresh session token cannot resume.");
        CemModuleIdentity.RequireMatch(fingerprint, "ID1000005524163");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.RequireMatch(fingerprint, "ID1000007542510");
        }), "Same-part different fingerprint must not resume.");
        fingerprint["identityRepeatConfirmed"] = false;
        Check(CemModuleIdentity.FingerprintFromReply(fingerprint) == "",
            "One observed reply is insufficient for an ID1 key.");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.RequireMatch(fingerprint, "ID1000005524163");
        }), "ID1 resume must fail closed if the repeat is unavailable.");

        var verified = new Dictionary<string, object>(candidate);
        verified["identityConfidence"] = "verified_serial";
        verified["serialSource"] = "verified_bootloader_serial";
        Check(CemModuleIdentity.TokenFromReply(verified) ==
            "SN1000005524163", "Verified serial token format.");
        CemModuleIdentity.RequireMatch(verified, "SN1000005524163");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.RequireMatch(verified, "SN1000007542510");
        }), "Same-part different serial must not resume.");
        verified["hardwareSerial"] = "000000000000";
        Check(CemModuleIdentity.TokenFromReply(verified) == "",
            "All-zero serial is invalid.");
        Check(Throws<InvalidDataException>(delegate {
            CemModuleIdentity.RequireMatch(verified, "SN1BAD");
        }), "Malformed reserved token must fail closed.");
        CemModuleIdentity.RequireMatch(candidate, "LEGACY-MODULE-01");
        Check(CemModuleIdentity.IsGeneratedFallback(
                ModuleSessionPaths.NewAutomaticP1ModuleToken(1)) &&
              CemModuleIdentity.IsGeneratedFallback(
                ModuleSessionPaths.NewAutomaticP2ModuleToken()) &&
              CemModuleIdentity.IsGeneratedFallback("P1-1Z141Z31Z141Z3") &&
              CemModuleIdentity.IsGeneratedFallback("P1-123456-ABCD") &&
              CemModuleIdentity.IsGeneratedFallback("P1-ABCDEF01234567") &&
              CemModuleIdentity.IsGeneratedFallback("P2-123ABCD-00XYZ1") &&
              CemModuleIdentity.IsGeneratedFallback("P1-0012345678-001"),
            "Current and older automatic session labels are reserved.");
        Check(!CemModuleIdentity.IsGeneratedFallback("SHOP-CEM-A") &&
              !CemModuleIdentity.IsGeneratedFallback("P1-1Z141Z31Z141Z!") &&
              !CemModuleIdentity.IsGeneratedFallback("ID1000005524163"),
            "Operator labels and observed fingerprints remain resumable.");
        Check(Throws<InvalidOperationException>(delegate {
            CemModuleIdentity.RequireMatch(candidate,
                "P1-123456ABCDEF12");
        }), "An automatic fallback label cannot silently resume.");
        Console.WriteLine("CemModuleIdentityTests passed");
    }
}
