import { LoaderCircleIcon } from "lucide-react";

export const Loader = () => (
  <output className="connection-page">
    <LoaderCircleIcon className="spin" aria-hidden="true" />
    <p>正在读取登录与台账信息…</p>
  </output>
);
