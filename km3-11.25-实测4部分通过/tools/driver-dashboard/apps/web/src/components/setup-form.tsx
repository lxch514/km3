import { useQuery } from "@tanstack/react-query";
import { useRouter } from "@tanstack/react-router";
import {
  ArrowRightIcon,
  CheckCheckIcon,
  LoaderCircleIcon,
  RefreshCwIcon,
  ShieldCheckIcon,
} from "lucide-react";
import { useEffect, useRef, useState, useSyncExternalStore } from "react";
import type { SubmitEvent } from "react";

import { setupCompleteInputSchema } from "@driver-dashboard/api/hardware";
import { Button } from "@driver-dashboard/ui/components/button";
import { Input } from "@driver-dashboard/ui/components/input";
import { Label } from "@driver-dashboard/ui/components/label";

import { AuthLayout } from "#src/components/auth-layout.tsx";
import { authClient } from "#src/lib/auth.ts";
import {
  completeSetup,
  getSetupStatus,
  SetupError,
  validateSetupToken,
} from "#src/lib/setup-api.ts";
import {
  clearSetupToken,
  readSetupToken,
  readSetupTokenRevision,
  subscribeSetupToken,
} from "#src/lib/setup-token.ts";

type EntryState =
  | "checking"
  | "ready"
  | "missing"
  | "closed"
  | "invalid"
  | "unavailable"
  | "created";

const entryCopy = {
  checking: {
    title: "正在验证初始化入口",
    description:
      "正在确认本地应用状态。验证链接不会创建账户，也不会消耗初始化凭证。",
  },
  ready: {
    title: "设置首位管理员",
    description:
      "创建本应用的首位管理员。账号使用邮箱，设置完成后将正常登录研发看板。",
  },
  missing: {
    title: "请使用专用初始化链接",
    description:
      "当前地址没有初始化凭证。请重新打开应用启动时提供的完整链接，不要单独复制此页地址。",
  },
  closed: {
    title: "初始化入口已关闭",
    description:
      "此应用已完成初始化或已有账户。旧链接不再可用，请使用已有账号登录。",
  },
  invalid: {
    title: "初始化链接不可用",
    description:
      "链接可能无效、过期或已被替换。请使用本地应用提供的最新专用链接。",
  },
  unavailable: {
    title: "暂时无法验证入口",
    description:
      "请确认本地台账服务仍在运行，然后重试。不会因此创建账户或消耗链接。",
  },
  created: {
    title: "管理员已创建，请登录",
    description: "初始化已完成，入口已关闭。请使用刚设置的账号和密码正常登录。",
  },
};

