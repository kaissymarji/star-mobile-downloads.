// Paid Nissan BCM PIN calculation. PayPal credentials and lookup tables remain
// private Cloudflare bindings; this file is safe to keep in the public repo.
const FRONTEND_ORIGIN = 'https://kaissymarji.github.io';
const DEFAULT_FRONTEND_URL = 'https://kaissymarji.github.io/star-mobile-downloads./nissan-bcm.html';
const TABLE_LENGTH = 2 * 16 ** 5;
const PRICE = '5.00';
const PRODUCT_REF = 'NISSAN_BCM_ONE_CALC';
const TOKEN_PATTERN = /^[a-f0-9]{64}$/i;
const CODE_PATTERN = /^[0-9a-f]{5}$/i;

class PublicError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

function json(data, status = 200, origin = '') {
  const headers = {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'x-content-type-options': 'nosniff',
    'vary': 'Origin'
  };
  if (origin === FRONTEND_ORIGIN) {
    headers['access-control-allow-origin'] = FRONTEND_ORIGIN;
    headers['access-control-allow-methods'] = 'GET, POST, OPTIONS';
    headers['access-control-allow-headers'] = 'authorization, content-type';
  }
  return new Response(JSON.stringify(data), { status, headers });
}

function allowedOrigin(request) {
  return request.headers.get('origin') === FRONTEND_ORIGIN;
}

async function readJson(request) {
  const raw = await request.text();
  if (new TextEncoder().encode(raw).length > 1024) throw new PublicError(413, 'Request too large');
  try {
    const value = JSON.parse(raw);
    if (!value || typeof value !== 'object' || Array.isArray(value)) throw new Error();
    return value;
  } catch {
    throw new PublicError(400, 'Invalid JSON');
  }
}

function randomToken() {
  const bytes = crypto.getRandomValues(new Uint8Array(32));
  return Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
}

async function sha256(value) {
  const bytes = typeof value === 'string' ? new TextEncoder().encode(value) : value;
  const digest = await crypto.subtle.digest('SHA-256', bytes);
  return Array.from(new Uint8Array(digest), b => b.toString(16).padStart(2, '0')).join('');
}

function paypalBase(env) {
  const base = env.PAYPAL_API_BASE || 'https://api-m.paypal.com';
  if (!['https://api-m.paypal.com', 'https://api-m.sandbox.paypal.com'].includes(base)) {
    throw new PublicError(503, 'Payment service is not configured');
  }
  return base;
}

async function paypalToken(env) {
  if (!env.PAYPAL_CLIENT_ID || !env.PAYPAL_CLIENT_SECRET) {
    throw new PublicError(503, 'Payment service is not configured');
  }
  const response = await fetch(paypalBase(env) + '/v1/oauth2/token', {
    method: 'POST',
    headers: {
      authorization: 'Basic ' + btoa(env.PAYPAL_CLIENT_ID + ':' + env.PAYPAL_CLIENT_SECRET),
      'content-type': 'application/x-www-form-urlencoded'
    },
    body: 'grant_type=client_credentials'
  });
  if (!response.ok) throw new PublicError(503, 'Payment service is unavailable');
  const payload = await response.json();
  if (!payload.access_token) throw new PublicError(503, 'Payment service is unavailable');
  return payload.access_token;
}

async function paypalRequest(env, token, method, path, body, requestId) {
  const headers = { authorization: 'Bearer ' + token, accept: 'application/json' };
  if (body !== undefined) headers['content-type'] = 'application/json';
  if (requestId) headers['paypal-request-id'] = requestId;
  if (method === 'POST') headers.prefer = 'return=representation';
  const response = await fetch(paypalBase(env) + path, {
    method, headers, body: body === undefined ? undefined : JSON.stringify(body)
  });
  let payload;
  try { payload = await response.json(); } catch { payload = {}; }
  return { status: response.status, ok: response.ok, payload };
}

function validConfig(env) {
  const frontend = env.FRONTEND_URL || DEFAULT_FRONTEND_URL;
  if (frontend !== DEFAULT_FRONTEND_URL || !env.DB || !env.TABLES ||
      !env.PAYPAL_CLIENT_ID || !env.PAYPAL_CLIENT_SECRET ||
      !/^[^@\s]+@[^@\s]+\.[^@\s]+$/.test(env.PAYPAL_PAYEE_EMAIL || '') ||
      !TOKEN_PATTERN.test(env.OLD_TABLE_SHA256 || '') ||
      !TOKEN_PATTERN.test(env.NEW_TABLE_SHA256 || '')) {
    throw new PublicError(503, 'Calculator is not configured');
  }
  paypalBase(env);
  return frontend;
}

