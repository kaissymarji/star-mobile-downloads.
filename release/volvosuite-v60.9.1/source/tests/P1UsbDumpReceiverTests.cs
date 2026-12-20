using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;

internal static class P1UsbDumpReceiverTests
{
    private static int checks;

    private static void Check(bool condition, string name)
    {
        checks++;
        if (!condition) throw new Exception(name);
    }

    private static object Call(string name, params object[] args)
    {
        MethodInfo method = typeof(P1UsbDumpReceiver).GetMethod(name,
            BindingFlags.NonPublic | BindingFlags.Static);
        if (method == null) throw new Exception("Missing receiver method " + name);
        return method.Invoke(null, args);
    }

    private static object ReadIdentity(uint part, string module,
        string profile, string fingerprint, string sid)
    {
        Type type = typeof(P1UsbDumpReceiver).GetNestedType("ReadIdentity",
            BindingFlags.NonPublic);
        object value = Activator.CreateInstance(type, true);
        BindingFlags fields = BindingFlags.NonPublic | BindingFlags.Instance;
        type.GetField("Part", fields).SetValue(value, part);
        type.GetField("ModuleLabel", fields).SetValue(value, module);
        type.GetField("ProfileId", fields).SetValue(value, profile);
        type.GetField("ProfileFingerprint", fields).SetValue(value, fingerprint);
        type.GetField("SessionId", fields).SetValue(value, sid);
        return value;
    }

