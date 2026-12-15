import assert from "node:assert/strict";
import path from "node:path";

import { expect } from "@playwright/test";
import type {
  BrowserContext,
  ConsoleMessage,
  Page,
  Request,
  Response,
} from "@playwright/test";

import { detail, hardwareList, authSession } from "./contracts.ts";
import type { HardwareRecord } from "./contracts.ts";
import type { TestAccount } from "./stack.ts";

export const login = async (
  page: Page,
  origin: string,
  account: TestAccount
): Promise<void> => {
  const diagnostics: string[] = [];

  const onPageError = (error: Error) => {
    diagnostics.push(`pageerror:${error.message}`);
  };

  const onConsole = (message: ConsoleMessage) => {
    if (message.type() === "error") {
      diagnostics.push(`console:${message.text()}`);
    }
  };

  const onResponse = (response: Response) => {
    if (
      response.status() >= 400 ||
      response.request().resourceType() === "script"
    ) {
      diagnostics.push(
        `${String(response.status())} ${response.url()} ${String(
          response.headers()["content-type"]
        )}`
      );
    }
  };

  const onRequestFailed = (request: Request) => {
    diagnostics.push(
      `failed:${request.url()} ${String(request.failure()?.errorText)}`
    );
  };

  page.on("pageerror", onPageError);
  page.on("console", onConsole);
  page.on("response", onResponse);
  page.on("requestfailed", onRequestFailed);
  await page.goto(`${origin}/hardware`);

  try {
    await expect(page.getByTestId("login-form")).toBeVisible({
      timeout: 12_000,
    });
  } catch (error) {
    await page.screenshot({
      path: path.join(import.meta.dirname, "artifacts/login-unavailable.png"),
    });
    const body = await page.locator("body").textContent();
    throw new Error(
      `登录页面不可用：URL=${page.url()} title=${await page.title()} body=${body?.slice(0, 2000) ?? ""} diagnostics=${diagnostics.join(" | ")}`,
      { cause: error }
    );
  } finally {
    page.off("pageerror", onPageError);
    page.off("console", onConsole);
    page.off("response", onResponse);
    page.off("requestfailed", onRequestFailed);
  }

  await expect(page.getByTestId("login-submit")).toBeEnabled();
  await page.getByLabel("邮箱", { exact: true }).fill(account.email);
  await page.getByLabel("密码", { exact: true }).fill(account.password);
  await page.getByTestId("login-submit").click();
  await expect(page).toHaveURL(/\/hardware(?:[?#]|$)/u);
  await expect(page.getByTestId("hardware-search")).toBeVisible();
};

export const readList = async (
  context: BrowserContext,
  origin: string,
  archived = false
) => {
  const response = await context.request.get(
    `${origin}/api/hardware${archived ? "?archived=1" : ""}`
  );

  assert.equal(response.status(), 200, "已登录硬件列表必须成功");

  return hardwareList.parse(await response.json());
};

export const list = async (
  context: BrowserContext,
  origin: string
): Promise<HardwareRecord[]> => {
  const response = await readList(context, origin);

  return response.items;
};

export const getDetail = async (
  context: BrowserContext,
  origin: string,
  id: string
) => {
  const response = await context.request.get(`${origin}/api/hardware/${id}`);
  assert.equal(response.status(), 200);

  return detail.parse(await response.json());
};

export const session = async (context: BrowserContext, origin: string) => {
  const response = await context.request.get(`${origin}/api/auth/get-session`);
  assert.equal(response.status(), 200);

  const { user, session: activeSession } = authSession.parse(
    await response.json()
  );

  return { id: user.id, email: user.email, sessionId: activeSession.id };
};

export const openDetail = async (
  page: Page,
  id: string,
  mobile = false
): Promise<void> => {
  await page
    .getByTestId(mobile ? `open-card-${id}` : `open-detail-${id}`)
    .click();
  await expect(page.getByTestId("hardware-sheet")).toBeVisible();
};

export const edit = async (page: Page): Promise<void> => {
  await page.getByTestId("edit-progress").click();
  await expect(page.getByLabel(/变更理由/u)).toBeVisible();
};

export const closeDetail = async (page: Page): Promise<void> => {
  const sheet = page.getByTestId("hardware-sheet");

  if (await sheet.isVisible()) {
    await page.keyboard.press("Escape");
    await expect(sheet).toBeHidden();
  }
};

export const noOverflow = async (page: Page, label: string): Promise<void> => {
  const size = await page.evaluate(() => ({
    width: window.innerWidth,
    rootClient: document.documentElement.clientWidth,
    rootScroll: document.documentElement.scrollWidth,
    bodyScroll: document.body.scrollWidth,
  }));

  assert.ok(
    size.rootScroll <= size.width + 1 && size.bodyScroll <= size.width + 1,
    `${label}出现页面级横向溢出：${JSON.stringify(size)}`
  );
  const sheet = page.getByTestId("hardware-sheet");

  if (await sheet.isVisible()) {
    const box = await sheet.boundingBox();
    assert.ok(
      box && box.x >= -1 && box.x + box.width <= size.width + 1,
      `${label}抽屉超出视口`
    );
  }
};

export const focusTrapAndEscape = async (
  page: Page,
  id: string,
  mobile = false
): Promise<void> => {
  const trigger = page.getByTestId(
    mobile ? `open-card-${id}` : `open-detail-${id}`
  );

  await trigger.focus();
  await trigger.press("Enter");
  const sheet = page.getByTestId("hardware-sheet");
  await expect(sheet).toBeVisible();
  await expect(sheet).toHaveAttribute("role", "dialog");
  await expect
    .poll(
      async () =>
        await sheet.evaluate((node) => node.contains(document.activeElement)),
      { message: "打开抽屉焦点必须进入模态" }
    )
    .toBe(true);

  for (let index = 0; index < 16; index += 1) {
    // oxlint-disable-next-line no-await-in-loop -- keyboard focus transitions must be driven and observed in order
    await page.keyboard.press(index < 8 ? "Tab" : "Shift+Tab");
    // oxlint-disable-next-line no-await-in-loop -- web-first assertion allows the modal focus guard to restore the target after the preceding key
    await expect
      .poll(
        async () =>
          await sheet.evaluate((node) => node.contains(document.activeElement)),
        {
          timeout: 1500,
          message: `${mobile ? "手机" : "桌面"}第${index + 1}次Tab焦点必须留在模态`,
        }
      )
      .toBe(true);
  }

  await page.keyboard.press("Escape");
  await expect(sheet).toBeHidden();
  await expect(trigger).toBeFocused();
};

export const screenshotState = async (
  page: Page,
  shots: string,
  name: string
): Promise<void> => {
  await page.screenshot({
    path: path.join(shots, `${name}.png`),
    fullPage: false,
    animations: "disabled",
  });
};
