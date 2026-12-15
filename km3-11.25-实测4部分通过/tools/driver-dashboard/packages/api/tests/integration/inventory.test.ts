import { describe, expect, it } from "vite-plus/test";

import { baselineSchema } from "@driver-dashboard/db/domain";
import {
  getHardware,
  listHardware,
  listAudit,
} from "@driver-dashboard/db/hardware";
import { inventoryHistory } from "@driver-dashboard/db/inventory";
import { migrateDatabase } from "@driver-dashboard/db/migrate";
import { reconcileHardware, seedHardware } from "@driver-dashboard/db/seed";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { hardwareListSchema, hardwareDetailSchema } from "#src/hardware.ts";

import v2Data from "../../../db/data/hardware-baseline.json" with { type: "json" };
import {
  createV1Inventory,
  v1Baseline,
  inventoryDatabaseState,
} from "../support/inventory.ts";

const v2 = baselineSchema.parse(v2Data);

const preserved = [
  "g30-optical-link",
  "recording-ssd",
  "l7p-climb-driver",
  "climb-drive-motor",
  "sht30-temperature-humidity",
  "water-pressure-transmitter",
  "nvvv-24v-supply",
  "nvvv-48v-supply",
];

const patch = (item: NonNullable<ReturnType<typeof getHardware>>) => ({
  version: item.version,
  implementation: item.implementation,
  singleTest: item.singleTest,
  multiTest: item.multiTest,
  blocker: item.blocker,
  nextAction: item.nextAction,
  owner: item.owner,
  reason: "升级后编辑验证",
  evidenceNote: "",
});

