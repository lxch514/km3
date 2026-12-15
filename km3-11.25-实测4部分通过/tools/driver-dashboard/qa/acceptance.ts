import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { mkdir, writeFile } from "node:fs/promises";
import path from "node:path";

import { chromium, expect } from "@playwright/test";
import type {
  Browser,
  BrowserContext,
  LaunchOptions,
  Page,
} from "@playwright/test";

import {
  closeDetail,
  edit,
  focusTrapAndEscape,
  getDetail,
  list,
  readList,
  login,
  noOverflow,
  openDetail,
  screenshotState,
  session,
} from "./browser.ts";
import { conflictResponse, patchBody, patchResponse } from "./contracts.ts";
import type { HardwareRecord, HardwarePatch } from "./contracts.ts";
import { verifyTrackedRows, verifyModuleRows } from "./inventory-checks.ts";
import { verifyInventorySource } from "./inventory.ts";
import { verifyLegacyArchive } from "./legacy-check.ts";
import { anonymousSecurity, authenticatedOrigin } from "./security.ts";
import { AcceptanceStack, projectRoot } from "./stack.ts";

const checkExpect = expect.configure({ timeout: 12_000 });
const stack = new AcceptanceStack();
const startedAt = new Date().toISOString();
const artifacts = path.join(projectRoot, "qa/artifacts");
const shots = path.join(artifacts, "shots");
const withShots = process.argv.includes("--screenshots");

const checks: {
  id: string;
  status: "passed" | "failed";
  durationMs: number;
  error?: string;
}[] = [];

const browserErrors: string[] = [];
let browser: Browser | undefined;
let desktop: BrowserContext;
let mobile: BrowserContext;
let sameAccount: BrowserContext;
let anonymous: BrowserContext;
let pc: Page;
let phone: Page;
let baseline: HardwareRecord[] = [];
let inventoryOracle: Awaited<ReturnType<typeof verifyInventorySource>>;
let runFinished = false;

const check = async (
  id: string,
  action: () => Promise<void>
): Promise<void> => {
  const started = Date.now();

  try {
    await action();
    checks.push({ id, status: "passed", durationMs: Date.now() - started });
    console.log(JSON.stringify({ check: id, status: "passed" }));
  } catch (error) {
    const text = stack.redact(
      error instanceof Error ? error.message : String(error)
    );

    checks.push({
      id,
      status: "failed",
      durationMs: Date.now() - started,
      error: text,
    });
    console.log(JSON.stringify({ check: id, status: "failed", error: text }));
  }
};

const critical = async (
  id: string,
  action: () => Promise<void>
): Promise<void> => {
  await check(id, action);

  if (checks.at(-1)?.status !== "passed") {
    throw new Error(`关键前置失败：${id}`);
  }
};

const fresh = async (page: Page): Promise<void> => {
  await page.unrouteAll({ behavior: "wait" });
  await page.goto(`${stack.origin}/hardware`);
  await checkExpect(page.getByTestId("hardware-search")).toBeVisible();
};

const patch = async (
  context: BrowserContext,
  row: HardwareRecord,
  overrides: Partial<HardwarePatch>
) =>
  await context.request.patch(`${stack.origin}/api/hardware/${row.id}`, {
    headers: { Origin: stack.origin },
    data: patchBody(row, overrides),
  });

const savedNotice = (page: Page) =>
  page.getByRole("status").filter({ hasText: "已保存至共享台账" });

const recordById = (rows: HardwareRecord[], id: string): HardwareRecord => {
  const row = rows.find((item) => item.id === id);
  assert.ok(row, `清单缺少用途${id}`);

  return row;
};

const screenshotBaseline = async (
  page: Page,
  mobileView: boolean
): Promise<void> => {
  await fresh(page);
  const prefix = mobileView ? "mobile-390x844" : "desktop-1440x900";
  await page.evaluate(() => {
    window.scrollTo(0, 0);
  });
  await noOverflow(page, `${prefix}主台账`);

  if (withShots) {
    await screenshotState(page, shots, `${prefix}-main`);
  }

  await openDetail(page, "pmmp4010b-body-lift-front-left", mobileView);
  await checkExpect(page.getByTestId("edit-progress")).toBeEnabled();
  await noOverflow(page, `${prefix}证据详情`);

  if (withShots) {
    await screenshotState(page, shots, `${prefix}-detail`);
  }

  await edit(page);
  await noOverflow(page, `${prefix}编辑表单`);

  if (withShots) {
    await screenshotState(page, shots, `${prefix}-edit`);
  }

  await closeDetail(page);
};

