import { randomBytes, randomUUID } from "node:crypto";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";

import { Hono } from "hono";
import { afterAll, describe, expect, it } from "vite-plus/test";

import { createAuth } from "@driver-dashboard/auth";
import { provisionAccount } from "@driver-dashboard/auth/provision";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { createOverviewRoutes } from "#src/overview.ts";

const origin = "http://127.0.0.1:4630";

const fixture = await createTestDatabase();

const auth = createAuth({
  baseURL: origin,
  db: fixture.db,
  secret: randomBytes(40).toString("base64url"),
});

// Real files in a temp directory: the gate's contract is about what it does with paths on disk.
const root = await mkdtemp(path.join(tmpdir(), "km3-overview-"));

await writeFile(
  path.join(root, "index.html"),
  "<!doctype html><title>km3 架构图</title>"
);

await writeFile(
  path.join(root, "km3-overview.html"),
  "<!doctype html><title>系统总体架构</title>"
);

const app = new Hono()
  .all("/api/auth/*", async (c) => await auth.handler(c.req.raw))
  .route(
    "/",
    createOverviewRoutes({
      root,
      hasSession: async (headers) =>
        (await auth.api.getSession({ headers })) !== null,
    })
  );

const email = `${randomUUID()}@example.test`;
const password = randomBytes(24).toString("base64url");

await provisionAccount(fixture.db, { email, name: "门禁测试", password });

const signIn = await app.request("/api/auth/sign-in/email", {
  method: "POST",
  headers: { "Content-Type": "application/json", Origin: origin },
  body: JSON.stringify({ email, password }),
});

if (signIn.status !== 200) {
  throw new Error(`真实 BetterAuth 登录失败：${signIn.status}`);
}

// A real session cookie: no fake stands in for the session lookup the gate performs.
const signedIn = {
  Cookie: signIn.headers
    .getSetCookie()
    .map((header) => header.split(";")[0])
    .join("; "),
};

describe("架构图登录门禁 /overview/*", () => {
  afterAll(async () => {
    await fixture.remove();
    await rm(root, { force: true, recursive: true });
  });

  it("匿名请求文件时跳转登录页并带回跳路径", async () => {
    const response = await app.request("/overview/km3-overview.html");

    expect(response.status).toBe(302);
    expect(response.headers.get("location")).toBe(
      `/login?redirect=${encodeURIComponent("/overview/km3-overview.html")}`
    );
  });

  it("匿名请求目录索引时同样跳转登录页", async () => {
    const response = await app.request("/overview/");

    expect(response.status).toBe(302);
    expect(response.headers.get("location")).toBe(
      `/login?redirect=${encodeURIComponent("/overview/")}`
    );
  });

  it("匿名请求不存在的文件时不会泄露它是否存在", async () => {
    const missing = await app.request("/overview/not-there.html");

    expect(missing.status).toBe(302);
    expect(missing.headers.get("location")).toBe(
      `/login?redirect=${encodeURIComponent("/overview/not-there.html")}`
    );
  });

  it("缺尾斜杠先补斜杠", async () => {
    const response = await app.request("/overview");

    expect(response.status).toBe(302);
    expect(response.headers.get("location")).toBe("/overview/");
  });

  it("已登录能读到文件，且带 noindex 与 no-cache", async () => {
    const response = await app.request("/overview/km3-overview.html", {
      headers: signedIn,
    });

    expect(response.status).toBe(200);
    expect(response.headers.get("content-type")).toContain("text/html");
    expect(response.headers.get("x-robots-tag")).toBe("noindex, nofollow");
    expect(response.headers.get("cache-control")).toBe("no-cache");
    await expect(response.text()).resolves.toContain("系统总体架构");
  });

  it("已登录能读到目录索引", async () => {
    const response = await app.request("/overview/", { headers: signedIn });

    expect(response.status).toBe(200);
    await expect(response.text()).resolves.toContain("km3 架构图");
  });

  it.each([
    "/overview/..%2f..%2fetc%2fpasswd",
    "/overview/%2e%2e%2f%2e%2e%2fetc%2fpasswd",
    "/overview//etc/passwd",
  ])("目录穿越或越界路径一律 404：%s", async (requestPath) => {
    const anonymous = await app.request(requestPath);

    expect(anonymous.status).toBe(404);

    const authenticated = await app.request(requestPath, { headers: signedIn });

    expect(authenticated.status).toBe(404);
  });

  it("已登录访问不存在的文件为 404，不回落到公开 SPA", async () => {
    const response = await app.request("/overview/not-there.html", {
      headers: signedIn,
    });

    expect(response.status).toBe(404);
  });
});
