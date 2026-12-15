import { once } from "node:events";
import { existsSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

import { serve } from "@hono/node-server";
import { serveStatic } from "@hono/node-server/serve-static";

import { app } from "#src/app.ts";
import { auth, db } from "#src/context.ts";
import { env, databasePath } from "#src/env.ts";
import { createOverviewRoutes } from "#src/overview.ts";
import { publishSetupLink } from "#src/setup-link.ts";

const publicDir = fileURLToPath(new URL("public", import.meta.url));

// Registered before the public SPA bundle below: the diagrams next to the database require a session.
app.route(
  "/",
  createOverviewRoutes({
    root: path.resolve(path.dirname(databasePath), "overview"),
    hasSession: async (headers) =>
      (await auth.api.getSession({ headers })) !== null,
  })
);

if (existsSync(publicDir)) {
  app
    .use(serveStatic({ root: publicDir }))
    .get("*", serveStatic({ root: publicDir, path: "index.html" }));
}

publishSetupLink(db, databasePath, env.BETTER_AUTH_URL);

const server = serve(
  { fetch: app.fetch, hostname: env.HOST, port: env.PORT },
  ({ port }) => {
    console.log(`km3-driver-dashboard listening on loopback port ${port}`);
  }
);

await Promise.race([once(process, "SIGINT"), once(process, "SIGTERM")]);

server.close();

await once(server, "close");

db.$client.close();
