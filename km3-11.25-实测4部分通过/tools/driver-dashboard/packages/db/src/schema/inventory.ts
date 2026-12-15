import { sql } from "drizzle-orm";
import {
  check,
  index,
  integer,
  snakeCase,
  text,
} from "drizzle-orm/sqlite-core";

import { hardware } from "#src/schema/hardware.ts";

// System inventory provenance has no human actor and never borrows an authenticated user.
export const inventoryChanges = snakeCase.table(
  "inventory_changes",
  {
    id: text().primaryKey(),
    hardwareId: text()
      .notNull()
      .references(() => hardware.id, { onDelete: "restrict" }),
    revision: integer().notNull(),
    at: text().notNull(),
    entry: text().notNull(),
  },
  (t) => [
    index("inventory_changes_hardware").on(t.hardwareId, t.revision),
    check("inventory_change_json", sql`json_valid(${t.entry})`),
  ]
);
