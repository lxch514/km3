import { randomBytes, randomUUID } from "node:crypto";

import { Hono } from "hono";
import { describe, expect, it } from "vite-plus/test";

import { createAuth } from "@driver-dashboard/auth";
import { provisionAccount } from "@driver-dashboard/auth/provision";
import { seedHardware } from "@driver-dashboard/db/seed";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { createApi } from "#src/index.ts";

import {
  api,
  auth,
  db,
  login,
  origin,
  request,
  secret,
} from "../support/api.ts";

const jsonHeaders = { Origin: origin, "Content-Type": "application/json" };

describe("研发看板真实认证与来源边界", () => {
  it("匿名health仅独立应用身份与服务健康", async () => {
    const response = await request("/health");
    expect(response.status).toBe(200);
    await expect(response.json()).resolves.toStrictEqual({
      identity: "km3-driver-dashboard",
      status: "ok",
    });
  });

  it.each(["/hardware", "/hardware/does-not-exist", "/activity"])(
    "匿名不能读 %s",
    async (path) => {
      const response = await request(path);
      expect(response.status).toBe(401);
      await expect(response.json()).resolves.toMatchObject({
        error: { code: "UNAUTHORIZED" },
      });
    }
  );

  it.each([
    "",
    "km3-driver-dashboard.session_token=forged",
    "better-auth.session_token=forged",
  ])("匿名/伪造Cookie不能写 %#", async (cookie) => {
    const response = await request("/hardware/usb-hub", {
      method: "PATCH",
      headers: { ...jsonHeaders, Cookie: cookie },
      body: JSON.stringify({ version: 1, userId: "admin" }),
    });

    expect(response.status).toBe(401);
  });

  it.each([
    "/auth/sign-up/email",
    "/auth/sign-up",
    "/auth/sign-up/phone",
    "/auth/admin/create-user",
    "/auth/update-user",
    "/auth/set-password",
  ])("禁公开创建/改账号 %s", async (path) => {
    const response = await request(path, {
      method: "POST",
      headers: jsonHeaders,
      body: "{}",
    });

    expect(response.status).toBe(403);
    await expect(response.json()).resolves.toMatchObject({
      error: { code: "AUTH_ENDPOINT_DISABLED" },
    });
  });

  it.each([
    ["POST", "/auth/change-password/auth/sign-out"],
    ["GET", "/auth/list-sessions/auth/get-session"],
    ["POST", "/auth/sign-up/email/auth/sign-in/email"],
    ["POST", "/auth/sign-out/"],
    ["GET", "/auth/get-session/"],
    ["POST", "/auth/%73ign-out"],
    ["POST", "/auth/sign-in%2femail"],
    ["POST", "/auth/sign-out/extra"],
    ["PATCH", "/auth/sign-out"],
  ])("完整认证白名单拒绝额外/编码/变体 %s %s", async (method, path) => {
    const mounted = new Hono().route("/api", api);
    const options: RequestInit = { method, headers: jsonHeaders };

    if (method !== "GET") {
      options.body = "{}";
    }

    const [direct, server] = await Promise.all([
      request(path, options),
      mounted.request(`/api${path}`, options),
    ]);

    expect([direct.status, server.status]).toStrictEqual([403, 403]);
    await expect(direct.json()).resolves.toMatchObject({
      error: { code: "AUTH_ENDPOINT_DISABLED" },
    });
    await expect(server.json()).resolves.toMatchObject({
      error: { code: "AUTH_ENDPOINT_DISABLED" },
    });
  });

  it("BetterAuth自身disableSignUp也拒绝内部误用", async () => {
    await expect(
      auth.api.signUpEmail({
        body: {
          email: `${randomUUID()}@example.test`,
          name: "不能注册",
          password: randomBytes(20).toString("hex"),
        },
      })
    ).rejects.toMatchObject({ status: "BAD_REQUEST" });
  });

  it.each(["", "short", " ".repeat(12), "x".repeat(129)])(
    "CLI账号密码不得为空白、过短、超长 %#",
    async (password) => {
      await expect(
        provisionAccount(db, {
          email: `${randomUUID()}@example.test`,
          name: "校验",
          password,
        })
      ).rejects.toThrow("密码须为12至128字符，不得为空白");
    }
  );

  it("受控账号重复创建不覆盖密码，错误登录返回401", async () => {
    const current = await login();
    await expect(
      provisionAccount(db, {
        email: current.email,
        name: "覆盖",
        password: randomBytes(20).toString("hex"),
      })
    ).rejects.toThrow("账号已存在");

    const response = await request("/auth/sign-in/email", {
      method: "POST",
      headers: jsonHeaders,
      body: JSON.stringify({
        email: current.email,
        password: "not-the-real-password",
      }),
    });

    expect(response.status).toBe(401);
    await expect(response.json()).resolves.toMatchObject({
      error: { code: "INVALID_CREDENTIALS" },
    });
  });

  it.each([
    undefined,
    "null",
    "http://attacker.invalid",
    `${origin}.attacker.invalid`,
  ])("缺省/不可信Origin所有写与登录拒绝 %s", async (host) => {
    const current = await login();

    const headers = new Headers({
      Cookie: current.cookie,
      "Content-Type": "application/json",
    });

    if (host !== undefined) {
      headers.set("Origin", host);
    }

    const responses = await Promise.all(
      ["/hardware/usb-hub", "/auth/sign-in/email", "/auth/sign-out"].map(
        async (path) =>
          await request(path, {
            method: path.includes("hardware") ? "PATCH" : "POST",
            headers,
            body: "{}",
          })
      )
    );

    expect(responses.map((response) => response.status)).toStrictEqual([
      403, 403, 403,
    ]);

    const errors = await Promise.all(
      responses.map(async (response) => await response.json())
    );

    expect(errors).toStrictEqual(
      Array.from({ length: 3 }, () => ({
        error: {
          code: "ORIGIN_FORBIDDEN",
          message: "请求来源不受信任，请从本应用页面操作",
        },
      }))
    );
  });

  it("真实登录Cookie独立HttpOnly/Strict且无Domain，覆盖外部XFF/自建IP头", async () => {
    const current = await login();

    const response = await request("/auth/sign-in/email", {
      method: "POST",
      headers: {
        ...jsonHeaders,
        "X-Forwarded-For": "203.0.113.1",
        "x-km3-auth-client": "203.0.113.2",
      },
      body: JSON.stringify({
        email: current.email,
        password: current.password,
      }),
    });

    expect(response.status).toBe(200);
    const cookies = response.headers.getSetCookie();
    expect(
      cookies.some(
        (cookie) =>
          cookie.includes("km3-driver-dashboard.session_token=") &&
          cookie.includes("HttpOnly") &&
          cookie.toLowerCase().includes("samesite=strict")
      )
    ).toBeTruthy();
    expect(
      cookies.every((cookie) => !cookie.toLowerCase().includes("domain="))
    ).toBeTruthy();

    const ip = db.$client
      .prepare(
        "SELECT ip_address FROM session WHERE user_id=? ORDER BY created_at DESC LIMIT 1"
      )
      .get(current.user.id);

    expect(ip?.ip_address).toBe("127.0.0.1");
  });

  it("真实会话读取与退出立即失效，无缓存Cookie绕过", async () => {
    const current = await login();

    const session = await request("/auth/get-session", {
      headers: current.headers,
    });

    await expect(session.json()).resolves.toMatchObject({
      user: { id: current.user.id, email: current.email },
    });

    const response = await request("/auth/sign-out", {
      method: "POST",
      headers: current.headers,
      body: "{}",
    });

    expect(response.status).toBe(200);
    const after = await request("/hardware", { headers: current.headers });
    expect(after.status).toBe(401);
  });

  it("生产HTTPS强制，Secure独立Strict Cookie，注册仍403", async () => {
    const fixture = await createTestDatabase();

    try {
      seedHardware(fixture.db);
      expect(() =>
        createAuth({
          db: fixture.db,
          baseURL: origin,
          secret,
          production: true,
        })
      ).toThrow("HTTPS");
      const https = "https://dashboard.example.test";

      const user = {
        email: `${randomUUID()}@example.test`,
        name: "生产隔离测试",
        password: randomBytes(20).toString("hex"),
      };

      await provisionAccount(fixture.db, user);

      const production = createApi({
        db: fixture.db,
        auth: createAuth({
          db: fixture.db,
          baseURL: https,
          secret,
          production: true,
        }),
        origin: https,
      });

      const response = await production.request("/auth/sign-in/email", {
        method: "POST",
        headers: { Origin: https, "Content-Type": "application/json" },
        body: JSON.stringify(user),
      });

      expect(response.status).toBe(200);
      expect(
        response.headers
          .getSetCookie()
          .some(
            (cookie) =>
              cookie.includes("__Secure-km3-driver-dashboard.session_token=") &&
              cookie.includes("Secure") &&
              cookie.toLowerCase().includes("samesite=strict")
          )
      ).toBeTruthy();

      const signup = await production.request("/auth/sign-up/email", {
        method: "POST",
        headers: { Origin: https, "Content-Type": "application/json" },
        body: "{}",
      });

      expect(signup.status).toBe(403);
    } finally {
      await fixture.remove();
    }
  });

  it.each(["/todos", "/openapi.json", "/files/CLAUDE.md", "/../../CLAUDE.md"])(
    "不开放示例或任意仓库文件 %s",
    async (path) => {
      const response = await request(path);
      expect(response.status).toBe(404);
    }
  );
});
