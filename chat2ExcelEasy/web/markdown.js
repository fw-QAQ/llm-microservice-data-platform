"use strict";

window.Chat2ExcelMarkdown = (() => {
  /** 将模型文本渲染为安全的 Markdown，代码和表格均限制在气泡宽度内。 */
  function render(container, text, final = false) {
    if (!window.marked || !window.DOMPurify) {
      container.textContent = text;
      container.style.whiteSpace = "pre-wrap";
      return;
    }
    const html = window.marked.parse(text, { gfm: true, breaks: true, async: false });
    container.innerHTML = window.DOMPurify.sanitize(html, {
      USE_PROFILES: { html: true },
      FORBID_TAGS: ["style", "img", "form", "input", "button", "textarea", "iframe", "video", "audio"],
      FORBID_ATTR: ["style", "id", "name"],
      ALLOW_DATA_ATTR: false
    });
    container.querySelectorAll("a").forEach(link => {
      link.target = "_blank";
      link.rel = "noopener noreferrer";
    });
    container.querySelectorAll("table").forEach(table => {
      const wrapper = document.createElement("div");
      wrapper.className = "table-scroll";
      table.replaceWith(wrapper);
      wrapper.append(table);
    });
    container.querySelectorAll("pre > code").forEach(code => {
      const block = document.createElement("div");
      block.className = "code-block";
      const toolbar = document.createElement("div");
      toolbar.className = "code-toolbar";
      const language = document.createElement("span");
      const languageName = Array.from(code.classList).find(name => name.startsWith("language-"));
      language.textContent = languageName ? languageName.slice(9) : "代码";
      const copy = document.createElement("button");
      copy.type = "button";
      copy.className = "copy-code";
      copy.textContent = "复制代码";
      copy.setAttribute("aria-label", "复制此代码块");
      toolbar.append(language, copy);
      const pre = code.parentElement;
      pre.replaceWith(block);
      block.append(toolbar, pre);
      // 大段代码保留完整原文和复制能力，限制高亮开销；流式阶段只高亮较短代码。
      if (window.hljs && code.textContent.length <= (final ? 60000 : 12000)) {
        if (!languageName || window.hljs.getLanguage(languageName.slice(9))) {
          try { window.hljs.highlightElement(code); } catch { /* 未知语法退回原始代码。 */ }
        }
      }
    });
  }

  /** 普通 HTTP 的局域网页面通常没有 Clipboard API，使用用户点击触发的复制后备。 */
  async function copyText(text) {
    if (navigator.clipboard && window.isSecureContext) {
      try { await navigator.clipboard.writeText(text); return; } catch { /* 使用下方后备方式。 */ }
    }
    const previousFocus = document.activeElement;
    const selection = window.getSelection();
    const ranges = selection ? Array.from({ length: selection.rangeCount }, (_, index) => selection.getRangeAt(index).cloneRange()) : [];
    const input = document.createElement("textarea");
    input.value = text;
    input.setAttribute("readonly", "");
    input.style.cssText = "position:fixed;left:-9999px;top:0";
    document.body.append(input);
    input.select();
    let copied = false;
    try { copied = document.execCommand("copy"); } finally {
      input.remove();
      if (previousFocus && previousFocus.focus) previousFocus.focus({ preventScroll: true });
      if (selection) {
        selection.removeAllRanges();
        ranges.forEach(range => selection.addRange(range));
      }
    }
    if (!copied) throw new Error("复制失败，请手动选择代码后复制。");
  }

  // 委托处理复制，流式重绘时不重复注册监听器，也不把代码内容拼入 HTML 属性。
  function attachCopyHandler(root, notify) {
    root.addEventListener("click", async event => {
      const button = event.target.closest("button.copy-code");
      if (!button || !root.contains(button)) return;
      const code = button.closest(".code-block").querySelector("code");
      try {
        await copyText(code.textContent);
        button.textContent = "已复制";
        setTimeout(() => { button.textContent = "复制代码"; }, 1500);
      } catch (error) { notify(error.message, true); }
    });
  }
  return Object.freeze({ render, attachCopyHandler });
})();
