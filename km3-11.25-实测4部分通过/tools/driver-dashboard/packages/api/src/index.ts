import { OpenAPIHono } from "@hono/zod-openapi";
import { bodyLimit } from "hono/body-limit";

import {
  errorBody,
  authenticationFailure,
  handleApiError,
} from "#src/errors.ts";
import { activityRoutes } from "#src/routes/activity.ts";
import { hardwareRoutes } from "#src/routes/hardware.ts";
import { healthRoutes } from "#src/routes/health.ts";
import { registerRoutes } from "#src/routes/register.ts";
import { setupRoutes } from "#src/routes/setup.ts";
import { requireOrigin } from "#src/security.ts";
import type { Services } from "#src/services.ts";

export type { Services } from "#src/services.ts";

export const createApi = (services: Services) => {
  const api = new OpenAPIHono()
    .use(async (c, next) => {
      c.header("Cache-Control", "no-store");
      await next();
    })
    .use(requireOrigin(services.origin))
    .use(
      bodyLimit({
        maxSize: 65_536,
        onError: (c) =>
          c.json(errorBody("VALIDATION_ERROR", "请求内容过长"), 400),
      })
    )
    .route("/auth", registerRoutes(services))
    .all("/auth/*", async (c) => {
      // Hono decodes c.req.path; the raw pathname must remain exact for the allowlist.
      const path = new URL(c.req.url).pathname;

      let target: string | undefined;

      if (
        c.req.method === "GET" &&
        (path === "/auth/get-session" || path === "/api/auth/get-session")
      ) {
        target = "/api/auth/get-session";
      } else if (
        c.req.method === "POST" &&
        (path === "/auth/sign-in/email" || path === "/api/auth/sign-in/email")
      ) {
        target = "/api/auth/sign-in/email";
      } else if (
        c.req.method === "POST" &&
        (path === "/auth/sign-out" || path === "/api/auth/sign-out")
      ) {
        target = "/api/auth/sign-out";
      }

      if (target === undefined) {
        return c.json(
          errorBody(
            "AUTH_ENDPOINT_DISABLED",
            "此认证端点未开放；账号只能由本机安全CLI创建"
          ),
          403
        );
      }

      const url = new URL(c.req.url);
      url.pathname = target;
      const headers = new Headers(c.req.raw.headers);
      headers.set("x-km3-auth-client", "127.0.0.1");

      const response = await services.auth.handler(
        new Request(url, {
          method: c.req.method,
          headers,
          body: c.req.method === "GET" ? undefined : await c.req.text(),
        })
      );

      if (!response.ok) {
        const failure = authenticationFailure(response.status);

        return c.json(errorBody(failure.code, failure.message), failure.status);
      }

      return response;
    })
    .route("/setup", setupRoutes(services))
    .route("/health", healthRoutes(services))
    .route("/hardware", hardwareRoutes(services))
    .route("/activity", activityRoutes(services));

  api.notFound((c) => c.json(errorBody("NOT_FOUND", "接口不存在"), 404));
  api.onError(handleApiError);

  return api;
};

export type Api = ReturnType<typeof createApi>;
