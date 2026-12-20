using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

// Host-path policy for ModuleHistory. A path hash is an index only; exact
// embedded checkpoint metadata must still match
// before resuming, because a part number alone is not a physical-unit ID.
internal static class ModuleSessionPaths
{
    private const string Base36Digits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

    private static string Base36(uint value)
    {
        char[] text = new char[7];
        for (int digit = 6; digit >= 0; --digit) {
            text[digit] = Base36Digits[(int)(value % 36u)];
            value /= 36u;
        }
        return new string(text);
    }

    // A new P2 search needs a fresh physical-unit/session token. The part
    // number is kept separately in the profile key because it is not unique
    // across CEMs.
    internal static string NewAutomaticP2ModuleToken()
    {
        return "P2-" + Guid.NewGuid().ToString("N").Substring(0, 14)
            .ToUpperInvariant();
    }

    internal static string NewAutomaticP1ModuleToken(uint electronicPart)
    {
        if (electronicPart == 0)
            throw new ArgumentException("A live nonzero P1 part is required.",
                "electronicPart");
        uint nonce = UInt32.Parse(Guid.NewGuid().ToString("N").Substring(0, 8),
            NumberStyles.HexNumber, CultureInfo.InvariantCulture);
        return "P1-" + Base36(electronicPart) + Base36(nonce);
    }

    private static string Token(string value, int max, string name)
    {
        if (String.IsNullOrEmpty(value) || value.Length > max ||
            !Regex.IsMatch(value, "^[A-Za-z0-9_-]+$"))
            throw new ArgumentException("Invalid " + name + ".", name);
        return value;
    }

    internal static string ForSession(string dataRoot, string platform,
        string liveIdentity, string moduleId, string profileId,
        uint profileFingerprint, string sessionId)
    {
        if (String.IsNullOrWhiteSpace(dataRoot))
            throw new ArgumentException("Data root is required.", "dataRoot");
        if (platform != "p1" && platform != "p2" && platform != "p3")
            throw new ArgumentException("Invalid platform.", "platform");
        if (platform == "p3") {
            if (liveIdentity == null || liveIdentity.Length != 17 ||
                !Regex.IsMatch(liveIdentity, "^[A-Z0-9]{17}$"))
                throw new ArgumentException("Invalid VIN.", "liveIdentity");
        } else {
            uint parsed;
            if (liveIdentity == null ||
                !Regex.IsMatch(liveIdentity, "^[1-9][0-9]{0,9}$") ||
                !UInt32.TryParse(liveIdentity, NumberStyles.None,
                    CultureInfo.InvariantCulture, out parsed) || parsed == 0)
                throw new ArgumentException("Invalid electronic part.",
                    "liveIdentity");
        }
        Token(moduleId, 17, "moduleId");
        Token(profileId, 16, "profileId");
        Token(sessionId, 32, "sessionId");
        if (profileFingerprint == 0)
            throw new ArgumentException("Invalid profile fingerprint.",
                "profileFingerprint");
        string canonical = String.Join("|", new string[] { platform,
            liveIdentity, moduleId, profileId,
            profileFingerprint.ToString("X8"), sessionId });
        byte[] digest;
        using (SHA256 sha = SHA256.Create())
            digest = sha.ComputeHash(Encoding.UTF8.GetBytes(canonical));
        var hex = new StringBuilder(digest.Length * 2);
        foreach (byte value in digest) hex.Append(value.ToString("x2"));
        // The first 128 SHA-256 bits keep the path below Win32's legacy
        // MAX_PATH even with atomic temporary filenames under LocalAppData.
        return Path.Combine(dataRoot, "module-history", "p",
            profileId, hex.ToString(0, 32), sessionId);
    }
}

// ID1 binds a session to two matching, clean 50 96 observations. It is a
// physical fingerprint, not a verified serial or a proof of uniqueness.
// SN1 is reserved for a future independently verified hardware serial.
internal static class CemModuleIdentity
{
    private static bool ValidP2OperatorLabel(string value)
    {
        return value != null && value.Length == 17 &&
            Regex.IsMatch(value, "^[A-Z0-9_-]{17}\\z",
                RegexOptions.CultureInvariant) &&
            !HasReservedIdentityPrefix(value) &&
            !IsGeneratedFallback(value);
    }

    // An empty fresh-start field creates a new session token. It must never
    // be presented as an operator's physical-module label or used for Resume.
    internal static bool CanStartFreshP2(string input)
    {
        string value = (input ?? "").Trim().ToUpperInvariant();
        return value.Length == 0 || ValidP2OperatorLabel(value);
    }

    internal static string FreshP2RequestLabel(string input)
    {
        string value = (input ?? "").Trim().ToUpperInvariant();
        if (value.Length == 0)
            return ModuleSessionPaths.NewAutomaticP2ModuleToken();
        if (!ValidP2OperatorLabel(value))
            throw new ArgumentException(
                "Enter a 17-character physical-module label; ID1, SN1 and automatic session tokens are reserved.",
                "input");
        return value;
    }

