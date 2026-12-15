import "@driver-dashboard/ui/globals.css";
import { RouterProvider } from "@tanstack/react-router";
import { StrictMode } from "react";
import { createRoot } from "react-dom/client";

import { captureSetupToken } from "#src/lib/setup-token.ts";
import { createAppRouter } from "#src/router.tsx";

captureSetupToken();

window.addEventListener("hashchange", captureSetupToken);

const router = createAppRouter();
const container = document.querySelector("#root");

if (!container) {
  throw new Error("Missing #root element");
}

createRoot(container).render(
  <StrictMode>
    <RouterProvider router={router} />
  </StrictMode>
);
