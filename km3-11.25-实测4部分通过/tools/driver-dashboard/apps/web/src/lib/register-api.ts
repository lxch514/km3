import {
  errorResponseSchema,
  registerResponseSchema,
} from "@driver-dashboard/api/hardware";

export class RegisterError extends Error {
  code: string;

  constructor(code: string, message: string) {
    super(message);
    this.name = "RegisterError";
    this.code = code;
  }
}

export interface RegisterInput {
  code: string;
  email: string;
  name: string;
  password: string;
}

/** Creates a member account with an invitation code; the caller signs in afterwards. */
export const registerAccount = async (input: RegisterInput) => {
  let response: Response;

  try {
    response = await fetch("/api/auth/register", {
      method: "POST",
      credentials: "same-origin",
      cache: "no-store",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(input),
    });
  } catch {
    throw new RegisterError("NETWORK", "无法连接台账服务，请检查网络后重试。");
  }

  const body: unknown = await response.json().catch(() => null);

  if (response.ok) {
    return registerResponseSchema.parse(body);
  }

  const parsed = errorResponseSchema.safeParse(body);
  const failure = parsed.success ? parsed.data.error : undefined;

  const fallback =
    response.status === 429
      ? "注册尝试过于频繁，请稍后重试。"
      : "注册未完成，请稍后重试。";

  // The API answers with operator-facing Chinese messages; reuse them instead of duplicating.
  throw new RegisterError(
    failure?.code ?? "REQUEST_FAILED",
    failure?.message ?? fallback
  );
};
