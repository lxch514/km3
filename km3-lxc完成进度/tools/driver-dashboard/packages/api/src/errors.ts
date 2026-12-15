import type { z } from "@hono/zod-openapi";
import type { Context } from "hono";
import { HTTPException } from "hono/http-exception";

import { errorResponseSchema } from "#src/hardware.ts";

export const errorSchema = errorResponseSchema;

export const errorBody = (code: string, message: string) => ({
  error: { code, message },
});

export const jsonContent = <T extends z.ZodType>(schema: T) => ({
  "application/json": { schema },
});

export const failures = {
  400: { description: "请求不合法", content: jsonContent(errorSchema) },
  401: { description: "需要登录", content: jsonContent(errorSchema) },
  403: { description: "来源不受信任", content: jsonContent(errorSchema) },
  404: { description: "记录不存在", content: jsonContent(errorSchema) },
  500: { description: "内部错误", content: jsonContent(errorSchema) },
};

interface AuthenticationFailure {
  status: 400 | 401 | 403 | 429 | 500;
  message: string;
  code: string;
}

export const authenticationFailure = (
  status: number
): AuthenticationFailure => {
  switch (status) {
    case 400: {
      return { status: 400, message: "认证请求格式无效", code: "AUTH_ERROR" };
    }

    case 401: {
      return {
        status: 401,
        message: "邮箱或密码不正确",
        code: "INVALID_CREDENTIALS",
      };
    }

    case 403: {
      return { status: 403, message: "认证请求不被允许", code: "AUTH_ERROR" };
    }

    case 429: {
      return {
        status: 429,
        message: "登录尝试过于频繁，请稍后重试",
        code: "AUTH_ERROR",
      };
    }

    default: {
      return {
        status: 500,
        message: "认证服务内部错误，请稍后重试",
        code: "AUTH_ERROR",
      };
    }
  }
};

export const handleApiError = (error: Error, c: Context) => {
  if (error instanceof HTTPException) {
    if (error.res !== undefined) {
      return error.res;
    }

    if (error.status === 400) {
      return c.json(errorBody("VALIDATION_ERROR", "请求JSON格式不合法"), 400);
    }
  }

  // No exception, body, SQL, path, password, or session token is serialized.
  return c.json(errorBody("INTERNAL_ERROR", "服务内部错误，请稍后重试"), 500);
};
