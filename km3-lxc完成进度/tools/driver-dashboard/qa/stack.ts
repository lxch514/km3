import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import type { ChildProcess } from "node:child_process";
import { randomBytes } from "node:crypto";
import { once } from "node:events";
import { access, mkdtemp, rm } from "node:fs/promises";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import path from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";

import { z } from "zod";

import { healthResponse } from "./contracts.ts";
import { prepareLegacyInventory } from "./legacy-fixture.ts";

export const projectRoot = fileURLToPath(new URL("..", import.meta.url));

export interface TestAccount {
  email: string;
  password: string;
  name: string;
}

const reservePort = async (): Promise<number> => {
  const socket = createServer();
  const listening = once(socket, "listening");
  socket.listen(0, "127.0.0.1");
  await listening;

  const { port } = z
    .object({ port: z.number().int().positive() })
    .parse(socket.address());

  const closed = once(socket, "close");
  socket.close();
  await closed;

  return port;
};

const waitForExit = async (
  child: ChildProcess,
  label: string
): Promise<void> => {
  await once(child, "exit", { signal: AbortSignal.timeout(30_000) });
  assert.equal(
    child.exitCode,
    0,
    `${label}必须退出0（输出已抑制，不泄露秘密）`
  );
};

const signalGroup = (pid: number, signal: NodeJS.Signals | 0): boolean => {
  try {
    process.kill(-pid, signal);

    return true;
  } catch (error) {
    if (error instanceof Error && "code" in error && error.code === "ESRCH") {
      return false;
    }

    throw error;
  }
};

const stopChild = async (child: ChildProcess): Promise<void> => {
  const { pid } = child;

  // A detached process leader may exit before its descendants, so check its group.
  if (pid === undefined || !signalGroup(pid, "SIGTERM")) {
    return;
  }

  for (const [signal, timeout] of [
    ["SIGTERM", 3000],
    ["SIGKILL", 2000],
  ] as const) {
    signalGroup(pid, signal);
    const deadline = Date.now() + timeout;

    while (Date.now() < deadline) {
      if (!signalGroup(pid, 0)) {
        return;
      }

      // oxlint-disable-next-line no-await-in-loop -- bounded process-exit polling depends on the previous signal
      await delay(50);
    }
  }

  throw new Error("QA子进程组未终止");
};

// Mirrors the generated e2e support lifecycle without reading .env, inheriting
// application logs, or provisioning via public signup.
export class AcceptanceStack {
  readonly accounts: TestAccount[] = [];
  private readonly children: ChildProcess[] = [];
  private readonly secrets: string[] = [];
  private directory: string | undefined;
  private server: ChildProcess | undefined;
  private environment: NodeJS.ProcessEnv = {};
  private stopped = false;
  origin = "";
  cleanupComplete = false;

