const $ = (id) => document.getElementById(id);
let ws;
let myName = "";
let lastMessage = null;

function initials(name) {
  return Array.from(name.trim())[0]?.toLocaleUpperCase("mn-MN") || "?";
}

function avatarColor(name) {
  let hash = 0;
  for (const char of name) hash = (hash * 31 + char.codePointAt(0)) | 0;
  return `hsl(${Math.abs(hash) % 360} 37% 39%)`;
}

function makeAvatar(name, extraClass = "") {
  const avatar = document.createElement("span");
  avatar.className = `avatar ${extraClass}`.trim();
  avatar.textContent = initials(name);
  avatar.style.setProperty("--avatar-bg", avatarColor(name));
  avatar.setAttribute("aria-hidden", "true");
  return avatar;
}

function updateUsers(names) {
  const list = $("users");
  list.replaceChildren();
  for (const name of names) {
    const item = document.createElement("li");
    item.className = "user-row";
    item.append(makeAvatar(name));
    const label = document.createElement("span");
    label.className = "user-name";
    label.textContent = name;
    item.append(label);
    list.append(item);
  }
  $("member-count").textContent = String(names.length);
}

function addNotice(message) {
  const item = document.createElement("li");
  item.className = "system-message";
  item.textContent = message;
  $("log").append(item);
  lastMessage = null;
  scrollToLatest();
}

function scrollToLatest() {
  const log = $("log");
  log.scrollTop = log.scrollHeight;
}

function addMessage(name, message) {
  const now = Date.now();
  const compact = lastMessage?.name === name && now - lastMessage.time <= 5 * 60 * 1000;
  let group;

  if (compact) {
    group = lastMessage.element;
    group.classList.add("compact");
  } else {
    group = document.createElement("li");
    group.className = `message-group${name === myName ? " own-message" : ""}`;
    group.append(makeAvatar(name));

    const content = document.createElement("div");
    content.className = "message-content";
    const meta = document.createElement("div");
    meta.className = "message-meta";
    const author = document.createElement("span");
    author.className = "message-author";
    author.textContent = name;
    const time = document.createElement("time");
    time.className = "message-time";
    time.dateTime = new Date(now).toISOString();
    time.textContent = new Intl.DateTimeFormat("mn-MN", { hour: "2-digit", minute: "2-digit" }).format(now);
    meta.append(author, time);
    content.append(meta);
    group.append(content);
    $("log").append(group);
  }

  const line = document.createElement("p");
  line.className = "message-text";
  line.textContent = message;
  group.querySelector(".message-content").append(line);
  lastMessage = { name, time: now, element: group };
  scrollToLatest();
}

function setConnected(connected) {
  $("connection-dot").classList.toggle("connected", connected);
  $("profile-card").classList.toggle("connected", connected);
  $("my-name").textContent = connected ? myName : "Зочин";
  $("my-avatar").textContent = connected ? initials(myName) : "Х";
  $("profile-card").querySelector("small").lastChild.textContent = connected ? " Холбогдсон" : " Холбогдоогүй";
}

$("join").addEventListener("submit", (event) => {
  event.preventDefault();
  myName = $("name").value.trim();
  if (!myName) return;

  const protocol = location.protocol === "https:" ? "wss:" : "ws:";
  try {
    ws = new WebSocket(`${protocol}//${location.host}`);
  } catch {
    $("status").textContent = "Серверт холбогдож чадсангүй. Хуудас серверээр нээгдсэн эсэхийг шалгана уу.";
    return;
  }

  $("status").textContent = "Холбогдож байна…";
  ws.addEventListener("open", () => {
    ws.send(myName);
    $("welcome").hidden = true;
    $("chat").hidden = false;
    $("status").textContent = "Холбогдсон";
    setConnected(true);
    $("text").focus();
  }, { once: true });

  ws.addEventListener("message", ({ data }) => {
    const [type, ...rest] = String(data).split("\t");
    if (type === "U") updateUsers(rest);
    if (type === "J") addNotice(`${rest[0]} нэгдлээ`);
    if (type === "L") addNotice(`${rest[0]} гарлаа`);
    if (type === "M") addMessage(rest[0], rest.slice(1).join("\t"));
  });

  ws.addEventListener("error", () => {
    $("status").textContent = "Холболтод алдаа гарлаа. Сервер ажиллаж байгаа эсэхийг шалгана уу.";
  });

  ws.addEventListener("close", () => {
    $("status").textContent = "Холболт тасарлаа. Дахин нэгдэхийн тулд хочоо оруулна уу.";
    $("welcome").hidden = false;
    $("chat").hidden = true;
    updateUsers([]);
    setConnected(false);
  });
});

$("send").addEventListener("submit", (event) => {
  event.preventDefault();
  const message = $("text").value.trim();
  if (!message || !ws || ws.readyState !== WebSocket.OPEN) return;
  ws.send(message);
  $("text").value = "";
  $("text").focus();
});
