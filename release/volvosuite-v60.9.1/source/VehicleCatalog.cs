// SPDX-License-Identifier: GPL-3.0-only
using System;
using System.Collections.Generic;
using System.Globalization;

internal enum VolvoPlatform { Unknown = 0, P1 = 1, P2 = 2, P3 = 3, SPA_CMA = 4 }

internal enum CemSecurityArchitecture
{
    Unknown = 0,
    P1_9S12_Early,
    P1_9S12X_Facelift,
    P1_Euro5_P3Style,
    P2_Early_28F400,
    P2_LShaped_M32C,
    P2_Late_P3Style,
    P3_PreFacelift_R32C,
    P3_Facelift_R5F_SPC,
    SPA_KVM_Unsupported
}

internal sealed class VehicleResolution
{
    internal readonly string Model;
    internal readonly int ModelYear;
    internal readonly VolvoPlatform Platform;
    internal readonly CemSecurityArchitecture Architecture;
    internal readonly bool Supported;
    internal readonly int HsCanBaud;
    internal readonly int AuxCanBaud;
    internal readonly string WiringDiagramRelativePath;
    internal readonly string Note;

    internal VehicleResolution(string model, int modelYear,
        VolvoPlatform platform, CemSecurityArchitecture architecture,
        bool supported, int hsCanBaud, int auxCanBaud,
        string wiringDiagramRelativePath, string note)
    {
        Model = model;
        ModelYear = modelYear;
        Platform = platform;
        Architecture = architecture;
        Supported = supported;
        HsCanBaud = hsCanBaud;
        AuxCanBaud = auxCanBaud;
        WiringDiagramRelativePath = wiringDiagramRelativePath;
        Note = note;
    }
}

internal static class VehicleCatalog
{
    // Volvo TJ 19245.1.24 identifies the P1/P2/P3 type families. The
    // first/last model years below include other markets where noted. A
    // boundary year with two possible CEM generations stays unresolved.
    private sealed class ModelRange
    {
        internal readonly string Model;
        internal readonly int First;
        internal readonly int Last;
        internal readonly VolvoPlatform Platform;
        internal ModelRange(string model, int first, int last,
            VolvoPlatform platform)
        {
            Model = model; First = first; Last = last; Platform = platform;
        }
    }

    private static readonly ModelRange[] Ranges = {
        new ModelRange("C30", 2007, 2013, VolvoPlatform.P1),
        new ModelRange("C70", 2006, 2013, VolvoPlatform.P1),
        new ModelRange("S40", 2005, 2012, VolvoPlatform.P1),
        new ModelRange("V50", 2005, 2012, VolvoPlatform.P1),
        new ModelRange("S60", 2001, 2009, VolvoPlatform.P2),
        new ModelRange("S60", 2011, 2018, VolvoPlatform.P3),
        new ModelRange("S60", 2019, 2026, VolvoPlatform.SPA_CMA),
        new ModelRange("S80", 1999, 2006, VolvoPlatform.P2),
        new ModelRange("S80", 2007, 2016, VolvoPlatform.P3),
        new ModelRange("V60", 2011, 2018, VolvoPlatform.P3),
        new ModelRange("V60", 2019, 2026, VolvoPlatform.SPA_CMA),
        new ModelRange("V70", 2001, 2007, VolvoPlatform.P2),
        new ModelRange("V70", 2008, 2016, VolvoPlatform.P3),
        new ModelRange("XC70", 2001, 2007, VolvoPlatform.P2),
        new ModelRange("XC70", 2008, 2016, VolvoPlatform.P3),
        new ModelRange("XC60", 2009, 2017, VolvoPlatform.P3),
        new ModelRange("XC60", 2019, 2026, VolvoPlatform.SPA_CMA),
        new ModelRange("XC90", 2003, 2014, VolvoPlatform.P2),
        new ModelRange("XC90", 2016, 2026, VolvoPlatform.SPA_CMA)
    };

    internal static string[] GetModels()
    {
        return new[] { "C30", "C70", "S40", "S60", "S80", "V50",
            "V60", "V70", "V40", "XC60", "XC70", "XC90" };
    }

    internal static int[] GetYearsForModel(string model)
    {
        var years = new SortedSet<int>();
        string normalized = (model ?? "").Trim().ToUpperInvariant();
        foreach (ModelRange range in Ranges)
            if (range.Model == normalized)
                for (int year = range.First; year <= range.Last; year++)
                    years.Add(year);
        if (normalized == "S40") years.Add(2004);
        if (normalized == "XC60") years.Add(2018);
        if (normalized == "XC90") years.Add(2015);
        if (normalized == "V40")
            for (int year = 2012; year <= 2019; year++) years.Add(year);
        int[] result = new int[years.Count];
        years.CopyTo(result);
        Array.Reverse(result);
        return result;
    }