describe("真实v1到v2清单事务同步", () => {
  it("新库仅46进度+5只读module，不捏造19归档，分区16/30", async () => {
    const f = await createTestDatabase();

    try {
      seedHardware(f.db);
      const list = listHardware(f.db);
      expect({
        active: list.items.length,
        archived: listHardware(f.db, true).items.length,
        modules: list.modules.length,
        direct: list.items.filter((item) => item.trackingGroup === "direct")
          .length,
        indirect: list.items.filter((item) => item.trackingGroup === "indirect")
          .length,
      }).toStrictEqual({
        active: 46,
        archived: 0,
        modules: 5,
        direct: 16,
        indirect: 30,
      });
      expect(list.snapshot).toMatchObject({
        revision: 2,
        sourceSha256:
          "7b7a9743926323d33172cb6bf771bd0d0a5af16f9a562728031c1b9c16766b11",
      });
      expect(
        list.modules.every(
          (module) =>
            f.db.$client
              .prepare("SELECT id FROM hardware WHERE id=?")
              .get(module.id) === undefined
        )
      ).toBeTruthy();
      expect(
        list.items.every(
          (item) =>
            item.singleTest === "not_tested" &&
            item.multiTest === "not_tested" &&
            item.version === 1
        )
      ).toBeTruthy();
    } finally {
      await f.remove();
    }
  });

  it("旧库账号/会话/人工audit和编辑完整保留，8同id更新/38新增/19归档", async () => {
    const f = await createV1Inventory();

    try {
      const identityBefore = ["user", "account", "session", "bootstrap"].map(
        (table) =>
          f.db.$client.prepare(`SELECT * FROM ${table} ORDER BY id`).all()
      );

      const auditBefore = f.db.$client
        .prepare("SELECT * FROM hardware_audit")
        .all();

      migrateDatabase(f.db);
      seedHardware(f.db);
      const current = getHardware(f.db, f.edited.id);
      expect({
        owner: current?.owner,
        implementation: current?.implementation,
        single: current?.singleTest,
        blocker: current?.blocker,
        next: current?.nextAction,
        version: current?.version,
      }).toStrictEqual({
        owner: f.edited.owner,
        implementation: f.edited.implementation,
        single: f.edited.singleTest,
        blocker: f.edited.blocker,
        next: f.edited.nextAction,
        version: 3,
      });
      expect(
        ["user", "account", "session", "bootstrap"].map((table) =>
          f.db.$client.prepare(`SELECT * FROM ${table} ORDER BY id`).all()
        )
      ).toStrictEqual(identityBefore);
      expect(
        f.db.$client.prepare("SELECT * FROM hardware_audit").all()
      ).toStrictEqual(auditBefore);
      const oldIds = new Set(v1Baseline.items.map((item) => item.id));
      const list = listHardware(f.db);
      const archived = listHardware(f.db, true);
      expect({
        active: list.items.length,
        archived: archived.items.length,
        preserved: list.items
          .filter((item) => oldIds.has(item.id))
          .map((item) => item.id)
          .toSorted(),
        systemChanges: f.db.$client
          .prepare("SELECT count(*) AS n FROM inventory_changes")
          .get()?.n,
      }).toStrictEqual({
        active: 46,
        archived: 19,
        preserved: preserved.toSorted(),
        systemChanges: 65,
      });
      expect(
        f.db.$client.prepare("PRAGMA foreign_key_check").all()
      ).toHaveLength(0);
    } finally {
      await f.remove();
    }
  });

  it("同id保旧证据并加新CSV，不把PMP旧组测试继承到四新位置", async () => {
    const f = await createV1Inventory();

    try {
      migrateDatabase(f.db);
      seedHardware(f.db);
      const l7p = getHardware(f.db, "l7p-climb-driver");
      const original = v1Baseline.items.find((item) => item.id === l7p?.id);

      if (original === undefined || l7p === null) {
        throw new Error("Missing preserved L7P evidence");
      }

      expect(
        original.evidence.every((evidence) =>
          l7p.evidence.some(
            (saved) =>
              saved.id === evidence.id && saved.summary === evidence.summary
          )
        )
      ).toBeTruthy();
      const pmp = getHardware(f.db, "pmp4010-body-lift-a");
      expect({
        archived: pmp?.archived,
        single: pmp?.singleTest,
        multi: pmp?.multiTest,
      }).toStrictEqual({
        archived: true,
        single: "partial",
        multi: "not_tested",
      });

      const fresh = listHardware(f.db).items.filter((item) =>
        item.id.startsWith("pmmp4010b-body-lift-")
      );

      expect({
        count: fresh.length,
        unverified: fresh.every(
          (item) =>
            item.singleTest === "not_tested" &&
            item.multiTest === "not_tested" &&
            item.version === 1
        ),
      }).toStrictEqual({ count: 4, unverified: true });
      const history = inventoryHistory(f.db, "pmp4010-body-lift-a");
      expect(history[0]).toMatchObject({
        kind: "archived",
        revision: 2,
        previousStatus: { singleTest: "partial" },
      });
    } finally {
      await f.remove();
    }
  });

  it("完整幂等同revision/hash，拒绝同revision不同hash与旧镜像降版", async () => {
    const f = await createV1Inventory();

    try {
      migrateDatabase(f.db);
      seedHardware(f.db);
      const before = inventoryDatabaseState(f.db);
      seedHardware(f.db);
      seedHardware(f.db);
      expect(inventoryDatabaseState(f.db)).toStrictEqual(before);
      expect(() => {
        reconcileHardware(f.db, {
          ...v2,
          snapshot: { ...v2.snapshot, sourceSha256: "a".repeat(64) },
        });
      }).toThrow("hash conflict");
      expect(() => {
        reconcileHardware(f.db, v1Baseline);
      }).toThrow("downgrade");
      expect(inventoryDatabaseState(f.db)).toStrictEqual(before);
    } finally {
      await f.remove();
    }
  });

  it("相同revision和CSV哈希但items或modules漂移必须拒绝且数据库原样", async () => {
    const f = await createV1Inventory();

    try {
      migrateDatabase(f.db);
      seedHardware(f.db);
      const before = inventoryDatabaseState(f.db);

      const alteredItems = {
        ...v2,
        items: v2.items.map((item, index) =>
          index === 0 ? { ...item, model: `${item.model}-changed` } : item
        ),
      };

      const alteredModules = {
        ...v2,
        modules: v2.modules.map((module, index) =>
          index === 0 ? { ...module, note: `${module.note}-changed` } : module
        ),
      };

      expect(() => {
        reconcileHardware(f.db, alteredItems);
      }).toThrow("increment revision");
      expect(() => {
        reconcileHardware(f.db, alteredModules);
      }).toThrow("increment revision");
      expect(inventoryDatabaseState(f.db)).toStrictEqual(before);
    } finally {
      await f.remove();
    }
  });

  it("JSON键序等价不误报内容冲突，不对人工编辑后的DB状态计算digest", async () => {
    const f = await createV1Inventory();

    try {
      migrateDatabase(f.db);

      const reordered = baselineSchema.parse({
        modules: v2.modules.map((module) =>
          Object.fromEntries(Object.entries(module).toReversed())
        ),
        items: v2.items.map((item) =>
          Object.fromEntries(Object.entries(item).toReversed())
        ),
        snapshot: Object.fromEntries(Object.entries(v2.snapshot).toReversed()),
      });

      reconcileHardware(f.db, reordered);
      const current = getHardware(f.db, f.edited.id);

      if (current === null) {
        throw new Error("Missing preserved edited row");
      }

      f.db.$client
        .prepare("UPDATE hardware SET owner=? WHERE id=?")
        .run("digest之后人工编辑", current.id);
      const before = inventoryDatabaseState(f.db);
      seedHardware(f.db);
      expect(inventoryDatabaseState(f.db)).toStrictEqual(before);
      expect(getHardware(f.db, current.id)?.owner).toBe("digest之后人工编辑");
    } finally {
      await f.remove();
    }
  });

  it("系统history插入故障则source/ordinal/archive/snapshot全回滚", async () => {
    const f = await createV1Inventory();

    try {
      migrateDatabase(f.db);
      const before = inventoryDatabaseState(f.db);
      f.db.$client.exec(
        "CREATE TRIGGER reject_inventory BEFORE INSERT ON inventory_changes BEGIN SELECT RAISE(ABORT,'inventory test failure'); END"
      );
      expect(() => {
        seedHardware(f.db);
      }).toThrow("inventory test failure");
      expect(inventoryDatabaseState(f.db)).toStrictEqual(before);
      f.db.$client.exec("DROP TRIGGER reject_inventory");
      seedHardware(f.db);
      expect(listHardware(f.db).items).toHaveLength(46);
    } finally {
      await f.remove();
    }
  });

  it("唯一ordinal两阶段重排无碰撞，源变旧version409，归档410且详情系统/人工区分", async () => {
    const f = await createV1Inventory();

    try {
      migrateDatabase(f.db);
      seedHardware(f.db);

      const stale = await f.api.request(`/hardware/${f.edited.id}`, {
        method: "PATCH",
        headers: f.headers,
        body: JSON.stringify(patch(f.edited)),
      });

      expect(stale.status).toBe(409);
      const old = getHardware(f.db, "pmp4010-body-lift-a");

      if (old === null) {
        throw new Error("Lost archive");
      }

      const blocked = await f.api.request(`/hardware/${old.id}`, {
        method: "PATCH",
        headers: f.headers,
        body: JSON.stringify(patch(old)),
      });

      expect(blocked.status).toBe(410);

      const activeResponse = await f.api.request("/hardware", {
        headers: f.headers,
      });

      const active = hardwareListSchema.parse(await activeResponse.json());

      const archiveResponse = await f.api.request("/hardware?archived=1", {
        headers: f.headers,
      });

      const archive = hardwareListSchema.parse(await archiveResponse.json());

      const detailResponse = await f.api.request(`/hardware/${f.edited.id}`, {
        headers: f.headers,
      });

      const detail = hardwareDetailSchema.parse(await detailResponse.json());
      expect({
        active: active.items.length,
        archive: archive.items.length,
        modules: archive.modules.length,
        human: detail.history.length,
        system: detail.inventoryHistory[0]?.kind,
      }).toStrictEqual({
        active: 46,
        archive: 19,
        modules: 5,
        human: 1,
        system: "source_updated",
      });

      const ordinals = f.db.$client
        .prepare("SELECT ordinal FROM hardware")
        .all()
        .map((row) => Number(row.ordinal));

      expect({
        total: ordinals.length,
        unique: new Set(ordinals).size,
      }).toStrictEqual({ total: 65, unique: 65 });
      expect(listAudit(f.db, f.edited.id)[0]).toStrictEqual(f.audit);
    } finally {
      await f.remove();
    }
  });
});
