import { z } from "zod";

import {
  hardwareSnapshotSchema,
  moduleReferenceSchema,
  inventoryChangeSchema,
} from "#src/domain.ts";
import type { HardwareRecord } from "#src/domain.ts";
import type { Database } from "#src/index.ts";

const metadataSchema = z.object({
  snapshot: hardwareSnapshotSchema,
  modules: z.array(moduleReferenceSchema),
});

export const readInventoryMetadata = (db: Database) => {
  const row = db.$client
    .prepare("SELECT data FROM hardware_snapshot WHERE id='baseline'")
    .get();

  if (row === undefined) {
    return null;
  }

  const data: unknown = JSON.parse(
    z.object({ data: z.string() }).parse(row).data
  );

  const current = metadataSchema.safeParse(data);

  if (current.success) {
    return current.data;
  }

  return { snapshot: hardwareSnapshotSchema.parse(data), modules: [] };
};

export const readInventoryBundleDigest = (db: Database) => {
  const row = db.$client
    .prepare("SELECT data FROM hardware_snapshot WHERE id='baseline'")
    .get();

  if (row === undefined) {
    return null;
  }

  const data: unknown = JSON.parse(
    z.object({ data: z.string() }).parse(row).data
  );

  const metadata = z
    .object({ bundleDigest: z.string().regex(/^[0-9a-f]{64}$/u) })
    .safeParse(data);

  return metadata.success ? metadata.data.bundleDigest : null;
};

export const sourceSummary = (item: HardwareRecord) => ({
  name: item.name,
  model: item.model,
  bus: item.bus,
  quantityLabel: item.quantityLabel,
  source: item.source,
  archived: item.archived,
  inventoryNote: item.inventoryNote,
});

export const inventoryHistory = (db: Database, hardwareId: string) =>
  db.$client
    .prepare(
      "SELECT entry FROM inventory_changes WHERE hardware_id=? ORDER BY revision DESC,rowid DESC LIMIT 50"
    )
    .all(hardwareId)
    .map((row) =>
      inventoryChangeSchema.parse(
        JSON.parse(z.object({ entry: z.string() }).parse(row).entry)
      )
    );
