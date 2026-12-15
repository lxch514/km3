import { useQuery } from "@tanstack/react-query";
import { createFileRoute, redirect, useRouter } from "@tanstack/react-router";

import { AuthForm } from "#src/components/auth-form.tsx";
import { loginTarget } from "#src/lib/redirect-target.ts";
import { getSetupStatus } from "#src/lib/setup-api.ts";

// Browsers normalize backslashes and strip tabs/newlines before resolving URLs.
const sameOriginPath = /^\/(?!\/)[^\\\t\r\n]*$/u;

const isSameOriginRedirect = (value: unknown): value is string =>
  typeof value === "string" && sameOriginPath.test(value);

interface LoginSearch {
  redirect?: string;
}

const validateSearch = (search: { redirect?: unknown }): LoginSearch => ({
  // TanStack merges validated search with the input, so rejected values must be overwritten.
  redirect: isSameOriginRedirect(search.redirect) ? search.redirect : undefined,
});

const LoginPage = () => {
  const router = useRouter();
  const search = Route.useSearch();

  const setup = useQuery({
    queryKey: ["setup-status"],
    queryFn: getSetupStatus,
    retry: false,
  });

  const handleSuccess = async () => {
    await router.invalidate();

    const target = loginTarget(search.redirect ?? "/hardware");

    // Server-owned pages such as `/overview/` are not routes of this router: a client-side
    // navigation would render the shell instead of the file the server sends.
    if (target.reloadDocument) {
      window.location.assign(target.href);

      return;
    }

    await router.navigate({ href: target.href });
  };

  return (
    <AuthForm
      onSuccess={handleSuccess}
      setupRequired={setup.data?.required === true}
    />
  );
};

export const Route = createFileRoute("/login")({
  validateSearch,
  beforeLoad: ({ context, search }) => {
    if (context.session) {
      // `reloadDocument` makes the router hand a server-owned page to the browser instead of
      // rendering the application shell; returning a redirect also stops the login page.
      throw redirect(loginTarget(search.redirect ?? "/hardware"));
    }
  },
  component: LoginPage,
});
