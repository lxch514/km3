import { createFileRoute } from "@tanstack/react-router";

import { SetupForm } from "#src/components/setup-form.tsx";
import { captureSetupToken } from "#src/lib/setup-token.ts";

export const Route = createFileRoute("/setup")({
  beforeLoad: () => {
    captureSetupToken();
  },
  component: SetupForm,
});
