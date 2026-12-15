import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";

import { z } from "zod";

import { createDb } from "../packages/db/src/index.ts";
import { migrateDatabase } from "../packages/db/src/migrate.ts";
import { hardwareRecord, hardwareSnapshot } from "./contracts.ts";

const legacySchema = z.object({
  snapshot: hardwareSnapshot,
  items: z.array(
    hardwareRecord.omit({ version: true, updatedAt: true, archived: true })
  ),
});

// This fixture tests legacy data reconciliation/UI, not old SQL migration.
// Backend integration owns the additive migration across actual v1 schemas.
export const prepareLegacyInventory = async (
  databasePath: string
): Promise<void> => {
  const raw = await readFile(
    new URL(
      "../packages/api/tests/fixtures/hardware-baseline-v1.json",
      import.meta.url
    )
  );

  assert.equal(
    createHash("sha256").update(raw).digest("hex"),
    "6118add0f865f9ce6005ffaff02027b0a67350ee055561a62fcec87f9df7af0f",
    "v1独立fixture变化，须人工复核，不从v2seed生成旧事实"
  );
  const baseline = legacySchema.parse(JSON.parse(raw.toString("utf-8")));
  assert.equal(baseline.items.length, 27);
  const pmp = baseline.items.find((item) => item.id === "pmp4010-body-lift-a");
  assert.ok(pmp);
  assert.deepEqual(
    [pmp.implementation, pmp.singleTest, pmp.multiTest],
    ["partial", "partial", "not_tested"]
  );
  const db = createDb(databasePath);

  try {
    migrateDatabase(db);

    const insert = db.$client.prepare(
      "INSERT INTO hardware (id, ordinal, source_data, implementation, single_test, multi_test, blocker, next_action, owner, version, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, 1, ?)"
    );

    for (const [index, item] of baseline.items.entries()) {
      insert.run(
        item.id,
        index,
        JSON.stringify(item),
        item.implementation,
        item.singleTest,
        item.multiTest,
        item.blocker,
        item.nextAction,
        item.owner,
        "2026-11-04T04:16:19.076Z"
      );
    }

    db.$client
      .prepare("INSERT INTO hardware_snapshot (id,data) VALUES ('baseline',?)")
      .run(JSON.stringify(baseline.snapshot));
  } finally {
    db.$client.close();
  }
};
