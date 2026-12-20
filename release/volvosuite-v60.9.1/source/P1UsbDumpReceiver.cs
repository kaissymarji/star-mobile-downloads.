using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Ports;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

// USB-only P1 memory receiver. A BIN and its provenance report appear together
// only after every transport CRC and the final device SHA-256 have passed.
public sealed class P1UsbDumpResult
{
    public string BinaryPath;
    public string BackupPath;
    public string ReportPath;
    public string Sha256;
    public string Kind;
    public uint Part;
    public int Bytes;
    public string McuPartId;
    // Echoed by the firmware only after the live PIN authorization trial.
    // Empty on older firmware: ModuleHistory then records an unattributed dump.
    public string ModuleLabel;
    public string ProfileId;
    public string ProfileFingerprint;
    public string ReadSessionId;
    public string SecondReadSessionId;
    public string PinSource;
    public string CredentialModuleLabel;
    public string ModuleLabelSource;
}

public static class P1UsbDumpReceiver
{
    private sealed class ReadIdentity
    {
        internal uint Part;
        internal string ModuleLabel;
        internal string ProfileId;
        internal string ProfileFingerprint;
        internal string SessionId;
        internal string PinSource;
        internal string CredentialModuleLabel;
        internal string McuPartId;
    }

    private const int TransportChunk = 512;
    private const int EepromVisibleBytes = 3072;
    private const int EepromPrefixBytes = 1024;
    private const int EepromImageBytes = EepromPrefixBytes + EepromVisibleBytes;
    private const int Flash256Bytes = 262144;
    private const int Flash384Bytes = 393216;
    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();

    private static string NormalizeMcuPartId(string raw)
    {
        string trimmed = (raw ?? "").Trim().ToLowerInvariant();
        if (trimmed == "0x0011" || trimmed == "0x0033" ||
            trimmed == "0xc000" || trimmed == "0xc001" ||
            trimmed == "0xc410" || trimmed == "0xc411")
            return trimmed;
        return "";
    }

    private static bool IsHcs12xMcu(string mcuPartId)
    {
        string norm = NormalizeMcuPartId(mcuPartId);
        return norm == "0xc000" || norm == "0xc001" ||
               norm == "0xc410" || norm == "0xc411";
    }

    private static bool IsHcs12x384Mcu(string mcuPartId)
    {
        string norm = NormalizeMcuPartId(mcuPartId);
        return norm == "0xc410" || norm == "0xc411";
    }

    private static int ExpectedLiveTotal(string kind, string mcuPartId)
    {
        string norm = NormalizeMcuPartId(mcuPartId);
        if (norm.Length == 0)
            throw new InvalidDataException("Unexpected P1 memory read manifest.");
        if (kind == "eeprom")
            return IsHcs12xMcu(norm) ? EepromImageBytes : EepromVisibleBytes;
        return IsHcs12x384Mcu(norm) ? Flash384Bytes : Flash256Bytes;
    }

    public static P1UsbDumpResult Read(SerialPort port, string kind,
        string destinationPath, uint expectedPart, Action<long, long> progress,
        Func<bool> cancelled)
    {
        return Read(port, kind, destinationPath, expectedPart, progress,
            cancelled, null, null);
    }

    public static P1UsbDumpResult Read(SerialPort port, string kind,
        string destinationPath, uint expectedPart, Action<long, long> progress,
        Func<bool> cancelled, Action<byte[]> blockReceived)
    {
        return Read(port, kind, destinationPath, expectedPart, progress,
            cancelled, blockReceived, null);
    }

    public static P1UsbDumpResult Read(SerialPort port, string kind,
        string destinationPath, uint expectedPart, Action<long, long> progress,
        Func<bool> cancelled, Action<byte[]> blockReceived,
        string currentModuleLabel)
    {
        return Read(port, kind, destinationPath, expectedPart, progress,
            cancelled, blockReceived, currentModuleLabel, null);
    }

