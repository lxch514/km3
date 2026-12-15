import { Dialog } from "@base-ui/react/dialog";
import { XIcon } from "lucide-react";
import type { ReactNode, RefObject } from "react";

import { Button } from "./button";

interface SheetProps {
  open: boolean;
  onClose: () => void;
  title: string;
  description: string;
  finalFocus?: RefObject<HTMLElement | null>;
  children: ReactNode;
}

export function Sheet({
  open,
  onClose,
  title,
  description,
  finalFocus,
  children,
}: SheetProps) {
  return (
    <Dialog.Root
      open={open}
      onOpenChange={(next) => {
        if (!next) onClose();
      }}
    >
      <Dialog.Portal>
        <Dialog.Backdrop className="sheet-backdrop" />
        <Dialog.Popup
          className="detail-sheet"
          finalFocus={finalFocus}
          data-testid="hardware-sheet"
        >
          <header className="sheet-heading">
            <div>
              <span className="eyebrow">用途详情</span>
              <Dialog.Title className="sheet-title">{title}</Dialog.Title>
              <Dialog.Description className="sheet-description">
                {description}
              </Dialog.Description>
            </div>
            <Dialog.Close
              render={
                <Button size="icon" variant="ghost" aria-label="关闭详情" />
              }
            >
              <XIcon aria-hidden="true" />
            </Dialog.Close>
          </header>
          {children}
        </Dialog.Popup>
      </Dialog.Portal>
    </Dialog.Root>
  );
}
