import type { ModuleReference } from "@driver-dashboard/api/hardware";

export const ModuleReferences = ({
  modules,
}: {
  modules: ModuleReference[];
}) => (
  <section
    className="module-references"
    id="module-references"
    data-testid="module-references"
    aria-label="接口模块参考"
  >
    <p className="field-hint">
      接口模块仅供查阅规格与连接关系，不是设备进度对象，不计入实现或测试统计。
    </p>
    <div className="module-reference-list">
      {modules.map((module) => (
        <article
          key={module.id}
          data-testid={`module-reference-${module.id}`}
          className="module-reference"
        >
          <div className="module-reference-heading">
            <h4>{module.name}</h4>
            <span className="quantity-cell">{module.quantityLabel}</span>
          </div>
          <p className="model-text">{module.model || "型号未标明"}</p>
          <dl>
            <div>
              <dt>连接</dt>
              <dd>{module.connection || "未标明"}</dd>
            </div>
            {module.note !== "" && (
              <div>
                <dt>清单说明</dt>
                <dd>{module.note}</dd>
              </div>
            )}
          </dl>
          <p className="source-path">{module.source}</p>
        </article>
      ))}
    </div>
  </section>
);