async function loadTables(env) {
  if (!env.TABLES || !TOKEN_PATTERN.test(env.OLD_TABLE_SHA256 || '') ||
      !TOKEN_PATTERN.test(env.NEW_TABLE_SHA256 || '')) {
    throw new PublicError(503, 'Calculator data is not configured');
  }
  const [oldObject, newObject] = await Promise.all([
    env.TABLES.get('old.dat'), env.TABLES.get('new.dat')
  ]);
  if (!oldObject || !newObject) throw new PublicError(503, 'Calculator data is unavailable');
  const [oldData, newData] = await Promise.all([
    oldObject.arrayBuffer(), newObject.arrayBuffer()
  ]);
  if (oldData.byteLength !== TABLE_LENGTH || newData.byteLength !== TABLE_LENGTH ||
      await sha256(oldData) !== env.OLD_TABLE_SHA256.toLowerCase() ||
      await sha256(newData) !== env.NEW_TABLE_SHA256.toLowerCase()) {
    throw new PublicError(503, 'Calculator data failed verification');
  }
  return { old: new Uint8Array(oldData), new: new Uint8Array(newData) };
}

function readPin(table, offset) {
  const a = table[offset], b = table[offset + 1];
  if (a === 255 && b === 255) return null;
  const digits = [a >>> 4, a & 15, b >>> 4, b & 15];
  if (digits.some(d => d > 9)) throw new PublicError(503, 'Calculator data contains an invalid entry');
  return digits.join('');
}

function calculate(code, tables) {
  if (typeof code !== 'string' || !CODE_PATTERN.test(code)) {
    throw new PublicError(400, 'Enter exactly five characters using 0-9 and A-F');
  }
  const offset = Number.parseInt(code, 16) * 2;
  const oldPin = readPin(tables.old, offset);
  const newPin = readPin(tables.new, offset);
  if (!oldPin || !newPin) throw new PublicError(422, 'No PIN is available for this BCM code');
  return { oldPin, newPin };
}

function verifiedCapture(order, row, env) {
  if (!order || order.id !== row.order_id || order.intent !== 'CAPTURE' ||
      order.status !== 'COMPLETED' || !Array.isArray(order.purchase_units) ||
      order.purchase_units.length !== 1) return null;
  const unit = order.purchase_units[0];
  const capture = unit.payments?.captures;
  if (unit.reference_id !== PRODUCT_REF || unit.custom_id !== row.checkout_id ||
      unit.amount?.currency_code !== 'USD' || unit.amount?.value !== PRICE ||
      !Array.isArray(capture) || capture.length !== 1) return null;
  const paid = capture[0];
  if (!paid.id || paid.status !== 'COMPLETED' || paid.final_capture === false ||
      paid.amount?.currency_code !== 'USD' || paid.amount?.value !== PRICE) return null;
  const payeeEmail = paid.payee?.email_address || unit.payee?.email_address;
  if (!payeeEmail || payeeEmail.toLowerCase() !== env.PAYPAL_PAYEE_EMAIL?.toLowerCase()) return null;
  if (env.PAYPAL_MERCHANT_ID) {
    const payee = paid.payee?.merchant_id || unit.payee?.merchant_id;
    if (payee !== env.PAYPAL_MERCHANT_ID) return null;
  }
  return paid.id;
}

