import { useQuery, useQueryClient } from "@tanstack/react-query";
import { useRouter } from "@tanstack/react-router";
import {
  AlertTriangleIcon,
  ArrowUpRightIcon,
  BoxesIcon,
  ChevronRightIcon,
  CircleDotIcon,
  CpuIcon,
  DatabaseIcon,
  FileCheck2Icon,
  FilterIcon,
  Layers3Icon,
  LogOutIcon,
  RefreshCwIcon,
  SearchIcon,
  ShieldCheckIcon,
  UsersRoundIcon,
  NetworkIcon,
  XIcon,
} from "lucide-react";
import { useCallback, useEffect, useRef, useState } from "react";

import {
  implementationValues,
  testStatusValues,
} from "@driver-dashboard/api/hardware";
import type { HardwareRecord } from "@driver-dashboard/api/hardware";
import { Button } from "@driver-dashboard/ui/components/button";
import { Input } from "@driver-dashboard/ui/components/input";

import { AuthForm } from "#src/components/auth-form.tsx";
import { HardwareDetail } from "#src/components/hardware-detail.tsx";
import { HardwareStatus } from "#src/components/hardware-status.tsx";
import { ModuleReferences } from "#src/components/module-references.tsx";
import { ApiError, listHardware } from "#src/lib/api.ts";
import { authClient, getSession } from "#src/lib/auth.ts";
import type { Session } from "#src/lib/auth.ts";
import { filterHardware, summarizeHardware } from "#src/lib/hardware-model.ts";
import {
  formatTime,
  implementationLabels,
  testLabels,
} from "#src/lib/hardware-view.ts";

