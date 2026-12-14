#include <exception>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/fdfs.h>
#include <bite_scaffold/log.h>
#include <brpc/server.h>

#include "dbBusiness.h"
#include "dbServer.h"
#include "dbServiceImpl.h"
#include "errorHandler.h"

namespace databaseService {

DBServer::DBServer() = default;

DBServer::~DBServer() {
    stop();
}

void DBServer::start() {
    // build() 已启动监听。这里检查服务是否仍在运行，避免重复绑定同一端口。
    if (!isRunning()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_SERVER_NOT_RUNNING);
    }
}

void DBServer::stop() {
    // 让主动停服和析构中的 stop() 依次执行，避免两个线程重复释放同一批资源。
    std::lock_guard<std::mutex> lock(_mutex);
    //1.先停止接收新请求，再通过 Join() 等已有请求返回。下载中的请求还需要 FastDFS 和数据库驱动
    if (_server) {
        _server->Stop(0);
        _server->Join();
    }
    // 此时没有 RPC 再使用连接，业务层可以停止扫描并清理副表和下载文件。
    if (_business) {
        try {
            _business->shutdown();
        } catch (const std::exception& error) {
            ERR("数据库服务停止时部分资源未清理: reason={}", error.what());
        }
    }
    //2.停止接收节点变化通知，再释放 RPC 接口和服务对象。最后一个持有者释放后才会销毁共享对象
    if (_watcher) {
        _watcher->stop();
    }
    _serviceImpl.reset();
    _server.reset();
    _business.reset();
    _watcher.reset();
    _provider.reset();
    // 只有本实例成功初始化过 FastDFS 才负责释放它。清除标志后，再次停服会跳过这一步。
    if (_fastDfsInitialized) {
        bitefdfs::FDFSClient::destroy();
        _fastDfsInitialized = false;
    }
}

bool DBServer::isRunning() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _server && _server->status() == brpc::Server::RUNNING;
}

int DBServer::getPort() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _server ? _server->listen_address().port : 0;
}

}  // namespace databaseService
