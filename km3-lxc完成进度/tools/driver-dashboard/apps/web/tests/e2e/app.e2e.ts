import { expect, test } from "@playwright/test";
import type { Page } from "@playwright/test";

import { hardwareListSchema } from "@driver-dashboard/api/hardware";

import { testAccount } from "../support/api.ts";

const login = async (page: Page) => {
  const { email, password } = testAccount();
  await page.goto("/hardware");
  await page.getByLabel("邮箱", { exact: true }).fill(email);
  await page.getByLabel("密码", { exact: true }).fill(password);
  await page.getByTestId("login-submit").click();
  await expect(page.getByTestId("hardware-workspace")).toBeVisible();
  await expect(page.getByTestId("stat-total")).toHaveText("46项");
};

test("未登录不能读共享台账，页面不开放注册", async ({ page }) => {
  const response = await page.request.get("/api/hardware");
  expect(response.status()).toBe(401);
  await page.goto("/hardware");
  await expect(
    page.getByRole("heading", { name: "登录研发看板" })
  ).toBeVisible();
  await expect(page.getByRole("button", { name: /注册/u })).toHaveCount(0);
  await page.getByLabel("邮箱", { exact: true }).fill(testAccount().email);
  await page.getByLabel("密码", { exact: true }).fill("wrong-password");
  await page.getByTestId("login-submit").click();
  await expect(page.getByRole("alert")).toContainText("邮箱或密码不正确");
});

test("真实46用途、PMMP位置不继承旧组状态、有效搜索与证据抽屉", async ({
  page,
}) => {
  await page.setViewportSize({ width: 1440, height: 900 });
  await login(page);
  await expect(page.getByTestId("stat-implementation")).toHaveText("1项");
  await expect(page.getByTestId("stat-single")).toHaveText("0项");
  await expect(page.getByTestId("stat-multi")).toHaveText("46项");
  await page.getByTestId("hardware-search").fill("PMMP4010B");
  const row = page.locator(".desktop-table tbody tr");
  await expect(row).toHaveCount(4);
  await expect(
    page.locator(".desktop-table tbody .hardware-status[data-status=partial]")
  ).toHaveCount(0);
  await expect(
    page.locator(
      ".desktop-table tbody .hardware-status[data-status=not_tested]"
    )
  ).toHaveCount(8);
  const trigger = row.first().getByRole("button").first();
  await trigger.click();
  await expect(page.getByTestId("hardware-sheet")).toBeVisible();
  await expect(page.getByRole("tab", { name: /证据/u })).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(page.getByTestId("hardware-sheet")).toHaveCount(0);
  await expect(trigger).toBeFocused();
  await page.getByTestId("hardware-search").fill("没有这种硬件用途");
  await expect(page.getByText("没有匹配的硬件用途")).toBeVisible();
  await page.getByTestId("reset-filters").click();
  await expect(page.locator(".desktop-table tbody tr")).toHaveCount(46);
});

test("编辑有理由、真实保存和刷新读回，退出结束会话", async ({ page }) => {
  await login(page);
  const response = await page.request.get("/api/hardware");
  const body: unknown = await response.json();

  const record = hardwareListSchema
    .parse(body)
    .items.find((item) => item.id === "g30-optical-link");

  if (record === undefined) {
    throw new Error("真实清单缺少光纤链路用途");
  }

  await page.getByTestId(`open-detail-${record.id}`).click();
  await page.getByTestId("edit-progress").click();
  await page.getByLabel("负责人", { exact: true }).fill("浏览器验收负责人");
  await page.getByTestId("save-progress").click();
  await expect(page.getByRole("alert")).toContainText("变更理由至少3字符");
  await expect(page.getByLabel("负责人", { exact: true })).toHaveValue(
    "浏览器验收负责人"
  );
  await page.getByLabel("变更理由").fill("浏览器验收保存与刷新读回");
  await page.getByTestId("save-progress").click();
  await expect(page.getByText(/已保存至共享台账/u)).toBeVisible();
  await page.reload();
  await page.getByTestId(`open-detail-${record.id}`).click();
  await expect(page.locator(".detail-next")).toContainText("浏览器验收负责人");
  await page.keyboard.press("Escape");
  await page.getByRole("button", { name: "退出登录", exact: true }).click();
  await page.getByRole("button", { name: "确认退出", exact: true }).click();
  await expect(page.getByTestId("login-form")).toBeVisible();
  const anonymous = await page.request.get("/api/hardware");
  expect(anonymous.status()).toBe(401);
});

