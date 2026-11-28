"use strict";

// HTTP 页面优先使用同源后端；独立部署时可显式填写 apiBaseUrl（需后端允许该来源）。
window.Chat2ExcelConfig = Object.freeze({
  apiBaseUrl: "",
  serverUrl: "http://192.168.150.129:9000",
  maxMessageChars: 2000,
  maxResponseChars: 2000000,
  streamIdleTimeoutMs: 90000
});
