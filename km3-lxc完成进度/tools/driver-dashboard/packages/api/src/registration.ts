import { timingSafeEqual } from "node:crypto";

const MIN_CODE_LENGTH = 16;
const ATTEMPT_RETENTION = 1000;

/** Self-registration is enabled only by an operator-configured, long enough invitation code. */
export const isRegistrationOpen = (code: string | undefined): code is string =>
  (code?.length ?? 0) >= MIN_CODE_LENGTH;

/**
 * Constant-time invitation-code check with the code the operator configured.
 *
 * The length is compared before `timingSafeEqual` because that call throws on a length
 * mismatch, and the comparison must not reveal a matching prefix.
 */
export const matchesRegistrationCode = (provided: string, expected: string) => {
  if (!isRegistrationOpen(expected)) {
    return false;
  }

  const given = Buffer.from(provided, "utf-8");
  const wanted = Buffer.from(expected, "utf-8");

  if (given.length !== wanted.length) {
    return false;
  }

  return timingSafeEqual(given, wanted);
};

/**
 * Client address as the entry proxy reports it. The application is reachable only on the
 * private container network and the entry Nginx overwrites both headers, so neither is
 * attacker-controlled here.
 */
export const clientAddress = (headers: Headers) => {
  const real = headers.get("x-real-ip")?.trim() ?? "";

  if (real !== "") {
    return real;
  }

  const forwarded =
    headers.get("x-forwarded-for")?.split(",").at(-1)?.trim() ?? "";

  return forwarded === "" ? "unknown" : forwarded;
};

export interface AttemptLimiter {
  /** Records one attempt for `key` and reports whether it is still inside the allowance. */
  take: (key: string) => boolean;
}

/**
 * Fixed window per key, in memory: one process serves every request, so a shared store would
 * add a failure mode without adding protection.
 */
export const createAttemptLimiter = (
  limit: number,
  windowMs: number,
  now: () => number = Date.now
): AttemptLimiter => {
  const windows = new Map<string, { count: number; end: number }>();

  return {
    take(key) {
      const current = now();
      const window = windows.get(key);

      if (window === undefined || current >= window.end) {
        if (windows.size > ATTEMPT_RETENTION) {
          for (const [candidate, value] of windows) {
            if (current >= value.end) {
              windows.delete(candidate);
            }
          }
        }

        windows.set(key, { count: 1, end: current + windowMs });

        return true;
      }

      window.count += 1;

      return window.count <= limit;
    },
  };
};
