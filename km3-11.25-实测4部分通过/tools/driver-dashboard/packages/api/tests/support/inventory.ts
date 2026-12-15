import { randomBytes, randomUUID } from "node:crypto";

import { createAuth } from "@driver-dashboard/auth";
import { provisionAccount } from "@driver-dashboard/auth/provision";
import {
  baselineSchema,
  hardwareRecordSchema,
} from "@driver-dashboard/db/domain";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { createApi } from "#src/index.ts";

import v1Data from "../fixtures/hardware-baseline-v1.json" with { type: "json" };

export const v1Baseline = baselineSchema.parse(v1Data);
const inventoryOrigin = "http://127.0.0.1:4630";

export const createV1Inventory = async () => {
  const fixture = await createTestDatabase("inventory-v1");
  const client = fixture.db.$client;
  const now = "2026-11-04T04:30:00.000Z";

  for (const [ordinal, item] of v1Data.items.entries()) {
    client
      .prepare(
        "INSERT INTO hardware(id,ordinal,source_data,implementation,single_test,multi_test,blocker,next_action,owner,version,updated_at) VALUES(?,?,?,?,?,?,?,?,?,1,?)"
      )
      .run(
        item.id,
        ordinal,
        JSON.stringify(item),
        item.implementation,
        item.singleTest,
        item.multiTest,
        item.blocker,
        item.nextAction,
        item.owner,
        now
      );
  }

  client
    .prepare("INSERT INTO hardware_snapshot(id,data) VALUES('baseline',?)")
    .run(JSON.stringify(v1Data.snapshot));
  const email = `${randomUUID()}@example.test`;
  const password = randomBytes(24).toString("hex");

  const user = await provisionAccount(fixture.db, {
    email,
    name: "真实旧库协作者",
    password,
  });

  const secret = randomBytes(40).toString("hex");
  const auth = createAuth({ db: fixture.db, baseURL: inventoryOrigin, secret });
  const api = createApi({ db: fixture.db, auth, origin: inventoryOrigin });

  const login = await api.request("/auth/sign-in/email", {
    method: "POST",
    headers: { Origin: inventoryOrigin, "Content-Type": "application/json" },
    body: JSON.stringify({ email, password }),
  });

  if (login.status !== 200) {
    throw new Error("Could not establish legacy real BetterAuth session");
  }

  const cookie = login.headers
    .getSetCookie()
    .map((value) => value.split(";")[0])
    .join("; ");

  const headers = {
    Origin: inventoryOrigin,
    "Content-Type": "application/json",
    Cookie: cookie,
  };

  const old = v1Baseline.items.find((item) => item.id === "l7p-climb-driver");

  if (old === undefined) {
    throw new Error("Missing original v1 driver");
  }

  const before = hardwareRecordSchema.parse({
    ...old,
    version: 1,
    updatedAt: now,
  });

  const after = {
    ...before,
    implementation: "implemented" as const,
    singleTest: "passed" as const,
    owner: "旧库测试负责人",
    blocker: "人工阻塞不得覆盖",
    nextAction: "人工计划不得覆盖",
    version: 2,
    updatedAt: "2026-11-04T04:35:00.000Z",
  };

  client
    .prepare(
      "UPDATE hardware SET implementation=?,single_test=?,owner=?,blocker=?,next_action=?,version=?,updated_at=? WHERE id=?"
    )
    .run(
      after.implementation,
      after.singleTest,
      after.owner,
      after.blocker,
      after.nextAction,
      after.version,
      after.updatedAt,
      after.id
    );

  const audit = {
    id: randomUUID(),
    hardwareId: old.id,
    hardwareName: old.name,
    actor: email,
    createdAt: after.updatedAt,
    reason: "旧库真实人工更新",
    evidenceNote: "旧库受控测试证据范围仅本临时数据库",
    before: { ...before },
    after: { ...after },
  };

  client
    .prepare(
      "INSERT INTO hardware_audit(id,hardware_id,actor_id,created_at,version,entry) VALUES(?,?,?,?,?,?)"
    )
    .run(
      audit.id,
      old.id,
      user.id,
      audit.createdAt,
      after.version,
      JSON.stringify(audit)
    );

  return { ...fixture, api, auth, headers, edited: after, audit };
};

export const inventoryDatabaseState = (
  db: ReturnType<typeof createTestDatabase> extends Promise<infer F>
    ? F extends { db: infer D }
      ? D
      : never
    : never
) => ({
  hardware: db.$client.prepare("SELECT * FROM hardware ORDER BY id").all(),
  snapshot: db.$client
    .prepare("SELECT * FROM hardware_snapshot ORDER BY id")
    .all(),
  inventory: db.$client
    .prepare("SELECT * FROM inventory_changes ORDER BY id")
    .all(),
  audit: db.$client.prepare("SELECT * FROM hardware_audit ORDER BY id").all(),
});
