import { OpenAPIHono, createRoute, z } from "@hono/zod-openapi";

import { failures, jsonContent } from "#src/errors.ts";
import type { Services } from "#src/services.ts";

const health = createRoute({
  method: "get",
  path: "/",
  responses: {
    200: {
      content: jsonContent(
        z.object({
          identity: z.literal("km3-driver-dashboard"),
          status: z.literal("ok"),
        })
      ),
      description: "仅研发应用身份与服务健康，不代表硬件在线",
    },
    500: failures[500],
  },
});

export const healthRoutes = ({ db }: Services) =>
  new OpenAPIHono().openapi(health, (c) => {
    db.$client.prepare("SELECT 1").get();

    return c.json(
      { identity: "km3-driver-dashboard" as const, status: "ok" as const },
      200
    );
  });
