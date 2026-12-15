import assert from "node:assert/strict";
import { randomBytes } from "node:crypto";

import type { BrowserContext } from "@playwright/test";

import { getDetail } from "./browser.ts";
import { patchBody, errorResponse } from "./contracts.ts";
import type { AcceptanceStack } from "./stack.ts";

export const anonymousSecurity = async (
  context: BrowserContext,
  stack: AcceptanceStack
): Promise<void> => {
  const health = await context.request.get(`${stack.origin}/api/health`);
  assert.equal(health.status(), 200);
  assert.deepEqual(await health.json(), {
    identity: "km3-driver-dashboard",
    status: "ok",
  });

  await Promise.all(
    ["/api/hardware", "/api/hardware/pmmp4010b-body-lift-front-left"].map(
      async (endpoint) => {
        const response = await context.request.get(stack.origin + endpoint);
        assert.equal(response.status(), 401, "匿名不能读取台账/详情");
        assert.ok(
          (response.headers()["content-type"] ?? "").includes(
            "application/json"
          )
        );
      }
    )
  );

  const write = await context.request.patch(
    `${stack.origin}/api/hardware/pmmp4010b-body-lift-front-left`,
    {
      headers: { Origin: stack.origin },
      data: { version: 1 },
    }
  );

  assert.equal(write.status(), 401, "匿名不能修改台账");
  const [account] = stack.accounts;
  assert.ok(account);

  const signup = await context.request.post(
    `${stack.origin}/api/auth/sign-up/email`,
    {
      headers: { Origin: stack.origin },
      data: {
        email: `blocked-${randomBytes(12).toString("hex")}@example.test`,
        name: "禁止公开注册",
        password: account.password,
      },
    }
  );

  assert.ok(
    [403, 404].includes(signup.status()),
    "公开注册必须关闭，而非靠输入错误拒绝"
  );

  const badOrigin = await context.request.post(
    `${stack.origin}/api/auth/sign-in/email`,
    {
      headers: { Origin: "https://untrusted.example.invalid" },
      data: { email: account.email, password: account.password },
    }
  );

  assert.equal(badOrigin.status(), 403, "跨源登录必须被拒绝");

  const missingOrigin = await context.request.post(
    `${stack.origin}/api/auth/sign-in/email`,
    {
      data: { email: account.email, password: account.password },
    }
  );

  assert.equal(missingOrigin.status(), 403, "缺少Origin的登录必须被拒绝");

  const session = await context.request.get(
    `${stack.origin}/api/auth/get-session`
  );

  assert.equal(
    await session.json(),
    null,
    "所有拒绝后匿名上下文不得意外获得会话"
  );
};

export const authenticatedOrigin = async (
  context: BrowserContext,
  stack: AcceptanceStack
): Promise<void> => {
  const before = await getDetail(context, stack.origin, "l7p-climb-driver");

  const origins: Record<string, string>[] = [
    { Origin: "https://untrusted.example.invalid" },
    {},
  ];

  await Promise.all(
    origins.map(async (headers) => {
      const response = await context.request.patch(
        `${stack.origin}/api/hardware/${before.item.id}`,
        {
          headers,
          data: patchBody(before.item, { owner: "不可写入的跨源请求" }),
        }
      );

      assert.equal(response.status(), 403, "跨源/缺Origin写入必须拒绝");
    })
  );

  const disabled = await Promise.all([
    context.request.post(
      `${stack.origin}/api/auth/change-password/auth/sign-out`,
      { headers: { Origin: stack.origin }, data: {} }
    ),
    context.request.get(
      `${stack.origin}/api/auth/list-sessions/auth/get-session`
    ),
  ]);

  await Promise.all(
    disabled.map(async (response) => {
      assert.equal(
        response.status(),
        403,
        "非精确auth白名单路径必须在路由边界拒绝"
      );
      const body = errorResponse.parse(await response.json());
      assert.equal(body.error.code, "AUTH_ENDPOINT_DISABLED");
    })
  );
  const after = await getDetail(context, stack.origin, before.item.id);
  assert.deepEqual(after, before, "Origin拒绝不应修改数据或审计");
};