    internal static VehicleResolution Resolve(string model, int modelYear)
    {
        string normalized = (model ?? "").Trim().ToUpperInvariant();
        VolvoPlatform platform = VolvoPlatform.Unknown;
        foreach (ModelRange range in Ranges)
            if (range.Model == normalized && modelYear >= range.First &&
                modelYear <= range.Last)
            {
                platform = range.Platform;
                break;
            }
        return BuildResolution(normalized, modelYear, platform);
    }

    internal static VehicleResolution ResolveForDecodedVin(string model,
        int modelYear, VolvoPlatform decodedPlatform)
    {
        VehicleResolution byYear = Resolve(model, modelYear);
        if (byYear.Platform == decodedPlatform) return byYear;
        string normalized = (model ?? "").Trim().ToUpperInvariant();
        if ((normalized == "S40" && modelYear == 2004 &&
             decodedPlatform == VolvoPlatform.P1) ||
            (normalized == "XC60" && modelYear == 2018 &&
             (decodedPlatform == VolvoPlatform.P3 ||
              decodedPlatform == VolvoPlatform.SPA_CMA)))
            return BuildResolution(normalized, modelYear, decodedPlatform);
        return byYear;
    }

    private static VehicleResolution BuildResolution(string normalized,
        int modelYear, VolvoPlatform platform)
    {
        if (platform == VolvoPlatform.Unknown)
            return new VehicleResolution(normalized, modelYear, platform,
                CemSecurityArchitecture.Unknown, false, 0, 0, "",
                BoundaryNote(normalized, modelYear));
        if (platform == VolvoPlatform.SPA_CMA)
            return new VehicleResolution(normalized, modelYear, platform,
                CemSecurityArchitecture.SPA_KVM_Unsupported, false, 0, 0,
                "", "SPA/CMA security is not supported by the P1/P2/P3 tools.");

        CemSecurityArchitecture architecture;
        string note = "Confirm the live CEM identity before a diagnostic session.";
        int hsBaud = 500000;
        if (platform == VolvoPlatform.P1)
        {
            architecture = modelYear < 2008 ?
                CemSecurityArchitecture.P1_9S12_Early :
                CemSecurityArchitecture.P1_9S12X_Facelift;
            note = "P1 CEM MCU family varies by part and live MCU ID.";
        }
        else if (platform == VolvoPlatform.P2)
        {
            bool early = modelYear <= 2004;
            architecture = early ? CemSecurityArchitecture.P2_Early_28F400 :
                CemSecurityArchitecture.P2_LShaped_M32C;
            hsBaud = early ? 250000 : 500000;
            note = early ?
                "Early CEM-B uses 250 kbps; the ESP P2 search in this build uses 500 kbps." :
                "Later P2 CEM variants require live identity confirmation.";
        }
        else
        {
            architecture = modelYear <= 2010 ?
                CemSecurityArchitecture.P3_PreFacelift_R32C :
                CemSecurityArchitecture.P3_Facelift_R5F_SPC;
            note = "P3 CEM silicon varies; verify it from the connected module.";
        }
        return new VehicleResolution(normalized, modelYear, platform,
            architecture, true, hsBaud, 125000,
            platform == VolvoPlatform.P3 ?
                @"DIY\hardware\Wiring_Example_P3.png" :
                @"DIY\hardware\ESP_P2_P3_Wiring.svg", note);
    }

    private static string BoundaryNote(string model, int year)
    {
        if (model == "S40" && year == 2004)
            return "2004 S40 can be the earlier X40 or new P1; inspect the vehicle and CEM before choosing a tool.";
        if (model == "XC60" && year == 2018)
            return "2018 XC60 overlaps P3 and SPA by market; decode its VIN and confirm the live CEM.";
        if (model == "XC90" && year == 2015)
            return "2015 XC90 is a transition year; confirm the chassis and live CEM.";
        if (model == "V40" && year >= 2012 && year <= 2019)
            return "This V40 generation is outside the verified P1/P2/P3 CEM map.";
        return "This model/year is outside the verified catalog.";
    }

