import { createFileRoute, redirect } from "@tanstack/react-router";
import { ArrowRightIcon, LoaderCircleIcon } from "lucide-react";
import { useState } from "react";
import type { SubmitEvent } from "react";

import { Button } from "@driver-dashboard/ui/components/button";
import { Input } from "@driver-dashboard/ui/components/input";
import { Label } from "@driver-dashboard/ui/components/label";

import { AuthLayout } from "#src/components/auth-layout.tsx";
import { authClient } from "#src/lib/auth.ts";
import { RegisterError, registerAccount } from "#src/lib/register-api.ts";

const RegisterPage = () => {
  const [pending, setPending] = useState(false);
  const [code, setCode] = useState("");
  const [email, setEmail] = useState("");
  const [name, setName] = useState("");
  const [password, setPassword] = useState("");
  const [confirmation, setConfirmation] = useState("");
  const [formError, setFormError] = useState("");

  const handleSubmit = async (event: SubmitEvent<HTMLFormElement>) => {
    event.preventDefault();
    setFormError("");

    if (password !== confirmation) {
      setFormError("两次输入的密码不一致，请重新确认。");

      return;
    }

    setPending(true);

    try {
      await registerAccount({ code, email, name, password });

      const signedIn = await authClient.signIn.email({ email, password });

      if (signedIn.error) {
        setFormError("账号已创建，但自动登录失败，请回到登录页手动登录。");
      } else {
        // `/overview/` is served by the server, not by this router: it needs a document load.
        window.location.assign("/overview/");
      }
    } catch (error) {
      setFormError(
        error instanceof RegisterError
          ? error.message
          : "暂时无法完成注册，请稍后重试。"
      );
    }

    setPending(false);
  };

  return (
    <AuthLayout
      title="使用邀请码注册"
      description="邀请码由管理员提供。注册成功后自动登录，并直接打开架构图。"
      eyebrow="KM3 / 邀请注册"
    >
      <form
        onSubmit={(event) => {
          void handleSubmit(event);
        }}
        data-testid="register-form"
      >
        <fieldset disabled={pending} className="auth-fields">
          <div className="field">
            <Label htmlFor="code">邀请码</Label>
            <Input
              id="code"
              value={code}
              onChange={(event) => {
                setCode(event.target.value);
              }}
              name="code"
              autoComplete="off"
              placeholder="请输入管理员提供的邀请码"
              required
            />
          </div>
          <div className="field">
            <Label htmlFor="email">邮箱</Label>
            <Input
              id="email"
              value={email}
              onChange={(event) => {
                setEmail(event.target.value);
              }}
              name="email"
              type="email"
              autoComplete="username"
              placeholder="请输入工作邮箱"
              required
            />
          </div>
          <div className="field">
            <Label htmlFor="name">姓名</Label>
            <Input
              id="name"
              value={name}
              onChange={(event) => {
                setName(event.target.value);
              }}
              name="name"
              autoComplete="name"
              placeholder="请输入姓名或显示名称"
              required
            />
          </div>
          <div className="field">
            <Label htmlFor="password">密码</Label>
            <Input
              id="password"
              value={password}
              onChange={(event) => {
                setPassword(event.target.value);
              }}
              name="password"
              type="password"
              autoComplete="new-password"
              placeholder="至少12字符"
              required
            />
          </div>
          <div className="field">
            <Label htmlFor="confirmation">确认密码</Label>
            <Input
              id="confirmation"
              value={confirmation}
              onChange={(event) => {
                setConfirmation(event.target.value);
              }}
              name="confirmation"
              type="password"
              autoComplete="new-password"
              placeholder="再次输入密码"
              required
            />
          </div>
          {formError && (
            <p className="form-error" role="alert">
              {formError}
            </p>
          )}
          <Button type="submit" size="lg" data-testid="register-submit">
            {pending ? (
              <>
                <LoaderCircleIcon aria-hidden="true" className="spin" />
                正在创建…
              </>
            ) : (
              <>
                创建账号
                <ArrowRightIcon aria-hidden="true" />
              </>
            )}
          </Button>
        </fieldset>
      </form>
      <p className="access-note">
        已有账户？<a href="/login">返回登录</a>
      </p>
    </AuthLayout>
  );
};

export const Route = createFileRoute("/register")({
  beforeLoad: ({ context }) => {
    if (context.session) {
      throw redirect({ href: "/hardware" });
    }
  },
  component: RegisterPage,
});
