import { createHash, randomBytes, timingSafeEqual } from "node:crypto";

import { z } from "zod";

import type { Database } from "#src/index.ts";

const stateSchema = z.object({
  token_hash: z.string().nullable(),
  expires_at: z.number().nullable(),
  completed_at: z.number().nullable(),
});

const tokenHash = (token: string) =>
  createHash("sha256").update(token).digest("hex");

export const setupRequired = (db: Database) => {
  const state = db.$client
    .prepare("SELECT completed_at FROM bootstrap WHERE id=1")
    .get();

  return (
    (state === undefined || state.completed_at === null) &&
    db.$client.prepare("SELECT id FROM user LIMIT 1").get() === undefined
  );
};

export const closeSetup = (db: Database) => {
  db.$client
    .prepare(
      "INSERT INTO bootstrap(id,token_hash,expires_at,completed_at) VALUES(1,NULL,NULL,?) ON CONFLICT(id) DO UPDATE SET token_hash=NULL,expires_at=NULL,completed_at=coalesce(bootstrap.completed_at,excluded.completed_at)"
    )
    .run(Date.now());
};

export const rotateSetupToken = (db: Database) => {
  db.$client.exec("BEGIN IMMEDIATE");

  try {
    if (!setupRequired(db)) {
      closeSetup(db);
      db.$client.exec("COMMIT");

      return null;
    }

    const token = randomBytes(32).toString("base64url");
    const expiresAt = Date.now() + 24 * 60 * 60 * 1000;
    db.$client
      .prepare(
        "INSERT INTO bootstrap(id,token_hash,expires_at,completed_at) VALUES(1,?,?,NULL) ON CONFLICT(id) DO UPDATE SET token_hash=excluded.token_hash,expires_at=excluded.expires_at"
      )
      .run(tokenHash(token), expiresAt);
    db.$client.exec("COMMIT");

    return { token, expiresAt };
  } catch (error) {
    db.$client.exec("ROLLBACK");
    throw error;
  }
};

export type SetupTokenStatus = "valid" | "closed" | "invalid" | "expired";

export const validateSetupToken = (
  db: Database,
  token: string
): SetupTokenStatus => {
  if (!setupRequired(db)) {
    return "closed";
  }

  const row = db.$client
    .prepare(
      "SELECT token_hash,expires_at,completed_at FROM bootstrap WHERE id=1"
    )
    .get();

  if (row === undefined) {
    return "invalid";
  }

  const state = stateSchema.parse(row);

  if (state.token_hash === null || !/^[A-Za-z0-9_-]{43}$/u.test(token)) {
    return "invalid";
  }

  if (
    !timingSafeEqual(
      Buffer.from(tokenHash(token), "hex"),
      Buffer.from(state.token_hash, "hex")
    )
  ) {
    return "invalid";
  }

  if (state.expires_at === null || state.expires_at <= Date.now()) {
    return "expired";
  }

  return "valid";
};
