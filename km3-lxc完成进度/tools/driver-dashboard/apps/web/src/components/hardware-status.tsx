import {
  CheckIcon,
  CircleDashedIcon,
  CircleDotIcon,
  MinusIcon,
  XIcon,
} from "lucide-react";

import type { HardwareRecord } from "@driver-dashboard/api/hardware";

import { stageLabel } from "#src/lib/hardware-view.ts";

const statusIcons = {
  implemented: CheckIcon,
  passed: CheckIcon,
  partial: CircleDotIcon,
  failed: XIcon,
  not_applicable: MinusIcon,
  not_started: CircleDashedIcon,
  not_tested: CircleDashedIcon,
};

export const HardwareStatus = ({
  value,
  implementation = false,
}: {
  value: HardwareRecord["implementation"] | HardwareRecord["singleTest"];
  implementation?: boolean;
}) => {
  const label = stageLabel(
    implementation ? "implementation" : "singleTest",
    value
  );

  const Icon = statusIcons[value];

  return (
    <span className="hardware-status" data-status={value}>
      <Icon aria-hidden="true" />
      {label}
    </span>
  );
};
