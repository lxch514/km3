import { OpenAPIHono, createRoute } from "@hono/zod-openapi";
import { HTTPException } from "hono/http-exception";

import { completeBootstrap } from "@driver-dashboard/auth/provision";
import {
  setupRequired,
  validateSetupToken,
} from "@driver-dashboard/db/bootstrap";
import type { SetupTokenStatus } from "@driver-dashboard/db/bootstrap";

import { errorBody, jsonContent, failures } from "#src/errors.ts";
import {
  setupStatusSchema,
  setupTokenInputSchema,
  setupCompleteInputSchema,
  setupValidateResponseSchema,
  setupCompleteResponseSchema,
  errorResponseSchema,
} from "#src/hardware.ts";
import type { Services } from "#src/services.ts";

const setupError = (status: Exclude<SetupTokenStatus, "valid">) => {
  switch (status) {
    case "closed": {
      return {
        status: 409 as const,
        body: errorBody("SETUP_CLOSED", "首次初始化入口已关闭，请正常登录"),
      };
    }

    case "expired": {
      return {
        status: 410 as const,
        body: errorBody(
          "SETUP_TOKEN_EXPIRED",
          "初始化链接已过期，请在本机重启服务后使用新链接"
        ),
      };
    }

    case "invalid": {
      return {
        status: 403 as const,
        body: errorBody(
          "SETUP_TOKEN_INVALID",
          "初始化Token无效，请使用本机专用链接"
        ),
      };
    }

    default: {
      throw new Error("Unhandled setup token status");
    }
  }
};

const errors = {
  ...failures,
  409: { description: "入口已关闭", content: jsonContent(errorResponseSchema) },
  410: { description: "已过期", content: jsonContent(errorResponseSchema) },
  429: {
    description: "尝试过于频繁",
    content: jsonContent(errorResponseSchema),
  },
};

const statusRoute = createRoute({
  method: "get",
  path: "/status",
  responses: {
    200: {
      description: "是否需要初始化",
      content: jsonContent(setupStatusSchema),
    },
    ...errors,
  },
});

const validateRoute = createRoute({
  method: "post",
  path: "/validate",
  request: {
    body: { required: true, content: jsonContent(setupTokenInputSchema) },
  },
  responses: {
    200: {
      description: "Token有效，不消费",
      content: jsonContent(setupValidateResponseSchema),
    },
    ...errors,
  },
});

const completeRoute = createRoute({
  method: "post",
  path: "/complete",
  request: {
    body: { required: true, content: jsonContent(setupCompleteInputSchema) },
  },
  responses: {
    201: {
      description: "首位管理员创建完成",
      content: jsonContent(setupCompleteResponseSchema),
    },
    ...errors,
  },
});

export const setupRoutes = (services: Services) => {
  let attempts = 0;
  let windowEnd = Date.now() + 60_000;

  const routes = new OpenAPIHono({
    defaultHook: (result, c) => {
      if (!result.success) {
        throw new HTTPException(400, {
          res: c.json(
            {
              error: {
                code: "VALIDATION_ERROR",
                message: "请检查账号、密码与必填字段",
                fields: result.error.issues.map((issue) => ({
                  path: issue.path.join("."),
                  message: issue.message,
                })),
              },
            },
            400
          ),
        });
      }
    },
  });

  routes.use(async (c, next) => {
    const path = new URL(c.req.url).pathname;

    const canonical = [
      "/setup/status",
      "/api/setup/status",
      "/setup/validate",
      "/api/setup/validate",
      "/setup/complete",
      "/api/setup/complete",
    ].includes(path);

    if (!canonical) {
      throw new HTTPException(404, {
        res: c.json(errorBody("NOT_FOUND", "接口不存在"), 404),
      });
    }

    if (c.req.method === "POST") {
      if (Date.now() >= windowEnd) {
        attempts = 0;
        windowEnd = Date.now() + 60_000;
      }

      attempts += 1;

      if (attempts > 30) {
        throw new HTTPException(429, {
          res: c.json(
            errorBody("SETUP_RATE_LIMITED", "初始化尝试过于频繁，请稍后重试"),
            429
          ),
        });
      }
    }

    await next();
  });

  return routes
    .openapi(statusRoute, (c) =>
      c.json({ required: setupRequired(services.db) }, 200)
    )
    .openapi(validateRoute, (c) => {
      const status = validateSetupToken(services.db, c.req.valid("json").token);

      if (status === "valid") {
        return c.json({ valid: true as const }, 200);
      }

      const failure = setupError(status);

      return c.json(failure.body, failure.status);
    })
    .openapi(completeRoute, async (c) => {
      const { token, ...input } = c.req.valid("json");
      const result = await completeBootstrap(services.db, token, input);

      if (result === "created") {
        try {
          services.setupCompleted?.();
        } catch {
          console.warn(
            "管理员已创建；本机初始化链接文件清理失败，请手动清理失效文件"
          );
        }

        return c.json({ created: true as const, role: "admin" as const }, 201);
      }

      const failure = setupError(result);

      return c.json(failure.body, failure.status);
    });
};
