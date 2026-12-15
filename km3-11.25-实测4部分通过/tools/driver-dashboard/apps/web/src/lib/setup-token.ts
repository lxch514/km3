let setupToken = "";
let revision = 0;
const listeners = new Set<() => void>();

export const captureSetupToken = () => {
  if (window.location.pathname !== "/setup" || window.location.hash === "") {
    return;
  }

  const fragment = new URLSearchParams(window.location.hash.slice(1));
  setupToken = fragment.get("token") ?? "";
  window.history.replaceState(
    window.history.state,
    "",
    window.location.pathname + window.location.search
  );
  revision += 1;

  for (const listener of listeners) {
    listener();
  }
};

export const readSetupToken = () => setupToken;

export const clearSetupToken = () => {
  setupToken = "";
};

export const readSetupTokenRevision = () => revision;

export const subscribeSetupToken = (listener: () => void) => {
  listeners.add(listener);

  return () => {
    listeners.delete(listener);
  };
};
