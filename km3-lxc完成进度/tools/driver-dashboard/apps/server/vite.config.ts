import { defineConfig } from "vite-plus";

export default defineConfig({
  pack: {
    copy: [
      { from: "../../packages/db/src/migrations", to: "dist" },
      { from: "../../packages/db/data", to: "dist" },
      { from: "../web/dist/index.html", to: "dist/public" },
      { from: "../web/dist/assets", to: "dist/public" },
    ],
    deps: { alwaysBundle: [/./u] },
    entry: ["src/index.ts", "src/migrate.ts", "src/create-account.ts"],
  },
});
