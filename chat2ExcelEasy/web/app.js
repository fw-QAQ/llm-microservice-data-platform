"use strict";

(() => {
  const config = window.Chat2ExcelConfig;
  const byId = id => document.getElementById(id);
  const ui = Object.fromEntries([
    "fileInput", "chooseFile", "chooseLabel", "filePath", "fileStatus", "healthStatus",
    "messages", "emptyState", "jumpBottom", "messageForm", "messageInput", "sendButton",
    "sendLabel", "sendIcon", "charCount", "inputHelp", "notice"
  ].map(id => [id, byId(id)]));
  const state = { fileId: null, uploading: false, streaming: false, controller: null, follow: true };
  const httpPage = /^https?:$/.test(location.protocol);
  const apiBase = (config.apiBaseUrl || (httpPage ? location.origin : config.serverUrl)).replace(/\/$/, "");
  const api = path => apiBase + path;
  const timeFormat = new Intl.DateTimeFormat("zh-CN", { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });

  function notify(message, error = false) {
    ui.notice.textContent = message;
    ui.notice.classList.toggle("error", error);
  }

  function scrollToLatest(force = false) {
    if (force || state.follow) ui.messages.scrollTop = ui.messages.scrollHeight;
  }

  function syncControls() {
    const count = Array.from(ui.messageInput.value).length;
    ui.charCount.textContent = `${count}/${config.maxMessageChars}`;
    ui.charCount.classList.toggle("over-limit", count > config.maxMessageChars);
    ui.messageInput.setAttribute("aria-invalid", String(count > config.maxMessageChars));
    ui.chooseFile.disabled = !httpPage || state.uploading || state.streaming;
    ui.chooseLabel.textContent = state.uploading ? "上传中…" : "选择文件";
    ui.sendButton.disabled = !httpPage || state.uploading || (!state.streaming &&
      (!state.fileId || !ui.messageInput.value.trim() || count > config.maxMessageChars));
    ui.sendButton.classList.toggle("streaming", state.streaming);
    ui.sendLabel.textContent = state.streaming ? "停止" : "发送";
    ui.sendButton.setAttribute("aria-label", state.streaming ? "停止本次生成" : "发送问题");
    ui.sendIcon.querySelector("path").setAttribute("d", state.streaming ? "M6 6h8v8H6z" : "m4 10 6-6 6 6M10 4v12");
    ui.inputHelp.textContent = state.streaming ? "正在分析，您可以点击停止生成" : state.uploading
      ? "正在上传文件，请稍候" : state.fileId ? "文件已就绪，可以开始分析" : "先上传 Excel，再输入您的问题";
    ui.messageInput.style.height = "auto";
    ui.messageInput.style.height = Math.min(150, Math.max(55, ui.messageInput.scrollHeight)) + "px";
  }

  // 输入法组词阶段不截断文字，提交或粘贴完成后按 Unicode 字符限制到 2000 字。
  function enforceInputLimit(event) {
    if (!event?.isComposing) {
      const characters = Array.from(ui.messageInput.value);
      if (characters.length > config.maxMessageChars) {
        ui.messageInput.value = characters.slice(0, config.maxMessageChars).join("");
        notify("每条问题最多 2000 字，超出部分未输入。", true);
      }
    }
    syncControls();
  }

  function addMessage(role, text) {
    ui.emptyState.hidden = true;
    const row = document.createElement("article");
    row.className = `message ${role}`;
    const avatar = document.createElement("span");
    avatar.className = "avatar";
    avatar.textContent = role === "user" ? "我" : "✧";
    avatar.setAttribute("aria-hidden", "true");
    const main = document.createElement("div");
    main.className = "message-main";
    const body = document.createElement("div");
    body.className = "message-body" + (role === "assistant" ? " markdown pending" : "");
    body.textContent = text;
    const time = document.createElement("time");
    time.className = "message-time";
    const now = new Date();
    time.dateTime = now.toISOString();
    time.textContent = timeFormat.format(now);
    const note = document.createElement("div");
    note.className = "message-note";
    main.append(body, time, note);
    row.append(avatar, main);
    ui.messages.append(row);
    scrollToLatest(true);
    return { body, time, note };
  }

  /** 统一翻译已知 HTTP 错误；错误正文按文本处理，不插入页面 HTML。 */
  async function requireSuccess(response) {
    if (response.ok) return;
    const messages = {
      400: "请求参数不正确，请检查后重试。", 404: "文件记录已失效，请重新上传 Excel。",
      413: "文件或请求内容过大，请缩小后重试。", 415: "文件或请求格式不受支持。",
      422: "无法解析此 Excel，请确认它是有效且可读取的 .xlsx 工作簿。",
      500: "服务器处理失败，请稍后重试。", 503: "分析模型暂不可用，请检查服务器模型配置。"
    };
    let detail = "";
    try { const data = await response.json(); if (typeof data.error === "string") detail = data.error; } catch { /* 代理可能返回非 JSON 错误页。 */ }
    if (response.status === 404) state.fileId = null;
    throw new Error(messages[response.status] || detail || `服务器返回错误（${response.status}）。`);
  }

  async function uploadFile(file) {
    if (!file || state.uploading || state.streaming) return;
    if (!/\.xlsx$/i.test(file.name)) return notify("仅支持 .xlsx 格式，请重新选择文件。", true);
    if (!file.size) return notify("文件为空，请选择有效的 Excel 文件。", true);
    state.uploading = true;
    state.fileId = null;
    ui.filePath.value = file.name;
    ui.fileStatus.textContent = "正在上传，请勿关闭页面…";
    notify("");
    syncControls();
    const controller = new AbortController();
    state.controller = controller;
    const timeout = setTimeout(() => controller.abort(), 120000);
    try {
      const response = await fetch(api(`/api/uploadFile?fileName=${encodeURIComponent(file.name)}`), {
        method: "POST", headers: { "Content-Type": "application/octet-stream" }, body: file, signal: controller.signal
      });
      await requireSuccess(response);
      const data = await response.json();
      if (data.success !== true || typeof data.result?.fileId !== "string" || !data.result.fileId) {
        throw new Error("服务器没有返回有效的文件 ID，请重新上传。");
      }
      state.fileId = data.result.fileId;
      const size = file.size < 1048576 ? `${Math.max(1, Math.round(file.size / 1024))} KB` : `${(file.size / 1048576).toFixed(1)} MB`;
      ui.fileStatus.textContent = `已上传 · ${size}`;
      ui.emptyState.hidden = true;
      const context = document.createElement("p");
      context.className = "context-note";
      context.textContent = `已上传 ${file.name} · 后续问题将分析此文件`;
      ui.messages.append(context);
      scrollToLatest(true);
      notify("文件上传成功，请输入您想了解的问题。");
      ui.messageInput.focus();
    } catch (error) {
      ui.fileStatus.textContent = "上传失败，请重新选择文件重试";
      notify(error.name === "AbortError" ? "上传超时，请检查连接后重试。" : friendlyError(error), true);
    } finally {
      clearTimeout(timeout);
      state.uploading = false;
      state.controller = null;
      syncControls();
    }
  }

  function friendlyError(error) {
    if (error instanceof TypeError) return "连接失败，请检查网络和服务器是否可用。";
    if (/Model stream failed|ChatSDK/.test(error.message)) return "模型生成失败或响应中断，请稍后重试。";
    return error.message || "处理失败，请稍后重试。";
  }

  /** 通过 fetch 读取 POST SSE；UTF-8 解码和 SSE 事件均跨网络分片保留状态。 */
  async function sendMessage() {
    const question = ui.messageInput.value;
    if (state.streaming || state.uploading || !state.fileId || !question.trim()) return;
    if (Array.from(question).length > config.maxMessageChars) return notify("每条问题最多 2000 字。", true);
    const fileId = state.fileId;
    const controller = new AbortController();
    state.controller = controller;
    state.streaming = true;
    state.follow = true;
    addMessage("user", question);
    const message = addMessage("assistant", "正在读取数据并分析…");
    ui.messageInput.value = "";
    syncControls();
    notify("");
    let raw = "";
    let done = false;
    let renderTimer = null;
    let idleTimer = null;
    let timedOut = false;
    let reader = null;
    let accepted = false;
    function render(final = false) {
      clearTimeout(renderTimer);
      renderTimer = null;
      if (!raw) return;
      message.body.classList.remove("pending");
      try {
        window.Chat2ExcelMarkdown.render(message.body, raw, final);
      } catch {
        // 渲染失败仍保留完整文本，不因格式或高亮异常丢失已收到的分析结果。
        message.body.textContent = raw;
        message.body.style.whiteSpace = "pre-wrap";
      }
      scrollToLatest();
    }
    function scheduleRender() {
      // 数据越长，重绘间隔越大；避免每个 token 都重新解析整个 Markdown 文档。
      if (renderTimer === null) renderTimer = setTimeout(() => render(), Math.min(750, 80 + raw.length / 300));
    }
    function resetIdleTimeout() {
      clearTimeout(idleTimer);
      idleTimer = setTimeout(() => { timedOut = true; controller.abort(); }, config.streamIdleTimeoutMs);
    }
    try {
      resetIdleTimeout();
      const response = await fetch(api("/api/sendMessage"), {
        method: "POST", headers: { "Content-Type": "application/json", "Accept": "text/event-stream" },
        body: JSON.stringify({ fileId, message: question }), signal: controller.signal
      });
      await requireSuccess(response);
      if (!response.headers.get("Content-Type")?.toLowerCase().startsWith("text/event-stream") || !response.body) {
        throw new Error("服务器未返回有效的流式响应。");
      }
      accepted = true;
      const decoder = new TextDecoder("utf-8", { fatal: true });
      const parser = window.Chat2ExcelSse.createParser(event => {
        if (done) return;
        const chunk = window.Chat2ExcelSse.decodeEvent(event);
        if (chunk.done) { done = true; return; }
        if (raw.length + chunk.text.length > config.maxResponseChars) {
          throw new Error("本次回复过长，已保留收到的内容。请缩小分析范围后重新提问。");
        }
        raw += chunk.text;
        scheduleRender();
      });
      reader = response.body.getReader();
      while (!done) {
        const part = await reader.read();
        if (part.done) {
          parser.push(decoder.decode());
          parser.finish();
          break;
        }
        resetIdleTimeout();
        parser.push(decoder.decode(part.value, { stream: true }));
      }
      if (!done) throw new Error("连接在收到结束标记前断开，当前回复可能不完整。");
      if (!raw) throw new Error("模型没有返回有效的分析内容，请重新提问。");
      render(true);
      notify("分析已完成。");
    } catch (error) {
      render(true);
      const reason = controller.signal.aborted ? (timedOut ? "等待响应超时，请检查服务器后重试。" : "已停止生成。") : friendlyError(error);
      message.body.classList.remove("pending");
      if (!raw) message.body.textContent = "本次分析未完成。";
      message.note.textContent = raw ? `${reason} 以上内容可能不完整。` : reason;
      notify(reason, !controller.signal.aborted || timedOut);
      // 在服务器接受请求前失败时恢复问题，保留用户已经输入的新草稿。
      if (!accepted && !ui.messageInput.value) ui.messageInput.value = question;
    } finally {
      clearTimeout(renderTimer);
      clearTimeout(idleTimer);
      if (reader) {
        try { await reader.cancel(); } catch { /* 连接可能已经中断。 */ }
        reader.releaseLock();
      }
      const receivedAt = new Date();
      message.time.dateTime = receivedAt.toISOString();
      message.time.textContent = timeFormat.format(receivedAt);
      state.streaming = false;
      state.controller = null;
      syncControls();
      scrollToLatest();
    }
  }

  async function checkHealth() {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 8000);
    try {
      const response = await fetch(api("/api/health"), { cache: "no-store", signal: controller.signal });
      const data = await response.json();
      if (!response.ok || data.status !== "healthy") throw new Error("unhealthy");
      ui.healthStatus.dataset.state = "online";
      ui.healthStatus.lastElementChild.textContent = "服务已连接";
    } catch {
      ui.healthStatus.dataset.state = "offline";
      ui.healthStatus.lastElementChild.textContent = "服务暂不可用";
    } finally { clearTimeout(timeout); }
  }

  ui.chooseFile.addEventListener("click", () => { ui.fileInput.value = ""; ui.fileInput.click(); });
  ui.fileInput.addEventListener("change", () => uploadFile(ui.fileInput.files[0]));
  ui.messageInput.addEventListener("input", enforceInputLimit);
  ui.messageInput.addEventListener("compositionend", enforceInputLimit);
  ui.messageInput.addEventListener("keydown", event => {
    if (event.key === "Enter" && !event.shiftKey && !event.isComposing && event.keyCode !== 229) {
      event.preventDefault();
      if (!state.streaming) sendMessage();
    }
  });
  ui.messageForm.addEventListener("submit", event => {
    event.preventDefault();
    if (state.streaming) state.controller?.abort(); else sendMessage();
  });
  ui.messages.addEventListener("scroll", () => {
    state.follow = ui.messages.scrollHeight - ui.messages.clientHeight - ui.messages.scrollTop < 100;
    ui.jumpBottom.hidden = state.follow;
  }, { passive: true });
  ui.jumpBottom.addEventListener("click", () => { state.follow = true; scrollToLatest(true); ui.jumpBottom.hidden = true; });
  document.querySelectorAll("[data-question]").forEach(button => button.addEventListener("click", () => {
    ui.messageInput.value = button.dataset.question;
    syncControls();
    ui.messageInput.focus();
  }));
  window.Chat2ExcelMarkdown.attachCopyHandler(ui.messages, notify);
  syncControls();
  if (!httpPage) {
    ui.healthStatus.dataset.state = "offline";
    ui.healthStatus.lastElementChild.textContent = "请通过服务器打开";
    notify(`请在浏览器访问 ${config.serverUrl}/ 使用页面，勿直接打开本地 HTML 文件。`, true);
  } else {
    checkHealth();
    const healthTimer = setInterval(checkHealth, 30000);
    window.addEventListener("pagehide", () => { clearInterval(healthTimer); state.controller?.abort(); }, { once: true });
  }
})();
