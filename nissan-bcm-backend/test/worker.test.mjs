import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, webcrypto } from 'node:crypto';
import worker, { calculate, verifiedCapture } from '../src/index.mjs';

if (!globalThis.crypto) globalThis.crypto = webcrypto;

const ORIGIN = 'https://kaissymarji.github.io';
const SIZE = 2 * 16 ** 5;

function fixtureTables() {
  const old = new Uint8Array(SIZE).fill(0xff);
  const newer = new Uint8Array(SIZE).fill(0xff);
  for (const [code, oldPin, newPin] of [
    ['9539E', '2500', '5227'],
    ['12345', '4933', '8491']
  ]) {
    const at = Number.parseInt(code, 16) * 2;
    for (const [table, pin] of [[old, oldPin], [newer, newPin]]) {
      table[at] = Number.parseInt(pin.slice(0, 2), 16);
      table[at + 1] = Number.parseInt(pin.slice(2), 16);
    }
  }
  const hash = data => createHash('sha256').update(data).digest('hex');
  return { old, newer, oldHash: hash(old), newHash: hash(newer) };
}

class FakeDB {
  rows = new Map();
  prepare(sql) {
    const args = [];
    const db = this;
    return {
      bind(...values) { args.push(...values); return this; },
      async first() {
        if (sql.startsWith('SELECT order_id FROM purchases')) return null;
        if (sql.includes('WHERE order_id = ? AND claim_hash = ?')) {
          const row = db.rows.get(args[0]);
          return row?.claim_hash === args[1] ? { ...row } : null;
        }
        if (sql.includes('WHERE access_hash = ?')) {
          return [...db.rows.values()].find(r =>
            r.access_hash === args[0] && r.status === 'paid') || null;
        }
        throw new Error('Unhandled fake SELECT: ' + sql);
      },
      async run() {
        if (sql.startsWith('INSERT INTO purchases')) {
          if (db.rows.has(args[0])) throw new Error('Duplicate order');
          db.rows.set(args[0], {
            order_id: args[0], checkout_id: args[1], claim_hash: args[2],
            status: 'created', created_at: args[3], used_at: null,
            access_hash: null, capture_id: null, used_code_hash: null,
            result_old: null, result_new: null
          });
          return { meta: { changes: 1 } };
        }
        if (sql.includes("SET status = 'paid'")) {
          const row = db.rows.get(args[1]);
          if (!row || row.claim_hash !== args[2] || row.status !== 'created' || row.used_at) {
            return { meta: { changes: 0 } };
          }
          row.status = 'paid'; row.capture_id = args[0];
          return { meta: { changes: 1 } };
        }
        if (sql.includes('SET access_hash = ?')) {
          const row = db.rows.get(args[1]);
          if (!row || row.claim_hash !== args[2] || row.status !== 'paid' || row.used_at) {
            return { meta: { changes: 0 } };
          }
          row.access_hash = args[0];
          return { meta: { changes: 1 } };
        }
        if (sql.includes('SET used_at = ?')) {
          const row = db.rows.get(args[4]);
          if (!row || row.access_hash !== args[5] || row.status !== 'paid' || row.used_at) {
            return { meta: { changes: 0 } };
          }
          row.used_at = args[0]; row.used_code_hash = args[1];
          row.result_old = args[2]; row.result_new = args[3];
          return { meta: { changes: 1 } };
        }
        throw new Error('Unhandled fake UPDATE: ' + sql);
      }
    };
  }
}

function paidOrder(orderId, checkoutId, status = 'COMPLETED') {
  return {
    id: orderId, intent: 'CAPTURE', status: 'COMPLETED',
    purchase_units: [{
      reference_id: 'NISSAN_BCM_ONE_CALC', custom_id: checkoutId,
      payee: { email_address: 'kussaimarji@gmail.com' },
      amount: { currency_code: 'USD', value: '5.00' },
      payments: { captures: [{
        id: 'CAPTURE-' + orderId, status,
        amount: { currency_code: 'USD', value: '5.00' }, final_capture: true
      }] }
    }]
  };
}

