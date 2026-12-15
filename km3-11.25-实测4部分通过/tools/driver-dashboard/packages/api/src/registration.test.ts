import { describe, expect, it } from "vite-plus/test";

import {
  clientAddress,
  createAttemptLimiter,
  isRegistrationOpen,
  matchesRegistrationCode,
} from "#src/registration.ts";

const CODE = "correct-invitation-code-123456";

const headers = (values: Record<string, string>) => new Headers(values);

describe("邀请码注册开关", () => {
  it.each([undefined, "", "short-code", "0123456789abcde"])(
    "未配置或短于16字符即关闭：%s",
    (code) => {
      expect(isRegistrationOpen(code)).toBeFalsy();
    }
  );

  it("恰好16字符即开启", () => {
    expect(isRegistrationOpen("0123456789abcdef")).toBeTruthy();
  });
});

describe("邀请码常量时间比较", () => {
  it("相同邀请码通过", () => {
    expect(matchesRegistrationCode(CODE, CODE)).toBeTruthy();
  });

  it("同长度但不同邀请码拒绝", () => {
    expect(matchesRegistrationCode(`${CODE.slice(0, -1)}x`, CODE)).toBeFalsy();
  });

  it("不同长度拒绝而不是抛错", () => {
    expect(matchesRegistrationCode("short", CODE)).toBeFalsy();
    expect(matchesRegistrationCode(`${CODE}extra`, CODE)).toBeFalsy();
    expect(matchesRegistrationCode("", CODE)).toBeFalsy();
  });

  it("未配置邀请码时任何输入都不通过", () => {
    expect(matchesRegistrationCode(CODE, "")).toBeFalsy();
  });
});

describe("按来源地址限流", () => {
  it("同一地址五次允许，第六次拒绝", () => {
    const limiter = createAttemptLimiter(5, 60_000, () => 0);

    const results = Array.from({ length: 6 }, () =>
      limiter.take("203.0.113.7")
    );

    expect(results).toStrictEqual([true, true, true, true, true, false]);
  });

  it("不同地址各有各的额度", () => {
    const limiter = createAttemptLimiter(1, 60_000, () => 0);

    expect(limiter.take("198.51.100.1")).toBeTruthy();
    expect(limiter.take("198.51.100.1")).toBeFalsy();
    expect(limiter.take("198.51.100.2")).toBeTruthy();
  });

  it("窗口结束后重新计数", () => {
    let now = 0;

    const limiter = createAttemptLimiter(1, 60_000, () => now);

    expect(limiter.take("203.0.113.9")).toBeTruthy();
    expect(limiter.take("203.0.113.9")).toBeFalsy();

    now = 60_000;

    expect(limiter.take("203.0.113.9")).toBeTruthy();
  });
});

describe("来源地址取值", () => {
  it("优先使用入口代理写入的 x-real-ip", () => {
    expect(
      clientAddress(
        headers({
          "x-real-ip": "203.0.113.7",
          "x-forwarded-for": "10.0.0.1, 198.51.100.9",
        })
      )
    ).toBe("203.0.113.7");
  });

  it("没有 x-real-ip 时取 X-Forwarded-For 最后一段", () => {
    expect(
      clientAddress(headers({ "x-forwarded-for": "10.0.0.1, 198.51.100.9" }))
    ).toBe("198.51.100.9");
  });

  it("两个头都缺失时落到固定桶", () => {
    expect(clientAddress(headers({}))).toBe("unknown");
  });
});