async function createCheckout(env) {
  const frontend = validConfig(env);
  await loadTables(env); // Never offer a charge if required private data is missing.
  await env.DB.prepare('SELECT order_id FROM purchases LIMIT 1').first();
  const claimToken = randomToken();
  const claimHash = await sha256(claimToken);
  const checkoutId = crypto.randomUUID();
  const token = await paypalToken(env);
  const body = {
    intent: 'CAPTURE',
    purchase_units: [{
      reference_id: PRODUCT_REF,
      custom_id: checkoutId,
      description: 'One Nissan BCM PIN calculation',
      payee: { email_address: env.PAYPAL_PAYEE_EMAIL },
      amount: { currency_code: 'USD', value: PRICE }
    }],
    payment_source: { paypal: { experience_context: {
      return_url: frontend, cancel_url: frontend,
      user_action: 'PAY_NOW', shipping_preference: 'NO_SHIPPING'
    } } }
  };
  const result = await paypalRequest(env, token, 'POST', '/v2/checkout/orders', body, checkoutId);
  if (!result.ok || !result.payload.id) throw new PublicError(503, 'Could not start PayPal checkout');
  const link = result.payload.links?.find(l => l.rel === 'payer-action') ||
               result.payload.links?.find(l => l.rel === 'approve');
  let approveUrl;
  try {
    const parsed = new URL(link?.href);
    if (parsed.protocol !== 'https:' ||
        !(parsed.hostname === 'paypal.com' || parsed.hostname.endsWith('.paypal.com'))) throw new Error();
    approveUrl = parsed.href;
  } catch {
    throw new PublicError(503, 'PayPal checkout link was invalid');
  }
  await env.DB.prepare(
    `INSERT INTO purchases (order_id, checkout_id, claim_hash, status, created_at)
     VALUES (?, ?, ?, 'created', ?)`
  ).bind(result.payload.id, checkoutId, claimHash, new Date().toISOString()).run();
  return { approveUrl, orderId: result.payload.id, claimToken };
}

async function issueAccess(env, row, claimToken) {
  // The claim is 256 random bits and never goes to PayPal. Deriving the same
  // access token on retries avoids a lost-response/concurrent-retry race.
  const accessToken = await sha256(`nissan-bcm-access-v1:${row.order_id}:${claimToken}`);
  const accessHash = await sha256(accessToken);
  const result = await env.DB.prepare(
    `UPDATE purchases SET access_hash = ?
     WHERE order_id = ? AND claim_hash = ? AND status = 'paid' AND used_at IS NULL`
  ).bind(accessHash, row.order_id, row.claim_hash).run();
  if (result.meta?.changes !== 1) throw new PublicError(409, 'This purchase was already used');
  return { accessToken };
}

async function captureCheckout(env, input) {
  validConfig(env);
  if (typeof input.orderId !== 'string' || !/^[A-Z0-9]{8,32}$/i.test(input.orderId) ||
      typeof input.claimToken !== 'string' || !TOKEN_PATTERN.test(input.claimToken)) {
    throw new PublicError(400, 'Invalid checkout reference');
  }
  const claimHash = await sha256(input.claimToken);
  const row = await env.DB.prepare(
    'SELECT * FROM purchases WHERE order_id = ? AND claim_hash = ?'
  ).bind(input.orderId, claimHash).first();
  if (!row) throw new PublicError(403, 'Checkout reference is invalid');
  if (row.used_at) throw new PublicError(409, 'This purchase was already used');
  await loadTables(env);
  if (row.status === 'paid') return issueAccess(env, row, input.claimToken);
  const token = await paypalToken(env);
  const result = await paypalRequest(env, token, 'POST',
    `/v2/checkout/orders/${encodeURIComponent(row.order_id)}/capture`, {},
    `capture-${row.checkout_id}`);
  let order = result.payload;
  if (!result.ok) {
    // A retry after a lost response may find an already-captured order.
    const shown = await paypalRequest(env, token, 'GET',
      `/v2/checkout/orders/${encodeURIComponent(row.order_id)}`);
    if (!shown.ok) throw new PublicError(402, 'PayPal payment has not completed');
    order = shown.payload;
  }
  const captureId = verifiedCapture(order, row, env);
  if (!captureId) throw new PublicError(402, 'PayPal payment could not be verified');
  const update = await env.DB.prepare(
    `UPDATE purchases SET status = 'paid', capture_id = ?
     WHERE order_id = ? AND claim_hash = ? AND status = 'created' AND used_at IS NULL`
  ).bind(captureId, row.order_id, claimHash).run();
  if (update.meta?.changes !== 1) {
    const latest = await env.DB.prepare('SELECT * FROM purchases WHERE order_id = ? AND claim_hash = ?')
      .bind(row.order_id, claimHash).first();
    if (!latest || latest.status !== 'paid' || latest.used_at) {
      throw new PublicError(409, 'Purchase state changed; please retry');
    }
  }
  return issueAccess(env, row, input.claimToken);
}

