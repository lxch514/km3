import {
  errorResponseSchema,
  hardwareConflictResponseSchema,
  hardwareDetailSchema,
  hardwareListSchema,
  hardwarePatchResponseSchema,
} from "@driver-dashboard/api/hardware";
import type {
  HardwarePatch,
  HardwareRecord,
} from "@driver-dashboard/api/hardware";

export class ApiError extends Error {
  status: number;
  current?: HardwareRecord;
  fields: { path: string; message: string }[];

  constructor(
    status: number,
    message: string,
    current?: HardwareRecord,
    fields: { path: string; message: string }[] = []
  ) {
    super(message);
    this.name = "ApiError";
    this.status = status;
    this.current = current;
    this.fields = fields;
  }
}

const request = async (path: string, init?: RequestInit): Promise<Response> => {
  let response: Response;

  try {
    response = await fetch(path, { credentials: "same-origin", ...init });
  } catch {
    throw new ApiError(0, "无法连接台账服务，请检查网络后重试。输入已保留。");
  }

  if (response.ok) {
    return response;
  }

  let body: unknown;

  try {
    body = await response.json();
  } catch {
    throw new ApiError(
      response.status,
      "服务返回了无法读取的内容，请稍后重试。"
    );
  }

  const conflict = hardwareConflictResponseSchema.safeParse(body);
  const error = errorResponseSchema.safeParse(body);

  const fallback =
    response.status === 401
      ? "登录已失效，请重新登录。"
      : "台账请求失败，请稍后重试。";

  throw new ApiError(
    response.status,
    error.success ? error.data.error.message : fallback,
    conflict.success ? conflict.data.current : undefined,
    error.success ? error.data.error.fields : []
  );
};

export const listHardware = async (signal?: AbortSignal, archived = false) => {
  const path = archived ? "/api/hardware?archived=1" : "/api/hardware";
  const response = await request(path, { signal });
  const body: unknown = await response.json();

  return hardwareListSchema.parse(body);
};

export const readHardware = async (id: string, signal?: AbortSignal) => {
  const response = await request(`/api/hardware/${encodeURIComponent(id)}`, {
    signal,
  });

  const body: unknown = await response.json();

  return hardwareDetailSchema.parse(body);
};

export const patchHardware = async (id: string, patch: HardwarePatch) => {
  const response = await request(`/api/hardware/${encodeURIComponent(id)}`, {
    method: "PATCH",
    headers: { "content-type": "application/json" },
    body: JSON.stringify(patch),
  });

  const body: unknown = await response.json();

  return hardwarePatchResponseSchema.parse(body);
};
