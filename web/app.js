const $ = id => document.getElementById(id);

const state = {
  localIps: [],
  displayName: "",
  version: "",
  version: "",
  online: [],
  groups: [],
  pendingInvites: [],
  blockedPeers: [],
  currentChat: null,
  messages: {},
  unread: {},
  failedInvites: {},
  sidebarOrder: [],
  animatedMessageIds: new Set(),
};
const MAX_IMAGE_PREVIEW_BYTES = 32 * 1024 * 1024;
const MAX_BUBBLE_PROFILE_BYTES = 8 * 1024 * 1024;
const MAX_BUBBLE_VIDEO_BYTES = 30 * 1024 * 1024;
const MAX_BUBBLE_VIDEO_DURATION_SECONDS = 60;
const BUBBLE_VIDEO_SPLIT_DURATION_SECONDS = 17;
const BUBBLE_VIDEO_HEAD_SECONDS = 7;
const BUBBLE_VIDEO_TAIL_SECONDS = 10;
const MAX_MESSAGE_CHARACTERS = 2000;
const previewableImageTypes = new Set([
  "image/apng", "image/avif", "image/bmp", "image/gif", "image/jpeg",
  "image/png", "image/webp",
]);

let wv = null;
let localIpRefreshTimer = null;
let profileInitialized = false;
let nativeUnlocked = false;
let appUnlocked = false;
let appLockEnabled = false;
let chatHistoryReady = false;
let chatHistoryReadFailed = false;
let legacyHistoryPending = false;
let nativeStateLoaded = false;
let firstRunIntroQueued = false;
let updateCheckWasManual = false;
let updateDownloadUrl = "";
let lockScreenRequired = false;
let introAnimationTimer = null;
let introRunToken = 0;
let lastRenderedChatKey = null;
let hasRenderedChat = false;
let historySelectionMode = false;
const historySelectedIndexes = new Set();
let desktopNotificationsEnabled = localStorage.getItem("lanchat.desktopNotifications") !== "false";
let chatNotificationPreferences = {};
try {
  const savedPreferences = JSON.parse(localStorage.getItem("lanchat.chatNotifications") || "{}");
  if (savedPreferences && typeof savedPreferences === "object" && !Array.isArray(savedPreferences)) {
    chatNotificationPreferences = savedPreferences;
  }
} catch (error) {
  console.error("Could not restore per-chat notification preferences:", error);
}
let ownBubblePath = localStorage.getItem("lanchat.ownBubble") ||
  localStorage.getItem("lanchat.chatBackground") || "";
let bubbleProfileUploadInProgress = false;
let bubbleProfileUploadPendingNative = false;
let remoteBubblePaths = {};
try {
  const savedBubbles = JSON.parse(localStorage.getItem("lanchat.remoteBubbles") || "{}");
  if (savedBubbles && typeof savedBubbles === "object" && !Array.isArray(savedBubbles)) {
    remoteBubblePaths = savedBubbles;
  }
} catch (error) {
  console.error("Could not restore shared chat bubble appearances:", error);
}
let bubbleSampleTimer = 0;
let notificationPosition = localStorage.getItem("lanchat.notificationPosition") || "top-right";
if (!["top-left", "top-center", "top-right", "bottom-left", "bottom-center", "bottom-right"].includes(notificationPosition)) {
  notificationPosition = "top-right";
}
let chatFontSize = Math.max(14, Math.min(22, Number(localStorage.getItem("lanchat.chatFontSize")) || 16));
let animationSpeed = Number(localStorage.getItem("lanchat.animationSpeed")) || 100;
if (!Number.isFinite(animationSpeed)) animationSpeed = 100;
animationSpeed = Math.max(50, Math.min(200, animationSpeed));
let accentColor = localStorage.getItem("lanchat.accentColor") || "purple";
if (!["purple", "blue", "teal", "rose", "white"].includes(accentColor)) accentColor = "purple";
let themePreference = localStorage.getItem("lanchat.theme") || "system";
if (!["system", "light", "dark"].includes(themePreference)) themePreference = "system";
let settingsThemeOriginal = themePreference;
const systemDarkMode = window.matchMedia("(prefers-color-scheme: dark)");

function post(obj) {
  if (!wv) return;
  if (!appUnlocked && !["ready", "unlockApp", "historyReady"].includes(obj.type)) return;
  wv.postMessage(obj);
}

function applyTheme() {
  const root = document.documentElement;
  if (themePreference === "system") root.removeAttribute("data-theme");
  else root.dataset.theme = themePreference;
  root.style.setProperty("--chat-font-size", `${chatFontSize}px`);
  applyAccentColor();
  applyAnimationSpeed();
}

function isDarkTheme() {
  return themePreference === "dark" ||
    (themePreference === "system" && systemDarkMode.matches);
}

function validLuoguId(value) {
  return /^\d{1,12}$/.test(String(value || ""));
}
function luoguAvatarUrl(value) {
  return validLuoguId(value)
    ? `https://cdn.luogu.com.cn/upload/usericon/${value}.png`
    : "";
}
function luoguIdForPeer(ip) {
  return state.localIps.includes(ip)
    ? ownLuoguId
    : remoteBubbleAppearances[ip]?.cpoauthVerified === true
      ? remoteBubbleAppearances[ip].luoguId || "" : "";
}
function createLuoguAvatar(value, className, label) {
  const url = luoguAvatarUrl(value);
  if (!url) return null;
  const image = document.createElement("img");
  image.className = className;
  image.alt = label;
  image.loading = "lazy";
  image.referrerPolicy = "no-referrer";
  image.src = url;
  image.addEventListener("error", () => image.remove(), { once: true });
  return image;
}
// Luogu renders this exact Font Awesome duotone badge-check icon on profile pages.
const luoguAwardSecondaryPath = "M0 256C0 292.8 20.7 324.8 51.1 340.9 41 373.8 49 411 75 437s63.3 34 96.1 23.9C187.2 491.3 219.2 512 256 512s68.8-20.7 84.9-51.1C373.8 471 411 463 437 437s34-63.3 23.9-96.1C491.3 324.8 512 292.8 512 256s-20.7-68.8-51.1-84.9C471 138.2 463 101 437 75s-63.3-34-96.1-23.9C324.8 20.7 292.8 0 256 0s-68.8 20.7-84.9 51.1C138.2 41 101 49 75 75s-34 63.3-23.9 96.1C20.7 187.2 0 219.2 0 256zm152.3 41.6c-9.2-9.5-9-24.7 .6-33.9 9.5-9.2 24.7-8.9 33.9 .6l35.8 37 106.1-145.8c7.8-10.7 22.8-13.1 33.5-5.3 10.7 7.8 13.1 22.8 5.3 33.5L244.7 352.7c-4.2 5.7-10.7 9.4-17.8 9.8-7.1 .5-14-2.2-18.9-7.3l-55.7-57.6z";
const luoguAwardPrimaryPath = "M328.7 155.5c7.8-10.7 22.8-13.1 33.5-5.3 10.7 7.8 13.1 22.8 5.3 33.5L244.7 352.7c-4.2 5.7-10.7 9.4-17.8 9.8-7.1 .5-14-2.2-18.9-7.3l-55.7-57.6c-9.2-9.5-9-24.7 .6-33.9 9.5-9.2 24.7-8.9 33.9 .6l35.8 37 106.1-145.8z";
function requestLuoguAwardInfo(id) {
  if (!validLuoguId(id) || requestedLuoguAwardInfo.has(id) ||
      luoguAwardInfoById[id]) return;
  requestedLuoguAwardInfo.add(id);
  post({ type: "getLuoguAwardInfo", id });
}
function luoguAwardBadgeMarkup(ip) {
  const luoguId = luoguIdForPeer(ip);
  const award = luoguAwardInfoById[luoguId];
  if (!award?.hasAwards) return "";
  const level = Math.max(0, Math.min(100, Number(award.ccfLevel) || 0));
  const color = level >= 8 ? "gold" : level >= 6 ? "blue" : level >= 3 ? "green" : "muted";
  const label = `洛谷奖项认证 · CCF 等级 ${level}`;
  return `<svg class="svg-inline--fa fa-badge-check fa-duotone luogu-award-badge luogu-award-${color}" data-prefix="fad" data-icon="badge-check" viewBox="0 0 512 512" role="img" aria-label="${label}" title="${label}"><path class="fa-secondary" d="${luoguAwardSecondaryPath}"></path><path class="fa-primary" d="${luoguAwardPrimaryPath}"></path></svg>`;
}
function peerDisplayMarkup(ip, name = peerName(ip)) {
  return `<span class="peer-display-name">${escapeHtml(name)}</span>${luoguAwardBadgeMarkup(ip)}`;
}
localStorage.removeItem("lanchat.luoguId");
localStorage.removeItem("lanchat.luoguName");
let ownLuoguId = localStorage.getItem("lanchat.cpoauthLuoguId") || "";
if (!validLuoguId(ownLuoguId)) ownLuoguId = "";
let ownLuoguName = localStorage.getItem("lanchat.cpoauthLuoguName") || "";
let ownBio = localStorage.getItem("lanchat.profileBio") || "";
if ([...ownBio].length > 60) ownBio = [...ownBio].slice(0, 60).join("");
let luoguAwardInfoById = {};
try {
  const savedAwardInfo = JSON.parse(localStorage.getItem("lanchat.luoguAwardInfo") || "{}");
  if (savedAwardInfo && typeof savedAwardInfo === "object" && !Array.isArray(savedAwardInfo)) {
    for (const [id, info] of Object.entries(savedAwardInfo)) {
      if (!validLuoguId(id) || !info || typeof info !== "object") continue;
      const ccfLevel = Number(info.ccfLevel);
      if (!Number.isInteger(ccfLevel) || ccfLevel < 0 || ccfLevel > 100) continue;
      luoguAwardInfoById[id] = { ccfLevel, hasAwards: info.hasAwards === true };
    }
  }
} catch (error) {
  console.error("Could not restore Luogu award information:", error);
}
const requestedLuoguAwardInfo = new Set();
const ownBubbleAppearance = { showCard: true, textColor: "#ffffff" };
let settingsBubbleAppearanceOriginal = { ...ownBubbleAppearance };
let remoteBubbleAppearances = {};
try {
  const savedAppearance = JSON.parse(localStorage.getItem("lanchat.remoteBubbleAppearances") || "{}");
  if (savedAppearance && typeof savedAppearance === "object" && !Array.isArray(savedAppearance)) {
    remoteBubbleAppearances = savedAppearance;
    for (const appearance of Object.values(remoteBubbleAppearances)) {
      if (appearance && typeof appearance === "object") {
        appearance.cpoauthVerified = false;
        appearance.luoguId = "";
      }
    }
  }
} catch (error) {
  console.error("Could not restore shared chat bubble settings:", error);
}
try {
  const savedAppearance = JSON.parse(localStorage.getItem("lanchat.ownBubbleAppearance") || "{}");
  if (savedAppearance && typeof savedAppearance === "object" && !Array.isArray(savedAppearance)) {
    if (typeof savedAppearance.showCard === "boolean") {
      ownBubbleAppearance.showCard = savedAppearance.showCard;
    }
    if (/^#[0-9a-f]{6}$/i.test(savedAppearance.textColor || "")) {
      ownBubbleAppearance.textColor = savedAppearance.textColor;
    }
  }
} catch (error) {
  console.error("Could not restore own chat bubble settings:", error);
}

const accentPalettes = {
  purple: {
    light: ["#6750a4", "#ffffff", "#eaddff", "#21005d", "#625b71", "#ffffff", "#e8def8", "#1d192b", "#7d5260", "#ffffff", "#ffd8e4", "#31111d"],
    dark: ["#d0bcff", "#381e72", "#4f378b", "#eaddff", "#ccc2dc", "#332d41", "#4a4458", "#e8def8", "#efb8c8", "#492532", "#633b48", "#ffd8e4"],
  },
  blue: {
    light: ["#005ac1", "#ffffff", "#d8e2ff", "#001a41", "#565e71", "#ffffff", "#dce2f9", "#131b2c", "#715573", "#ffffff", "#f8d8f6", "#29132d"],
    dark: ["#adc6ff", "#002f65", "#00458b", "#d8e2ff", "#c0c6dc", "#292e3f", "#41475a", "#dce2f9", "#debce0", "#402843", "#583e5b", "#f8d8f6"],
  },
  teal: {
    light: ["#006a60", "#ffffff", "#75f8e5", "#00201c", "#4a635f", "#ffffff", "#cde8e1", "#06201c", "#4b607c", "#ffffff", "#d3e4ff", "#061c35"],
    dark: ["#53dbc8", "#003731", "#005047", "#75f8e5", "#b1ccc5", "#1c3531", "#334b46", "#cde8e1", "#b4c7e9", "#1f314b", "#364863", "#d3e4ff"],
  },
  rose: {
    light: ["#ba1a45", "#ffffff", "#ffd9df", "#400010", "#76565d", "#ffffff", "#f4dde1", "#2b151a", "#815343", "#ffffff", "#ffdccb", "#311306"],
    dark: ["#ffb2bd", "#67001d", "#8f1132", "#ffd9df", "#e6bdc5", "#43292e", "#5c3f45", "#ffd9df", "#f2bfa6", "#492a1d", "#623f2f", "#ffdccb"],
  },
  white: {
    light: ["#ffffff", "#111111", "#ffffff", "#111111", "#ffffff", "#111111", "#f5f5f5", "#111111", "#ffffff", "#111111", "#f5f5f5", "#111111"],
    dark: ["#ffffff", "#111111", "#ffffff", "#111111", "#ffffff", "#111111", "#f5f5f5", "#111111", "#ffffff", "#111111", "#f5f5f5", "#111111"],
  },
};

const accentColorTokens = [
  "primary", "on-primary", "primary-container", "on-primary-container",
  "secondary", "on-secondary", "secondary-container", "on-secondary-container",
  "tertiary", "on-tertiary", "tertiary-container", "on-tertiary-container",
];

function applyAccentColor() {
  const dark = isDarkTheme();
  const palette = accentPalettes[accentColor][dark ? "dark" : "light"];
  const root = document.documentElement;
  root.dataset.accent = accentColor;
  accentColorTokens.forEach((token, index) => {
    root.style.setProperty(`--md-sys-color-${token}`, palette[index]);
  });
  const surfaceContainers = dark
    ? {
        "surface-container-lowest": ["#0f0d13", 96],
        "surface-container-low": ["#1d1b20", 94],
        "surface-container": ["#211f26", 92],
        "surface-container-high": ["#2b2930", 89],
        "surface-container-highest": ["#36343b", 86],
      }
    : {
        "surface-container-lowest": ["#ffffff", 98],
        "surface-container-low": ["#f7f2fa", 96],
        "surface-container": ["#f3edf7", 93],
        "surface-container-high": ["#ece6f0", 90],
        "surface-container-highest": ["#e6e0e9", 87],
      };
  for (const [token, [surface, basePercent]] of Object.entries(surfaceContainers)) {
    root.style.setProperty(`--md-sys-color-${token}`,
      `color-mix(in srgb, ${surface} ${basePercent}%, ${palette[0]} ${100 - basePercent}%)`);
  }
  root.style.setProperty(
    "--md-sys-color-surface-variant",
    `color-mix(in srgb, ${dark ? "#49454f" : "#e7e0ec"} 82%, ${palette[0]} 18%)`
  );
  root.style.setProperty(
    "--md-sys-color-outline-variant",
    `color-mix(in srgb, ${dark ? "#49454f" : "#cac4d0"} 80%, ${palette[0]} 20%)`
  );
  root.style.setProperty("--md-sys-color-surface", dark ? "#141218" : "#fef7ff");
  root.style.setProperty("--md-sys-color-on-surface", dark ? "#e6e0e9" : "#1d1b20");
  root.style.setProperty("--md-sys-color-on-surface-variant", dark ? "#cac4d0" : "#49454f");
  root.style.setProperty("--md-sys-color-outline", dark ? "#938f99" : "#79747e");
  root.style.setProperty("--md-sys-color-inverse-surface", dark ? "#e6e0e9" : "#322f35");
  root.style.setProperty("--md-sys-color-inverse-on-surface", dark ? "#322f35" : "#f5eff7");
  for (const choice of document.querySelectorAll(".accent-choice")) {
    const selected = choice.dataset.accent === accentColor;
    choice.setAttribute("aria-checked", String(selected));
    choice.classList.toggle("selected", selected);
  }
}

