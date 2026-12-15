import { mkdtemp, rm, cp, mkdir } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

import { migrate } from "drizzle-orm/node-sqlite/migrator";

import { createDb } from "#src/index.ts";
import { migrateDatabase } from "#src/migrate.ts";

/** A migrated database of its own in a fresh temporary directory, deleted by `remove`. */
export const createTestDatabase = async (
  legacy: boolean | "inventory-v1" = false
) => {
  const dir = await mkdtemp(path.join(tmpdir(), "driver-dashboard-test-"));
  const url = path.join(dir, "test.db");
  const db = createDb(url);

  if (legacy === false) {
    migrateDatabase(db);
  } else {
    const migrationsFolder = path.join(dir, "migrations");
    await mkdir(migrationsFolder);
    await Promise.all(
      [
        "20261104040914_init",
        "20261104041650_tidy_speed",
        ...(legacy === "inventory-v1" ? ["20261104051839_hesitant_dust"] : []),
      ].map(async (name) => {
        await cp(
          fileURLToPath(new URL(`migrations/${name}`, import.meta.url)),
          path.join(migrationsFolder, name),
          { recursive: true }
        );
      })
    );
    migrate(db, { migrationsFolder });
  }

  return {
    db,
    remove: async () => {
      if (db.$client.isOpen) {
        db.$client.close();
      }

      await rm(dir, { force: true, maxRetries: 10, recursive: true });
    },
    url,
  };
};
