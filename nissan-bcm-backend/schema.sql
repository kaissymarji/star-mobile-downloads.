CREATE TABLE IF NOT EXISTS purchases (
  order_id TEXT PRIMARY KEY,
  checkout_id TEXT NOT NULL UNIQUE,
  claim_hash TEXT NOT NULL,
  access_hash TEXT,
  capture_id TEXT UNIQUE,
  status TEXT NOT NULL CHECK (status IN ('created', 'paid')),
  created_at TEXT NOT NULL,
  used_at TEXT,
  used_code_hash TEXT,
  result_old TEXT,
  result_new TEXT
);

CREATE UNIQUE INDEX IF NOT EXISTS purchases_access_hash
ON purchases(access_hash) WHERE access_hash IS NOT NULL;
