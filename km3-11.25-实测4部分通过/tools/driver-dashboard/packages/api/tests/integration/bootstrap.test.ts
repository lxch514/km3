import { randomBytes, randomUUID } from "node:crypto";
import { readFileSync, statSync, existsSync } from "node:fs";

import { afterEach, describe, expect, it } from "vite-plus/test";

import { createAuth } from "@driver-dashboard/auth";
import { provisionAccount } from "@driver-dashboard/auth/provision";
import { createDb } from "@driver-dashboard/db";
import {
  rotateSetupToken,
  validateSetupToken,
} from "@driver-dashboard/db/bootstrap";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { createApi } from "#src/index.ts";

import {
  publishSetupLink,
  removeSetupLink,
} from "../../../../apps/server/src/setup-link.ts";

const origin = "http://127.0.0.1:4630";
const headers = { Origin: origin, "Content-Type": "application/json" };
const fixtures: Awaited<ReturnType<typeof createTestDatabase>>[] = [];

const account = () => ({
  email: `${randomUUID()}@example.test`,
  name: "首位管理员",
  password: randomBytes(20).toString("hex"),
});

const createFixture = async () => {
  const fixture = await createTestDatabase();
  fixtures.push(fixture);
  const secret = randomBytes(40).toString("hex");
  const auth = createAuth({ db: fixture.db, baseURL: origin, secret });
  const api = createApi({ db: fixture.db, auth, origin });
  const setup = rotateSetupToken(fixture.db);

  if (setup === null) {
    throw new Error("New fixture unexpectedly closed");
  }

  const post = async (path: string, body: Record<string, string>) =>
    await api.request(path, {
      method: "POST",
      headers,
      body: JSON.stringify(body),
    });

  return { ...fixture, auth, api, secret, token: setup.token, post };
};

