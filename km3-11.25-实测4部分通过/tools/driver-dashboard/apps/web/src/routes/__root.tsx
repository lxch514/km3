import type { QueryClient } from "@tanstack/react-query";
import {
  HeadContent,
  Outlet,
  createRootRouteWithContext,
  useRouter,
} from "@tanstack/react-router";
import { RefreshCwIcon } from "lucide-react";

import { Button } from "@driver-dashboard/ui/components/button";

import { getSession } from "#src/lib/auth.ts";

interface RouterContext {
  queryClient: QueryClient;
}

const ConnectionError = () => {
  const router = useRouter();

  return (
    <main className="connection-page">
      <div className="brand-mark">KM3</div>
      <h1>暂时无法确认登录状态</h1>
      <p>请检查网络和台账服务后重试。你的密码不会保存在此页面。</p>
      <Button
        onClick={() => {
          void router.invalidate();
        }}
      >
        <RefreshCwIcon aria-hidden="true" />
        重新连接
      </Button>
    </main>
  );
};

export const Route = createRootRouteWithContext<RouterContext>()({
  beforeLoad: async () => ({ session: await getSession() }),
  head: () => ({ meta: [{ title: "KM3 · 硬件研发看板" }] }),
  component: () => (
    <>
      <HeadContent />
      <Outlet />
    </>
  ),
  errorComponent: ConnectionError,
  notFoundComponent: () => (
    <main className="connection-page">
      <h1>页面不存在</h1>
      <a href="/hardware">返回硬件台账</a>
    </main>
  ),
});
