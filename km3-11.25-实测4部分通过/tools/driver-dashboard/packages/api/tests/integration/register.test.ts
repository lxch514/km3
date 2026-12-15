import { randomBytes, randomUUID } from "node:crypto";

import { describe, expect, it } from "vite-plus/test";
import type { z } from "zod";

import {
  errorResponseSchema,
  registerResponseSchema,
} from "@driver-dashboard/api/hardware";

import { apiWithRegistration, origin } from "../support/api.ts";

const CODE = "integration-invitation-code-42";

type RegistrationApi = ReturnType<typeof apiWithRegistration>;

type ErrorBody = z.infer<typeof errorResponseSchema>;

const account = () => ({
  email: `${randomUUID()}@example.test`,
  name: "邀请注册测试",
  password: randomBytes(20).toString("base64url"),
});

const register = async (
  api: RegistrationApi,
  body: Record<string, string>,
  headers: Record<string, string> = {}
) =>
  await api.request("/auth/register", {
    method: "POST",
    headers: {
      Origin: origin,
      "Content-Type": "application/json",
      ...headers,
    },
    body: JSON.stringify(body),
  });

const readError = async (response: Response) =>
  errorResponseSchema.parse(await response.json());

const readCreated = async (response: Response) =>
  registerResponseSchema.parse(await response.json());

const signIn = async (api: RegistrationApi, email: string, password: string) =>
  await api.request("/auth/sign-in/email", {
    method: "POST",
    headers: { Origin: origin, "Content-Type": "application/json" },
    body: JSON.stringify({ email, password }),
  });

const expectErrorCode = async (response: Response, code: string) => {
  const body: ErrorBody = await readError(response);

  expect(body.error.code).toBe(code);
};

describe("邀请码自助注册", () => {
  it("正确邀请码创建成员账号，随后可以真实登录", async () => {
    const api = apiWithRegistration(CODE);

    const input = account();

    const response = await register(api, { ...input, code: CODE });

    const created = await readCreated(response);

    expect(response.status).toBe(201);
    expect(created).toStrictEqual({ created: true, role: "member" });

    const signedIn = await signIn(api, input.email, input.password);

    expect(signedIn.status).toBe(200);
    expect(
      signedIn.headers
        .getSetCookie()
        .join(";")
        .includes("km3-driver-dashboard.session_token=")
    ).toBeTruthy();
  });

  it("邀请码错误返回403且不建号", async () => {
    const api = apiWithRegistration(CODE);

    const input = account();

    const wrong = `${CODE.slice(0, -1)}x`;

    const rejected = await register(api, { ...input, code: wrong });

    expect(rejected.status).toBe(403);
    await expectErrorCode(rejected, "REGISTRATION_CODE_INVALID");

    const retry = await register(api, { ...input, code: CODE });

    expect(retry.status).toBe(201);
  });

  it("未配置邀请码时功能关闭", async () => {
    const api = apiWithRegistration();

    const response = await register(api, { ...account(), code: CODE });

    expect(response.status).toBe(403);
    await expectErrorCode(response, "REGISTRATION_CLOSED");
  });

  it("邀请码过短（<16）视为关闭", async () => {
    const api = apiWithRegistration("short-code");

    const response = await register(api, { ...account(), code: "short-code" });

    expect(response.status).toBe(403);
    await expectErrorCode(response, "REGISTRATION_CLOSED");
  });

  it("邮箱已存在返回409", async () => {
    const api = apiWithRegistration(CODE);

    const input = account();

    const created = await register(api, { ...input, code: CODE });

    expect(created.status).toBe(201);

    const duplicate = await register(api, { ...input, code: CODE });

    expect(duplicate.status).toBe(409);
    await expectErrorCode(duplicate, "ACCOUNT_EXISTS");
  });

  it("弱密码返回400且沿用账号规则文案", async () => {
    const api = apiWithRegistration(CODE);

    const response = await register(api, {
      ...account(),
      password: "short",
      code: CODE,
    });

    expect(response.status).toBe(400);

    const body: ErrorBody = await readError(response);

    expect(body.error.code).toBe("VALIDATION_ERROR");
    expect(body.error.message).toContain("12");
  });

  it("同一来源超过五次返回429", async () => {
    const api = apiWithRegistration(CODE);

    const headers = { "X-Real-IP": "203.0.113.55" };
    const body = { ...account(), code: "wrong-invitation-code-000" };

    const first = await register(api, body, headers);
    const second = await register(api, body, headers);
    const third = await register(api, body, headers);
    const fourth = await register(api, body, headers);
    const fifth = await register(api, body, headers);

    expect([
      first.status,
      second.status,
      third.status,
      fourth.status,
      fifth.status,
    ]).toStrictEqual([403, 403, 403, 403, 403]);

    const sixth = await register(api, body, headers);

    expect(sixth.status).toBe(429);
    await expectErrorCode(sixth, "REGISTRATION_RATE_LIMITED");
  });
});
