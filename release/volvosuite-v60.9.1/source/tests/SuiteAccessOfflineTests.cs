using System;
using System.Collections.Generic;
using System.IO;
using System.Net;

internal static class SuiteAccessOfflineTests
{
    private static int checks;
    private static void Check(bool actual, string name)
    {
        checks++;
        if (!actual) throw new Exception("Failed: " + name);
    }

    private static int Main()
    {
        var issued = new DateTime(2026, 12, 13, 12, 0, 0, DateTimeKind.Utc);
        var end = issued.AddDays(30);
        string machine = Environment.MachineName;
        string id = "11111111-2222-3333-4444-555555555555";
        Func<DateTime, DateTime, DateTime, string, string, bool> allowed =
            delegate(DateTime now, DateTime last, DateTime periodEnd,
                string account, string leaseMachine) {
                return SuiteAccess.OfflineLeaseEligible(now, issued, last,
                    periodEnd, id, account, leaseMachine);
            };
        Check(allowed(issued.AddHours(1), issued, end, id, machine), "one hour valid");
        Check(allowed(issued.AddHours(71).AddMinutes(59), issued.AddHours(24),
            end, id, machine), "within 72h valid");
        Check(!allowed(issued.AddHours(72), issued, end, id, machine), "72h boundary");
        Check(!allowed(issued.AddHours(60), issued.AddHours(48),
            issued.AddHours(60), id, machine), "paid period caps offline lease");
        Check(!allowed(issued.AddHours(1), issued, issued.AddMinutes(30), id, machine),
            "subscription period end");
        Check(!allowed(issued.AddHours(1), issued.AddHours(2), end, id, machine),
            "clock rollback");
        Check(!allowed(issued.AddHours(1), issued, end,
            "99999999-2222-3333-4444-555555555555", machine), "other account");
        Check(!allowed(issued.AddHours(1), issued, end, id, "another-machine"),
            "other machine");
        Check(!allowed(issued.AddHours(1), issued.AddMinutes(-1), end, id, machine),
            "invalid last-seen time");
        Check(SuiteAccess.TransientNetworkFailure(WebExceptionStatus.Timeout),
            "timeout permits grace");
        Check(SuiteAccess.TransientNetworkFailure(WebExceptionStatus.NameResolutionFailure),
            "DNS failure permits grace");
        Check(SuiteAccess.TransientNetworkFailure(WebExceptionStatus.ConnectFailure),
            "connect failure permits grace");
        Check(!SuiteAccess.TransientNetworkFailure(WebExceptionStatus.ProtocolError),
            "HTTP response never permits grace");
        Check(SuiteAccess.ValidAccountEmail("reader@example.com"),
            "registration email accepted");
        Check(!SuiteAccess.ValidAccountEmail("reader.example.com"),
            "registration email requires at sign");
        Check(!SuiteAccess.ValidAccountEmail("Reader <reader@example.com>"),
            "registration rejects display name");
        Check(!SuiteAccess.ValidAccountEmail("reader@example.com\r\nX-Test: yes"),
            "registration rejects header injection");
        Check(SuiteAccess.RegistrationInputError("reader@example.com",
            "eightchars", "eightchars") == "", "registration valid fields");
        Check(SuiteAccess.RegistrationInputError("reader@example.com",
            "short", "short").Length > 0, "registration minimum password");
        Check(SuiteAccess.RegistrationInputError("reader@example.com",
            "eightchars", "otherpass").Length > 0,
            "registration confirms password");
        Check(!SuiteAccess.SignupHasSession(new Dictionary<string, object> {
            {"id", "11111111-2222-3333-4444-555555555555"}
        }), "signup confirmation response has no session");
        Check(SuiteAccess.SignupHasSession(new Dictionary<string, object> {
            {"access_token", "access"}, {"refresh_token", "refresh"}
        }), "signup auto-confirm session recognized");
        bool partialSignupRejected = false;
        try { SuiteAccess.SignupHasSession(new Dictionary<string, object> {
            {"access_token", "access"}
        }); } catch (InvalidDataException) { partialSignupRejected = true; }
        Check(partialSignupRejected, "signup partial session rejected");
        Check(SuiteAccess.DescribeRecoveryFailure((HttpStatusCode)429, "")
            .Contains("Wait"), "recovery rate limit message");
        string recoveryUrl = SuiteAccess.RecoveryRequestUrl();
        Check(recoveryUrl.StartsWith(
            "https://fmaquvuylatbuqmilofl.supabase.co/auth/v1/recover?redirect_to=",
            StringComparison.Ordinal), "recovery uses GoTrue redirect query");
        Check(Uri.UnescapeDataString(new Uri(recoveryUrl).Query.Substring(
            "?redirect_to=".Length)) == SuiteAccess.AccountAuthRedirect,
            "recovery redirect reaches allowlisted callback");
        string signupUrl = SuiteAccess.SignupRequestUrl();
        Check(signupUrl.StartsWith(
            "https://fmaquvuylatbuqmilofl.supabase.co/auth/v1/signup?redirect_to=",
            StringComparison.Ordinal), "signup uses GoTrue redirect query");
        Check(Uri.UnescapeDataString(new Uri(signupUrl).Query.Substring(
            "?redirect_to=".Length)) == SuiteAccess.AccountAuthRedirect,
            "signup confirmation reaches allowlisted callback");
        Check(SuiteAccess.DescribeCheckoutResetFailure(HttpStatusCode.Conflict)
            .Contains("Nothing was reset"), "active checkout reset refused");
        Check(SuiteAccess.DescribeCheckoutResetFailure(HttpStatusCode.ServiceUnavailable)
            .Contains("could not verify"), "unverifiable checkout fails closed");
        Check(SuiteAccess.DescribeCheckoutResetFailure(HttpStatusCode.NotFound)
            .Contains("not available"), "missing reset route is not success");
        Check(SuiteAccess.DescribeCheckoutResetFailure(HttpStatusCode.MethodNotAllowed)
            .Contains("Publish"), "undeployed reset method is not success");
        var reopen = SuiteAccess.ParseCheckoutResetResult(new Dictionary<string, object> {
            {"status", "pending"},
            {"approval_url", "https://www.paypal.com/checkoutnow?token=EXAMPLE123"},
            {"order_id", "EXAMPLE123"}
        });
        Check(reopen.Status == "pending" && reopen.ApprovalUrl.StartsWith(
            "https://www.paypal.com/", StringComparison.Ordinal),
            "verified pending checkout link reopens");
        bool invalidApprovalRejected = false;
        try { SuiteAccess.ParseCheckoutResetResult(new Dictionary<string, object> {
            {"status", "pending"}, {"approval_url", "https://example.com/fake"}
        }); } catch (InvalidDataException) { invalidApprovalRejected = true; }
        Check(invalidApprovalRejected, "untrusted checkout link rejected");
        Check(SuiteAccess.ParseCheckoutResetResult(new Dictionary<string, object> {
            {"status", "activated"}
        }).Status == "activated", "server activation refreshes access");
        var passOffer = new Dictionary<string, object> {
            {"subscription_checkout_open", true},
            {"price_usd", "50.00"},
            {"duration_hours", 72},
            {"auto_renews", false}
        };
        Check(SuiteAccess.PassOfferMatches(passOffer), "one-time 72h pass accepted");
        passOffer["price_usd"] = "5.00";
        Check(!SuiteAccess.PassOfferMatches(passOffer), "old monthly price rejected");
        passOffer["price_usd"] = "50.00";
        passOffer["auto_renews"] = true;
        Check(!SuiteAccess.PassOfferMatches(passOffer), "automatic renewal rejected");
        passOffer["auto_renews"] = false;
        passOffer["duration_hours"] = 48;
        Check(!SuiteAccess.PassOfferMatches(passOffer), "wrong pass duration rejected");
        passOffer["duration_hours"] = 72;
        passOffer.Remove("auto_renews");
        Check(!SuiteAccess.PassOfferMatches(passOffer), "missing renewal term rejected");
        Check(SuiteAccess.IsAllowedPayPalUrl(
            "https://www.paypal.com/checkoutnow?token=EXAMPLE123"),
            "one-time PayPal approval host accepted");
        string path = Path.Combine(Path.GetTempPath(), "VolvoSuite-lease-test-" +
            Guid.NewGuid().ToString("N") + ".dat");
        try {
            SuiteAccess.WriteProtectedEmail(path, "lease-dpapi-roundtrip");
            Check(SuiteAccess.ReadProtectedEmail(path) == "lease-dpapi-roundtrip",
                "DPAPI CurrentUser roundtrip");
            Check(File.ReadAllText(path).IndexOf("lease-dpapi-roundtrip",
                StringComparison.Ordinal) < 0, "lease encrypted on disk");
        } finally { if (File.Exists(path)) File.Delete(path); }
        Console.WriteLine("SuiteAccess offline lease: " + checks + " checks passed.");
        return 0;
    }
}
