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

## 数据可视化排查记录

### 单行多列结果只显示首格

查询课程、学期和修读人数时，页面只显示课程名。检查历史回复的 `<CHART_DATA>`，
发现 `chartType` 为 `NumberDisplay`，但 `data.columns` 有三列，`data.rows[0]` 也有三个值。
在 [chart.js](www/js/chart.js) 的 `renderNumberDisplay()` 中可以看到卡片只读取 `rows[0][0]`。
现在 `renderChart()` 仅对一行一列的结果使用数值卡片，其他形状的 `NumberDisplay` 交给表格显示。
复测时分别检查单值、单行三列和多行一列，确认表头及所有单元格都能显示。

### 饼图显示成表格或文字重叠

1. 在浏览器里查看 `<CHART_DATA>`，对照 `chartType`、`data.tables.length` 和顶层的
   `data.columns`、`data.rows`。单个查询结果可能同时出现在两处。原先只要表列表非空就提前返回，
   导致 `PieChart` 走了多表预览。保留多表、仅有表列表和明确指定表格的分支，其他单表结果按类型渲染。
2. 确认进入 `renderPieChart()` 后，在开发者工具中比较画布和结果面板的宽度。
   原画布最小宽度为 600 像素，图例和扇区外标签重复显示长课程名，左侧文字会互相遮挡。
   现在饼图和环形图随容器宽度调整，图例列出名称，外侧只标百分比。画布宽度小于 520 像素时，
   图例移到底部并支持翻页。百分比的分母是图中显示项的合计，查询只返回前十项时不代表全部记录。
3. 用十个长名称的分类回放，拖动分栏由宽变窄再恢复，检查标题、图例、百分比和扇区均未被遮挡。
   历史消息和实时回复共用 `renderChart()`，无需重新调用模型。

## 邮件状态、等待动画和模型图标

- 旧版流式显示在遇到 `<EMAIL_START>` 时直接提示成功，历史记录则把回执当普通文本。
  排查时核对完整的 `<EMAIL_START>…<EMAIL_END>` 内容，并分别检查刚收到的消息和重新打开会话后的消息。
  现在由 `chat.js` 的 `renderEmailStatus()` 统一处理，成功显示绿色，失败显示红色及原因。
  成功表示通知服务受理了任务，实际投递情况仍需查看通知服务日志。
- 普通对话、Excel 和数据库对话共用 `showReplyPending()`。等待时三个点间隔 150 毫秒依次跳动，
  收到第一段文本就移除。空响应或请求异常时由发送函数在退出前清理。气泡不写入会话历史。
  系统开启减少动态效果时显示静态三点。
- 两个模型选择框按当前选中项显示图标。DeepSeek、GPT、云端 Qwen、本地 Qwen 分别使用 DeepSeek、
  OpenAI、Qwen、Ollama 标志。支持自定义原生选择框的浏览器会在展开菜单时显示各选项图标，
  其余浏览器保留原生菜单。可切换模型并重载模型列表，检查图标是否与当前模型一致。
- 图标来自 [Lobe Icons](https://github.com/lobehub/lobe-icons) 的
  [@lobehub/icons-static-svg 1.107.0](https://www.npmjs.com/package/@lobehub/icons-static-svg/v/1.107.0)，
  SVG 与 [MIT 许可](www/images/models/LICENSE.txt) 存放在网关静态资源目录下，运行时由网关直接提供。
