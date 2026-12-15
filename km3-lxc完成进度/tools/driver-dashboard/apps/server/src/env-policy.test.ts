import { describe, expect, it } from "vite-plus/test";

import { bindingPolicySchema } from "#src/env-policy.ts";

describe("显式容器监听门闸", () => {
  it("未指定部署模式和HOST仍为原生loopback", () => {
    expect(bindingPolicySchema.parse({})).toStrictEqual({
      DEPLOYMENT_MODE: "native",
      HOST: "127.0.0.1",
    });
  });

  it("仅声明container不自动扩大监听范围", () => {
    expect(
      bindingPolicySchema.parse({ DEPLOYMENT_MODE: "container" })
    ).toStrictEqual({ DEPLOYMENT_MODE: "container", HOST: "127.0.0.1" });
  });

  it.each([
    { DEPLOYMENT_MODE: "native", HOST: "127.0.0.1" },
    { DEPLOYMENT_MODE: "native", HOST: "::1" },
    { DEPLOYMENT_MODE: "container", HOST: "127.0.0.1" },
    { DEPLOYMENT_MODE: "container", HOST: "::1" },
    { DEPLOYMENT_MODE: "container", HOST: "0.0.0.0" },
  ])("显式合法配置 %# 保持原值", (input) => {
    expect(bindingPolicySchema.parse(input)).toStrictEqual(input);
  });

  it.each([
    { HOST: "0.0.0.0" },
    { DEPLOYMENT_MODE: "native", HOST: "0.0.0.0" },
    { DEPLOYMENT_MODE: "production", HOST: "0.0.0.0" },
    { DEPLOYMENT_MODE: "true", HOST: "0.0.0.0" },
    { DEPLOYMENT_MODE: "container", HOST: "::" },
    { DEPLOYMENT_MODE: "container", HOST: "192.168.0.1" },
    { DEPLOYMENT_MODE: "container", HOST: "*" },
    { DEPLOYMENT_MODE: "container", HOST: "localhost" },
  ])("拒绝默认/原生wildcard及非法配置 %#", (input) => {
    expect(bindingPolicySchema.safeParse(input).success).toBeFalsy();
  });
});
