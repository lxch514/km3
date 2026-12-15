import { useQuery, useQueryClient } from "@tanstack/react-query";
import {
  AlertTriangleIcon,
  ArrowRightIcon,
  CheckCheckIcon,
  Clock3Icon,
  ExternalLinkIcon,
  FileTextIcon,
  GitCompareArrowsIcon,
  HistoryIcon,
  PencilLineIcon,
  RefreshCwIcon,
  SaveIcon,
} from "lucide-react";
import { useEffect, useRef, useState } from "react";
import type { RefObject, SubmitEvent } from "react";

import {
  hardwarePatchSchema,
  hardwareRecordSchema,
  implementationSchema,
  implementationValues,
  testStatusSchema,
  testStatusValues,
} from "@driver-dashboard/api/hardware";
import type {
  AuditEntry,
  Evidence,
  HardwarePatch,
  HardwareRecord,
} from "@driver-dashboard/api/hardware";
import { Button } from "@driver-dashboard/ui/components/button";
import { Input } from "@driver-dashboard/ui/components/input";
import { Sheet } from "@driver-dashboard/ui/components/sheet";

import { HardwareStatus } from "#src/components/hardware-status.tsx";
import { InventoryChanges } from "#src/components/inventory-changes.tsx";
import { ApiError, patchHardware, readHardware } from "#src/lib/api.ts";
import {
  createDraft,
  needsEvidence,
  rebaseDraft,
} from "#src/lib/hardware-model.ts";
import {
  formatTime,
  implementationLabels,
  stageLabel,
  testLabels,
} from "#src/lib/hardware-view.ts";

const editableFields = [
  "implementation",
  "singleTest",
  "multiTest",
  "owner",
  "blocker",
  "nextAction",
] as const;

const fieldLabels = {
  implementation: "实现进度",
  singleTest: "单机测试",
  multiTest: "多机测试",
  owner: "负责人",
  blocker: "阻塞说明",
  nextAction: "下一步",
};

const evidenceLabels: Record<Evidence["kind"], string> = {
  inventory: "清单",
  design: "设计 / 手册",
  code: "代码",
  offline: "离线测试",
  readback: "板端读回",
  motion: "运动记录",
  human: "人工反馈",
};

const isDirty = (draft: HardwarePatch, base: HardwareRecord) =>
  editableFields.some((key) => draft[key] !== base[key]) ||
  draft.reason !== "" ||
  draft.evidenceNote !== "";

const displayField = (key: (typeof editableFields)[number], value: string) =>
  key === "implementation" || key === "singleTest" || key === "multiTest"
    ? stageLabel(key, value)
    : value || "未填写";

const safeUrl = (source: string) => {
  try {
    const url = new URL(source);

    return url.protocol === "http:" || url.protocol === "https:"
      ? url.href
      : null;
  } catch {
    return null;
  }
};

const Source = ({ source }: { source: string }) => {
  const url = safeUrl(source);

  return url === null ? (
    <span className="source-path">{source}</span>
  ) : (
    <a
      className="source-link"
      href={url}
      target="_blank"
      rel="noopener noreferrer"
    >
      {source}
      <ExternalLinkIcon aria-hidden="true" />
      <span className="sr-only">（新窗口打开）</span>
    </a>
  );
};

const AuditRecord = ({ entry }: { entry: AuditEntry }) => (
  <article className="audit-entry">
    <div className="audit-meta">
      <strong>{entry.actor}</strong>
      <time>{formatTime(entry.createdAt)}</time>
    </div>
    <p>{entry.reason}</p>
    <dl className="audit-changes">
      {editableFields.flatMap((key) => {
        if (entry.before[key] === entry.after[key]) {
          return [];
        }

        const before = hardwareRecordSchema.shape[key].safeParse(
          entry.before[key]
        );

        const after = hardwareRecordSchema.shape[key].safeParse(
          entry.after[key]
        );

        return (
          <div key={key}>
            <dt>{fieldLabels[key]}</dt>
            <dd>
              <span>
                {before.success ? displayField(key, before.data) : "未记录"}
              </span>
              <ArrowRightIcon aria-hidden="true" />
              <strong>
                {after.success ? displayField(key, after.data) : "未记录"}
              </strong>
            </dd>
          </div>
        );
      })}
    </dl>
    {entry.evidenceNote && (
      <p className="audit-evidence">
        <FileTextIcon aria-hidden="true" />
        {entry.evidenceNote}
      </p>
    )}
  </article>
);

