import { sql } from "drizzle-orm";
import {
  check,
  index,
  integer,
  snakeCase,
  text,
} from "drizzle-orm/sqlite-core";

import { user } from "#src/schema/auth.ts";

export const hardware = snakeCase.table(
  "hardware",
  {
    id: text().primaryKey(),
    ordinal: integer().notNull().unique(),
    sourceData: text().notNull(),
    archived: integer({ mode: "boolean" }).notNull().default(false),
    implementation: text().notNull(),
    singleTest: text().notNull(),
    multiTest: text().notNull(),
    blocker: text().notNull(),
    nextAction: text().notNull(),
    owner: text().notNull(),
    version: integer().notNull().default(1),
    updatedAt: text().notNull(),
  },
  (t) => [
    check(
      "hardware_source_json",
      sql`json_valid(${t.sourceData}) and json_extract(${t.sourceData}, '$.id') = ${t.id}`
    ),
    check(
      "hardware_implementation",
      sql`${t.implementation} in ('not_started','partial','implemented')`
    ),
    check(
      "hardware_single_test",
      sql`${t.singleTest} in ('not_tested','partial','passed','failed','not_applicable')`
    ),
    check(
      "hardware_multi_test",
      sql`${t.multiTest} in ('not_tested','partial','passed','failed','not_applicable')`
    ),
    check("hardware_version", sql`${t.version} >= 1`),
    check(
      "hardware_text_lengths",
      sql`length(${t.blocker}) <= 2000 and length(${t.nextAction}) <= 2000 and length(${t.owner}) <= 80`
    ),
  ]
);

export const hardwareSnapshot = snakeCase.table(
  "hardware_snapshot",
  {
    id: text().primaryKey(),
    data: text().notNull(),
  },
  (t) => [
    check(
      "hardware_snapshot_json",
      sql`json_valid(${t.data}) and ${t.id} = 'baseline'`
    ),
  ]
);

export const hardwareAudit = snakeCase.table(
  "hardware_audit",
  {
    id: text().primaryKey(),
    hardwareId: text()
      .notNull()
      .references(() => hardware.id, { onDelete: "restrict" }),
    actorId: text()
      .notNull()
      .references(() => user.id, { onDelete: "restrict" }),
    createdAt: text().notNull(),
    version: integer().notNull(),
    entry: text().notNull(),
  },
  (t) => [
    index("hardware_audit_recent").on(t.hardwareId, t.createdAt),
    check("hardware_audit_json", sql`json_valid(${t.entry})`),
    check(
      "hardware_audit_reason",
      sql`length(trim(json_extract(${t.entry}, '$.reason'))) between 3 and 500`
    ),
    check("hardware_audit_version", sql`${t.version} >= 2`),
  ]
);
