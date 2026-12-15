import { z } from "zod";

export const implementationValues = [
  "not_started",
  "partial",
  "implemented",
] as const;

export const testStatusValues = [
  "not_tested",
  "partial",
  "passed",
  "failed",
  "not_applicable",
] as const;

export const evidenceKindValues = [
  "inventory",
  "design",
  "code",
  "offline",
  "readback",
  "motion",
  "human",
] as const;

export const implementationSchema = z.enum(implementationValues);
export const testStatusSchema = z.enum(testStatusValues);
export const hardwareIdSchema = z.string().regex(/^[a-z0-9][a-z0-9_-]{0,99}$/u);

export const evidenceSchema = z.strictObject({
  id: z.string().min(1),
  title: z.string().min(1),
  kind: z.enum(evidenceKindValues),
  source: z.string().min(1),
  summary: z.string(),
  occurredAt: z.string().nullable(),
});

export const hardwareSeedSchema = z.strictObject({
  id: hardwareIdSchema,
  name: z.string().min(1),
  model: z.string(),
  category: z.string().min(1),
  quantity: z.number().nonnegative().nullable(),
  quantityUnit: z.string(),
  quantityLabel: z.string(),
  bus: z.string(),
  protocol: z.string(),
  location: z.string(),
  parentId: hardwareIdSchema.nullable(),
  implementation: implementationSchema,
  singleTest: testStatusSchema,
  multiTest: testStatusSchema,
  blocker: z.string().max(2000),
  nextAction: z.string().max(2000),
  owner: z.string().max(80),
  evidence: z.array(evidenceSchema),
  source: z.string().min(1),
  inventoryNote: z.string().default(""),
  trackingGroup: z.enum(["direct", "indirect", "legacy"]).default("legacy"),
});

export const hardwareRecordSchema = hardwareSeedSchema.extend({
  archived: z.boolean().default(false),
  version: z.int().positive(),
  updatedAt: z.iso.datetime(),
});

export const hardwareSnapshotSchema = z.strictObject({
  project: z.literal("km3"),
  inventorySource: z.string().min(1),
  reviewedAt: z.string().min(1),
  note: z.string().min(1),
  revision: z.int().positive().default(1),
  sourceSha256: z
    .string()
    .regex(/^(?:[0-9a-f]{64}|legacy-v1)$/u)
    .default("legacy-v1"),
});

export const hardwarePatchSchema = z.strictObject({
  version: z.int().positive(),
  implementation: implementationSchema,
  singleTest: testStatusSchema,
  multiTest: testStatusSchema,
  blocker: z.string().trim().max(2000, "阻塞说明最多2000字符"),
  nextAction: z.string().trim().max(2000, "下一步最多2000字符"),
  owner: z.string().trim().max(80, "负责人最多80字符"),
  reason: z
    .string()
    .trim()
    .min(3, "变更理由至少3字符")
    .max(500, "变更理由最多500字符"),
  evidenceNote: z.string().trim().max(2000, "证据说明最多2000字符"),
});

export const auditEntrySchema = z.strictObject({
  id: z.string(),
  hardwareId: hardwareIdSchema,
  hardwareName: z.string(),
  actor: z.string(),
  createdAt: z.iso.datetime(),
  reason: z.string(),
  evidenceNote: z.string(),
  before: z.record(z.string(), z.unknown()),
  after: z.record(z.string(), z.unknown()),
});

export const moduleReferenceSchema = z.strictObject({
  id: hardwareIdSchema,
  name: z.string(),
  model: z.string(),
  quantityLabel: z.string(),
  connection: z.string(),
  note: z.string(),
  source: z.string(),
});

export const baselineSchema = z
  .strictObject({
    snapshot: hardwareSnapshotSchema,
    items: z.array(hardwareSeedSchema).min(1),
    modules: z.array(moduleReferenceSchema).default([]),
  })
  .superRefine(({ items }, ctx) => {
    const ids = new Set(items.map(({ id }) => id));

    if (ids.size !== items.length) {
      ctx.addIssue({
        code: "custom",
        message: "基线硬件ID重复",
        path: ["items"],
      });
    }

    for (const [index, item] of items.entries()) {
      if (
        item.parentId !== null &&
        (!ids.has(item.parentId) || item.parentId === item.id)
      ) {
        ctx.addIssue({
          code: "custom",
          message: "基线父级ID无效",
          path: ["items", index, "parentId"],
        });
      }
    }
  });

export type Evidence = z.infer<typeof evidenceSchema>;

export type HardwareSeed = z.infer<typeof hardwareSeedSchema>;

export type HardwareRecord = z.infer<typeof hardwareRecordSchema>;

export type HardwareSnapshot = z.infer<typeof hardwareSnapshotSchema>;

export type HardwarePatch = z.infer<typeof hardwarePatchSchema>;

export type AuditEntry = z.infer<typeof auditEntrySchema>;

export type HardwareBaseline = z.infer<typeof baselineSchema>;

export const inventorySourceSummarySchema = z.strictObject({
  name: z.string(),
  model: z.string(),
  bus: z.string(),
  quantityLabel: z.string(),
  source: z.string(),
  archived: z.boolean(),
  inventoryNote: z.string(),
});

export const inventoryChangeSchema = z.strictObject({
  id: z.string(),
  hardwareId: hardwareIdSchema,
  kind: z.enum(["added", "source_updated", "archived", "reactivated"]),
  revision: z.int().positive(),
  sourceSha256: z.string(),
  at: z.iso.datetime(),
  before: inventorySourceSummarySchema.nullable(),
  after: inventorySourceSummarySchema,
  previousStatus: z
    .strictObject({
      implementation: implementationSchema,
      singleTest: testStatusSchema,
      multiTest: testStatusSchema,
      version: z.int().positive(),
    })
    .nullable(),
  preservation: z.string(),
});

export type InventoryChange = z.infer<typeof inventoryChangeSchema>;

export type HardwareBaselineInput = z.input<typeof baselineSchema>;

export type ModuleReference = z.infer<typeof moduleReferenceSchema>;