    public static void Main()
    {
        byte[] known = Encoding.ASCII.GetBytes("123456789");
        Check((uint)Call("Crc32", known) == 0xCBF43926U,
            "USB CRC32 standard vector");
        string readCommand = (string)Call("ReadCommand", "p1readeeprom",
            (uint)23456789, "CURRENT-CEM");
        var commandJson = new JavaScriptSerializer();
        Dictionary<string, object> readRequest =
            commandJson.Deserialize<Dictionary<string, object>>(readCommand);
        Check(Convert.ToString(readRequest["op"]) == "p1readeeprom" &&
            Convert.ToUInt32(readRequest["expectedPart"]) == 23456789U &&
            Convert.ToString(readRequest["module"]) == "CURRENT-CEM",
            "memory read request binds the fresh part and current label");
        string generatedA = (string)Call("SelectCurrentModuleLabel", "");
        string generatedB = (string)Call("SelectCurrentModuleLabel", "");
        Check(generatedA.StartsWith("P1-") && generatedA.Length == 17 &&
            generatedB.StartsWith("P1-") && generatedB.Length == 17 &&
            generatedA != generatedB,
            "omitted label creates a fresh current-session token");
        Check((string)Call("SelectCurrentModuleLabel", "current-cem") ==
            "CURRENT-CEM", "supplied current label is normalized");
        bool invalidLabelRejected = false;
        try { Call("SelectCurrentModuleLabel", "invalid label"); }
        catch (TargetInvocationException error) {
            invalidLabelRejected = error.InnerException is ArgumentException;
        }
        Check(invalidLabelRejected,
            "invalid current label cannot enter memory-read provenance");
        object firstRead = ReadIdentity(23456789, "UNIT-A",
            "P1-MEMORY-V1", "715", "1001");
        object secondIdentity = ReadIdentity(23456789, "UNIT-A",
            "P1-MEMORY-V1", "715", "1002");
        Call("ValidateMatchingReadIdentity", firstRead, secondIdentity);
        Check(true, "independent read sessions may use different transfer IDs");
        object swappedRead = ReadIdentity(23456789, "UNIT-B",
            "P1-MEMORY-V1", "715", "1002");
        bool swappedRejected = false;
        try { Call("ValidateMatchingReadIdentity", firstRead, swappedRead); }
        catch (TargetInvocationException error) {
            swappedRejected = error.InnerException is InvalidDataException;
        }
        Check(swappedRejected,
            "same-part module label swap cannot publish a verified dump");
        object changedProfile = ReadIdentity(23456789, "UNIT-A",
            "P1-MEMORY-V1", "716", "1002");
        bool profileRejected = false;
        try { Call("ValidateMatchingReadIdentity", firstRead, changedProfile); }
        catch (TargetInvocationException error) {
            profileRejected = error.InnerException is InvalidDataException;
        }
        Check(profileRejected,
            "profile fingerprint change between reads cannot publish a dump");
        bool reusedSessionRejected = false;
        try { Call("ValidateMatchingReadIdentity", firstRead, firstRead); }
        catch (TargetInvocationException error) {
            reusedSessionRejected = error.InnerException is InvalidDataException;
        }
        Check(reusedSessionRejected,
            "separate read passes cannot reuse a transfer session ID");
        var inSessionManifest = new Dictionary<string, object> {
            {"verificationMode", "in_session_double"}, {"logicalTotal", 4096}
        };
        Call("ValidateVerificationEnvelope", inSessionManifest, true, 4096);
        bool missingEnvelopeRejected = false;
        try { Call("ValidateVerificationEnvelope",
            new Dictionary<string, object>(), true, 4096); }
        catch (TargetInvocationException error) {
            missingEnvelopeRejected = error.InnerException is InvalidDataException;
        }
        Check(missingEnvelopeRejected,
            "9S12X double-read stream requires a confirmed 4 KB envelope");
        string root = Path.Combine(Path.GetTempPath(),
            "p1-usb-receiver-test-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try {
            byte[] image = new byte[3072];
            for (int i = 0; i < image.Length; i++) image[i] = (byte)(i & 0xFF);
            string path = Path.Combine(root, "live.bin");
            string digest;
            using (SHA256 sha = SHA256.Create())
                digest = BitConverter.ToString(sha.ComputeHash(image))
                    .Replace("-", "").ToLowerInvariant();
            byte[] fullImage = new byte[4096];
            for (int i = 0; i < 1024; i++) fullImage[i] = 0xFF;
            Buffer.BlockCopy(image, 0, fullImage, 1024, image.Length);
            string fullDigest;
            using (SHA256 sha = SHA256.Create())
                fullDigest = BitConverter.ToString(sha.ComputeHash(fullImage))
                    .Replace("-", "").ToLowerInvariant();
            byte[] secondRead = (byte[])image.Clone();
            var result = (P1UsbDumpResult)Call("PublishVerified", path,
                "eeprom", (uint)34567890, image, secondRead, digest, 12.5);
            Check(File.Exists(result.BinaryPath) && File.Exists(result.ReportPath) &&
                File.Exists(result.BackupPath),
                "two verified hardware reads publish BIN, backup, and report");
            Check(result.BackupPath.Contains(".backup_") &&
                File.ReadAllBytes(result.BackupPath).Length == 4096,
                "timestamped backup has the complete 4 KB image");
            using (SHA256 backupSha = SHA256.Create())
                Check(BitConverter.ToString(backupSha.ComputeHash(
                    File.ReadAllBytes(result.BackupPath))).Replace("-", "")
                    .ToLowerInvariant() == fullDigest,
                    "backup disk bytes have the verified 4 KB image digest");
            byte[] disk = File.ReadAllBytes(path);
            Check(disk.Length == 4096 && result.Bytes == 4096 &&
                result.Sha256 == fullDigest,
                "EEPROM primary is exactly 4 KB with output digest");
            for (int i = 0; i < 1024; i++)
                Check(disk[i] == 0xFF, "unreadable prefix is filled with FF");
            for (int i = 0; i < image.Length; i++)
                Check(disk[1024 + i] == image[i],
                    "verified live bytes occupy physical offsets 0x0400..0x0FFF");
            Check(BitConverter.ToString(disk) ==
                BitConverter.ToString(File.ReadAllBytes(result.BackupPath)),
                "primary and backup contain the same complete 4 KB image");
            var json = new JavaScriptSerializer();
            Dictionary<string, object> report =
                json.Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(result.ReportPath));
            Check(Convert.ToString(report["kind"]) ==
                "right-mcu-eeprom-4kb-ff-prefix",
                "report identifies padded full EEPROM image");
            Check(Convert.ToString(report["sha256"]) == fullDigest &&
                Convert.ToString(report["live_data_sha256"]) == digest,
                "report distinguishes 4 KB output digest from 3 KB live digest");
            Check(Convert.ToInt32(report["independent_hardware_reads"]) == 2 &&
                Convert.ToString(report["backup_sha256"]) == fullDigest,
                "report documents two matching reads");
            Check(report.ContainsKey("masked_first_1kb_included") &&
                Convert.ToBoolean(report["masked_first_1kb_included"]) &&
                !Convert.ToBoolean(report["first_1024_bytes_live"]) &&
                Convert.ToInt32(report["prefix_bytes"]) == 1024 &&
                Convert.ToInt32(report["live_data_offset_bytes"]) == 1024 &&
                Convert.ToInt32(report["live_data_length_bytes"]) == 3072 &&
                Convert.ToString(report["prefix_source"]).Contains("synthetic") &&
                !Convert.ToBoolean(report["clone_ready"]) &&
                !Convert.ToBoolean(report["writeback_safe"]),
                "unreadable prefix and live suffix provenance are explicit");
            Check(!report.ContainsKey("pin"), "report has no secret PIN");
            bool collision = false;
            try { Call("PublishVerified", path, "eeprom", (uint)34567890,
                image, secondRead, digest, 1.0); }
            catch (TargetInvocationException error) {
                collision = error.InnerException is IOException;
            }
            Check(collision, "existing dump refuses overwrite");
            Check(File.ReadAllBytes(path).Length == 4096,
                "collision preserves prior verified dump");
            secondRead[0] ^= 1;
            bool mismatch = false;
            try { Call("PublishVerified", Path.Combine(root, "mismatch.bin"),
                "eeprom", (uint)34567890, image, secondRead, digest, 1.0); }
            catch (TargetInvocationException error) {
                mismatch = error.InnerException is InvalidDataException;
            }
            Check(mismatch && !File.Exists(Path.Combine(root, "mismatch.bin")),
                "different independent read cannot publish");
            byte[] flash = new byte[262144];
            for (int i = 0; i < flash.Length; i++) flash[i] = (byte)(i & 0xFF);
            string flashDigest;
            using (SHA256 sha = SHA256.Create())
                flashDigest = BitConverter.ToString(sha.ComputeHash(flash))
                    .Replace("-", "").ToLowerInvariant();
            var flashResult = (P1UsbDumpResult)Call("PublishVerified",
                Path.Combine(root, "flash.bin"), "flash", (uint)34567890,
                flash, (byte[])flash.Clone(), flashDigest, 3.0);
            Check(flashResult.Bytes == flash.Length &&
                flashResult.Sha256 == flashDigest &&
                File.ReadAllBytes(flashResult.BinaryPath).Length == flash.Length,
                "Flash remains an unpadded 256 KB image");

            string inboxPath = Path.Combine(root, "dump-inbox",
                "p1-34567890-eeprom-test.bin");
            string bound = P1UsbDumpReceiver.BoundDestination(root,
                inboxPath, 34567890, "UNIT-A", "P1-MEMORY-V1", "715", "1001");
            string expectedFolder = ModuleSessionPaths.ForSession(root, "p1",
                "34567890", "UNIT-A", "P1-MEMORY-V1", 715u, "1001");
            string otherModule = P1UsbDumpReceiver.BoundDestination(root,
                inboxPath, 34567890, "UNIT-B", "P1-MEMORY-V1", "715", "1001");
            string otherSession = P1UsbDumpReceiver.BoundDestination(root,
                inboxPath, 34567890, "UNIT-A", "P1-MEMORY-V1", "715", "1002");
            string otherProfile = P1UsbDumpReceiver.BoundDestination(root,
                inboxPath, 34567890, "UNIT-A", "P1-MEMORY-V1", "716", "1001");
            Check(Path.GetDirectoryName(bound) == expectedFolder &&
                bound != otherModule && bound != otherSession &&
                bound != otherProfile,
                "verified P1 dump path separates same-part modules, sessions and profiles");
            bool invalidBoundIdentityRejected = false;
            try { P1UsbDumpReceiver.BoundDestination(root, inboxPath,
                34567890, "UNIT-A", "P1-MEMORY-V1", "0", "1001"); }
            catch (InvalidDataException) { invalidBoundIdentityRejected = true; }
            Check(invalidBoundIdentityRejected,
                "unconfirmed profile fingerprint cannot publish under a bound path");
            var provenance = new Dictionary<string, object> {
                {"module_label", "UNIT-A"},
                {"module_label_source", "host_supplied_token"},
                {"profile_id", "P1-MEMORY-V1"},
                {"profile_fingerprint", "715"},
                {"read_session_id", "1001"},
                {"second_read_session_id", "1002"},
                {"pin_source", "saved"},
                {"credential_module_label", "UNIT-A"}
            };
            var boundResult = (P1UsbDumpResult)Call("PublishVerifiedCore",
                bound, "eeprom", (uint)34567890, image,
                (byte[])image.Clone(), digest, 2.0, provenance);
            Dictionary<string, object> boundReport =
                json.Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(boundResult.ReportPath));
            Check(Path.GetDirectoryName(boundResult.BinaryPath) == expectedFolder &&
                Path.GetDirectoryName(boundResult.BackupPath) == expectedFolder &&
                Path.GetDirectoryName(boundResult.ReportPath) == expectedFolder &&
                !File.Exists(inboxPath),
                "verified BIN, backup and report publish only under the bound module path");
            Check(Convert.ToString(boundReport["backup_path"]) ==
                    boundResult.BackupPath &&
                Convert.ToString(boundReport["binary_path"]) ==
                    boundResult.BinaryPath &&
                Convert.ToString(boundReport["module_label"]) == "UNIT-A" &&
                Convert.ToString(boundReport["profile_id"]) ==
                    "P1-MEMORY-V1" &&
                Convert.ToString(boundReport["read_session_id"]) == "1001" &&
                Convert.ToString(boundReport["second_read_session_id"]) ==
                    "1002" &&
                Convert.ToString(boundReport["sha256"]) == fullDigest,
                "bound report names exact files and both confirmed read sessions");
            // v58 9S12X 31327215 (0xC411): 4 KB 100%-live EEPROM + 384 KB Flash
            byte[] live4k = new byte[4096];
            for (int i = 0; i < live4k.Length; i++) live4k[i] = (byte)((i * 7 + 3) & 0xFF);
            string live4kDigest;
            using (SHA256 sha = SHA256.Create())
                live4kDigest = BitConverter.ToString(sha.ComputeHash(live4k))
                    .Replace("-", "").ToLowerInvariant();
            var prov9x = new Dictionary<string, object> {
                {"module_label", "P1-31327215"},
                {"module_label_source", "host_supplied_token"},
                {"profile_id", "P1-MEMORY-V1"},
                {"profile_fingerprint", "715"},
                {"read_session_id", "2001"},
                {"second_read_session_id", "2002"},
                {"pin_source", "saved"},
                {"credential_module_label", "P1-31327215"},
                {"mcu_part_id", "0xc411"}
            };
            var ee9xResult = (P1UsbDumpResult)Call("PublishVerifiedCore",
                Path.Combine(root, "ee_31327215.bin"), "eeprom", (uint)31327215,
                live4k, (byte[])live4k.Clone(), live4kDigest, 1.8, prov9x);
            byte[] ee9xDisk = File.ReadAllBytes(ee9xResult.BinaryPath);
            Check(ee9xDisk.Length == 4096 && ee9xResult.Bytes == 4096 &&
                ee9xResult.Sha256 == live4kDigest && ee9xDisk[0] == live4k[0],
                "9S12X 4 KB EEPROM preserves live first 1 KB without FF overwrite");
            Dictionary<string, object> ee9xReport =
                json.Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(ee9xResult.ReportPath));
            Check(Convert.ToString(ee9xReport["kind"]) == "right-mcu-eeprom-4kb-live" &&
                Convert.ToString(ee9xReport["mcu_part_id"]) == "0xc411" &&
                Convert.ToBoolean(ee9xReport["first_1024_bytes_live"]) &&
                Convert.ToInt32(ee9xReport["prefix_bytes"]) == 0 &&
                Convert.ToInt32(ee9xReport["live_data_length_bytes"]) == 4096,
                "9S12X EEPROM report marks all 4096 bytes live under 0xc411");

            byte[] flash384 = new byte[393216];
            for (int i = 0; i < flash384.Length; i++) flash384[i] = (byte)((i * 3 + 1) & 0xFF);
            string flash384Digest;
            using (SHA256 sha = SHA256.Create())
                flash384Digest = BitConverter.ToString(sha.ComputeHash(flash384))
                    .Replace("-", "").ToLowerInvariant();
            var fl9xResult = (P1UsbDumpResult)Call("PublishVerifiedCore",
                Path.Combine(root, "flash_31327215.bin"), "flash", (uint)31327215,
                flash384, (byte[])flash384.Clone(), flash384Digest, 9.5, prov9x);
            Dictionary<string, object> fl9xReport =
                json.Deserialize<Dictionary<string, object>>(
                    File.ReadAllText(fl9xResult.ReportPath));
            var fl9xPages = (Dictionary<string, object>)fl9xReport["page_sha256"];
            Check(fl9xResult.Bytes == 393216 &&
                File.ReadAllBytes(fl9xResult.BinaryPath).Length == 393216 &&
                fl9xPages.Count == 24 && fl9xPages.ContainsKey("0xE0") &&
                fl9xPages.ContainsKey("0xF0") && fl9xPages.ContainsKey("0xFF"),
                "31327215 9S12XDT384 publishes unpadded 384 KB flash with 24 page hashes");
        } finally {
            Directory.Delete(root, true);
        }
        Console.WriteLine("P1 USB receiver checks passed: " + checks);
    }
}
