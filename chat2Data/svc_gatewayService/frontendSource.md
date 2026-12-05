# 前端资源来源

来源：[Gitee 网关 build 目录](https://gitee.com/zhibite-edu/chat2data-tech/tree/624ee4623affeb5dc8c375afd1382f05e6628822/chat2Data/svc_gatewayService/build)。

- 分支：master；下载提交：`624ee4623affeb5dc8c375afd1382f05e6628822`。
- 页面源码目录：`/home/dev/workspace/llm-microservice-data-platform/chat2Data/svc_gatewayService/www`，共 17 个文件，原始导入内容与该提交的 Git blob 逐项核对一致；当前页面另有下述本地适配。
- 网关运行目录：`/home/dev/workspace/llm-microservice-data-platform/chat2Data/svc_gatewayService/build`，其中 www 链接到页面源码目录，web.zip 为上游原始压缩包。
- 对应工作区：`/home/dev/workspace/chat2DataProj/chat2data-tech/chat2Data/svc_gatewayService/build`，沿用工作区已有的构建目录链接。
- 旧构建目录的 www 链接到同一份页面，兼容已有可执行文件的静态目录定位规则。
- 上游许可证原文保存在同目录 frontendLicense.txt，原页面和 JavaScript 版权声明完整保留。

当前页面配置中的 `API_BASE_URL` 使用 `window.location.origin`，API 跟随页面的协议、主机和端口。
通过 `http://localhost:9000/register.html` 或虚拟机地址打开页面均访问同源网关，不需要跨域预检。
此前本地固定为 `http://192.168.88.128:9000`，从 localhost 打开页面时会跨域；网关未提供该跨域预检接口。
上游原值为 `http://192.168.150.129:9000`，原始配置备份保存在下载验证目录的 upstreamConfig.js。
原始 web.zip 保留上游内容，其地址和校验逻辑与当前适配后的源码不同。

注册页增加昵称最多 32 个 Unicode 码点及控制字符检查；昵称和邮箱唯一性仍调用用户服务。
占用提示使用当前用户业务码 `108`（昵称）和 `109`（邮箱），后端故障展示其错误描述。
修改输入立即使旧校验结果失效，过时的异步响应不能覆盖新输入，提交时只接受当前值的校验结果。
邮箱保留原有格式检查并增加 255 个 UTF-8 字节上限；密码保留至少 8 位、至少两类字符的界面规则，
增加 bcrypt 的 72 个 UTF-8 字节上限和 NUL 检查；确认密码在提交时与当前密码直接比较。
前端邮箱格式和密码强度规则比当前后端更严格，后端仍负责实际参数约束和数据库唯一约束。
用户信息请求改为 `POST /api/user/info?requestId=...&sessionId=...&userId=...`，与 API.md 和网关路由一致。
认证 API 请求日志不记录密码、验证码正文或请求中的会话凭据。
首页引用 Font Awesome 和 ECharts 外部 CDN，仓库内也保留了原有 echarts.min.js，引用均未改写。

下载完整性验证结果：`/home/dev/workspace/llm-microservice-data-platform/chat2Data/build/frontendImport_20261205_p52aw3hk/verification.json`。
原始导入保留页面、压缩包、来源说明和许可证；后续适配仅修改静态页面，不修改网关及用户服务的业务实现。
