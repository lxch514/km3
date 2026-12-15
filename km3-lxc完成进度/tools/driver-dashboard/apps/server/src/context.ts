import { mkdirSync } from "node:fs";
import path from "node:path";

import { createAuth } from "@driver-dashboard/auth";
import { createDb } from "@driver-dashboard/db";
import { migrateDatabase } from "@driver-dashboard/db/migrate";
import { seedHardware } from "@driver-dashboard/db/seed";

import { databasePath, env } from "#src/env.ts";

process.umask(0o077);

mkdirSync(path.dirname(databasePath), { recursive: true, mode: 0o700 });

export const db = createDb(databasePath);

migrateDatabase(db);

seedHardware(db);

export const auth = createAuth({
  baseURL: env.BETTER_AUTH_URL,
  db,
  secret: env.BETTER_AUTH_SECRET,
  production: env.NODE_ENV === "production",
});
