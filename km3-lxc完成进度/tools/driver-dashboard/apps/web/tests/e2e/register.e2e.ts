import { expect, test } from "@playwright/test";

test("登录页可进入邀请码注册，错码给出中文提示", async ({ page }) => {
  await page.goto("/login");
  await page.getByRole("link", { name: "注册账号" }).click();
  await expect(page).toHaveURL(/\/register$/u);
  await expect(
    page.getByRole("heading", { name: "使用邀请码注册" })
  ).toBeVisible();
  await page
    .getByLabel("邀请码", { exact: true })
    .fill("wrong-invitation-code-0");
  await page
    .getByLabel("邮箱", { exact: true })
    .fill("e2e-register@example.com");
  await page.getByLabel("姓名", { exact: true }).fill("邀请注册");
  await page.getByLabel("密码", { exact: true }).fill("E2e-Passw0rd!");
  await page.getByLabel("确认密码", { exact: true }).fill("E2e-Passw0rd!");
  await page.getByTestId("register-submit").click();
  await expect(page.getByRole("alert")).toContainText("邀请码不正确");
});

test("两次密码不一致时在本地拦下", async ({ page }) => {
  await page.goto("/register");
  await page.getByLabel("邀请码", { exact: true }).fill("any-code");
  await page
    .getByLabel("邮箱", { exact: true })
    .fill("e2e-mismatch@example.com");
  await page.getByLabel("姓名", { exact: true }).fill("不一致");
  await page.getByLabel("密码", { exact: true }).fill("E2e-Passw0rd!");
  await page.getByLabel("确认密码", { exact: true }).fill("E2e-Passw0rd2!");
  await page.getByTestId("register-submit").click();
  await expect(page.getByRole("alert")).toContainText("两次输入的密码不一致");
});