    // The integrated monitor supplies a data root so the final files use the
    // confirmed hardware-read identity. A user-selected standalone path stays
    // explicit and is still recorded with the same provenance in its report.
    public static P1UsbDumpResult Read(SerialPort port, string kind,
        string destinationPath, uint expectedPart, Action<long, long> progress,
        Func<bool> cancelled, Action<byte[]> blockReceived,
        string currentModuleLabel, string boundDataRoot)
    {
        if (port == null || !port.IsOpen) throw new IOException("ESP USB port is closed.");
        if (kind != "eeprom" && kind != "flash")
            throw new ArgumentException("P1 memory kind must be eeprom or flash.", "kind");
        bool generatedModule = String.IsNullOrWhiteSpace(currentModuleLabel);
        string moduleLabel = SelectCurrentModuleLabel(currentModuleLabel);
        string op = kind == "eeprom" ? "p1readeeprom" : "p1readflash";
        var watch = Stopwatch.StartNew();
        uint firstPart;
        string firstDigest;
        ReadIdentity firstIdentity;
        bool inSessionDouble;
        int logicalTotal;
        byte[] transport = ReadPass(port, kind, op, expectedPart, moduleLabel,
            0, null,
            0, progress, cancelled, blockReceived, out firstPart,
            out firstDigest, out firstIdentity, out inSessionDouble,
            out logicalTotal);
        byte[] first = transport;
        uint secondPart = firstPart;
        string secondDigest;
        ReadIdentity secondIdentity = firstIdentity;
        byte[] second;
        if (inSessionDouble) {
            first = new byte[logicalTotal];
            second = new byte[logicalTotal];
            Buffer.BlockCopy(transport, 0, first, 0, logicalTotal);
            Buffer.BlockCopy(transport, logicalTotal, second, 0, logicalTotal);
            firstDigest = Sha256(first);
            secondDigest = Sha256(second);
        } else {
            bool secondInSession;
            int secondLogicalTotal;
            second = ReadPass(port, kind, op, firstPart, moduleLabel,
                first.Length, firstIdentity.McuPartId,
                first.Length, progress, cancelled, blockReceived, out secondPart,
                out secondDigest, out secondIdentity, out secondInSession,
                out secondLogicalTotal);
            if (secondInSession || secondLogicalTotal != logicalTotal)
                throw new InvalidDataException(
                    "Two P1 read sessions reported different verification modes; no dump was published.");
            ValidateMatchingReadIdentity(firstIdentity, secondIdentity);
        }
        if (firstPart != secondPart || firstDigest != secondDigest ||
            !EqualBytes(first, second))
            throw new InvalidDataException(
                "Two independent P1 hardware reads differ; no dump was published.");
        string publishedPath = String.IsNullOrWhiteSpace(boundDataRoot) ?
            destinationPath : BoundDestination(boundDataRoot, destinationPath,
                firstPart, firstIdentity.ModuleLabel, firstIdentity.ProfileId,
                firstIdentity.ProfileFingerprint, firstIdentity.SessionId);
        var provenance = new Dictionary<string, object> {
            {"module_label", firstIdentity.ModuleLabel},
            {"module_label_source", generatedModule ?
                "host_generated_token" : "host_supplied_token"},
            {"profile_id", firstIdentity.ProfileId},
            {"profile_fingerprint", firstIdentity.ProfileFingerprint},
            {"read_session_id", firstIdentity.SessionId},
            {"second_read_session_id", secondIdentity.SessionId},
            {"pin_source", firstIdentity.PinSource},
            {"credential_module_label", firstIdentity.CredentialModuleLabel},
            {"mcu_part_id", firstIdentity.McuPartId},
            {"verification_mode", inSessionDouble ?
                "in_session_double" : "two_sessions"},
            {"bootloader_sessions", inSessionDouble ? 1 : 2},
            {"hardware_reads", 2},
            {"second_read_same_bootloader_session", inSessionDouble}
        };
        if (inSessionDouble) provenance.Add("transfer_sha256", Sha256(transport));
        P1UsbDumpResult result = PublishVerifiedCore(publishedPath, kind,
            firstPart, first, second, firstDigest,
            watch.Elapsed.TotalSeconds, provenance);
        result.McuPartId = firstIdentity.McuPartId;
        result.ModuleLabel = firstIdentity.ModuleLabel;
        result.ProfileId = firstIdentity.ProfileId;
        result.ProfileFingerprint = firstIdentity.ProfileFingerprint;
        result.ReadSessionId = firstIdentity.SessionId;
        result.SecondReadSessionId = secondIdentity.SessionId;
        result.PinSource = firstIdentity.PinSource;
        result.CredentialModuleLabel = firstIdentity.CredentialModuleLabel;
        result.ModuleLabelSource = generatedModule ?
            "host_generated_token" : "host_supplied_token";
        return result;
    }