async function calculatePaid(env, request, input) {
  validConfig(env);
  const match = /^Bearer ([a-f0-9]{64})$/i.exec(request.headers.get('authorization') || '');
  if (!match) throw new PublicError(401, 'Payment access token is required');
  if (typeof input.code !== 'string' || !CODE_PATTERN.test(input.code)) {
    throw new PublicError(400, 'Enter exactly five characters using 0-9 and A-F');
  }
  const accessHash = await sha256(match[1]);
  const row = await env.DB.prepare(
    `SELECT * FROM purchases WHERE access_hash = ? AND status = 'paid'`
  ).bind(accessHash).first();
  if (!row) throw new PublicError(403, 'Payment access token is invalid');
  const usedCodeHash = await sha256(input.code.toUpperCase());
  if (row.used_at) {
    if (row.used_code_hash === usedCodeHash && row.result_old && row.result_new) {
      return { oldPin: row.result_old, newPin: row.result_new };
    }
    throw new PublicError(409, 'This purchase was already used for another BCM code');
  }
  const tables = await loadTables(env);
  const pins = calculate(input.code, tables);
  // Query the capture itself: an order can remain COMPLETED after a refund.
  const token = await paypalToken(env);
  const shown = await paypalRequest(env, token, 'GET',
    `/v2/payments/captures/${encodeURIComponent(row.capture_id)}`);
  const capture = shown.payload;
  if (!shown.ok || capture.id !== row.capture_id || capture.status !== 'COMPLETED' ||
      capture.amount?.currency_code !== 'USD' || capture.amount?.value !== PRICE ||
      (capture.payee?.email_address &&
       capture.payee.email_address.toLowerCase() !== env.PAYPAL_PAYEE_EMAIL.toLowerCase()) ||
      (env.PAYPAL_MERCHANT_ID && capture.payee?.merchant_id !== env.PAYPAL_MERCHANT_ID)) {
    throw new PublicError(402, 'Payment is no longer valid');
  }
  const updated = await env.DB.prepare(
    `UPDATE purchases SET used_at = ?, used_code_hash = ?, result_old = ?, result_new = ?
     WHERE order_id = ? AND access_hash = ? AND status = 'paid' AND used_at IS NULL`
  ).bind(new Date().toISOString(), usedCodeHash, pins.oldPin, pins.newPin,
    row.order_id, accessHash).run();
  if (updated.meta?.changes !== 1) {
    const latest = await env.DB.prepare(
      `SELECT * FROM purchases WHERE access_hash = ? AND status = 'paid'`
    ).bind(accessHash).first();
    if (latest?.used_code_hash === usedCodeHash && latest.result_old && latest.result_new) {
      return { oldPin: latest.result_old, newPin: latest.result_new };
    }
    throw new PublicError(409, 'This purchase was already used for another BCM code');
  }
  return pins;
}

async function health(env) {
  try {
    validConfig(env);
    await env.DB.prepare('SELECT order_id FROM purchases LIMIT 1').first();
    await loadTables(env);
    await paypalToken(env);
    return { ok: true, checkoutReady: true, calculationReady: true };
  } catch {
    return { ok: false, checkoutReady: false, calculationReady: false };
  }
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const origin = request.headers.get('origin') || '';
    if (request.method === 'GET' && url.pathname === '/api/health') {
      return json(await health(env), 200, origin);
    }
    if (!allowedOrigin(request)) return json({ error: 'Origin not allowed' }, 403);
    if (request.method === 'OPTIONS' && ['/api/checkout', '/api/capture', '/api/calculate'].includes(url.pathname)) {
      return new Response(null, { status: 204, headers: {
        'access-control-allow-origin': FRONTEND_ORIGIN,
        'access-control-allow-methods': 'POST, OPTIONS',
        'access-control-allow-headers': 'authorization, content-type',
        'access-control-max-age': '3600', vary: 'Origin'
      } });
    }
    if (request.method !== 'POST') return json({ error: 'Not found' }, 404, origin);
    try {
      let result;
      if (url.pathname === '/api/checkout') result = await createCheckout(env);
      else if (url.pathname === '/api/capture') result = await captureCheckout(env, await readJson(request));
      else if (url.pathname === '/api/calculate') result = await calculatePaid(env, request, await readJson(request));
      else return json({ error: 'Not found' }, 404, origin);
      return json(result, 200, origin);
    } catch (error) {
      if (error instanceof PublicError) return json({ error: error.message }, error.status, origin);
      console.error('Nissan calculator backend failed', String(error?.message || error));
      return json({ error: 'Service temporarily unavailable' }, 503, origin);
    }
  }
};

export { calculate, verifiedCapture, loadTables };
