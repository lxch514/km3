import {
  errorResponseSchema,
  setupCompleteResponseSchema,
  setupStatusSchema,
  setupValidateResponseSchema,
} from "@driver-dashboard/api/hardware";

export class SetupError extends Error {
  code: string;

  constructor(code: string, message: string) {
    super(message);
    this.name = "SetupError";
    this.code = code;
  }
}

const errorMessages = new Map([
  ["SETUP_TOKEN_INVALID", "初始化链接无效或已被替换，请使用最新的专用链接。"],
  [
    "SETUP_TOKEN_EXPIRED",
    "初始化链接已过期，请联系本地应用管理员重新启动并提供新链接。",
  ],
  ["SETUP_CLOSED", "此应用已完成初始化或已有账户，不能再次创建首位管理员。"],
  ["ORIGIN_FORBIDDEN", "当前页面来源不被允许，请从本地应用的专用链接进入。"],
  ["SETUP_RATE_LIMITED", "验证尝试过于频繁，请稍后重试。"],
  ["VALIDATION_ERROR", "提交内容不符合要求，请检查账号、名称和密码后重试。"],
]);

const setupRequest = async (
  path: string,
  payload?: { token: string; email?: string; name?: string; password?: string }
) => {
  let response: Response;

  try {
    response = await fetch(path, {
      credentials: "same-origin",
      cache: "no-store",
      method: payload ? "POST" : "GET",
      headers: payload ? { "content-type": "application/json" } : undefined,
      body: payload ? JSON.stringify(payload) : undefined,
    });
  } catch {
    throw new SetupError(
      "NETWORK",
      "无法连接本地应用，请检查服务后重试。非秘密输入仍保留。"
    );
  }

  if (response.ok) {
    return response;
  }

  const body: unknown = await response.json().catch(() => null);
  const parsed = errorResponseSchema.safeParse(body);
  const code = parsed.success ? parsed.data.error.code : "REQUEST_FAILED";

  const fallback =
    response.status === 429
      ? "验证尝试过于频繁，请稍后重试。"
      : "初始化请求未完成，请稍后重试。";

  throw new SetupError(code, errorMessages.get(code) ?? fallback);
};

export const getSetupStatus = async () => {
  const response = await setupRequest("/api/setup/status");
  const body: unknown = await response.json();

  return setupStatusSchema.parse(body);
};

export const validateSetupToken = async (token: string) => {
  const response = await setupRequest("/api/setup/validate", { token });
  const body: unknown = await response.json();

  return setupValidateResponseSchema.parse(body);
};

export const completeSetup = async (input: {
  token: string;
  email: string;
  name: string;
  password: string;
}) => {
  const response = await setupRequest("/api/setup/complete", input);
  const body: unknown = await response.json();

  return setupCompleteResponseSchema.parse(body);
};
