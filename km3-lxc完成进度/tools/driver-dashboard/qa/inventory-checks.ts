import assert from "node:assert/strict";

import type { HardwareRecord, ModuleReference } from "./contracts.ts";
import type { SourceRow } from "./inventory.ts";

const source = (line: number) =>
  `docs/KM3硬件设备清单.csv:${line} (A${line}:E${line})`;

export const verifyTrackedRows = (
  items: HardwareRecord[],
  oracle: SourceRow[]
): void => {
  assert.equal(items.length, 46);
  assert.equal(new Set(items.map((item) => item.id)).size, 46);
  assert.deepEqual(
    [
      items.filter((item) => item.trackingGroup === "direct").length,
      items.filter((item) => item.trackingGroup === "indirect").length,
    ],
    [16, 30]
  );
  assert.equal(
    items.filter((item) => item.implementation === "partial").length,
    1
  );
  assert.equal(
    items.find((item) => item.implementation === "partial")?.id,
    "l7p-climb-driver"
  );
  assert.equal(
    items.filter((item) => item.implementation === "not_started").length,
    45
  );
  assert.ok(
    items.every(
      (item) =>
        item.singleTest === "not_tested" && item.multiTest === "not_tested"
    )
  );
  assert.ok(
    items.every(
      (item) =>
        !item.archived && item.owner === "" && !("driverApplicable" in item)
    )
  );

  for (const row of oracle) {
    const item = items.find((record) => record.source === source(row.line));
    assert.ok(item, `缺少独立CSV进度行${row.line}`);
    assert.deepEqual(
      [item.name, item.model, item.quantityLabel],
      [row.name, row.model, row.quantityLabel]
    );
    assert.equal(item.trackingGroup, row.line < 30 ? "direct" : "indirect");
    assert.equal(item.bus.toLowerCase(), row.connection.toLowerCase());
    assert.ok(
      item.parentId === null ||
        items.some((parent) => parent.id === item.parentId)
    );

    const evidence = item.evidence.find(
      (entry) => entry.kind === "inventory" && entry.source === item.source
    );

    assert.ok(evidence, `CSV第${row.line}行必须保留清单证据`);

    const cells = [
      row.name,
      row.model,
      row.quantityLabel,
      row.connection,
      row.note,
    ];

    for (const [index, cell] of cells.entries()) {
      assert.ok(
        evidence.summary.includes(
          `${String.fromCodePoint(65 + index)}${row.line}=${JSON.stringify(cell)}`
        ),
        `源CSV第${row.line}行第${index + 1}格不能改写`
      );
    }
  }

  const cameras = items.filter((item) => /^USB 摄像头_[1-6]$/u.test(item.name));
  assert.equal(cameras.length, 6);
  assert.ok(
    cameras.every(
      (item) =>
        item.model === "" && item.quantity === null && item.quantityLabel === ""
    )
  );
};

export const verifyModuleRows = (
  modules: ModuleReference[],
  items: HardwareRecord[],
  oracle: SourceRow[]
): void => {
  assert.equal(modules.length, 5);

  for (const row of oracle) {
    const module = modules.find((record) => record.source === source(row.line));
    assert.ok(module, `缺少独立CSV模块参考行${row.line}`);
    assert.deepEqual(
      Object.keys(module).toSorted(),
      [
        "id",
        "name",
        "model",
        "quantityLabel",
        "connection",
        "note",
        "source",
      ].toSorted()
    );
    assert.deepEqual(
      [
        module.name,
        module.model,
        module.quantityLabel,
        module.connection,
        module.note,
      ],
      [row.name, row.model, row.quantityLabel, row.connection, row.note]
    );
    assert.ok(
      !items.some(
        (item) => item.id === module.id || item.source === module.source
      ),
      "模块参考不能进入硬件进度或统计"
    );
  }
};
