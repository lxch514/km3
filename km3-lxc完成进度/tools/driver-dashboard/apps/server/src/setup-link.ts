import { randomUUID } from "node:crypto";
import {
  closeSync,
  constants,
  openSync,
  renameSync,
  statSync,
  unlinkSync,
  writeFileSync,
} from "node:fs";
import path from "node:path";

import type { Database } from "@driver-dashboard/db";
import { rotateSetupToken } from "@driver-dashboard/db/bootstrap";

export const removeSetupLink = (databasePath: string) => {
  try {
    unlinkSync(`${databasePath}.setup-url`);
  } catch (error) {
    if (
      !(error instanceof Error && "code" in error && error.code === "ENOENT")
    ) {
      throw error;
    }
  }
};

export const publishSetupLink = (
  db: Database,
  databasePath: string,
  origin: string
) => {
  const parent = statSync(path.dirname(databasePath));

  // POSIX file mode masks are intentional permission checks.
  // oxlint-disable-next-line eslint/no-bitwise
  if ((parent.mode & 0o077) !== 0 || parent.uid !== process.getuid?.()) {
    throw new Error("初始化数据目录须由当前用户持有且权限0700");
  }

  const setup = rotateSetupToken(db);

  if (setup === null) {
    removeSetupLink(databasePath);

    return;
  }

  const target = `${databasePath}.setup-url`;
  const temporary = `${target}.${randomUUID()}`;

  const fd = openSync(
    temporary,
    constants.O_WRONLY +
      constants.O_CREAT +
      constants.O_EXCL +
      constants.O_NOFOLLOW,
    0o600
  );

  try {
    writeFileSync(fd, `${origin}/setup#token=${setup.token}\n`);
  } finally {
    closeSync(fd);
  }

  renameSync(temporary, target);
};
