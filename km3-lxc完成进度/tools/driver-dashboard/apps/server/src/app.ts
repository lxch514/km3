import { Hono } from "hono";
import { secureHeaders } from "hono/secure-headers";

import { createApi } from "@driver-dashboard/api";

import { auth, db } from "#src/context.ts";
import { env, databasePath } from "#src/env.ts";
import { removeSetupLink } from "#src/setup-link.ts";

export const app = new Hono()
  .use(secureHeaders())
  .route(
    "/api",
    createApi({
      auth,
      db,
      origin: env.BETTER_AUTH_URL,
      registrationCode: env.KM3_REGISTRATION_CODE,
      setupCompleted: () => {
        removeSetupLink(databasePath);
      },
    })
  )
  .all("/api/*", (c) =>
    c.json({ error: { code: "NOT_FOUND", message: "接口不存在" } }, 404)
  );
