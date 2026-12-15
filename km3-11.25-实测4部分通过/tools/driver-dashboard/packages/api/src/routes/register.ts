import { OpenAPIHono, createRoute } from "@hono/zod-openapi";
import { HTTPException } from "hono/http-exception";

import {
  provisionAccount,
  ProvisionError,
} from "@driver-dashboard/auth/provision";

import { errorBody, failures, jsonContent } from "#src/errors.ts";
import {
  errorResponseSchema,
  registerInputSchema,
  registerResponseSchema,
} from "#src/hardware.ts";
import {
  clientAddress,
  createAttemptLimiter,
  isRegistrationOpen,
  matchesRegistrationCode,
} from "#src/registration.ts";
import type { Services } from "#src/services.ts";

const ATTEMPT_LIMIT = 5;
const ATTEMPT_WINDOW_MS = 5 * 60_000;

const errors = {
  ...failures,
  409: { description: "邮箱已注册", content: jsonContent(errorResponseSchema) },
  429: {
    description: "尝试过于频繁",
    content: jsonContent(errorResponseSchema),
  },
};

const register = createRoute({
  method: "post",
  path: "/register",
  request: {
    body: { required: true, content: jsonContent(registerInputSchema) },
  },
  responses: {
    201: {
      description: "成员账号已创建",
      content: jsonContent(registerResponseSchema),
    },
    ...errors,
  },
});

export const registerRoutes = (services: Services) => {
  // Five attempts per five minutes per client, so a wrong invitation code cannot be brute-forced.
  const limiter = createAttemptLimiter(ATTEMPT_LIMIT, ATTEMPT_WINDOW_MS);

  return new OpenAPIHono({
    defaultHook: (result, c) => {
      if (!result.success) {
        throw new HTTPException(400, {
          res: c.json(
            errorBody("VALIDATION_ERROR", "请检查邀请码、邮箱、姓名与密码"),
            400
          ),
        });
      }
    },
  }).openapi(register, async (c) => {
    const configured = services.registrationCode;

    if (!isRegistrationOpen(configured)) {
      return c.json(
        errorBody(
          "REGISTRATION_CLOSED",
          "自助注册未开启，请联系管理员开通账户"
        ),
        403
      );
    }

    if (!limiter.take(clientAddress(c.req.raw.headers))) {
      return c.json(
        errorBody(
          "REGISTRATION_RATE_LIMITED",
          "注册尝试过于频繁，请五分钟后再试"
        ),
        429
      );
    }

    const input = c.req.valid("json");

    if (!matchesRegistrationCode(input.code, configured)) {
      return c.json(
        errorBody("REGISTRATION_CODE_INVALID", "邀请码不正确，请向管理员确认"),
        403
      );
    }

    try {
      await provisionAccount(services.db, {
        email: input.email,
        name: input.name,
        password: input.password,
      });
    } catch (error) {
      if (!(error instanceof ProvisionError)) {
        throw error;
      }

      if (error.code === "ACCOUNT_EXISTS") {
        return c.json(
          errorBody("ACCOUNT_EXISTS", "该邮箱已注册，请直接登录"),
          409
        );
      }

      return c.json(errorBody("VALIDATION_ERROR", error.message), 400);
    }

    return c.json({ created: true as const, role: "member" as const }, 201);
  });
};