function fakeEnvironment(tables) {
  const data = { 'old.dat': tables.old, 'new.dat': tables.newer };
  return {
    DB: new FakeDB(),
    TABLES: { async get(key) {
      const bytes = data[key];
      return bytes && { async arrayBuffer() { return bytes.buffer.slice(0); } };
    } },
    OLD_TABLE_SHA256: tables.oldHash,
    NEW_TABLE_SHA256: tables.newHash,
    PAYPAL_CLIENT_ID: 'test-client', PAYPAL_CLIENT_SECRET: 'test-secret',
    PAYPAL_PAYEE_EMAIL: 'kussaimarji@gmail.com',
    PAYPAL_API_BASE: 'https://api-m.sandbox.paypal.com'
  };
}

function req(path, method, body = {}, accessToken) {
  const headers = { origin: ORIGIN, 'content-type': 'application/json' };
  if (accessToken) headers.authorization = 'Bearer ' + accessToken;
  return new Request('https://worker.example' + path, {
    method, headers, body: method === 'POST' ? JSON.stringify(body) : undefined
  });
}

async function response(path, method, env, body, accessToken) {
  const result = await worker.fetch(req(path, method, body, accessToken), env);
  return [result.status, await result.json()];
}

test('BCD lookup matches screenshot and manufacturer vector', () => {
  const { old, newer } = fixtureTables();
  assert.deepEqual(calculate('9539e', { old, new: newer }), { oldPin: '2500', newPin: '5227' });
  assert.deepEqual(calculate('12345', { old, new: newer }), { oldPin: '4933', newPin: '8491' });
  assert.throws(() => calculate('ABCDE0', { old, new: newer }), /five characters/);
  assert.throws(() => calculate('00000', { old, new: newer }), /No PIN/);
});

test('PayPal verification requires the exact product, $5 capture and completed status', () => {
  const row = { order_id: 'ORDER12345', checkout_id: 'checkout-id' };
  const env = { PAYPAL_PAYEE_EMAIL: 'kussaimarji@gmail.com' };
  assert.equal(verifiedCapture(paidOrder(row.order_id, row.checkout_id), row, env), 'CAPTURE-ORDER12345');
  const underpaid = paidOrder(row.order_id, row.checkout_id);
  underpaid.purchase_units[0].payments.captures[0].amount.value = '4.99';
  assert.equal(verifiedCapture(underpaid, row, env), null);
  assert.equal(verifiedCapture(paidOrder(row.order_id, row.checkout_id, 'PENDING'), row, env), null);
  const wrongPayee = paidOrder(row.order_id, row.checkout_id);
  wrongPayee.purchase_units[0].payee.email_address = 'another@example.com';
  assert.equal(verifiedCapture(wrongPayee, row, env), null);
});

