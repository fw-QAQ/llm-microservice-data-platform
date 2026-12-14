#include <utility>

#include <bite_scaffold/log.h>

#include "dbConnMgr.h"
#include "errorHandler.h"
#include "utils.h"

namespace databaseService
{

    std::string DBConnMgr::createConnection(const std::string &userId, DBType type,
                                            std::unique_ptr<IDatabase> database, bool defaultConnection, const std::string &fileId,
                                            const std::string &localPath)
    {
        //1.业务层已打开数据库。只有连接成功的驱动才能登记，否则其他请求拿到 ID 也无法执行 SQL
        if (!database || !database->isConnected())
        {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_NOT_CONNECTED);
        }
        std::shared_ptr<ConnInfo> connection = std::make_shared<ConnInfo>();
        // 将驱动交给连接记录独占管理，后续请求通过共享这条记录使用同一条物理连接。
        connection->_database = std::move(database);
        connection->_type = type;
        connection->_userId = userId;
        connection->_fileId = fileId;
        connection->_localPath = localPath;
        // 创建时间用于查看连接何时建立。空闲时长使用单调时钟计算，避免系统校时影响过期判断。
        connection->_createTime = std::chrono::system_clock::now();
        connection->_lastActiveTime = std::chrono::steady_clock::now();

        //2.在同一把锁内检查 ID 并插入，防止两个请求同时选中尚未登记的 ID
        std::lock_guard<std::mutex> lock(_mutex);
        connection->_connectionId = defaultConnection ? EXCEL_DEFAULT_CONN_ID : chat2Data::Utils::uuid();
        while (_connections.count(connection->_connectionId) != 0)
        {
            // 普通 ID 重复可以重新生成。Excel 请求约定使用固定 ID，换名后其他请求就找不到它了。
            if (defaultConnection)
            {
                throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
            }
            connection->_connectionId = chat2Data::Utils::uuid();
        }
        _connections.emplace(connection->_connectionId, connection);
        INF("登记数据库连接: connectionId={}, userId={}", connection->_connectionId, userId);
        return connection->_connectionId;
    }

    std::shared_ptr<ConnInfo> DBConnMgr::getConnection(const std::string &connectionId) const
    {
        // 在锁内复制共享指针。解锁后即使有人移除了索引，调用方拿到的记录仍然有效。
        std::lock_guard<std::mutex> lock(_mutex);
        std::unordered_map<std::string, std::shared_ptr<ConnInfo>>::const_iterator found = _connections.find(connectionId);
        return found == _connections.end() ? nullptr : found->second;
    }

    void DBConnMgr::removeConnection(const std::string &connectionId)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        // 这里只让后续请求查不到该 ID。驱动和下载文件由业务层在移除前清理。
        _connections.erase(connectionId);
    }

    std::vector<std::shared_ptr<ConnInfo>> DBConnMgr::getUserConnections(const std::string &userId) const
    {
        // 只复制连接记录的共享指针，调用方遍历返回值时可以安全地从管理器逐个移除连接。
        std::vector<std::shared_ptr<ConnInfo>> connections;
        std::lock_guard<std::mutex> lock(_mutex);
        for (const std::pair<const std::string, std::shared_ptr<ConnInfo>> &item : _connections)
        {
            // 停服时传空用户 ID，连共享连接一起回收。用户退出时只选出他自己的普通连接。
            if (userId.empty() || (item.first != EXCEL_DEFAULT_CONN_ID && item.second->_userId == userId))
            {
                connections.push_back(item.second);
            }
        }
        return connections;
    }

    std::vector<std::shared_ptr<ConnInfo>> DBConnMgr::getFileConnections(
        const std::string &userId, const std::string &fileId) const
    {
        std::vector<std::shared_ptr<ConnInfo>> connections;
        std::lock_guard<std::mutex> lock(_mutex);
        // 一个 SQLite 文件可以同时打开多次。要收集所有匹配的连接，不能找到第一条就返回。
        for (const std::pair<const std::string, std::shared_ptr<ConnInfo>> &item : _connections)
        {
            if (item.second->_userId == userId && item.second->_fileId == fileId)
            {
                connections.push_back(item.second);
            }
        }
        return connections;
    }

    std::vector<std::shared_ptr<ConnInfo>> DBConnMgr::getExpiredConnections(
        std::chrono::steady_clock::time_point now) const
    {
        //1.先取出连接列表，离开 getUserConnections() 时释放集合锁，后面逐个检查不会阻塞其他请求查找连接
        const std::vector<std::shared_ptr<ConnInfo>> connections = getUserConnections();
        std::vector<std::shared_ptr<ConnInfo>> expired;
        for (const std::shared_ptr<ConnInfo> &connection : connections)
        {
            // excel_default 供所有工作表共用，即使长时间无人查询也要保留。
            if (connection->_connectionId == EXCEL_DEFAULT_CONN_ID)
            {
                continue;
            }
            //2.判断连接是否空闲之前，先尝试取得它的操作锁
            // try_to_lock 拿不到锁就立即返回。长时间运行的 SQL 也算正在使用，不能因为耗时长就关闭连接。
            std::unique_lock<std::mutex> lock(
                connection->_operationMutex, std::try_to_lock);

            if (!lock.owns_lock())
            {
                continue;
            }

            // 如果上次已断开驱动但删文件失败，_localPath 仍有值。保留这条记录，让业务层再次尝试删除。
            if (connection->_closed && connection->_localPath.empty())
            {
                continue;
            }

            //3.只返回空闲超过一小时的候选记录。离开本轮循环就会释放锁，真正关闭前还要再检查一次
            if (now - connection->_lastActiveTime > std::chrono::seconds(HOUR_1))
            {
                expired.push_back(connection);
            }
        }
        return expired;
    }

} // namespace databaseService