function applyAnimationSpeed() {
  const durationScale = 100 / animationSpeed;
  const root = document.documentElement;
  root.style.setProperty("--md-sys-motion-duration-short", `${200 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-medium", `${300 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-short1", `${50 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-short2", `${100 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-short3", `${150 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-short4", `${200 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-medium1", `${250 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-medium2", `${300 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-medium3", `${350 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-medium4", `${400 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-long1", `${450 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-long2", `${500 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-long3", `${550 * durationScale}ms`);
  root.style.setProperty("--md-sys-motion-duration-long4", `${600 * durationScale}ms`);
  root.style.setProperty("--app-motion-message-duration", `${260 * durationScale}ms`);
  root.style.setProperty("--app-motion-toast-close-duration", `${260 * durationScale}ms`);
  $("setting-animation-speed").value = String(animationSpeed);
  $("setting-animation-speed-value").value = `${(animationSpeed / 100).toFixed(1)}×`;
  $("setting-animation-speed-value").textContent = `${(animationSpeed / 100).toFixed(1)}×`;
}

function syncNotificationTheme() {
  const theme = themePreference === "system"
    ? (systemDarkMode.matches ? "dark" : "light")
    : themePreference;
  post({ type: "setNotificationTheme", theme });
}

systemDarkMode.addEventListener("change", () => {
  if (themePreference === "system") {
    applyTheme();
    refreshBubbleContrast();
    syncNotificationTheme();
  }
});

function setChatFontSize(value) {
  chatFontSize = Math.max(14, Math.min(22, Number(value) || 16));
  localStorage.setItem("lanchat.chatFontSize", String(chatFontSize));
  document.documentElement.style.setProperty("--chat-font-size", `${chatFontSize}px`);
  $("setting-chat-size-value").value = `${chatFontSize} px`;
  $("setting-chat-size-value").textContent = `${chatFontSize} px`;
}

applyTheme();

function refreshLocalIpsUntilLoaded() {
  localIpRefreshTimer = null;
  if (state.localIps.length) return;
  post({ type: "getState" });
  if (!state.localIps.length) {
    localIpRefreshTimer = setTimeout(refreshLocalIpsUntilLoaded, 1000);
  }
}

function chatKey(c) { return c ? c.type + ":" + c.id : null; }
function isChatNotificationsMuted(chat) {
  return Boolean(chat && chatNotificationPreferences[chatKey(chat)] === true);
}
function setChatNotificationsMuted(chat, muted) {
  if (!chat) return;
  const key = chatKey(chat);
  if (muted) chatNotificationPreferences[key] = true;
  else delete chatNotificationPreferences[key];
  localStorage.setItem("lanchat.chatNotifications", JSON.stringify(chatNotificationPreferences));
  post({ type: "setChatNotificationPreference", chatKey: key, enabled: !muted });
  render();
}
function currentMessages() {
  const k = chatKey(state.currentChat);
  return k ? (state.messages[k] || []) : [];
}
function escapeHtml(s) {
  return (s || "").replace(/[&<>"']/g, c => ({
    "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"
  }[c]));
}
const markdownRenderer = new window.marked.Renderer();
markdownRenderer.html = token => escapeHtml(token.text);
window.marked.use(window.markedKatex({
  nonStandard: true,
  throwOnError: false,
  maxExpand: 1000,
  strict: false,
  trust: false,
}));

function normalizeKatexDelimiters(value) {
  let source = String(value || "");
  source = source.replace(/\\\[([\s\S]*?)\\\]/g, (_, expression) =>
    `$$${expression.trim()}$$`);
  source = source.replace(/\\\(([\s\S]*?)\\\)/g, (_, expression) =>
    `$${expression.trim()}$`);
  return source;
}

function limitMarkdownQuoteDepth(value) {
  let inFence = false;
  let fenceMarker = "";
  return String(value || "").split("\n").filter(line => {
    const fence = /^\s{0,3}(`{3,}|~{3,})/.exec(line);
    if (fence) {
      if (!inFence) {
        inFence = true;
        fenceMarker = fence[1][0];
      } else if (fence[1][0] === fenceMarker) {
        inFence = false;
      }
      return true;
    }
    if (inFence) return true;
    const quote = /^ {0,3}(?:> ?)+/.exec(line);
    return !quote || (quote[0].match(/>/g) || []).length <= 6;
  }).join("\n");
}

function renderMarkdown(value) {
  const html = window.marked.parse(normalizeKatexDelimiters(limitMarkdownQuoteDepth(value)), {
    gfm: true,
    breaks: true,
    html: true,
    renderer: markdownRenderer,
  });
  const fragment = window.DOMPurify.sanitize(html, {
    RETURN_DOM_FRAGMENT: true,
    FORBID_TAGS: ["iframe", "form", "input", "button", "audio", "video", "source", "object", "embed"],
  });
  for (const image of fragment.querySelectorAll("img[src]")) {
    let url;
    try {
      url = new URL(image.getAttribute("src"));
    } catch {
      image.remove();
      continue;
    }
    if (url.protocol !== "http:" && url.protocol !== "https:") {
      image.remove();
      continue;
    }
    image.src = url.href;
    image.className = "markdown-image";
    image.loading = "lazy";
    image.decoding = "async";
    image.referrerPolicy = "no-referrer";
  }
  for (const link of fragment.querySelectorAll("a[href]")) {
    let url;
    try {
      url = new URL(link.getAttribute("href"));
    } catch {
      link.removeAttribute("href");
      continue;
    }
    if (url.protocol !== "http:" && url.protocol !== "https:") {
      link.removeAttribute("href");
      continue;
    }
    link.href = url.href;
    link.target = "_blank";
    link.rel = "noopener noreferrer";
  }
  return fragment;
}
function updateKatexOverflow(root) {
  for (const display of root.querySelectorAll(".markdown-body .katex-display")) {
    display.classList.toggle("katex-overflow", display.scrollWidth > display.clientWidth + 1);
  }
  for (const formula of root.querySelectorAll(".markdown-body .katex")) {
    if (formula.parentElement?.classList.contains("katex-display")) continue;
    formula.classList.toggle("katex-overflow", formula.scrollWidth > formula.clientWidth + 1);
  }
}
let katexOverflowResizeFrame = 0;
window.addEventListener("resize", () => {
  if (katexOverflowResizeFrame) return;
  katexOverflowResizeFrame = requestAnimationFrame(() => {
    katexOverflowResizeFrame = 0;
    updateKatexOverflow($("messages"));
  });
});
$("messages").addEventListener("click", event => {
  const link = event.target.closest?.(".markdown-body a[href]");
  if (!link || !$("messages").contains(link)) return;
  const url = new URL(link.href);
  if (url.protocol !== "http:" && url.protocol !== "https:") return;
  event.preventDefault();
  if (wv) {
    post({ type: "openExternalUrl", url: url.href });
  } else {
    window.open(url.href, "_blank", "noopener,noreferrer");
  }
});
function renderedMessageCharacterCount(value) {
  const fragment = renderMarkdown(value);
  const walker = document.createTreeWalker(fragment, NodeFilter.SHOW_TEXT);
  const invisibleFormat = /\p{Cf}/u;
  let count = 0;
  while (walker.nextNode()) {
    const textNode = walker.currentNode;
    const parent = textNode.parentElement;
    if (parent?.closest(".katex-mathml")) continue;
    const text = textNode.nodeValue || "";
    if (!text.trim() && !parent?.closest("pre, code")) continue;
    for (const character of text) {
      if (!invisibleFormat.test(character)) count++;
    }
  }
  count += fragment.querySelectorAll("br").length;
  return count;
}
function createMessageTimeElement(message) {
  const sentAt = Number(message.sentAt);
  const receivedAt = Number(message.receivedAt);
  const timestamp = Number.isFinite(sentAt) && sentAt > 0 ? sentAt : receivedAt;
  if (!Number.isFinite(timestamp) || timestamp <= 0) return null;
  const date = new Date(timestamp);
  if (Number.isNaN(date.getTime())) return null;
  const time = document.createElement("time");
  time.className = "msg-time";
  time.dateTime = date.toISOString();
  time.title = date.toLocaleString();
  time.textContent = date.toLocaleTimeString("zh-CN", {
    hour: "2-digit",
    minute: "2-digit",
    hour12: false,
  });
  return time;
}
function updateMessageCounter() {
  const input = $("input");
  const counter = $("message-counter");
  const send = $("send");
  if (!input || !counter || !send) return;
  const count = renderedMessageCharacterCount(input.value);
  counter.textContent = `${count} / ${MAX_MESSAGE_CHARACTERS}`;
  counter.classList.toggle("message-counter-over", count > MAX_MESSAGE_CHARACTERS);
  const chat = state.currentChat;
  const peerBlocked = chat?.type === "peer" && isPeerBlocked(chat.id);
  const peerOnline = chat?.type === "group" ||
    (chat?.type === "peer" && state.online.some(peer => peer.ip === chat.id));
  send.disabled = !peerOnline || peerBlocked || count > MAX_MESSAGE_CHARACTERS;
}
function formatFileSize(bytes) {
  if (!bytes) return "0 B";
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  if (bytes < 1024 * 1024 * 1024) return `${(bytes / 1024 / 1024).toFixed(2)} MB`;
  return `${(bytes / 1024 / 1024 / 1024).toFixed(2)} GB`;
}
function isPreviewableImage(name, mimeType = "") {
  const type = (mimeType || "").toLowerCase();
  if (type.startsWith("image/")) return previewableImageTypes.has(type);
  return /\.(apng|avif|bmp|gif|jpe?g|png|webp)$/i.test(name || "");
}
function localFileUrl(path) {
  const normalized = String(path || "").replace(/\\/g, "/");
  const drivePath = /^([a-z]:)\/(.*)$/i.exec(normalized);
  if (!drivePath) return "";
  const pathSegments = drivePath[2].split("/").map(encodeURIComponent);
  return `file:///${drivePath[1]}/${pathSegments.join("/")}`;
}
const bubbleAssetVersions = new Map();
let bubbleAssetVersionCounter = Date.now();
function bubbleAssetVersion(path) {
  let version = bubbleAssetVersions.get(path);
  if (version === undefined) {
    bubbleAssetVersionCounter = Math.max(Date.now(), bubbleAssetVersionCounter + 1);
    version = bubbleAssetVersionCounter;
    bubbleAssetVersions.set(path, version);
  }
  return version;
}
function invalidateBubbleAsset(path) {
  if (!path) return;
  bubbleAssetVersionCounter = Math.max(Date.now(), bubbleAssetVersionCounter + 1);
  bubbleAssetVersions.set(path, bubbleAssetVersionCounter);
  bubbleStyleCache.delete(path);
}
function bubbleAssetUrl(path) {
  const url = localFileUrl(path);
  return url ? `${url}?v=${bubbleAssetVersion(path)}` : "";
}
function relativeLuminance(color) {
  const linear = color.map(value => {
    const channel = value / 255;
    return channel <= 0.04045 ? channel / 12.92 : ((channel + 0.055) / 1.055) ** 2.4;
  });
  return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];
}
function colorContrast(first, second) {
  const a = relativeLuminance(first);
  const b = relativeLuminance(second);
  return (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
}
const bubbleStyleCache = new Map();
const BUBBLE_LONG_HEIGHT = 180;
const bubbleMediaStates = new WeakMap();
const bubbleMediaObjectUrls = new WeakMap();
const bubbleMediaWorkerRequests = new Map();
let bubbleMediaWorkerRequestId = 0;
let bubbleMediaWorker = null;
function initializeBubbleMediaWorker() {
  if (typeof Worker !== "function" || typeof OffscreenCanvas !== "function" ||
      typeof createImageBitmap !== "function") return null;
  const source = `
    const luminance = color => {
      const linear = color.map(channel => {
        const value = channel / 255;
        return value <= 0.04045 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4;
      });
      return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];
    };
    const contrast = (first, second) => {
      const a = luminance(first);
      const b = luminance(second);
      return (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
    };
    self.onmessage = async event => {
      const { requestId, bitmap, baseColor, darkTheme, freeze } = event.data;
      try {
        const sampleCanvas = new OffscreenCanvas(16, 16);
        const sampleContext = sampleCanvas.getContext("2d", { willReadFrequently: true });
        if (!sampleContext) throw new Error("Could not create bubble sampling context");
        sampleContext.fillStyle = baseColor;
        sampleContext.fillRect(0, 0, 16, 16);
        sampleContext.drawImage(bitmap, 0, 0, 16, 16);
        const pixels = sampleContext.getImageData(0, 0, 16, 16).data;
        const average = [0, 0, 0];
        let minimumContrast = Number.POSITIVE_INFINITY;
        for (let index = 0; index < pixels.length; index += 4) {
          const color = [pixels[index], pixels[index + 1], pixels[index + 2]];
          average[0] += color[0];
          average[1] += color[1];
          average[2] += color[2];
        }
        const averageColor = average.map(channel => Math.round(channel / 256));
        const inverse = averageColor.map(channel => 255 - channel);
        for (let index = 0; index < pixels.length; index += 4) {
          minimumContrast = Math.min(minimumContrast, contrast(inverse, [
            pixels[index], pixels[index + 1], pixels[index + 2]
          ]));
        }
        const imageIsDark = luminance(averageColor) < 0.5;
        const needsPlate = minimumContrast < 4.5;
        const result = {
          style: {
            text: needsPlate
              ? darkTheme ? "#ffffff" : imageIsDark ? "#000000" : "#ffffff"
              : "rgb(" + inverse.join(" ") + ")",
            plate: darkTheme
              ? "rgba(0, 0, 0, .58)"
              : imageIsDark ? "rgba(255, 255, 255, .58)" : "rgba(0, 0, 0, .58)",
            needsPlate
          }
        };
        if (freeze) {
          const scale = Math.min(1, 720 / Math.max(bitmap.width, bitmap.height));
          const canvas = new OffscreenCanvas(
            Math.max(1, Math.round(bitmap.width * scale)),
            Math.max(1, Math.round(bitmap.height * scale))
          );
          const context = canvas.getContext("2d");
          if (!context) throw new Error("Could not create bubble image context");
          context.drawImage(bitmap, 0, 0, canvas.width, canvas.height);
          result.frozenImage = await canvas.convertToBlob({ type: "image/png" });
        }
        self.postMessage({ requestId, result });
      } catch (error) {
        self.postMessage({
          requestId,
          error: error instanceof Error ? error.message : String(error)
        });
      } finally {
        bitmap.close();
      }
    };
  `;
  try {
    const workerUrl = URL.createObjectURL(
      new Blob([source], { type: "text/javascript" })
    );
    const worker = new Worker(workerUrl);
    window.addEventListener("pagehide", () => {
      worker.terminate();
      URL.revokeObjectURL(workerUrl);
    }, { once: true });
    worker.onmessage = event => {
      const pending = bubbleMediaWorkerRequests.get(event.data.requestId);
      if (!pending) return;
      bubbleMediaWorkerRequests.delete(event.data.requestId);
      if (event.data.error) pending.reject(new Error(event.data.error));
      else pending.resolve(event.data.result);
    };
    worker.onerror = event => {
      console.error("Chat bubble worker failed:", event.message);
      for (const pending of bubbleMediaWorkerRequests.values()) {
        pending.reject(new Error(event.message || "Chat bubble worker failed"));
      }
      bubbleMediaWorkerRequests.clear();
      worker.terminate();
      bubbleMediaWorker = null;
    };
    return worker;
  } catch (error) {
    console.warn("Could not start the chat bubble worker:", error);
    return null;
  }
}
bubbleMediaWorker = initializeBubbleMediaWorker();
function processBubbleMediaInWorker(bitmap, options) {
  if (!bubbleMediaWorker) {
    return Promise.reject(new Error("Chat bubble worker is unavailable"));
  }
  const requestId = ++bubbleMediaWorkerRequestId;
  return new Promise((resolve, reject) => {
    bubbleMediaWorkerRequests.set(requestId, { resolve, reject });
    try {
      bubbleMediaWorker.postMessage({ requestId, bitmap, ...options }, [bitmap]);
    } catch (error) {
      bubbleMediaWorkerRequests.delete(requestId);
      reject(error);
    }
  });
}
const bubbleMediaResizeObserver = new ResizeObserver(entries => {
  for (const entry of entries) {
    const message = entry.target;
    if (!message.isConnected) {
      bubbleMediaResizeObserver.unobserve(message);
      continue;
    }
    const isLong = message.getBoundingClientRect().height >= BUBBLE_LONG_HEIGHT;
    void setBubbleMediaSegments(message, isLong);
  }
});
const bubbleMediaVisibilityObserver = new IntersectionObserver(entries => {
  for (const entry of entries) {
    const message = entry.target;
    const state = bubbleMediaStates.get(message);
    if (!state || !message.isConnected) {
      bubbleMediaVisibilityObserver.unobserve(message);
      continue;
    }
    state.isVisible = entry.isIntersecting;
    const layer = message.querySelector(".bubble-media");
    if (!state.isVisible) {
      for (const video of layer?.querySelectorAll("video") || []) video.pause();
      continue;
    }
    if (!state.started) {
      state.started = true;
      const source = state.source;
      source.src = source.dataset.bubbleSrc;
      delete source.dataset.bubbleSrc;
      if (source instanceof HTMLVideoElement) source.load();
      continue;
    }
    if (state.loaded && !state.processing) {
      void setBubbleMediaSegments(message,
        message.getBoundingClientRect().height >= BUBBLE_LONG_HEIGHT);
    }
    if (state.loaded && state.source instanceof HTMLVideoElement &&
        isBubbleVideoAnimated(message)) {
      for (const video of layer?.querySelectorAll("video") || [state.source]) {
        if (video.readyState >= 2) {
          video.play().catch(error =>
            console.warn("Could not resume a visible chat bubble video:", error));
        }
      }
    }
  }
}, { threshold: 0 });
function bubblePathForMessage(message) {
  return message.me ? ownBubblePath : remoteBubblePaths[message.from] || "";
}
function isPotentiallyAnimatedBubbleImage(path) {
  return /\.(gif|apng|webp|avif)$/i.test(path);
}
function bubbleAppearanceForMessage(message) {
  if (message.classList.contains("me")) return ownBubbleAppearance;
  const appearance = remoteBubbleAppearances[message.dataset.senderIp];
  if (!appearance || typeof appearance !== "object") return null;
  return {
    showCard: appearance.showCard !== false,
    textColor: /^#[0-9a-f]{6}$/i.test(appearance.textColor || "")
      ? appearance.textColor : "#ffffff",
  };
}
function applyBubbleStyleToMessage(message, style) {
  const appearance = bubbleAppearanceForMessage(message);
  const showCard = appearance?.showCard !== false;
  message.style.setProperty("--bubble-text",
    !showCard && appearance ? appearance.textColor : style.text);
  message.style.setProperty("--bubble-plate", style.plate);
  message.classList.toggle("bubble-needs-plate", showCard && style.needsPlate);
}
function applyBubbleStyle(path, style) {
  bubbleStyleCache.set(path, style);
  for (const message of document.querySelectorAll(".msg[data-bubble-path]")) {
    if (message.dataset.bubblePath !== path) continue;
    applyBubbleStyleToMessage(message, style);
  }
}
function applyBubbleAppearances() {
  for (const message of document.querySelectorAll(".msg[data-bubble-path]")) {
    const style = bubbleStyleCache.get(message.dataset.bubblePath);
    if (style) applyBubbleStyleToMessage(message, style);
  }
}
function bubbleAppearancePayload() {
  return {
    type: "setBubbleAppearance",
    showCard: ownBubbleAppearance.showCard,
    textColor: ownBubbleAppearance.textColor,
    luoguId: ownLuoguId,
    cpoauthVerified: Boolean(ownLuoguId),
    bio: ownBio,
  };
}
function saveOwnBubbleAppearance() {
  localStorage.setItem("lanchat.ownBubbleAppearance", JSON.stringify(ownBubbleAppearance));
  localStorage.setItem("lanchat.cpoauthLuoguId", ownLuoguId);
  localStorage.setItem("lanchat.profileBio", ownBio);
  post(bubbleAppearancePayload());
  applyBubbleAppearances();
}
function sampleBubbleBackgroundOnMain(message, media, path) {
  if ((media instanceof HTMLVideoElement && media.readyState < 2) ||
      (media instanceof HTMLImageElement && !media.complete)) return;
  try {
    const canvas = document.createElement("canvas");
    canvas.width = 16;
    canvas.height = 16;
    const context = canvas.getContext("2d", { willReadFrequently: true });
    if (!context) throw new Error("Could not sample chat bubble media");
    const token = message.classList.contains("me")
      ? "--md-sys-color-primary" : "--md-sys-color-surface-container-high";
    context.fillStyle = getComputedStyle(document.documentElement).getPropertyValue(token).trim();
    context.fillRect(0, 0, 16, 16);
    context.drawImage(media, 0, 0, 16, 16);
    const pixels = context.getImageData(0, 0, 16, 16).data;
    const average = [0, 0, 0];
    for (let index = 0; index < pixels.length; index += 4) {
      average[0] += pixels[index];
      average[1] += pixels[index + 1];
      average[2] += pixels[index + 2];
    }
    const averageColor = average.map(channel => Math.round(channel / 256));
    const inverse = averageColor.map(channel => 255 - channel);
    const imageIsDark = relativeLuminance(averageColor) < 0.5;
    let minimumContrast = Number.POSITIVE_INFINITY;
    for (let index = 0; index < pixels.length; index += 4) {
      minimumContrast = Math.min(minimumContrast,
        colorContrast(inverse, [pixels[index], pixels[index + 1], pixels[index + 2]]));
    }
    const needsPlate = minimumContrast < 4.5;
    const darkTheme = isDarkTheme();
    const style = {
      text: needsPlate
        ? darkTheme ? "#ffffff" : imageIsDark ? "#000000" : "#ffffff"
        : `rgb(${inverse.join(" ")})`,
      plate: darkTheme
        ? "rgba(0, 0, 0, .58)"
        : imageIsDark ? "rgba(255, 255, 255, .58)" : "rgba(0, 0, 0, .58)",
      needsPlate,
    };
    applyBubbleStyle(path, style);
  } catch (error) {
    console.warn("Could not sample a shared chat bubble; using a contrast plate:", error);
    applyBubbleStyle(path, {
      text: isDarkTheme() ? "#ffffff" : "#000000",
      plate: isDarkTheme() ? "rgba(0, 0, 0, .58)" : "rgba(255, 255, 255, .58)",
      needsPlate: true,
    });
  }
}
function freezeBubbleImageOnMain(message, media) {
  try {
    const scale = Math.min(1, 720 / Math.max(media.naturalWidth, media.naturalHeight));
    const canvas = document.createElement("canvas");
    canvas.width = Math.max(1, Math.round(media.naturalWidth * scale));
    canvas.height = Math.max(1, Math.round(media.naturalHeight * scale));
    const context = canvas.getContext("2d");
    if (!context) throw new Error("Canvas 2D context is unavailable");
    context.drawImage(media, 0, 0, canvas.width, canvas.height);
    replaceBubbleImageWithFrozenFrame(message, media, canvas.toDataURL("image/png"));
  } catch (error) {
    console.warn("Could not freeze an older animated chat bubble:", error);
  }
}
function replaceBubbleImageWithFrozenFrame(message, media, source) {
  if (!media.isConnected || !message.isConnected) return;
  const frozenImage = document.createElement("img");
  frozenImage.className = "bubble-media-full";
  frozenImage.alt = "";
  frozenImage.draggable = false;
  if (source instanceof Blob) {
    const previousUrl = bubbleMediaObjectUrls.get(message);
    if (previousUrl) URL.revokeObjectURL(previousUrl);
    const objectUrl = URL.createObjectURL(source);
    bubbleMediaObjectUrls.set(message, objectUrl);
    frozenImage.src = objectUrl;
  } else {
    frozenImage.src = source;
  }
  media.replaceWith(frozenImage);
  const state = bubbleMediaStates.get(message);
  if (state?.source === media) state.source = frozenImage;
}
async function sampleBubbleBackground(message, media, path, freeze = false) {
  if ((media instanceof HTMLVideoElement && media.readyState < 2) ||
      (media instanceof HTMLImageElement && !media.complete)) return;
  const state = bubbleMediaStates.get(message);
  if (state?.processing) return;
  if (state) state.processing = true;
  try {
    if (!bubbleMediaWorker || typeof createImageBitmap !== "function") {
      sampleBubbleBackgroundOnMain(message, media, path);
      if (freeze && media instanceof HTMLImageElement) {
        freezeBubbleImageOnMain(message, media);
      }
      return;
    }
    const token = message.classList.contains("me")
      ? "--md-sys-color-primary" : "--md-sys-color-surface-container-high";
    const bitmap = await createImageBitmap(media);
    const result = await processBubbleMediaInWorker(bitmap, {
      baseColor: getComputedStyle(document.documentElement)
        .getPropertyValue(token).trim(),
      darkTheme: isDarkTheme(),
      freeze,
    });
    if (!message.isConnected || message.dataset.bubblePath !== path) return;
    applyBubbleStyle(path, result.style);
    if (result.frozenImage) {
      replaceBubbleImageWithFrozenFrame(message, media, result.frozenImage);
    }
  } catch (error) {
    console.warn("Could not process shared chat bubble in a worker; using main thread fallback:", error);
    if (message.isConnected && message.dataset.bubblePath === path) {
      sampleBubbleBackgroundOnMain(message, media, path);
      if (freeze && media instanceof HTMLImageElement) {
        freezeBubbleImageOnMain(message, media);
      }
    }
  } finally {
    if (state) {
      state.processing = false;
      state.loaded = true;
      if (state.isVisible && message.isConnected) {
        void setBubbleMediaSegments(message,
          message.getBoundingClientRect().height >= BUBBLE_LONG_HEIGHT);
      }
    }
  }
}
function waitForBubbleMedia(media) {
  const isVideo = media instanceof HTMLVideoElement;
  const isReady = () => isVideo
    ? media.readyState >= 2
    : media.complete && media.naturalWidth > 0;
  if (isReady()) return Promise.resolve();
  return new Promise((resolve, reject) => {
    const readyEvent = isVideo ? "loadeddata" : "load";
    const cleanup = () => {
      media.removeEventListener(readyEvent, onReady);
      media.removeEventListener("error", onError);
    };
    const onReady = () => {
      if (!isReady()) return;
      cleanup();
      resolve();
    };
    const onError = () => {
      cleanup();
      reject(new Error("Could not load segmented chat bubble media"));
    };
    media.addEventListener(readyEvent, onReady);
    media.addEventListener("error", onError);
    if (isVideo) {
      media.preload = "auto";
      media.load();
    }
  });
}
function configureBubbleVideoLoop(video) {
  video.loop = Number.isFinite(video.duration) && video.duration <= 5;
}
function isBubbleVideoAnimated(message) {
  return message.dataset.animateBubbleVideo !== "false";
}
function configureBubbleVideoPlayback(video) {
  configureBubbleVideoLoop(video);
  if (!Number.isFinite(video.duration) ||
      video.duration <= BUBBLE_VIDEO_SPLIT_DURATION_SECONDS) {
    video.ontimeupdate = null;
    return;
  }
  let skippedMiddle = video.currentTime >= BUBBLE_VIDEO_HEAD_SECONDS;
  video.ontimeupdate = () => {
    if (skippedMiddle || video.currentTime < BUBBLE_VIDEO_HEAD_SECONDS) return;
    skippedMiddle = true;
    video.currentTime = video.duration - BUBBLE_VIDEO_TAIL_SECONDS;
  };
}
function configureBubbleVideoSegment(video, start, end) {
  video.loop = false;
  video.currentTime = start;
  video.ontimeupdate = () => {
    if (video.currentTime < end) return;
    video.pause();
  };
}
function clearBubbleVideoSegment(video) {
  video.ontimeupdate = null;
  configureBubbleVideoLoop(video);
}
function createBubbleMediaSegment(name) {
  const segment = document.createElement("div");
  segment.className = `bubble-media-segment bubble-media-${name}`;
  return segment;
}
async function setBubbleMediaSegments(message, isLong) {
  const layer = message.querySelector(".bubble-media");
  if (!layer) return;
  const state = bubbleMediaStates.get(message);
  if (!state || !state.isVisible || !state.loaded || state.processing) return;
  const source = state.source;
  if (!source) return;
  if (source instanceof HTMLVideoElement && !isBubbleVideoAnimated(message)) return;
  if (!isLong) {
    state.generation++;
    state.loading = false;
    const tailVideo = layer.querySelector(".bubble-media-tail video");
    if (source instanceof HTMLVideoElement && tailVideo && source.readyState >= 1 &&
        tailVideo.readyState >= 1 && Number.isFinite(tailVideo.currentTime)) {
      try {
        source.currentTime = tailVideo.currentTime;
      } catch (error) {
        console.warn("Could not synchronize a short chat bubble video:", error);
      }
    }
    if (source instanceof HTMLVideoElement) {
      clearBubbleVideoSegment(source);
      configureBubbleVideoPlayback(source);
    }
    const head = layer.querySelector(".bubble-media-head");
    if (head?.contains(source)) {
      source.className = "bubble-media-full";
      layer.insertBefore(source, head);
    }
    layer.querySelectorAll(".bubble-media-segment").forEach(segment => segment.remove());
    layer.classList.remove("bubble-media-segmented");
    message.classList.remove("bubble-long");
    if (source instanceof HTMLVideoElement && source.paused) {
      source.play().catch(error => console.warn("Could not resume a chat bubble video:", error));
    }
    return;
  }
  if (layer.classList.contains("bubble-media-segmented") || state.loading) return;
  state.loading = true;
  const generation = ++state.generation;
  const head = createBubbleMediaSegment("head");
  const tail = createBubbleMediaSegment("tail");
  const tailMedia = source.cloneNode(false);
  tailMedia.className = "bubble-media-segment-item";
  if (tailMedia instanceof HTMLVideoElement) {
    tailMedia.pause();
    tailMedia.muted = true;
    tailMedia.loop = false;
    tailMedia.playsInline = true;
    tailMedia.preload = "auto";
    tailMedia.addEventListener("loadedmetadata", () => configureBubbleVideoLoop(tailMedia), { once: true });
  }
  tail.appendChild(tailMedia);
  layer.append(head, tail);
  try {
    await waitForBubbleMedia(tailMedia);
    if (state.generation !== generation || !state.isVisible || !message.isConnected ||
        message.getBoundingClientRect().height < BUBBLE_LONG_HEIGHT) {
      head.remove();
      tail.remove();
      return;
    }
    if (source instanceof HTMLVideoElement) {
      if (tailMedia instanceof HTMLVideoElement && tailMedia.readyState >= 1 &&
          Number.isFinite(tailMedia.duration) &&
          tailMedia.duration > BUBBLE_VIDEO_SPLIT_DURATION_SECONDS) {
        const headEnd = BUBBLE_VIDEO_HEAD_SECONDS;
        const tailStart = tailMedia.duration - BUBBLE_VIDEO_TAIL_SECONDS;
        configureBubbleVideoSegment(source, 0, headEnd);
        configureBubbleVideoSegment(tailMedia, tailStart, tailMedia.duration);
      }
    }
    source.className = "bubble-media-segment-item";
    head.appendChild(source);
    layer.classList.add("bubble-media-segmented");
    message.classList.add("bubble-long");
    if (tailMedia instanceof HTMLVideoElement) {
      tailMedia.play().catch(error => console.warn("Could not play segmented chat bubble video:", error));
    }
  } catch (error) {
    head.remove();
    tail.remove();
    if (state.generation === generation) {
      console.warn("Could not prepare segmented chat bubble media:", error);
    }
  } finally {
    if (state.generation === generation) state.loading = false;
  }
}
function addBubbleMedia(message, path, animateMedia = true) {
  const url = bubbleAssetUrl(path);
  if (!url) {
    console.error("Invalid shared chat bubble path:", path);
    return;
  }
  message.classList.add("has-bubble-media");
  message.dataset.bubblePath = path;
  message.dataset.animateBubbleVideo = String(animateMedia);
  const cachedStyle = bubbleStyleCache.get(path);
  if (cachedStyle) {
    applyBubbleStyleToMessage(message, cachedStyle);
  }
  const mediaLayer = document.createElement("div");
  mediaLayer.className = "bubble-media";
  mediaLayer.setAttribute("aria-hidden", "true");
  const extension = /\.([a-z0-9]+)$/i.exec(path)?.[1].toLowerCase();
  const media = ["mp4", "webm"].includes(extension)
    ? document.createElement("video") : document.createElement("img");
  media.className = "bubble-media-full";
  media.dataset.bubbleSrc = url;
  const mediaState = {
    generation: 0,
    loading: false,
    source: media,
    started: false,
    loaded: false,
    isVisible: false,
    processing: false,
  };
  bubbleMediaStates.set(message, mediaState);
  if (media instanceof HTMLVideoElement) {
    media.muted = true;
    media.loop = false;
    media.playsInline = true;
    media.preload = "none";
    media.onloadedmetadata = () => {
      if (!Number.isFinite(media.duration) || media.duration <= 0 ||
          media.duration > MAX_BUBBLE_VIDEO_DURATION_SECONDS) {
        console.error("Shared chat bubble video has invalid or excessive duration:", path);
        mediaLayer.remove();
        bubbleMediaVisibilityObserver.unobserve(message);
        bubbleMediaResizeObserver.unobserve(message);
        message.classList.remove("has-bubble-media", "bubble-needs-plate", "bubble-long");
        delete message.dataset.bubblePath;
        return;
      }
      if (isBubbleVideoAnimated(message) && !message.classList.contains("bubble-long")) {
        configureBubbleVideoPlayback(media);
      } else if (!isBubbleVideoAnimated(message)) {
        media.pause();
        media.currentTime = 0;
      }
    };
    media.onloadeddata = () => {
      if (!isBubbleVideoAnimated(message)) {
        media.pause();
        if (media.currentTime !== 0) media.currentTime = 0;
      } else if (!message.classList.contains("bubble-long")) {
        configureBubbleVideoPlayback(media);
        media.play().catch(error => console.warn("Could not autoplay a chat bubble video:", error));
      }
      sampleBubbleBackground(message, media, path);
    };
  } else {
    media.alt = "";
    media.draggable = false;
    media.onload = () => {
      sampleBubbleBackground(message, media, path,
        !animateMedia && isPotentiallyAnimatedBubbleImage(path));
    };
  }
  media.onerror = () => {
    console.error("Could not load shared chat bubble media:", path);
    mediaLayer.remove();
    bubbleMediaVisibilityObserver.unobserve(message);
    bubbleMediaResizeObserver.unobserve(message);
    message.classList.remove("has-bubble-media", "bubble-needs-plate");
    delete message.dataset.bubblePath;
  };
  mediaLayer.appendChild(media);
  message.appendChild(mediaLayer);
  bubbleMediaResizeObserver.observe(message);
  bubbleMediaVisibilityObserver.observe(message);
  const style = bubbleStyleCache.get(path);
  if (style) {
    applyBubbleStyleToMessage(message, style);
  }
}
function renderBubbleProfilePreview() {
  const preview = $("bubble-profile-preview");
  if (!preview) return;
  const path = ownBubblePath;
  const version = path ? String(bubbleAssetVersion(path)) : "";
  if (preview.dataset.bubblePath === path &&
      preview.dataset.bubbleVersion === version) return;
  clearRenderedMessagesForElement(preview);
  preview.querySelector(".bubble-media")?.remove();
  preview.classList.remove("has-bubble-media", "bubble-needs-plate");
  preview.style.removeProperty("--bubble-text");
  preview.style.removeProperty("--bubble-plate");
  delete preview.dataset.bubblePath;
  delete preview.dataset.bubbleVersion;
  if (!path) return;
  addBubbleMedia(preview, path);
  preview.dataset.bubbleVersion = version;
}
const bubbleContrastRefreshInterval = 5000;
function refreshBubbleContrast(animateOnly = false) {
  const paths = new Set();
  const animatedPaths = new Set();
  for (const message of document.querySelectorAll(".msg.has-bubble-media")) {
    if (!bubbleMediaStates.get(message)?.isVisible) continue;
    const path = message.dataset.bubblePath;
    if (!path) continue;
    const isAnimated = message.dataset.animateBubbleVideo === "true" &&
      (/\.(mp4|webm)$/i.test(path) || isPotentiallyAnimatedBubbleImage(path));
    if (isAnimated) animatedPaths.add(path);
    if ((animateOnly && !isAnimated) || paths.has(path)) continue;
    paths.add(path);
    const media = message.querySelector(".bubble-media-tail img, .bubble-media-tail video") ||
      message.querySelector(".bubble-media-full");
    if (media) sampleBubbleBackground(message, media, path);
  }
  if (bubbleSampleTimer) clearInterval(bubbleSampleTimer);
  bubbleSampleTimer = animatedPaths.size
    ? window.setInterval(
      () => refreshBubbleContrast(true), bubbleContrastRefreshInterval
    )
    : 0;
}
function setBubbleStatus(text) {
  $("bubble-profile-status").textContent = text;
}
function finishBubbleProfileUpload() {
  bubbleProfileUploadPendingNative = false;
  bubbleProfileUploadInProgress = false;
  $("btn-bubble-profile").disabled = false;
  $("btn-clear-bubble-profile").disabled = false;
}
function imageSourceForMessage(message) {
  if ((Number(message.size) || 0) > MAX_IMAGE_PREVIEW_BYTES ||
      !isPreviewableImage(message.name, message.mimeType)) return "";
  return message.previewData || localFileUrl(message.savedPath);
}
async function createImageThumbnail(file) {
  const bitmap = await createImageBitmap(file);
  try {
    const scale = Math.min(1, 240 / bitmap.width, 150 / bitmap.height);
    let width = Math.max(1, Math.round(bitmap.width * scale));
    let height = Math.max(1, Math.round(bitmap.height * scale));
    for (const quality of [0.78, 0.66, 0.54, 0.42, 0.3]) {
      const canvas = document.createElement("canvas");
      canvas.width = width;
      canvas.height = height;
      const context = canvas.getContext("2d");
      if (!context) throw new Error("Could not create a thumbnail canvas");
      context.drawImage(bitmap, 0, 0, width, height);
      const blob = await new Promise(resolve => canvas.toBlob(resolve, "image/webp", quality));
      if (!blob) throw new Error("Browser could not encode the image thumbnail");
      if (blob.size <= 11 * 1024) {
        const dataUrl = await new Promise((resolve, reject) => {
          const reader = new FileReader();
          reader.onload = () => resolve(reader.result);
          reader.onerror = () => reject(reader.error || new Error("Could not read the thumbnail"));
          reader.readAsDataURL(blob);
        });
        if (typeof dataUrl === "string" && dataUrl.length <= 16 * 1024) return dataUrl;
      }
      width = Math.max(1, Math.round(width * 0.8));
      height = Math.max(1, Math.round(height * 0.8));
    }
    return "";
  } finally {
    bitmap.close();
  }
}
function initials(name) {
  const s = (name || "?").trim();
  return s ? s.slice(0, 2).toUpperCase() : "?";
}

let toastTimer = null;
let toastCloseTimer = null;
const pendingPrivateMessages = new Map();
const pendingMessageRetractions = new Set();
const pendingPeerBlockChanges = new Set();
const toastElement = $("toast");
function placeToastInDialog(dialog) {
  if (toastElement.matches(":popover-open")) toastElement.hidePopover();
  toastElement.removeAttribute("popover");
  toastElement.classList.add("in-dialog");
  dialog.appendChild(toastElement);
}
function placeToastOnPage() {
  if (toastElement.parentElement !== document.body) {
    toastElement.classList.remove("in-dialog");
    toastElement.setAttribute("popover", "manual");
    document.body.appendChild(toastElement);
  }
  if (toastElement.matches(":popover-open")) toastElement.hidePopover();
  toastElement.showPopover();
}
for (const dialog of document.querySelectorAll("dialog")) {
  dialog.addEventListener("close", () => {
    if (toastElement.parentElement !== dialog) return;
    const remainingDialog = Array.from(document.querySelectorAll("dialog[open]")).pop();
    if (remainingDialog) placeToastInDialog(remainingDialog);
    else if (toastElement.classList.contains("show")) placeToastOnPage();
    else {
      toastElement.classList.remove("in-dialog");
      toastElement.setAttribute("popover", "manual");
      document.body.appendChild(toastElement);
    }
  });
}
const toastDialogObserver = new MutationObserver(() => {
  if (!toastElement.classList.contains("show")) return;
  const openDialog = Array.from(document.querySelectorAll("dialog[open]")).pop();
  if (openDialog && toastElement.parentElement !== openDialog) {
    placeToastInDialog(openDialog);
  }
});
for (const dialog of document.querySelectorAll("dialog")) {
  toastDialogObserver.observe(dialog, { attributes: true, attributeFilter: ["open"] });
}
function toast(msg) {
  const el = $("toast");
  el.textContent = msg;
  const openDialog = Array.from(document.querySelectorAll("dialog[open]")).pop();
  if (openDialog) placeToastInDialog(openDialog);
  else placeToastOnPage();
  el.classList.add("show");
  clearTimeout(toastTimer);
  clearTimeout(toastCloseTimer);
  toastTimer = setTimeout(() => {
    el.classList.remove("show");
    toastCloseTimer = setTimeout(() => {
      if (typeof el.hidePopover === "function" && el.matches(":popover-open")) el.hidePopover();
    }, Number.parseFloat(getComputedStyle(document.documentElement)
      .getPropertyValue("--app-motion-toast-close-duration")) || 260);
  }, 2200);
}

function restoreChatState() {
  const saved = localStorage.getItem("lanchat.chatState.v1");
  if (!saved) return false;
  try {
    const data = JSON.parse(saved);
    if (!data || typeof data !== "object") return false;
    if (data.messages && typeof data.messages === "object" && !Array.isArray(data.messages)) {
      state.messages = data.messages;
    }
    if (data.unread && typeof data.unread === "object" && !Array.isArray(data.unread)) {
      state.unread = data.unread;
    }
    if (data.currentChat && ["peer", "group"].includes(data.currentChat.type) &&
        typeof data.currentChat.id === "string") {
      state.currentChat = data.currentChat;
    }
    return true;
  } catch (error) {
    console.error("Could not restore chat history:", error);
    return false;
  }
}

function persistChatState() {
  if (!appUnlocked || !chatHistoryReady || chatHistoryReadFailed) return;
  const messages = {};
  for (const [key, chatMessages] of Object.entries(state.messages)) {
    if (!Array.isArray(chatMessages)) continue;
    messages[key] = chatMessages.map(message => {
      const savedMessage = { ...message };
      if (typeof savedMessage.text === "string" && savedMessage.text.length > 4096) {
        savedMessage.text = savedMessage.text.slice(0, 4096);
      }
      return savedMessage;
    });
  }
  try {
    post({ type: "saveChatHistory", data: JSON.stringify({
      messages,
      unread: state.unread,
      currentChat: state.currentChat,
    }) });
  } catch (error) {
    console.error("Could not persist chat history:", error);
    toast("聊天记录加密保存失败");
  }
}

function defaultName() {
  return "User " + Math.random().toString(36).slice(2, 6);
}
function machineDefaultName() {
  const localIp = state.localIps[0];
  return localIp ? "User " + localIp.split(".").pop() : defaultName();
}
function peerName(ip) {
  const local = state.localIps.includes(ip);
  const p = state.online.find(x => x.ip === ip);
  const name = local ? (state.displayName || "我") : (p ? (p.name || "匿名") : ip);
  const luoguId = local ? ownLuoguId : luoguIdForPeer(ip);
  if (!validLuoguId(luoguId)) return name;
  const duplicate = state.online.some(peer =>
    peer.ip !== ip && luoguIdForPeer(peer.ip) === luoguId) ||
    (!local && ownLuoguId === luoguId);
  return duplicate ? `${name}（${ip}）` : name;
}
function profileBioFor(ip) {
  return state.localIps.includes(ip)
    ? ownBio : (remoteBubbleAppearances[ip]?.bio || "");
}
function profileBioSnippet(bio, maximum = 20) {
  const characters = [...String(bio || "")];
  if (!characters.length) return "";
  return characters.length > maximum
    ? `${characters.slice(0, maximum).join("")}…`
    : characters.join("");
}
let profilePopoverShowTimer = 0;
let profilePopoverHideTimer = 0;
let profilePopoverRemoveTimer = 0;
function clearProfilePopoverTimers() {
  clearTimeout(profilePopoverShowTimer);
  clearTimeout(profilePopoverHideTimer);
  clearTimeout(profilePopoverRemoveTimer);
}
function setProfilePopoverContent(anchor) {
  const popover = $("profile-popover");
  const wasHidden = popover.hidden;
  popover.hidden = false;
  const bounds = anchor.getBoundingClientRect();
  const sessionBounds = anchor.closest(".item")?.getBoundingClientRect() || bounds;
  const left = Math.max(12, sessionBounds.left);
  popover.style.width = `${Math.max(160, Math.min(320, window.innerWidth - left - 12))}px`;
  const below = bounds.bottom + 6;
  const top = below + popover.offsetHeight <= window.innerHeight - 12
    ? below : Math.max(12, bounds.top - popover.offsetHeight - 8);
  popover.style.left = `${left}px`;
  popover.style.top = `${top}px`;
  popover.classList.toggle("profile-popover-above", top < below);
  if (wasHidden) {
    popover.classList.remove("profile-popover-visible");
    requestAnimationFrame(() => {
      if (!popover.hidden) popover.classList.add("profile-popover-visible");
    });
  } else {
    popover.classList.add("profile-popover-visible");
  }
}
function hideProfilePopoverSoon() {
  clearTimeout(profilePopoverShowTimer);
  clearTimeout(profilePopoverHideTimer);
  clearTimeout(profilePopoverRemoveTimer);
  profilePopoverHideTimer = window.setTimeout(() => {
    const popover = $("profile-popover");
    popover.classList.remove("profile-popover-visible");
    profilePopoverRemoveTimer = window.setTimeout(() => {
      if (!popover.classList.contains("profile-popover-visible")) popover.hidden = true;
    }, 190);
  }, 180);
}
function keepProfilePopoverOpen() {
  clearProfilePopoverTimers();
}
function scheduleProfilePopover(element, open, delay = 500) {
  clearProfilePopoverTimers();
  profilePopoverShowTimer = window.setTimeout(() => {
    if (element.isConnected) open();
  }, delay);
}
function openProfilePopover(ip, anchor) {
  if (!ip || (!state.localIps.includes(ip) &&
      !state.online.some(peer => peer.ip === ip) &&
      !state.groups.some(group => group.members?.includes(ip)))) return;
  clearProfilePopoverTimers();
  const name = peerName(ip);
  const avatarHost = $("profile-card-avatar");
  const avatar = createLuoguAvatar(
    luoguIdForPeer(ip), "profile-card-avatar-image", `${name} 的洛谷头像`
  );
  avatarHost.replaceChildren(avatar || document.createTextNode(initials(name)));
  $("profile-card-name").innerHTML = peerDisplayMarkup(ip, name);
  $("profile-card-id").textContent = ip;
  $("profile-card-bio").textContent = profileBioFor(ip) || "暂无个人简介";
  $("profile-card-chat").hidden = state.localIps.includes(ip);
  $("profile-card-mention").hidden =
    state.currentChat?.type !== "group" || state.localIps.includes(ip);
  $("profile-card-chat").onclick = () => {
    selectChat({ type: "peer", id: ip, name });
    $("profile-popover").hidden = true;
  };
  $("profile-card-mention").onclick = () => {
    insertMention(ip);
    $("profile-popover").hidden = true;
  };
  setProfilePopoverContent(anchor);
}
function openGroupPopover(groupId, anchor) {
  const group = state.groups.find(item => item.groupId === groupId);
  if (!group) return;
  clearProfilePopoverTimers();
  $("profile-card-avatar").replaceChildren(
    document.createTextNode(initials(group.name || "群聊"))
  );
  $("profile-card-name").textContent = group.name || "群聊";
  $("profile-card-id").textContent = group.groupId;
  $("profile-card-bio").textContent = group.description || "暂无群简介";
  $("profile-card-chat").hidden = true;
  $("profile-card-mention").hidden = true;
  setProfilePopoverContent(anchor);
}
function bindPopoverTarget(element, open, clickToOpen = false) {
  if (!element) return;
  element.addEventListener("mouseenter", () =>
    scheduleProfilePopover(element, () => open(), 500));
  element.addEventListener("mouseleave", hideProfilePopoverSoon);
  element.addEventListener("focus", () =>
    scheduleProfilePopover(element, () => open(), 350));
  element.addEventListener("blur", hideProfilePopoverSoon);
  if (clickToOpen) {
    element.addEventListener("click", event => {
      event.preventDefault();
      event.stopPropagation();
      clearProfilePopoverTimers();
      open();
    });
  }
}
function bindProfilePopover(element, ip, clickToOpen = false) {
  if (ip) bindPopoverTarget(element, () => openProfilePopover(ip, element), clickToOpen);
}
function bindGroupPopover(element, groupId, clickToOpen = false) {
  if (groupId) bindPopoverTarget(element, () => openGroupPopover(groupId, element), clickToOpen);
}
function appendChatSubInfo(sub, chat, group) {
  const isGroup = chat.type === "group";
  const profileIp = isGroup ? "" : chat.id;
  const id = document.createElement("span");
  id.className = "chat-id-text";
  id.textContent = chat.id;
  if (isGroup) bindGroupPopover(id, chat.id, true);
  else bindProfilePopover(id, profileIp, true);
  sub.replaceChildren(id);
  const snippet = isGroup
    ? profileBioSnippet(group?.description || "")
    : profileBioSnippet(profileBioFor(profileIp));
  if (!snippet) return;
  const preview = document.createElement("button");
  preview.type = "button";
  preview.className = "profile-bio-snippet";
  preview.textContent = ` · ${snippet}`;
  if (isGroup) bindGroupPopover(preview, chat.id, true);
  else bindProfilePopover(preview, profileIp, true);
  sub.appendChild(preview);
}
$("profile-popover").addEventListener("mouseenter", keepProfilePopoverOpen);
$("profile-popover").addEventListener("mouseleave", hideProfilePopoverSoon);
function isPeerBlocked(ip) {
  return state.blockedPeers.includes(ip);
}
function isValidDisplayName(value) {
  const name = String(value || "");
  let hasNameCharacter = false;
  if (!name || Array.from(name).length > 64) return false;
  for (const character of name) {
    const codePoint = character.codePointAt(0);
    const asciiVisible =
      codePoint === 0x20 ||
      (codePoint >= 0x21 && codePoint <= 0x7e && codePoint !== 0x5c);
    const chineseCharacter =
      codePoint === 0x3007 ||
      (codePoint >= 0x3400 && codePoint <= 0x4dbf) ||
      (codePoint >= 0x4e00 && codePoint <= 0x9fff) ||
      (codePoint >= 0xf900 && codePoint <= 0xfaff) ||
      (codePoint >= 0x20000 && codePoint <= 0x2fa1f) ||
      (codePoint >= 0x30000 && codePoint <= 0x323af);
    if (!asciiVisible && !chineseCharacter) return false;
    if (codePoint !== 0x20) hasNameCharacter = true;
  }
  return hasNameCharacter;
}
function compareAppVersions(left, right) {
  const parse = value => {
    const match = /^v?(\d+)\.(\d+)\.(\d+)$/.exec(value || "");
    return match ? match.slice(1).map(Number) : null;
  };
  const leftParts = parse(left);
  const rightParts = parse(right);
  if (!leftParts || !rightParts) return null;
  for (let index = 0; index < leftParts.length; index++) {
    if (leftParts[index] !== rightParts[index])
      return leftParts[index] < rightParts[index] ? -1 : 1;
  }
  return 0;
}
function localVersionRelationToPeer(ip) {
  const peer = state.online.find(item => item.ip === ip);
  if (!peer?.version) return 1;
  return compareAppVersions(state.version, peer.version) ?? 1;
}
function groupHasNewerPeer(groupId) {
  const group = state.groups.find(item => item.groupId === groupId);
  if (!group) return false;
  return group.members.some(ip =>
    !state.localIps.includes(ip) &&
    state.online.some(peer => peer.ip === ip) &&
    localVersionRelationToPeer(ip) < 0
  );
}

function updateSettingsIpBox() {
  const box = $("settings-device-ip");
  if (box) box.textContent = state.localIps.join("、") || "（尚未获取）";
}

function renderBlockedPeers() {
  const list = $("blocked-peer-list");
  if (!list) return;
  list.replaceChildren();
  if (!state.blockedPeers.length) {
    list.innerHTML = `<div class="empty-hint">黑名单为空</div>`;
    return;
  }
  for (const ip of state.blockedPeers) {
    const row = document.createElement("div");
    row.className = "member-row";
    const info = document.createElement("div");
    info.className = "member-info";
    const name = document.createElement("div");
    name.className = "peer-check-name";
    name.innerHTML = peerDisplayMarkup(ip);
    const address = document.createElement("div");
    address.className = "peer-check-ip";
    address.textContent = ip;
    info.append(name, address);
    const unblock = document.createElement("button");
    unblock.className = "text-btn";
    unblock.type = "button";
    unblock.textContent = pendingPeerBlockChanges.has(ip) ? "处理中…" : "取消拉黑";
    unblock.disabled = pendingPeerBlockChanges.has(ip);
    unblock.addEventListener("click", () => requestPeerBlockChange(ip, false));
    row.append(info, unblock);
    list.appendChild(row);
  }
}

function clearRenderedMessagesForElement(message) {
  bubbleMediaVisibilityObserver.unobserve(message);
  bubbleMediaResizeObserver.unobserve(message);
  const state = bubbleMediaStates.get(message);
  if (state) {
    state.generation++;
    state.loading = false;
    state.isVisible = false;
    bubbleMediaStates.delete(message);
  }
  const objectUrl = bubbleMediaObjectUrls.get(message);
  if (objectUrl) {
    URL.revokeObjectURL(objectUrl);
    bubbleMediaObjectUrls.delete(message);
  }
  for (const media of message.querySelectorAll("video")) {
    media.pause();
    media.onloadeddata = null;
    media.onloadedmetadata = null;
    media.onerror = null;
    media.removeAttribute("src");
    media.load();
  }
  for (const image of message.querySelectorAll(".bubble-media img")) {
    image.onload = null;
    image.onerror = null;
    image.removeAttribute("src");
  }
}
function clearRenderedMessages(container) {
  for (const message of container.querySelectorAll(".msg.has-bubble-media")) {
    clearRenderedMessagesForElement(message);
  }
  container.replaceChildren();
}

const renderedMessageSnapshots = new WeakMap();
function messageRenderSnapshot(message, index, group, bubblePath, animateMedia) {
  const appearance = message.me
    ? ownBubbleAppearance : remoteBubbleAppearances[message.from];
  return [
    message.type, message.text, message.name, message.size, message.status,
    message.savedPath, message.mimeType, message.previewData, message.retracted,
    message.retractUntil, message.me, message.from, message.senderName,
    message.receivedAt, message.sentAt,
    message.me
      ? (message.senderName || state.displayName || "我")
      : peerName(message.from),
    message.me ? ownLuoguId : luoguIdForPeer(message.from),
    Boolean(group && message.from === group.owner),
    bubblePath, bubblePath ? bubbleAssetVersion(bubblePath) : 0,
    animateMedia,
    appearance?.showCard !== false, appearance?.textColor || "",
    Boolean(message.id && pendingMessageRetractions.has(message.id)),
    historySelectionMode,
    historySelectionMode && historySelectedIndexes.has(index),
  ];
}
function sameMessageRenderSnapshot(first, second) {
  return Boolean(first && second && first.length === second.length &&
    first.every((value, index) => Object.is(value, second[index])));
}

function requestPeerBlockChange(ip, blocked) {
  if (!ip || pendingPeerBlockChanges.has(ip)) return;
  pendingPeerBlockChanges.add(ip);
  renderBlockedPeers();
  renderChat();
  post({ type: "setPeerBlocked", ip, blocked });
}

function renderSidebar() {
  const label = state.displayName || "…";
  $("me").innerHTML = peerDisplayMarkup(state.localIps[0] || "", label);
  $("me").title = state.localIps.join(", ");

  const conversations = new Map();
  for (const p of state.online) {
    if (state.localIps.includes(p.ip)) continue;
    conversations.set("peer:" + p.ip, { type: "peer", id: p.ip, name: peerName(p.ip) });
  }
  for (const g of state.groups) {
    conversations.set("group:" + g.groupId, {
      type: "group",
      id: g.groupId,
      name: g.name,
      description: g.description || "",
      owner: g.owner,
      isOwner: g.isOwner,
      memberCount: g.memberCount ?? (g.members ? g.members.length : 0),
    });
  }

  for (const k of Object.keys(state.messages)) {
    if (!Array.isArray(state.messages[k]) || state.messages[k].length === 0) continue;
    const splitAt = k.indexOf(":");
    if (splitAt < 0) continue;
    const type = k.slice(0, splitAt);
    if (!["peer", "group"].includes(type)) continue;
    const id = k.slice(splitAt + 1);
    if (type === "peer" && state.localIps.includes(id)) continue;
    if (nativeStateLoaded && type === "group" &&
        !state.groups.some(group => group.groupId === id)) continue;
    if (!conversations.has(k)) {
      conversations.set(k, { type, id, name: type === "peer" ? peerName(id) : id });
    }
  }
  if (state.currentChat) {
    if (state.currentChat.type === "peer" &&
        state.localIps.includes(state.currentChat.id)) {
      state.currentChat = null;
    }
  }
  if (state.currentChat) {
    const k = chatKey(state.currentChat);
    const hasHistory = Array.isArray(state.messages[k]) && state.messages[k].length > 0;
    const isOnline = state.currentChat.type === "peer" &&
      state.online.some(peer => peer.ip === state.currentChat.id);
    const isGroupMember = state.currentChat.type === "peer" &&
      state.groups.some(group => group.members?.includes(state.currentChat.id));
    const isGroup = state.currentChat.type === "group";
    const isKnownGroup = isGroup &&
      state.groups.some(group => group.groupId === state.currentChat.id);
    if ((!nativeStateLoaded && isGroup && hasHistory) ||
        (!isGroup && (hasHistory || isOnline || isGroupMember)) || isKnownGroup) {
      if (!conversations.has(k)) conversations.set(k, state.currentChat);
    } else {
      state.currentChat = null;
    }
  }

  const chats = $("chats");
  chats.innerHTML = "";
  const sorted = Array.from(conversations.entries()).sort((a, b) => {
    const aMessages = state.messages[a[0]] || [];
    const bMessages = state.messages[b[0]] || [];
    return (bMessages.length ? bMessages[bMessages.length - 1].receivedAt || 0 : 0) -
      (aMessages.length ? aMessages[aMessages.length - 1].receivedAt || 0 : 0);
  });
  state.sidebarOrder = sorted.map(([key]) => key);
  if (sorted.length === 0) {
    chats.innerHTML = `<div class="empty-hint">暂无会话，等待设备上线或创建群聊</div>`;
  }
  for (const [key, chat] of sorted) {
    const isGroup = chat.type === "group";
    const active = chatKey(state.currentChat) === key;
    const messages = state.messages[key] || [];
    const lastMessage = messages[messages.length - 1];
    const unread = state.unread[key] || 0;
    const isOnline = isGroup || state.online.some(peer => peer.ip === chat.id);
    const titleName = isGroup
      ? escapeHtml(chat.name || chat.id)
      : peerDisplayMarkup(chat.id, chat.name || chat.id);
    const div = document.createElement("div");
    div.className = "item" + (active ? " active" : "");
    div.dataset.chatKey = key;
    div.innerHTML = `
      <div class="item-avatar">${escapeHtml(initials(chat.name))}</div>
      <div class="item-body">
        <div class="item-title">${isGroup ? "群聊 · " : ""}${titleName}${isGroup && chat.isOwner ? '<span class="owner-badge">群主</span>' : ""}${!isOnline ? '<span class="offline-badge">离线</span>' : ""}${!isGroup && isPeerBlocked(chat.id) ? '<span class="blocked-badge">已拉黑</span>' : ""}${isChatNotificationsMuted(chat) ? '<span class="notification-muted-icon" title="此会话已关闭通知" aria-label="此会话已关闭通知"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M18 9a6 6 0 0 0-12 0c0 7-3 7-3 9h14M10 21h4M4 4l16 16"/></svg></span>' : ""}</div>
        <div class="chat-preview-row">
          <div class="item-sub chat-preview">${escapeHtml(lastMessage ? (lastMessage.retracted ? "撤回了一条消息" : lastMessage.type === "file" ? `文件：${lastMessage.name}` : lastMessage.text) : isGroup ? `${chat.memberCount || 0} 人` : chat.id)}</div>
          ${unread ? `<span class="unread-badge">${unread > 99 ? "99+" : unread}</span>` : ""}
        </div>
      </div>
    `;
    const avatarTarget = div.querySelector(".item-avatar");
    avatarTarget.tabIndex = 0;
    if (!isGroup) {
      const avatar = createLuoguAvatar(luoguIdForPeer(chat.id), "", `${chat.name || chat.id} 的洛谷头像`);
      if (avatar) avatarTarget.replaceChildren(avatar);
    }
    if (isGroup) bindGroupPopover(avatarTarget, chat.id);
    else bindProfilePopover(avatarTarget, chat.id);
    div.onclick = () => selectChat(chat);
    chats.appendChild(div);
  }

  updateDocumentTitle();

  const invites = $("invites");
  invites.innerHTML = "";
  if (state.pendingInvites.length === 0) {
    invites.innerHTML = `<div class="empty-hint">暂无邀请</div>`;
  }
  for (const iv of state.pendingInvites) {
    const div = document.createElement("div");
    div.className = "invite-item";
    div.innerHTML = `
      <div><strong>${peerDisplayMarkup(iv.inviter)}</strong> 邀请你加入</div>
      <div>「${escapeHtml(iv.name)}」</div>
    `;
    bindProfilePopover(div.querySelector("strong .peer-display-name"), iv.inviter);
    div.onclick = () => openInviteDialog(iv);
    invites.appendChild(div);
  }
}

function renderChat() {
  const header = $("chat-header");
  const sub = $("chat-sub");
  const msgs = $("messages");
  const nextChatKey = chatKey(state.currentChat);
  const chatChanged = lastRenderedChatKey !== nextChatKey;
  if (chatChanged) clearRenderedMessages(msgs);
  if (lastRenderedChatKey !== null && lastRenderedChatKey !== nextChatKey) {
    historySelectionMode = false;
    historySelectedIndexes.clear();
  }
  if (hasRenderedChat && nextChatKey !== lastRenderedChatKey) {
    playChatSwitchAnimation();
  }
  lastRenderedChatKey = nextChatKey;
  hasRenderedChat = true;

  if (!state.currentChat) {
    closeMentionList();
    header.textContent = "选择一个会话";
    sub.textContent = "";
    $("btn-group-manage").hidden = true;
    $("btn-chat-notifications").hidden = true;
    $("btn-peer-block").hidden = true;
    $("btn-delete-history").hidden = true;
    $("btn-history-select-all").hidden = true;
    $("btn-history-delete-selected").hidden = true;
    $("btn-history-selection-cancel").hidden = true;
    $("btn-attach").disabled = true;
    $("input").disabled = true;
    $("send").disabled = true;
    updateMessageCounter();
    return;
  }

  const isGroup = state.currentChat.type === "group";
  if (!isGroup) closeMentionList();
  const notificationsMuted = isChatNotificationsMuted(state.currentChat);
  const peerBlocked = !isGroup && isPeerBlocked(state.currentChat.id);
  const peerOnline = isGroup || state.online.some(peer => peer.ip === state.currentChat.id);
  const newerPeer = isGroup
    ? groupHasNewerPeer(state.currentChat.id)
    : peerOnline && localVersionRelationToPeer(state.currentChat.id) < 0;
  $("btn-group-manage").hidden = !isGroup;
  $("btn-chat-notifications").hidden = false;
  $("btn-chat-notifications").textContent = notificationsMuted ? "开启通知" : "关闭通知";
  $("btn-chat-notifications").setAttribute("aria-pressed", String(notificationsMuted));
  $("btn-peer-block").hidden = isGroup;
  $("btn-peer-block").textContent = peerBlocked ? "取消拉黑" : "拉黑";
  $("btn-peer-block").disabled = pendingPeerBlockChanges.has(state.currentChat.id);
  $("btn-attach").disabled = !peerOnline || peerBlocked;
  $("input").disabled = peerBlocked;
  $("send").disabled = !peerOnline || peerBlocked;
  $("input").placeholder = peerBlocked ? "已拉黑此设备"
    : newerPeer ? "对方版本较新，发送后会提示手动更新"
    : peerOnline ? "输入消息...（支持 Markdown / KaTeX）"
    : "对方离线，可以先编辑；上线后发送";
  updateMessageCounter();
  const group = isGroup
    ? state.groups.find(item => item.groupId === state.currentChat.id) : null;
  header.replaceChildren(document.createTextNode(isGroup ? "群聊 · " : "私聊 · "));
  const headerName = document.createElement("span");
  headerName.innerHTML = isGroup
    ? escapeHtml(state.currentChat.name || state.currentChat.id.slice(0, 16))
    : peerDisplayMarkup(state.currentChat.id, peerName(state.currentChat.id));
  header.appendChild(headerName);
  appendChatSubInfo(sub, state.currentChat, group);
  if (newerPeer) {
    const versionNote = document.createElement("span");
    versionNote.textContent = " · 对方版本较新";
    sub.appendChild(versionNote);
  }

  const renderedMessages = currentMessages();
  syncHistorySelectionToolbar(renderedMessages.length);
  const latestAnimatedBubbleBySender = new Map();
  for (const message of renderedMessages) {
    const path = bubblePathForMessage(message);
    if (!path || !/\.(mp4|webm)$/i.test(path) &&
        !isPotentiallyAnimatedBubbleImage(path)) continue;
    const senderKey = message.me ? "self" : (message.from || message.senderName || "unknown");
    latestAnimatedBubbleBySender.set(senderKey, message.id);
  }
  const previousElements = new Set(msgs.querySelectorAll(".msg[data-render-key]"));
  const previousByKey = new Map(
    Array.from(previousElements, message => [message.dataset.renderKey, message])
  );
  const retainedElements = new Set();
  let messagesChanged = chatChanged;
  for (let messageIndex = 0; messageIndex < renderedMessages.length; messageIndex++) {
    const m = renderedMessages[messageIndex];
    const renderKey = m.id ? `id:${m.id}` : `index:${messageIndex}`;
    const bubblePath = bubblePathForMessage(m);
    const senderKey = m.me ? "self" : (m.from || m.senderName || "unknown");
    const isPotentiallyAnimated = Boolean(bubblePath) &&
      (/\.(mp4|webm)$/i.test(bubblePath) ||
        isPotentiallyAnimatedBubbleImage(bubblePath));
    const animateMedia = !isPotentiallyAnimated ||
      latestAnimatedBubbleBySender.get(senderKey) === m.id;
    const snapshot = messageRenderSnapshot(
      m, messageIndex, group, bubblePath, animateMedia
    );
    const previous = previousByKey.get(renderKey);
    if (previous && sameMessageRenderSnapshot(
      renderedMessageSnapshots.get(previous), snapshot
    )) {
      const currentAtIndex = msgs.children[messageIndex] || null;
      if (previous !== currentAtIndex) msgs.insertBefore(previous, currentAtIndex);
      retainedElements.add(previous);
      continue;
    }

    const div = document.createElement("div");
    div.dataset.renderKey = renderKey;
    div.className = "msg" + (m.me ? " me" : "") +
      (state.animatedMessageIds.has(m.id) ? " msg-enter" : "");
    if (m.from) div.dataset.senderIp = m.from;
    if (bubblePath) {
      addBubbleMedia(div, bubblePath, animateMedia);
    }
    if (historySelectionMode) {
      div.classList.add("history-selectable");
      if (historySelectedIndexes.has(messageIndex)) div.classList.add("history-selected");
      const checkbox = document.createElement("input");
      checkbox.type = "checkbox";
      checkbox.className = "msg-history-checkbox";
      checkbox.checked = historySelectedIndexes.has(messageIndex);
      checkbox.setAttribute("aria-label", `选择第 ${messageIndex + 1} 条消息`);
      checkbox.addEventListener("click", event => event.stopPropagation());
      checkbox.addEventListener("change", () => toggleHistoryMessageSelection(messageIndex));
      div.appendChild(checkbox);
      div.addEventListener("click", () => toggleHistoryMessageSelection(messageIndex));
    }
    const content = document.createElement("div");
    content.className = "bubble-content";
    div.appendChild(content);
    if (m.retracted) {
      div.classList.add("msg-retracted");
      const notice = document.createElement("span");
      notice.textContent = "撤回了一条消息";
      content.appendChild(notice);
      const time = createMessageTimeElement(m);
      if (time) content.appendChild(time);
    } else {
      const meta = m.me ? (m.senderName || state.displayName || "我") : peerName(m.from);
      const showOwnerBadge = Boolean(group && m.from === group.owner);
      const addMeta = parent => {
        const metaElement = document.createElement("div");
        metaElement.className = "meta";
        const avatar = createLuoguAvatar(
          m.me ? ownLuoguId : luoguIdForPeer(m.from),
          "msg-avatar",
          `${meta} 的洛谷头像`
        );
        if (avatar) metaElement.appendChild(avatar);
        const sender = document.createElement("span");
        sender.className = "profile-name-trigger";
        sender.innerHTML = peerDisplayMarkup(m.from, meta);
        bindProfilePopover(sender, m.from, true);
        metaElement.appendChild(sender);
        if (showOwnerBadge) {
          const ownerBadge = document.createElement("span");
          ownerBadge.className = "owner-badge";
          ownerBadge.textContent = "群主";
          metaElement.appendChild(ownerBadge);
        }
        const time = createMessageTimeElement(m);
        if (time) metaElement.appendChild(time);
        parent.appendChild(metaElement);
      };
      if (m.type === "file") {
        const size = formatFileSize(m.size || 0);
        addMeta(content);

        const fileDetails = document.createElement("div");
        fileDetails.className = "file-message";
        const imageSource = imageSourceForMessage(m);
        if (imageSource) {
          const image = document.createElement("img");
          image.className = "file-image-thumb";
          image.loading = "lazy";
          image.decoding = "async";
          image.alt = m.name;
          image.src = imageSource;
          image.addEventListener("error", () => image.remove(), { once: true });
          fileDetails.appendChild(image);
        }
        const name = document.createElement("strong");
        name.textContent = m.name;
        const status = document.createElement("span");
        status.textContent = `${size} · ${m.status || ""}`;
        fileDetails.append(name, status);
        if (m.savedPath) {
          const savedPath = document.createElement("small");
          savedPath.textContent = m.savedPath;
          fileDetails.appendChild(savedPath);
        }
        content.appendChild(fileDetails);
      } else {
        addMeta(content);
        const text = document.createElement("div");
        text.className = "markdown-body";
        text.appendChild(renderMarkdown(m.text));
        content.appendChild(text);
      }
      if (m.me && m.type !== "file" && m.id && m.retractUntil > Date.now()) {
        const retract = document.createElement("button");
        retract.className = "msg-retract";
        retract.type = "button";
        retract.textContent = "撤回";
        retract.setAttribute("aria-label", "撤回这条消息");
        retract.disabled = pendingMessageRetractions.has(m.id);
        retract.addEventListener("click", () => requestMessageRetraction(state.currentChat, m.id, retract));
        window.setTimeout(() => retract.remove(), Math.max(0, m.retractUntil - Date.now()));
        content.appendChild(retract);
      }
    }
    renderedMessageSnapshots.set(div, snapshot);
    const currentAtIndex = msgs.children[messageIndex] || null;
    msgs.insertBefore(div, currentAtIndex);
    retainedElements.add(div);
    messagesChanged = true;
  }
  for (const message of previousElements) {
    if (retainedElements.has(message)) continue;
    if (message.classList.contains("has-bubble-media")) {
      clearRenderedMessagesForElement(message);
    }
    message.remove();
    messagesChanged = true;
  }
  state.animatedMessageIds.clear();
  if (messagesChanged) {
    refreshBubbleContrast();
    updateKatexOverflow(msgs);
  }
  if (messagesChanged) msgs.scrollTop = msgs.scrollHeight;
}

function requestMessageRetraction(chat, messageId, button) {
  if (!chat || pendingMessageRetractions.has(messageId)) return;
  const message = (state.messages[chatKey(chat)] || []).find(item => item.id === messageId);
  if (!message || !message.me || message.retracted || message.type === "file" ||
      !message.retractUntil || Date.now() > message.retractUntil) {
    button.remove();
    return;
  }
  pendingMessageRetractions.add(messageId);
  button.disabled = true;
  post({ type: "retractMessage", chatType: chat.type, chatId: chat.id, messageId });
}

function applyMessageRetraction(chatType, chatId, messageId) {
  const key = chatKey({ type: chatType, id: chatId });
  const message = (state.messages[key] || []).find(item => item.id === messageId);
  if (!message || message.retracted) return false;
  message.retracted = true;
  message.text = "";
  message.retractUntil = 0;
  pendingMessageRetractions.delete(messageId);
  persistChatState();
  renderSidebar();
  if (chatKey(state.currentChat) === key) renderChat();
  return true;
}

function playChatSwitchAnimation() {
  const targets = [$("chat-header").closest(".chat-header"), $("messages")];
  for (const target of targets) {
    target.classList.remove("chat-switch-enter");
    void target.offsetWidth;
    target.classList.add("chat-switch-enter");
  }
}

function clearChatSwitchAnimation(event) {
  if (event.target !== event.currentTarget ||
      !["chat-header-switch", "chat-messages-switch"].includes(event.animationName)) return;
  event.currentTarget.classList.remove("chat-switch-enter");
}

$("chat-header").closest(".chat-header").addEventListener("animationend", clearChatSwitchAnimation);
$("messages").addEventListener("animationend", clearChatSwitchAnimation);

function syncHistorySelectionToolbar(messageCount) {
  const deleteHistory = $("btn-delete-history");
  const selectAll = $("btn-history-select-all");
  const deleteSelected = $("btn-history-delete-selected");
  const cancel = $("btn-history-selection-cancel");
  deleteHistory.hidden = historySelectionMode || !state.currentChat;
  deleteHistory.disabled = messageCount === 0;
  selectAll.hidden = !historySelectionMode;
  deleteSelected.hidden = !historySelectionMode;
  cancel.hidden = !historySelectionMode;
  selectAll.textContent =
    messageCount > 0 && historySelectedIndexes.size === messageCount ? "取消全选" : "全选";
  deleteSelected.disabled = historySelectedIndexes.size === 0;
  deleteSelected.textContent =
    historySelectedIndexes.size ? `删除选中（${historySelectedIndexes.size}）` : "删除选中";
  if (historySelectionMode) {
    $("btn-peer-block").hidden = true;
    $("btn-group-manage").hidden = true;
  }
}

function toggleHistoryMessageSelection(index) {
  if (historySelectedIndexes.has(index)) historySelectedIndexes.delete(index);
  else historySelectedIndexes.add(index);
  renderChat();
}

async function deleteSelectedHistory() {
  if (!state.currentChat || historySelectedIndexes.size === 0) return;
  const key = chatKey(state.currentChat);
  const messages = state.messages[key] || [];
  const count = historySelectedIndexes.size;
  const accepted = await confirmAction(
    "删除聊天记录",
    `确定删除选中的 ${count} 条聊天记录吗？此操作不会撤回对方已收到的消息。`,
    "删除",
  );
  if (!accepted) return;
  const remaining = messages.filter((_, index) => !historySelectedIndexes.has(index));
  const isOfflinePeer = state.currentChat.type === "peer" &&
    !state.online.some(peer => peer.ip === state.currentChat.id);
  if (remaining.length) {
    state.messages[key] = remaining;
  } else {
    delete state.messages[key];
    delete state.unread[key];
  }

  historySelectionMode = false;
  historySelectedIndexes.clear();
  if (!remaining.length && isOfflinePeer) {
    state.currentChat = null;
  }
  persistChatState();
  render();
  toast("聊天记录已删除");
}

$("btn-delete-history").onclick = () => {
  if (!state.currentChat || currentMessages().length === 0) return;
  historySelectionMode = true;
  historySelectedIndexes.clear();
  renderChat();
};
$("btn-history-select-all").onclick = () => {
  const count = currentMessages().length;
  if (historySelectedIndexes.size === count) historySelectedIndexes.clear();
  else {
    historySelectedIndexes.clear();
    for (let index = 0; index < count; index++) historySelectedIndexes.add(index);
  }
  renderChat();
};
$("btn-history-delete-selected").onclick = deleteSelectedHistory;
$("btn-history-selection-cancel").onclick = () => {
  historySelectionMode = false;
  historySelectedIndexes.clear();
  renderChat();
};

function removeUnavailableGroupChats() {
  const knownGroups = new Set(state.groups.map(group => group.groupId));
  let removed = false;
  for (const key of Object.keys(state.messages)) {
    if (!key.startsWith("group:") || knownGroups.has(key.slice(6))) continue;
    delete state.messages[key];
    delete state.unread[key];
    removed = true;
  }
  for (const key of Object.keys(state.unread)) {
    if (key.startsWith("group:") && !knownGroups.has(key.slice(6))) {
      delete state.unread[key];
      removed = true;
    }
  }
  return removed;
}

let renderFrame = 0;
function render() {
  if (renderFrame) cancelAnimationFrame(renderFrame);
  renderFrame = requestAnimationFrame(() => {
    renderFrame = 0;
    renderSidebar();
    renderChat();
    updateSettingsIpBox();
  });
}

function selectChat(c) {
  if (!appUnlocked) return;
  if (c.type === "peer" && state.localIps.includes(c.id)) return;
  const isGroupMember = c.type === "peer" &&
    state.groups.some(group => group.members?.includes(c.id));
  if (c.type === "peer" &&
      !state.online.some(peer => peer.ip === c.id) &&
      !(Array.isArray(state.messages[chatKey(c)]) && state.messages[chatKey(c)].length > 0) &&
      !isGroupMember) return;
  historySelectionMode = false;
  historySelectedIndexes.clear();
  state.currentChat = c;
  markChatRead(c);
  persistChatState();
  render();
  $("input").focus();
}

function pushMessage(chat, msg) {
  if (!appUnlocked) return;
  if (chat.type === "group" && nativeStateLoaded &&
      !state.groups.some(group => group.groupId === chat.id)) return;
  if (msg.type !== "file" && renderedMessageCharacterCount(msg.text) > MAX_MESSAGE_CHARACTERS) {
    toast(msg.me ? "消息渲染后不能超过 2000 个字符" : "收到的消息超过 2000 个字符，已忽略");
    return;
  }
  const k = chatKey(chat);
  msg.receivedAt = Date.now();
  msg.sentAt ||= msg.receivedAt;
  msg.id ||= (crypto.randomUUID ? crypto.randomUUID() :
    `${msg.receivedAt}-${Math.random().toString(16).slice(2)}`);
  msg.senderName ||= msg.me ? (state.displayName || "我") : peerName(msg.from);
  state.animatedMessageIds.add(msg.id);
  (state.messages[k] ||= []).push(msg);
  if (!msg.me && !isChatVisible(chat)) {
    state.unread[k] = (state.unread[k] || 0) + 1;
  }
  persistChatState();
  renderSidebar();
  if (state.currentChat && chatKey(state.currentChat) === k) renderChat();
}

function isChatVisible(chat) {
  return state.currentChat && chatKey(state.currentChat) === chatKey(chat) &&
    document.visibilityState === "visible" && document.hasFocus();
}

function markChatRead(chat) {
  if (!chat) return;
  delete state.unread[chatKey(chat)];
  persistChatState();
  updateDocumentTitle();
}

function updateDocumentTitle() {
  const unreadCount = Object.values(state.unread).reduce((sum, count) => sum + count, 0);
  document.title = unreadCount ? `(${unreadCount}) LAN Chat` : "LAN Chat";
}

function finishFirstRunIntro() {
  const intro = $("first-run-intro");
  if (intro.hidden) return;
  stopIntroAnimation();
  intro.hidden = true;
  intro.classList.remove("intro-ready");
  intro.dataset.scene = "opening";
  localStorage.setItem("lanchat.onboarding.completed.v1", "true");
  setLockScreenVisible(lockScreenRequired);
  if (lockScreenRequired) {
    if (!$("unlock-password").disabled) $("unlock-password").focus();
  } else if (!$("input").disabled) $("input").focus();
  else $("btn-settings").focus();
}

const introAnimationSteps = [
  { scene: "identity", duration: 2600 },
  { scene: "security", duration: 5200 },
  { scene: "features", duration: 5000 },
  { scene: "exit", duration: 950 },
];

function setIntroAnimationStep(index, runToken) {
  if (runToken !== introRunToken || $("first-run-intro").hidden) return;
  if (index >= introAnimationSteps.length) {
    finishFirstRunIntro();
    return;
  }
  const step = introAnimationSteps[index];
  if (step.scene === "exit" && lockScreenRequired) setLockScreenVisible(true);
  $("first-run-intro").dataset.scene = step.scene;
  introAnimationTimer = window.setTimeout(
    () => setIntroAnimationStep(index + 1, runToken),
    step.duration
  );
}

function stopIntroAnimation() {
  introRunToken++;
  if (introAnimationTimer !== null) {
    clearTimeout(introAnimationTimer);
    introAnimationTimer = null;
  }
}

function startIntroAnimation() {
  stopIntroAnimation();
  const runToken = introRunToken;
  const intro = $("first-run-intro");
  intro.dataset.scene = "opening";
  intro.classList.remove("intro-ready");
  void intro.offsetWidth;
  requestAnimationFrame(() => {
    if (runToken !== introRunToken) return;
    intro.classList.add("intro-ready");
    introAnimationTimer = window.setTimeout(
      () => setIntroAnimationStep(0, runToken),
      1000
    );
  });
}

function showFirstRunIntro(force = false) {
  if (!force && (firstRunIntroQueued ||
      localStorage.getItem("lanchat.onboarding.completed.v1") === "true")) return false;
  firstRunIntroQueued = true;
  requestAnimationFrame(() => requestAnimationFrame(() => {
    const intro = $("first-run-intro");
    intro.hidden = false;
    intro.focus({ preventScroll: true });
    startIntroAnimation();
  }));
  return true;
}

$("btn-intro-preview").addEventListener("click", () => {
  $("dialog-settings").close();
  showFirstRunIntro(true);
});
$("btn-check-updates").addEventListener("click", () => {
  updateCheckWasManual = true;
  updateDownloadUrl = "";
  $("btn-open-update").hidden = true;
  $("btn-check-updates").disabled = true;
  $("update-download-progress").hidden = true;
  $("update-download-status").hidden = true;
  post({ type: "checkForUpdates" });
});
$("btn-open-update").addEventListener("click", () => {
  if (updateDownloadUrl) post({ type: "openUpdatePage", url: updateDownloadUrl });
});
$("first-run-intro").addEventListener("keydown", event => {
  if (event.key === "Tab") {
    event.preventDefault();
    $("first-run-intro").focus({ preventScroll: true });
  }
});
$("setting-animation-speed").addEventListener("input", event => {
  animationSpeed = Math.max(50, Math.min(200, Number(event.currentTarget.value) || 100));
  localStorage.setItem("lanchat.animationSpeed", String(animationSpeed));
  applyAnimationSpeed();
  post({ type: "setAnimationSpeed", speed: String(animationSpeed) });
});
$("accent-choices").addEventListener("click", event => {
  const choice = event.target.closest(".accent-choice");
  if (!choice) return;
  accentColor = choice.dataset.accent;
  localStorage.setItem("lanchat.accentColor", accentColor);
  applyTheme();
});

function activateAfterHistoryLoad() {
  if (!nativeUnlocked || !chatHistoryReady || appUnlocked) return;
  appUnlocked = true;
  setLockScreenVisible(false);
  $("lock-error").textContent = "";
  desktopNotificationsEnabled = localStorage.getItem("lanchat.desktopNotifications") !== "false";
  post({ type: "setNotificationPreference", enabled: desktopNotificationsEnabled });
  for (const [chatKey, muted] of Object.entries(chatNotificationPreferences)) {
    if (muted === true && /^(peer|group):.{1,128}$/.test(chatKey)) {
      post({ type: "setChatNotificationPreference", chatKey, enabled: false });
    }
  }
  notificationPosition = localStorage.getItem("lanchat.notificationPosition") || "top-right";
  if (!["top-left", "top-center", "top-right", "bottom-left", "bottom-center", "bottom-right"].includes(notificationPosition)) {
    notificationPosition = "top-right";
  }
  post({ type: "setNotificationPosition", position: notificationPosition });
  syncNotificationTheme();
  post({ type: "setAnimationSpeed", speed: String(animationSpeed) });
  const savedName = localStorage.getItem("lanchat.displayName");
  if (savedName) {
    state.displayName = isValidDisplayName(savedName) ? savedName : defaultName();
    profileInitialized = true;
    localStorage.setItem("lanchat.displayName", state.displayName);
    post({ type: "setProfile", name: state.displayName });
    if (state.displayName !== savedName) toast("旧显示名称含不支持的字符，已替换");
  }
  if (legacyHistoryPending) persistChatState();
  post({ type: "historyReady" });
  render();
}

function setLockScreenVisible(visible) {
  const screen = $("lock-screen");
  if (!visible) {
    screen.hidden = true;
    screen.classList.remove("lock-screen-visible");
    return;
  }
  if (!screen.hidden && screen.classList.contains("lock-screen-visible")) return;
  screen.hidden = false;
  screen.classList.remove("lock-screen-visible");
  requestAnimationFrame(() => {
    if (!screen.hidden) screen.classList.add("lock-screen-visible");
  });
}

$("lock-form").addEventListener("submit", event => {
  event.preventDefault();
  if (nativeUnlocked || !appLockEnabled) return;
  const password = $("unlock-password").value;
  if (!password) return;
  $("btn-unlock").disabled = true;
  $("lock-error").textContent = "";
  post({ type: "unlockApp", password });
  $("unlock-password").value = "";
});

function openInviteDialog(iv) {
  const dlg = $("dialog-invite");
  $("invite-text").innerHTML =
    `<strong>${peerDisplayMarkup(iv.inviter)}</strong> 邀请你加入群聊<br>「${escapeHtml(iv.name)}」<br>是否同意？`;
  dlg.dataset.inviteId = iv.inviteId;
  dlg.showModal();
}

$("btn-invite-accept").onclick = () => {
  const dlg = $("dialog-invite");
  post({ type: "respondInvite", inviteId: dlg.dataset.inviteId, accept: true });
  dlg.close();
};
$("btn-invite-reject").onclick = () => {
  const dlg = $("dialog-invite");
  post({ type: "respondInvite", inviteId: dlg.dataset.inviteId, accept: false });
  dlg.close();
};

function renderGroupPeerChecklist() {
  const box = $("group-peer-list");
  box.innerHTML = "";
  if (state.online.length === 0) {
    box.innerHTML = `<div class="empty-hint">当前没有在线设备</div>`;
    return;
  }
  for (const p of state.online) {
    const row = document.createElement("label");
    row.className = "peer-check-row";
    row.innerHTML = `
      <input type="checkbox" value="${escapeHtml(p.ip)}">
      <div>
        <div class="peer-check-name">${peerDisplayMarkup(p.ip, p.name || "匿名")}</div>
        <div class="peer-check-ip">${escapeHtml(p.ip)}</div>
      </div>
    `;
    box.appendChild(row);
  }
}

$("btn-new-group").onclick = () => {
  $("group-name").value = "";
  renderGroupPeerChecklist();
  $("dialog-create-group").showModal();
};
$("btn-group-cancel").onclick = () => $("dialog-create-group").close();
$("btn-group-ok").onclick = () => {
  const name = $("group-name").value.trim();
  if (!name) { toast("请输入群名称"); return; }
  const checked = Array.from(
    $("group-peer-list").querySelectorAll('input[type="checkbox"]:checked')
  ).map(x => x.value);
  if (checked.length === 0) { toast("请至少选择一个在线设备"); return; }
  post({ type: "createGroup", name, invitees: checked.join(",") });
  $("dialog-create-group").close();
};
$("btn-join-group").onclick = () => {
  $("join-group-id").value = "";
  $("dialog-join-group").showModal();
  $("join-group-id").focus();
};
$("btn-join-group-cancel").onclick = () => $("dialog-join-group").close();
$("btn-join-group-submit").onclick = () => {
  const groupId = $("join-group-id").value.trim();
  if (!groupId) {
    toast("请输入群聊 ID");
    return;
  }
  post({ type: "joinGroup", groupId });
  $("dialog-join-group").close();
};

const confirmationQueue = [];
let confirmationInProgress = false;
function showNextConfirmation() {
  if (confirmationInProgress || !confirmationQueue.length) return;
  confirmationInProgress = true;
  const request = confirmationQueue.shift();
  const dialog = $("dialog-confirm");
  $("confirm-title").textContent = request.title;
  $("confirm-message").textContent = request.message;
  $("btn-confirm-ok").textContent = request.confirmLabel;
  $("btn-confirm-cancel").onclick = () => dialog.close("cancel");
  $("btn-confirm-ok").onclick = () => dialog.close("confirm");
  dialog.addEventListener("close", () => {
    const accepted = dialog.returnValue === "confirm";
    confirmationInProgress = false;
    request.resolve(accepted);
    showNextConfirmation();
  }, { once: true });
  dialog.showModal();
}

function confirmAction(title, message, confirmLabel = "确认") {
  return new Promise(resolve => {
    confirmationQueue.push({ title, message, confirmLabel, resolve });
    showNextConfirmation();
  });
}

let managedGroupId = "";
function renderGroupManager() {
  const group = state.groups.find(g => g.groupId === managedGroupId);
  if (!group) {
    $("dialog-manage-group").close();
    return;
  }
  const owner = group.isOwner === true;
  $("manage-group-name").value = group.name || "";
  $("manage-group-name").disabled = !owner;
  $("manage-group-description").value = group.description || "";
  $("manage-group-description").disabled = !owner;
  updateGroupDescriptionCounter();
  $("manage-group-role").textContent = owner
    ? "你是群主，可以管理群名称、群简介、成员和邀请。"
    : `群主：${peerName(group.owner)}。你可以退出群聊。`;
  $("btn-manage-rename").hidden = !owner;
  $("btn-manage-description").hidden = !owner;
  $("btn-manage-invite").hidden = !owner;
  $("manage-group-invite-label").hidden = !owner;
  $("manage-group-invitees").hidden = !owner;
  const leaveButton = $("btn-group-leave");
  leaveButton.textContent = owner ? "解散群聊" : "退出群聊";
  leaveButton.className = owner ? "filled-btn danger-filled-btn" : "text-btn";

  const members = $("manage-group-members");
  members.innerHTML = "";
  for (const ip of group.members || []) {
    const row = document.createElement("div");
    row.className = "member-row";
    const info = document.createElement("div");
    info.className = "member-info";
    info.innerHTML = `<div class="peer-check-name">${peerDisplayMarkup(ip)}${ip === group.owner ? '<span class="owner-badge">群主</span>' : ""}</div><div class="peer-check-ip">${escapeHtml(ip)}</div>`;
    bindProfilePopover(info.querySelector(".peer-check-name"), ip, true);
    row.appendChild(info);
    if (owner && ip !== group.owner) {
      const remove = document.createElement("button");
      remove.className = "text-btn danger-btn";
      remove.textContent = "移除";
      remove.onclick = async () => {
        if (await confirmAction("移出群成员", `确定将 ${peerName(ip)} 移出群聊吗？`, "移除")) {
          post({ type: "manageGroup", action: "remove", groupId: managedGroupId, memberIp: ip });
        }
      };
      row.appendChild(remove);
    }
    members.appendChild(row);
  }
  if (!members.children.length) members.innerHTML = `<div class="empty-hint">暂无成员</div>`;

  const invitees = $("manage-group-invitees");
  invitees.innerHTML = "";
  const currentMembers = new Set(group.members || []);
  const available = state.online.filter(peer => !currentMembers.has(peer.ip));
  if (!available.length) {
    invitees.innerHTML = `<div class="empty-hint">没有可邀请的在线设备</div>`;
  } else {
    for (const peer of available) {
      const row = document.createElement("label");
      row.className = "peer-check-row";
      row.innerHTML = `<input type="checkbox" value="${escapeHtml(peer.ip)}"><div><div class="peer-check-name">${peerDisplayMarkup(peer.ip, peer.name || "匿名")}</div><div class="peer-check-ip">${escapeHtml(peer.ip)}</div></div>`;
      invitees.appendChild(row);
    }
  }
}

$("btn-group-manage").onclick = () => {
  if (!state.currentChat || state.currentChat.type !== "group") return;
  managedGroupId = state.currentChat.id;
  renderGroupManager();
  $("dialog-manage-group").showModal();
};
$("btn-peer-block").addEventListener("click", () => {
  const chat = state.currentChat;
  if (!chat || chat.type !== "peer") return;
  requestPeerBlockChange(chat.id, !isPeerBlocked(chat.id));
});
$("btn-manage-cancel").onclick = () => $("dialog-manage-group").close();
$("btn-manage-rename").onclick = () => {
  const name = $("manage-group-name").value.trim();
  if (!name) { toast("群名称不能为空"); return; }
  post({ type: "manageGroup", action: "rename", groupId: managedGroupId, name });
};
$("manage-group-description").addEventListener("input", updateGroupDescriptionCounter);
function updateGroupDescriptionCounter() {
  const field = $("manage-group-description");
  const characters = [...field.value];
  if (characters.length > 60) field.value = characters.slice(0, 60).join("");
  $("manage-group-description-counter").textContent =
    `${Math.min(characters.length, 60)} / 60`;
}
$("btn-manage-description").onclick = () => {
  post({
    type: "manageGroup",
    action: "description",
    groupId: managedGroupId,
    description: $("manage-group-description").value,
  });
};
$("btn-manage-invite").onclick = () => {
  const checked = Array.from(
    $("manage-group-invitees").querySelectorAll('input[type="checkbox"]:checked')
  ).map(input => input.value);
  if (!checked.length) { toast("请选择要邀请的在线设备"); return; }
  post({ type: "manageGroup", action: "invite", groupId: managedGroupId, memberIps: checked.join(",") });
};
$("btn-group-leave").onclick = async () => {
  const group = state.groups.find(g => g.groupId === managedGroupId);
  if (!group) return;
  const action = group.isOwner ? "dissolve" : "leave";
  const title = group.isOwner ? "解散群聊" : "退出群聊";
  const prompt = group.isOwner
    ? `解散「${group.name}」后，所有成员将无法继续使用此群聊。此操作无法撤销。`
    : `退出「${group.name}」后，你将不再收到此群聊的消息。`;
  if (await confirmAction(title, prompt, group.isOwner ? "解散群聊" : "退出群聊")) {
    post({ type: "manageGroup", action, groupId: managedGroupId });
    $("dialog-manage-group").close();
  }
};

function updateCpoauthSettingsStatus() {
  const preview = $("settings-luogu-avatar");
  const status = $("settings-luogu-status");
  $("settings-name").disabled = Boolean(ownLuoguId);
  $("btn-reset-name").disabled = Boolean(ownLuoguId);
  preview.hidden = true;
  preview.removeAttribute("src");
  if (!ownLuoguId) {
    status.textContent = "尚未通过 CP OAuth 认证；普通洛谷用户 ID 不再接受为身份凭据。";
    $("btn-cpoauth-disconnect").hidden = true;
    return;
  }
  preview.src = luoguAvatarUrl(ownLuoguId);
  preview.hidden = false;
  $("btn-cpoauth-disconnect").hidden = false;
  status.textContent = `已通过 CP OAuth 认证：洛谷用户「${ownLuoguName}」（ID ${ownLuoguId}）。`;
  preview.onerror = () => {
    preview.hidden = true;
    status.textContent = `已通过 CP OAuth 认证：洛谷用户「${ownLuoguName}」（ID ${ownLuoguId}）；头像加载失败。`;
  };
}
function openSettings() {
  settingsBubbleAppearanceOriginal = { ...ownBubbleAppearance };
  $("settings-name").value = state.displayName || ownLuoguName || "";
  $("settings-bio").value = ownBio;
  updateBioCounter();
  $("settings-cpoauth-client-secret").value = "";
  $("setting-bubble-card").checked = ownBubbleAppearance.showCard;
  $("setting-bubble-text-color").value = ownBubbleAppearance.textColor;
  $("setting-bubble-text-color").disabled = ownBubbleAppearance.showCard;
  updateCpoauthSettingsStatus();
  $("setting-desktop-notifications").checked = desktopNotificationsEnabled;
  $("setting-notification-position").value = notificationPosition;
  settingsThemeOriginal = themePreference;
  $("setting-theme").value = themePreference;
  $("setting-chat-size").value = chatFontSize;
  setChatFontSize(chatFontSize);
  $("setting-app-lock").checked = appLockEnabled;
  $("setting-app-lock-current").value = "";
  $("setting-app-lock-password").value = "";
  $("setting-app-lock-confirm").value = "";
  $("app-version").textContent = `当前版本：${state.version || "加载中"}`;
  $("bubble-preview-name").textContent = state.displayName || "我";
  setBubbleStatus(ownBubblePath
    ? "已设置我的气泡样式；聊天对象和群成员会在同步后看到。"
    : "仅影响你发出的聊天气泡；设置后，与你聊天的人和群成员都能看到。");
  $("setting-app-lock-current").hidden = !appLockEnabled;
  $("app-lock-fields").hidden = !appLockEnabled;
  updateSettingsIpBox();
  renderBlockedPeers();
  renderBubbleProfilePreview();
  $("dialog-settings").showModal();
  refreshBubbleContrast();
  post({ type: "getState" });
}
function updateBioCounter() {
  const field = $("settings-bio");
  const characters = [...field.value];
  if (characters.length > 60) field.value = characters.slice(0, 60).join("");
  const count = Math.min(characters.length, 60);
  $("settings-bio-counter").textContent = `${count} / 60`;
}
$("settings-bio").addEventListener("input", updateBioCounter);
$("btn-settings").onclick = openSettings;
$("btn-cpoauth-authorize").addEventListener("click", () => {
  $("btn-cpoauth-authorize").disabled = true;
  $("settings-luogu-status").textContent = "正在打开 LANChat 授权窗口…";
  const clientSecret = $("settings-cpoauth-client-secret").value;
  $("settings-cpoauth-client-secret").value = "";
  post({ type: "startCpoauth", clientSecret });
});
$("btn-cpoauth-disconnect").addEventListener("click", () => {
  ownLuoguId = "";
  ownLuoguName = "";
  localStorage.removeItem("lanchat.cpoauthLuoguId");
  localStorage.removeItem("lanchat.cpoauthLuoguName");
  state.displayName = localStorage.getItem("lanchat.customDisplayName") || machineDefaultName();
  localStorage.setItem("lanchat.displayName", state.displayName);
  $("settings-name").value = state.displayName;
  $("settings-name").disabled = false;
  $("btn-reset-name").disabled = false;
  post({ type: "setProfile", name: state.displayName });
  saveOwnBubbleAppearance();
  updateCpoauthSettingsStatus();
  renderSidebar();
  renderChat();
  toast("已解除 CP OAuth 账号关联");
});
$("setting-bubble-card").addEventListener("change", event => {
  ownBubbleAppearance.showCard = event.target.checked;
  $("setting-bubble-text-color").disabled = event.target.checked;
  applyBubbleAppearances();
});
$("setting-bubble-text-color").addEventListener("input", event => {
  ownBubbleAppearance.textColor = event.target.value;
  applyBubbleAppearances();
});
$("btn-chat-notifications").onclick = () => {
  if (!state.currentChat) return;
  setChatNotificationsMuted(state.currentChat, !isChatNotificationsMuted(state.currentChat));
};
$("btn-test-notification").onclick = () => post({ type: "testNotification" });
$("btn-bubble-profile").onclick = () => $("bubble-profile-file").click();
$("bubble-profile-file").addEventListener("change", async event => {
  const file = event.target.files?.[0];
  event.target.value = "";
  if (!file || bubbleProfileUploadInProgress) return;
  const ext = /\.([a-z0-9]+)$/i.exec(file.name)?.[1].toLowerCase() || "";
  const supportedImage = ["apng", "png", "jpg", "jpeg", "webp", "gif", "bmp", "avif"].includes(ext) &&
    (!file.type || file.type.startsWith("image/"));
  const supportedVideo = ["mp4", "webm"].includes(ext) &&
    (!file.type || ["video/mp4", "video/webm"].includes(file.type));
  if (!supportedImage && !supportedVideo) {
    toast("请选择支持的图片、动图或 MP4/WebM 视频");
    return;
  }
  if (supportedImage && file.size > MAX_BUBBLE_PROFILE_BYTES) {
    toast("图片或动图不能超过 8 MB");
    return;
  }
  if (supportedVideo && file.size > MAX_BUBBLE_VIDEO_BYTES) {
    toast("气泡视频不能超过 30 MB");
    return;
  }
  bubbleProfileUploadInProgress = true;
  bubbleProfileUploadPendingNative = false;
  $("btn-bubble-profile").disabled = true;
  $("btn-clear-bubble-profile").disabled = true;
  try {
    let extension = ext === "jpeg" ? "jpg" : ext === "apng" ? "png" : ext;
    let uploadFile = file;
    let videoDurationMs = 0;
    if (supportedVideo) {
      try {
        const url = URL.createObjectURL(file);
        try {
          const duration = await new Promise((resolve, reject) => {
            const video = document.createElement("video");
            video.preload = "metadata";
            video.onloadedmetadata = () => resolve(video.duration);
            video.onerror = () => reject(new Error("无法读取视频时长"));
            video.src = url;
          });
          if (!Number.isFinite(duration) || duration <= 0 ||
              duration > MAX_BUBBLE_VIDEO_DURATION_SECONDS) {
            throw new Error("气泡视频必须在 1 分钟以内");
          }
          videoDurationMs = Math.ceil(duration * 1000);
        } finally {
          URL.revokeObjectURL(url);
        }
      } catch (error) {
        console.error("Could not inspect the selected chat bubble video:", error);
        toast(error.message || "无法读取视频时长");
        return;
      }
    }
    setBubbleStatus(supportedVideo
      ? "正在用 FFmpeg 快速压缩视频并同步…"
      : "正在保存并同步气泡样式…");
    try {
      const dataUrl = await new Promise((resolve, reject) => {
        const reader = new FileReader();
        reader.onload = () => resolve(reader.result);
        reader.onerror = () => reject(reader.error || new Error("无法读取背景文件"));
        reader.readAsDataURL(uploadFile);
      });
      if (typeof dataUrl !== "string") throw new Error("无法读取气泡样式文件");
      post({
        type: "setBubbleProfile",
        extension,
        durationMs: String(videoDurationMs),
        data: dataUrl.slice(dataUrl.indexOf(",") + 1)
      });
      bubbleProfileUploadPendingNative = true;
    } catch (error) {
      bubbleProfileUploadPendingNative = false;
      console.error("Could not read the selected chat bubble profile:", error);
      setBubbleStatus("气泡样式读取失败。");
      toast("读取气泡样式失败");
    }
  } finally {
    if (!bubbleProfileUploadPendingNative) {
      bubbleProfileUploadInProgress = false;
      $("btn-bubble-profile").disabled = false;
      $("btn-clear-bubble-profile").disabled = false;
    }
  }
});
$("btn-clear-bubble-profile").onclick = () => {
  post({ type: "clearBubbleProfile" });
};
function restoreUncommittedBubbleSettings() {
  ownBubbleAppearance.showCard = settingsBubbleAppearanceOriginal.showCard;
  ownBubbleAppearance.textColor = settingsBubbleAppearanceOriginal.textColor;
  applyBubbleAppearances();
  renderSidebar();
  renderChat();
}
$("btn-settings-cancel").onclick = () => {
  $("settings-cpoauth-client-secret").value = "";
  themePreference = settingsThemeOriginal;
  $("setting-theme").value = themePreference;
  applyTheme();
  refreshBubbleContrast();
  syncNotificationTheme();
  restoreUncommittedBubbleSettings();
  $("dialog-settings").close();
};
$("dialog-settings").addEventListener("cancel", () => {
  $("settings-cpoauth-client-secret").value = "";
  themePreference = settingsThemeOriginal;
  applyTheme();
  refreshBubbleContrast();
  syncNotificationTheme();
  restoreUncommittedBubbleSettings();
});
$("setting-theme").onchange = () => {
  themePreference = $("setting-theme").value;
  applyTheme();
  refreshBubbleContrast();
  syncNotificationTheme();
};
$("setting-app-lock").onchange = () => {
  $("app-lock-fields").hidden = !appLockEnabled && !$("setting-app-lock").checked;
  $("setting-app-lock-current").hidden = !appLockEnabled;
};
$("setting-chat-size").oninput = event => setChatFontSize(event.target.value);
$("btn-export-history").onclick = () => {
  const rows = Object.entries(state.messages).flatMap(([key, messages]) =>
    (Array.isArray(messages) ? messages : []).map(message => ({ key, message })));
  if (!rows.length) { toast("没有可导出的聊天记录"); return; }
  rows.sort((a, b) => (a.message.receivedAt || 0) - (b.message.receivedAt || 0));
  const pad = number => String(number).padStart(2, "0");
  const lines = rows.map(({ message }) => {
    const time = new Date(message.receivedAt || Date.now());
    const stamp = `${time.getFullYear()}.${pad(time.getMonth() + 1)}.${pad(time.getDate())} ${pad(time.getHours())}:${pad(time.getMinutes())}`;
    const username = (message.senderName || (message.me ? (state.displayName || "我") : peerName(message.from)))
      .replace(/[\r\n]+/g, " ");
    const content = (message.retracted ? "撤回了一条消息" :
      message.type === "file" ? `文件：${message.name}` : (message.text || ""))
      .replace(/[\r\n]+/g, " ");
    return `${username} [${stamp}]: ${content}`;
  });
  const blob = new Blob(["\uFEFF", lines.join("\r\n")], { type: "text/plain;charset=utf-8" });
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = `LANChat-${new Date().toISOString().slice(0, 10).replace(/-/g, "")}.txt`;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
  toast("聊天记录已导出");
};
$("btn-reset-name").onclick = () => {
  $("settings-name").value = machineDefaultName();
};
$("btn-settings-save").onclick = () => {
  saveSettings();
};
function saveSettings() {
  $("settings-cpoauth-client-secret").value = "";
  const name = ownLuoguId ? ownLuoguName : $("settings-name").value;
  if (!isValidDisplayName(name)) {
    toast("显示名仅允许中文和可见 ASCII 字符，不允许反斜杠、换行或不可见字符");
    return;
  }
  const bio = $("settings-bio").value;
  if ([...bio].length > 60) {
    toast("个人简介不能超过 60 字");
    return;
  }
  const targetLockEnabled = $("setting-app-lock").checked;
  const newPassword = $("setting-app-lock-password").value;
  const confirmPassword = $("setting-app-lock-confirm").value;
  const currentPassword = $("setting-app-lock-current").value;
  let lockRequest = null;
  if (targetLockEnabled && newPassword) {
    if (newPassword.length < 6) { toast("应用密码至少需要 6 位"); return; }
    if (newPassword !== confirmPassword) { toast("两次输入的新密码不一致"); return; }
    if (appLockEnabled && !currentPassword) { toast("请输入当前应用密码"); return; }
    lockRequest = { type: "setAppLock", enabled: true, password: newPassword, currentPassword };
  } else if (targetLockEnabled && !appLockEnabled) {
    toast("请先设置至少 6 位的新密码");
    return;
  } else if (!targetLockEnabled && appLockEnabled) {
    if (!currentPassword) { toast("请输入当前应用密码以关闭应用锁"); return; }
    lockRequest = { type: "setAppLock", enabled: false, currentPassword };
  }

  desktopNotificationsEnabled = $("setting-desktop-notifications").checked;
  localStorage.setItem("lanchat.desktopNotifications", desktopNotificationsEnabled ? "true" : "false");
  post({ type: "setNotificationPreference", enabled: desktopNotificationsEnabled });
  notificationPosition = $("setting-notification-position").value;
  localStorage.setItem("lanchat.notificationPosition", notificationPosition);
  post({ type: "setNotificationPosition", position: notificationPosition });
  themePreference = $("setting-theme").value;
  localStorage.setItem("lanchat.theme", themePreference);
  applyTheme();
  refreshBubbleContrast();
  syncNotificationTheme();
  setChatFontSize($("setting-chat-size").value);
  if (lockRequest) post(lockRequest);
  state.displayName = name;
  ownBio = bio;
  profileInitialized = true;
  localStorage.setItem("lanchat.displayName", name);
  if (!ownLuoguId) localStorage.setItem("lanchat.customDisplayName", name);
  post({ type: "setProfile", name });
  ownBubbleAppearance.showCard = $("setting-bubble-card").checked;
  ownBubbleAppearance.textColor = $("setting-bubble-text-color").value;
  saveOwnBubbleAppearance();
  $("dialog-settings").close();
  renderSidebar();
  renderChat();
  $("setting-app-lock-current").value = "";
  $("setting-app-lock-password").value = "";
  $("setting-app-lock-confirm").value = "";
  toast("显示名已保存并广播");
}

const MAX_FILE_SIZE = 1024 * 1024 * 1024;
const FILE_CHUNK_SIZE = 32 * 1024;
const pendingOutgoingFileTransfers = new Map();
const incomingFileOfferQueue = [];
let promptingForIncomingFile = false;
function bytesToBase64(bytes) {
  let binary = "";
  for (let offset = 0; offset < bytes.length; offset += 0x8000) {
    binary += String.fromCharCode(...bytes.subarray(offset, offset + 0x8000));
  }
  return btoa(binary);
}

$("btn-attach").onclick = () => {
  if (state.currentChat) $("file-input").click();
};
$("file-input").addEventListener("change", async event => {
  const file = event.target.files && event.target.files[0];
  event.target.value = "";
  if (!file || !state.currentChat) return;
  if (file.size > MAX_FILE_SIZE) {
    toast("文件不能超过 1 GB");
    return;
  }

  const fileId = crypto.randomUUID
    ? crypto.randomUUID()
    : `${Date.now()}-${Math.random().toString(16).slice(2)}`;
  const chat = { ...state.currentChat };
  const message = {
    type: "file",
    transferId: fileId,
    name: file.name,
    size: file.size,
    status: "等待接收",
    text: `文件：${file.name}`,
    me: true,
  };
  pushMessage(chat, message);
  pendingOutgoingFileTransfers.set(fileId, { file, chat, message });
  post({
    type: "sendFileOffer",
    chatType: chat.type,
    chatId: chat.id,
    fileId,
    fileName: file.name,
    fileSize: String(file.size),
  });
  if (file.size <= MAX_IMAGE_PREVIEW_BYTES && isPreviewableImage(file.name, file.type)) {
    void createImageThumbnail(file).then(previewData => {
      if (!previewData) return;
      message.previewData = previewData;
      persistChatState();
      if (chatKey(state.currentChat) === chatKey(chat)) renderChat();
    }).catch(error => {
      console.warn("Could not generate an image thumbnail:", error);
    });
  }

});

async function sendFileChunks(file, chat, fileId, message) {
  const count = Math.max(1, Math.ceil(file.size / FILE_CHUNK_SIZE));
  try {
    for (let index = 0; index < count; index++) {
      const start = index * FILE_CHUNK_SIZE;
      const bytes = new Uint8Array(await file.slice(start, Math.min(start + FILE_CHUNK_SIZE, file.size)).arrayBuffer());
      post({
        type: "sendFileChunk",
        chatType: chat.type,
        chatId: chat.id,
        fileId,
        fileName: file.name,
        fileSize: String(file.size),
        chunkIndex: String(index),
        chunkCount: String(count),
        data: bytesToBase64(bytes),
      });
    }
  } catch (error) {
    console.error("Could not read file for transfer:", error);
    message.status = "发送失败";
    persistChatState();
    renderChat();
    toast("读取文件失败");
  }
}

async function promptForIncomingFiles() {
  if (promptingForIncomingFile) return;
  promptingForIncomingFile = true;
  while (incomingFileOfferQueue.length) {
    const offer = incomingFileOfferQueue.shift();
    const accepted = await confirmAction(
      "接收大文件",
      `${peerName(offer.from)} 想发送「${offer.name}」（${formatFileSize(Number(offer.size) || 0)}）。是否接收？`,
      "接收"
    );
    post({
      type: "respondFileOffer",
      from: offer.from,
      groupId: offer.groupId,
      fileId: offer.fileId,
      accept: accepted,
    });
  }
  promptingForIncomingFile = false;
}

function queueIncomingFileOffer(offer) {
  incomingFileOfferQueue.push(offer);
  void promptForIncomingFiles();
}

$("send").onclick = () => {
  const text = $("input").value.trim();
  if (!text || !state.currentChat) return;
  if (renderedMessageCharacterCount(text) > MAX_MESSAGE_CHARACTERS) {
    toast("消息渲染后不能超过 2000 个字符");
    updateMessageCounter();
    return;
  }
  if (state.currentChat.type === "peer") {
    if (state.localIps.includes(state.currentChat.id)) {
      toast("不能给自己发送私聊");
      return;
    }
    if (isPeerBlocked(state.currentChat.id)) {
      toast("已拉黑此设备，无法发送消息");
      return;
    }
    if (!state.online.some(peer => peer.ip === state.currentChat.id)) {
      toast("对方当前离线，消息未发送");
      return;
    }
    const messageId = crypto.randomUUID ? crypto.randomUUID() :
      `${Date.now()}-${Math.random().toString(16).slice(2)}`;
    const sentAt = Date.now();
    pendingPrivateMessages.set(messageId, {
      to: state.currentChat.id,
      text,
      sentAt,
    });
    post({ type: "sendPrivate", to: state.currentChat.id, text, messageId, sentAt: String(sentAt) });
  } else {
    const messageId = crypto.randomUUID ? crypto.randomUUID() :
      `${Date.now()}-${Math.random().toString(16).slice(2)}`;
    const sentAt = Date.now();
    post({ type: "sendGroup", groupId: state.currentChat.id, text, messageId, sentAt: String(sentAt) });
    // 群消息本地回显由 C++ 的 groupMessage(me:true) 推送，这里不重复加
  }
  $("input").value = "";
  $("input").style.height = "auto";
  closeMentionList();
  updateMessageCounter();
};
let mentionCandidates = [];
let mentionStart = -1;
let mentionActiveIndex = 0;
function closeMentionList() {
  mentionCandidates = [];
  mentionStart = -1;
  $("mention-list").hidden = true;
  $("mention-list").replaceChildren();
}
function insertMention(ip) {
  if (state.currentChat?.type !== "group") return;
  const memberName = peerName(ip);
  const input = $("input");
  const start = input.selectionStart;
  const end = input.selectionEnd;
  const prefix = start > 0 && !/\s/.test(input.value[start - 1]) ? " " : "";
  const suffix = end < input.value.length && !/\s/.test(input.value[end]) ? " " : "";
  input.setRangeText(`${prefix}@${memberName}${suffix}`, start, end, "end");
  input.focus();
  closeMentionList();
  input.dispatchEvent(new Event("input", { bubbles: true }));
}
function updateMentionSuggestions() {
  const input = $("input");
  if (state.currentChat?.type !== "group") {
    closeMentionList();
    return;
  }
  const caret = input.selectionStart;
  const beforeCaret = input.value.slice(0, caret);
  const atIndex = beforeCaret.lastIndexOf("@");
  if (atIndex < 0 || (atIndex > 0 && !/\s/.test(beforeCaret[atIndex - 1]))) {
    closeMentionList();
    return;
  }
  const query = beforeCaret.slice(atIndex + 1).toLocaleLowerCase();
  if (/\s/.test(query)) {
    closeMentionList();
    return;
  }
  const group = state.groups.find(item => item.groupId === state.currentChat.id);
  if (!group) {
    closeMentionList();
    return;
  }
  mentionCandidates = (group.members || [])
    .filter(ip => !state.localIps.includes(ip))
    .map(ip => ({ ip, name: peerName(ip) }))
    .filter(candidate =>
      candidate.name.toLocaleLowerCase().includes(query) ||
      candidate.ip.toLocaleLowerCase().includes(query));
  if (!mentionCandidates.length) {
    closeMentionList();
    return;
  }
  mentionStart = atIndex;
  mentionActiveIndex = Math.min(mentionActiveIndex, mentionCandidates.length - 1);
  const list = $("mention-list");
  list.replaceChildren();
  mentionCandidates.forEach((candidate, index) => {
    const option = document.createElement("button");
    option.type = "button";
    option.className = index === mentionActiveIndex ? "mention-option active" : "mention-option";
    option.innerHTML = `${peerDisplayMarkup(candidate.ip, candidate.name)}<span>${escapeHtml(candidate.ip)}</span>`;
    option.addEventListener("mousedown", event => event.preventDefault());
    option.addEventListener("click", () => {
      input.setRangeText(`@${candidate.name} `, mentionStart, input.selectionStart, "end");
      input.focus();
      closeMentionList();
      input.dispatchEvent(new Event("input", { bubbles: true }));
    });
    list.appendChild(option);
  });
  list.hidden = false;
}
$("input").addEventListener("keydown", e => {
  if (!$("mention-list").hidden && mentionCandidates.length) {
    if (e.key === "ArrowDown" || e.key === "ArrowUp") {
      e.preventDefault();
      const direction = e.key === "ArrowDown" ? 1 : -1;
      mentionActiveIndex =
        (mentionActiveIndex + direction + mentionCandidates.length) % mentionCandidates.length;
      updateMentionSuggestions();
      return;
    }
    if (e.key === "Escape") {
      closeMentionList();
      return;
    }
    if (e.key === "Enter" && !e.shiftKey) {
      e.preventDefault();
      const candidate = mentionCandidates[mentionActiveIndex];
      if (candidate) {
        const input = $("input");
        input.setRangeText(`@${candidate.name} `, mentionStart, input.selectionStart, "end");
        closeMentionList();
        input.dispatchEvent(new Event("input", { bubbles: true }));
      }
      return;
    }
  }
  if (e.key === "Enter" && !e.shiftKey) {
    e.preventDefault();
    $("send").click();
  }
});
$("input").addEventListener("input", () => {
  const el = $("input");
  el.style.height = "auto";
  el.style.height = Math.min(el.scrollHeight, 140) + "px";
  updateMentionSuggestions();
  updateMessageCounter();
});

$("btn-refresh-peers").onclick = () => post({ type: "refreshPeers" });

function handleMessage(e) {
  let msg = e.data;
  if (typeof msg === "string") {
    try { msg = JSON.parse(msg); } catch { return; }
  }
  if (msg.type === "appLockState") {
    appLockEnabled = msg.enabled === true;
    nativeUnlocked = msg.locked !== true && !msg.configError;
    lockScreenRequired = msg.locked === true || Boolean(msg.configError);
    const introWillPlay = showFirstRunIntro();
    setLockScreenVisible(lockScreenRequired && !introWillPlay);
    $("btn-unlock").disabled = false;
    $("unlock-password").disabled = Boolean(msg.configError);
    $("lock-error").textContent = msg.configError
      ? "应用锁配置损坏，网络功能已禁用。请恢复 app-lock.dat 后重启。"
      : "";
    $("lock-form").hidden = !appLockEnabled && !msg.configError;
    if (nativeUnlocked) activateAfterHistoryLoad();
    else if (!msg.configError && !introWillPlay) $("unlock-password").focus();
    return;
  }
  if (msg.type === "appUnlockFailed") {
    $("btn-unlock").disabled = false;
    $("unlock-password").focus();
    $("lock-error").textContent = msg.message || "密码错误，请重试";
    return;
  }
  if (msg.type === "chatHistory") {
    try {
      if (msg.data) {
        const data = JSON.parse(msg.data);
        if (!data || typeof data !== "object") throw new Error("Invalid history payload");
        state.messages = data.messages && typeof data.messages === "object" ? data.messages : {};
        state.unread = data.unread && typeof data.unread === "object" ? data.unread : {};
        state.currentChat = data.currentChat &&
          ["peer", "group"].includes(data.currentChat.type) &&
          typeof data.currentChat.id === "string" ? data.currentChat : null;
        localStorage.removeItem("lanchat.chatState.v1");
        legacyHistoryPending = false;
      } else {
        legacyHistoryPending = restoreChatState();
      }
      chatHistoryReadFailed = false;
    } catch (error) {
      console.error("Could not decrypt or parse chat history:", error);
      chatHistoryReadFailed = true;
      toast("加密聊天记录无法读取；本次不会覆盖原记录");
    }
    chatHistoryReady = true;
    activateAfterHistoryLoad();
    return;
  }
  if (msg.type === "chatHistoryLoadFailed") {
    chatHistoryReadFailed = true;
    chatHistoryReady = true;
    toast("加密聊天记录读取失败；本次不会覆盖原记录");
    activateAfterHistoryLoad();
    return;
  }
  if (!appUnlocked) return;
  switch (msg.type) {
    case "state":
      {
      const previousOrder = state.sidebarOrder.slice();
      const previousChat = state.currentChat;
      state.localIps = msg.localIps || [];
      if (state.localIps.length && localIpRefreshTimer !== null) {
        clearTimeout(localIpRefreshTimer);
        localIpRefreshTimer = null;
      }
      if (msg.displayName && msg.displayName !== state.displayName) {
        state.displayName = msg.displayName;
        if (profileInitialized) localStorage.setItem("lanchat.displayName", msg.displayName);
        if (!$("dialog-settings").open) $("settings-name").value = msg.displayName;
      }
      state.online = msg.online || [];
      requestLuoguAwardInfo(ownLuoguId);
      if (typeof msg.version === "string") {
        state.version = msg.version;
        $("app-version").textContent = `当前版本：${msg.version}`;
      }
      state.blockedPeers = Array.isArray(msg.blockedPeers) ? msg.blockedPeers : state.blockedPeers;
      state.groups = msg.groups || [];
      nativeStateLoaded = true;
      state.pendingInvites = msg.pendingInvites || [];
      const removedGroupHistory = removeUnavailableGroupChats();
      let removedCurrentGroup = false;
      if (state.currentChat?.type === "peer" &&
          !state.online.some(peer => peer.ip === state.currentChat.id) &&
          !state.groups.some(group => group.members?.includes(state.currentChat.id)) &&
          !(Array.isArray(state.messages[chatKey(state.currentChat)]) &&
            state.messages[chatKey(state.currentChat)].length > 0)) {
        state.currentChat = null;
      }
      if (previousChat?.type === "group" &&
          !state.groups.some(group => group.groupId === previousChat.id)) {
        removedCurrentGroup = true;
        const removedKey = chatKey(previousChat);
        const removedIndex = previousOrder.indexOf(removedKey);
        const candidates = [
          removedIndex > 0 ? previousOrder[removedIndex - 1] : null,
          ...previousOrder.slice(Math.max(removedIndex + 1, 0)),
          ...previousOrder.slice(0, Math.max(removedIndex - 1, 0)).reverse(),
        ].filter(Boolean);
        const nextKey = candidates.find(key => {
          const [type, ...parts] = key.split(":");
          const id = parts.join(":");
          return type === "peer" || (type === "group" &&
            state.groups.some(group => group.groupId === id));
        });
        if (nextKey) {
          const [type, ...parts] = nextKey.split(":");
          const id = parts.join(":");
          const group = type === "group" ? state.groups.find(item => item.groupId === id) : null;
          state.currentChat = { type, id, name: group ? group.name : peerName(id) };
        } else {
          state.currentChat = null;
        }
      }
      if (removedGroupHistory || removedCurrentGroup) persistChatState();
      if (!profileInitialized && state.localIps.length) {
        const name = machineDefaultName();
        state.displayName = name;
        localStorage.setItem("lanchat.displayName", name);
        profileInitialized = true;
        post({ type: "setProfile", name });
      }
      if (state.currentChat?.type === "group") {
        const g = state.groups.find(x => x.groupId === state.currentChat.id);
        if (g) state.currentChat.name = g.name;
      }
      if ($("dialog-manage-group").open) renderGroupManager();
      render();
      renderBlockedPeers();
      if (state.currentChat && chatKey(state.currentChat) !== chatKey(previousChat)) {
        requestAnimationFrame(() => $("input").focus());
      }
      break;
      }
    case "peerBlockResult": {
      pendingPeerBlockChanges.delete(msg.ip);
      if (msg.ok) {
        state.blockedPeers = msg.blocked
          ? Array.from(new Set([...state.blockedPeers, msg.ip]))
          : state.blockedPeers.filter(ip => ip !== msg.ip);
        renderSidebar();
        renderChat();
        renderBlockedPeers();
        const status = !msg.blocked ? "已取消拉黑"
          : msg.noticeSent ? "已拉黑，并已通知对方" : "已拉黑；对方下次连接时会收到提示";
        toast(status);
      } else {
        toast("黑名单保存失败");
        renderChat();
        renderBlockedPeers();
      }
      break;
    }

    case "privateMessage":
      {
        if (isPeerBlocked(msg.from)) break;
        const chat = { type: "peer", id: msg.from, name: peerName(msg.from) };
        const incoming = {
          from: msg.from,
          text: msg.text,
          id: msg.messageId,
          sentAt: Number(msg.sentAt) || undefined,
          legacyMessageIdPending: !msg.messageId,
        };
        pushMessage(chat, incoming);
      }
      break;
    case "privateMessageId": {
      if (isPeerBlocked(msg.from)) break;
      const messages = state.messages[`peer:${msg.from}`] || [];
      const message = [...messages].reverse().find(item =>
        item.from === msg.from && item.legacyMessageIdPending);
      if (message) {
        message.id = msg.messageId;
        const sentAt = Number(msg.sentAt);
        if (Number.isFinite(sentAt) && sentAt > 0) message.sentAt = sentAt;
        delete message.legacyMessageIdPending;
        persistChatState();
        if (chatKey(state.currentChat) === `peer:${msg.from}`) renderChat();
      }
      break;
    }
    case "privateMessageSent":
      {
        pendingPrivateMessages.delete(msg.messageId);
        const chat = { type: "peer", id: msg.to, name: peerName(msg.to) };
        pushMessage(chat, {
          from: state.localIps[0] || "",
          text: msg.text,
          me: true,
          id: msg.messageId,
          sentAt: Number(msg.sentAt) || undefined,
          retractUntil: msg.retractable ? Date.now() + 60_000 : 0,
        });
      }
      break;

    case "groupMessage": {
      if (isPeerBlocked(msg.from)) break;
      const me = msg.me === true || state.localIps.includes(msg.from);
      const g = state.groups.find(x => x.groupId === msg.groupId);
      const chat = { type: "group", id: msg.groupId, name: g ? g.name : msg.groupId };
      const incoming = {
        from: msg.from,
        text: msg.text,
        me,
        id: msg.messageId,
        sentAt: Number(msg.sentAt) || undefined,
      };
      pushMessage(chat, incoming);
      break;
    }
    case "groupMessageSent": {
      const message = (state.messages[`group:${msg.groupId}`] || [])
        .find(item => item.id === msg.messageId);
      if (message) {
        message.retractUntil = Date.now() + 60_000;
        persistChatState();
        if (chatKey(state.currentChat) === `group:${msg.groupId}`) renderChat();
      }
      break;
    }
    case "groupMessageFailed":
      toast("群消息发送失败");
      break;
    case "groupJoinPending":
      toast(`已发送加入「${msg.groupId}」的申请，等待群主处理`);
      break;
    case "groupJoinSendFailed":
      toast(msg.message || "无法发送群聊加入申请");
      break;
    case "groupJoinRequest":
      void confirmAction(
        "群聊加入申请",
        `${peerName(msg.requester)} 申请加入「${msg.name}」。`,
        "同意加入"
      ).then(accepted => post({
        type: "answerGroupJoin",
        groupId: msg.groupId,
        requester: msg.requester,
        accepted,
      }));
      break;
    case "groupJoinResult":
      toast(msg.accepted === true
        ? `群主已同意你加入「${msg.name || msg.groupId}」`
        : `群主拒绝了加入「${msg.name || msg.groupId}」的申请`);
      break;
    case "messageRetracted":
      applyMessageRetraction(msg.chatType, msg.chatId, msg.messageId);
      break;
    case "messageRetractResult":
      pendingMessageRetractions.delete(msg.messageId);
      if (msg.ok) {
        applyMessageRetraction(msg.chatType, msg.chatId, msg.messageId);
      } else {
        toast("撤回失败：消息已超过 1 分钟或无法送达");
        const key = chatKey({ type: msg.chatType, id: msg.chatId });
        if (chatKey(state.currentChat) === key) renderChat();
      }
      break;

    case "fileSent":
    case "fileSendFailed": {
      pendingOutgoingFileTransfers.delete(msg.fileId);
      for (const messages of Object.values(state.messages)) {
        const fileMessage = messages.find(message => message.transferId === msg.fileId);
        if (fileMessage) {
          fileMessage.status = msg.type === "fileSent" ? "已发送" : "发送失败";
          break;
        }
      }
      persistChatState();
      renderSidebar();
      renderChat();
      if (msg.type === "fileSendFailed") toast("文件发送失败");
      break;
    }

    case "fileOffer": {
      if (isPeerBlocked(msg.from)) break;
      queueIncomingFileOffer(msg);
      break;
    }

    case "fileOfferReady": {
      const transfer = pendingOutgoingFileTransfers.get(msg.fileId);
      if (!transfer) break;
      pendingOutgoingFileTransfers.delete(msg.fileId);
      const acceptedCount = Number(msg.acceptedCount) || 0;
      if (acceptedCount <= 0) {
        transfer.message.status = "未接收";
        persistChatState();
        renderChat();
        toast("没有接收方同意接收文件");
        break;
      }
      transfer.message.status = "发送中";
      persistChatState();
      renderChat();
      void sendFileChunks(transfer.file, transfer.chat, msg.fileId, transfer.message);
      break;
    }

    case "fileOfferResponseFailed":
      toast("大文件接收确认未能发送");
      break;

    case "fileReceived": {
      const isGroup = Boolean(msg.groupId);
      const group = isGroup ? state.groups.find(g => g.groupId === msg.groupId) : null;
      const chat = isGroup
        ? { type: "group", id: msg.groupId, name: group ? group.name : msg.groupId }
        : { type: "peer", id: msg.from, name: peerName(msg.from) };
      const incoming = {
        type: "file",
        transferId: msg.fileId,
        name: msg.name,
        size: Number(msg.size) || 0,
        status: "已接收",
        savedPath: msg.path,
        text: `文件：${msg.name}`,
        from: msg.from,
      };
      pushMessage(chat, incoming);
      break;
    }

    case "fileReceiveFailed":
      toast(`文件接收失败：${msg.name || "未知文件"}`);
      break;

    case "groupActionFailed":
      toast(msg.message || "群聊操作失败");
      break;

    case "profileNameConflict":
      state.displayName = msg.displayName || state.displayName;
      $("settings-name").value = state.displayName;
      localStorage.setItem("lanchat.displayName", state.displayName);
      toast("局域网内已有设备使用此名称，请换一个名称");
      break;
    case "peerBlockedNotice":
      toast(`${msg.name || peerName(msg.ip)} 已将你拉黑，你的消息不会送达`);
      break;
    case "versionMismatch":
      if (msg.messageId) {
        const pending = pendingPrivateMessages.get(msg.messageId);
        if (pending) {
          pendingPrivateMessages.delete(msg.messageId);
          if (state.currentChat?.type === "peer" &&
              state.currentChat.id === pending.to && !$("input").value) {
            $("input").value = pending.text;
            $("input").dispatchEvent(new Event("input", { bubbles: true }));
          }
        }
        if (msg.chatType === "group" && state.currentChat?.type === "group" &&
            state.currentChat.id === msg.chatId && !$("input").value) {
          $("input").value = msg.text || "";
          $("input").dispatchEvent(new Event("input", { bubbles: true }));
        }
      }
      toast(msg.message || "应用版本不一致，消息未发送");
      break;
    case "updateCheckResult":
      $("btn-check-updates").disabled = false;
      $("update-download-progress").hidden = true;
      $("update-download-status").hidden = true;
      updateDownloadUrl = typeof msg.downloadUrl === "string" ? msg.downloadUrl : "";
      $("btn-open-update").hidden = !updateDownloadUrl;
      if (msg.currentVersion) {
        state.version = msg.currentVersion;
        $("app-version").textContent = `当前版本：${msg.currentVersion}`;
      }
      if (msg.latestVersion && msg.latestVersion !== msg.currentVersion) {
        $("app-version").textContent =
          `当前版本：${msg.currentVersion} · 服务版本：${msg.latestVersion} · ${msg.status}`;
      } else if (msg.updateAvailable === true) {
        $("app-version").textContent =
          `当前版本：${msg.currentVersion} · ${msg.status}`;
      } else {
        $("app-version").textContent = `${msg.status || "版本检查完成"} · ${state.version}`;
      }
      if (updateCheckWasManual) toast(msg.status || "版本检查完成");
      updateCheckWasManual = false;
      break;
    case "updateDownloading":
      $("btn-check-updates").disabled = true;
      $("btn-open-update").hidden = true;
      $("update-download-progress").hidden = false;
      $("update-download-progress").value = 0;
      $("update-download-status").hidden = false;
      $("update-download-status").textContent = "正在连接更新服务器…";
      $("app-version").textContent =
        `当前版本：${state.version} · 正在下载并验证 ${msg.latestVersion}`;
      break;
    case "updateDownloadProgress": {
      const progress = $("update-download-progress");
      const received = Number(msg.received) || 0;
      const total = Number(msg.total) || 0;
      const percent = Math.max(0, Math.min(100, Number(msg.percent) || 0));
      progress.hidden = false;
      progress.value = percent;
      const amount = total
        ? `${formatFileSize(received)} / ${formatFileSize(total)} (${percent}%)`
        : `${formatFileSize(received)} downloaded`;
      $("update-download-status").hidden = false;
      $("update-download-status").textContent = `更新下载：${amount}`;
      break;
    }
    case "updateRestarting":
      $("btn-check-updates").disabled = true;
      $("btn-open-update").hidden = true;
      $("update-download-progress").hidden = true;
      $("update-download-status").hidden = true;
      $("app-version").textContent =
        `正在安装 ${msg.latestVersion}；主程序即将关闭并由更新程序重启`;
      break;
    case "updateInstallFailed":
      $("btn-check-updates").disabled = false;
      $("update-download-progress").hidden = true;
      $("update-download-status").hidden = true;
      updateDownloadUrl = typeof msg.downloadUrl === "string" ? msg.downloadUrl : "";
      $("btn-open-update").hidden = !updateDownloadUrl;
      $("app-version").textContent =
        `自动更新失败：${msg.message || "未知错误"}${msg.latestVersion ? ` · 可手动下载 ${msg.latestVersion}` : ""}`;
      toast("自动更新失败，可使用下载直链手动更新");
      break;
    case "updatePageOpenFailed":
      toast("无法打开更新页面，请检查系统浏览器设置");
      break;
    case "externalLinkOpenFailed":
      toast("无法打开此 Markdown 链接，请检查系统浏览器设置");
      break;
    case "sendFailed":
      {
        const pending = pendingPrivateMessages.get(msg.messageId);
        if (pending) {
          pendingPrivateMessages.delete(msg.messageId);
          if (state.currentChat?.type === "peer" &&
              state.currentChat.id === pending.to && !$("input").value) {
            $("input").value = pending.text;
            $("input").dispatchEvent(new Event("input", { bubbles: true }));
          }
        }
        toast("发送失败：对方不可达，消息未保存");
        break;
      }
    case "networkFailed":
      toast(msg.message || "网络服务启动失败");
      break;
    case "profileFailed":
      toast("用户名同步失败");
      break;
    case "notificationPreferenceFailed":
      toast("提醒设置保存失败");
      break;
    case "notificationPositionFailed":
      toast("通知位置保存失败");
      break;
    case "notificationThemeFailed":
      toast("通知主题同步失败");
      break;
    case "chatNotificationPreferenceFailed":
      toast("单个会话的通知设置失败");
      break;
    case "cpoauthResult":
      $("btn-cpoauth-authorize").disabled = false;
      if (msg.success !== true || !validLuoguId(msg.id) ||
          !isValidDisplayName(msg.name)) {
        const reason = msg.success === true
          ? "CP OAuth 返回的洛谷账号信息无效"
          : (msg.message || "CP OAuth 授权失败");
        $("settings-luogu-status").textContent = reason;
        toast(reason);
        break;
      }
      if (!ownLuoguId && isValidDisplayName(state.displayName)) {
        localStorage.setItem("lanchat.customDisplayName", state.displayName);
      }
      ownLuoguId = msg.id;
      ownLuoguName = msg.name;
      requestLuoguAwardInfo(ownLuoguId);
      localStorage.setItem("lanchat.cpoauthLuoguId", ownLuoguId);
      localStorage.setItem("lanchat.cpoauthLuoguName", ownLuoguName);
      state.displayName = ownLuoguName;
      localStorage.setItem("lanchat.displayName", ownLuoguName);
      $("settings-name").value = ownLuoguName;
      post({ type: "setProfile", name: ownLuoguName });
      saveOwnBubbleAppearance();
      updateCpoauthSettingsStatus();
      renderSidebar();
      renderChat();
      toast(`已认证洛谷账号「${ownLuoguName}」`);
      break;
    case "luoguAwardInfo":
      if (msg.success !== true || !validLuoguId(msg.id)) {
        console.warn("Could not load Luogu award information:", msg.message || "unknown error");
        break;
      }
      luoguAwardInfoById[msg.id] = {
        ccfLevel: Number.isInteger(Number(msg.ccfLevel))
          ? Math.max(0, Math.min(100, Number(msg.ccfLevel))) : 0,
        hasAwards: msg.hasAwards === true,
      };
      localStorage.setItem("lanchat.luoguAwardInfo", JSON.stringify(luoguAwardInfoById));
      renderSidebar();
      renderChat();
      break;
    case "bubbleProfileSaved":
      finishBubbleProfileUpload();
      ownBubblePath = msg.path || "";
      localStorage.setItem("lanchat.ownBubble", ownBubblePath);
      localStorage.removeItem("lanchat.chatBackground");
      invalidateBubbleAsset(ownBubblePath);
      bubbleStyleCache.clear();
      setBubbleStatus("我的聊天气泡已更新：在线聊天对象和群成员正在同步，离线设备下次连接后会获取。");
      renderBubbleProfilePreview();
      renderChat();
      toast("聊天气泡样式已更新并开始同步");
      break;
    case "bubbleProfileReceived":
      if (typeof msg.from === "string" && msg.from && typeof msg.path === "string") {
        remoteBubblePaths[msg.from] = msg.path;
        localStorage.setItem("lanchat.remoteBubbles", JSON.stringify(remoteBubblePaths));
        invalidateBubbleAsset(msg.path);
        renderChat();
      }
      break;
    case "bubbleProfileCleared":
      if (typeof msg.from === "string") {
        delete remoteBubblePaths[msg.from];
        localStorage.setItem("lanchat.remoteBubbles", JSON.stringify(remoteBubblePaths));
        renderChat();
      } else {
        bubbleAssetVersions.delete(ownBubblePath);
        ownBubblePath = "";
        localStorage.removeItem("lanchat.ownBubble");
        localStorage.removeItem("lanchat.chatBackground");
        bubbleStyleCache.clear();
        setBubbleStatus("已恢复默认聊天气泡。");
        renderBubbleProfilePreview();
        renderChat();
      }
      break;
    case "bubbleProfileFailed":
      finishBubbleProfileUpload();
      setBubbleStatus(msg.message || "气泡样式保存或同步失败。");
      toast(msg.message || "聊天气泡样式处理失败");
      break;
    case "bubbleAppearanceRequest":
      if (typeof msg.from === "string" && msg.from) {
        post({ ...bubbleAppearancePayload(), type: "sendBubbleAppearance", to: msg.from });
      }
      break;
    case "bubbleAppearanceReceived":
      if (typeof msg.from === "string" && msg.from) {
        remoteBubbleAppearances[msg.from] = {
          showCard: msg.showCard !== false,
          textColor: /^#[0-9a-f]{6}$/i.test(msg.textColor || "")
            ? msg.textColor : "#ffffff",
          cpoauthVerified: msg.cpoauthVerified === true,
          luoguId: msg.cpoauthVerified === true && validLuoguId(msg.luoguId)
            ? msg.luoguId : "",
          bio: typeof msg.bio === "string" && [...msg.bio].length <= 60
            ? msg.bio : "",
        };
        requestLuoguAwardInfo(remoteBubbleAppearances[msg.from].luoguId);
        localStorage.setItem("lanchat.remoteBubbleAppearances",
          JSON.stringify(remoteBubbleAppearances));
        applyBubbleAppearances();
        renderSidebar();
        renderChat();
      }
      break;
    case "bubbleAppearanceFailed":
      toast("聊天气泡外观或洛谷头像同步失败");
      break;
    case "chatHistorySaved":
      if (legacyHistoryPending) {
        localStorage.removeItem("lanchat.chatState.v1");
        legacyHistoryPending = false;
      }
      break;
    case "chatHistorySaveFailed":
      toast("聊天记录加密保存失败");
      break;
    case "appLockSettingsChanged":
      appLockEnabled = msg.enabled === true;
      $("setting-app-lock").checked = appLockEnabled;
      $("setting-app-lock-current").hidden = !appLockEnabled;
      $("app-lock-fields").hidden = !appLockEnabled;
      $("setting-app-lock-current").value = "";
      $("setting-app-lock-password").value = "";
      $("setting-app-lock-confirm").value = "";
      toast(appLockEnabled ? "应用锁已启用" : "应用锁已关闭");
      break;
    case "appLockSettingsFailed":
      toast(msg.message || "应用锁设置失败");
      break;
    case "inviteFailed":
      toast("邀请发送失败");
      break;
    case "respondFailed":
      toast("响应邀请失败");
      break;
    case "peerSecurityWarning":
      toast(`安全校验失败：${msg.ip || "设备"}身份指纹不匹配`);
      break;
  }
}

window.addEventListener("focus", () => {
  if (state.currentChat && document.visibilityState === "visible") {
    markChatRead(state.currentChat);
    renderSidebar();
  }
});
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "visible" && document.hasFocus() && state.currentChat) {
    markChatRead(state.currentChat);
    renderSidebar();
  }
});

function bootWhenWebViewReady() {
  let attempts = 0;
  const tryBoot = () => {
    const candidate = window.chrome && window.chrome.webview;
    if (!candidate) {
      if (++attempts >= 40) {
        const box = $("settings-device-ip");
        if (box) box.textContent = "请在 LANChat 桌面客户端中查看";
        return;
      }
      setTimeout(tryBoot, 50);
      return;
    }
    wv = candidate;
    wv.addEventListener("message", handleMessage);

    post({ type: "ready" });
  };
  tryBoot();
}

setChatFontSize(chatFontSize);
$("lock-form").hidden = true;
bootWhenWebViewReady();