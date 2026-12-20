using System;

internal static class VehicleCatalogTests
{
    private static int checks;
    private static void Check(bool value, string detail)
    {
        checks++;
        if (!value) throw new Exception(detail);
    }

    public static void Main()
    {
        VehicleResolution v50 = VehicleCatalog.Resolve("V50", 2008);
        Check(v50.Platform == VolvoPlatform.P1 && v50.HsCanBaud == 500000,
            "2008 V50 selects P1");
        VehicleResolution s60 = VehicleCatalog.Resolve("S60", 2003);
        Check(s60.Platform == VolvoPlatform.P2 && s60.HsCanBaud == 250000 &&
            s60.Architecture == CemSecurityArchitecture.P2_Early_28F400,
            "2003 S60 selects early P2 250 kbps");
        Check(VehicleCatalog.Resolve("XC90", 2012).Platform ==
            VolvoPlatform.P2, "2012 XC90 is P2");
        Check(!VehicleCatalog.Resolve("XC90", 2020).Supported &&
            VehicleCatalog.Resolve("XC90", 2020).Platform ==
            VolvoPlatform.SPA_CMA, "2020 XC90 is blocked SPA");
        Check(VehicleCatalog.Resolve("S40", 2004).Platform ==
            VolvoPlatform.Unknown, "2004 S40 transition is unresolved");
        Check(VehicleCatalog.Resolve("XC60", 2018).Platform ==
            VolvoPlatform.Unknown, "2018 XC60 transition is unresolved");
        Check(VehicleCatalog.Resolve("V40", 2015).Platform ==
            VolvoPlatform.Unknown, "later V40 CEM map is unverified");

        string model;
        int year;
        VolvoPlatform platform;
        Check(VehicleCatalog.TryDecodeVin("YV1MW00008A123456",
            out model, out year, out platform) && model == "V50" &&
            year == 2008 && platform == VolvoPlatform.P1,
            "YV1MW 2008 decodes V50 P1");
        Check(VehicleCatalog.TryDecodeVin("YV1FS0000C2123456",
            out model, out year, out platform) && model == "S60" &&
            year == 2012 && platform == VolvoPlatform.P3,
            "YV1FS 2012 decodes S60 P3 even for export numeric position 7");
        Check(!VehicleCatalog.TryDecodeVin("YV1FS0000C21234I6",
            out model, out year, out platform), "I is invalid in a VIN");
        Check(!VehicleCatalog.TryDecodeVin("YV1ZZ0000C2123456",
            out model, out year, out platform),
            "unknown VIN series cannot route a workflow");
        Check(!VehicleCatalog.TryDecodeVin("YV1FS00008A123456",
            out model, out year, out platform),
            "P3 S60 series cannot route a 2008 P2 workflow");
        Check(!VehicleCatalog.TryDecodeVin("YV1RS0000C2123456",
            out model, out year, out platform),
            "P2 S60 series cannot route a 2012 P3 workflow");
        Check(!VehicleCatalog.TryDecodeVin("YV1DZ0000L2123456",
            out model, out year, out platform),
            "P3 XC60 series cannot route a 2020 SPA workflow");
        Check(VehicleCatalog.TryDecodeVin("YV1UZ0000J2123456",
            out model, out year, out platform) && model == "XC60" &&
            year == 2018 && platform == VolvoPlatform.SPA_CMA &&
            !VehicleCatalog.ResolveForDecodedVin(model, year, platform).Supported,
            "2018 XC60 UZ VIN routes to unsupported SPA");
        Check(VehicleCatalog.TryDecodeVin("YV1DZ0000J2123456",
            out model, out year, out platform) && model == "XC60" &&
            year == 2018 && platform == VolvoPlatform.P3 &&
            VehicleCatalog.ResolveForDecodedVin(model, year, platform).Supported,
            "2018 XC60 DZ VIN routes to P3");

        VolvoPlatform detected;
        string protocol, message;
        Check(!VehicleCatalog.VerifyLivePartAgainstSelection(s60,
            31327215, out detected, out protocol, out message) &&
            detected == VolvoPlatform.P1 && message.Length > 0,
            "known P1 part is blocked against P2 selection");
        Check(VehicleCatalog.VerifyLivePartAgainstSelection(v50,
            31327215, out detected, out protocol, out message) &&
            protocol == "P1", "31327215 keeps validated P1 protocol");
        Check(VehicleCatalog.VerifyLivePartAgainstSelection(s60,
            99999999, out detected, out protocol, out message) &&
            detected == VolvoPlatform.Unknown,
            "unlisted part is not an eligibility gate");
        Check(VehicleCatalog.VerifyLivePartAgainstSelection(s60,
            8645716, out detected, out protocol, out message) &&
            detected == VolvoPlatform.P2,
            "live early CEM-B part 8645716 is recognized as P2");
        Check(!VehicleCatalog.VerifyLivePartAgainstSelection(
            VehicleCatalog.Resolve("XC90", 2020), 8645716,
            out detected, out protocol, out message),
            "SPA selection blocks P1/P2/P3 flow");
        Console.WriteLine("Vehicle catalog: " + checks + " checks passed.");
    }
}
