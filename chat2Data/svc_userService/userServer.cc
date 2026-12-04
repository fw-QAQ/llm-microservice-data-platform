#include <exception>
#include <utility>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/log.h>
#include <brpc/server.h>

#include "userServer.h"
#include "userServiceImpl.h"

namespace userService {

UserServer::UserServer(std::shared_ptr<UserServiceImpl> serviceImpl, std::shared_ptr<brpc::Server> server,
                       std::shared_ptr<bitesvc::SvcWatcher> watcher)
    : _serviceImpl(std::move(serviceImpl)), _server(std::move(server)), _serviceWatcher(std::move(watcher)) {
}

UserServer::~UserServer() noexcept {
    try {
        //1.先停止 RPC 并等待在途业务结束，接口对象和信道管理器在此期间继续存活
        _server->Stop(0);
        _server->Join();

        //2.结束监控后再按成员析构顺序释放 RPC 和接口，构建失败时也走同一回收顺序
        _serviceWatcher->stop();
    } catch (...) {
        // 同步失败时无法安全释放仍可能被请求或监控使用的组件。
        std::terminate();
    }
}

void UserServer::start() {
    //1.由 brpc 等待 Ctrl+C/SIGTERM，收到退出请求后停止监听并等待在途 RPC 完成
    _server->RunUntilAskedToQuit();
    INF("{}", "用户 RPC 已结束，退出服务主程序");
}

}  // namespace userService
