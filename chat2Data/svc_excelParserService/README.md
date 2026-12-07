# Excel 解析子服务

内部文件子服务通过 `ExcelParserService.GetWorksheets` 和 `ExcelParserService.ParseExcel`
解析 `.xlsx` 工作簿。协议为 `proto/excelParseService.proto`，两个请求都传入
`fdfs_file_id`（FastDFS 存储 ID）和 `file_content`（`bytes` 原始文件内容），
列与单元格消息仍为 `ProtoColumnInfo`、`ProtoCellData`。
文件子服务负责上传、下载、权限校验以及保证 ID 与内容一致；Excel 服务仅把收到的内容落到本机临时文件，
解析后清理，不初始化 FastDFS、不查询远端文件，也不要求与文件子服务共享磁盘。

原 `file_path = 2` 直接改名为 `fdfs_file_id = 2`；`file_content` 为新增字段，
在 GetWorksheetsRequest 中编号为 3，在 ParseExcelRequest 中编号为 4。
调用方须重新生成 Proto 并改传 ID 和内容。只传 ID 时返回参数错误。

## 类与调用顺序

`main.cc` → `ExcelParserServerBuilder` → `ExcelParserServer` → `ExcelParserServiceImpl`
→ `ExcelParserBusiness` → `ExcelParser` → OpenXLSX。

- `ExcelParserBusiness` 在构造函数中创建自己的解析器，构建器不再创建或注入解析器。
  内部使用 `unique_ptr` 独占解析器，随业务对象一起释放。
  `ExcelParser` 每次调用独占文档，多工作表解析只打开一次文件，不保存共享工作簿。
- `ExcelParserBusiness::saveFile()` 统一检查非空 ID、非空内容，按二进制写入临时文件，保留文件中的 NUL。
  `TemporaryExcelFile` 为每次调用创建独立 UUID 目录，同一 ID 的并发解析互不覆盖；
  成功时显式清理，写入或解析异常时由析构清理。只删除本次请求目录，保留临时根目录。
  目录创建、写入或显式清理失败返回错误码 `408`，异常清理失败会记录日志。
- `parseCell()` 统一处理表头和数据单元格，列类型推断复用已经读取的数据，不重复访问单元格。
- `openDocument()` 复用 OpenXLSX 已使用的 miniz 先检查 ZIP 目录和条目头，规避当前 Zippy 后端
  在损坏 ZIP 打开失败时遗留输入缓冲的问题；文件在调用期间须保持不变。
- `ExcelParserBusiness::parseExcel()` 逐字段组织协议对象，将字符串移入 Proto。
- RPC 接口回显 `request_id`，成功返回零错误码和空错误描述，失败不返回部分工作表。
- 构建器用 `new` 创建 RPC 接口并立即交给 `biterpc::RpcServerFactory::create()`；工厂统一绑定和监听。
  接口由 brpc 拥有，成员中的接口指针与服务器共享控制块，不单独删除接口。
  退出时先等待在途 RPC，再由 brpc 删除接口、释放业务，最后释放注册续租。
- 脚手架原 `create(int, Service*)` 接口保持不变；绑定前用临时智能指针保护接口，绑定成功后交给 brpc。
  绑定及监听失败都由工厂回收接口，调用方收到空服务器后不能再 delete 接口。
  本次脚手架调整的补丁保存在 `chat2Data/patches/rpcServerFactory.patch`，部署说明见同目录 README。

## 数据规则

- 第一行是表头，数据行数不包含表头；空表行列数均为零，只有表头时保留列信息。
- 空列名使用从 1 开始的 `column_列号`；保留英文字母、数字、下划线及中文，其他字符替换为 `_`。
  数字开头增加 `col_`，清理后的重名追加 `_2`、`_3` 等后缀。
- 列类型仅采样前 100 个数据行，空值、纯空白、`N/A`、`#N/A` 不计数，也不向后补采样。
  原生整数、浮点数、布尔值直接分类；字符串按布尔词、完整数值、有效日期、文本识别。
  字符串 `0/1` 按布尔值统计，原生数值 `0/1` 仍按整数统计。
- 计数最多的类型胜出；并列顺序为 `TEXT`、`DOUBLE`、`BIGINT`、`DATE`、`BOOLEAN`，无有效值默认 `TEXT`。
- 日期支持年在前或月在前的 `-`、`/`、`.` 格式及可选时分秒，校验实际日历和时间范围。
- 返回单元格类型是 `Empty/Integer/Float/Boolean/String`，与列推断类型相互独立。
  文本原样返回，整数使用 int64，浮点数保留 double 往返精度，原生布尔值输出 `0/1`。
- 保留矩形数据范围内的空行、空列；公式读取文件内缓存，不计算公式；原生数值日期保留 Excel 序列值。
- 空工作表列表表示解析全部 worksheet；非空列表按请求顺序返回，任一工作表不存在则整次请求失败。

## 构建与运行

在真实仓库的 `chat2Data` 目录执行：

```bash
cmake -S . -B build/excelRelease -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/excelRelease --target excel_parser_service --parallel 2
./build/excelRelease/svc_excelParserService/excelParserService
```

正式程序由本目录的 `main.cc` 构建，默认监听 `9003`，注册名称为 `ExcelParserService`，
公布地址为 `172.18.0.2:9003`，注册中心为 `http://dev-etcd:2379`。
注册中心须提前可用；脚手架当前的服务注册接口会等待 Etcd 连接。
可通过 `--excel_port`、`--excel_service`、`--excel_addr`、`--registry_addr` 覆盖配置，
日志参数沿用 `--log_async`、`--log_level`、`--log_format`、`--log_path`。
`--excel_temp_dir` 可设置本机临时根目录；默认使用系统临时目录下的 `chat2DataExcelParser`，
文件位于 `<根目录>/<请求UUID>/workbook.xlsx`，目录在收到请求时创建。无需 FastDFS tracker 配置。
SIGINT/SIGTERM 由主线程处理，等待在途解析后退出。

ZIP 检查直接链接 OpenXLSX 已有的 miniz 目标。CMake 优先查找安装的 miniz 头文件，当前环境
回退到工作区 `libSource/miniz` 和 OpenXLSX 构建生成的导出头；其他环境可通过
`MINIZ_INCLUDE_DIRECTORY`、`MINIZ_EXPORT_INCLUDE_DIRECTORY` 指定与依赖库匹配的头文件目录。

## 测试

```bash
cmake --build build/excelRelease --target \
    chat2_data_excel_excelParser_test chat2_data_excel_excelParserBusiness_test \
    chat2_data_excel_rpcImpl_test chat2_data_excel_rpcServer_test chat2_data_error_handler_test --parallel 2
ctest --test-dir build/excelRelease -R 'chat2_data_(excel_.*|error_handler)_test' --output-on-failure
```

测试运行时生成独立临时工作簿；真实 RPC 测试需要 Etcd，可设置 `ETCD_TEST_ENDPOINT`。
覆盖内容独立传输、调用方原文件已删除、同一 ID 并发、无效内容和参数、临时根目录不可用及成功/异常清理。
测试使用关联 ID 和内存中的工作簿，不连接 FastDFS，也不运行文件子服务或数据库测试。
测试二进制输出到 `test/svc_excelParserService` 各功能目录，编译中间文件留在构建目录。
当前安装的 brpc 在正常关停或端口冲突的服务器测试中仍有线程局部数据池的 LSan 报告，
详见 `patches/README.md`。解析、业务和 RPC 接口可单独运行内存检查，
Release 集成测试验证实际监听及接口回收，不代表完整服务器 LSan 检查通过。
