import { expect, test } from "@playwright/test";

import {
  setupCompleteResponseSchema,
  setupStatusSchema,
} from "@driver-dashboard/api/hardware";

import { startTestServer } from "../support/server.ts";

test.use({ trace: "off", screenshot: "off", video: "off" });

const setupURL = "http://127.0.0.1:3210";
let stop: (() => Promise<void>) | undefined;

test.describe("首次受控管理员设置", () => {
  test.describe.configure({ mode: "serial" });
  test.beforeAll(async () => {
    stop = await startTestServer(setupURL, true);
  });
  test.afterAll(async () => {
    await stop?.();
  });

  test("无凭证安全提示，双端验证不消费，设置后正常登录", async ({
    page,
    browser,
  }) => {
    await page.goto(`${setupURL}/setup`);
    await expect(
      page.getByRole("heading", { name: "请使用专用初始化链接" })
    ).toBeVisible();
    const token = process.env.E2E_SETUP_TOKEN;

    if (token === undefined || token === "") {
      throw new Error("隔离测试凭证未初始化");
    }

    const openSetup = async () => {
      try {
        await page.goto(`${setupURL}/setup#token=${encodeURIComponent(token)}`);
      } catch {
        throw new Error("初始化页未能打开（地址已脱敏）");
      }

      await expect(page.getByTestId("setup-form")).toBeVisible();
      await expect(page).toHaveURL(`${setupURL}/setup`);
    };

    await page.setViewportSize({ width: 1440, height: 900 });
    await openSetup();
    const anonymous = await page.request.get(`${setupURL}/api/hardware`);
    expect(anonymous.status()).toBe(401);
    await page.setViewportSize({ width: 390, height: 844 });
    await openSetup();
    const required = await page.request.get(`${setupURL}/api/setup/status`);
    const requiredBody: unknown = await required.json();
    expect(setupStatusSchema.parse(requiredBody).required).toBeTruthy();
    const email = `${crypto.randomUUID()}@example.com`;
    const password = crypto.randomUUID() + crypto.randomUUID();
    await page.getByLabel("账号（邮箱）", { exact: true }).fill(email);
    await page.getByLabel("显示名称").fill("首位管理员验收");
    await page.getByLabel("设置密码", { exact: true }).fill(password);
    await page
      .getByLabel("确认密码", { exact: true })
      .fill(crypto.randomUUID());
    await page.getByTestId("setup-submit").click();
    await expect(page.getByTestId("setup-error")).toContainText(
      "两次输入的密码不一致"
    );
    await expect(page.getByLabel("账号（邮箱）", { exact: true })).toHaveValue(
      email
    );
    await page.getByLabel("确认密码", { exact: true }).fill(password);

    const complete = page.waitForResponse(
      (response) =>
        response.url().endsWith("/api/setup/complete") &&
        response.request().method() === "POST"
    );

    await page.getByTestId("setup-submit").click();
    const result = await complete;
    expect(result.status()).toBe(201);
    const resultBody: unknown = await result.json();
    expect(setupCompleteResponseSchema.parse(resultBody)).toStrictEqual({
      created: true,
      role: "admin",
    });
    await expect(page.getByTestId("hardware-workspace")).toBeVisible();
    await expect(page.getByTestId("stat-total")).toHaveText("46项");
    await page.getByTestId("scope-archived").click();
    await expect(page.getByText("暂无历史归档", { exact: true })).toBeVisible();
    const next = await browser.newContext();
    const oldLink = await next.newPage();

    try {
      await oldLink.goto(
        `${setupURL}/setup#token=${encodeURIComponent(token)}`
      );
    } catch {
      throw new Error("旧初始化入口未能打开（地址已脱敏）");
    }

    await expect(
      oldLink.getByRole("heading", { name: "初始化入口已关闭" })
    ).toBeVisible();
    await expect(oldLink).toHaveURL(`${setupURL}/setup`);
    await next.close();
  });
});
