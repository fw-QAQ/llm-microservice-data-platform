"use strict";

// SSE 行可能横跨多个网络包；按字符维护行状态，同时兼容 LF、CRLF 和 CR。
window.Chat2ExcelSse = (() => {
  function createParser(onEvent) {
    let line = "";
    let data = [];
    let eventName = "message";
    let skipLf = false;
    let firstCharacter = true;
    let eventLength = 0;
    const maxEventLength = 8 * 1024 * 1024;

    function acceptLine() {
      const current = line;
      line = "";
      if (current === "") {
        if (data.length) onEvent({ type: eventName, data: data.join("\n") });
        data = [];
        eventName = "message";
        eventLength = 0;
        return;
      }
      if (current.startsWith(":")) return;
      const colon = current.indexOf(":");
      const field = colon < 0 ? current : current.slice(0, colon);
      let value = colon < 0 ? "" : current.slice(colon + 1);
      if (value.startsWith(" ")) value = value.slice(1);
      if (field === "data") data.push(value);
      if (field === "event") eventName = value;
    }

    return {
      push(text) {
        for (const character of text) {
          if (firstCharacter) {
            firstCharacter = false;
            if (character === "\uFEFF") continue;
          }
          if (skipLf) {
            skipLf = false;
            if (character === "\n") continue;
          }
          if (character === "\r" || character === "\n") {
            acceptLine();
            skipLf = character === "\r";
          } else {
            line += character;
            if (++eventLength > maxEventLength) throw new Error("单条流式消息过大，请缩小分析范围后重试。");
          }
        }
      },
      finish() {
        // 未被空行结束的事件不提交，避免把截断的数据误判为完整的 [DONE]。
        line = "";
        data = [];
      }
    };
  }

  // 后端发送 JSON 字符串；同时兼容第九份文档中的纯文本 data 字段。
  function decodeEvent(event) {
    if (event.data.trim() === "[DONE]") return { done: true, text: "" };
    let value = event.data;
    try { value = JSON.parse(event.data); } catch { /* 纯文本 SSE 保留原文。 */ }
    if (event.type === "error" || (value && typeof value === "object" && value.error)) {
      const message = value && typeof value === "object" ? value.error : value;
      throw new Error(typeof message === "string" ? message : "模型生成失败，请稍后重试。");
    }
    if (typeof value === "object" && value !== null) throw new Error("服务返回了无法识别的消息格式。");
    return { done: false, text: typeof value === "string" ? value : event.data };
  }
  return Object.freeze({ createParser, decodeEvent });
})();
