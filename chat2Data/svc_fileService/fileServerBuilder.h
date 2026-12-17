#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/odb.h>
#include <bite_scaffold/redis.h>

namespace fileService {

class FileServer;

struct RegisterCenterConfig {
    std::string _etcdAddr;  // 注册使用的 Etcd 地址，由脚手架处理配置。
    std::string _serviceName = "FileService";  // 注册服务名称。
    std::string _serviceAddr;  // 向其他服务公布的 host:port，可不同于监听地址。
};

class FileServerBuilder {
public:
    /** @brief 设置文件服务使用的 MySQL 连接信息，构建时交由 DBFactory 创建并检查连接。 */
    FileServerBuilder& setMysqlConfig(const biteodb::mysql_settings& config);
    /** @brief 设置文件服务使用的 Redis 连接信息，构建时交由 RedisFactory 创建并检查连接。 */
    FileServerBuilder& setRedisConfig(const biteredis::redis_settings& config);
    /**
     * @brief 设置文件原始内容的 FastDFS 存储连接信息，供文件上传、下载和删除使用。
     * @note build 在监听前初始化 SDK，每个进程只构建一个文件服务器。
     */
    FileServerBuilder& setFastDFSConfig(const bitefdfs::fdfs_settings& config);
    /** @brief 设置文件 RPC 服务接收请求的端口，默认 9004；测试可传 0 让系统分配端口。 */
    FileServerBuilder& setPort(int port);
    /** @brief 设置文件服务在注册中心公布的名称和地址，供其他服务发现并调用文件 RPC。 */
    FileServerBuilder& setRegisterCenterConfig(const RegisterCenterConfig& config);
    /** @brief 设置服务发现使用的 Etcd 地址，供文件服务查找用户服务和 Excel 解析服务。 */
    FileServerBuilder& setEtcdAddr(const std::string& etcdAddr);
    /** @brief 设置需要发现的服务名称列表，供文件业务取得这些服务的可用通信信道。 */
    FileServerBuilder& setWatchServices(const std::vector<std::string>& serviceNames);
    /** @brief 设置身份验证和 Excel 解析所调用的服务名，默认 userService/ExcelParserService。 */
    FileServerBuilder& setDependencyServices(const std::string& userService, const std::string& excelService);
    /** @brief 设置动态表和 SQLite 清理所调用的数据库服务名，须包含在发现列表。 */
    FileServerBuilder& setDatabaseServiceName(const std::string& serviceName);
    /** @brief 设置上传文件的大小上限（字节）和服务调用超时（毫秒），由 FileBusiness 检查参数。 */
    FileServerBuilder& setBusinessLimits(std::size_t maxFileBytes, int rpcTimeoutMs);
    /**
     * @brief 按配置构建并启动文件服务器，使其能够接收文件操作请求并被其他服务发现。
     * @return 已完成端口监听、服务发现和服务注册Server。
     * @note 创建共享连接、数据层、业务对象和 RPC 接口；实际调用的依赖服务须包含在监控列表中。
     *       重复 build 返回同一实例；成功后不得修改配置。构建仅由主线程顺序调用。
     *       构建失败由局部服务器回收资源；须先初始化项目日志，不自动创建或修改数据库表。
     * @throws chat2Data::Chat2DataException 组件启动、注册等故障；连接工厂参数异常原样传播。
     */
    std::shared_ptr<FileServer> build();

private:
    biteodb::mysql_settings _mysqlConfig;  // 数据库配置，创建一个共享 ODB 句柄。
    biteredis::redis_settings _redisConfig;  // 缓存配置，创建一个共享 Redis++ 句柄。
    bitefdfs::fdfs_settings _fdfsConfig;  // 进程级 SDK 的 Tracker、超时和连接池配置。
    int _port = 9004;  // RPC 监听端口。
    RegisterCenterConfig _registerConfig;  // 注册和公布地址。
    std::string _etcdAddr;  // 服务发现地址。
    std::vector<std::string> _watchServices = {"userService", "ExcelParserService",
                                               "DataBaseService", "AiService"};  // 监控服务集合。
    std::string _userServiceName = "userService";  // 内部接口的身份查询服务。
    std::string _excelServiceName = "ExcelParserService";  // 工作簿解析服务。
    std::string _dbServiceName = "DataBaseService";  // 动态表与连接清理服务。
    std::size_t _maxFileBytes = 10 * 1024 * 1024;  // 与前端默认一致的 10 MiB 上限。
    int _rpcTimeoutMs = 30000;  // 依赖调用超时，毫秒。
    std::shared_ptr<FileServer> _builtServer;  // 成功实例，避免重复监听和初始化 SDK。
};

}  // namespace fileService