    // A VIN is only an offline hint. Exact series codes are drawn from Volvo's
    // 2005-2008 decoder and later published VIN-prefix tables. Unknown codes
    // do not select a platform. The 7th-character US 30-year rule does not
    // apply to every export VIN, so the model's supported years disambiguate
    // the 10th-character year code instead.
    internal static bool TryDecodeVin(string vinInput, out string model,
        out int modelYear, out VolvoPlatform platform)
    {
        model = ""; modelYear = 0; platform = VolvoPlatform.Unknown;
        string vin = (vinInput ?? "").Trim().ToUpperInvariant();
        if (vin.Length != 17 ||
            !(vin.StartsWith("YV1", StringComparison.Ordinal) ||
              vin.StartsWith("YV4", StringComparison.Ordinal))) return false;
        foreach (char digit in vin)
            if (!((digit >= 'A' && digit <= 'Z' && digit != 'I' &&
                    digit != 'O' && digit != 'Q') ||
                  (digit >= '0' && digit <= '9'))) return false;
        if (!TryVinYear(vin[9], out modelYear)) return false;
        string series = vin.Substring(3, 2);
        model = VinSeriesModel(series, modelYear);
        if (model.Length == 0) { modelYear = 0; return false; }
        VehicleResolution resolved = Resolve(model, modelYear);
        if (resolved.Platform == VolvoPlatform.Unknown)
        {
            if (model == "S40" && modelYear == 2004 &&
                (series == "MS" || series == "MH"))
                platform = VolvoPlatform.P1;
            else if (model == "XC60" && modelYear == 2018 &&
                series == "DZ") platform = VolvoPlatform.P3;
            else if (model == "XC60" && modelYear == 2018 &&
                series == "UZ") platform = VolvoPlatform.SPA_CMA;
            else { model = ""; modelYear = 0; return false; }
            return true;
        }
        platform = resolved.Platform;
        return true;
    }

    private static bool TryVinYear(char code, out int year)
    {
        year = 0;
        if (code == 'X') { year = 1999; return true; }
        if (code == 'Y') { year = 2000; return true; }
        if (code >= '1' && code <= '9')
        { year = 2000 + (code - '0'); return true; }
        int index = "ABCDEFGHJKLMNPRST".IndexOf(code);
        if (index < 0) return false;
        year = 2010 + index;
        return true;
    }

    private static string VinSeriesModel(string code, int year)
    {
        if (code == "MS" || code == "MH") return "S40";
        if (code == "MW" || code == "MJ") return "V50";
        if (code == "MK") return "C30";
        if (code == "MC") return "C70";
        if (year <= 2009 && (code == "RS" || code == "RH")) return "S60";
        if (year <= 2007 && (code == "SW" || code == "SJ")) return "V70";
        if (year <= 2007 && code == "SZ") return "XC70";
        if (year >= 2008 && (code == "BW" || code == "BJ")) return "V70";
        if (year >= 2008 && code == "BZ") return "XC70";
        if (year <= 2006 && code[0] == 'T') return "S80";
        if (year >= 2007 && (code == "AS" || code == "AH" || code == "AR")) return "S80";
        if (year >= 2011 && year <= 2018 && (code == "FS" || code == "FH")) return "S60";
        if (year >= 2011 && year <= 2018 && (code == "FW" || code == "GW")) return "V60";
        if (year >= 2009 && year <= 2018 && code == "DZ") return "XC60";
        if (code == "UZ" && year >= 2018) return "XC60";
        if ((code == "LF" || code == "LE") && year >= 2016)
            return "XC90";
        if (code[0] == 'C' && year <= 2014) return "XC90";
        return "";
    }

    // Only parts observed/classified in the frozen source or this bench are
    // used to block a mismatch. This table is never an eligibility gate.
    internal static bool VerifyLivePartAgainstSelection(
        VehicleResolution selected, ulong livePartNumber,
        out VolvoPlatform detectedPlatform, out string effectiveProtocol,
        out string mismatchMessage)
    {
        detectedPlatform = KnownPartPlatform(livePartNumber);
        effectiveProtocol = selected == null ? "" :
            selected.Platform.ToString();
        mismatchMessage = "";
        if (selected == null) return true;
        if (!selected.Supported)
        {
            mismatchMessage = selected.Note;
            return false;
        }
        if (detectedPlatform != VolvoPlatform.Unknown &&
            selected.Platform != detectedPlatform)
        {
            mismatchMessage = "Live CEM part " +
                livePartNumber.ToString(CultureInfo.InvariantCulture) +
                " is classified as " + detectedPlatform +
                ", but the selected vehicle is " + selected.Platform +
                ". Check the model/year and physical module before continuing.";
            return false;
        }
        return true;
    }

    private static VolvoPlatform KnownPartPlatform(ulong part)
    {
        switch (part)
        {
            case 8690719: case 8690720: case 8690721: case 8690722:
            case 30765471: case 30728906: case 30765015:
            case 31254317: case 31254903:
            case 31327215: case 31254749: case 31296881:
                return VolvoPlatform.P1;
            case 30728542: case 30786890: case 8645716:
                return VolvoPlatform.P2;
            default: return VolvoPlatform.Unknown;
        }
    }
}
