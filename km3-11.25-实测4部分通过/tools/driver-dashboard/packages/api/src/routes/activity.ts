import { OpenAPIHono, createRoute, z } from "@hono/zod-openapi";

import { auditEntrySchema } from "@driver-dashboard/db/domain";
import { listActivity } from "@driver-dashboard/db/hardware";

import { failures, jsonContent } from "#src/errors.ts";
import { requireSession } from "#src/security.ts";
import type { ProtectedEnv } from "#src/security.ts";
import type { Services } from "#src/services.ts";

const list = createRoute({
  method: "get",
  path: "/",
  responses: {
    200: {
      description: "最近50条真实修改记录",
      content: jsonContent(z.object({ items: z.array(auditEntrySchema) })),
    },
    ...failures,
  },
});

export const activityRoutes = (services: Services) => {
  const routes = new OpenAPIHono<ProtectedEnv>();
  routes.use(requireSession(services));

  return routes.openapi(list, (c) =>
    c.json({ items: listActivity(services.db) }, 200)
  );
};
