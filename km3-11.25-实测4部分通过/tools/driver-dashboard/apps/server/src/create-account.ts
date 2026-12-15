import { parseArgs } from "node:util";

import {
  provisionAccount,
  ProvisionError,
} from "@driver-dashboard/auth/provision";

import { db } from "#src/context.ts";

try {
  const { values } = parseArgs({
    options: {
      email: { type: "string" },
      name: { type: "string" },
      "password-stdin": { type: "boolean" },
    },
    strict: true,
    allowPositionals: false,
  });

  let password = process.env.KM3_ACCOUNT_PASSWORD;
  delete process.env.KM3_ACCOUNT_PASSWORD;

  if (values["password-stdin"] === true) {
    if (password !== undefined) {
      throw new ProvisionError("密码来源只能选择STDIN或环境之一");
    }

    if (process.stdin.isTTY) {
      throw new ProvisionError("STDIN必须为管道，终端不明文回显密码");
    }

    let text = "";

    for await (const chunk of process.stdin) {
      text += String(chunk);

      if (Buffer.byteLength(text) > 1024) {
        throw new ProvisionError("密码输入过长");
      }
    }

    password = text.replace(/\r?\n$/u, "");
  }

  if (
    values.email === undefined ||
    values.name === undefined ||
    password === undefined
  ) {
    throw new ProvisionError(
      "用法：account:create --email <邮箱> --name <名称> --password-stdin；或从KM3_ACCOUNT_PASSWORD环境读取密码，不接受密码命令参数"
    );
  }

  await provisionAccount(db, {
    email: values.email,
    name: values.name,
    password,
  });
  password = undefined;
  console.log("受控研发账号已创建；请在应用页面登录");
} catch (error) {
  console.error(
    error instanceof ProvisionError
      ? error.message
      : "账号创建失败，请检查输入与数据库配置（不输出秘密）"
  );
  process.exitCode = 1;
} finally {
  db.$client.close();
}