const Ledger = ({
  session,
  active,
  onUnauthorized,
}: {
  session: Session;
  active: boolean;
  onUnauthorized: () => void;
}) => {
  const router = useRouter();
  const queryClient = useQueryClient();
  const [search, setSearch] = useState("");
  const [sort, setSort] = useState("attention");
  const [category, setCategory] = useState("");
  const [trackingGroup, setTrackingGroup] = useState("");
  const [showArchived, setShowArchived] = useState(false);
  const [modulesOpen, setModulesOpen] = useState(false);
  const [bus, setBus] = useState("");
  const [implementation, setImplementation] = useState("");
  const [single, setSingle] = useState("");
  const [multi, setMulti] = useState("");
  const [blocked, setBlocked] = useState(false);
  const [filtersOpen, setFiltersOpen] = useState(false);
  const [selected, setSelected] = useState<HardwareRecord | null>(null);
  const [logoutOpen, setLogoutOpen] = useState(false);
  const [logoutPending, setLogoutPending] = useState(false);
  const [logoutError, setLogoutError] = useState("");
  const triggerRef = useRef<HTMLElement | null>(null);

  const activeQuery = useQuery({
    queryKey: ["hardware", session.user.id, "list", "active"],
    queryFn: async ({ signal }) => await listHardware(signal),
    enabled: active,
    refetchInterval: active ? 15_000 : false,
  });

  const archivedQuery = useQuery({
    queryKey: ["hardware", session.user.id, "list", "archived"],
    queryFn: async ({ signal }) => await listHardware(signal, true),
    enabled: active && showArchived,
    refetchInterval: active && showArchived ? 15_000 : false,
  });

  const query = showArchived ? archivedQuery : activeQuery;
  const modules = activeQuery.data?.modules ?? [];

  useEffect(() => {
    if (query.error instanceof ApiError && query.error.status === 401) {
      onUnauthorized();
    }
  }, [query.error, onUnauthorized]);
  const items = query.data?.items ?? [];
  const categories = [...new Set(items.map((item) => item.category))];
  const buses = [...new Set(items.map((item) => item.bus))];

  const filtered = filterHardware(items, {
    search,
    category,
    trackingGroup,
    bus,
    implementation,
    single,
    multi,
    blocked,
  });

  const stats = summarizeHardware(activeQuery.data?.items ?? []);

  if (sort === "attention") {
    filtered.sort(
      (left, right) =>
        Number(
          right.singleTest !== "not_tested" || right.multiTest !== "not_tested"
        ) -
        Number(
          left.singleTest !== "not_tested" || left.multiTest !== "not_tested"
        )
    );
  }

  const activeFilters = [
    category,
    trackingGroup,
    bus,
    implementation,
    single,
    multi,
  ].filter(Boolean).length;

  const clearFilters = () => {
    setSearch("");
    setCategory("");
    setTrackingGroup("");
    setBus("");
    setImplementation("");
    setSingle("");
    setMulti("");
    setBlocked(false);
  };

  const openDetail = (item: HardwareRecord, trigger: HTMLElement) => {
    triggerRef.current = trigger;
    setSelected(item);
  };

  const logout = async () => {
    setLogoutPending(true);
    setLogoutError("");

    try {
      const result = await authClient.signOut();

      if (result.error) {
        setLogoutPending(false);
        setLogoutError("退出未成功，请检查网络后重试。");

        return;
      }

      queryClient.clear();
      setSelected(null);
      await router.invalidate();
      await router.navigate({ to: "/login" });
    } catch {
      setLogoutError("无法连接台账服务，尚未退出，请重试。");
    }

    setLogoutPending(false);
  };

  const renderNavigation = () => (
    <aside className="workspace-sidebar" aria-label="工作区导航">
      <a
        href="/hardware"
        className="sidebar-brand"
        aria-label="KM3硬件研发看板"
      >
        <span className="brand-mark">KM3</span>
        <span>研发工作区</span>
      </a>
      <div className="sidebar-divider" />
      <nav>
        <a
          href="/hardware"
          className="sidebar-item is-current"
          aria-current="page"
        >
          <Layers3Icon aria-hidden="true" />
          <span>硬件台账</span>
        </a>
        <button
          className={blocked ? "sidebar-item is-current" : "sidebar-item"}
          type="button"
          onClick={() => {
            setBlocked((value) => !value);
          }}
          aria-pressed={blocked}
        >
          <AlertTriangleIcon aria-hidden="true" />
          <span>阻塞事项</span>
          {items.some((item) => item.blocker.trim()) && (
            <span className="nav-count">
              {items.filter((item) => item.blocker.trim()).length}
            </span>
          )}
        </button>
      </nav>
      <div className="sidebar-bottom">
        <ShieldCheckIcon aria-hidden="true" />
        <span>
          仅研发台账
          <br />
          不控制硬件
        </span>
      </div>
    </aside>
  );

  const renderMetrics = () => (
    <section className="stats-grid" aria-label="全量台账统计">
      <article className="stat-card">
        <span className="stat-icon">
          <BoxesIcon aria-hidden="true" />
        </span>
        <span className="stat-label">现行设备用途</span>
        <div className="stat-number" data-testid="stat-total">
          {activeQuery.data ? stats.total : "—"}
          <span>项</span>
        </div>
        <p>仅进度对象，不含模块与归档</p>
      </article>
      <article className="stat-card stat-foundation">
        <span className="stat-icon">
          <CpuIcon aria-hidden="true" />
        </span>
        <span className="stat-label">已有实现基础</span>
        <div className="stat-number" data-testid="stat-implementation">
          {activeQuery.data ? stats.implementation : "—"}
          <span>项</span>
        </div>
        <p>部分实现 + 已实现</p>
      </article>
      <article className="stat-card">
        <span className="stat-icon">
          <FileCheck2Icon aria-hidden="true" />
        </span>
        <span className="stat-label">单机部分验证</span>
        <div className="stat-number" data-testid="stat-single">
          {activeQuery.data ? stats.single : "—"}
          <span>项</span>
        </div>
        <p>有限范围，不等于完整通过</p>
      </article>
      <article className="stat-card">
        <span className="stat-icon">
          <UsersRoundIcon aria-hidden="true" />
        </span>
        <span className="stat-label">多机待验证</span>
        <div className="stat-number" data-testid="stat-multi">
          {activeQuery.data ? stats.multi : "—"}
          <span>项</span>
        </div>
        <p>尚无多设备通过结论</p>
      </article>
    </section>
  );

  const renderFilters = () => (
    <>
      <div className="filter-toolbar">
        <div className="search-field">
          <SearchIcon aria-hidden="true" />
          <Input
            aria-label="搜索硬件用途"
            placeholder="搜索名称、型号、负责人…"
            value={search}
            onChange={(event) => {
              setSearch(event.target.value);
            }}
            data-testid="hardware-search"
          />
          {search && (
            <button
              type="button"
              aria-label="清空搜索"
              onClick={() => {
                setSearch("");
              }}
            >
              <XIcon aria-hidden="true" />
            </button>
          )}
        </div>
        <Button
          variant="outline"
          onClick={() => {
            setFiltersOpen((value) => !value);
          }}
          aria-expanded={filtersOpen}
          aria-controls="hardware-filters"
        >
          <FilterIcon aria-hidden="true" />
          筛选
          {activeFilters > 0 && (
            <span className="filter-count">{activeFilters}</span>
          )}
        </Button>
        <Button
          variant="outline"
          onClick={() => {
            setModulesOpen((value) => !value);
          }}
          aria-expanded={modulesOpen}
          aria-controls="module-references"
          data-testid="modules-toggle"
        >
          <NetworkIcon aria-hidden="true" />
          接口模块<span className="filter-count">{modules.length}</span>
        </Button>
        <label className="blocked-toggle">
          <input
            type="checkbox"
            checked={blocked}
            onChange={(event) => {
              setBlocked(event.target.checked);
            }}
          />
          只看阻塞
        </label>
        {(search || activeFilters > 0 || blocked) && (
          <Button
            variant="ghost"
            onClick={clearFilters}
            data-testid="reset-filters"
          >
            重置
          </Button>
        )}
      </div>
      <div
        id="hardware-filters"
        className="filter-fields"
        hidden={!filtersOpen}
      >
        <label>
          连接分组
          <select
            aria-label="筛选连接分组"
            data-testid="tracking-group"
            value={trackingGroup}
            onChange={(event) => {
              setTrackingGroup(event.target.value);
            }}
          >
            <option value="">全部分组</option>
            <option value="direct">直连</option>
            <option value="indirect">未直连</option>
            <option value="legacy">历史分组</option>
          </select>
        </label>
        <label>
          类别
          <select
            aria-label="筛选类别"
            value={category}
            onChange={(event) => {
              setCategory(event.target.value);
            }}
          >
            <option value="">全部类别</option>
            {categories.map((value) => (
              <option key={value}>{value}</option>
            ))}
          </select>
        </label>
        <label>
          总线
          <select
            aria-label="筛选总线"
            value={bus}
            onChange={(event) => {
              setBus(event.target.value);
            }}
          >
            <option value="">全部总线</option>
            {buses.map((value) => (
              <option key={value}>{value || "未标明"}</option>
            ))}
          </select>
        </label>
        <label>
          实现
          <select
            aria-label="筛选实现进度"
            value={implementation}
            onChange={(event) => {
              setImplementation(event.target.value);
            }}
          >
            <option value="">全部实现状态</option>
            {implementationValues.map((value) => (
              <option key={value} value={value}>
                {implementationLabels[value]}
              </option>
            ))}
          </select>
        </label>
        <label>
          单机
          <select
            aria-label="筛选单机测试"
            value={single}
            onChange={(event) => {
              setSingle(event.target.value);
            }}
          >
            <option value="">全部单机状态</option>
            {testStatusValues.map((value) => (
              <option key={value} value={value}>
                {testLabels[value]}
              </option>
            ))}
          </select>
        </label>
        <label>
          多机
          <select
            aria-label="筛选多机测试"
            value={multi}
            onChange={(event) => {
              setMulti(event.target.value);
            }}
          >
            <option value="">全部多机状态</option>
            {testStatusValues.map((value) => (
              <option key={value} value={value}>
                {testLabels[value]}
              </option>
            ))}
          </select>
        </label>
      </div>
    </>
  );

  const emptyCopy = showArchived
    ? {
        title: "暂无历史归档",
        description:
          "新建清单没有历史记录是正常情况；已有记录升级后才保留归档。",
      }
    : {
        title: "台账暂无硬件记录",
        description: "请联系管理员检查清单导入，页面不会生成替代数据。",
      };

  const renderRecords = () => (
    <>
      {query.isPending && (
        <output className="table-empty">
          <RefreshCwIcon aria-hidden="true" className="spin" />
          <h4>正在读取共享台账…</h4>
          <p>等待已认证的服务端数据</p>
        </output>
      )}
      {!query.isPending && filtered.length === 0 && (
        <div className="table-empty">
          <SearchIcon aria-hidden="true" />
          <h4>{items.length ? "没有匹配的硬件用途" : emptyCopy.title}</h4>
          <p>
            {items.length
              ? "试试其他关键词，或重置筛选条件。"
              : emptyCopy.description}
          </p>
          {items.length > 0 && (
            <Button variant="outline" onClick={clearFilters}>
              清空筛选
            </Button>
          )}
        </div>
      )}
      {!query.isPending && filtered.length > 0 && (
        <>
          <div className="desktop-table">
            <table>
              <caption className="sr-only">
                各硬件用途的实现、单机测试和多机测试进度
              </caption>
              <thead>
                <tr>
                  <th scope="col">硬件用途 / 型号</th>
                  <th scope="col">数量</th>
                  <th scope="col">总线</th>
                  <th scope="col">实现</th>
                  <th scope="col">单机测试</th>
                  <th scope="col">多机测试</th>
                  <th scope="col">当前阻塞 / 负责人</th>
                  <th scope="col">
                    <span className="sr-only">详情</span>
                  </th>
                </tr>
              </thead>
              <tbody>
                {filtered.map((item) => (
                  <tr key={item.id} data-testid={`hardware-row-${item.id}`}>
                    <td>
                      <button
                        className="hardware-identity"
                        aria-label={`查看${item.name}详情`}
                        type="button"
                        onClick={(event) => {
                          openDetail(item, event.currentTarget);
                        }}
                        data-testid={`open-detail-${item.id}`}
                      >
                        <span>{item.name}</span>
                        <span className="model-text">
                          {item.model || "型号待确认"}
                        </span>
                      </button>
                    </td>
                    <td className="quantity-cell">{item.quantityLabel}</td>
                    <td>
                      <span className="bus-label">{item.bus || "未标明"}</span>
                    </td>
                    <td>
                      <HardwareStatus
                        value={item.implementation}
                        implementation
                      />
                    </td>
                    <td>
                      <HardwareStatus value={item.singleTest} />
                    </td>
                    <td>
                      <HardwareStatus value={item.multiTest} />
                    </td>
                    <td>
                      <div className="blocker-cell">
                        {item.blocker ? (
                          <span className="blocker-text">
                            <AlertTriangleIcon aria-hidden="true" />
                            {item.blocker}
                          </span>
                        ) : (
                          <span className="quiet">未记录阻塞</span>
                        )}
                        <span className="owner-text">
                          {item.owner || "负责人未指定"}
                        </span>
                      </div>
                    </td>
                    <td>
                      <Button
                        variant="ghost"
                        size="icon"
                        aria-label={`查看${item.name}详情`}
                        onClick={(event) => {
                          openDetail(item, event.currentTarget);
                        }}
                      >
                        <ArrowUpRightIcon aria-hidden="true" />
                      </Button>
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
          <div className="mobile-cards">
            {filtered.map((item) => (
              <article
                className="hardware-card"
                key={item.id}
                data-testid={`hardware-card-${item.id}`}
              >
                <div className="card-identity">
                  <div>
                    <span className="card-category">{item.category}</span>
                    <h4>{item.name}</h4>
                    <p className="model-text">{item.model || "型号待确认"}</p>
                  </div>
                  <span className="quantity-cell">{item.quantityLabel}</span>
                </div>
                <div className="card-stages">
                  <div>
                    <span>实现</span>
                    <HardwareStatus
                      value={item.implementation}
                      implementation
                    />
                  </div>
                  <div>
                    <span>单机</span>
                    <HardwareStatus value={item.singleTest} />
                  </div>
                  <div>
                    <span>多机</span>
                    <HardwareStatus value={item.multiTest} />
                  </div>
                </div>
                {item.blocker && (
                  <p className="mobile-blocker">
                    <AlertTriangleIcon aria-hidden="true" />
                    {item.blocker}
                  </p>
                )}
                <div className="card-footer">
                  <span className="bus-label">{item.bus || "总线未标明"}</span>
                  <span className="owner-text">
                    {item.owner || "未指定负责人"}
                  </span>
                  <Button
                    variant="ghost"
                    onClick={(event) => {
                      openDetail(item, event.currentTarget);
                    }}
                    data-testid={`open-card-${item.id}`}
                  >
                    详情
                    <ChevronRightIcon aria-hidden="true" />
                  </Button>
                </div>
              </article>
            ))}
          </div>
        </>
      )}
    </>
  );

  const renderHeading = () => (
    <section className="ledger-heading">
      <div>
        <span className="eyebrow">HARDWARE LEDGER</span>
        <span className="snapshot-version">
          清单 v{activeQuery.data?.snapshot.revision ?? "—"}
        </span>
        <h2>从实现，到验证</h2>
        <p>按用途跟踪进展，让结论回到证据。</p>
      </div>
      <div className="sync-info">
        <span className="sync-label">
          <DatabaseIcon aria-hidden="true" />
          共享台账
        </span>
        <span>
          {query.dataUpdatedAt
            ? `上次同步 ${formatTime(
                new Date(query.dataUpdatedAt).toISOString()
              )}`
            : "正在读取"}{" "}
          · 每15秒更新
        </span>
        <Button
          size="icon"
          variant="ghost"
          aria-label="刷新台账"
          disabled={query.isFetching}
          onClick={() => {
            void query.refetch();
          }}
        >
          <RefreshCwIcon
            aria-hidden="true"
            className={query.isFetching ? "spin" : undefined}
          />
        </Button>
      </div>
    </section>
  );

  const renderQueryError = () =>
    query.isError ? (
      <div className="notice notice-error" role="alert">
        <AlertTriangleIcon aria-hidden="true" />
        <div>
          <strong>
            {query.data
              ? "台账同步失败，当前为上次读取内容"
              : "暂时无法读取硬件台账"}
          </strong>
          <p>
            {query.error instanceof ApiError
              ? query.error.message
              : "服务数据暂时不可用，请重试或联系管理员。"}
          </p>
        </div>
        <Button
          variant="outline"
          onClick={() => {
            void query.refetch();
          }}
        >
          重试
        </Button>
      </div>
    ) : null;

  const renderSourceFooter = () => (
    <footer className="ledger-footer">
      <span>
        来源：{query.data?.snapshot.inventorySource ?? "等待服务端清单"}
      </span>
      <span>台账同步，不代表硬件在线状态</span>
    </footer>
  );

  return (
    <div className="workspace" data-testid="hardware-workspace">
      <a className="skip-link" href="#hardware-main">
        跳到硬件台账
      </a>
      {renderNavigation()}
      <div className="workspace-content">
        <header className="workspace-topbar">
          <div className="topbar-identity">
            <span className="mobile-brand">KM3</span>
            <span className="project-label">KM3 项目</span>
            <ChevronRightIcon aria-hidden="true" />
            <h1>硬件研发看板</h1>
            <span className="workspace-tag">研发</span>
          </div>
          <div className="topbar-actions">
            <span className="account-name" title={session.user.email}>
              {session.user.name || session.user.email}
            </span>
            <Button
              size="icon"
              variant="ghost"
              aria-label="退出登录"
              onClick={() => {
                setLogoutOpen((value) => !value);
              }}
            >
              <LogOutIcon aria-hidden="true" />
            </Button>
          </div>
        </header>
        {logoutOpen && (
          <section className="logout-confirm" aria-label="退出确认">
            <p>退出会清除当前页面的未保存草稿。</p>
            {logoutError && (
              <p role="alert" className="form-error">
                {logoutError}
              </p>
            )}
            <div className="inline-actions">
              <Button
                variant="outline"
                disabled={logoutPending}
                onClick={() => {
                  setLogoutOpen(false);
                }}
              >
                继续工作
              </Button>
              <Button
                variant="destructive"
                disabled={logoutPending}
                onClick={() => {
                  void logout();
                }}
              >
                {logoutPending ? "正在退出…" : "确认退出"}
              </Button>
            </div>
          </section>
        )}
        <main id="hardware-main" className="ledger-main">
          {renderHeading()}
          {renderMetrics()}
          {renderQueryError()}
          <section className="hardware-panel" aria-label="硬件进度矩阵">
            <div className="panel-heading">
              <div>
                <h3 className="sr-only">硬件进度矩阵</h3>
                <div className="inventory-scope" aria-label="清单范围">
                  <button
                    type="button"
                    aria-pressed={!showArchived}
                    onClick={() => {
                      setShowArchived(false);
                    }}
                    data-testid="scope-active"
                  >
                    现行清单
                  </button>
                  <button
                    type="button"
                    aria-pressed={showArchived}
                    onClick={() => {
                      setShowArchived(true);
                    }}
                    data-testid="scope-archived"
                  >
                    历史归档
                  </button>
                </div>
                <span className="result-count" data-testid="result-count">
                  {filtered.length} / {items.length} 项用途
                </span>
              </div>
              <select
                className="sort-select"
                aria-label="用途排序"
                value={sort}
                onChange={(event) => {
                  setSort(event.target.value);
                }}
              >
                <option value="attention">关注优先</option>
                <option value="inventory">原清单顺序</option>
              </select>
            </div>
            {renderFilters()}
            {modulesOpen && <ModuleReferences modules={modules} />}
            {renderRecords()}
            <footer className="panel-footer">
              <span>
                <CircleDotIcon aria-hidden="true" />
                未知标待验证，文献核验不等于实机通过
              </span>
              <span>数量按原清单单位保留，不合计台数</span>
            </footer>
          </section>
          {renderSourceFooter()}
        </main>
      </div>
      {selected && (
        <HardwareDetail
          key={selected.id}
          item={selected}
          userId={session.user.id}
          active={active}
          finalFocus={triggerRef}
          onClose={() => {
            setSelected(null);
          }}
          onUnauthorized={onUnauthorized}
          onSaved={() => {
            void activeQuery.refetch();
          }}
        />
      )}
    </div>
  );
};

export const HardwareWorkspace = ({
  initialSession,
}: {
  initialSession: Session;
}) => {
  const [session, setSession] = useState(initialSession);
  const [expired, setExpired] = useState(false);
  const queryClient = useQueryClient();

  const suspend = useCallback(() => {
    setExpired(true);
    void queryClient.cancelQueries({ queryKey: ["hardware"] });
  }, [queryClient]);

  useEffect(() => {
    const check = async () => {
      try {
        const current = await getSession();

        if (!current) {
          suspend();

          return;
        }

        if (current.user.id !== session.user.id) {
          queryClient.clear();
          setSession(current);
        }
      } catch {
        /* A network failure is shown by the ledger request; it is not proof of logout. */
      }
    };

    const focus = () => {
      void check();
    };

    window.addEventListener("focus", focus);
    const timer = window.setInterval(focus, 15_000);

    return () => {
      window.removeEventListener("focus", focus);
      window.clearInterval(timer);
    };
  }, [queryClient, session.user.id, suspend]);

  const resume = async () => {
    const current = await getSession();

    if (!current) {
      throw new Error("登录尚未完成，请重试。");
    }

    if (current.user.id !== session.user.id) {
      queryClient.clear();
    }

    setSession(current);
    setExpired(false);
    await queryClient.invalidateQueries({ queryKey: ["hardware"] });
  };

  return (
    <>
      {expired && <AuthForm onSuccess={resume} expired />}
      <div hidden={expired}>
        <Ledger
          key={session.user.id}
          session={session}
          active={!expired}
          onUnauthorized={suspend}
        />
      </div>
    </>
  );
};
