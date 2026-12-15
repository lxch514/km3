import { createHash, randomUUID } from "node:crypto";

import { z } from "zod";

import { baselineSchema } from "#src/domain.ts";
import type {
  Evidence,
  HardwareBaselineInput,
  HardwareBaseline,
  HardwareRecord,
  HardwareSeed,
  InventoryChange,
} from "#src/domain.ts";
import { getHardware } from "#src/hardware.ts";
import type { Database } from "#src/index.ts";
import {
  readInventoryMetadata,
  readInventoryBundleDigest,
  sourceSummary,
} from "#src/inventory.ts";

import baselineData from "../data/hardware-baseline.json" with { type: "json" };

type JsonValue =
  | null
  | boolean
  | number
  | string
  | JsonValue[]
  | { [key: string]: JsonValue };

const jsonObjectSchema = z.record(z.string(), z.json());

const canonicalJson = (value: JsonValue): string => {
  if (Array.isArray(value)) {
    return `[${value.map(canonicalJson).join(",")}]`;
  }

  const object = jsonObjectSchema.safeParse(value);

  if (object.success) {
    const keys = Object.keys(object.data).toSorted();

    return `{${keys
      .map(
        (key) =>
          `${JSON.stringify(key)}:${canonicalJson(object.data[key] ?? null)}`
      )
      .join(",")}}`;
  }

  return JSON.stringify(value);
};

const bundleDigest = (baseline: HardwareBaseline) =>
  createHash("sha256").update(canonicalJson(baseline)).digest("hex");

const sourceFields = (item: HardwareSeed) => {
  const {
    name,
    model,
    category,
    quantity,
    quantityUnit,
    quantityLabel,
    bus,
    protocol,
    location,
    parentId,
    evidence,
    source,
    inventoryNote,
    trackingGroup,
  } = item;

  return {
    name,
    model,
    category,
    quantity,
    quantityUnit,
    quantityLabel,
    bus,
    protocol,
    location,
    parentId,
    evidence,
    source,
    inventoryNote,
    trackingGroup,
  };
};

const mergeEvidence = (
  before: Evidence[],
  incoming: Evidence[],
  revision: number
) => {
  const merged = new Map(before.map((evidence) => [evidence.id, evidence]));

  for (const evidence of incoming) {
    const previous = merged.get(evidence.id);

    if (previous === undefined) {
      merged.set(evidence.id, evidence);
      continue;
    }

    if (JSON.stringify(previous) === JSON.stringify(evidence)) {
      continue;
    }

    const id = `${evidence.id}-source-r${revision}`;
    const conflict = merged.get(id);
    const next = { ...evidence, id };

    if (
      conflict !== undefined &&
      JSON.stringify(conflict) !== JSON.stringify(next)
    ) {
      throw new Error("Inventory evidence revision is inconsistent");
    }

    merged.set(id, next);
  }

  return [...merged.values()];
};

