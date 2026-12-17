#include <exception>

#include <bite_scaffold/etcd.h>
#include <bite_scaffold/fdfs.h>
#include <brpc/server.h>

#include "errorHandler.h"
#include "aiServer.h"
#include "aiServiceImpl.h"

namespace aiService {

AIServiceServer::AIServiceServer() = default;

AIServiceServer::~AIServiceServer() noexcept {
    try {
        //1.先停止接收请求并等待全部业务退出，ChatSDK 在此期间保持有效
        if (_server) {
            _server->Stop(0);
            _server->Join();
        }
        if (_serviceWatcher) {
            _serviceWatcher->stop();
        }

        //2.回收接口及其业务，再释放发现和注册对象；构建失败也使用相同路径
        _serviceImpl.reset();
        _server.reset();
        _serviceWatcher.reset();
        _serviceProvider.reset();
    } catch (...) {
        // 无法确认线程结束时不能继续释放仍可能被回调访问的对象。
        std::terminate();
    }
}

void AIServiceServer::start() {
    if (!isRunning()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::AI_SERVER_NOT_RUNNING);
    }
}

bool AIServiceServer::isRunning() const {
    return _server && _server->status() == brpc::Server::RUNNING;
}

int AIServiceServer::getPort() const {
    return _server ? _server->listen_address().port : 0;
}

}  // namespace aiService
