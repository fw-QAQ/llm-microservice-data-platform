#pragma once

#include <memory>
#include <string>
#include <vector>

#include <bite_scaffold/fdfs.h>

#include "dbDriver/databaseSchema.h"

namespace databaseService {
class DBServer;

// 本机监听端口由 setPort() 设置。注册中心公布的地址供其他服务连接，部署时要填写对方能访问的地址。
struct RegisterCenterConfig {
    std::string _etcdAddr = "http://dev-etcd:2379";  // 注册使用的 Etcd 地址。
    std::string _serviceName = "DataBaseService";  // 保留现有网关使用的服务名。
    std::string _serviceAddr;  // 向其他服务公布的 host:port。
};

// 收集配置并按依赖顺序启动服务。成功后保留同一个运行实例，后续配置调用会被拒绝。
class DBServerBuilder {
public:
    /** @brief 设置 Excel 默认连接配置，校验和连接交由 DatabaseFactory 及驱动完成。 */
    DBServerBuilder& setMysqlConfig(const MySQLConfig& config);
    /** @brief 设置 FastDFS 客户端参数，数据库服务连接 SQLite 时用它直接下载文件。 */
    DBServerBuilder& setFastDFSConfig(const bitefdfs::fdfs_settings& config);
    /** @brief 设置 RPC 端口，默认 9005，0 允许测试使用系统分配端口。 */
    DBServerBuilder& setPort(int port);
    /** @brief 设置注册名称和公布地址。 */
    DBServerBuilder& setRegisterCenterConfig(const RegisterCenterConfig& config);
    /** @brief 设置服务发现的 Etcd 地址。 */
    DBServerBuilder& setEtcdAddr(const std::string& address);
    /** @brief 指定要接收哪些服务的节点变化通知，默认关注用户服务和文件服务。 */
    DBServerBuilder& setWatchServices(const std::vector<std::string>& services);
    /** @brief 指定业务调用时查找的服务名，名称要和监控列表一致，否则找不到对应节点。 */
    DBServerBuilder& setDependencyServices(const std::string& fileService, const std::string& userService);
    /** @brief 设置 SQLite 下载根目录和依赖 RPC 超时（毫秒），业务对象负责检查限制。 */
    DBServerBuilder& setBusinessConfig(const std::string& sqliteDirectory, int rpcTimeoutMs);
    /**
     * @brief 初始化 SDK 和默认连接，启动 RPC 与扫描，完成发现和注册后返回运行实例。
     * @return 重复构建返回同一实例；成功后 setter 抛 DB_INVALID_ARGUMENT。
     * @throws chat2Data::Chat2DataException 构建失败回收已完成阶段，传播对应组件或数据库异常。
     */
    std::shared_ptr<DBServer> build();

private:
    MySQLConfig _mysql;  // Excel 原始数据及副本存放的默认 MySQL。
    bitefdfs::fdfs_settings _fastDfs;  // FastDFS 进程级配置。
    int _port = 9005;  // RPC 监听端口。
    RegisterCenterConfig _registry;  // 注册配置。
    std::string _etcdAddr = "http://dev-etcd:2379";  // 服务发现地址。
    std::vector<std::string> _services = {"userService", "FileService"};  // 发现列表。
    std::string _fileService = "FileService";  // 文件 RPC 使用的服务名。
    std::string _userService = "userService";  // 用户 RPC 使用的服务名。
    std::string _sqliteDirectory;  // 下载根目录，空字符串使用 svc_dbService/build/sqlite。
    int _rpcTimeoutMs = 30000;  // RPC 超时毫秒。
    std::shared_ptr<DBServer> _builtServer;  // 只缓存构建成功的服务器。
};

}  // namespace databaseService
