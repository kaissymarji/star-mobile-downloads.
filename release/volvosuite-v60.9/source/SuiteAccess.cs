// Volvo Suite account and paid module delivery.
// Public configuration only; no PayPal or Supabase secret belongs in this client.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Net.Mail;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed class SuiteModule
{
    internal string Id;
    internal string Filename;
    internal long Bytes;
    internal string Sha256;
}

internal sealed class SuiteSubscriptionInactiveException : UnauthorizedAccessException
{
    internal SuiteSubscriptionInactiveException(string message) : base(message) { }
}

internal sealed class CheckoutResetResult
{
    internal string Status;
    internal string ApprovalUrl;
}

internal sealed class SuiteNetworkUnavailableException : IOException
{
    internal SuiteNetworkUnavailableException(string message, Exception cause)
        : base(message, cause) { }
}

internal sealed class SuiteOfflineLease
{
    internal string AccountId;
    internal string Machine;
    internal DateTime IssuedUtc;
    internal DateTime LastSeenUtc;
    internal DateTime SubscriptionEndUtc;
    internal List<SuiteModule> Modules = new List<SuiteModule>();
}

internal static class SuiteAccess
{
    internal const string DownloadPage =
        "https://kaissymarji.github.io/star-mobile-downloads./volvo-suite.html";
    // Already allowlisted in the V200 Supabase Auth project. Its live page
    // accepts signup confirmation and forwards recovery to the password form.
    internal const string AccountAuthRedirect =
        "https://kaissymarji.github.io/star-mobile-downloads./community.html";
    private const string Service =
        "https://marji-cem-reader-delivery.tranquilpangolin9.chatgpt.site";
    private const string Supabase =
        "https://fmaquvuylatbuqmilofl.supabase.co";
    private const string PublishableKey =
        "sb_publishable_HEW6E3bD25ll8FSIdNgd9A_s3BcOgK_";
    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static string token;
    private static bool offlineLeaseActive;
    private static string currentAccountId;
    internal const int PassHours = 72;
    internal const string PassPriceUsd = "50.00";
    private static readonly TimeSpan OfflineWindow = TimeSpan.FromHours(PassHours);

    internal static string DataRoot
    {
        get { return Path.Combine(Environment.GetFolderPath(
            Environment.SpecialFolder.LocalApplicationData), "VolvoSuite"); }
    }

    private static string TokenFile { get { return Path.Combine(DataRoot, "account.dat"); } }
    private static string EmailFile { get { return Path.Combine(DataRoot, "account-email.dat"); } }
    private static string AccountIdFile { get { return Path.Combine(DataRoot, "account-id.dat"); } }
    private static string LeaseFile { get { return Path.Combine(DataRoot, "offline-lease.dat"); } }
    internal static bool HasSavedAccount { get { return File.Exists(TokenFile); } }
    internal static bool OfflineLeaseActive { get { return offlineLeaseActive; } }

    internal static string RememberedEmail
    {
        get {
            try {
                return ReadProtectedEmail(EmailFile);
            } catch (IOException) { return ""; }
              catch (CryptographicException) { return ""; }
              catch (UnauthorizedAccessException) { return ""; }
        }
    }

    // Keep the email after a failed password attempt, but never store the password.
    internal static void RememberEmail(string email)
    {
        if (String.IsNullOrWhiteSpace(email)) return;
        WriteProtectedEmail(EmailFile, email.Trim());
    }

    internal static string ReadProtectedEmail(string path)
    {
        if (!File.Exists(path)) return "";
        byte[] plaintext = ProtectedData.Unprotect(File.ReadAllBytes(path),
            null, DataProtectionScope.CurrentUser);
        return Encoding.UTF8.GetString(plaintext).Trim();
    }

