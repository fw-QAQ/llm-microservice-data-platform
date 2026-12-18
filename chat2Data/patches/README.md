# 脚手架 RPC 工厂调整

`rpcServerFactory.patch` 对应外部目录 `/home/dev/workspace/cpp-microservice-scaffold` 的
`source/rpc.h`、`source/rpc.cc`。该目录当前没有 Git 仓库，因此在业务仓库保留补丁以便复现。
本机源码已应用这些修改，并使用现有 Release 构建和安装目录重新构建安装。

接口仍为 `RpcServerFactory::create(int port, google::protobuf::Service* svc)`，没有增加重载。
它负责接收接口所有权、创建 brpc 服务器、绑定接口、设置通用选项并开始监听；服务注册和业务依赖仍由各服务构建器负责。

调用方须使用 `new` 创建接口，调用工厂后不再 `delete`：

- 绑定成功前，工厂的局部 `unique_ptr` 保护接口，绑定失败或创建服务器抛异常时自动释放。
- 绑定成功后，brpc 按 `SERVER_OWNS_SERVICE` 接管接口，局部指针解除所有权。
- 监听失败时局部服务器回收接口；成功时接口与服务器共同存活。
- 构建器保存的接口成员使用别名 `shared_ptr`，与服务器共享控制块，不单独删除接口。
- 关闭服务时先调用 `Stop/Join`，等待在途 RPC 结束，再释放服务器。

工厂从服务器已有选项复制配置，复用其消息工厂，保持无限空闲超时、禁用内置调试服务，并沿用进程共享线程配置。
通知服务先启动邮件工作线程，再调用工厂，保证监听开始时即可接收邮件任务。

在尚未应用该补丁、且版本一致的脚手架源码目录复现时执行：

```bash
patch -p1 --dry-run < /path/to/chat2Data/patches/rpcServerFactory.patch
patch -p1 < /path/to/chat2Data/patches/rpcServerFactory.patch
cmake --build build-release --parallel 2
cmake --install build-release
```

本机安装路径为 `/home/dev/workspace/cpp-microservice-scaffold/install-release`。
业务服务静态链接脚手架，安装更新后还须重新构建相应正式服务和测试目标。
补丁不修改 brpc 本体。当前 LSan 在正常启动并关停的工厂测试中仍报告 `StartInternal` 的
88 字节线程局部数据池分配；此前端口冲突测试也报告过同处的 176 字节分配。
接口析构计数验证正常，空接口及绑定失败两个用例的内存检查通过；不能据此声明服务器完整 LSan 检查通过。

`test/other/rpcFactory` 验证空接口、绑定失败、监听失败，以及共享服务器控制块时接口只释放一次。

## FastDFS 初始化、连接池回收和重复删除

`fdfsLifecycle.patch` 修改相同外部源码目录的 `source/fdfs.cc`，保留现有专用 API：

- 初始化缺少 Tracker 或 SDK 初始化失败时抛标准异常，调用服务可以转换为项目错误并回收组件。
- 等待全部文件请求结束后，销毁时调用 SDK 的 `fdfs_connection_pool_destroy()` 释放连接池，
  再调用 `fdfs_client_destroy()` 释放客户端配置。后一个接口本身不回收连接池；反复初始化会累积泄漏。
- 删除返回 `ENOENT` 时视为删除完成；连接、权限和其他后端故障仍返回 false。
  这样 FastDFS 已删而数据库提交失败后，重试可以继续删除固定表记录。

在匹配原版本的源码上应用此补丁后，按上面的 Release 构建、安装命令更新包，再重新链接服务。
外部目录没有 Git，本次修改通过补丁纳入业务仓库；文件服务测试覆盖初始化错误及重复删除。
