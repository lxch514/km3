import type {
  HardwarePatch,
  HardwareRecord,
} from "@driver-dashboard/api/hardware";

export interface HardwareFilters {
  search: string;
  category: string;
  trackingGroup: string;
  bus: string;
  implementation: string;
  single: string;
  multi: string;
  blocked: boolean;
}

const matchesField = (actual: string, selected: string) =>
  selected === "" || actual === selected;

export const filterHardware = (
  items: HardwareRecord[],
  filters: HardwareFilters
) => {
  const term = filters.search.trim().toLocaleLowerCase();

  return items.filter((item) => {
    const fieldMatches =
      matchesField(item.category, filters.category) &&
      matchesField(item.trackingGroup, filters.trackingGroup) &&
      matchesField(item.bus, filters.bus) &&
      matchesField(item.implementation, filters.implementation) &&
      matchesField(item.singleTest, filters.single) &&
      matchesField(item.multiTest, filters.multi);

    const hasBlocker = !filters.blocked || item.blocker.trim() !== "";

    const textMatches =
      term === "" ||
      [
        item.name,
        item.model,
        item.category,
        item.bus,
        item.protocol,
        item.location,
        item.owner,
        item.blocker,
        item.nextAction,
        item.inventoryNote,
      ].some((value) => value.toLocaleLowerCase().includes(term));

    return fieldMatches && hasBlocker && textMatches;
  });
};

export const summarizeHardware = (items: HardwareRecord[]) => ({
  total: items.length,
  implementation: items.filter((item) => item.implementation !== "not_started")
    .length,
  single: items.filter((item) => item.singleTest === "partial").length,
  multi: items.filter((item) => item.multiTest === "not_tested").length,
});

export const createDraft = (item: HardwareRecord): HardwarePatch => ({
  version: item.version,
  implementation: item.implementation,
  singleTest: item.singleTest,
  multiTest: item.multiTest,
  owner: item.owner,
  blocker: item.blocker,
  nextAction: item.nextAction,
  reason: "",
  evidenceNote: "",
});

export const rebaseDraft = (
  draft: HardwarePatch,
  latest: HardwareRecord
): HardwarePatch => ({ ...draft, version: latest.version });

export const needsEvidence = (draft: HardwarePatch, base: HardwareRecord) =>
  (draft.singleTest === "passed" && base.singleTest !== "passed") ||
  (draft.multiTest === "passed" && base.multiTest !== "passed");
