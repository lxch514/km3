import { spawn, spawnSync } from "node:child_process";
import type { ChildProcess } from "node:child_process";
import { once } from "node:events";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";

import { retry } from "es-toolkit/function";

import { baselineSchema } from "@driver-dashboard/db/domain";
import { reconcileHardware } from "@driver-dashboard/db/seed";
import { createTestDatabase } from "@driver-dashboard/db/testing";

import { closeTestHttp } from "./http.ts";

export const e2eBaseURL = `http://127.0.0.1:${process.env.E2E_TEST_PORT ?? "3200"}`;

const webDir = fileURLToPath(new URL("../..", import.meta.url));
const serverDir = fileURLToPath(new URL("../../../server", import.meta.url));

const waitForServer = async (url: string, attempts = 100): Promise<void> => {
  await retry(
    async () => {
      const response = await fetch(url);
      await response.arrayBuffer();

      if (!response.ok) {
        throw new Error(`Server did not become healthy at ${url}`);
      }
    },
    { delay: 100, retries: attempts }
  );
};

const start = (cwd: string, args: string[], env: Record<string, string>) =>
  spawn(process.execPath, args, {
    cwd,
    detached: true,
    env: { ...process.env, ...env },
    // Vite closes its server on stdin EOF outside CI; keep this pipe open until teardown.
    stdio: ["pipe", "inherit", "inherit"],
  });

const stop = async (child: ChildProcess) => {
  if (
    child.pid === undefined ||
    child.exitCode !== null ||
    child.signalCode !== null
  ) {
    return;
  }

  const { pid } = child;

  const terminate = async (signal: "SIGTERM" | "SIGKILL") => {
    await Promise.all([
      once(child, "exit", { signal: AbortSignal.timeout(5000) }),
      Promise.resolve().then(() => {
        if (process.platform === "win32") {
          // taskkill may report already-exited descendants as errors.
          const result = spawnSync(
            "taskkill",
            ["/pid", String(pid), "/t", "/f"],
            {
              stdio: "ignore",
              timeout: 5000,
            }
          );

          if (result.error || result.status !== 0) {
            return child.kill();
          }

          return true;
        }

        return process.kill(-pid, signal);
      }),
    ]);
  };

  try {
    await terminate("SIGTERM");
  } catch (error) {
    if (process.platform === "win32") {
      throw error;
    }

    await terminate("SIGKILL");
  }
};

export const startTestServer = async (baseURL: string, bootstrap = false) => {
  const webPort = Number(new URL(baseURL).port);
  const serverPort = String(webPort + 1);
  const database = await createTestDatabase();
  const children: ChildProcess[] = [];

  if (!bootstrap) {
    const v1Text = await readFile(
      new URL(
        "../../../../packages/api/tests/fixtures/hardware-baseline-v1.json",
        import.meta.url
      ),
      "utf-8"
    );

    const v1Input: unknown = JSON.parse(v1Text);
    reconcileHardware(database.db, baselineSchema.parse(v1Input));
    process.env.E2E_ACCOUNT_EMAIL = `${crypto.randomUUID()}@example.com`;
    process.env.E2E_ACCOUNT_PASSWORD =
      crypto.randomUUID() + crypto.randomUUID();

    const provision = spawnSync(
      process.execPath,
      [
        "src/create-account.ts",
        "--email",
        process.env.E2E_ACCOUNT_EMAIL,
        "--name",
        "验收账户",
        "--password-stdin",
      ],
      {
        cwd: serverDir,
        input: process.env.E2E_ACCOUNT_PASSWORD,
        env: {
          ...process.env,
          BETTER_AUTH_SECRET: "test-secret-that-is-at-least-32-characters",
          BETTER_AUTH_URL: baseURL,
          DATABASE_URL: database.url,
          NODE_ENV: "test",
          HOST: "127.0.0.1",
        },
        stdio: ["pipe", "ignore", "pipe"],
        timeout: 20_000,
      }
    );

    if (provision.status !== 0) {
      await database.remove();
      throw new Error("受控E2E账户初始化失败（不输出密码）");
    }
  }

  const stopAll = async () => {
    delete process.env.E2E_SETUP_TOKEN;
    const results = await Promise.allSettled(children.map(stop));

    results.push(
      ...(await Promise.allSettled([database.remove(), closeTestHttp()]))
    );

    const errors: unknown[] = [];

    for (const result of results) {
      if (result.status === "rejected") {
        errors.push(result.reason);
      }
    }

    if (errors.length > 0) {
      throw new AggregateError(errors, "Failed to stop test servers");
    }
  };

  try {
    children.push(
      start(serverDir, ["src/index.ts"], {
        BETTER_AUTH_SECRET: "test-secret-that-is-at-least-32-characters",
        BETTER_AUTH_URL: baseURL,
        DATABASE_URL: database.url,
        PORT: serverPort,
        HOST: "127.0.0.1",
        NODE_ENV: "test",
        KM3_REGISTRATION_CODE: "e2e-registration-code-1234",
      })
    );
    await waitForServer(`http://127.0.0.1:${serverPort}/api/health`);

    if (bootstrap) {
      const linkText = await readFile(`${database.url}.setup-url`, "utf-8");
      const link = linkText.trim();

      const token = new URLSearchParams(new URL(link).hash.slice(1)).get(
        "token"
      );

      if (token === null || token === "") {
        throw new Error("临时初始化凭证未生成（不输出秘密）");
      }

      process.env.E2E_SETUP_TOKEN = token;
    }

    children.push(
      start(
        webDir,
        [
          "node_modules/vite-plus/bin/vp",
          "dev",
          "--port",
          String(webPort),
          "--strictPort",
        ],
        { SERVER_URL: `http://127.0.0.1:${serverPort}` }
      )
    );
    await waitForServer(`${baseURL}/api/health`);
    await Promise.all(
      ["/", "/login", "/hardware"].map(async (route) => {
        const response = await fetch(`${baseURL}${route}`);
        await response.arrayBuffer();
      })
    );
  } catch (error) {
    try {
      await stopAll();
    } catch (cleanupError) {
      throw new AggregateError(
        [error, cleanupError],
        "Test server startup and cleanup failed",
        { cause: cleanupError }
      );
    }

    throw error;
  }

  return stopAll;
};