test('one $5 checkout grants one BCM code with idempotent capture and result recovery', async () => {
  const env = fakeEnvironment(fixtureTables());
  const calls = [];
  let orderId = 'ORDER12345';
  let captureStatus = 'COMPLETED';
  globalThis.fetch = async (url, options = {}) => {
    calls.push({ url: String(url), body: options.body || '' });
    if (String(url).endsWith('/v1/oauth2/token')) return Response.json({ access_token: 'oauth-token' });
    if (String(url).endsWith('/v2/checkout/orders') && options.method === 'POST') {
      return Response.json({ id: orderId, links: [{ rel: 'approve', href: 'https://www.paypal.com/checkoutnow?token=' + orderId }] }, { status: 201 });
    }
    const row = env.DB.rows.get(orderId);
    if (String(url).endsWith('/v2/checkout/orders/' + orderId + '/capture')) {
      return Response.json(paidOrder(orderId, row.checkout_id), { status: 201 });
    }
    if (String(url).endsWith('/v2/checkout/orders/' + orderId)) {
      return Response.json(paidOrder(orderId, row.checkout_id));
    }
    if (String(url).endsWith('/v2/payments/captures/CAPTURE-' + orderId)) {
      return Response.json({
        id: 'CAPTURE-' + orderId, status: captureStatus,
        amount: { currency_code: 'USD', value: '5.00' },
        payee: { email_address: 'kussaimarji@gmail.com' }
      });
    }
    throw new Error('Unexpected PayPal mock request ' + url);
  };
  const [checkoutStatus, checkout] = await response('/api/checkout', 'POST', env);
  assert.equal(checkoutStatus, 200);
  assert.equal(checkout.orderId, orderId);
  assert.equal(checkout.approveUrl, 'https://www.paypal.com/checkoutnow?token=' + orderId);
  const createCall = calls.find(c => c.url.endsWith('/v2/checkout/orders') && c.body);
  const purchase = JSON.parse(createCall.body).purchase_units[0];
  assert.deepEqual(purchase.amount, { currency_code: 'USD', value: '5.00' });
  assert.equal(purchase.payee.email_address, 'kussaimarji@gmail.com');
  assert.ok(!calls.some(c => c.body.includes('9539E'))); // BCM never goes to PayPal.

  const [wrongStatus] = await response('/api/capture', 'POST', env, {
    orderId, claimToken: '0'.repeat(64)
  });
  assert.equal(wrongStatus, 403);
  const [paidStatus, paid] = await response('/api/capture', 'POST', env, {
    orderId, claimToken: checkout.claimToken
  });
  assert.equal(paidStatus, 200);
  assert.match(paid.accessToken, /^[a-f0-9]{64}$/);
  // Retry after a lost response returns the same token without a second capture.
  const capturesBeforeRetry = calls.filter(c => c.url.endsWith('/capture')).length;
  const [retryStatus, retried] = await response('/api/capture', 'POST', env, {
    orderId, claimToken: checkout.claimToken
  });
  assert.equal(retryStatus, 200);
  assert.equal(retried.accessToken, paid.accessToken);
  assert.equal(calls.filter(c => c.url.endsWith('/capture')).length, capturesBeforeRetry);

  captureStatus = 'REFUNDED';
  const [refundedStatus] = await response('/api/calculate', 'POST', env, { code: '9539E' }, retried.accessToken);
  assert.equal(refundedStatus, 402);
  assert.equal(env.DB.rows.get(orderId).used_at, null);
  captureStatus = 'COMPLETED';
  const [calcStatus, pins] = await response('/api/calculate', 'POST', env, { code: '9539E' }, retried.accessToken);
  assert.equal(calcStatus, 200);
  assert.deepEqual(pins, { oldPin: '2500', newPin: '5227' });
  const [replayStatus, replayPins] = await response('/api/calculate', 'POST', env,
    { code: '9539e' }, retried.accessToken);
  assert.equal(replayStatus, 200);
  assert.deepEqual(replayPins, pins);
  const [reuseStatus] = await response('/api/calculate', 'POST', env, { code: '12345' }, retried.accessToken);
  assert.equal(reuseStatus, 409);
  const [claimAfterUse] = await response('/api/capture', 'POST', env, {
    orderId, claimToken: checkout.claimToken
  });
  assert.equal(claimAfterUse, 409);
});

test('missing private tables prevents checkout before PayPal order creation', async () => {
  const env = fakeEnvironment(fixtureTables());
  env.TABLES = { async get() { return null; } };
  let called = false;
  globalThis.fetch = async () => { called = true; throw new Error('should not call PayPal'); };
  const [status] = await response('/api/checkout', 'POST', env);
  assert.equal(status, 503);
  assert.equal(called, false);
});

test('health fails closed without merchant credentials; wrong origin cannot start checkout', async () => {
  const env = fakeEnvironment(fixtureTables());
  delete env.PAYPAL_PAYEE_EMAIL;
  const health = await worker.fetch(req('/api/health', 'GET'), env);
  assert.deepEqual(await health.json(), {
    ok: false, checkoutReady: false, calculationReady: false
  });
  const foreign = new Request('https://worker.example/api/checkout', {
    method: 'POST', headers: { origin: 'https://another.example' }, body: '{}'
  });
  const rejected = await worker.fetch(foreign, env);
  assert.equal(rejected.status, 403);
  assert.equal(rejected.headers.get('access-control-allow-origin'), null);
});
