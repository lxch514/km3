import { stat } from "node:fs/promises";
import path from "node:path";

import { serveStatic } from "@hono/node-server/serve-static";
import { Hono } from "hono";
import type { Context } from "hono";

export interface OverviewGateOptions {
  /** Absolute directory that holds the published overview files. */
  root: string;
  /** Whether the request headers carry a signed-in Better Auth session. */
  hasSession: (headers: Headers) => Promise<boolean>;
}

const PREFIX = "/overview/";

// `decodeURI` (what Hono already applies) keeps reserved escapes such as %2f encoded, so a
// traversal arrives as one segment. Decoding here is what makes the containment check meaningful.
const decodeSegment = (segment: string) => {
  try {
    return decodeURIComponent(segment);
  } catch {
    return segment;
  }
};

/**
 * Absolute path the request names inside `root`, or null when it escapes the directory.
 * Pure path arithmetic, so an anonymous caller learns nothing about which files exist.
 */
const resolveInsideRoot = (root: string, requestPath: string) => {
  const relative = decodeSegment(requestPath.slice(PREFIX.length));
  const namesDirectory = relative === "" || relative.endsWith("/");
  const named = namesDirectory ? `${relative}index.html` : relative;
  const target = path.resolve(root, named);

  return target.startsWith(`${root}${path.sep}`) ? target : null;
};

/** `target` itself, or its directory index; null when neither is an existing regular file. */
const existingFile = async (target: string) => {
  const info = await stat(target).catch(() => null);

  if (info === null) {
    return null;
  }

  if (info.isFile()) {
    return target;
  }

  if (!info.isDirectory()) {
    return null;
  }

  const index = path.join(target, "index.html");
  const indexInfo = await stat(index).catch(() => null);

  return indexInfo?.isFile() === true ? index : null;
};

const notFound = (c: Context) => c.text("未找到架构图文件", 404);

/**
 * Protected static hosting for the architecture diagrams: every file requires a signed-in
 * session, unlike the SPA bundle the caller reaches through the public index route.
 */
export const createOverviewRoutes = (options: OverviewGateOptions) => {
  const root = path.resolve(options.root);

  return new Hono()
    .get("/overview", (c) => c.redirect(PREFIX, 302))
    .get("/overview/*", async (c) => {
      const target = resolveInsideRoot(root, c.req.path);

      if (target === null) {
        return notFound(c);
      }

      const session = await options.hasSession(c.req.raw.headers);

      if (!session) {
        return c.redirect(
          `/login?redirect=${encodeURIComponent(c.req.path)}`,
          302
        );
      }

      const file = await existingFile(target);

      if (file === null) {
        return notFound(c);
      }

      c.header("X-Robots-Tag", "noindex, nofollow");
      // Same no-cache policy the files had while the entry Nginx served them.
      c.header("Cache-Control", "no-cache");

      // The file is probed above, so the handler never falls through; the no-op `next` keeps
      // a mid-flight read failure from serving the public SPA shell below with status 200.
      const response = await serveStatic({
        root,
        path: path.relative(root, file),
      })(c, async () => {
        // Never called: `serveStatic` only invokes `next` for a missing file.
      });

      return response ?? notFound(c);
    });
};
