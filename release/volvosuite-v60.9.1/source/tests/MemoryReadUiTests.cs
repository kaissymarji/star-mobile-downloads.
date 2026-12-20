using System;
using System.IO;
using System.Text;

internal static class MemoryReadUiTests
{
    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    public static int Main()
    {
        Check(MemoryReadProgress.Calculate(0, 100, 10000) == 0,
            "zero progress");
        Check(MemoryReadProgress.Calculate(50, 100, 10000) == 5000,
            "half progress");
        Check(MemoryReadProgress.Calculate(100, 100, 10000) == 10000,
            "complete progress");
        Check(MemoryReadProgress.Calculate(-10, 100, 10000) == 0,
            "negative clamp");
        Check(MemoryReadProgress.Calculate(150, 100, 10000) == 10000,
            "over-total clamp");
        Check(MemoryReadProgress.Calculate(long.MaxValue - 1,
            long.MaxValue, 10000) == 10000, "large progress overflow");
        Check(MemoryReadProgress.Calculate(1, 0, 10000) == 0,
            "unknown total");
        Check(MemoryReadProgress.PercentText(1, 3) == "33.3%",
            "percentage text");
        Check(MemoryReadProgress.PercentText(1, 0) == "—",
            "unknown percentage text");

        byte[] sample = new byte[] { 0x41, 0x00, 0x7e, 0x20, 0xff,
            0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
            0x3a, 0x3b, 0x5a };
        string first = HexDumpFormatter.FormatPage(sample, 0, sample.Length);
        Check(first.Contains("00000000  41 00 7E 20 FF"),
            "first hex row");
        Check(first.Contains("|A.~ .123456789:;|"),
            "ASCII rendering");
        Check(first.Contains("00000010  5A"), "partial final row");
        Check(HexDumpFormatter.FormatPage(sample, 16, 1).StartsWith(
            "00000010  5A", StringComparison.Ordinal), "nonzero offset");

        string root = Path.Combine(Path.GetTempPath(),
            "volvosuite-memory-ui-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            string source = Path.Combine(root, "canonical.bin");
            string copy = Path.Combine(root, "chosen.bin");
            byte[] content = Encoding.ASCII.GetBytes("verified-dump-test");
            File.WriteAllBytes(source, content);
            string sha = VerifiedDumpExporter.Sha256File(source);
            string exported = VerifiedDumpExporter.Export(source, copy, sha,
                false);
            Check(exported == copy && File.Exists(copy), "export path");
            Check(VerifiedDumpExporter.Sha256File(copy) == sha,
                "export hash");
            File.WriteAllText(copy, "keep-existing");
            bool collision = false;
            try { VerifiedDumpExporter.Export(source, copy, sha, false); }
            catch (IOException) { collision = true; }
            Check(collision && File.ReadAllText(copy) == "keep-existing",
                "collision preserves destination");
            string mismatch = Path.Combine(root, "mismatch.bin");
            bool rejected = false;
            try
            {
                VerifiedDumpExporter.Export(source, mismatch,
                    new string('0', 64), false);
            }
            catch (InvalidDataException) { rejected = true; }
            Check(rejected && !File.Exists(mismatch),
                "hash mismatch publishes nothing");
            Check(Directory.GetFiles(root, "*.partial").Length == 0,
                "no staged files remain");
        }
        finally
        {
            Directory.Delete(root, true);
        }
        Console.WriteLine("Memory read UI tests passed.");
        return 0;
    }
}
