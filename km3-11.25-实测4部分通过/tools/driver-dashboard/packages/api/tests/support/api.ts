import { randomBytes, randomUUID } from "node:crypto";

import { afterAll } from "vite-plus/test";

import { createAuth } from "@driver-dashboard/auth";
import { provisionAccount } from "@driver-dashboard/auth/provision";
import { seedHardware } from "@driver-dashboard/db/seed";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { hardwareListSchema, hardwareDetailSchema } from "#src/hardware.ts";
import type { HardwareRecord, HardwarePatch } from "#src/hardware.ts";
import { createApi } from "#src/index.ts";

export const origin = "http://127.0.0.1:4630";
export const secret = randomBytes(40).toString("base64url");
const fixture = await createTestDatabase();
export const { db } = fixture;

seedHardware(db);

afterAll(fixture.remove);

export const auth = createAuth({ baseURL: origin, db, secret });
export const api = createApi({ auth, db, origin });

/** A separate API instance so each registration test owns its rate-limit window. */
export const apiWithRegistration = (registrationCode?: string) =>
  createApi({ auth, db, origin, registrationCode });

export const request = async (path: string, options: RequestInit = {}) =>
  await api.request(path, options);

export const login = async (name = "受控测试账号") => {
  const email = `${randomUUID()}@example.test`;
  const password = randomBytes(24).toString("base64url");
  const user = await provisionAccount(db, { email, name, password });

  const response = await request("/auth/sign-in/email", {
    method: "POST",
    headers: { Origin: origin, "Content-Type": "application/json" },
    body: JSON.stringify({ email, password }),
  });

  if (response.status !== 200) {
    throw new Error(`Real BetterAuth test sign-in failed: ${response.status}`);
  }

  const cookie = response.headers
    .getSetCookie()
    .map((header) => header.split(";")[0])
    .join("; ");

  if (!cookie.includes("km3-driver-dashboard.session_token=")) {
    throw new Error("Missing isolated session cookie");
  }

  return {
    user,
    cookie,
    email,
    password,
    headers: {
      Cookie: cookie,
      Origin: origin,
      "Content-Type": "application/json",
    },
  };
};

export const readList = async (headers: RequestInit["headers"]) => {
  const response = await request("/hardware", { headers });

  return hardwareListSchema.parse(await response.json());
};

export const readDetail = async (
  id: string,
  headers: RequestInit["headers"]
) => {
  const response = await request(`/hardware/${id}`, { headers });

  return hardwareDetailSchema.parse(await response.json());
};

export const itemAt = async (
  index: number,
  headers: RequestInit["headers"]
) => {
  const list = await readList(headers);
  const item = list.items[index];

  if (item === undefined) {
    throw new Error("Missing real seeded hardware");
  }

  return item;
};

export const patchBody = (item: HardwareRecord): HardwarePatch => ({
  version: item.version,
  implementation: item.implementation,
  singleTest: item.singleTest,
  multiTest: item.multiTest,
  blocker: item.blocker,
  nextAction: item.nextAction,
  owner: item.owner,
  reason: "资料审阅更新",
  evidenceNote: "",
});

export const sendPatch = async (
  id: string,
  body: Record<string, string | number | undefined>,
  headers: RequestInit["headers"]
) =>
  await request(`/hardware/${id}`, {
    method: "PATCH",
    headers,
    body: JSON.stringify(body),
  });
