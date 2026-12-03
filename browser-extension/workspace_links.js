function webAddress(address) {
  if (typeof address !== "string" || address.length > 4096) return "";
  try {
    const url = new URL(address);
    return ["http:", "https:"].includes(url.protocol) && !url.username && !url.password && url.href.length <= 4096
      ? url.href : "";
  } catch {
    return "";
  }
}

async function browserFamily(api) {
  if (api.runtime.getBrowserInfo) return "firefox";
  if (await navigator.brave?.isBrave?.()) return "";
  return /\bEdg\//.test(navigator.userAgent) || navigator.userAgentData?.brands.some(({ brand }) => brand === "Microsoft Edge")
    ? "edge" : "chrome";
}