interface Props {
  item: HardwareRecord;
  userId: string;
  active: boolean;
  finalFocus: RefObject<HTMLElement | null>;
  onClose: () => void;
  onUnauthorized: () => void;
  onSaved: () => void;
}

export const HardwareDetail = ({
  item,
  userId,
  active,
  finalFocus,
  onClose,
  onUnauthorized,
  onSaved,
}: Props) => {
  const queryClient = useQueryClient();
  const queryKey = ["hardware", userId, "detail", item.id];

  const query = useQuery({
    queryKey,
    queryFn: async ({ signal }) => await readHardware(item.id, signal),
    enabled: active,
    refetchInterval: active ? 15_000 : false,
  });

  const current = query.data?.item ?? item;
  const [draft, setDraft] = useState<HardwarePatch | null>(null);
  const [base, setBase] = useState(item);
  const [tab, setTab] = useState<"evidence" | "history">("evidence");
  const [pending, setPending] = useState(false);
  const [archivedError, setArchivedError] = useState(false);
  const readOnly = current.archived || archivedError;
  const [error, setError] = useState("");
  const [saved, setSaved] = useState("");
  const [discard, setDiscard] = useState(false);
  const [conflict, setConflict] = useState<HardwareRecord | null>(null);
  const [reviewed, setReviewed] = useState(false);
  const [loadingLatest, setLoadingLatest] = useState(false);

  const loadLatestLabel = reviewed
    ? "再次读取最新版本"
    : "读取最新版本，保留草稿";

  const reasonRef = useRef<HTMLTextAreaElement | null>(null);
  const discardRef = useRef<HTMLDivElement | null>(null);
  useEffect(() => {
    if (query.error instanceof ApiError && query.error.status === 401) {
      onUnauthorized();
    }
  }, [query.error, onUnauthorized]);
  useEffect(() => {
    if (discard) {
      discardRef.current?.focus();
    }
  }, [discard]);

  const close = () => {
    if (pending) {
      return;
    }

    if (draft && isDirty(draft, base)) {
      setDiscard(true);

      return;
    }

    onClose();
  };

  const beginEditing = () => {
    if (readOnly) {
      return;
    }

    setBase(current);
    setDraft(createDraft(current));
    setError("");
    setSaved("");
    setConflict(null);
    setReviewed(false);
  };

  const loadLatest = async () => {
    setLoadingLatest(true);
    setError("");

    try {
      const latest = await readHardware(item.id);
      queryClient.setQueryData(queryKey, latest);
      setConflict(latest.item);
      setReviewed(true);
      setBase(latest.item);
      setDraft((value) => (value ? rebaseDraft(value, latest.item) : value));
    } catch (error_) {
      if (error_ instanceof ApiError && error_.status === 401) {
        onUnauthorized();
      }

      setError(
        error_ instanceof Error ? error_.message : "读取最新版本失败，请重试。"
      );
    }

    setLoadingLatest(false);
  };

  const handleSaveError = (error_: ApiError) => {
    if (error_ instanceof ApiError) {
      if (error_.status === 410) {
        setArchivedError(true);
      }

      if (error_.status === 401) {
        onUnauthorized();
      }

      if (error_.status === 409 && error_.current) {
        setConflict(error_.current);
        setReviewed(false);
      }

      setError(
        error_.message +
          (error_.fields.length
            ? `：${error_.fields.map((field) => field.message).join("；")}`
            : "")
      );
    } else {
      setError("保存未完成，请稍后重试。输入已保留。");
    }
  };

  const save = async (event: SubmitEvent<HTMLFormElement>) => {
    event.preventDefault();

    if (!draft || pending || readOnly) {
      return;
    }

    if (conflict && !reviewed) {
      setError("请先读取最新版本并对照草稿，再明确重试保存。");

      return;
    }

    const parsed = hardwarePatchSchema.safeParse(draft);

    if (!parsed.success) {
      setError(parsed.error.issues.map((issue) => issue.message).join("；"));
      reasonRef.current?.focus();

      return;
    }

    const newPassed = needsEvidence(draft, base);

    if (newPassed && draft.evidenceNote.trim().length < 8) {
      setError("新通过结论需要至少8个字符的新证据说明，请说明测试范围与结果。");
      document.querySelector<HTMLTextAreaElement>("#evidenceNote")?.focus();

      return;
    }

    setPending(true);
    setError("");

    try {
      const result = await patchHardware(item.id, parsed.data);
      queryClient.setQueryData(queryKey, {
        item: result.item,
        history: [result.audit, ...(query.data?.history ?? [])].slice(0, 50),
        inventoryHistory: query.data?.inventoryHistory ?? [],
      });
      setBase(result.item);
      setDraft(null);
      setConflict(null);
      setReviewed(false);
      setSaved(`已保存至共享台账 · 版本 ${result.item.version}`);
      setTab("history");
      onSaved();
      await query.refetch();
    } catch (error_) {
      if (error_ instanceof ApiError) {
        handleSaveError(error_);
      } else {
        setError("保存未完成，请稍后重试。输入已保留。");
      }
    }

    setPending(false);
  };

  const renderEditor = () =>
    draft ? (
      <form
        id="progress-form"
        onSubmit={(event) => {
          void save(event);
        }}
        className="progress-form"
        noValidate
      >
        <div className="edit-section-heading">
          <h3>
            <PencilLineIcon aria-hidden="true" />
            编辑研发进度
          </h3>
          <span>基于 v{draft.version} · 尚未保存</span>
        </div>
        <p className="field-hint">
          三个阶段各自记录，不自动升级其他阶段。名称、数量与源证据保持只读。
        </p>
        {current.version > draft.version && !conflict && (
          <div className="notice notice-warning">
            <RefreshCwIcon aria-hidden="true" />
            <p>
              其他会话已更新到 v{current.version}
              。你的草稿未变；保存时会校验版本，不会覆盖。
            </p>
          </div>
        )}
        <fieldset disabled={pending || readOnly} className="edit-fields">
          <div className="stage-edit-grid">
            <label>
              <span className="stage-number">01</span>
              <span>实现进度</span>
              <select
                aria-label="实现进度"
                value={draft.implementation}
                onChange={(event) => {
                  const value = implementationSchema.parse(event.target.value);

                  setDraft({ ...draft, implementation: value });
                }}
              >
                {implementationValues.map((value) => (
                  <option key={value} value={value}>
                    {implementationLabels[value]}
                  </option>
                ))}
              </select>
            </label>
            <label>
              <span className="stage-number">02</span>
              <span>单机测试</span>
              <select
                aria-label="单机测试"
                value={draft.singleTest}
                onChange={(event) => {
                  const value = testStatusSchema.parse(event.target.value);
                  setDraft({ ...draft, singleTest: value });
                }}
              >
                {testStatusValues.map((value) => (
                  <option key={value} value={value}>
                    {testLabels[value]}
                  </option>
                ))}
              </select>
            </label>
            <label>
              <span className="stage-number">03</span>
              <span>多机测试</span>
              <select
                aria-label="多机测试"
                value={draft.multiTest}
                onChange={(event) => {
                  const value = testStatusSchema.parse(event.target.value);
                  setDraft({ ...draft, multiTest: value });
                }}
              >
                {testStatusValues.map((value) => (
                  <option key={value} value={value}>
                    {testLabels[value]}
                  </option>
                ))}
              </select>
            </label>
          </div>
          <div className="field">
            <label htmlFor="owner">负责人</label>
            <Input
              id="owner"
              value={draft.owner}
              maxLength={80}
              placeholder="未指定；可填写实际负责人"
              onChange={(event) => {
                setDraft({ ...draft, owner: event.target.value });
              }}
            />
          </div>
          <div className="field">
            <label htmlFor="blocker">阻塞说明</label>
            <textarea
              id="blocker"
              value={draft.blocker}
              maxLength={2000}
              rows={3}
              placeholder="描述尚未解决的问题；没有阻塞可留空"
              onChange={(event) => {
                setDraft({ ...draft, blocker: event.target.value });
              }}
            />
          </div>
          <div className="field">
            <label htmlFor="nextAction">下一步</label>
            <textarea
              id="nextAction"
              value={draft.nextAction}
              maxLength={2000}
              rows={2}
              placeholder="下一项可执行的验证或实现工作"
              onChange={(event) => {
                setDraft({ ...draft, nextAction: event.target.value });
              }}
            />
          </div>
          <div className="change-reason-group">
            <div className="field">
              <label htmlFor="reason">
                变更理由 <span className="required-text">必填</span>
              </label>
              <textarea
                id="reason"
                ref={reasonRef}
                value={draft.reason}
                maxLength={500}
                rows={2}
                required
                aria-describedby="reason-help"
                placeholder="为什么作出此次修改？至少3个字符"
                onChange={(event) => {
                  setDraft({ ...draft, reason: event.target.value });
                }}
              />
              <p id="reason-help" className="field-hint">
                写入不可变的变更记录，说明本次判断依据。
              </p>
            </div>
            <div className="field">
              <label htmlFor="evidenceNote">新证据说明</label>
              <textarea
                id="evidenceNote"
                value={draft.evidenceNote}
                maxLength={2000}
                rows={3}
                aria-describedby="evidence-help"
                placeholder="测试时间、范围、结果及可追溯来源"
                onChange={(event) => {
                  setDraft({ ...draft, evidenceNote: event.target.value });
                }}
              />
              <p id="evidence-help" className="field-hint">
                新增“已通过”结论时必填，至少8个字符。历史失败记录不会移除。
              </p>
            </div>
          </div>
        </fieldset>
        {conflict && (
          <section
            className="conflict-panel"
            data-testid="conflict-panel"
            aria-label="版本冲突对照"
          >
            <h3>
              <GitCompareArrowsIcon aria-hidden="true" />
              {reviewed
                ? "已读取最新版本，草稿仍保留"
                : "版本已变化，尚未覆盖任何内容"}
            </h3>
            <p>
              服务器 v{conflict.version}{" "}
              与当前草稿逐项对照。读取最新只更新版本基准，不替换你的输入。
            </p>
            <div className="conflict-table">
              <div className="conflict-table-head">
                <span>字段</span>
                <span>服务器最新</span>
                <span>当前草稿</span>
              </div>
              {editableFields.map((key) => (
                <div
                  className={
                    draft[key] === conflict[key] ? undefined : "has-change"
                  }
                  key={key}
                >
                  <span>{fieldLabels[key]}</span>
                  <span>{displayField(key, conflict[key])}</span>
                  <span>{displayField(key, draft[key])}</span>
                </div>
              ))}
            </div>
            <Button
              variant="outline"
              onClick={() => {
                void loadLatest();
              }}
              disabled={loadingLatest || pending}
              data-testid="load-latest"
            >
              <RefreshCwIcon aria-hidden="true" />
              {loadingLatest ? "正在读取…" : loadLatestLabel}
            </Button>
            {reviewed && (
              <p className="conflict-ready">
                请核对上方差异。确认后点击底部“确认重试保存”，提交当前草稿。
              </p>
            )}
          </section>
        )}
        {error && (
          <div className="notice notice-error" role="alert">
            <AlertTriangleIcon aria-hidden="true" />
            <div>
              <strong>未完成保存，输入已保留</strong>
              <p>{error}</p>
            </div>
          </div>
        )}
      </form>
    ) : null;

  const renderOverview = () => (
    <>
      <section className="detail-progress" aria-label="三个独立阶段">
        <div>
          <span>01 实现</span>
          <HardwareStatus value={current.implementation} implementation />
        </div>
        <div>
          <span>02 单机测试</span>
          <HardwareStatus value={current.singleTest} />
        </div>
        <div>
          <span>03 多机测试</span>
          <HardwareStatus value={current.multiTest} />
        </div>
      </section>
      {current.blocker && (
        <section className="detail-blocker">
          <h3>
            <AlertTriangleIcon aria-hidden="true" />
            当前阻塞
          </h3>
          <p>{current.blocker}</p>
        </section>
      )}
      <section className="detail-next">
        <div>
          <h3>下一步</h3>
          <p>{current.nextAction || "尚未记录下一步"}</p>
        </div>
        <div>
          <span>负责人</span>
          <strong>{current.owner || "未指定"}</strong>
        </div>
      </section>
      {!readOnly && (
        <Button
          onClick={beginEditing}
          disabled={query.isPending || query.isError}
          data-testid="edit-progress"
          variant="outline"
        >
          <PencilLineIcon aria-hidden="true" />
          编辑研发进度
        </Button>
      )}
    </>
  );

  const renderEvidence = () => (
    <section className="evidence-section">
      <div className="detail-tabs" role="tablist" aria-label="证据与变更记录">
        <button
          type="button"
          role="tab"
          id="evidence-tab"
          aria-selected={tab === "evidence"}
          aria-controls="evidence-panel"
          tabIndex={tab === "evidence" ? 0 : -1}
          onClick={() => {
            setTab("evidence");
          }}
          onKeyDown={(event) => {
            if (event.key === "ArrowRight" || event.key === "ArrowLeft") {
              setTab("history");
              document
                .querySelector<HTMLButtonElement>("#history-tab")
                ?.focus();
            }
          }}
        >
          <FileTextIcon aria-hidden="true" />
          证据 <span>{current.evidence.length}</span>
        </button>
        <button
          type="button"
          role="tab"
          id="history-tab"
          aria-selected={tab === "history"}
          aria-controls="history-panel"
          tabIndex={tab === "history" ? 0 : -1}
          onClick={() => {
            setTab("history");
          }}
          onKeyDown={(event) => {
            if (event.key === "ArrowRight" || event.key === "ArrowLeft") {
              setTab("evidence");
              document
                .querySelector<HTMLButtonElement>("#evidence-tab")
                ?.focus();
            }
          }}
        >
          <HistoryIcon aria-hidden="true" />
          人工变更 <span>{query.data?.history.length ?? 0}</span>
        </button>
      </div>
      <div
        id="evidence-panel"
        role="tabpanel"
        aria-labelledby="evidence-tab"
        hidden={tab !== "evidence"}
        tabIndex={0}
      >
        <p className="evidence-boundary">
          保留证据的时间与验证范围；局部成功和后续失败并列记录，不代表完整通过。
        </p>
        <div className="evidence-list">
          {current.evidence.length ? (
            current.evidence.map((entry) => (
              <article key={entry.id} className="evidence-entry">
                <div className="evidence-entry-heading">
                  <span className="evidence-kind">
                    {evidenceLabels[entry.kind]}
                  </span>
                  <time>
                    {entry.occurredAt === null
                      ? "时间未标明"
                      : formatTime(entry.occurredAt)}
                  </time>
                </div>
                <h4>{entry.title}</h4>
                <p>{entry.summary}</p>
                <Source source={entry.source} />
              </article>
            ))
          ) : (
            <p className="empty-detail">尚无证据记录，不据此推断通过。</p>
          )}
        </div>
        <div className="inventory-source">
          <span>原始清单来源</span>
          <Source source={current.source} />
        </div>
      </div>
      <div
        id="history-panel"
        role="tabpanel"
        aria-labelledby="history-tab"
        hidden={tab !== "history"}
        tabIndex={0}
      >
        {(query.data?.history.length ?? 0) > 0 ? (
          (query.data?.history ?? []).map((entry) => (
            <AuditRecord key={entry.id} entry={entry} />
          ))
        ) : (
          <div className="empty-detail">
            <Clock3Icon aria-hidden="true" />
            <p>暂无人工变更记录</p>
            <span>首次清单导入不冒充人工活动。</span>
          </div>
        )}
      </div>
    </section>
  );

  const saveLabel = conflict && reviewed ? "确认重试保存" : "保存变更";

  const renderFooter = () => (
    <footer className="sheet-footer">
      {draft ? (
        <>
          <span className="draft-indicator">草稿保留在当前页面</span>
          <div className="inline-actions">
            <Button
              variant="outline"
              disabled={pending}
              onClick={() => {
                if (isDirty(draft, base)) {
                  setDiscard(true);
                } else {
                  setDraft(null);
                }
              }}
            >
              取消编辑
            </Button>
            {!readOnly && (
              <Button
                type="submit"
                form="progress-form"
                disabled={
                  pending || loadingLatest || (conflict !== null && !reviewed)
                }
                data-testid={
                  conflict && reviewed ? "retry-save" : "save-progress"
                }
              >
                <SaveIcon aria-hidden="true" />
                {pending ? "正在保存…" : saveLabel}
              </Button>
            )}
          </div>
        </>
      ) : (
        <>
          <span className="field-hint">只记录研发进度，不触发硬件动作</span>
          <Button onClick={close} variant="outline">
            完成查看
            <ArrowRightIcon aria-hidden="true" />
          </Button>
        </>
      )}
    </footer>
  );

  const renderInventoryContext = () => (
    <>
      {readOnly && (
        <div className="notice notice-warning" data-testid="archived-readonly">
          <FileTextIcon aria-hidden="true" />
          <div>
            <strong>历史归档 · 只读</strong>
            <p>
              此记录不属于现行设备进度。原状态与证据保留供追溯，不会继承到新用途。
              {draft !== null && "当前草稿已保留，但不能再提交。"}
            </p>
          </div>
        </div>
      )}
      {current.inventoryNote !== "" && (
        <section className="inventory-note">
          <h3>源清单说明</h3>
          <p>{current.inventoryNote}</p>
        </section>
      )}
    </>
  );

  const renderSystemHistory = () => (
    <InventoryChanges changes={query.data?.inventoryHistory ?? []} />
  );

  return (
    <Sheet
      open={active}
      onClose={close}
      title={current.name}
      description={`${current.model || "型号待确认"} · ${current.category}`}
      finalFocus={finalFocus}
    >
      <div className="sheet-scroll">
        {renderInventoryContext()}
        {discard && (
          <div
            className="notice discard-notice"
            role="alert"
            tabIndex={-1}
            ref={discardRef}
          >
            <div>
              <strong>有未保存的修改</strong>
              <p>继续编辑，或明确放弃此份草稿后关闭。</p>
              <div className="inline-actions">
                <Button
                  variant="outline"
                  onClick={() => {
                    setDiscard(false);
                  }}
                >
                  继续编辑
                </Button>
                <Button variant="destructive" onClick={onClose}>
                  放弃草稿并关闭
                </Button>
              </div>
            </div>
          </div>
        )}
        {query.isError && (
          <div className="notice notice-error" role="alert">
            <AlertTriangleIcon aria-hidden="true" />
            <div>
              <strong>详情更新失败</strong>
              <p>
                {query.error instanceof ApiError
                  ? query.error.message
                  : "详情数据暂时不可用。"}
              </p>
              <Button
                variant="outline"
                onClick={() => {
                  void query.refetch();
                }}
              >
                重试读取
              </Button>
            </div>
          </div>
        )}
        {saved && (
          <output className="notice notice-success">
            <CheckCheckIcon aria-hidden="true" />
            <span>{saved}</span>
          </output>
        )}
        <div className="detail-facts">
          <div>
            <span>数量</span>
            <strong>{current.quantityLabel || "待确认"}</strong>
          </div>
          <div>
            <span>总线</span>
            <strong className="mono">{current.bus || "未标明"}</strong>
          </div>
          <div>
            <span>协议</span>
            <strong>{current.protocol || "未标明"}</strong>
          </div>
          <div>
            <span>安装位置</span>
            <strong>{current.location || "未标明"}</strong>
          </div>
        </div>
        <div className="detail-version">
          <span>
            服务端 v{current.version} · 更新于 {formatTime(current.updatedAt)}
          </span>
          <span>{query.isFetching ? "正在同步…" : "15秒轮询"}</span>
        </div>
        {draft ? renderEditor() : renderOverview()}
        {renderEvidence()}
        {renderSystemHistory()}
      </div>
      {renderFooter()}
    </Sheet>
  );
};
