import { sql } from "drizzle-orm";
import { check, integer, snakeCase, text } from "drizzle-orm/sqlite-core";

export const bootstrap = snakeCase.table(
  "bootstrap",
  {
    id: integer().primaryKey(),
    tokenHash: text(),
    expiresAt: integer(),
    completedAt: integer(),
  },
  (t) => [
    check("bootstrap_singleton", sql`${t.id}=1`),
    check(
      "bootstrap_hash",
      sql`${t.tokenHash} is null or length(${t.tokenHash})=64`
    ),
  ]
);
