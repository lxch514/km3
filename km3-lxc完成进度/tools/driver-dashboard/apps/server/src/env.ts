import path from "node:path";

import { createEnv } from "@t3-oss/env-core";
import { z } from "zod";

import { bindingPolicySchema } from "#src/env-policy.ts";

const moduleDir = import.meta.dirname;

const appDir =
  path.basename(moduleDir) === "src" || path.basename(moduleDir) === "dist"
    ? path.dirname(moduleDir)
    : moduleDir;

export const env = createEnv({
  emptyStringAsUndefined: true,
  runtimeEnv: process.env,
  server: {
    BETTER_AUTH_SECRET: z.string().min(32),
    BETTER_AUTH_URL: z.url().default("http://127.0.0.1:4630"),
    DATABASE_URL: z
      .string()
      .min(1)
      .default("./data/km3-driver-dashboard.sqlite"),
    // Self-registration stays closed unless this is at least 16 characters long.
    KM3_REGISTRATION_CODE: z.string().optional(),
    PORT: z.coerce.number().int().min(1024).max(65_535).default(4631),
    DEPLOYMENT_MODE: bindingPolicySchema.shape.DEPLOYMENT_MODE,
    HOST: bindingPolicySchema.shape.HOST,
    NODE_ENV: z
      .enum(["development", "test", "production"])
      .default("development"),
  },
  onValidationError: () => {
    throw new Error("看板环境配置无效，请检查变量名与格式（不输出秘密）");
  },
});

if (!bindingPolicySchema.safeParse(env).success) {
  throw new Error(
    "看板监听配置无效：原生模式仅允许loopback；0.0.0.0须显式DEPLOYMENT_MODE=container"
  );
}

export const databasePath = path.resolve(appDir, env.DATABASE_URL);
