import {
  implementationSchema,
  testStatusSchema,
} from "@driver-dashboard/api/hardware";
import type { HardwareRecord } from "@driver-dashboard/api/hardware";

export const implementationLabels: Record<
  HardwareRecord["implementation"],
  string
> = { not_started: "未开始", partial: "部分实现", implemented: "已实现" };

export const testLabels: Record<HardwareRecord["singleTest"], string> = {
  not_tested: "待验证",
  partial: "部分验证",
  passed: "已通过",
  failed: "未通过",
  not_applicable: "不适用",
};

export const formatTime = (value: string) => {
  const date = new Date(value);

  return Number.isNaN(date.getTime())
    ? value
    : new Intl.DateTimeFormat("zh-CN", {
        month: "2-digit",
        day: "2-digit",
        hour: "2-digit",
        minute: "2-digit",
        hour12: false,
      }).format(date);
};

export const stageLabel = (
  field: "implementation" | "singleTest" | "multiTest",
  value: string
) => {
  if (field === "implementation") {
    const parsed = implementationSchema.safeParse(value);

    return parsed.success ? implementationLabels[parsed.data] : value;
  }

  const parsed = testStatusSchema.safeParse(value);

  return parsed.success ? testLabels[parsed.data] : value;
};
