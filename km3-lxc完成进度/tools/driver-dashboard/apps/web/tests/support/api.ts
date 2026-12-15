export const testAccount = () => {
  const email = process.env.E2E_ACCOUNT_EMAIL;
  const password = process.env.E2E_ACCOUNT_PASSWORD;

  if (email === undefined || password === undefined) {
    throw new Error("E2E受控账户未初始化");
  }

  return { email, password };
};
