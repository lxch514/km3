import { z } from "zod";

import type {
  HardwarePatch,
  HardwareRecord,
} from "@driver-dashboard/api/hardware";

// Reuse the published shape only; inventory expectations remain independent.
export {
  hardwareRecordSchema as hardwareRecord,
  hardwareSnapshotSchema as hardwareSnapshot,
  hardwareListSchema as hardwareList,
  hardwareDetailSchema as detail,
  hardwareConflictResponseSchema as conflictResponse,
  hardwarePatchResponseSchema as patchResponse,
  errorResponseSchema as errorResponse,
} from "@driver-dashboard/api/hardware";

export type {
  HardwareRecord,
  HardwarePatch,
  ModuleReference,
} from "@driver-dashboard/api/hardware";

export const healthResponse = z.object({
  identity: z.literal("km3-driver-dashboard"),
  status: z.literal("ok"),
});

export const authSession = z.object({
  user: z.object({ id: z.string(), email: z.string() }),
  session: z.object({ id: z.string() }),
});

export const patchBody = (
  row: HardwareRecord,
  overrides: Partial<HardwarePatch> = {}
) =>
  ({
    version: row.version,
    implementation: row.implementation,
    singleTest: row.singleTest,
    multiTest: row.multiTest,
    blocker: row.blocker,
    nextAction: row.nextAction,
    owner: row.owner,
    reason: "独立临时验收变更，不是硬件测试结论",
    evidenceNote: "",
    ...overrides,
  }) satisfies HardwarePatch;
