import { describe, expect, it } from "vite-plus/test";

import type { HardwareRecord } from "@driver-dashboard/api/hardware";

import {
  createDraft,
  filterHardware,
  needsEvidence,
  rebaseDraft,
  summarizeHardware,
} from "./hardware-model.ts";

const record: HardwareRecord = {
  id: "test-hardware",
  name: "测试用途",
  model: "MODEL-A",
  category: "测试分类",
  quantity: null,
  quantityUnit: "",
  quantityLabel: "待确认",
  bus: "can-2",
  protocol: "CANopen",
  location: "台架",
  parentId: null,
  implementation: "partial",
  singleTest: "partial",
  multiTest: "not_tested",
  blocker: "待确认带载边界",
  nextAction: "取得验证证据",
  owner: "",
  evidence: [],
  source: "test-contract",
  archived: false,
  inventoryNote: "位置仍待确认",
  trackingGroup: "direct",
  version: 1,
  updatedAt: "2026-11-04T00:00:00.000Z",
};

describe("硬件工作区的独立阶段和共享编辑", () => {
  it("用途统计不合计库存或合并相同型号", () => {
    const second = {
      ...record,
      id: "second-use",
      implementation: "not_started" as const,
      singleTest: "not_tested" as const,
    };

    expect(summarizeHardware([record, second])).toStrictEqual({
      total: 2,
      implementation: 1,
      single: 1,
      multi: 2,
    });
  });

  it("搜索、类别、总线和阻塞条件取交集，不修改原记录", () => {
    const filters = {
      search: "model-a",
      category: "测试分类",
      trackingGroup: "direct",
      bus: "can-2",
      implementation: "partial",
      single: "",
      multi: "not_tested",
      blocked: true,
    };

    expect(filterHardware([record], filters)).toStrictEqual([record]);
    expect(filterHardware([record], { ...filters, bus: "USB" })).toStrictEqual(
      []
    );
    expect(filterHardware([{ ...record, blocker: "" }], filters)).toStrictEqual(
      []
    );
    expect(record.owner).toBe("");
  });

  it("连接分组取交集且源清单说明可搜索", () => {
    const filters = {
      search: "model-a",
      category: "测试分类",
      trackingGroup: "direct",
      bus: "can-2",
      implementation: "partial",
      single: "",
      multi: "not_tested",
      blocked: true,
    };

    expect(
      filterHardware([record], { ...filters, trackingGroup: "indirect" })
    ).toStrictEqual([]);
    expect(
      filterHardware([record], { ...filters, search: "位置仍待确认" })
    ).toStrictEqual([record]);
  });

  it("409读取最新只更新版本，保留每一项输入和证据理由", () => {
    const draft = {
      ...createDraft(record),
      owner: "实际负责人",
      nextAction: "当前页面未保存下一步",
      reason: "保留本轮草稿",
      evidenceNote: "新的范围说明",
      multiTest: "failed" as const,
    };

    const latest = {
      ...record,
      version: 9,
      nextAction: "另一会话已保存内容",
      owner: "另一负责人",
    };

    expect(rebaseDraft(draft, latest)).toStrictEqual({ ...draft, version: 9 });
    expect(draft.version).toBe(1);
  });

  it("新通过需要证据但不强制实现先通过，既有通过不重复要求", () => {
    const base = { ...record, implementation: "not_started" as const };
    expect(
      needsEvidence({ ...createDraft(base), singleTest: "passed" }, base)
    ).toBeTruthy();
    expect(
      needsEvidence({ ...createDraft(base), multiTest: "passed" }, base)
    ).toBeTruthy();
    const passed = { ...base, singleTest: "passed" as const };
    expect(needsEvidence(createDraft(passed), passed)).toBeFalsy();
    expect(
      needsEvidence(
        { ...createDraft(base), implementation: "implemented" },
        base
      )
    ).toBeFalsy();
  });
});
