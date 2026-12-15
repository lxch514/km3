import { describe, expect, it } from "vite-plus/test";

import { loginTarget, setClientPaths } from "./redirect-target.ts";

// What the router factory records from `router.routesByPath`.
const spaPaths = ["/", "/login", "/setup", "/hardware"];

setClientPaths(spaPaths);

describe("回跳去向：登录成功与已登录访问 /login 共用同一判据", () => {
  it.each([
    "/hardware",
    "/hardware/",
    "/login",
    "/setup?token=abc",
    "/hardware#detail",
    "/",
  ])("%s 由 SPA 客户端路由处理，不整页刷新", (target) => {
    expect(loginTarget(target)).toStrictEqual({
      href: target,
      reloadDocument: false,
    });
  });

  it.each([
    "/overview",
    "/overview/",
    "/overview/km3-overview.html",
    "/overview/robots.txt",
    "/api/health",
  ])("%s 由服务端提供，必须整页跳转", (target) => {
    expect(loginTarget(target)).toStrictEqual({
      href: target,
      reloadDocument: true,
    });
  });

  it("没有登记任何路由时不假设客户端可渲染", () => {
    setClientPaths([]);

    expect(loginTarget("/hardware").reloadDocument).toBeTruthy();

    setClientPaths(spaPaths);
  });
});