export const SetupForm = () => {
  const router = useRouter();

  const tokenRevision = useSyncExternalStore(
    subscribeSetupToken,
    readSetupTokenRevision
  );

  const [override, setOverride] = useState<EntryState | null>(null);
  const [email, setEmail] = useState("");
  const [name, setName] = useState("");
  const [password, setPassword] = useState("");
  const [confirmation, setConfirmation] = useState("");
  const [pending, setPending] = useState(false);
  const [error, setError] = useState("");
  const busyRef = useRef(false);
  const errorRef = useRef<HTMLParagraphElement | null>(null);

  const entry = useQuery({
    queryKey: ["setup-entry", tokenRevision],
    retry: false,
    gcTime: 0,
    refetchOnWindowFocus: false,
    queryFn: async (): Promise<{ state: EntryState; message: string }> => {
      try {
        const status = await getSetupStatus();

        if (!status.required) {
          clearSetupToken();

          return { state: "closed", message: "" };
        }

        const token = readSetupToken();

        if (token === "") {
          return { state: "missing", message: "" };
        }

        await validateSetupToken(token);

        return { state: "ready", message: "" };
      } catch (error_) {
        if (error_ instanceof SetupError && error_.code === "SETUP_CLOSED") {
          clearSetupToken();

          return { state: "closed", message: "" };
        }

        if (
          error_ instanceof SetupError &&
          (error_.code === "SETUP_TOKEN_INVALID" ||
            error_.code === "SETUP_TOKEN_EXPIRED")
        ) {
          clearSetupToken();

          return { state: "invalid", message: error_.message };
        }

        return { state: "unavailable", message: "" };
      }
    },
  });

  const state =
    override ??
    (entry.isFetching ? "checking" : (entry.data?.state ?? "unavailable"));

  const entryMessage = entry.data?.message ?? "";

  useEffect(() => {
    if (error) {
      errorRef.current?.focus();
    }
  }, [error]);

  const submit = async (event: SubmitEvent<HTMLFormElement>) => {
    event.preventDefault();

    if (busyRef.current || state !== "ready") {
      return;
    }

    setError("");

    if (password !== confirmation) {
      setError("两次输入的密码不一致，请重新确认。");

      return;
    }

    const parsed = setupCompleteInputSchema.safeParse({
      token: readSetupToken(),
      email,
      name: name.trim() || "管理员",
      password,
    });

    if (!parsed.success) {
      setError("请检查账号邮箱、名称（最多80字符）及密码（12至128字符）。");

      return;
    }

    busyRef.current = true;
    setPending(true);
    let created = false;

    try {
      await completeSetup(parsed.data);
      created = true;
      clearSetupToken();
      setPassword("");
      setConfirmation("");
      setOverride("created");

      const result = await authClient.signIn.email({
        email: parsed.data.email,
        password: parsed.data.password,
      });

      if (!result.error) {
        await router.invalidate();
        await router.navigate({ to: "/hardware" });
      }
    } catch (error_) {
      setPassword("");
      setConfirmation("");

      if (error_ instanceof SetupError && error_.code === "SETUP_CLOSED") {
        clearSetupToken();
        setOverride("closed");
      } else if (
        error_ instanceof SetupError &&
        (error_.code === "SETUP_TOKEN_INVALID" ||
          error_.code === "SETUP_TOKEN_EXPIRED")
      ) {
        clearSetupToken();
        setOverride("invalid");
        setError(error_.message);
      } else if (!created) {
        setError(
          error_ instanceof SetupError
            ? error_.message
            : "请求未完成，请检查本地服务后重试。账号和名称仍保留。"
        );
      }
    }

    busyRef.current = false;
    setPending(false);
  };

  const copy = entryCopy[state];

  const renderFields = () => (
    <form
      onSubmit={(event) => {
        void submit(event);
      }}
      data-testid="setup-form"
    >
      <fieldset className="auth-fields" disabled={pending}>
        <div className="setup-assurance">
          <ShieldCheckIcon aria-hidden="true" />
          <span>一次性初始化 · 创建管理员账户</span>
        </div>
        <div className="field">
          <Label htmlFor="setup-email">账号（邮箱）</Label>
          <Input
            id="setup-email"
            name="email"
            type="email"
            autoComplete="username"
            value={email}
            onChange={(event) => {
              setEmail(event.target.value);
            }}
            placeholder="用于以后登录的邮箱"
            maxLength={254}
            required
          />
        </div>
        <div className="field">
          <Label htmlFor="setup-name">
            显示名称 <span className="field-hint">选填</span>
          </Label>
          <Input
            id="setup-name"
            name="name"
            autoComplete="name"
            value={name}
            onChange={(event) => {
              setName(event.target.value);
            }}
            placeholder="留空使用“管理员”"
            maxLength={80}
          />
        </div>
        <div className="field">
          <Label htmlFor="setup-password">设置密码</Label>
          <Input
            id="setup-password"
            name="password"
            type="password"
            autoComplete="new-password"
            value={password}
            onChange={(event) => {
              setPassword(event.target.value);
            }}
            placeholder="12至128个字符"
            minLength={12}
            maxLength={128}
            aria-describedby="setup-password-help"
            required
          />
          <p id="setup-password-help" className="field-hint">
            请设置独立密码。本页面不保存口令。
          </p>
        </div>
        <div className="field">
          <Label htmlFor="setup-confirmation">确认密码</Label>
          <Input
            id="setup-confirmation"
            name="confirmation"
            type="password"
            autoComplete="new-password"
            value={confirmation}
            onChange={(event) => {
              setConfirmation(event.target.value);
            }}
            placeholder="再次输入密码"
            minLength={12}
            maxLength={128}
            required
          />
        </div>
        {error && (
          <p
            className="form-error"
            role="alert"
            tabIndex={-1}
            ref={errorRef}
            data-testid="setup-error"
          >
            {error}
          </p>
        )}
        <Button type="submit" size="lg" data-testid="setup-submit">
          {pending ? (
            <>
              <LoaderCircleIcon aria-hidden="true" className="spin" />
              正在创建并登录…
            </>
          ) : (
            <>
              创建管理员并进入
              <ArrowRightIcon aria-hidden="true" />
            </>
          )}
        </Button>
      </fieldset>
    </form>
  );

  const renderState = () => (
    <div className="setup-state" data-testid="setup-state">
      {state === "checking" && (
        <output className="setup-progress">
          <LoaderCircleIcon aria-hidden="true" className="spin" />
          正在验证，请稍候…
        </output>
      )}
      {state === "created" && (
        <p className="setup-assurance">
          <CheckCheckIcon aria-hidden="true" />
          管理员已安全创建
        </p>
      )}
      {entryMessage !== "" && (
        <p className="form-error" role="alert">
          {entryMessage}
        </p>
      )}
      {state === "unavailable" && (
        <Button
          variant="outline"
          onClick={() => {
            void entry.refetch();
          }}
        >
          <RefreshCwIcon aria-hidden="true" />
          重新验证
        </Button>
      )}
      {state !== "checking" && (
        <a className="setup-login-link" href="/login" onClick={clearSetupToken}>
          前往登录
          <ArrowRightIcon aria-hidden="true" />
        </a>
      )}
    </div>
  );

  return (
    <AuthLayout
      title={copy.title}
      description={copy.description}
      eyebrow="KM3 / 首次初始化"
      setup
    >
      {state === "ready" ? renderFields() : renderState()}
      <p className="access-note">
        初始化凭证只用于创建首位管理员，不开放公开注册。
      </p>
    </AuthLayout>
  );
};
