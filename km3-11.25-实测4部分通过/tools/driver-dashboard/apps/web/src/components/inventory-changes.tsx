import { FileClockIcon } from "lucide-react";

import type { InventoryChange } from "@driver-dashboard/api/hardware";

import { HardwareStatus } from "#src/components/hardware-status.tsx";
import { formatTime } from "#src/lib/hardware-view.ts";

const changeLabels = {
  added: "纳入清单",
  source_updated: "源清单更新",
  archived: "移入历史归档",
  reactivated: "恢复为现行对象",
};

const sourceFields = [
  "name",
  "model",
  "bus",
  "quantityLabel",
  "source",
] as const;

const sourceLabels = {
  name: "用途",
  model: "型号",
  bus: "总线",
  quantityLabel: "数量原文",
  source: "清单来源",
};

export const InventoryChanges = ({
  changes,
}: {
  changes: InventoryChange[];
}) => (
  <details className="inventory-changes" data-testid="inventory-history">
    <summary>
      <FileClockIcon aria-hidden="true" />
      清单系统变更<span>{changes.length}</span>
    </summary>
    <p className="field-hint">
      由版本化清单同步产生，不是人员编辑，也不代表测试通过。
    </p>
    {changes.length === 0 ? (
      <p className="empty-detail">暂无清单系统变更记录</p>
    ) : (
      changes.map((change) => (
        <article className="inventory-change" key={change.id}>
          <div className="audit-meta">
            <strong>{changeLabels[change.kind]}</strong>
            <time>
              清单 v{change.revision} · {formatTime(change.at)}
            </time>
          </div>
          <p>{change.preservation}</p>
          <dl className="inventory-change-fields">
            {sourceFields.flatMap((field) => {
              if (
                change.before !== null &&
                change.before[field] === change.after[field]
              ) {
                return [];
              }

              return (
                <div key={field}>
                  <dt>{sourceLabels[field]}</dt>
                  <dd>
                    {change.before !== null && (
                      <span className="inventory-before">
                        {change.before[field] || "未标明"} →{" "}
                      </span>
                    )}
                    {change.after[field] || "未标明"}
                  </dd>
                </div>
              );
            })}
          </dl>
          {change.previousStatus !== null && (
            <div className="inventory-previous">
              <span>原记录 v{change.previousStatus.version}</span>
              <HardwareStatus
                value={change.previousStatus.implementation}
                implementation
              />
              <HardwareStatus value={change.previousStatus.singleTest} />
              <HardwareStatus value={change.previousStatus.multiTest} />
            </div>
          )}
          <p className="source-path">来源 SHA256：{change.sourceSha256}</p>
        </article>
      ))
    )}
  </details>
);