    private static void ValidateMatchingReadIdentity(ReadIdentity first,
        ReadIdentity second)
    {
        if (first == null || second == null || first.Part != second.Part ||
            first.ModuleLabel != second.ModuleLabel ||
            first.ProfileId != second.ProfileId ||
            first.ProfileFingerprint != second.ProfileFingerprint ||
            ((!String.IsNullOrEmpty(first.McuPartId) ||
              !String.IsNullOrEmpty(second.McuPartId)) &&
            first.McuPartId != second.McuPartId) ||
            first.SessionId == second.SessionId)
            throw new InvalidDataException(
                "Two P1 read sessions reported different module or memory profiles; no dump was published.");
    }

    private static byte[] ReadPass(SerialPort port, string kind, string op,
        uint expectedPart, string currentModuleLabel,
        int requiredTotal, string requiredMcuPartId,
        int completedBefore,
        Action<long, long> progress, Func<bool> cancelled,
        Action<byte[]> blockReceived, out uint part, out string digest,
        out ReadIdentity readIdentity, out bool inSessionDouble,
        out int logicalTotal)
    {
        Dictionary<string, object> manifest = Exchange(port,
            ReadCommand(op, expectedPart, currentModuleLabel), op, 45000,
            cancelled);
        CheckError(manifest, op);
        object sid = Required(manifest, "sid");
        part = Part(manifest);
        if (part == 0 || expectedPart != 0 && part != expectedPart)
            throw new InvalidDataException("P1 dump part differs from the live identified CEM.");
        string mcuPartId = NormalizeMcuPartId(Text(manifest, "mcuPartId"));
        if (mcuPartId.Length == 0 ||
            (!String.IsNullOrEmpty(requiredMcuPartId) &&
             mcuPartId != requiredMcuPartId))
            throw new InvalidDataException("Unexpected P1 memory read manifest.");
        logicalTotal = ExpectedLiveTotal(kind, mcuPartId);
        inSessionDouble = kind == "eeprom" && IsHcs12xMcu(mcuPartId);
        int expectedTotal = inSessionDouble ? logicalTotal * 2 : logicalTotal;
        if ((requiredTotal > 0 && expectedTotal != requiredTotal) ||
            Text(manifest, "kind") != kind ||
            Integer(manifest, "total") != expectedTotal ||
            Integer(manifest, "transportChunk") != TransportChunk)
            throw new InvalidDataException("Unexpected P1 memory read manifest.");
        ValidateVerificationEnvelope(manifest, inSessionDouble, logicalTotal);
        uint parsedSid;
        if (!UInt32.TryParse(Text(manifest, "sid"), NumberStyles.None,
                CultureInfo.InvariantCulture, out parsedSid) || parsedSid == 0)
            throw new InvalidDataException("P1 memory read session is invalid.");
        readIdentity = new ReadIdentity {
            Part = part,
            ModuleLabel = Text(manifest, "moduleLabel"),
            ProfileId = Text(manifest, "profileId"),
            ProfileFingerprint = Text(manifest, "profileFingerprint"),
            SessionId = parsedSid.ToString(CultureInfo.InvariantCulture),
            PinSource = Text(manifest, "pinSource"),
            CredentialModuleLabel = Text(manifest,
                "credentialModuleLabel"),
            McuPartId = mcuPartId
        };
        if (readIdentity.ModuleLabel != currentModuleLabel)
            throw new InvalidDataException(
                "P1 firmware confirmed a different current module label.");
        var image = new MemoryStream(expectedTotal);
        string sidJson = Json.Serialize(sid);
        int seq = 0;
        while (image.Length < expectedTotal) {
            if (cancelled != null && cancelled())
                throw new OperationCanceledException("P1 memory read stopped.");
            Dictionary<string, object> block = NextWithRetry(port, sidJson, seq,
                "p1block", cancelled);
            CheckError(block, "p1next");
            if (Text(block, "platform") != "p1" ||
                !String.Equals(Json.Serialize(Required(block, "sid")), sidJson,
                    StringComparison.Ordinal) || Integer(block, "seq") != seq ||
                Integer(block, "offset") != image.Length)
                throw new InvalidDataException("P1 memory block sequence or session changed.");
            int length = Integer(block, "len");
            if (length <= 0 || length > TransportChunk ||
                image.Length + length > expectedTotal)
                throw new InvalidDataException("P1 memory block length is invalid.");
            byte[] bytes;
            try { bytes = Convert.FromBase64String(Text(block, "base64")); }
            catch (FormatException error) {
                throw new InvalidDataException("P1 memory block base64 is invalid.", error);
            }
            uint claimedCrc;
            if (bytes.Length != length || !UInt32.TryParse(Text(block, "crc32"),
                NumberStyles.HexNumber, CultureInfo.InvariantCulture, out claimedCrc) ||
                Crc32(bytes) != claimedCrc)
                throw new InvalidDataException("P1 memory block CRC-32 mismatch.");
            image.Write(bytes, 0, bytes.Length);
            seq++;
            if (progress != null) progress(completedBefore + image.Length,
                inSessionDouble ? expectedTotal : expectedTotal * 2L);
            if (blockReceived != null) blockReceived(bytes);
        }
        Dictionary<string, object> done = NextWithRetry(port, sidJson, seq,
            "p1done", cancelled);
        CheckError(done, "p1next");
        if (!String.Equals(Json.Serialize(Required(done, "sid")), sidJson,
                StringComparison.Ordinal) || Text(done, "platform") != "p1" ||
            Text(done, "kind") != kind || Part(done) != part ||
            Integer(done, "total") != expectedTotal ||
            NormalizeMcuPartId(Text(done, "mcuPartId")) != mcuPartId)
            throw new InvalidDataException("P1 memory completion identity changed.");
        ValidateVerificationEnvelope(done, inSessionDouble, logicalTotal);
        byte[] content = image.ToArray();
        if (content.Length != expectedTotal)
            throw new InvalidDataException("P1 memory read is incomplete.");
        bool anyData = false;
        foreach (byte value in content) if (value != 0xFF) { anyData = true; break; }
        if (!anyData) throw new InvalidDataException(
            "P1 memory returned only FF bytes; no image was published.");
        digest = Sha256(content);
        if (!String.Equals(digest, Text(done, "sha256"),
            StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("P1 memory final SHA-256 mismatch.");
        return content;
    }

    private static void ValidateVerificationEnvelope(
        Dictionary<string, object> row, bool inSessionDouble, int logicalTotal)
    {
        if (inSessionDouble &&
            (Text(row, "verificationMode") != "in_session_double" ||
             Integer(row, "logicalTotal") != logicalTotal))
            throw new InvalidDataException(
                "P1 in-session verification mode or logical size changed.");
    }

    private static bool EqualBytes(byte[] first, byte[] second)
    {
        if (first.Length != second.Length) return false;
        for (int i = 0; i < first.Length; i++)
            if (first[i] != second[i]) return false;
        return true;
    }

    private static string SelectCurrentModuleLabel(string requested)
    {
        if (String.IsNullOrWhiteSpace(requested))
            return "P1-" + Guid.NewGuid().ToString("N").Substring(0, 14)
                .ToUpperInvariant();
        string label = requested.Trim().ToUpperInvariant();
        if (!Regex.IsMatch(label, "^[A-Z0-9_-]{1,17}$"))
            throw new ArgumentException("Invalid current P1 module label.",
                "requested");
        return label;
    }

    internal static string BoundDestination(string dataRoot,
        string proposedPath, uint part, string moduleLabel, string profileId,
        string profileFingerprint, string readSessionId)
    {
        uint fingerprint, session;
        string name = Path.GetFileName(proposedPath ?? "");
        if (!Regex.IsMatch(name, "^[A-Za-z0-9_-][A-Za-z0-9._-]*\\.bin$") ||
            !UInt32.TryParse(profileFingerprint, NumberStyles.None,
                CultureInfo.InvariantCulture, out fingerprint) ||
            fingerprint == 0 ||
            !UInt32.TryParse(readSessionId, NumberStyles.None,
                CultureInfo.InvariantCulture, out session) || session == 0)
            throw new InvalidDataException(
                "P1 dump lacks a valid confirmed module/profile/session path.");
        string folder = ModuleSessionPaths.ForSession(dataRoot, "p1",
            part.ToString(CultureInfo.InvariantCulture), moduleLabel,
            profileId, fingerprint, readSessionId);
        return Path.Combine(folder, name);
    }

    private static string ReadCommand(string op, uint expectedPart,
        string currentModuleLabel)
    {
        var request = new Dictionary<string, object> {
            {"op", op}, {"expectedPart", expectedPart},
            {"module", currentModuleLabel}
        };
        return Json.Serialize(request);
    }

    private static Dictionary<string, object> NextWithRetry(SerialPort port,
        string sidJson, int seq, string expectedOp, Func<bool> cancelled)
    {
        string command = "{\"op\":\"p1next\",\"sid\":" + sidJson +
            ",\"seq\":" + seq.ToString(CultureInfo.InvariantCulture) + "}";
        Exception last = null;
        for (int attempt = 0; attempt < 3; attempt++) {
            try { return Exchange(port, command, expectedOp, 20000,
                cancelled, expectedOp == "p1block" ? (int?)seq : null); }
            catch (TimeoutException error) { last = error; }
        }
        throw new IOException("P1 USB block " + seq.ToString(CultureInfo.InvariantCulture) +
            " did not arrive after three requests.", last);
    }

    private static Dictionary<string, object> Exchange(SerialPort port,
        string command, string expectedOp, int timeoutMs, Func<bool> cancelled,
        int? expectedSeq = null)
    {
        port.WriteLine(command);
        var watch = Stopwatch.StartNew();
        while (watch.ElapsedMilliseconds < timeoutMs) {
            if (cancelled != null && cancelled())
                throw new OperationCanceledException("P1 memory read stopped.");
            port.ReadTimeout = Math.Max(1, Math.Min(500,
                timeoutMs - (int)watch.ElapsedMilliseconds));
            string line;
            try { line = port.ReadLine(); }
            catch (TimeoutException) { continue; }
            if (!line.TrimStart().StartsWith("{", StringComparison.Ordinal)) continue;
            Dictionary<string, object> row;
            try { row = Json.Deserialize<Dictionary<string, object>>(line); }
            catch (ArgumentException) { continue; }
            catch (InvalidOperationException) { continue; }
            string op = Text(row, "op");
            int observedSeq;
            if (op == expectedOp && expectedSeq.HasValue &&
                Int32.TryParse(Text(row, "seq"), NumberStyles.Integer,
                    CultureInfo.InvariantCulture, out observedSeq) &&
                observedSeq != expectedSeq.Value)
                continue; // Delayed duplicate from a retried USB block.
            if (op == expectedOp || op == "p1next" && Text(row, "error").Length > 0)
                return row;
        }
        throw new TimeoutException("No " + expectedOp + " reply from ESP USB.");
    }

    private static P1UsbDumpResult PublishVerified(string destinationPath,
        string kind, uint part, byte[] image, byte[] secondImage,
        string digest, double seconds)
    {
        return PublishVerifiedCore(destinationPath, kind, part, image,
            secondImage, digest, seconds, null);
    }

    private static string InferMcuPartId(string kind, byte[] image,
        Dictionary<string, object> provenance)
    {
        object explicitId;
        if (provenance != null &&
            provenance.TryGetValue("mcu_part_id", out explicitId) &&
            explicitId != null) {
            string norm = NormalizeMcuPartId(Convert.ToString(explicitId,
                CultureInfo.InvariantCulture));
            if (norm.Length > 0) return norm;
        }
        if (kind == "eeprom" && image != null && image.Length == EepromImageBytes)
            return "0xc411";
        if (kind == "flash" && image != null && image.Length == Flash384Bytes)
            return "0xc411";
        return "0x0011";
    }

    private static P1UsbDumpResult PublishVerifiedCore(string destinationPath,
        string kind, uint part, byte[] image, byte[] secondImage,
        string digest, double seconds,
        Dictionary<string, object> provenance)
    {
        if (!EqualBytes(image, secondImage) || digest != Sha256(image) ||
            digest != Sha256(secondImage))
            throw new InvalidDataException(
                "Independent P1 read verification failed; no dump was published.");
        string mcuPartId = InferMcuPartId(kind, image, provenance);
        byte[] output = OutputImage(kind, image, mcuPartId);
        byte[] backup = OutputImage(kind, secondImage, mcuPartId);
        if (!EqualBytes(output, backup))
            throw new InvalidDataException(
                "P1 image and backup differ; no dump was published.");
        string outputDigest = Sha256(output);
        string reportPath = destinationPath + ".json";
        string backupPath = destinationPath + ".backup_" +
            DateTime.UtcNow.ToString("yyyyMMdd_HHmmss_fff",
                CultureInfo.InvariantCulture) + ".bin";
        string parent = Path.GetDirectoryName(Path.GetFullPath(destinationPath));
        Directory.CreateDirectory(parent);
        if (File.Exists(destinationPath) || File.Exists(reportPath) ||
            File.Exists(backupPath))
            throw new IOException("P1 dump output already exists; choose another name.");
        string token = Guid.NewGuid().ToString("N");
        string tempImage = Path.Combine(parent, "." + Path.GetFileName(destinationPath) +
            "." + token + ".tmp");
        string tempReport = tempImage + ".json";
        string tempBackup = tempImage + ".backup";
        bool imagePublished = false;
        bool reportPublished = false;
        bool backupPublished = false;
        try {
            using (var file = new FileStream(tempImage, FileMode.CreateNew,
                FileAccess.Write, FileShare.None)) {
                file.Write(output, 0, output.Length);
                file.Flush(true);
            }
            if (Sha256(File.ReadAllBytes(tempImage)) != outputDigest)
                throw new IOException("Staged P1 image failed disk verification.");
            using (var file = new FileStream(tempBackup, FileMode.CreateNew,
                FileAccess.Write, FileShare.None)) {
                file.Write(backup, 0, backup.Length);
                file.Flush(true);
            }
            if (Sha256(File.ReadAllBytes(tempBackup)) != outputDigest)
                throw new IOException("Staged P1 backup failed disk verification.");
            Dictionary<string, object> report = Report(kind, part, output,
                outputDigest, digest, seconds, mcuPartId);
            report.Add("independent_hardware_reads", 2);
            report.Add("binary_path", destinationPath);
            report.Add("backup_path", backupPath);
            report.Add("backup_sha256", outputDigest);
            if (provenance != null)
                foreach (KeyValuePair<string, object> field in provenance)
                    if (!String.Equals(field.Key, "mcu_part_id",
                            StringComparison.Ordinal))
                        report.Add(field.Key, field.Value);
            File.WriteAllText(tempReport, Json.Serialize(report) + Environment.NewLine,
                Encoding.UTF8);
            File.Move(tempBackup, backupPath);
            backupPublished = true;
            File.Move(tempImage, destinationPath);
            imagePublished = true;
            File.Move(tempReport, reportPath);
            reportPublished = true;
            return new P1UsbDumpResult { BinaryPath = destinationPath,
                BackupPath = backupPath, ReportPath = reportPath,
                Sha256 = outputDigest, Kind = kind,
                Part = part, Bytes = output.Length, McuPartId = mcuPartId };
        } catch {
            if (reportPublished) File.Delete(reportPath);
            if (imagePublished) File.Delete(destinationPath);
            if (backupPublished) File.Delete(backupPath);
            throw;
        } finally {
            if (File.Exists(tempImage)) File.Delete(tempImage);
            if (File.Exists(tempReport)) File.Delete(tempReport);
            if (File.Exists(tempBackup)) File.Delete(tempBackup);
        }
    }

    private static byte[] OutputImage(string kind, byte[] live, string mcuPartId)
    {
        if (kind != "eeprom") {
            int expectedFlash = ExpectedLiveTotal("flash", mcuPartId);
            if (live.Length != expectedFlash)
                throw new InvalidDataException("P1 live Flash size mismatch.");
            return live;
        }
        if (IsHcs12xMcu(mcuPartId)) {
            if (live.Length != EepromImageBytes)
                throw new InvalidDataException("P1 9S12X live EEPROM must contain exactly 4 KB.");
            var copy = new byte[EepromImageBytes];
            Buffer.BlockCopy(live, 0, copy, 0, EepromImageBytes);
            return copy;
        }
        if (live.Length != EepromVisibleBytes)
            throw new InvalidDataException("P1 live EEPROM must contain exactly 3 KB.");
        var full = new byte[EepromImageBytes];
        for (int i = 0; i < EepromPrefixBytes; i++) full[i] = 0xFF;
        Buffer.BlockCopy(live, 0, full, EepromPrefixBytes, live.Length);
        return full;
    }

    private static int[] FlashPageNumbers(string mcuPartId)
    {
        if (IsHcs12x384Mcu(mcuPartId)) {
            var list = new int[24];
            for (int i = 0; i < 8; i++) list[i] = 0xE0 + i;
            for (int i = 0; i < 16; i++) list[8 + i] = 0xF0 + i;
            return list;
        }
        if (IsHcs12xMcu(mcuPartId)) {
            var list = new int[16];
            for (int i = 0; i < 8; i++) list[i] = 0xE0 + i;
            for (int i = 0; i < 8; i++) list[8 + i] = 0xF8 + i;
            return list;
        }
        var hc12 = new int[16];
        for (int i = 0; i < 16; i++) hc12[i] = 0x30 + i;
        return hc12;
    }

    private static Dictionary<string, object> Report(string kind, uint part,
        byte[] image, string digest, string liveDigest, double seconds,
        string mcuPartId)
    {
        bool hcs12x = IsHcs12xMcu(mcuPartId);
        bool flash384 = IsHcs12x384Mcu(mcuPartId);
        var report = new Dictionary<string, object> {
            {"kind", kind == "flash" ? "right-mcu-full-flash-live" :
                (hcs12x ? "right-mcu-eeprom-4kb-live" :
                          "right-mcu-eeprom-4kb-ff-prefix")},
            {"hardware_number", part.ToString(CultureInfo.InvariantCulture)},
            {"mcu_part_id", mcuPartId}, {"length", image.Length},
            {"sha256", digest}, {"source", kind == "eeprom" ?
                (hcs12x ?
                    "4 KB live CAN read (EPAGE 0xFC..0xFE @ 0x0800..0x0BFF, 0xFF @ 0x0C00..0x0FFF)" :
                    "3 KB live CAN read plus 1 KB synthetic FF prefix") :
                "ESP32-S3 USB live CAN read"},
            {"read_seconds", Math.Round(seconds, 3)},
            {"timestamp_local", DateTimeOffset.Now.ToString("o",
                CultureInfo.InvariantCulture)}, {"writes_to_cem", false}
        };
        if (kind == "eeprom") {
            report.Add("cpu_start", "0x0000");
            report.Add("cpu_end", "0x0FFF");
            report.Add("masked_first_1kb_included", !hcs12x);
            report.Add("first_1024_bytes_live", hcs12x);
            report.Add("prefix_bytes", hcs12x ? 0 : EepromPrefixBytes);
            report.Add("prefix_value", hcs12x ? "" : "FF");
            report.Add("prefix_source", hcs12x ?
                "none; all 4096 bytes read live via EPAGE 0xFC..0xFF" :
                "synthetic FF placeholder; 0x0000..0x03FF not read by this loader");
            report.Add("live_cpu_start", hcs12x ? "0x0800" : "0x0400");
            report.Add("live_cpu_end", "0x0FFF");
            report.Add("live_data_offset_bytes", hcs12x ? 0 : EepromPrefixBytes);
            report.Add("live_data_length_bytes",
                hcs12x ? EepromImageBytes : EepromVisibleBytes);
            report.Add("live_data_sha256", liveDigest);
            report.Add("live_sha256", liveDigest);
            report.Add("clone_ready", false);
            report.Add("writeback_safe", false);
        } else {
            report.Add("map", flash384 ?
                "PPAGE 0xE0..0xE7, 0xF0..0xFF, CPU 0x8000..0xBFFF, 24 x 16 KB" :
                hcs12x ?
                "PPAGE 0xE0..0xE7, 0xF8..0xFF, CPU 0x8000..0xBFFF, 16 x 16 KB" :
                "PPAGE 0x30..0x3F, CPU 0x8000..0xBFFF, 16 x 16 KB");
            report.Add("page_order", flash384 ?
                "ascending PPAGE 0xE0..0xE7 then 0xF0..0xFF" :
                hcs12x ?
                "ascending PPAGE 0xE0..0xE7 then 0xF8..0xFF" :
                "ascending PPAGE 0x30 through 0x3F");
            report.Add("clone_ready", false);
            report.Add("chunk_bytes", 128);
            report.Add("chunk_integrity", "device chunk checksum and USB CRC32/SHA256 verified");
            var pages = new Dictionary<string, string>();
            int[] pageNumbers = FlashPageNumbers(mcuPartId);
            for (int idx = 0; idx < pageNumbers.Length; idx++) {
                byte[] slice = new byte[16384];
                Buffer.BlockCopy(image, idx * slice.Length, slice, 0, slice.Length);
                pages.Add("0x" + pageNumbers[idx].ToString("X2",
                    CultureInfo.InvariantCulture), Sha256(slice));
            }
            report.Add("page_sha256", pages);
        }
        return report;
    }

    private static uint Crc32(byte[] data)
    {
        uint crc = 0xFFFFFFFF;
        foreach (byte value in data) {
            crc ^= value;
            for (int bit = 0; bit < 8; bit++)
                crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xEDB88320U : 0U);
        }
        return ~crc;
    }

    private static string Sha256(byte[] bytes)
    {
        using (var sha = SHA256.Create()) {
            byte[] digest = sha.ComputeHash(bytes);
            var result = new StringBuilder(digest.Length * 2);
            foreach (byte value in digest) result.Append(value.ToString("x2",
                CultureInfo.InvariantCulture));
            return result.ToString();
        }
    }

    private static object Required(Dictionary<string, object> row, string key)
    {
        object value;
        if (row == null || !row.TryGetValue(key, out value) || value == null)
            throw new InvalidDataException("P1 USB reply has no " + key + ".");
        return value;
    }

    private static string Text(Dictionary<string, object> row, string key)
    {
        object value;
        return row != null && row.TryGetValue(key, out value) && value != null ?
            Convert.ToString(value, CultureInfo.InvariantCulture) : "";
    }

    private static int Integer(Dictionary<string, object> row, string key)
    {
        int value;
        if (!Int32.TryParse(Text(row, key), NumberStyles.Integer,
            CultureInfo.InvariantCulture, out value))
            throw new InvalidDataException("P1 USB " + key + " is invalid.");
        return value;
    }

    private static uint Part(Dictionary<string, object> row)
    {
        uint value;
        if (!UInt32.TryParse(Text(row, "part"), NumberStyles.Integer,
            CultureInfo.InvariantCulture, out value))
            throw new InvalidDataException("P1 USB part number is invalid.");
        return value;
    }

    private static void CheckError(Dictionary<string, object> row, string operation)
    {
        string error = Text(row, "error");
        if (error == "p1_mcu_not_0011" ||
            error == "p1_mcu_unsupported")
            throw new NotSupportedException(
                "This P1 MCU is not supported by the current ESP EEPROM/Flash reader. PIN search and known-PIN unlock remain available.");
        if (error.Length > 0) throw new InvalidOperationException(operation + ": " + error);
    }
}
