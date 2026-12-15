import type { Auth } from "@driver-dashboard/auth";
import type { Database } from "@driver-dashboard/db";

export interface Services {
  auth: Auth;
  db: Database;
  origin: string;
  setupCompleted?: () => void;
  /** Operator-configured invitation code; self-registration stays closed while it is unset. */
  registrationCode?: string;
}