// One synchronous critical section: source rows, archive flags, ordinal order, system audit and snapshot commit together.
export const reconcileHardware = (
  db: Database,
  input: HardwareBaselineInput
) => {
  const baseline = baselineSchema.parse(input);
  const digest = bundleDigest(baseline);
  const client = db.$client;
  client.exec("BEGIN IMMEDIATE");

  try {
    const previousMetadata = readInventoryMetadata(db);

    if (previousMetadata !== null) {
      if (previousMetadata.snapshot.revision > baseline.snapshot.revision) {
        throw new Error(
          "Inventory downgrade rejected: database revision is newer than bundle"
        );
      }

      if (previousMetadata.snapshot.revision === baseline.snapshot.revision) {
        if (
          previousMetadata.snapshot.sourceSha256 !==
          baseline.snapshot.sourceSha256
        ) {
          throw new Error("Inventory revision hash conflict");
        }

        if (readInventoryBundleDigest(db) !== digest) {
          throw new Error(
            "Inventory content conflict: increment revision when bundle contents change"
          );
        }

        client.exec("COMMIT");

        return;
      }
    }

    const now = new Date().toISOString();

    const existingRows = client
      .prepare("SELECT id,ordinal FROM hardware ORDER BY ordinal ASC")
      .all();

    const existing = existingRows.map((row) => {
      const item = getHardware(db, String(row.id));

      if (item === null) {
        throw new Error("Missing inventory row");
      }

      return item;
    });

    const byId = new Map(existing.map((item) => [item.id, item]));
    const incomingIds = new Set(baseline.items.map((item) => item.id));
    const archived = existing.filter((item) => !incomingIds.has(item.id));
    // Move every current ordinal beyond the entire existing range before assigning the new 0-based order.
    const ordinals = existingRows.map((row) => Number(row.ordinal));

    const offset =
      Math.max(0, ...ordinals) -
      Math.min(0, ...ordinals) +
      existing.length +
      baseline.items.length +
      1;

    client.prepare("UPDATE hardware SET ordinal=ordinal+?").run(offset);

    const addChange = (
      kind: InventoryChange["kind"],
      before: HardwareRecord | null,
      after: HardwareRecord
    ) => {
      const entry: InventoryChange = {
        id: randomUUID(),
        hardwareId: after.id,
        kind,
        revision: baseline.snapshot.revision,
        sourceSha256: baseline.snapshot.sourceSha256,
        at: now,
        before: before === null ? null : sourceSummary(before),
        after: sourceSummary(after),
        previousStatus:
          before === null
            ? null
            : {
                implementation: before.implementation,
                singleTest: before.singleTest,
                multiTest: before.multiTest,
                version: before.version,
              },
        preservation:
          before === null
            ? "新用途仅使用本次可信种子，不继承旧组测试结论"
            : "保留人工状态、负责人、阻塞、下一步、全部旧证据与人工审计；仅同步来源/归档范围",
      };

      client
        .prepare(
          "INSERT INTO inventory_changes(id,hardware_id,revision,at,entry) VALUES(?,?,?,?,?)"
        )
        .run(
          entry.id,
          entry.hardwareId,
          entry.revision,
          entry.at,
          JSON.stringify(entry)
        );
    };

    for (const [ordinal, seed] of baseline.items.entries()) {
      const before = byId.get(seed.id);

      if (before === undefined) {
        client
          .prepare(
            "INSERT INTO hardware(id,ordinal,source_data,implementation,single_test,multi_test,blocker,next_action,owner,archived,version,updated_at) VALUES(?,?,?,?,?,?,?,?,?,0,1,?)"
          )
          .run(
            seed.id,
            ordinal,
            JSON.stringify(seed),
            seed.implementation,
            seed.singleTest,
            seed.multiTest,
            seed.blocker,
            seed.nextAction,
            seed.owner,
            now
          );
        addChange("added", null, {
          ...seed,
          archived: false,
          version: 1,
          updatedAt: now,
        });
        continue;
      }

      const source = {
        ...seed,
        evidence: mergeEvidence(
          before.evidence,
          seed.evidence,
          baseline.snapshot.revision
        ),
      };

      const changed =
        before.archived ||
        JSON.stringify(sourceFields(before)) !==
          JSON.stringify(sourceFields(source));

      const after: HardwareRecord = {
        ...before,
        ...source,
        implementation: before.implementation,
        singleTest: before.singleTest,
        multiTest: before.multiTest,
        blocker: before.blocker,
        nextAction: before.nextAction,
        owner: before.owner,
        archived: false,
        version: before.version + (changed ? 1 : 0),
        updatedAt: changed ? now : before.updatedAt,
      };

      client
        .prepare(
          "UPDATE hardware SET source_data=?,ordinal=?,archived=0,version=?,updated_at=? WHERE id=?"
        )
        .run(
          JSON.stringify(source),
          ordinal,
          after.version,
          after.updatedAt,
          seed.id
        );

      if (changed) {
        addChange(
          before.archived ? "reactivated" : "source_updated",
          before,
          after
        );
      }
    }

    for (const [index, before] of archived.entries()) {
      const changed = !before.archived;

      const after = {
        ...before,
        archived: true,
        version: before.version + (changed ? 1 : 0),
        updatedAt: changed ? now : before.updatedAt,
      };

      client
        .prepare(
          "UPDATE hardware SET ordinal=?,archived=1,version=?,updated_at=? WHERE id=?"
        )
        .run(
          baseline.items.length + index,
          after.version,
          after.updatedAt,
          before.id
        );

      if (changed) {
        addChange("archived", before, after);
      }
    }

    client
      .prepare(
        "INSERT INTO hardware_snapshot(id,data) VALUES('baseline',?) ON CONFLICT(id) DO UPDATE SET data=excluded.data"
      )
      .run(
        JSON.stringify({
          snapshot: baseline.snapshot,
          modules: baseline.modules,
          bundleDigest: digest,
        })
      );
    client.exec("COMMIT");
  } catch (error) {
    client.exec("ROLLBACK");
    throw error;
  }
};

export const seedHardware = (db: Database) => {
  reconcileHardware(db, baselineSchema.parse(baselineData));
};
