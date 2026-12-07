#pragma once

#include <memory>
#include <string>
#include <vector>

namespace bitesvc { class SvcProvider; }
namespace brpc { class Server; }

namespace excelParserService {

class ExcelParserServiceImpl;

struct RegisterCenterConfig {
    std::string _etcdAddr;  // 管理者提供的 Etcd 地址，原样交给脚手架。
    std::string _serviceName;  // 注册名称，默认 ExcelParserService，调用方使用同名服务发现。
    std::string _serviceAddr;  // 对调用方公布的 host:port，可与监听端口存在映射。
};

struct FastDFSConfig {
    std::vector<std::string> _trackers = {"dev-tracker:22122"};  // 当前进程使用的 Tracker 地址列表。
    int _connectTimeout = 30;  // 连接超时，单位秒，原样交给脚手架。
    int _networkTimeout = 30;  // 网络收发超时，单位秒，原样交给脚手架。
};

class ExcelParserServer {
public:
    /** @brief 创建未监听的空服务器，由构建器填充，不注册任何服务。 */
    ExcelParserServer();
    /** @brief 停止并等待全部 RPC，回收接口与业务、注册续租，再释放本进程 FastDFS 资源。 */
    ~ExcelParserServer() noexcept;
    ExcelParserServer(const ExcelParserServer&) = delete;
    ExcelParserServer& operator=(const ExcelParserServer&) = delete;

    /** @brief 确认 build 已启动监听，非阻塞返回；未运行时抛出 EXCEL_SERVER_NOT_RUNNING。 */
    void start();
    /** @brief 返回是否正在监听，由主线程等待退出时查询；生命周期管理不与该查询并发。 */
    bool isRunning() const;
    /** @brief 返回实际监听端口，端口 0 的集成测试可据此创建真实 RPC 信道。 */
    int getPort() const;

private:
    friend class ExcelParserServerBuilder;
    std::shared_ptr<bitesvc::SvcProvider> _serviceProvider;  // 持有注册租约，在 RPC 和业务释放后停止续租。
    std::shared_ptr<ExcelParserServiceImpl> _serviceImpl;  // 别名引用，共享服务器控制块，不单独删除接口。
    std::shared_ptr<brpc::Server> _server;  // 工厂创建的服务器，brpc 拥有接口及其持有的业务对象。
    bool _fastDfsInitialized = false;  // 本实例是否完成全局客户端初始化，析构时配对释放。
};

class ExcelParserServerBuilder {
public:
    /** @brief 保存监听端口，合法范围 0~65535 由 build 检查；生产默认 9003。 */
    ExcelParserServerBuilder& setPort(int port);
    /** @brief 保存注册配置，原样交给脚手架，不重复检查其字段；注册中心须预先就绪。 */
    ExcelParserServerBuilder& setRegisterCenterConfig(const RegisterCenterConfig& config);
    /** @brief 保存 FastDFS 配置，build 时原样交给脚手架初始化，不在 main 中初始化客户端。 */
    ExcelParserServerBuilder& setFastDFSConfig(const FastDFSConfig& config);
    /** @brief 保存本机临时根目录，空时使用系统目录；业务为每次下载生成独立 UUID 文件名。 */
    ExcelParserServerBuilder& setTempDirectory(const std::string& directory);
    /**
     * @brief 初始化 FastDFS、创建业务及接口，通过脚手架工厂启动 RPC，再注册服务。
     * @return 同一构建器重复 build 返回同一实例；构建失败可重新设置配置后重试。
     * @throws chat2Data::Chat2DataException 配置、绑定、启动或注册失败；创建中的资源由局部服务器回收。
     * @note 先初始化 bitelog；每个进程只构建一个 Excel 服务器，独占脚手架全局 FastDFS 客户端。
     *       构建及配置由主线程顺序调用，成功后不再接受配置修改。
     */
    std::shared_ptr<ExcelParserServer> build();

private:
    int _port = 9003;  // 监听端口，0 仅用于系统分配空闲端口。
    RegisterCenterConfig _registerConfig;  // Etcd 地址、注册服务名和公布地址。
    FastDFSConfig _fastDfsConfig;  // Tracker 列表以及连接、收发超时，build 时初始化客户端。
    std::string _tempDirectory;  // 本机下载临时文件的根目录，不需要共享挂载。
    std::shared_ptr<ExcelParserServer> _builtServer;  // 保存成功实例，防止重复监听或注册。
};

}  // namespace excelParserService
