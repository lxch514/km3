import { Layers3Icon, LockKeyholeIcon, ShieldCheckIcon } from "lucide-react";
import type { ReactNode } from "react";

interface AuthLayoutProps {
  title: string;
  description: string;
  eyebrow?: string;
  setup?: boolean;
  children: ReactNode;
}

export const AuthLayout = ({
  title,
  description,
  eyebrow = "KM3 / 受控访问",
  setup = false,
  children,
}: AuthLayoutProps) => (
  <main className={setup ? "login-page setup-page" : "login-page"}>
    <section className="login-intro" aria-label="KM3 研发工作区">
      <div className="login-brand">
        <span className="brand-mark">KM3</span>
        <span>研发工作区</span>
      </div>
      <div className="login-statement">
        <span className="eyebrow">HARDWARE DEVELOPMENT</span>
        <h1>
          每一步进展，
          <br />
          都有据可查。
        </h1>
        <p>在同一份台账中对齐硬件实现、测试结论与下一步工作。</p>
        <div className="login-principles">
          <span>
            <Layers3Icon aria-hidden="true" />
            三阶段独立记录
          </span>
          <span>
            <ShieldCheckIcon aria-hidden="true" />
            证据与变更可追溯
          </span>
        </div>
      </div>
      <p className="login-boundary">研发台账 · 不连接或控制硬件</p>
    </section>
    <section className="login-form-side">
      <div className="login-form-box">
        <div className="login-lock">
          <LockKeyholeIcon aria-hidden="true" />
        </div>
        <span className="eyebrow">{eyebrow}</span>
        <h2>{title}</h2>
        <p className="form-description">{description}</p>
        {children}
      </div>
      <p className="login-footer">PC 与手机共享服务端台账，非设备实时状态。</p>
    </section>
  </main>
);
