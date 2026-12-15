import tailwindcss from "@tailwindcss/vite";
import { tanstackRouter } from "@tanstack/router-plugin/vite";
import react from "@vitejs/plugin-react";
import { defineConfig, loadEnv } from "vite-plus";

export default defineConfig(({ mode }) => {
  const { SERVER_URL = "http://127.0.0.1:4631" } = loadEnv(
    mode,
    import.meta.dirname,
    ""
  );

  return {
    plugins: [
      tanstackRouter({ target: "react", autoCodeSplitting: true }),
      react({ compiler: true }),
      tailwindcss(),
    ],
    server: {
      host: "127.0.0.1",
      port: 4630,
      strictPort: true,
      proxy: {
        "/api": SERVER_URL,
      },
    },
  };
});
