import { describe, expect, it } from "vite-plus/test";

import { migrateDatabase } from "@driver-dashboard/db/migrate";
import { createTestDatabase } from "@driver-dashboard/db/testing";

describe("旧数据库角色迁移", () => {
  it("保留已有user/account/session/audit外键记录", async () => {
    const fixture = await createTestDatabase(true);

    try {
      const c = fixture.db.$client;
      c.prepare(
        "INSERT INTO user(id,email,name) VALUES('legacy','legacy@example.test','原用户')"
      ).run();
      c.prepare(
        "INSERT INTO account(id,account_id,user_id,provider_id,password) VALUES('a','legacy','legacy','credential','hashed-value')"
      ).run();
      c.prepare(
        "INSERT INTO session(id,token,user_id,expires_at) VALUES('s','opaque','legacy',9999999999999)"
      ).run();
      c.prepare(
        "INSERT INTO hardware(id,ordinal,source_data,implementation,single_test,multi_test,blocker,next_action,owner,version,updated_at) VALUES('old',0,?, 'partial','partial','not_tested','','','',2,'2026-11-04T00:00:00Z')"
      ).run(JSON.stringify({ id: "old" }));
      c.prepare(
        "INSERT INTO hardware_audit(id,hardware_id,actor_id,created_at,version,entry) VALUES('audit','old','legacy','2026-11-04T00:00:00Z',2,?)"
      ).run(JSON.stringify({ reason: "原审计保留" }));
      migrateDatabase(fixture.db);

      const counts = ["user", "account", "session", "hardware_audit"].map(
        (table) =>
          c.prepare(`SELECT count(*) AS count FROM ${table}`).get()?.count
      );

      expect(counts).toStrictEqual([1, 1, 1, 1]);
      expect(
        c.prepare("SELECT role FROM user WHERE id='legacy'").get()?.role
      ).toBe("member");
      expect(c.prepare("PRAGMA foreign_key_check").all()).toHaveLength(0);
    } finally {
      await fixture.remove();
    }
  });
});