describe("一次性首位管理员初始化", () => {
  afterEach(async () => {
    await Promise.all(
      fixtures.splice(0).map(async (fixture) => {
        await fixture.remove();
      })
    );
  });

  it("status只有required，GET及validate不消费，DB只保存hash", async () => {
    const f = await createFixture();
    const response = await f.api.request("/setup/status");
    expect({
      status: response.status,
      cache: response.headers.get("cache-control"),
      body: await response.json(),
    }).toStrictEqual({
      status: 200,
      cache: "no-store",
      body: { required: true },
    });

    const [one, two] = await Promise.all([
      f.post("/setup/validate", { token: f.token }),
      f.post("/setup/validate", { token: f.token }),
    ]);

    expect([
      one.status,
      two.status,
      validateSetupToken(f.db, f.token),
    ]).toStrictEqual([200, 200, "valid"]);
    const state = f.db.$client.prepare("SELECT * FROM bootstrap").get();
    expect({
      hashLength: String(state?.token_hash).length,
      contains: JSON.stringify(state).includes(f.token),
      consumed: state?.completed_at,
    }).toStrictEqual({ hashLength: 64, contains: false, consumed: null });
  });

  it("无Token/错误/过期明确拒绝且不建账号", async () => {
    const f = await createFixture();
    const absent = await f.post("/setup/validate", {});

    const wrong = await f.post("/setup/complete", {
      ...account(),
      token: "invalid",
    });

    f.db.$client.prepare("UPDATE bootstrap SET expires_at=0").run();

    const expired = await f.post("/setup/complete", {
      ...account(),
      token: f.token,
    });

    expect([absent.status, wrong.status, expired.status]).toStrictEqual([
      400, 403, 410,
    ]);
    expect(
      f.db.$client.prepare("SELECT count(*) AS n FROM user").get()?.n
    ).toBe(0);
  });

  it("先错误表单后可重试，禁止body role提权字段", async () => {
    const f = await createFixture();

    const invalid = await f.post("/setup/complete", {
      ...account(),
      password: "short",
      token: f.token,
    });

    const extra = await f.post("/setup/complete", {
      ...account(),
      token: f.token,
      role: "admin",
    });

    expect([
      invalid.status,
      extra.status,
      validateSetupToken(f.db, f.token),
    ]).toStrictEqual([400, 400, "valid"]);

    const valid = await f.post("/setup/complete", {
      ...account(),
      token: f.token,
    });

    expect(valid.status).toBe(201);
  });

  it("首位admin持久化，真实BetterAuth登录会话返回admin", async () => {
    const f = await createFixture();
    const user = account();

    const created = await f.post("/setup/complete", {
      ...user,
      token: f.token,
    });

    expect({
      status: created.status,
      body: await created.json(),
    }).toStrictEqual({ status: 201, body: { created: true, role: "admin" } });
    const signIn = await f.post("/auth/sign-in/email", user);

    const cookie = signIn.headers
      .getSetCookie()
      .map((value) => value.split(";")[0])
      .join("; ");

    const session = await f.api.request("/auth/get-session", {
      headers: { Cookie: cookie },
    });

    await expect(session.json()).resolves.toMatchObject({
      user: { email: user.email, role: "admin" },
    });
    const consumed = f.db.$client.prepare("SELECT * FROM bootstrap").get();
    expect({
      hash: consumed?.token_hash,
      expires: consumed?.expires_at,
      done: Number(consumed?.completed_at) > 0,
    }).toStrictEqual({ hash: null, expires: null, done: true });
    expect({
      input: f.auth.options.user?.additionalFields?.role?.input,
    }).toStrictEqual({ input: false });
  });

  it("并发最多一个管理员，另一请求409且只一份credential", async () => {
    const f = await createFixture();

    const result = await Promise.all([
      f.post("/setup/complete", { ...account(), token: f.token }),
      f.post("/setup/complete", { ...account(), token: f.token }),
    ]);

    expect(
      result.map((value) => value.status).toSorted((a, b) => a - b)
    ).toStrictEqual([201, 409]);

    const users = f.db.$client
      .prepare("SELECT role FROM user")
      .all()
      .map((row) => ({ role: row.role }));

    expect({
      users,
      accounts: f.db.$client.prepare("SELECT count(*) AS n FROM account").get()
        ?.n,
    }).toStrictEqual({ users: [{ role: "admin" }], accounts: 1 });
  });

  it("credential插入失败回滚user和consume，原Token仍可成功重试", async () => {
    const f = await createFixture();
    f.db.$client.exec(
      "CREATE TRIGGER fail_account BEFORE INSERT ON account BEGIN SELECT RAISE(ABORT,'intentional test failure'); END"
    );

    const failed = await f.post("/setup/complete", {
      ...account(),
      token: f.token,
    });

    expect({
      status: failed.status,
      users: f.db.$client.prepare("SELECT count(*) AS n FROM user").get()?.n,
      token: validateSetupToken(f.db, f.token),
    }).toStrictEqual({ status: 500, users: 0, token: "valid" });
    f.db.$client.exec("DROP TRIGGER fail_account");

    const success = await f.post("/setup/complete", {
      ...account(),
      token: f.token,
    });

    expect(success.status).toBe(201);
  });

  it("重启可轮换旧Token失效；完成后删除全部用户仍永久关闭", async () => {
    const f = await createFixture();
    const next = rotateSetupToken(f.db);

    if (next === null) {
      throw new Error("Unexpected closed state");
    }

    expect(validateSetupToken(f.db, f.token)).toBe("invalid");

    const created = await f.post("/setup/complete", {
      ...account(),
      token: next.token,
    });

    expect(created.status).toBe(201);
    f.db.$client.exec("DELETE FROM user");
    f.db.$client.close();
    const reopened = createDb(f.url);

    try {
      expect(rotateSetupToken(reopened)).toBeNull();
      expect(validateSetupToken(reopened, next.token)).toBe("closed");
    } finally {
      reopened.$client.close();
    }
  });

  it("CLI已有账号保持member且关闭bootstrap，删除账号也不重新开", async () => {
    const f = await createFixture();
    const user = account();
    await provisionAccount(f.db, user);

    const sessionResponse = await f.post("/auth/sign-in/email", {
      ...user,
      role: "admin",
    });

    await expect(sessionResponse.json()).resolves.toMatchObject({
      user: { role: "member" },
    });
    f.db.$client.exec("DELETE FROM user");
    expect(rotateSetupToken(f.db)).toBeNull();
  });

  it("链接文件0600且fragment，公开API不吐明文，完成后删除", async () => {
    const f = await createFixture();
    publishSetupLink(f.db, f.url, origin);
    const url = new URL(readFileSync(`${f.url}.setup-url`, "utf-8").trim());
    expect({
      path: url.pathname,
      query: url.search,
      fragment: url.hash.startsWith("#token="),
      mode: statSync(`${f.url}.setup-url`).mode % 512,
    }).toStrictEqual({ path: "/setup", query: "", fragment: true, mode: 384 });
    const setupToken = new URLSearchParams(url.hash.slice(1)).get("token");

    if (setupToken === null) {
      throw new Error("Missing private token");
    }

    const api = createApi({
      db: f.db,
      auth: f.auth,
      origin,
      setupCompleted: () => {
        removeSetupLink(f.url);
      },
    });

    const result = await api.request("/setup/complete", {
      method: "POST",
      headers,
      body: JSON.stringify({ ...account(), token: setupToken }),
    });

    expect({
      status: result.status,
      file: existsSync(`${f.url}.setup-url`),
    }).toStrictEqual({ status: 201, file: false });
  });

  it("提交后链接清理失败不能将已创建误报500", async () => {
    const f = await createFixture();

    const api = createApi({
      db: f.db,
      auth: f.auth,
      origin,
      setupCompleted: () => {
        throw new Error("intentional cleanup failure");
      },
    });

    const result = await api.request("/setup/complete", {
      method: "POST",
      headers,
      body: JSON.stringify({ ...account(), token: f.token }),
    });

    expect(result.status).toBe(201);
    expect(validateSetupToken(f.db, f.token)).toBe("closed");
  });

  it("Origin缺失/越界拒绝，路径编码/额外段拒绝，公开signup仍关闭", async () => {
    const f = await createFixture();

    const missing = await f.api.request("/setup/complete", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: "{}",
    });

    const external = await f.api.request("/setup/validate", {
      method: "POST",
      headers: { ...headers, Origin: "http://invalid.test" },
      body: "{}",
    });

    const extra = await f.post("/setup/complete/extra", { token: f.token });
    const encoded = await f.post("/setup/%63omplete", { token: f.token });
    const signup = await f.post("/auth/sign-up/email", account());
    expect([
      missing.status,
      external.status,
      extra.status,
      encoded.status,
      signup.status,
    ]).toStrictEqual([403, 403, 404, 404, 403]);
  });

  it("错误Token尝试限频而不消耗正确Token", async () => {
    const f = await createFixture();

    const results = await Promise.all(
      Array.from(
        { length: 31 },
        async () => await f.post("/setup/validate", { token: "invalid" })
      )
    );

    expect(
      results.filter((value) => value.status === 429).length
    ).toBeGreaterThan(0);
    expect(validateSetupToken(f.db, f.token)).toBe("valid");
  });
});
