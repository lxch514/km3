import { defineRelations } from "drizzle-orm";

import { account, session, user, verification } from "#src/schema/auth.ts";
import { bootstrap } from "#src/schema/bootstrap.ts";
import {
  hardware,
  hardwareAudit,
  hardwareSnapshot,
} from "#src/schema/hardware.ts";
import { inventoryChanges } from "#src/schema/inventory.ts";

export const relations = defineRelations(
  {
    bootstrap,
    account,
    session,
    user,
    verification,
    hardware,
    hardwareAudit,
    hardwareSnapshot,
    inventoryChanges,
  },
  (r) => ({
    account: { user: r.one.user({ from: r.account.userId, to: r.user.id }) },
    session: { user: r.one.user({ from: r.session.userId, to: r.user.id }) },
    hardwareAudit: {
      hardware: r.one.hardware({
        from: r.hardwareAudit.hardwareId,
        to: r.hardware.id,
      }),
      actor: r.one.user({ from: r.hardwareAudit.actorId, to: r.user.id }),
    },
    user: { accounts: r.many.account(), sessions: r.many.session() },
  })
);
