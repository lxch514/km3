import type { MiddlewareHandler } from "hono";
import { HTTPException } from "hono/http-exception";

import type { SessionActor } from "@driver-dashboard/db/hardware";

import { errorBody } from "#src/errors.ts";
import type { Services } from "#src/services.ts";

export interface ProtectedEnv {
  Variables: { actor: SessionActor };
}

export const requireSession =
  ({ auth }: Services): MiddlewareHandler<ProtectedEnv> =>
  async (c, next) => {
    c.header("Cache-Control", "no-store");
    const session = await auth.api.getSession({ headers: c.req.raw.headers });

    if (session === null) {
      throw new HTTPException(401, {
        res: c.json(errorBody("UNAUTHORIZED", "请先登录研发看板"), 401),
      });
    }

    c.set("actor", {
      id: session.user.id,
      sessionId: session.session.id,
    });
    await next();
  };

export const requireOrigin =
  (origin: string): MiddlewareHandler =>
  async (c, next) => {
    const requestOrigin = c.req.header("Origin");

    if (
      (requestOrigin !== undefined && requestOrigin !== origin) ||
      (!["GET", "HEAD", "OPTIONS"].includes(c.req.method) &&
        requestOrigin !== origin)
    ) {
      throw new HTTPException(403, {
        res: c.json(
          errorBody("ORIGIN_FORBIDDEN", "请求来源不受信任，请从本应用页面操作"),
          403
        ),
      });
    }

    if (
      !["GET", "HEAD", "OPTIONS"].includes(c.req.method) &&
      !/^application\/json(?:\s*;|$)/iu.test(c.req.header("Content-Type") ?? "")
    ) {
      throw new HTTPException(400, {
        res: c.json(errorBody("VALIDATION_ERROR", "请求必须使用JSON格式"), 400),
      });
    }

    await next();
  };
