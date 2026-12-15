const pathnameOf = (target: string) => {
  try {
    return new URL(target, "http://spa.invalid").pathname;
  } catch {
    return null;
  }
};

const withoutTrailingSlash = (pathname: string) =>
  pathname.length > 1 && pathname.endsWith("/")
    ? pathname.slice(0, -1)
    : pathname;

const isClientRoute = (target: string, spaPaths: Iterable<string>) => {
  const pathname = pathnameOf(target);

  if (pathname === null) {
    return false;
  }

  const wanted = withoutTrailingSlash(pathname);

  for (const spaPath of spaPaths) {
    if (withoutTrailingSlash(spaPath) === wanted) {
      return true;
    }
  }

  return false;
};

// The router owns the route table, but `beforeLoad` runs without a router handle, so the factory
// records the table here. Until that happens nothing is assumed to be client-renderable.
let clientPaths: readonly string[] = [];

/** Called once by `createAppRouter` with the router's own route table. */
export const setClientPaths = (paths: readonly string[]) => {
  clientPaths = paths;
};

/**
 * Where a signed-in visitor of `/login` goes for `target`.
 *
 * `reloadDocument` is set for pages this SPA does not own (the diagrams under `/overview/`): a
 * client navigation would leave the router's own shell on screen instead of the file the server
 * sends.
 */
export const loginTarget = (target: string) => ({
  href: target,
  reloadDocument: !isClientRoute(target, clientPaths),
});
