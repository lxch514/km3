import { ArrowRightIcon, LoaderCircleIcon } from "lucide-react";
import { useState } from "react";
import type { SubmitEvent } from "react";

import { Button } from "@driver-dashboard/ui/components/button";
import { Input } from "@driver-dashboard/ui/components/input";
import { Label } from "@driver-dashboard/ui/components/label";

import { AuthLayout } from "#src/components/auth-layout.tsx";
import { authClient } from "#src/lib/auth.ts";

export const AuthForm = ({
  onSuccess,
  expired = false,
  setupRequired = false,
}: {
  onSuccess: () => Promise<void>;
  expired?: boolean;
  setupRequired?: boolean;
}) => {
  const [pending, setPending] = useState(false);
  const [email, setEmail] = useState("");
  const [password, setPassword] = useState("");
  const [error, setError] = useState("");

  const handleSubmit = async (event: SubmitEvent<HTMLFormElement>) => {
    event.preventDefault();
    setPending(true);
    setError("");

    try {
      const result = await authClient.signIn.email({ email, password });

      if (result.error) {
        const { status } = result.error;

        if (status === 429) {
          setError("登录尝试过于频繁，请稍后重试。");
        } else if (status === 401 || status === 400) {
          setError("邮箱或密码不正确，请重新检查。");
        } else {
          setError("暂时无法登录，请确认账户可用并稍后重试。");
        }
      } else {
        await onSuccess();
      }
    } catch {
      setError("无法连接台账服务，请检查网络后重试。");
    }

    setPending(false);
  };

  return (
    <AuthLayout
      title={expired ? "重新登录，继续编辑" : "登录研发看板"}
      description={
        expired
          ? "登录已失效。同一账户的未保存草稿仍保留在当前页面，切换账户会清除。"
          : "使用管理员为你开通的账户，访问共享硬件台账。"
      }
    >
      <form
        onSubmit={(event) => {
          void handleSubmit(event);
        }}
        data-testid="login-form"
      >
        <fieldset disabled={pending} className="auth-fields">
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
            <Label htmlFor="password">密码</Label>
            <Input
              id="password"
              value={password}
              onChange={(event) => {
                setPassword(event.target.value);
              }}
              name="password"
              type="password"
              autoComplete="current-password"
              placeholder="请输入密码"
              required
            />
          </div>
          {error && (
            <p className="form-error" role="alert">
              {error}
            </p>
          )}
          <Button type="submit" size="lg" data-testid="login-submit">
            {pending ? (
              <>
                <LoaderCircleIcon aria-hidden="true" className="spin" />
                正在登录…
              </>
            ) : (
              <>
                登录工作区
                <ArrowRightIcon aria-hidden="true" />
              </>
            )}
          </Button>
        </fieldset>
      </form>
      {setupRequired ? (
        <p className="access-note">
          首次使用？请使用启动时提供的专用初始化链接。
          <a href="/setup">查看设置说明</a>
        </p>
      ) : (
        <p className="access-note">暂无账户或忘记密码？请联系本应用管理员。</p>
      )}
      <p className="access-note">
        有邀请码？<a href="/register">注册账号</a>
      </p>
    </AuthLayout>
  );
};