test("新通过必须填写证据，失败不丢输入", async ({ page }) => {
  await login(page);
  await page.getByTestId("open-detail-recording-ssd").click();
  await page.getByTestId("edit-progress").click();
  await page.getByLabel("多机测试", { exact: true }).selectOption("passed");
  await page.getByLabel("变更理由").fill("检查新通过证据校验");
  await page.getByTestId("save-progress").click();
  await expect(page.getByRole("alert")).toContainText("至少8个字符");
  await expect(page.getByLabel("多机测试", { exact: true })).toHaveValue(
    "passed"
  );
  await expect(page.getByLabel("变更理由")).toHaveValue("检查新通过证据校验");
});

test("手机独立卡片与全宽详情，无横向溢出", async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 });
  await login(page);
  await expect(page.locator(".desktop-table")).toBeHidden();
  await expect(page.locator(".mobile-cards .hardware-card")).toHaveCount(46);
  await page.getByTestId("hardware-search").fill("PMMP4010B");
  await page
    .locator(".mobile-cards")
    .getByRole("button", { name: "详情", exact: true })
    .first()
    .click();
  await expect(page.getByTestId("hardware-sheet")).toBeVisible();

  const bounds = await page.getByTestId("hardware-sheet").boundingBox();

  expect(bounds?.width).toBe(390);
  await page.getByRole("button", { name: "关闭详情", exact: true }).click();
  await expect(page.getByTestId("hardware-search")).toHaveValue("PMMP4010B");
});

test("接口模块只读不计统计，连接分组与历史归档独立", async ({ page }) => {
  await login(page);
  await page.getByTestId("modules-toggle").click();
  const modules = page.getByTestId("module-references");
  await expect(modules.locator("article")).toHaveCount(5);
  await expect(modules.getByRole("button")).toHaveCount(0);
  await expect(modules.getByRole("combobox")).toHaveCount(0);
  await expect(page.getByTestId("stat-total")).toHaveText("46项");
  await page.getByRole("button", { name: "筛选", exact: true }).click();
  await page.getByTestId("tracking-group").selectOption("direct");
  await expect(page.locator(".desktop-table tbody tr")).toHaveCount(16);
  await page.getByTestId("tracking-group").selectOption("indirect");
  await expect(page.locator(".desktop-table tbody tr")).toHaveCount(30);
  await page.getByTestId("reset-filters").click();
  await page.getByTestId("scope-archived").click();
  await expect(page.locator(".desktop-table tbody tr")).toHaveCount(19);
  await expect(page.getByTestId("stat-total")).toHaveText("46项");
  await page.getByTestId("open-detail-pmp4010-body-lift-a").click();
  await expect(page.getByTestId("archived-readonly")).toBeVisible();
  await expect(page.getByTestId("edit-progress")).toHaveCount(0);
  await expect(page.locator(".detail-progress")).toContainText("部分实现");
  await expect(page.locator(".detail-progress")).toContainText("部分验证");
  await expect(page.getByTestId("inventory-history")).toBeVisible();
  await page.getByTestId("inventory-history").locator("summary").click();
  await expect(page.getByTestId("inventory-history")).toContainText(
    "移入历史归档"
  );
  await expect(page.getByTestId("inventory-history")).toContainText(
    "不是人员编辑"
  );
});