    // These exact shapes were issued automatically by current or older
    // firmware/hosts. They identify a session, not a labeled physical unit.
    // Reserve the shapes so an operator can use a distinct physical label.
    internal static bool IsGeneratedFallback(string value)
    {
        if (String.IsNullOrEmpty(value)) return false;
        return Regex.IsMatch(value,
                @"\A(?:P1-[0-9]{6}-[0-9A-F]{4}|P1-[0-9A-Z]{14}|P1-[0-9]{10}-001|P2-[0-9A-Z]{7}-[0-9A-Z]{6}|P2-[0-9A-F]{14})\z",
                RegexOptions.CultureInvariant);
    }

    internal static bool IsSerialToken(string value)
    {
        return value != null && value.Length == 15 &&
            Regex.IsMatch(value, "^SN1[0-9]{12}\\z", RegexOptions.CultureInvariant) &&
            value.Substring(3) != "000000000000";
    }

    internal static bool IsFingerprintToken(string value)
    {
        return value != null && value.Length == 15 &&
            Regex.IsMatch(value, "^ID1[0-9]{12}\\z", RegexOptions.CultureInvariant) &&
            value.Substring(3) != "000000000000";
    }

    internal static bool HasReservedIdentityPrefix(string value)
    {
        return value != null && (value.StartsWith("SN1",
            StringComparison.Ordinal) || value.StartsWith("ID1",
            StringComparison.Ordinal));
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) &&
            value != null ? Convert.ToString(value,
                CultureInfo.InvariantCulture) : "";
    }

    internal static string TokenFromReply(Dictionary<string, object> row)
    {
        if (Text(row, "error").Length != 0 ||
            Text(row, "identityConfidence") != "verified_serial" ||
            Text(row, "serialSource") != "verified_bootloader_serial") return "";
        string serial = Text(row, "hardwareSerial");
        uint part;
        if (!Regex.IsMatch(serial, "^[0-9]{12}$",
                RegexOptions.CultureInvariant) ||
            serial == "000000000000" ||
            !UInt32.TryParse(Text(row, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0)
            return "";
        return "SN1" + serial;
    }

    internal static string FingerprintFromReply(
        Dictionary<string, object> row)
    {
        if (Text(row, "error").Length != 0 ||
            Text(row, "identityConfidence") != "fingerprint" ||
            Text(row, "identitySource") != "unverified_50_96" ||
            Text(row, "identityRepeatConfirmed") != "True") return "";
        string fingerprint = Text(row, "identityFingerprint");
        string raw = Text(row, "serialCandidate");
        uint part;
        if (!IsFingerprintToken(fingerprint) ||
            fingerprint.Substring(3) != raw ||
            !UInt32.TryParse(Text(row, "part"), NumberStyles.None,
                CultureInfo.InvariantCulture, out part) || part == 0)
            return "";
        return fingerprint;
    }

    internal static string SelectNewToken(Dictionary<string, object> identify,
        string legacyOrAutomaticToken)
    {
        string serialToken = TokenFromReply(identify);
        if (serialToken.Length != 0) return serialToken;
        string fingerprint = FingerprintFromReply(identify);
        if (fingerprint.Length != 0) return fingerprint;
        if (HasReservedIdentityPrefix(legacyOrAutomaticToken))
            throw new InvalidOperationException(
                "SN1 and ID1 are reserved for ESP-confirmed module identities.");
        return legacyOrAutomaticToken;
    }

    internal static void RequireMatch(Dictionary<string, object> freshIdentify,
        string savedModule)
    {
        if (IsGeneratedFallback(savedModule))
            throw new InvalidOperationException(
                "This checkpoint has an automatic session label, not a physical-module label. Start a fresh search with an operator label for this CEM.");
        if (!HasReservedIdentityPrefix(savedModule)) return;
        if (IsFingerprintToken(savedModule)) {
            string liveFingerprint = FingerprintFromReply(freshIdentify);
            if (liveFingerprint.Length == 0)
                throw new InvalidOperationException(
                    "The ESP could not repeat this CEM's live 50 96 fingerprint; resume was blocked.");
            if (!String.Equals(liveFingerprint, savedModule,
                    StringComparison.Ordinal))
                throw new InvalidOperationException(
                    "The connected CEM's observed fingerprint differs from the saved checkpoint; resume was blocked.");
            return;
        }
        if (!IsSerialToken(savedModule))
            throw new InvalidDataException(
                "The saved module identity token is malformed.");
        string live = TokenFromReply(freshIdentify);
        if (live.Length == 0)
            throw new InvalidOperationException(
                "The ESP could not confirm this CEM's live hardware serial; serial-backed resume was blocked.");
        if (!String.Equals(live, savedModule, StringComparison.Ordinal))
            throw new InvalidOperationException(
                "The connected CEM's hardware serial differs from the saved checkpoint; resume was blocked.");
    }
}
