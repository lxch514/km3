import { randomBytes, randomUUID } from "node:crypto";

import { beforeAll, describe, expect, it } from "vite-plus/test";
import { z } from "zod";

import { createAuth } from "@driver-dashboard/auth";
import { provisionAccount } from "@driver-dashboard/auth/provision";
import { createDb } from "@driver-dashboard/db";
import { seedHardware } from "@driver-dashboard/db/seed";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import {
  auditEntrySchema,
  hardwareConflictResponseSchema,
  hardwareListSchema,
  hardwareDetailSchema,
  hardwarePatchResponseSchema,
} from "#src/hardware.ts";
import { createApi } from "#src/index.ts";

import {
  db,
  login,
  origin,
  request,
  secret,
  readList,
  readDetail,
  itemAt,
  patchBody,
  sendPatch,
} from "../support/api.ts";

let alice: Awaited<ReturnType<typeof login>>;
let bob: Awaited<ReturnType<typeof login>>;

describe("共享硬件API与真实SQLite", () => {
  beforeAll(async () => {
    alice = await login("甲测试员");
    bob = await login("乙测试员");
  });

  it("46新进度用途与5只读模块、初始独立状态，两个受控账号同读一份", async () => {
    const first = await readList(alice.headers);
    const second = await readList(bob.headers);
    expect(first).toStrictEqual(second);
    expect({
      count: first.items.length,
      ids: new Set(first.items.map((item) => item.id)).size,
      partial: first.items.filter((item) => item.implementation === "partial")
        .length,
      singlePartial: first.items.filter((item) => item.singleTest === "partial")
        .length,
      initial: first.items.every(
        (item) =>
          item.multiTest === "not_tested" &&
          item.version === 1 &&
          item.owner === ""
      ),
      modules: first.modules.length,
    }).toStrictEqual({
      count: 46,
      ids: 46,
      partial: 1,
      singlePartial: 0,
      initial: true,
      modules: 5,
    });
    expect(first.snapshot.note).toContain("审阅时间不是现场时间");
    expect(
      Object.keys(first.snapshot).toSorted((a, b) => a.localeCompare(b))
    ).toStrictEqual([
      "inventorySource",
      "note",
      "project",
      "reviewedAt",
      "revision",
      "sourceSha256",
    ]);
  });

  it("更新版本/源字段只读、会话actor与审计，其他受控账号可读", async () => {
    const item = await itemAt(0, alice.headers);

    const response = await sendPatch(
      item.id,
      { ...patchBody(item), owner: "协同测试", nextAction: "补充资料核对" },
      alice.headers
    );

    expect(response.status).toBe(200);
    const result = hardwarePatchResponseSchema.parse(await response.json());
    expect({
      version: result.item.version,
      source: result.item.source,
      actor: result.audit.actor,
      before: result.audit.before.version,
      after: result.audit.after.version,
    }).toStrictEqual({
      version: 2,
      source: item.source,
      actor: alice.email,
      before: 1,
      after: 2,
    });
    expect(result.item.updatedAt).toMatch(/^\d{4}-\d{2}-\d{2}T/u);

    const detailResponse = await request(`/hardware/${item.id}`, {
      headers: bob.headers,
    });

    expect(detailResponse.headers.get("cache-control")).toBe("no-store");
    const detail = await readDetail(item.id, bob.headers);
    expect(detail).toStrictEqual({
      item: result.item,
      history: [result.audit],
      inventoryHistory: detail.inventoryHistory,
    });
  });

  it.each([
    { implementation: "done" },
    { singleTest: "green" },
    { multiTest: "unknown" },
    { reason: "" },
    { reason: "  " },
    { version: 0 },
    { version: 1.5 },
    { owner: "x".repeat(81) },
    { blocker: "x".repeat(2001) },
    { nextAction: "x".repeat(2001) },
    { evidenceNote: "x".repeat(2001) },
    { reason: "x".repeat(501) },
    { actor: "forged@example.test" },
    { userId: "forged" },
    { quantity: 99 },
    { name: "forged" },
  ])("拒绝非法或额外字段 %#，不产生审计", async (invalid) => {
    const item = await itemAt(1, alice.headers);

    const response = await sendPatch(
      item.id,
      { ...patchBody(item), ...invalid },
      alice.headers
    );

    expect(response.status).toBe(400);
    const detail = await readDetail(item.id, alice.headers);
    expect({
      version: detail.item.version,
      history: detail.history,
    }).toStrictEqual({ version: 1, history: [] });
  });

  it.each(["", "七字以内", "1234567"])(
    "新passed拒绝不足8字符证据 %s",
    async (evidenceNote) => {
      const item = await itemAt(2, alice.headers);

      const response = await sendPatch(
        item.id,
        { ...patchBody(item), singleTest: "passed", evidenceNote },
        alice.headers
      );

      expect(response.status).toBe(400);
    }
  );

  it("新的通过结论证据持久化进审计而非只toast", async () => {
    const item = await itemAt(2, alice.headers);

    const response = await sendPatch(
      item.id,
      {
        ...patchBody(item),
        singleTest: "passed",
        evidenceNote: "独立API测试证据仅测试数据库",
      },
      alice.headers
    );

    expect(response.status).toBe(200);
    const result = hardwarePatchResponseSchema.parse(await response.json());
    const detail = await readDetail(item.id, alice.headers);
    expect({
      status: detail.item.singleTest,
      evidence: detail.history[0]?.evidenceNote,
    }).toStrictEqual({
      status: "passed",
      evidence: "独立API测试证据仅测试数据库",
    });
    expect(detail.history[0]).toStrictEqual(result.audit);
  });

  it("并发同版本仅成功一次，409含current且不覆盖", async () => {
    const item = await itemAt(3, alice.headers);

    const responses = await Promise.all([
      sendPatch(item.id, { ...patchBody(item), owner: "甲" }, alice.headers),
      sendPatch(item.id, { ...patchBody(item), owner: "乙" }, bob.headers),
    ]);

    expect(
      responses.map((response) => response.status).toSorted((a, b) => a - b)
    ).toStrictEqual([200, 409]);

    const conflictResponse = responses.find(
      (response) => response.status === 409
    );

    if (conflictResponse === undefined) {
      throw new Error("Missing conflict");
    }

    const conflict = hardwareConflictResponseSchema.parse(
      await conflictResponse.json()
    );

    expect(conflict).toMatchObject({
      error: { code: "VERSION_CONFLICT" },
      current: { version: 2 },
    });
    const detail = await readDetail(item.id, bob.headers);
    expect({ count: detail.history.length, item: detail.item }).toStrictEqual({
      count: 1,
      item: conflict.current,
    });
  });

  it("审计INSERT失败则状态版本同回滚，500明确失败", async () => {
    const item = await itemAt(4, alice.headers);
    db.$client.exec(
      "CREATE TRIGGER test_fail_audit BEFORE INSERT ON hardware_audit BEGIN SELECT RAISE(ABORT, 'test audit failure'); END"
    );

    try {
      const response = await sendPatch(
        item.id,
        { ...patchBody(item), owner: "不能落库" },
        alice.headers
      );

      expect(response.status).toBe(500);
      await expect(response.json()).resolves.toMatchObject({
        error: { code: "INTERNAL_ERROR" },
      });
    } finally {
      db.$client.exec("DROP TRIGGER test_fail_audit");
    }

    const detail = await readDetail(item.id, alice.headers);
    expect({ item: detail.item, history: detail.history }).toStrictEqual({
      item,
      history: [],
    });
    expect(detail.inventoryHistory).toHaveLength(1);
  });

  it("真实文件关闭重开保留编辑，幂等seed不覆盖状态和审计", async () => {
    const fixture = await createTestDatabase();
    let reopened: ReturnType<typeof createDb> | undefined;

    try {
      seedHardware(fixture.db);

      const user = {
        email: `${randomUUID()}@example.test`,
        name: "独立重开测试",
        password: randomBytes(20).toString("hex"),
      };

      await provisionAccount(fixture.db, user);

      const initialApi = createApi({
        db: fixture.db,
        auth: createAuth({ db: fixture.db, baseURL: origin, secret }),
        origin,
      });

      const loginResponse = await initialApi.request("/auth/sign-in/email", {
        method: "POST",
        headers: { Origin: origin, "Content-Type": "application/json" },
        body: JSON.stringify(user),
      });

      const cookie = loginResponse.headers
        .getSetCookie()
        .map((value) => value.split(";")[0])
        .join("; ");

      const headers = {
        Origin: origin,
        "Content-Type": "application/json",
        Cookie: cookie,
      };

      const initialResponse = await initialApi.request("/hardware", {
        headers,
      });

      const initial = hardwareListSchema.parse(await initialResponse.json());
      const [item] = initial.items;

      if (item === undefined) {
        throw new Error("Missing seeded hardware");
      }

      const saved = await initialApi.request(`/hardware/${item.id}`, {
        method: "PATCH",
        headers,
        body: JSON.stringify({ ...patchBody(item), owner: "真实关闭重开" }),
      });

      expect(saved.status).toBe(200);
      fixture.db.$client.close();
      reopened = createDb(fixture.url);
      seedHardware(reopened);
      seedHardware(reopened);

      const restarted = createApi({
        db: reopened,
        auth: createAuth({ db: reopened, baseURL: origin, secret }),
        origin,
      });

      const response = await restarted.request(`/hardware/${item.id}`, {
        headers,
      });

      const detail = hardwareDetailSchema.parse(await response.json());
      expect({
        owner: detail.item.owner,
        version: detail.item.version,
        history: detail.history.length,
        actor: detail.history[0]?.actor,
      }).toStrictEqual({
        owner: "真实关闭重开",
        version: 2,
        history: 1,
        actor: user.email,
      });
      const listResponse = await restarted.request("/hardware", { headers });
      const list = hardwareListSchema.parse(await listResponse.json());
      expect({
        count: list.items.length,
        snapshot: list.snapshot,
      }).toStrictEqual({ count: 46, snapshot: initial.snapshot });
    } finally {
      reopened?.$client.close();
      await fixture.remove();
    }
  });

  it("404和畸形JSON有明确JSON错误", async () => {
    const missing = await request("/hardware/does-not-exist", {
      headers: alice.headers,
    });

    expect(missing.status).toBe(404);
    const item = await itemAt(5, alice.headers);

    const missingPatch = await sendPatch(
      "does-not-exist",
      patchBody(item),
      alice.headers
    );

    expect(missingPatch.status).toBe(404);

    const invalid = await request(`/hardware/${item.id}`, {
      method: "PATCH",
      headers: alice.headers,
      body: "{",
    });

    expect(invalid.status).toBe(400);
    await expect(invalid.json()).resolves.toMatchObject({
      error: { code: "VALIDATION_ERROR" },
    });
  });

  it("activity是真审计，详情最多最近50条", async () => {
    const item = await itemAt(6, alice.headers);

    for (let index = 0; index < 52; index += 1) {
      // Each write must depend on the preceding version; parallel writes would test conflicts instead.
      // oxlint-disable-next-line eslint/no-await-in-loop
      const response = await sendPatch(
        item.id,
        { ...patchBody(item), version: index + 1, owner: String(index) },
        alice.headers
      );

      expect(response.status).toBe(200);
    }

    const detail = await readDetail(item.id, alice.headers);
    expect({
      count: detail.history.length,
      first: detail.history[0]?.after.version,
      last: detail.history[49]?.after.version,
    }).toStrictEqual({ count: 50, first: 53, last: 4 });
    const activity = await request("/activity", { headers: bob.headers });
    expect(activity.status).toBe(200);

    const activityBody = z
      .object({ items: z.array(auditEntrySchema) })
      .parse(await activity.json());

    expect(activityBody.items.length).toBeGreaterThan(0);
  });
});
