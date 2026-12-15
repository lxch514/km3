import { db } from "#src/context.ts";

// The shared context migrates and idempotently seeds the isolated application database.
db.$client.close();

console.log("研发看板数据库迁移与幂等播种完成");