  redact(value: string): string {
    let text = value;

    for (const secret of this.secrets) {
      text = text.split(secret).join("[REDACTED]");
    }

    return text
      .replaceAll(
        /(?:set-cookie|cookie|authorization)\s*[:=]\s*[^\n]+/giu,
        "credential: [REDACTED]"
      )
      .replaceAll(
        /(?:password|secret|token)["']?\s*[:=]\s*["']?[^\s,"'}]+/giu,
        "secret=[REDACTED]"
      );
  }

  private launch(args: string[]): ChildProcess {
    const child = spawn(process.execPath, args, {
      cwd: path.join(projectRoot, "apps/server"),
      detached: true,
      env: this.environment,
      stdio: ["pipe", "pipe", "pipe"],
    });

    this.children.push(child);
    // Drain without retaining requests, credentials, hashes, or cookies.
    child.stdout?.resume();
    child.stderr?.resume();
    child.on("error", () => {
      /* readiness / exit checks report a safe failure */
    });

    return child;
  }

  private async startServer(): Promise<void> {
    this.server = this.launch(["dist/index.mjs"]);
    const deadline = Date.now() + 35_000;

    while (Date.now() < deadline) {
      if (this.server.exitCode !== null || this.server.signalCode !== null) {
        throw new Error("真实服务在就绪前退出；请由工程owner检查发布构建");
      }

      try {
        // oxlint-disable-next-line no-await-in-loop -- each bounded readiness probe follows the previous failure
        const response = await fetch(`${this.origin}/api/health`, {
          signal: AbortSignal.timeout(1000),
        });

        // oxlint-disable-next-line no-await-in-loop -- parse the body of the preceding readiness probe
        const result = healthResponse.safeParse(await response.json());

        if (response.ok && result.success) {
          return;
        }
      } catch {
        /* bounded readiness only; never substitutes an acceptance result */
      }

      // oxlint-disable-next-line no-await-in-loop -- backoff between bounded readiness probes
      await delay(150);
    }

    throw new Error("真实服务未返回精确km3健康身份");
  }

  async start(legacyInventory = false): Promise<void> {
    assert.ok(
      Number(process.versions.node.split(".")[0]) >= 26,
      "请使用项目管理的Node26运行QA"
    );
    await Promise.all([
      access(path.join(projectRoot, "apps/server/dist/index.mjs")),
      access(path.join(projectRoot, "apps/server/dist/create-account.mjs")),
      access(path.join(projectRoot, "apps/server/dist/public/index.html")),
    ]);
    this.directory = await mkdtemp(path.join(tmpdir(), "km3-dashboard-qa-"));
    const port = await reservePort();
    this.origin = `http://127.0.0.1:${String(port)}`;
    const secret = randomBytes(48).toString("base64url");
    this.secrets.push(secret);
    this.environment = {
      PATH: process.env.PATH ?? "",
      NODE_ENV: "test",
      CI: "1",
      HOST: "127.0.0.1",
      PORT: String(port),
      DATABASE_URL: path.join(this.directory, "acceptance.sqlite"),
      BETTER_AUTH_URL: this.origin,
      BETTER_AUTH_SECRET: secret,
    };

    if (legacyInventory) {
      await prepareLegacyInventory(
        path.join(this.directory, "acceptance.sqlite")
      );
    }

    for (let index = 0; index < 2; index += 1) {
      const account = {
        email: `qa-${randomBytes(12).toString("hex")}@example.test`,
        password: randomBytes(36).toString("base64url"),
        name: `验收协作者${String(index + 1)}`,
      };

      this.accounts.push(account);
      this.secrets.push(account.email, account.password);

      const cli = this.launch([
        "dist/create-account.mjs",
        "--email",
        account.email,
        "--name",
        account.name,
        "--password-stdin",
      ]);

      cli.stdin?.end(`${account.password}\n`);
      // oxlint-disable-next-line no-await-in-loop -- account CLI writes must not contend during bootstrap on the same SQLite DB
      await waitForExit(cli, "受控账号CLI");
    }

    await this.startServer();
  }

  async restart(): Promise<void> {
    assert.ok(this.server, "服务尚未启动");
    await stopChild(this.server);
    await this.startServer();
  }

  async stop(): Promise<void> {
    if (this.stopped) {
      return;
    }

    this.stopped = true;
    const results = await Promise.allSettled(this.children.map(stopChild));
    assert.ok(
      results.every((result) => result.status === "fulfilled"),
      "QA子进程回收失败；不删除仍可能使用中的临时DB"
    );

    if (this.directory !== undefined) {
      const absolute = path.resolve(this.directory);
      assert.equal(
        path.dirname(absolute),
        path.resolve(tmpdir()),
        "拒绝删除非临时目录"
      );
      assert.ok(
        path.basename(absolute).startsWith("km3-dashboard-qa-"),
        "拒绝删除非本次mkdtemp目录"
      );
      await rm(absolute, { recursive: true, force: true, maxRetries: 5 });
    }

    this.environment = {};
    this.cleanupComplete = true;
  }
}
