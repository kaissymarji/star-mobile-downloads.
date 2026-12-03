import { appendFileSync } from 'node:fs';

const databaseName = 'nissan-bcm-purchases';
const bucketName = 'nissan-bcm-private-tables';
const accountId = process.env.CLOUDFLARE_ACCOUNT_ID;
const token = process.env.CLOUDFLARE_API_TOKEN;

if (!accountId || !token || !process.env.GITHUB_OUTPUT) {
  console.error('Cloudflare account, API token, or GitHub output path is missing.');
  process.exit(1);
}

const base = `https://api.cloudflare.com/client/v4/accounts/${encodeURIComponent(accountId)}`;

async function api(method, path, body) {
  const response = await fetch(`${base}${path}`, {
    method,
    headers: {
      Authorization: `Bearer ${token}`,
      ...(body ? { 'Content-Type': 'application/json' } : {}),
    },
    ...(body ? { body: JSON.stringify(body) } : {}),
  });
  const data = await response.json().catch(() => null);
  return {
    ok: response.ok && data?.success === true,
    status: response.status,
    data,
  };
}

function errorCodes(response) {
  const codes = response.data?.errors?.map((error) => error.code);
  return `HTTP ${response.status}${codes?.length ? `, code ${codes.join(', ')}` : ''}`;
}

async function findDatabase() {
  for (let page = 1; page <= 100; page++) {
    const response = await api('GET', `/d1/database?per_page=100&page=${page}`);
    if (!response.ok || !Array.isArray(response.data?.result)) {
      throw new Error(`Could not list D1 databases (${errorCodes(response)}).`);
    }
    const match = response.data.result.find((database) => database.name === databaseName);
    if (match) return match;
    const totalPages = response.data.result_info?.total_pages;
    if (typeof totalPages === 'number' ? page >= totalPages : response.data.result.length < 100) {
      return null;
    }
  }
  throw new Error('D1 database listing exceeded 100 pages.');
}

async function ensureDatabase() {
  let database = await findDatabase();
  let disposition = 'existing';
  if (!database) {
    const created = await api('POST', '/d1/database', { name: databaseName });
    if (created.ok) {
      database = created.data?.result;
      disposition = 'created';
    } else {
      // Another run may have created it between our list and create requests.
      database = await findDatabase();
      if (!database) throw new Error(`Could not create D1 database (${errorCodes(created)}).`);
    }
  }
  const id = database?.uuid;
  if (typeof id !== 'string' || !/^[0-9a-f-]{32,36}$/i.test(id)) {
    throw new Error('Cloudflare returned an invalid D1 database ID.');
  }
  return { id, disposition };
}

async function ensurePrivateBucket() {
  let bucket = await api('GET', `/r2/buckets/${bucketName}`);
  let disposition = 'existing';
  if (!bucket.ok) {
    if (bucket.status !== 404) {
      return { ready: false, reason: `Could not inspect R2 bucket (${errorCodes(bucket)}).` };
    }
    const created = await api('POST', '/r2/buckets', { name: bucketName });
    if (!created.ok) {
      bucket = await api('GET', `/r2/buckets/${bucketName}`);
      if (!bucket.ok) {
        return { ready: false, reason: `R2 bucket could not be created or R2 is unavailable (${errorCodes(created)}).` };
      }
    } else {
      disposition = 'created';
    }
  }

  // A bucket created through this API is private by default. Check any existing
  // public access too, so a reused bucket cannot be reported ready if exposed.
  const [custom, managed] = await Promise.all([
    api('GET', `/r2/buckets/${bucketName}/domains/custom`),
    api('GET', `/r2/buckets/${bucketName}/domains/managed`),
  ]);
  if (!custom.ok || !managed.ok || !Array.isArray(custom.data?.result?.domains) ||
      typeof managed.data?.result?.enabled !== 'boolean') {
    return { ready: false, reason: 'Bucket exists, but public access could not be verified.' };
  }
  if (managed.data.result.enabled || custom.data.result.domains.some((domain) => domain.enabled)) {
    return { ready: false, reason: 'Bucket exists but has public access enabled.' };
  }
  return { ready: true, disposition };
}

try {
  const database = await ensureDatabase();
  appendFileSync(process.env.GITHUB_OUTPUT, `d1_id=${database.id}\n`);
  appendFileSync(process.env.GITHUB_OUTPUT, `d1_disposition=${database.disposition}\n`);
  console.log(`D1 database ${database.disposition}: ${databaseName} (${database.id})`);

  let bucket;
  try {
    bucket = await ensurePrivateBucket();
  } catch {
    bucket = { ready: false, reason: 'R2 request failed; check account enrollment and token permissions.' };
  }
  appendFileSync(process.env.GITHUB_OUTPUT, `r2_ready=${bucket.ready}\n`);
  if (bucket.ready) {
    console.log(`Private R2 bucket ${bucket.disposition}: ${bucketName}`);
  } else {
    console.warn(`R2 not ready: ${bucket.reason}`);
  }
} catch (error) {
  // Keep API response bodies and credentials out of Actions logs.
  console.error(error instanceof Error ? error.message : 'Cloudflare provisioning failed.');
  process.exitCode = 1;
}
