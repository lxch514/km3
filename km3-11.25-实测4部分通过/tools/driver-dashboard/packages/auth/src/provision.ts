import { randomUUID } from "node:crypto";

import { hashPassword } from "better-auth/crypto";

import type { Database } from "@driver-dashboard/db";
import { closeSetup, validateSetupToken } from "@driver-dashboard/db/bootstrap";

export interface AccountInput {
  email: string;
  name: string;
  password: string;
}

export type ProvisionFailure = "ACCOUNT_EXISTS" | "INVALID_INPUT";

export class ProvisionError extends Error {
  override name = "ProvisionError";
  readonly code: ProvisionFailure;

  constructor(message: string, code: ProvisionFailure = "INVALID_INPUT") {
    super(message);
    this.code = code;
  }
}

const normalizeAccount = (input: AccountInput) => {
  const email = input.email.trim().toLowerCase();
  const name = input.name.trim();

  if (!/^[^\s@]+@[^\s@]+\.[^\s@]+$/u.test(email) || email.length > 254) {
    throw new ProvisionError("邮箱格式无效");
  }

  if (name.length < 1 || name.length > 80) {
    throw new ProvisionError("名称须为1至80字符");
  }

  if (
    input.password.length < 12 ||
    input.password.length > 128 ||
    !input.password.trim()
  ) {
    throw new ProvisionError("密码须为12至128字符，不得为空白");
  }

  return { email, name };
};

// Local trusted caller only: this module is never mounted as an HTTP endpoint.
export const provisionAccount = async (db: Database, input: AccountInput) => {
  const { email, name } = normalizeAccount(input);
  const passwordHash = await hashPassword(input.password);
  const id = randomUUID();
  const now = Date.now();
  db.$client.exec("BEGIN IMMEDIATE");

  try {
    if (
      db.$client
        .prepare("SELECT id FROM user WHERE email = ? COLLATE NOCASE")
        .get(email) !== undefined
    ) {
      throw new ProvisionError("账号已存在，不会覆盖密码", "ACCOUNT_EXISTS");
    }

    db.$client
      .prepare(
        "INSERT INTO user (id, email, name, email_verified, created_at, updated_at) VALUES (?, ?, ?, 0, ?, ?)"
      )
      .run(id, email, name, now, now);
    db.$client
      .prepare(
        "INSERT INTO account (id, account_id, user_id, provider_id, password, created_at, updated_at) VALUES (?, ?, ?, 'credential', ?, ?, ?)"
      )
      .run(randomUUID(), id, id, passwordHash, now, now);
    closeSetup(db);
    db.$client.exec("COMMIT");

    return { id, email, name };
  } catch (error) {
    db.$client.exec("ROLLBACK");
    throw error;
  }
};

export const completeBootstrap = async (
  db: Database,
  token: string,
  input: AccountInput
) => {
  const initial = validateSetupToken(db, token);

  if (initial !== "valid") {
    return initial;
  }

  const { email, name } = normalizeAccount(input);
  const passwordHash = await hashPassword(input.password);
  db.$client.exec("BEGIN IMMEDIATE");

  try {
    const current = validateSetupToken(db, token);

    if (current !== "valid") {
      db.$client.exec("ROLLBACK");

      return current;
    }

    const id = randomUUID();
    const now = Date.now();
    db.$client
      .prepare(
        "INSERT INTO user(id,email,name,role,email_verified,created_at,updated_at) VALUES(?,?,?,'admin',0,?,?)"
      )
      .run(id, email, name, now, now);
    db.$client
      .prepare(
        "INSERT INTO account(id,account_id,user_id,provider_id,password,created_at,updated_at) VALUES(?,?,?,'credential',?,?,?)"
      )
      .run(randomUUID(), id, id, passwordHash, now, now);
    closeSetup(db);
    db.$client.exec("COMMIT");

    return "created" as const;
  } catch (error) {
    db.$client.exec("ROLLBACK");
    throw error;
  }
};