const interrupt = new AbortController();

const onSignal = () => {
  interrupt.abort();
};

process.once("SIGINT", onSignal);

process.once("SIGTERM", onSignal);

// A signal closes the browser, which interrupts pending Playwright calls; finally
// still owns all child-process groups and temporary files.
interrupt.signal.addEventListener(
  "abort",
  () => {
    void browser?.close();
  },
  { once: true }
);

await mkdir(artifacts, { recursive: true });

if (withShots) {
  await mkdir(shots, { recursive: true });
}

try {
  await critical("source-inventory-oracle", async () => {
    inventoryOracle = await verifyInventorySource(
      path.resolve(projectRoot, "../../docs/KM3硬件设备清单.csv")
    );
  });
  await critical("isolated-real-stack-and-cli", async () => {
    await stack.start();
  });
  await critical("chromium-and-independent-contexts", async () => {
    const launchOptions: LaunchOptions = {
      headless: true,
      args: ["--use-mock-keychain", "--password-store=basic"],
    };

    const executable = process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE;

    if (executable !== undefined && executable !== "") {
      launchOptions.executablePath = executable;
    }

    browser = await chromium.launch(launchOptions);
    desktop = await browser.newContext({
      viewport: { width: 1440, height: 900 },
      locale: "zh-CN",
      serviceWorkers: "block",
    });
    mobile = await browser.newContext({
      viewport: { width: 390, height: 844 },
      isMobile: true,
      hasTouch: true,
      deviceScaleFactor: 1,
      locale: "zh-CN",
      serviceWorkers: "block",
    });
    sameAccount = await browser.newContext({
      viewport: { width: 1440, height: 900 },
      locale: "zh-CN",
      serviceWorkers: "block",
    });
    anonymous = await browser.newContext({
      viewport: { width: 1440, height: 900 },
      serviceWorkers: "block",
    });
    pc = await desktop.newPage();
    phone = await mobile.newPage();

    for (const page of [pc, phone]) {
      page.on("pageerror", (error) =>
        browserErrors.push(stack.redact(error.message))
      );
    }
  });
  await check("anonymous-api-signup-and-auth-origin-rejection", async () => {
    await anonymousSecurity(anonymous, stack);
  });
  await critical("real-same-origin-browser-logins", async () => {
    assert.ok(stack.accounts[0] && stack.accounts[1]);
    await login(pc, stack.origin, stack.accounts[0]);
    await login(phone, stack.origin, stack.accounts[1]);
    const third = await sameAccount.newPage();
    await login(third, stack.origin, stack.accounts[0]);
    await third.close();
    const a = await session(desktop, stack.origin);
    const b = await session(mobile, stack.origin);
    const c = await session(sameAccount, stack.origin);
    assert.notEqual(a.id, b.id, "不同CLI账号必须保持身份隔离");
    assert.equal(a.id, c.id, "同账号第二上下文应是相同用户");
    assert.notEqual(
      a.sessionId,
      c.sessionId,
      "同账号第二上下文应使用独立真实会话"
    );
    assert.equal(a.email, stack.accounts[0].email);
    assert.equal(b.email, stack.accounts[1].email);
  });
  await check(
    "46-tracked-source-statistics-and-5-readonly-modules",
    async () => {
      const response = await readList(desktop, stack.origin);
      baseline = response.items;
      assert.equal(response.snapshot.revision, 2);
      assert.equal(
        response.snapshot.sourceSha256,
        inventoryOracle.sourceSha256
      );
      verifyTrackedRows(baseline, inventoryOracle.items);
      verifyModuleRows(response.modules, baseline, inventoryOracle.modules);

      const excludedSources = new Set(
        inventoryOracle.excluded.map(
          (row) =>
            `docs/KM3硬件设备清单.csv:${String(row.line)} (A${String(row.line)}:E${String(row.line)})`
        )
      );

      assert.ok(baseline.every((item) => !excludedSources.has(item.source)));
      const archived = await readList(desktop, stack.origin, true);
      assert.equal(
        archived.items.length,
        0,
        "fresh v2没有旧清单，不伪造19条归档"
      );
      assert.deepEqual(archived.modules, response.modules);

      const stats = [
        ["stat-total", 46],
        ["stat-implementation", 1],
        ["stat-single", 0],
        ["stat-multi", 46],
      ] as const;

      await Promise.all(
        stats.map(async ([testid, count]) => {
          await checkExpect(pc.getByTestId(testid)).toHaveText(
            new RegExp(`^${String(count)}\\s*项$`, "u")
          );
        })
      );
      assert.deepEqual(
        await list(mobile, stack.origin),
        baseline,
        "不同账号共享46进度行，不是per-user rows"
      );
      assert.deepEqual(await list(sameAccount, stack.origin), baseline);
      await pc.getByTestId("modules-toggle").click();
      await checkExpect(pc.getByTestId("module-references")).toBeVisible();

      await Promise.all(
        response.modules.map(async (module) => {
          const reference = pc.getByTestId(`module-reference-${module.id}`);
          await checkExpect(reference).toContainText(module.name);
          await checkExpect(reference).toContainText(module.model);
          await checkExpect(
            reference.locator("input, textarea, select, button")
          ).toHaveCount(0);
          await checkExpect(
            reference.getByText(/实现|单机测试|多机测试|负责人|保存/u)
          ).toHaveCount(0);
        })
      );

      if (withShots) {
        await screenshotState(pc, shots, "desktop-1440x900-modules");
      }

      await phone.getByTestId("modules-toggle").click();
      await checkExpect(phone.getByTestId("module-references")).toBeVisible();
      await noOverflow(phone, "手机接口模块参考");

      if (withShots) {
        await screenshotState(phone, shots, "mobile-390x844-modules");
      }

      await checkExpect(pc.getByTestId("result-count")).toHaveText(
        "46 / 46 项用途"
      );
      await pc.getByTestId("scope-archived").click();
      await checkExpect(pc.getByTestId("result-count")).toHaveText(
        "0 / 0 项用途"
      );
      await pc.getByTestId("scope-active").click();
      await checkExpect(pc.getByTestId("result-count")).toHaveText(
        "46 / 46 项用途"
      );
    }
  );
  await check("clean-desktop-1440x900-baseline-and-overflow", async () => {
    await screenshotBaseline(pc, false);
  });
  await check("clean-mobile-390x844-baseline-and-overflow", async () => {
    await screenshotBaseline(phone, true);
  });
  await check("drawer-keyboard-focus-trap-escape-and-return", async () => {
    await fresh(pc);
    await focusTrapAndEscape(pc, "l7p-climb-driver");
    await fresh(phone);
    await focusTrapAndEscape(phone, "l7p-climb-driver", true);
  });
  await check("search-empty-reset-and-contract-filters", async () => {
    await fresh(pc);
    await pc
      .getByTestId("hardware-search")
      .fill(`验收不可能匹配${randomUUID()}`);
    await checkExpect(
      pc.getByText("没有匹配的硬件用途", { exact: true })
    ).toBeVisible();
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      "0 / 46 项用途"
    );
    await pc.getByTestId("reset-filters").click();
    await checkExpect(pc.getByTestId("hardware-search")).toHaveValue("");
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      "46 / 46 项用途"
    );
    await pc.getByRole("button", { name: "筛选", exact: true }).click();
    await pc.getByTestId("tracking-group").selectOption("direct");
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      "16 / 46 项用途"
    );
    await pc.getByTestId("tracking-group").selectOption("indirect");
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      "30 / 46 项用途"
    );
    await pc.getByTestId("reset-filters").click();
    await pc
      .getByLabel("筛选单机测试", { exact: true })
      .selectOption("partial");
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      "0 / 46 项用途"
    );
    await pc.getByTestId("reset-filters").click();
    const category = baseline[0]?.category;
    assert.ok(category !== undefined && category !== "");
    await pc.getByLabel("筛选类别", { exact: true }).selectOption(category);
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      `${String(baseline.filter((row) => row.category === category).length)} / 46 项用途`
    );
    await pc.getByTestId("reset-filters").click();
    const { bus } = recordById(baseline, "pmmp4010b-body-lift-front-left");
    await pc.getByLabel("筛选总线", { exact: true }).selectOption(bus);
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      `${String(baseline.filter((row) => row.bus === bus).length)} / 46 项用途`
    );
    await pc.getByTestId("reset-filters").click();
    await pc.getByLabel("只看阻塞", { exact: true }).check();
    await checkExpect(pc.getByTestId("result-count")).toHaveText(
      `${String(baseline.filter((row) => row.blocker.trim() !== "").length)} / 46 项用途`
    );
    await pc.getByTestId("reset-filters").click();
    await fresh(phone);
    await phone.getByTestId("hardware-search").fill("PMMP4010B");
    await checkExpect(phone.getByTestId("result-count")).toHaveText(
      "4 / 46 项用途"
    );
    await checkExpect(
      phone.getByTestId("hardware-card-pmmp4010b-body-lift-front-left")
    ).toBeVisible();
    await phone.getByTestId("reset-filters").click();
  });
  await check(
    "new-PMMP-position-records-do-not-inherit-old-group-tests",
    async () => {
      const ids = ["front-left", "front-right", "rear-left", "rear-right"].map(
        (suffix) => `pmmp4010b-body-lift-${suffix}`
      );

      await Promise.all(
        ids.map(async (id) => {
          const { item } = await getDetail(desktop, stack.origin, id);
          assert.equal(item.model, "立迈胜-PMMP4010B");
          assert.equal(item.trackingGroup, "indirect");
          assert.deepEqual(
            [item.implementation, item.singleTest, item.multiTest],
            ["not_started", "not_tested", "not_tested"]
          );
          assert.ok(
            item.evidence.every(
              (entry) => entry.kind !== "motion" && entry.kind !== "readback"
            ),
            "旧组运动/回读不能伪分配给某个新位置"
          );
        })
      );
      await fresh(pc);
      await pc.getByTestId("hardware-search").fill("PMMP4010B");
      await openDetail(pc, ids[0] ?? "");
      await checkExpect(pc.getByTestId("hardware-sheet")).toContainText(
        "立迈胜-PMMP4010B"
      );
      await closeDetail(pc);
      await checkExpect(pc.getByTestId("hardware-search")).toHaveValue(
        "PMMP4010B"
      );
      await pc.getByTestId("reset-filters").click();
    }
  );
  await check(
    "legacy-v1-fixture-upgrade-19-archive-PMP-history-readonly",
    async () => {
      assert.ok(browser);
      await verifyLegacyArchive(browser, withShots ? shots : null);
    }
  );
  await check("authenticated-mutation-origin-rejection", async () => {
    await authenticatedOrigin(desktop, stack);
  });
  await check(
    "valid-UI-save-audit-refresh-and-cross-account-readback",
    async () => {
      await fresh(pc);
      const before = await getDetail(desktop, stack.origin, "l7p-climb-driver");
      await openDetail(pc, before.item.id);
      await edit(pc);
      await pc.getByLabel("负责人", { exact: true }).fill("独立验收协作者");
      await pc
        .getByLabel("阻塞说明", { exact: true })
        .fill("临时验收数据库：仅验证保存持久化，不是硬件阻塞结论");
      await pc
        .getByLabel("下一步", { exact: true })
        .fill("临时验收下一步：刷新并由第二账号读取");
      const reason = "独立验收：真实浏览器编辑并刷新读取";
      await pc.getByLabel(/变更理由/u).fill(reason);

      const waiting = pc.waitForResponse(
        (response) =>
          response.request().method() === "PATCH" &&
          response.url().endsWith(`/api/hardware/${before.item.id}`)
      );

      await pc.getByTestId("save-progress").click();
      const response = await waiting;
      assert.equal(response.status(), 200);
      await checkExpect(savedNotice(pc)).toBeVisible();
      const after = await getDetail(desktop, stack.origin, before.item.id);
      assert.equal(after.item.version, before.item.version + 1);
      assert.equal(after.item.owner, "独立验收协作者");
      assert.equal(
        after.item.nextAction,
        "临时验收下一步：刷新并由第二账号读取"
      );
      assert.equal(after.item.implementation, before.item.implementation);
      assert.equal(after.item.singleTest, before.item.singleTest);
      assert.equal(after.item.multiTest, before.item.multiTest);
      const audit = after.history.find((entry) => entry.reason === reason);
      assert.ok(audit);
      assert.equal(audit.before.owner, before.item.owner);
      assert.equal(audit.after.owner, after.item.owner);
      assert.ok(audit.actor.trim());
      await pc.reload();
      await checkExpect(
        pc.getByTestId(`hardware-row-${before.item.id}`)
      ).toContainText("独立验收协作者");
      await phone.reload();
      await checkExpect(
        phone.getByTestId(`hardware-card-${before.item.id}`)
      ).toContainText("独立验收协作者");

      const mobileReadback = await getDetail(
        mobile,
        stack.origin,
        before.item.id
      );

      const secondReadback = await getDetail(
        sameAccount,
        stack.origin,
        before.item.id
      );

      assert.deepEqual(mobileReadback.item, after.item);
      assert.deepEqual(secondReadback.item, after.item);
    }
  );
  await check(
    "server-restart-persists-edit-and-idempotent-46-seed",
    async () => {
      const before = await getDetail(desktop, stack.origin, "l7p-climb-driver");
      await stack.restart();
      assert.deepEqual(
        await getDetail(desktop, stack.origin, before.item.id),
        before,
        "重启不能用种子覆盖编辑或审计"
      );
      const rowsAfterRestart = await list(mobile, stack.origin);
      assert.equal(rowsAfterRestart.length, 46);
    }
  );
  await check(
    "API-invalid-passed-without-evidence-and-reason-rejected",
    async () => {
      const before = await getDetail(
        desktop,
        stack.origin,
        "water-pressure-transmitter"
      );

      const invalidWrites: Partial<HardwarePatch>[] = [
        { singleTest: "passed", evidenceNote: "" },
        { multiTest: "passed", evidenceNote: "太短" },
        { reason: "" },
      ];

      const responses = await Promise.all(
        invalidWrites.map(
          async (overrides) => await patch(desktop, before.item, overrides)
        )
      );

      assert.deepEqual(
        responses.map((response) => response.status()),
        [400, 400, 400]
      );

      assert.deepEqual(
        await getDetail(desktop, stack.origin, before.item.id),
        before,
        "校验失败不能更新或写成功审计"
      );
    }
  );
  await check(
    "UI-new-passed-without-evidence-keeps-input-no-false-success",
    async () => {
      await fresh(pc);

      const before = await getDetail(
        desktop,
        stack.origin,
        "water-pressure-transmitter"
      );

      await openDetail(pc, before.item.id);
      await edit(pc);
      await pc.getByLabel("单机测试", { exact: true }).selectOption("passed");
      await pc.getByLabel(/变更理由/u).fill("独立验收缺少证据必须失败");
      await pc.getByLabel("新证据说明", { exact: true }).fill("");
      await pc.getByTestId("save-progress").click();
      await checkExpect(
        pc.getByRole("alert").filter({ hasText: "证据" })
      ).toBeVisible();
      await checkExpect(pc.getByLabel("单机测试", { exact: true })).toHaveValue(
        "passed"
      );
      await checkExpect(pc.getByLabel(/变更理由/u)).toHaveValue(
        "独立验收缺少证据必须失败"
      );
      await checkExpect(savedNotice(pc)).toHaveCount(0);
      assert.deepEqual(
        await getDetail(desktop, stack.origin, before.item.id),
        before
      );
    }
  );
  await check(
    "two-stale-version-concurrent-writes-one-success-one-409",
    async () => {
      const before = await getDetail(desktop, stack.origin, "nvvv-24v-supply");

      const writes = await Promise.all([
        patch(desktop, before.item, {
          owner: "并发验收A",
          reason: "并发验收A同版本提交",
        }),
        patch(mobile, before.item, {
          owner: "并发验收B",
          reason: "并发验收B同版本提交",
        }),
      ]);

      assert.deepEqual(
        writes.map((response) => response.status()).toSorted((a, b) => a - b),
        [200, 409]
      );
      const success = writes.find((response) => response.status() === 200);
      const conflict = writes.find((response) => response.status() === 409);
      assert.ok(success && conflict);
      const { item: winner } = patchResponse.parse(await success.json());
      const loser = conflictResponse.parse(await conflict.json());
      assert.equal(loser.error.code, "VERSION_CONFLICT");
      assert.deepEqual(loser.current, winner);
      assert.equal(winner.version, before.item.version + 1);
      const after = await getDetail(desktop, stack.origin, before.item.id);
      assert.equal(
        after.history.length,
        before.history.length + 1,
        "仅成功写入拥有不可变审计"
      );
      assert.deepEqual(after.item, winner);
    }
  );
  await check(
    "UI-real-409-keeps-draft-explicit-load-then-confirm-retry",
    async () => {
      await fresh(pc);
      const before = await getDetail(desktop, stack.origin, "recording-ssd");
      await openDetail(pc, before.item.id);
      await edit(pc);
      const draft = "保留本地草稿：409后必须人工读取最新并确认重试";
      const reason = "独立验收真实409草稿保护";
      await pc.getByLabel("下一步", { exact: true }).fill(draft);
      await pc.getByLabel(/变更理由/u).fill(reason);

      const competing = await patch(mobile, before.item, {
        nextAction: "另一账号先写入的共享版本",
        reason: "独立验收模拟另一协作者先提交",
      });

      assert.equal(competing.status(), 200);

      const staleResponse = pc.waitForResponse(
        (response) =>
          response.request().method() === "PATCH" &&
          response.url().endsWith(`/api/hardware/${before.item.id}`)
      );

      await pc.getByTestId("save-progress").click();
      const staleResult = await staleResponse;
      assert.equal(staleResult.status(), 409);
      await checkExpect(pc.getByTestId("conflict-panel")).toBeVisible();
      await checkExpect(pc.getByLabel("下一步", { exact: true })).toHaveValue(
        draft
      );
      await checkExpect(pc.getByLabel(/变更理由/u)).toHaveValue(reason);
      await checkExpect(pc.getByTestId("save-progress")).toBeDisabled();

      const beforeReview = await getDetail(
        mobile,
        stack.origin,
        before.item.id
      );

      assert.equal(beforeReview.item.nextAction, "另一账号先写入的共享版本");
      await pc.getByTestId("load-latest").click();
      await checkExpect(pc.getByTestId("retry-save")).toBeEnabled();
      await checkExpect(pc.getByLabel("下一步", { exact: true })).toHaveValue(
        draft
      );
      const reviewed = await getDetail(mobile, stack.origin, before.item.id);
      assert.equal(
        reviewed.item.version,
        before.item.version + 1,
        "读取最新不应自动覆盖"
      );

      const retry = pc.waitForResponse(
        (response) =>
          response.request().method() === "PATCH" &&
          response.url().endsWith(`/api/hardware/${before.item.id}`)
      );

      await pc.getByTestId("retry-save").click();
      const retryResult = await retry;
      assert.equal(retryResult.status(), 200);
      await checkExpect(savedNotice(pc)).toBeVisible();
      const after = await getDetail(mobile, stack.origin, before.item.id);
      assert.equal(after.item.nextAction, draft);
      assert.equal(after.item.version, before.item.version + 2);
      assert.equal(after.history.length, before.history.length + 2);
    }
  );
  await check(
    "injected-network-500-preserves-fields-and-explicit-retry",
    async () => {
      await fresh(pc);
      const before = await getDetail(desktop, stack.origin, "g30-optical-link");
      await openDetail(pc, before.item.id);
      await edit(pc);
      const draft = "网络故障后不得丢失的下一步输入";
      const reason = "独立验收500失败保留输入";
      await pc.getByLabel("下一步", { exact: true }).fill(draft);
      await pc.getByLabel(/变更理由/u).fill(reason);
      let attempts = 0;
      // The only synthetic response: deterministic transport/server failure injection.
      // All auth, seed, saves and 409s elsewhere use this repository's real server.
      await pc.route(`**/api/hardware/${before.item.id}`, async (route) => {
        if (route.request().method() !== "PATCH") {
          await route.continue();

          return;
        }

        attempts += 1;

        await route.fulfill({
          status: 500,
          contentType: "application/json",
          body: JSON.stringify({
            error: {
              code: "QA_INJECTED_500",
              message: "独立验收注入500；未保存",
            },
          }),
        });
      });
      await pc.getByTestId("save-progress").click();
      await checkExpect(
        pc.getByRole("alert").filter({ hasText: "未完成保存" })
      ).toBeVisible();
      assert.equal(attempts, 1, "500不能自动重发写请求");
      await checkExpect(pc.getByLabel("下一步", { exact: true })).toHaveValue(
        draft
      );
      await checkExpect(pc.getByLabel(/变更理由/u)).toHaveValue(reason);
      await checkExpect(savedNotice(pc)).toHaveCount(0);
      assert.deepEqual(
        await getDetail(desktop, stack.origin, before.item.id),
        before
      );
      await pc.unrouteAll({ behavior: "wait" });

      const retry = pc.waitForResponse(
        (response) =>
          response.request().method() === "PATCH" &&
          response.url().endsWith(`/api/hardware/${before.item.id}`)
      );

      await pc.getByTestId("save-progress").click();
      const retryResult = await retry;
      assert.equal(retryResult.status(), 200);
      await checkExpect(savedNotice(pc)).toBeVisible();
      const readback = await getDetail(mobile, stack.origin, before.item.id);
      assert.equal(readback.item.nextAction, draft);
    }
  );
  await check("browser-errors-and-account-signout-isolation", async () => {
    assert.deepEqual(browserErrors, [], "真实页面不能存在未捕获脚本错误");

    const logout = await mobile.request.post(
      `${stack.origin}/api/auth/sign-out`,
      { headers: { Origin: stack.origin }, data: {} }
    );

    assert.equal(logout.status(), 200);
    const signedOut = await mobile.request.get(`${stack.origin}/api/hardware`);
    assert.equal(signedOut.status(), 401);
    const otherRows = await list(desktop, stack.origin);
    const otherSessionRows = await list(sameAccount, stack.origin);
    assert.equal(otherRows.length, 46, "一个账号退出不能注销其他账号");
    assert.equal(otherSessionRows.length, 46, "不同会话认证隔离");
  });
  runFinished = true;
} catch (error) {
  if (!checks.some((item) => item.status === "failed")) {
    checks.push({
      id: "fatal-setup",
      status: "failed",
      durationMs: 0,
      error: stack.redact(
        error instanceof Error ? error.message : String(error)
      ),
    });
  }
} finally {
  await check(
    "finally-browser-process-groups-and-temporary-db-cleanup",
    async () => {
      try {
        await browser?.close();
      } finally {
        await stack.stop();
      }

      assert.equal(stack.cleanupComplete, true);
    }
  );
  process.removeListener("SIGINT", onSignal);
  process.removeListener("SIGTERM", onSignal);
  const failed = checks.filter((item) => item.status === "failed").length;

  const report = {
    schemaVersion: 1,
    identity: "km3-driver-dashboard-acceptance",
    startedAt,
    finishedAt: new Date().toISOString(),
    status: failed === 0 && runFinished ? "passed" : "failed",
    scope:
      "独立临时SQLite、CLI随机账号、真实Better Auth与同源built Hono/React；仅500故障注入",
    viewports: [
      { width: 1440, height: 900 },
      { width: 390, height: 844 },
    ],
    source:
      "docs/KM3硬件设备清单.csv#13..28,32..61（46进度/5参考/19仅CSV，hash钉住独立oracle）",
    totals: { passed: checks.length - failed, failed, completed: runFinished },
    cleanupComplete: stack.cleanupComplete,
    screenshots: withShots
      ? "qa/artifacts/shots（8个fresh未变更状态与独立v1fixture旧PMP归档只读）"
      : null,
    notTested: ["硬件运动/SSH/云机/生产HTTPS和证书/线上部署"],
    checks,
  };

  await writeFile(
    path.join(artifacts, "summary.json"),
    `${JSON.stringify(report, null, 2)}\n`,
    { mode: 0o600 }
  );
  console.log(
    JSON.stringify({
      summary: "qa/artifacts/summary.json",
      status: report.status,
      totals: report.totals,
      cleanupComplete: report.cleanupComplete,
    })
  );
  process.exitCode = report.status === "passed" ? 0 : 1;
}
