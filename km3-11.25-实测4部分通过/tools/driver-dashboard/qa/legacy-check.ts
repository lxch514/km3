import assert from "node:assert/strict";

import { expect } from "@playwright/test";
import type { Browser } from "@playwright/test";

import {
  closeDetail,
  getDetail,
  login,
  openDetail,
  readList,
  screenshotState,
} from "./browser.ts";
import { errorResponse, patchBody } from "./contracts.ts";
import { AcceptanceStack } from "./stack.ts";

export const verifyLegacyArchive = async (
  browser: Browser,
  shots: string | null
): Promise<void> => {
  const legacy = new AcceptanceStack();

  const context = await browser.newContext({
    viewport: { width: 1440, height: 900 },
    locale: "zh-CN",
    serviceWorkers: "block",
  });

  try {
    await legacy.start(true);
    const [account] = legacy.accounts;
    assert.ok(account);
    const page = await context.newPage();
    await login(page, legacy.origin, account);
    const active = await readList(context, legacy.origin);
    const archived = await readList(context, legacy.origin, true);
    assert.equal(active.items.length, 46);
    assert.equal(archived.items.length, 19);
    assert.equal(archived.modules.length, 5);
    assert.ok(archived.items.every((item) => item.archived));
    const pmp = await getDetail(context, legacy.origin, "pmp4010-body-lift-a");
    assert.equal(pmp.item.archived, true);
    assert.equal(pmp.item.trackingGroup, "legacy");
    assert.deepEqual(
      [pmp.item.implementation, pmp.item.singleTest, pmp.item.multiTest],
      ["partial", "partial", "not_tested"]
    );
    assert.equal(pmp.history.length, 0, "系统清单同步不能冒充人工审计");
    assert.ok(
      pmp.inventoryHistory.some(
        (change) =>
          change.kind === "archived" &&
          change.revision === 2 &&
          change.previousStatus?.singleTest === "partial"
      )
    );

    const summaries = pmp.item.evidence
      .map((entry) => `${entry.title} ${entry.summary}`)
      .join("\n");

    assert.match(summaries, /97/u);
    assert.match(summaries, /90/u);
    assert.match(summaries, /(?:小步|小角|双向|正向)/u);
    assert.match(summaries, /10\s*mm|10毫米/iu);
    assert.match(summaries, /未到位|未跟随到目标|失败/u);
    assert.match(summaries, /松.*带|同步带/u);
    assert.match(summaries, /4台|8节点/u);

    const write = await context.request.patch(
      `${legacy.origin}/api/hardware/${pmp.item.id}`,
      {
        headers: { Origin: legacy.origin },
        data: patchBody(pmp.item, { owner: "不得写入历史归档" }),
      }
    );

    assert.equal(write.status(), 410);
    assert.equal(
      errorResponse.parse(await write.json()).error.code,
      "ARCHIVED_RECORD"
    );
    assert.deepEqual(await getDetail(context, legacy.origin, pmp.item.id), pmp);
    await page.getByTestId("scope-archived").click();
    await expect(page.getByTestId("result-count")).toHaveText("19 / 19 项用途");
    await openDetail(page, pmp.item.id);
    await expect(page.getByTestId("archived-readonly")).toBeVisible();
    await expect(page.getByTestId("edit-progress")).toHaveCount(0);
    await expect(page.getByTestId("inventory-history")).toBeVisible();
    await expect(page.getByTestId("inventory-history")).toContainText("2");

    if (shots !== null) {
      await screenshotState(
        page,
        shots,
        "desktop-1440x900-legacy-PMP-readonly"
      );
    }

    await closeDetail(page);
    await page.getByTestId("scope-active").click();
    await expect(page.getByTestId("result-count")).toHaveText("46 / 46 项用途");
  } catch (error) {
    throw new Error(
      legacy.redact(error instanceof Error ? error.message : String(error)),
      { cause: error }
    );
  } finally {
    try {
      await context.close();
    } finally {
      await legacy.stop();
    }

    assert.equal(legacy.cleanupComplete, true);
  }
};
