# Paid Nissan BCM calculator backend

This Cloudflare Worker supports the public `nissan-bcm.html` page. One **$5 USD**
PayPal checkout grants one legacy five-character BCM calculation. GitHub Pages
shows the interface; the Worker holds the lookup data and enforces payment.

The Worker is **not live** merely because these files are committed. The
`deploy-nissan-bcm-calculator` GitHub Action deliberately deploys only a
disabled bootstrap Worker. It cannot charge or return PINs.

## Payment flow

1. `POST /api/checkout` creates a $5 PayPal Orders v2 order. It returns the
   PayPal approval URL, order ID, and a secret claim token for that browser tab.
2. PayPal sends the buyer back to the GitHub Pages calculator. The page calls
   `POST /api/capture` with the order ID and claim token. The Worker captures
   and verifies the completed $5 payment, the product marker, and the receiving
   PayPal account. A retry can recover access after a lost response without a
   second charge.
3. `POST /api/calculate` accepts a five-character hexadecimal code and an
   access token. It checks the capture is still completed, reads the private
   tables, and atomically marks that purchase used in D1. If the result response
   is lost, the same browser can retry the same BCM code and receive the same
   result. Another BCM code with that payment fails.

The BCM code is never included in PayPal requests. The claim and access tokens
are not placed in URLs. `GET /api/health` reports whether backend configuration,
private tables, D1 and PayPal authentication are available.

## Required setup before enabling payment

- A PayPal Business REST app in the **receiving merchant account**, with a
  sandbox app for testing and a live app for production. Set Cloudflare Worker
  secrets `PAYPAL_CLIENT_ID`, `PAYPAL_CLIENT_SECRET`, and
  `PAYPAL_PAYEE_EMAIL`. The last value must be the owner's confirmed receiving
  PayPal email. Optionally set `PAYPAL_MERCHANT_ID` for an additional payee ID
  check. Never commit these credentials.
- A private Cloudflare R2 bucket bound as `TABLES` with `old.dat` and `new.dat`,
  each exactly 2,097,152 bytes in packed BCD format. Set `OLD_TABLE_SHA256` and
  `NEW_TABLE_SHA256` to the corresponding 64-character SHA-256 digests in
  Wrangler configuration. The Worker verifies both before offering checkout.
  **Use data you are authorized to operate commercially.** This repository
  neither contains nor downloads third-party lookup tables.
- A D1 database bound as `DB`, initialized with `schema.sql`. The database
  stores PayPal order/capture references and hashed one-use tokens. To recover
  a result after a lost response, it stores a hash of the BCM code and the two
  four-digit PINs; it does not store the raw BCM code.
- A Cloudflare API token and account ID for deployment. The repository's
  existing V200 workflow already references `CLOUDFLARE_API_TOKEN` and
  `CLOUDFLARE_ACCOUNT_ID` GitHub Actions secrets, but this backend must still
  be configured and tested independently.

Create the D1 database and R2 bucket in the owner's Cloudflare account, upload
the authorized table data privately, and copy `wrangler.example.toml` to a
local untracked `wrangler.toml` with the real D1 ID, table hashes, and sandbox
PayPal API base. Then apply `schema.sql` to the remote D1 database, set the
PayPal secrets with `wrangler secret put`, and deploy. Test a complete sandbox
checkout, return, capture, one calculation, retry, refund, and duplicate-use
rejection before changing to live PayPal credentials/API and linking the public
GitHub page to this Worker.

The public page must not be linked to a chargeable endpoint until it is
configured and a real completed payment has been verified end to end. A static
PayPal button or return URL alone does not prove payment.

## Development

`npm test` runs Node's built-in test runner. Tests mock PayPal, D1, and private
tables; no PayPal payment is made. The table decoder is checked against the
owner's pictured `9539E → 2500 / 5227` example and the published
`12345 → 4933 / 8491` example. Neither table is included in test artifacts.

PayPal API references: [Orders v2](https://developer.paypal.com/api/orders/v2)
and [captured payment details](https://developer.paypal.com/api/payments/v2/).
