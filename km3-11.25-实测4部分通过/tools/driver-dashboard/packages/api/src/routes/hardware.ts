import { OpenAPIHono, createRoute, z } from "@hono/zod-openapi";
import { HTTPException } from "hono/http-exception";

import {
  hardwareIdSchema,
  hardwarePatchSchema,
  hardwareRecordSchema,
} from "@driver-dashboard/db/domain";
import {
  getHardware,
  listHardware,
  listAudit,
  patchHardware,
} from "@driver-dashboard/db/hardware";
import { inventoryHistory } from "@driver-dashboard/db/inventory";

import { errorBody, errorSchema, failures, jsonContent } from "#src/errors.ts";
import {
  hardwareListSchema,
  hardwareDetailSchema,
  hardwarePatchResponseSchema,
} from "#src/hardware.ts";
import { requireSession } from "#src/security.ts";
import type { ProtectedEnv } from "#src/security.ts";
import type { Services } from "#src/services.ts";

const params = z.object({ id: hardwareIdSchema });

const list = createRoute({
  method: "get",
  path: "/",
  request: { query: z.object({ archived: z.enum(["0", "1"]).optional() }) },
  responses: {
    200: {
      description: "现行驱动进度或历史归档台账，模块仅只读参考",
      content: jsonContent(hardwareListSchema),
    },
    ...failures,
  },
});

const detail = createRoute({
  method: "get",
  path: "/{id}",
  request: { params },
  responses: {
    200: {
      description: "硬件及最近50条审计",
      content: jsonContent(hardwareDetailSchema),
    },
    ...failures,
  },
});

const update = createRoute({
  method: "patch",
  path: "/{id}",
  request: {
    params,
    body: { required: true, content: jsonContent(hardwarePatchSchema) },
  },
  responses: {
    200: {
      description: "已原子更新并记录审计",
      content: jsonContent(hardwarePatchResponseSchema),
    },
    ...failures,
    410: {
      description: "记录已归档不可编辑",
      content: jsonContent(errorSchema),
    },
    409: {
      description: "版本冲突，未覆盖",
      content: jsonContent(
        errorSchema.extend({ current: hardwareRecordSchema })
      ),
    },
  },
});

export const hardwareRoutes = (services: Services) => {
  const routes = new OpenAPIHono<ProtectedEnv>({
    defaultHook: (result, c) => {
      if (!result.success) {
        throw new HTTPException(400, {
          res: c.json(
            {
              error: {
                code: "VALIDATION_ERROR",
                message: "请检查状态、版本与必填字段",
                fields: result.error.issues.map((issue) => ({
                  path: issue.path.join("."),
                  message: issue.message,
                })),
              },
            },
            400
          ),
        });
      }
    },
  });

  routes.use(requireSession(services));

  return routes
    .openapi(list, (c) =>
      c.json(
        listHardware(services.db, c.req.valid("query").archived === "1"),
        200
      )
    )
    .openapi(detail, (c) => {
      const { id } = c.req.valid("param");
      const item = getHardware(services.db, id);

      return item === null
        ? c.json(errorBody("NOT_FOUND", "硬件记录不存在"), 404)
        : c.json(
            {
              item,
              history: listAudit(services.db, id),
              inventoryHistory: inventoryHistory(services.db, id),
            },
            200
          );
    })
    .openapi(update, (c) => {
      const result = patchHardware(
        services.db,
        c.req.valid("param").id,
        c.req.valid("json"),
        c.var.actor
      );

      switch (result.kind) {
        case "updated": {
          return c.json({ item: result.item, audit: result.audit }, 200);
        }

        case "archived": {
          return c.json(
            errorBody(
              "ARCHIVED_RECORD",
              "该记录已归档，只能查看历史，不能保存修改"
            ),
            410
          );
        }

        case "not_found": {
          return c.json(errorBody("NOT_FOUND", "硬件记录不存在"), 404);
        }

        case "unauthorized": {
          return c.json(
            errorBody("UNAUTHORIZED", "会话已过期，请重新登录"),
            401
          );
        }

        case "conflict": {
          return c.json(
            {
              ...errorBody(
                "VERSION_CONFLICT",
                "记录已由其他会话更新，未覆盖；请查看最新版本后重试"
              ),
              current: result.current,
            },
            409
          );
        }

        case "evidence_required": {
          return c.json(
            {
              error: {
                code: "VALIDATION_ERROR",
                message: "新的通过结论需要至少8字符的测试证据说明",
                fields: [
                  { path: "evidenceNote", message: "通过证据说明至少8字符" },
                ],
              },
            },
            400
          );
        }

        default: {
          throw new Error("Unhandled hardware patch result");
        }
      }
    });
};
