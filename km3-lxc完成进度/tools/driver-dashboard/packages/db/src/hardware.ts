import { randomUUID } from "node:crypto";
import type { SQLOutputValue } from "node:sqlite";

import { z } from "zod";

import {
  auditEntrySchema,
  hardwareRecordSchema,
  hardwareSeedSchema,
} from "#src/domain.ts";
import type { AuditEntry, HardwarePatch, HardwareRecord } from "#src/domain.ts";
import type { Database } from "#src/index.ts";
import { readInventoryMetadata } from "#src/inventory.ts";

const storedHardwareSchema = z.object({
  source_data: z.string(),
  archived: z.number().int().min(0).max(1),
  implementation: z.string(),
  single_test: z.string(),
  multi_test: z.string(),
  blocker: z.string(),
  next_action: z.string(),
  owner: z.string(),
  version: z.number(),
  updated_at: z.string(),
});

const decodeHardware = (
  row: Record<string, SQLOutputValue>
): HardwareRecord => {
  const stored = storedHardwareSchema.parse(row);

  return hardwareRecordSchema.parse({
    ...hardwareSeedSchema.parse(JSON.parse(stored.source_data)),
    archived: stored.archived === 1,
    implementation: stored.implementation,
    singleTest: stored.single_test,
    multiTest: stored.multi_test,
    blocker: stored.blocker,
    nextAction: stored.next_action,
    owner: stored.owner,
    version: stored.version,
    updatedAt: stored.updated_at,
  });
};

const decodeAudit = (row: Record<string, SQLOutputValue>): AuditEntry =>
  auditEntrySchema.parse(
    JSON.parse(z.object({ entry: z.string() }).parse(row).entry)
  );

export const listHardware = (db: Database, archived = false) => {
  const metadata = readInventoryMetadata(db);

  if (metadata === null) {
    throw new Error("Inventory has not been seeded");
  }

  return {
    items: db.$client
      .prepare("SELECT * FROM hardware WHERE archived=? ORDER BY ordinal ASC")
      .all(archived ? 1 : 0)
      .map(decodeHardware),
    ...metadata,
  };
};

export const getHardware = (db: Database, id: string) => {
  const row = db.$client.prepare("SELECT * FROM hardware WHERE id = ?").get(id);

  return row === undefined ? null : decodeHardware(row);
};

export const listAudit = (db: Database, hardwareId: string) =>
  db.$client
    .prepare(
      "SELECT entry FROM hardware_audit WHERE hardware_id = ? ORDER BY version DESC LIMIT 50"
    )
    .all(hardwareId)
    .map(decodeAudit);

export const listActivity = (db: Database) =>
  db.$client
    .prepare(
      "SELECT entry FROM hardware_audit ORDER BY created_at DESC, rowid DESC LIMIT 50"
    )
    .all()
    .map(decodeAudit);

export interface SessionActor {
  id: string;
  sessionId: string;
}

type PatchResult =
  | { kind: "updated"; item: HardwareRecord; audit: AuditEntry }
  | { kind: "conflict"; current: HardwareRecord }
  | { kind: "not_found" }
  | { kind: "archived" }
  | { kind: "unauthorized" }
  | { kind: "evidence_required" };

// node:sqlite is synchronous: no Promise or auth/network await may enter this critical section.
export const patchHardware = (
  db: Database,
  id: string,
  patch: HardwarePatch,
  actor: SessionActor
): PatchResult => {
  const client = db.$client;
  client.exec("BEGIN IMMEDIATE");

  try {
    const authenticated = client
      .prepare(
        "SELECT user.email FROM session JOIN user ON user.id=session.user_id WHERE session.id=? AND session.user_id=? AND session.expires_at > ?"
      )
      .get(actor.sessionId, actor.id, Date.now());

    if (authenticated === undefined) {
      client.exec("ROLLBACK");

      return { kind: "unauthorized" };
    }

    const before = getHardware(db, id);

    if (before === null) {
      client.exec("ROLLBACK");

      return { kind: "not_found" };
    }

    if (before.archived) {
      client.exec("ROLLBACK");

      return { kind: "archived" };
    }

    if (before.version !== patch.version) {
      client.exec("ROLLBACK");

      return { kind: "conflict", current: before };
    }

    const newPassed =
      (patch.singleTest === "passed" && before.singleTest !== "passed") ||
      (patch.multiTest === "passed" && before.multiTest !== "passed");

    if (newPassed && patch.evidenceNote.length < 8) {
      client.exec("ROLLBACK");

      return { kind: "evidence_required" };
    }

    const { reason, evidenceNote, version, ...changes } = patch;

    const item: HardwareRecord = {
      ...before,
      ...changes,
      version: version + 1,
      updatedAt: new Date().toISOString(),
    };

    const result = client
      .prepare(
        "UPDATE hardware SET implementation=?, single_test=?, multi_test=?, blocker=?, next_action=?, owner=?, version=?, updated_at=? WHERE id=? AND version=?"
      )
      .run(
        item.implementation,
        item.singleTest,
        item.multiTest,
        item.blocker,
        item.nextAction,
        item.owner,
        item.version,
        item.updatedAt,
        id,
        version
      );

    if (Number(result.changes) !== 1) {
      throw new Error("Hardware compare-and-set invariant failed");
    }

    const audit: AuditEntry = {
      id: randomUUID(),
      hardwareId: id,
      hardwareName: item.name,
      actor: z.object({ email: z.string() }).parse(authenticated).email,
      createdAt: item.updatedAt,
      reason,
      evidenceNote,
      before: { ...before },
      after: { ...item },
    };

    client
      .prepare(
        "INSERT INTO hardware_audit (id, hardware_id, actor_id, created_at, version, entry) VALUES (?, ?, ?, ?, ?, ?)"
      )
      .run(
        audit.id,
        id,
        actor.id,
        audit.createdAt,
        item.version,
        JSON.stringify(audit)
      );
    client.exec("COMMIT");

    return { kind: "updated", item, audit };
  } catch (error) {
    client.exec("ROLLBACK");
    throw error;
  }
};
