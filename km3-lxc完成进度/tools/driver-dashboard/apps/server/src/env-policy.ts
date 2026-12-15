import { z } from "zod";

// This is an explicit operator opt-in, not detection of Docker or a host-port firewall.
export const bindingPolicySchema = z
  .object({
    DEPLOYMENT_MODE: z.enum(["native", "container"]).default("native"),
    HOST: z.enum(["127.0.0.1", "::1", "0.0.0.0"]).default("127.0.0.1"),
  })
  .superRefine((binding, ctx) => {
    if (binding.HOST === "0.0.0.0" && binding.DEPLOYMENT_MODE !== "container") {
      ctx.addIssue({
        code: "custom",
        path: ["HOST"],
        message: "只有显式容器模式允许0.0.0.0；原生服务须绑定loopback",
      });
    }
  });