    internal static void WriteProtectedEmail(string path, string email)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path));
        byte[] encrypted = ProtectedData.Protect(
            Encoding.UTF8.GetBytes(email), null, DataProtectionScope.CurrentUser);
        string temporary = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try {
            File.WriteAllBytes(temporary, encrypted);
            if (File.Exists(path)) File.Replace(temporary, path, null);
            else File.Move(temporary, path);
        } finally {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }

    internal static bool OfflineLeaseEligible(DateTime nowUtc, DateTime issuedUtc,
        DateTime lastSeenUtc, DateTime subscriptionEndUtc,
        string expectedAccountId, string leaseAccountId, string leaseMachine)
    {
        return !String.IsNullOrEmpty(expectedAccountId) &&
            String.Equals(expectedAccountId, leaseAccountId, StringComparison.Ordinal) &&
            String.Equals(Environment.MachineName, leaseMachine,
                StringComparison.OrdinalIgnoreCase) &&
            issuedUtc <= nowUtc && lastSeenUtc >= issuedUtc && lastSeenUtc <= nowUtc &&
            issuedUtc <= DateTime.MaxValue.Subtract(OfflineWindow) &&
            nowUtc < issuedUtc.Add(OfflineWindow) &&
            nowUtc < subscriptionEndUtc;
    }

    private static string AccountIdFrom(Dictionary<string, object> response)
    {
        object raw;
        var user = response.TryGetValue("user", out raw) ?
            raw as Dictionary<string, object> : null;
        string id = user == null ? "" : GetString(user, "id");
        Guid parsed;
        return Guid.TryParse(id, out parsed) ? parsed.ToString("D") : "";
    }

    private static DateTime ParseLeaseTime(Dictionary<string, object> row,
        string field)
    {
        long ticks;
        if (!Int64.TryParse(GetString(row, field), NumberStyles.None,
            CultureInfo.InvariantCulture, out ticks) || ticks < DateTime.MinValue.Ticks ||
            ticks > DateTime.MaxValue.Ticks)
            throw new InvalidDataException("Invalid offline lease date.");
        return new DateTime(ticks, DateTimeKind.Utc);
    }

    private static SuiteOfflineLease ReadLease()
    {
        string raw = ReadProtectedEmail(LeaseFile);
        if (String.IsNullOrEmpty(raw)) return null;
        var data = Json.DeserializeObject(raw) as Dictionary<string, object>;
        if (data == null || GetString(data, "version") != "1")
            throw new InvalidDataException("Invalid offline lease.");
        var lease = new SuiteOfflineLease {
            AccountId = GetString(data, "accountId"),
            Machine = GetString(data, "machine"),
            IssuedUtc = ParseLeaseTime(data, "issuedUtc"),
            LastSeenUtc = ParseLeaseTime(data, "lastSeenUtc"),
            SubscriptionEndUtc = ParseLeaseTime(data, "subscriptionEndUtc")
        };
        object rawModules;
        if (data.TryGetValue("modules", out rawModules) && rawModules is IEnumerable)
        foreach (object item in (IEnumerable)rawModules)
        {
            var row = item as Dictionary<string, object>;
            if (row == null) throw new InvalidDataException("Invalid offline modules.");
            var module = new SuiteModule {
                Id = GetString(row, "id"), Filename = GetString(row, "filename"),
                Sha256 = GetString(row, "sha256"), Bytes = GetLong(row, "bytes")
            };
            if (!AllowedId(module.Id) || module.Bytes < 1 ||
                module.Bytes > 100L * 1024L * 1024L ||
                module.Sha256.Length != 64 || !IsHex(module.Sha256))
                throw new InvalidDataException("Invalid offline module metadata.");
            lease.Modules.Add(module);
        }
        return lease;
    }

    private static void WriteLease(SuiteOfflineLease lease)
    {
        var modules = new List<Dictionary<string, object>>();
        foreach (SuiteModule module in lease.Modules)
            modules.Add(new Dictionary<string, object> {
                {"id", module.Id}, {"filename", module.Filename},
                {"bytes", module.Bytes}, {"sha256", module.Sha256}
            });
        var data = new Dictionary<string, object> {
            {"version", "1"}, {"accountId", lease.AccountId},
            {"machine", lease.Machine},
            {"issuedUtc", lease.IssuedUtc.Ticks.ToString(CultureInfo.InvariantCulture)},
            {"lastSeenUtc", lease.LastSeenUtc.Ticks.ToString(CultureInfo.InvariantCulture)},
            {"subscriptionEndUtc", lease.SubscriptionEndUtc.Ticks.ToString(CultureInfo.InvariantCulture)},
            {"modules", modules}
        };
        WriteProtectedEmail(LeaseFile, Json.Serialize(data));
    }

    private static void DeleteLease()
    {
        offlineLeaseActive = false;
        if (File.Exists(LeaseFile)) File.Delete(LeaseFile);
    }

    private static void SaveOnlineLease(DateTime subscriptionEndUtc)
    {
        offlineLeaseActive = false;
        if (String.IsNullOrEmpty(currentAccountId)) return;
        try {
            SuiteOfflineLease prior = null;
            try { prior = ReadLease(); }
            catch (InvalidDataException) { DeleteLease(); }
            catch (CryptographicException) { DeleteLease(); }
            catch (ArgumentException) { DeleteLease(); }
            catch (InvalidOperationException) { DeleteLease(); }
            DateTime now = DateTime.UtcNow;
            if (prior != null && prior.LastSeenUtc > now) {
                DeleteLease(); // A rollback cannot renew an offline lease.
                return;
            }
            var lease = new SuiteOfflineLease {
                AccountId = currentAccountId,
                Machine = Environment.MachineName,
                IssuedUtc = now,
                LastSeenUtc = now,
                SubscriptionEndUtc = subscriptionEndUtc
            };
            if (prior != null && prior.AccountId == currentAccountId &&
                prior.Machine == lease.Machine)
                lease.Modules = prior.Modules;
            WriteLease(lease);
        } catch (IOException) { /* Online entitlement remains valid. */ }
          catch (CryptographicException) { /* Grace needs DPAPI. */ }
          catch (UnauthorizedAccessException) { /* Grace needs storage. */ }
          catch (ArgumentException) { /* A damaged lease cannot be reused. */ }
          catch (InvalidOperationException) { /* A damaged lease cannot be reused. */ }
    }

    private static DateTime UseOfflineLease()
    {
        try {
            string savedId = ReadProtectedEmail(AccountIdFile);
            SuiteOfflineLease lease = ReadLease();
            DateTime now = DateTime.UtcNow;
            if (lease == null || !OfflineLeaseEligible(now, lease.IssuedUtc,
                lease.LastSeenUtc, lease.SubscriptionEndUtc, savedId,
                lease.AccountId, lease.Machine)) {
                DeleteLease();
                throw new UnauthorizedAccessException("Offline Volvo Suite access has expired. Reconnect and check access.");
            }
            lease.LastSeenUtc = now;
            WriteLease(lease); // A failed write cannot safely guard clock rollback.
            offlineLeaseActive = true;
            currentAccountId = savedId;
            return lease.SubscriptionEndUtc < lease.IssuedUtc.Add(OfflineWindow) ?
                lease.SubscriptionEndUtc : lease.IssuedUtc.Add(OfflineWindow);
        } catch (CryptographicException) {
            throw new UnauthorizedAccessException("Saved offline access cannot be verified. Reconnect and sign in.");
        } catch (InvalidDataException) {
            throw new UnauthorizedAccessException("Saved offline access cannot be verified. Reconnect and sign in.");
        } catch (ArgumentException) {
            throw new UnauthorizedAccessException("Saved offline access cannot be verified. Reconnect and sign in.");
        } catch (InvalidOperationException) {
            throw new UnauthorizedAccessException("Saved offline access cannot be verified. Reconnect and sign in.");
        }
    }

    static SuiteAccess()
    {
        ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072; // TLS 1.2
    }

    internal static void SignIn(string email, string password)
    {
        if (String.IsNullOrWhiteSpace(email) || String.IsNullOrEmpty(password))
            throw new InvalidOperationException("Enter your V200 account email and password.");
        var request = new Dictionary<string, object> {
            {"email", email.Trim()}, {"password", password}
        };
        WithRefreshLock(delegate {
            var response = RequestJson(
                Supabase + "/auth/v1/token?grant_type=password", "POST",
                Json.Serialize(request), null, true);
            SaveSession(response, true);
            return true;
        });
    }

    internal static bool ValidAccountEmail(string email)
    {
        if (String.IsNullOrWhiteSpace(email)) return false;
        string value = email.Trim();
        if (value.Length > 254 || value.IndexOfAny(new char[] {'\r', '\n'}) >= 0)
            return false;
        try {
            var parsed = new MailAddress(value);
            return String.Equals(parsed.Address, value,
                StringComparison.OrdinalIgnoreCase) && parsed.Host.IndexOf('.') > 0;
        } catch (FormatException) { return false; }
    }

    internal static string RegistrationInputError(string email, string password,
        string confirmation)
    {
        if (!ValidAccountEmail(email)) return "Enter a valid email address.";
        if (String.IsNullOrEmpty(password) || password.Length < 8)
            return "Use a password of at least 8 characters.";
        if (password.Length > 1024) return "The password is too long.";
        if (!String.Equals(password, confirmation, StringComparison.Ordinal))
            return "The two passwords do not match.";
        return "";
    }

    // GoTrue may return only a user when email confirmation is required, or
    // access/refresh tokens when this project's confirmation policy changes.
    // Do not persist a partial signup response as a signed-in session.
    internal static bool SignupHasSession(Dictionary<string, object> response)
    {
        if (response == null) throw new InvalidDataException(
            "Account creation response was missing.");
        string access = GetString(response, "access_token");
        string refresh = GetString(response, "refresh_token");
        if (SessionTokensValid(access, refresh)) return true;
        if (access.Length != 0 || refresh.Length != 0)
            throw new InvalidDataException("Account creation returned a partial session.");
        object user;
        if (GetString(response, "id").Length != 0 ||
            (response.TryGetValue("user", out user) &&
             user is Dictionary<string, object> &&
             GetString((Dictionary<string, object>)user, "id").Length != 0))
            return false;
        throw new InvalidDataException("Account creation response was incomplete. Try signing in after confirming your email.");
    }

    internal static bool RegisterAccount(string email, string password,
        string confirmation)
    {
        string error = RegistrationInputError(email, password, confirmation);
        if (error.Length != 0) throw new InvalidOperationException(error);
        var response = RequestJson(SignupRequestUrl(), "POST",
            Json.Serialize(new Dictionary<string, object> {
                {"email", email.Trim()}, {"password", password}
            }), null, true, false);
        if (!SignupHasSession(response)) return false;
        WithRefreshLock(delegate { SaveSession(response, false); return true; });
        return true;
    }

    internal static void RequestPasswordReset(string email)
    {
        if (!ValidAccountEmail(email))
            throw new InvalidOperationException("Enter a valid email address.");
        // Use the verified allowlisted callback instead of an unknown SITE_URL.
        // Success intentionally reveals nothing about whether the address exists.
        RequestJson(RecoveryRequestUrl(), "POST",
            Json.Serialize(new Dictionary<string, object> {
                {"email", email.Trim()}
            }), null, true, false);
    }

    internal static string RecoveryRequestUrl()
    {
        return Supabase + "/auth/v1/recover?redirect_to=" +
            Uri.EscapeDataString(AccountAuthRedirect);
    }

    internal static string SignupRequestUrl()
    {
        return Supabase + "/auth/v1/signup?redirect_to=" +
            Uri.EscapeDataString(AccountAuthRedirect);
    }

    internal static void SignOut()
    {
        WithRefreshLock(delegate {
            token = null;
            currentAccountId = null;
            if (File.Exists(TokenFile)) File.Delete(TokenFile);
            if (File.Exists(AccountIdFile)) File.Delete(AccountIdFile);
            DeleteLease();
            return true;
        });
    }

    // Create the one-time pass checkout with the saved V200 account token so
    // PayPal approval is bound to that account even when the browser is signed out.
    internal static bool PassOfferMatches(Dictionary<string, object> status)
    {
        object renews;
        return status != null &&
            GetBool(status, "subscription_checkout_open") &&
            GetString(status, "price_usd") == PassPriceUsd &&
            GetLong(status, "duration_hours") == PassHours &&
            status.TryGetValue("auto_renews", out renews) &&
            renews is bool && !(bool)renews;
    }

    internal static string BeginSubscriptionCheckout()
    {
        var status = RequestJson(Service + "/suite/api/status", "GET", null, null, false);
        if (!GetBool(status, "subscription_checkout_open"))
            throw new InvalidOperationException(
                "Volvo Suite passes are not available yet. Please try again later.");
        if (!PassOfferMatches(status))
            throw new InvalidDataException(
                "The PayPal offer did not match a one-time $50 USD, 72-hour pass. No checkout was started.");
        return WithRefreshLock(delegate {
            string refresh = LoadRefresh();
            if (String.IsNullOrEmpty(refresh))
                throw new UnauthorizedAccessException(
                    "Sign in to your V200 account in Volvo Suite before opening PayPal.");
            var auth = RequestJson(Supabase + "/auth/v1/token?grant_type=refresh_token",
                "POST", Json.Serialize(new Dictionary<string, object> {
                    {"refresh_token", refresh}
                }), null, true);
            SaveSession(auth, false);
            var checkout = RequestJson(Service + "/suite/api/subscription",
                "POST", "{}", token, false, true, Guid.NewGuid().ToString("D"));
            string approval = GetString(checkout, "approval_url");
            if (!IsAllowedPayPalUrl(approval))
                throw new InvalidDataException("The pass service returned an invalid PayPal link.");
            return approval;
        });
    }

    // The server checks PayPal before changing a checkout record. An approval
    // link that remains open at PayPal must be reused, not silently replaced.
    // Saved login and offline lease stay put.
    internal static CheckoutResetResult ResetPendingCheckout()
    {
        return WithRefreshLock(delegate {
            string refresh = LoadRefresh();
            if (String.IsNullOrEmpty(refresh))
                throw new UnauthorizedAccessException(
                    "Sign in to your V200 account before resetting checkout.");
            var auth = RequestJson(Supabase +
                "/auth/v1/token?grant_type=refresh_token", "POST",
                Json.Serialize(new Dictionary<string, object> {
                    {"refresh_token", refresh}
                }), null, true);
            SaveSession(auth, false);
            try {
                ReadEntitlement();
                return new CheckoutResetResult { Status = "active" };
            } catch (SuiteSubscriptionInactiveException) {
                // Only a confirmed, currently inactive account may proceed.
            }
            var result = RequestJson(Service +
                "/suite/api/reset-pending-checkout", "POST", "{}", token, false);
            return ParseCheckoutResetResult(result);
        });
    }

    internal static CheckoutResetResult ParseCheckoutResetResult(
        Dictionary<string, object> result)
    {
        string state = GetString(result, "status");
        if (state == "reset" || state == "no_pending" || state == "active" ||
            state == "activated")
            return new CheckoutResetResult { Status = state };
        if (state == "pending" || state == "pending_reopen") {
            string approval = GetString(result, "approval_url");
            if (!IsAllowedPayPalUrl(approval))
                throw new InvalidDataException(
                    "The checkout service returned an invalid PayPal link.");
            return new CheckoutResetResult { Status = state, ApprovalUrl = approval };
        }
        throw new InvalidDataException(
            "The checkout service returned an unknown reset result.");
    }

    internal static bool IsAllowedPayPalUrl(string address)
    {
        Uri uri;
        return Uri.TryCreate(address, UriKind.Absolute, out uri) &&
            uri.Scheme == Uri.UriSchemeHttps && uri.Port == 443 &&
            uri.UserInfo.Length == 0 &&
            (uri.Host.Equals("www.paypal.com", StringComparison.OrdinalIgnoreCase) ||
             uri.Host.Equals("www.sandbox.paypal.com", StringComparison.OrdinalIgnoreCase));
    }

    // A successful online check issues a local DPAPI lease. Only a transient
    // network failure permits the bounded offline path; server rejection does not.
    internal static DateTime CheckEntitlement()
    {
        return WithRefreshLock(delegate {
            string refresh = LoadRefresh();
            if (String.IsNullOrEmpty(refresh))
                throw new UnauthorizedAccessException(
                    "Sign in to your V200 account in Volvo Suite.");
            var request = new Dictionary<string, object> {{"refresh_token", refresh}};
            try {
                var auth = RequestJson(
                    Supabase + "/auth/v1/token?grant_type=refresh_token", "POST",
                    Json.Serialize(request), null, true);
                SaveSession(auth, false);
                return ReadEntitlement();
            } catch (SuiteNetworkUnavailableException) {
                return UseOfflineLease();
            } catch (UnauthorizedAccessException) {
                DeleteLease();
                throw;
            }
        });
    }

    // SignIn has just received a valid access token. Check it directly instead
    // of rotating the refresh token twice before the first screen loads.
    internal static DateTime CheckEntitlementAfterSignIn()
    {
        return WithRefreshLock(delegate {
            if (String.IsNullOrEmpty(token))
                throw new UnauthorizedAccessException("Sign in to your V200 account in Volvo Suite.");
            try { return ReadEntitlement(); }
            catch (SuiteNetworkUnavailableException) { return UseOfflineLease(); }
            catch (UnauthorizedAccessException) { DeleteLease(); throw; }
        });
    }

    private static DateTime ReadEntitlement()
    {
        var entitlement = RequestJson(Service + "/suite/api/entitlement",
            "GET", null, token, false);
        if (!GetBool(entitlement, "active") ||
            !HasGrant(entitlement, "volvo_suite"))
            throw new SuiteSubscriptionInactiveException(
                "No active Volvo Suite paid access is linked to this V200 account.");
        DateTime end;
        if (!DateTime.TryParse(GetString(entitlement, "period_end"),
            CultureInfo.InvariantCulture,
            DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal, out end) ||
            end <= DateTime.UtcNow)
            throw new SuiteSubscriptionInactiveException(
                "The Volvo Suite paid access period has ended.");
        SaveOnlineLease(end);
        return end;
    }

    internal static List<SuiteModule> GetModules()
    {
        CheckEntitlement();
        return GetModulesForVerifiedSession();
    }

    // Call immediately after an entitlement check. The server repeats its own
    // live entitlement check before returning any module metadata.
    internal static List<SuiteModule> GetModulesForVerifiedSession()
    {
        if (offlineLeaseActive) {
            var lease = ReadLease();
            if (lease == null || lease.Modules.Count != 4 ||
                !OfflineLeaseEligible(DateTime.UtcNow, lease.IssuedUtc,
                    lease.LastSeenUtc, lease.SubscriptionEndUtc,
                    currentAccountId, lease.AccountId, lease.Machine))
                throw new UnauthorizedAccessException("Offline Volvo Suite module access cannot be verified. Reconnect to refresh your access.");
            return lease.Modules;
        }
        if (String.IsNullOrEmpty(token))
            throw new UnauthorizedAccessException("Sign in to your V200 account in Volvo Suite.");
        Dictionary<string, object> root;
        try {
            root = RequestJson(Service + "/suite/api/modules", "GET", null, token, false);
        } catch (SuiteNetworkUnavailableException) {
            UseOfflineLease();
            return GetModulesForVerifiedSession();
        }
        var result = new List<SuiteModule>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        object raw;
        if (!root.TryGetValue("modules", out raw) || !(raw is IEnumerable))
            throw new InvalidDataException("The module list is unavailable.");
        foreach (object item in (IEnumerable)raw)
        {
            var row = item as Dictionary<string, object>;
            if (row == null) throw new InvalidDataException("Invalid module list.");
            var module = new SuiteModule {
                Id = GetString(row, "id"),
                Filename = GetString(row, "filename"),
                Sha256 = GetString(row, "sha256").ToLowerInvariant(),
                Bytes = GetLong(row, "bytes")
            };
            if (!AllowedId(module.Id) || module.Bytes < 1 ||
                module.Bytes > 100L * 1024L * 1024L ||
                module.Sha256.Length != 64 || !IsHex(module.Sha256) ||
                !seen.Add(module.Id))
                throw new InvalidDataException("Invalid module metadata.");
            result.Add(module);
        }
        if (result.Count != 4) throw new InvalidDataException("Incomplete module list.");
        try {
            var lease = ReadLease();
            if (lease != null && lease.AccountId == currentAccountId &&
                lease.Machine == Environment.MachineName) {
                lease.Modules = result;
                WriteLease(lease);
            }
        } catch (IOException) { /* Online modules remain usable. */ }
          catch (CryptographicException) { /* Online modules remain usable. */ }
          catch (UnauthorizedAccessException) { /* Online modules remain usable. */ }
          catch (ArgumentException) { /* Online modules remain usable. */ }
          catch (InvalidOperationException) { /* Online modules remain usable. */ }
        return result;
    }

    internal static string InstalledPath(SuiteModule module)
    {
        return Path.Combine(DataRoot, "modules", module.Id, module.Sha256);
    }

    internal static string Install(SuiteModule module)
    {
        if (module == null || !AllowedId(module.Id))
            throw new ArgumentException("Unknown module.");
        CheckEntitlement();
        string destination = InstalledPath(module);
        if (Directory.Exists(destination))
        {
            if (!File.Exists(Path.Combine(destination, RequiredFile(module.Id))))
                throw new InvalidDataException(
                    "Installed module is incomplete. Move that module version aside and retry.");
            return destination;
        }
        if (offlineLeaseActive)
            throw new UnauthorizedAccessException("Reconnect to install a module. Offline access can open modules already installed on this PC.");
        string parent = Path.GetDirectoryName(destination);
        Directory.CreateDirectory(parent);
        string temporary = Path.Combine(parent, ".download-" + Guid.NewGuid().ToString("N"));
        string zip = temporary + ".zip";
        try
        {
            DownloadModule(module, zip);
            VerifyFile(zip, module.Bytes, module.Sha256);
            Directory.CreateDirectory(temporary);
            ExtractChecked(zip, temporary);
            if (!File.Exists(Path.Combine(temporary, RequiredFile(module.Id))))
                throw new InvalidDataException("Module ZIP is missing its expected program.");
            if (!Directory.Exists(destination)) Directory.Move(temporary, destination);
            return destination;
        }
        finally
        {
            if (File.Exists(zip)) File.Delete(zip);
            // A failed extraction is confined to a GUID path under the known
            // module store. Never remove a user-supplied or computed parent.
            string fullParent = Path.GetFullPath(parent).TrimEnd(Path.DirectorySeparatorChar)
                + Path.DirectorySeparatorChar;
            if (Directory.Exists(temporary) &&
                Path.GetFullPath(temporary).StartsWith(fullParent,
                    StringComparison.OrdinalIgnoreCase))
                Directory.Delete(temporary, true);
        }
    }

    private static void DownloadModule(SuiteModule module, string file)
    {
        var request = MakeRequest(Service + "/suite/api/module-download",
            "POST", token, false);
        request.ContentType = "application/json";
        byte[] body = Encoding.UTF8.GetBytes(
            Json.Serialize(new Dictionary<string, object> {{"module", module.Id}}));
        request.ContentLength = body.Length;
        using (var stream = request.GetRequestStream()) stream.Write(body, 0, body.Length);
        using (var response = (HttpWebResponse)request.GetResponse())
        using (var input = response.GetResponseStream())
        using (var output = File.Create(file))
        {
            byte[] buffer = new byte[65536];
            long total = 0;
            int read;
            while ((read = input.Read(buffer, 0, buffer.Length)) > 0)
            {
                total += read;
                if (total > module.Bytes) throw new InvalidDataException(
                    "Module download exceeded its declared size.");
                output.Write(buffer, 0, read);
            }
            if (total != module.Bytes) throw new InvalidDataException(
                "Module download size mismatch.");
        }
    }

    private static void ExtractChecked(string zip, string folder)
    {
        string prefix = Path.GetFullPath(folder).TrimEnd(Path.DirectorySeparatorChar)
            + Path.DirectorySeparatorChar;
        long expanded = 0;
        int count = 0;
        using (var archive = ZipFile.OpenRead(zip))
        foreach (var entry in archive.Entries)
        {
            if (++count > 10000) throw new InvalidDataException("Too many module files.");
            string path = Path.GetFullPath(Path.Combine(folder,
                entry.FullName.Replace('/', Path.DirectorySeparatorChar)));
            if (!path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Unsafe path in module ZIP.");
            if (entry.Name.Length == 0)
            {
                Directory.CreateDirectory(path);
                continue;
            }
            expanded += entry.Length;
            if (expanded > 300L * 1024L * 1024L)
                throw new InvalidDataException("Module ZIP expands beyond limit.");
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            using (var input = entry.Open())
            using (var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write))
                input.CopyTo(output);
        }
    }

    private static void VerifyFile(string path, long bytes, string expected)
    {
        if (new FileInfo(path).Length != bytes)
            throw new InvalidDataException("Module ZIP length mismatch.");
        using (var input = File.OpenRead(path))
        using (var sha = SHA256.Create())
        {
            string actual = BitConverter.ToString(sha.ComputeHash(input))
                .Replace("-", "").ToLowerInvariant();
            if (actual != expected)
                throw new InvalidDataException("Module ZIP SHA-256 mismatch.");
        }
    }

    private static Dictionary<string, object> RequestJson(string url, string method,
        string body, string bearer, bool supabase,
        bool invalidateLeaseOnUnauthorized = true, string idempotencyKey = null)
    {
        var request = MakeRequest(url, method, bearer, supabase);
        if (!String.IsNullOrEmpty(idempotencyKey))
            request.Headers["Idempotency-Key"] = idempotencyKey;
        try
        {
            if (body != null)
            {
                byte[] data = Encoding.UTF8.GetBytes(body);
                request.ContentType = "application/json";
                request.ContentLength = data.Length;
                using (var stream = request.GetRequestStream()) stream.Write(data, 0, data.Length);
            }
            using (var response = (HttpWebResponse)request.GetResponse())
            using (var reader = new StreamReader(response.GetResponseStream()))
            {
                string json = reader.ReadToEnd();
                var parsed = Json.DeserializeObject(json) as Dictionary<string, object>;
                if (parsed == null) throw new InvalidDataException("Invalid account response.");
                return parsed;
            }
        }
        catch (WebException error)
        {
            var status = error.Response as HttpWebResponse;
            if (status == null)
            {
                string unavailable = "Cannot reach the account service. Check your internet connection and try again.";
                if (TransientNetworkFailure(error.Status))
                    throw new SuiteNetworkUnavailableException(unavailable, error);
                throw new IOException(unavailable, error);
            }
            HttpStatusCode statusCode = status.StatusCode;
            string code = "";
            using (status)
            {
                if (supabase) {
                    try {
                        var stream = status.GetResponseStream();
                        if (stream != null) using (var reader = new StreamReader(stream)) {
                            char[] buffer = new char[4097];
                            int count = reader.ReadBlock(buffer, 0, buffer.Length);
                            if (count <= 4096) {
                                string bodyText = new string(buffer, 0, count);
                                var bodyJson = Json.DeserializeObject(bodyText)
                                    as Dictionary<string, object>;
                                if (bodyJson != null) code = GetString(bodyJson, "error_code");
                            }
                        }
                    } catch (IOException) {
                        // The HTTP status still yields a useful error.
                    } catch (ArgumentException) {
                        // The HTTP status still yields a useful error.
                    } catch (InvalidOperationException) {
                        // The HTTP status still yields a useful error if the body is malformed.
                    }
                }
            }
            string message = DescribeHttpFailure(statusCode, code,
                supabase, url.Contains("grant_type=password"));
            if (supabase && url.Contains("/signup?"))
                message = DescribeSignupFailure(statusCode, code);
            else if (supabase && url.Contains("/recover?"))
                message = DescribeRecoveryFailure(statusCode, code);
            else if (url.EndsWith("/reset-pending-checkout",
                StringComparison.Ordinal))
                message = DescribeCheckoutResetFailure(statusCode);
            if (statusCode == HttpStatusCode.Unauthorized ||
                statusCode == HttpStatusCode.Forbidden)
            {
                if (invalidateLeaseOnUnauthorized) DeleteLease();
                throw new UnauthorizedAccessException(message, error);
            }
            throw new IOException(message, error);
        }
    }

    internal static string DescribeSignupFailure(HttpStatusCode status, string code)
    {
        if ((int)status == 429) return "Too many account requests. Wait a few minutes and try again.";
        if (code == "weak_password") return "This password does not meet the account service's strength requirement.";
        if (code == "email_address_invalid") return "Enter a valid email address.";
        if (status == HttpStatusCode.Forbidden)
            return "New account creation is currently unavailable. Contact support.";
        return "Could not create the account (HTTP " + (int)status + "). Check the details and try again.";
    }

    internal static string DescribeRecoveryFailure(HttpStatusCode status, string code)
    {
        if ((int)status == 429) return "Too many password reset requests. Wait a few minutes and try again.";
        if (code == "email_address_invalid") return "Enter a valid email address.";
        return "Could not send the password reset email (HTTP " + (int)status + "). Try again later.";
    }

    internal static string DescribeCheckoutResetFailure(HttpStatusCode status)
    {
        if (status == HttpStatusCode.Conflict)
            return "This PayPal checkout changed or needs review. Nothing was reset; select Check access, then contact support if the issue continues.";
        if (status == HttpStatusCode.ServiceUnavailable)
            return "The checkout service could not verify the pending PayPal checkout. Try again later.";
        if (status == HttpStatusCode.NotFound)
            return "Checkout reset is not available on the server yet. Update the service before retrying.";
        if (status == HttpStatusCode.MethodNotAllowed)
            return "Checkout reset is not available on the server yet. Publish the service update before retrying.";
        if (status == HttpStatusCode.Unauthorized ||
            status == HttpStatusCode.Forbidden)
            return "Sign in again before resetting checkout.";
        return "Could not reset the pending checkout (HTTP " + (int)status + "). Try again later.";
    }

    internal static bool TransientNetworkFailure(WebExceptionStatus status)
    {
        switch (status) {
            case WebExceptionStatus.Timeout:
            case WebExceptionStatus.NameResolutionFailure:
            case WebExceptionStatus.ProxyNameResolutionFailure:
            case WebExceptionStatus.ConnectFailure:
            case WebExceptionStatus.SendFailure:
            case WebExceptionStatus.ReceiveFailure:
                return true;
            default:
                return false;
        }
    }

    internal static string DescribeHttpFailure(HttpStatusCode status, string code,
        bool supabase, bool passwordGrant)
    {
        if (supabase && code == "invalid_credentials")
            return passwordGrant
                ? "Email or password did not match your V200 account. Check the email and retry, or reset your password on the download site."
                : "Your saved account session expired. Sign in to your V200 account again.";
        if (supabase && code == "email_not_confirmed")
            return "Confirm your V200 account email, then sign in again.";
        if (supabase && (code == "refresh_token_not_found" ||
            code == "refresh_token_already_used"))
            return "Your saved account session expired. Sign in to your V200 account again.";
        if ((int)status == 429)
            return "Too many account requests. Wait a few minutes and try again.";
        if (status == HttpStatusCode.Unauthorized || status == HttpStatusCode.Forbidden)
            return "Account sign-in or Volvo Suite paid access is not active.";
        if (supabase && (int)status >= 400 && (int)status < 500)
            return "V200 account sign-in was rejected (HTTP " + (int)status +
                "). Check your email and password or reset them on the download site.";
        if ((int)status >= 500)
            return "Account service is temporarily unavailable (HTTP " + (int)status +
                "). Try again later.";
        return "Account request failed (HTTP " + (int)status + "). Try again.";
    }

    private static HttpWebRequest MakeRequest(string url, string method,
        string bearer, bool supabase)
    {
        var request = (HttpWebRequest)WebRequest.Create(url);
        request.Method = method;
        request.Timeout = 20000;
        request.ReadWriteTimeout = 20000;
        request.AllowAutoRedirect = false;
        request.UserAgent = "VolvoSuite-Windows/1.1";
        request.Accept = "application/json";
        if (supabase) request.Headers["apikey"] = PublishableKey;
        if (!String.IsNullOrEmpty(bearer))
            request.Headers[HttpRequestHeader.Authorization] = "Bearer " + bearer;
        return request;
    }

    internal static string MissingSessionMessage(bool passwordGrant)
    {
        return passwordGrant
            ? "V200 sign-in response was incomplete (SIGNIN_NO_SESSION). Update Volvo Suite or contact support."
            : "V200 session refresh response was incomplete (REFRESH_NO_SESSION). Sign in again or contact support.";
    }

    // Supabase refresh tokens are opaque. Valid issued tokens can be shorter
    // than 16 characters, so only require nonempty bounded values here. The
    // account and subscription endpoints validate the tokens before access.
    internal static bool SessionTokensValid(string access, string refresh)
    {
        return !String.IsNullOrEmpty(access) && !String.IsNullOrEmpty(refresh) &&
            access.Length <= 16384 && refresh.Length <= 8192;
    }

    private static void SaveSession(Dictionary<string, object> response, bool passwordGrant)
    {
        string access = GetString(response, "access_token");
        string refresh = GetString(response, "refresh_token");
        if (!SessionTokensValid(access, refresh))
            throw new InvalidDataException(MissingSessionMessage(passwordGrant));
        token = access;
        byte[] encrypted = ProtectedData.Protect(Encoding.UTF8.GetBytes(refresh),
            null, DataProtectionScope.CurrentUser);
        Directory.CreateDirectory(DataRoot);
        string temporary = TokenFile + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try {
            File.WriteAllBytes(temporary, encrypted);
            if (File.Exists(TokenFile)) File.Replace(temporary, TokenFile, null);
            else File.Move(temporary, TokenFile);
        } finally {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
        currentAccountId = AccountIdFrom(response);
        if (String.IsNullOrEmpty(currentAccountId)) {
            if (File.Exists(AccountIdFile)) File.Delete(AccountIdFile);
        } else {
            WriteProtectedEmail(AccountIdFile, currentAccountId);
        }
    }

    private static T WithRefreshLock<T>(Func<T> action)
    {
        using (var mutex = new Mutex(false, @"Local\VolvoSuiteAccountRefresh"))
        {
            bool taken = false;
            try
            {
                try { taken = mutex.WaitOne(60000); }
                catch (AbandonedMutexException) { taken = true; }
                if (!taken) throw new IOException("Account check is busy; retry.");
                return action();
            }
            finally { if (taken) mutex.ReleaseMutex(); }
        }
    }

    private static string LoadRefresh()
    {
        if (!File.Exists(TokenFile)) return null;
        try
        {
            return Encoding.UTF8.GetString(ProtectedData.Unprotect(
                File.ReadAllBytes(TokenFile), null, DataProtectionScope.CurrentUser));
        }
        catch (CryptographicException)
        {
            throw new UnauthorizedAccessException(
                "Saved sign-in is unavailable. Sign in again.");
        }
    }

    private static bool HasGrant(Dictionary<string, object> row, string grant)
    {
        object raw;
        if (!row.TryGetValue("grants", out raw) || !(raw is IEnumerable)) return false;
        foreach (object item in (IEnumerable)raw)
            if (String.Equals(item as string, grant, StringComparison.Ordinal)) return true;
        return false;
    }
    private static bool AllowedId(string value)
    {
        return value == "p1_v200" || value == "p2_esp" ||
            value == "p3_esp" || value == "p3_v200";
    }
    private static string RequiredFile(string id)
    {
        if (id == "p1_v200")
            return @"CEM-Reader-Windows-20261129_223534\CEM-Reader-Windows.ps1";
        if (id == "p3_v200") return "CemV200ReaderLookahead.exe";
        return "VolvoP2P3_Turbo_Retest_Preview.exe";
    }
    private static bool IsHex(string value)
    {
        foreach (char c in value)
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        return true;
    }
    private static string GetString(Dictionary<string, object> row, string key)
    {
        object value;
        return row.TryGetValue(key, out value) && value is string ? (string)value : "";
    }
    private static bool GetBool(Dictionary<string, object> row, string key)
    {
        object value;
        return row.TryGetValue(key, out value) && value is bool && (bool)value;
    }
    private static long GetLong(Dictionary<string, object> row, string key)
    {
        object value;
        if (!row.TryGetValue(key, out value)) return -1;
        try { return Convert.ToInt64(value, CultureInfo.InvariantCulture); }
        catch { return -1; }
    }
}
