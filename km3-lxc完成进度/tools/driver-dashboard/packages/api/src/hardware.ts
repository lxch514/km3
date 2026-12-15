import { z } from "zod";

import {
  hardwareRecordSchema,
  hardwareSnapshotSchema,
  auditEntrySchema,
  inventoryChangeSchema,
  moduleReferenceSchema,
} from "@driver-dashboard/db/domain";
import type {
  HardwareRecord,
  HardwareSnapshot,
  AuditEntry,
  ModuleReference,
  InventoryChange,
} from "@driver-dashboard/db/domain";

// Browser-safe contract: no database connection, authentication instance, or Node imports.
export {
  implementationValues,
  testStatusValues,
  evidenceKindValues,
  implementationSchema,
  testStatusSchema,
  hardwareRecordSchema,
  hardwarePatchSchema,
  hardwareSnapshotSchema,
  evidenceSchema,
  auditEntrySchema,
  inventoryChangeSchema,
  moduleReferenceSchema,
} from "@driver-dashboard/db/domain";

export type {
  HardwareRecord,
  Evidence,
  AuditEntry,
  HardwarePatch,
  HardwareSnapshot,
  InventoryChange,
  ModuleReference,
} from "@driver-dashboard/db/domain";

export const hardwareListSchema = z.object({
  items: z.array(hardwareRecordSchema),
  snapshot: hardwareSnapshotSchema,
  modules: z.array(moduleReferenceSchema),
});

export const hardwareDetailSchema = z.object({
  item: hardwareRecordSchema,
  history: z.array(auditEntrySchema),
  inventoryHistory: z.array(inventoryChangeSchema),
});

export const hardwarePatchResponseSchema = z.object({
  item: hardwareRecordSchema,
  audit: auditEntrySchema,
});

export const errorResponseSchema = z.object({
  error: z.object({
    code: z.string(),
    message: z.string(),
    fields: z
      .array(z.object({ path: z.string(), message: z.string() }))
      .optional(),
  }),
});

export const hardwareConflictResponseSchema = errorResponseSchema.extend({
  current: hardwareRecordSchema,
});

export const setupStatusSchema = z.object({ required: z.boolean() });
export const setupValidateResponseSchema = z.object({ valid: z.literal(true) });

export const setupCompleteResponseSchema = z.object({
  created: z.literal(true),
  role: z.literal("admin"),
});

export const setupTokenInputSchema = z.strictObject({
  token: z.string().max(200),
});

export const setupCompleteInputSchema = z.strictObject({
  token: z.string().max(200),
  email: z
    .email("账号邮箱格式无效")
    .max(254)
    .transform((value) => value.toLowerCase()),
  name: z.string().trim().min(1, "显示名称必填").max(80),
  password: z
    .string()
    .min(12, "密码至少12字符")
    .max(128)
    .refine((value) => value.trim().length > 0, "密码不得为空白"),
});

export const registerInputSchema = z.strictObject({
  code: z.string().min(1).max(256),
  email: z.string().min(1).max(254),
  name: z.string().min(1).max(80),
  // The 12–128 character rule lives in `provisionAccount`, so invitation and CLI paths agree.
  password: z.string().min(1).max(256),
});

export const registerResponseSchema = z.object({
  created: z.literal(true),
  role: z.literal("member"),
});

export interface HardwareListResponse {
  items: HardwareRecord[];
  snapshot: HardwareSnapshot;
  modules: ModuleReference[];
}

export interface HardwareDetailResponse {
  item: HardwareRecord;
  history: AuditEntry[];
  inventoryHistory: InventoryChange[];
}

export interface HardwarePatchResponse {
  item: HardwareRecord;
  audit: AuditEntry;
}
