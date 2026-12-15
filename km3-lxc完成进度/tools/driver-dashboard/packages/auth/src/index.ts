import { drizzleAdapter } from "@better-auth/drizzle-adapter/relations-v2";
import { betterAuth } from "better-auth";

import type { Database } from "@driver-dashboard/db";
import * as schema from "@driver-dashboard/db/schema/auth";

interface AuthOptions {
  db: Database;
  baseURL: string;
  secret: string;
  production?: boolean;
}

export const authCookiePrefix = "km3-driver-dashboard";

export const createAuth = ({
  db,
  baseURL,
  secret,
  production = false,
}: AuthOptions) => {
  const origin = new URL(baseURL);

  if (
    origin.origin !== baseURL ||
    (origin.protocol !== "http:" && origin.protocol !== "https:")
  ) {
    throw new Error("BETTER_AUTH_URL must be an exact HTTP(S) origin");
  }

  if (production && origin.protocol !== "https:") {
    throw new Error("Production authentication requires HTTPS");
  }

  return betterAuth({
    appName: "km3-driver-dashboard",
    baseURL,
    basePath: "/api/auth",
    secret,
    // The synchronous SQLite adapter cannot await an async transaction callback safely.
    // HTTP exposes no multi-write account provisioning; the internal CLI owns that transaction.
    database: drizzleAdapter(db, {
      provider: "sqlite",
      schema,
      transaction: false,
    }),
    emailAndPassword: {
      enabled: true,
      disableSignUp: true,
      minPasswordLength: 12,
      maxPasswordLength: 128,
    },
    user: {
      additionalFields: {
        role: {
          type: ["member", "admin"],
          required: false,
          defaultValue: "member",
          input: false,
        },
      },
    },
    trustedOrigins: [baseURL],
    session: {
      cookieCache: { enabled: false },
      disableSessionRefresh: true,
      expiresIn: 60 * 60 * 24,
    },
    advanced: {
      cookiePrefix: authCookiePrefix,
      crossSubDomainCookies: { enabled: false },
      useSecureCookies: production || origin.protocol === "https:",
      defaultCookieAttributes: {
        httpOnly: true,
        sameSite: "strict",
        path: "/",
      },
      // Only an in-process, overwritten header is read. X-Forwarded-For is never trusted.
      ipAddress: { ipAddressHeaders: ["x-km3-auth-client"] },
    },
    rateLimit: {
      enabled: true,
      window: 60,
      max: 120,
      customRules: { "/sign-in/email": { window: 60, max: 30 } },
    },
    logger: { disabled: true },
  });
};

export type Auth = ReturnType<typeof createAuth>;

export type Session = Auth["$Infer"]["Session"];
