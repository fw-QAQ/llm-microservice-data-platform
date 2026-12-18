#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <codecvt>
#include <locale>
#include <random>
#include <stdexcept>
#include <utility>

#include <bite_scaffold/log.h>
#include <bite_scaffold/rpc.h>
#include <bite_scaffold/util.h>
#include <brpc/controller.h>
#include <crypt.h>
#include <openssl/crypto.h>

#include "errorHandler.h"
#include "notifyService.pb.h"
#include "dbService.pb.h"
#include "sessionManager.h"
#include "userBusiness.h"
#include "userData.h"
#include "utils.h"
#include "verifyCodeData.h"

namespace userService {
namespace {

static constexpr std::size_t MAX_PASSWORD_BYTES = 72;  // bcrypt 的输入字节上限，超长时拒绝而非截断。
static constexpr unsigned long BCRYPT_COST = 12;  // bcrypt 成本指数，计算成本约随 2^cost 增长。
static constexpr std::size_t BCRYPT_HASH_BYTES = 60;  // 当前 bcrypt 存储字符串包含算法、成本、盐和结果。
static constexpr std::size_t SALT_BYTES = 16;  // 每份新密码哈希使用的随机盐字节数。
static constexpr std::size_t VERIFY_CODE_LENGTH = 6;  // 验证码正文是六位数字字符串，保留前导零。
static constexpr std::int64_t VERIFY_CODE_TTL_SECONDS = 5 * 60;  // 与验证码数据层保持一致的五分钟期限。
static constexpr int DB_RPC_TIMEOUT_MS = 30000;  // 退出时等待数据库连接清理，单位毫秒。
static constexpr int NOTIFY_RPC_TIMEOUT_MS = 2000;  // 只等待通知服务接收任务，不等待 SMTP 投递。

std::string hashPassword(const std::string& password) {
    //1.注册入口已检查原始密码，这里为本次新密码哈希生成独立随机盐
    std::array<char, SALT_BYTES> salt{};
    try {
        // thread_local 让每个工作线程复用自己的引擎，避免并发修改同一份梅森旋转状态。
        thread_local std::mt19937 engine = [] {
            // random_device 读取系统随机源；seed_seq 混合多份种子，避免以固定值或秒级时间播种。
            std::random_device source;
            std::array<std::random_device::result_type, SALT_BYTES> seed{};
            // generate 逐项填入独立种子值；seed_seq 再把这些值混合为梅森旋转引擎的初始状态。
            std::generate(seed.begin(), seed.end(), [&source] { return source(); });
            std::seed_seq sequence(seed.begin(), seed.end());
            return std::mt19937(sequence);
        }();
        std::uniform_int_distribution<unsigned int> distribution(0, 255);
        for (auto& byte : salt) {
            byte = static_cast<char>(distribution(engine));
        }
    } catch (const std::exception&) {
        // 随机源失败时报告错误，不用固定盐或时间种子继续保存密码。
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_PASSWORD_HASH_ERROR);
    }
    //2.将 16 字节原始盐编码为 bcrypt 专用 Base64，组装算法、成本及 22 字符盐的设置字符串
    // 显式传入字节长度以保留盐中的 NUL；专用编码不含 =，$2b$ 和成本 12 保持原有存储格式。
    const std::string setting = "$2b$" + std::to_string(BCRYPT_COST) + "$"
        + chat2Data::Utils::bcryptBase64Encode(std::string(salt.data(), salt.size()));
    //3.计算完整 bcrypt 哈希，业务层只把这个结果交给数据层保存
    crypt_data state{};
    // crypt_rn 使用本次独占的零初始化缓冲区，失败返回 nullptr，不共享静态工作区。
    const char* result = crypt_rn(password.c_str(), setting.c_str(), &state, sizeof(state));
    if (result == nullptr) {
        OPENSSL_cleanse(&state, sizeof(state));
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_PASSWORD_HASH_ERROR);
    }
    // 结果指向 state 内部，先复制再清理；OPENSSL_cleanse 可避免清理写入被优化掉。
    const std::string hash(result);
    OPENSSL_cleanse(&state, sizeof(state));
    return hash;
}

bool verifyPassword(const std::string& password, const std::string& hash) {
    //1.登录入口已校验原始密码，这里检查存储结果是否为当前系统生成的 bcrypt 格式
    // 限制可接受的算法与成本，避免损坏的存储值切换算法或触发不受控的高成本计算。
    if (hash.size() != BCRYPT_HASH_BYTES || hash.compare(0, 7, "$2b$12$") != 0
        || hash.find_first_not_of("./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789", 7)
            != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_PASSWORD_HASH_ERROR);
    }
    //2.使用已存哈希携带的算法、成本和盐重算结果，不重新生成盐
    crypt_data state{};
    // 已保存的哈希本身携带算法、成本和盐；crypt_rn 以此设置重算本次输入密码。
    const char* result = crypt_rn(password.c_str(), hash.c_str(), &state, sizeof(state));
    if (result == nullptr) {
        OPENSSL_cleanse(&state, sizeof(state));
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_PASSWORD_HASH_ERROR);
    }
    const std::string actual(result);
    // 先保存计算结果再清理内部缓冲，比较过程只使用上面的独立字符串。
    OPENSSL_cleanse(&state, sizeof(state));
    //3.以固定长度比较计算结果
    // CRYPTO_memcmp 返回 0 表示相同；比较耗时不依赖第几个字节不同，减少密码校验的时间信息泄露。
    return actual.size() == hash.size() && CRYPTO_memcmp(actual.data(), hash.data(), hash.size()) == 0;
}

static constexpr std::size_t MAX_NICKNAME_CHARACTERS = 32;  // 对应 MySQL nickname 的 VARCHAR(32)。
static constexpr std::size_t MAX_EMAIL_BYTES = 255;  // 当前邮箱输入的长度上限。

bool hasControlCharacter(const std::string& value) {
    // ASCII 0~31 和 127 属于控制字符；使用 unsigned char 避免把中文 UTF-8 高位字节误判为负数。
    return std::any_of(value.begin(), value.end(), [](unsigned char character) {
        return character < ' ' || character == 127;
    });
}

void validateEmail(const std::string& email) {
    //1.定位分隔符，要求 @ 恰好出现一次，且两侧均非空
    const auto at = email.find('@');
    //2.同时检查长度、普通空格和控制字符；这里只验证基本结构，不验证邮箱是否实际可投递
    if (email.empty() || email.size() > MAX_EMAIL_BYTES || hasControlCharacter(email)
        || email.find(' ') != std::string::npos || at == std::string::npos || at == 0
        || at + 1 == email.size() || email.find('@', at + 1) != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
}

}  // namespace

UserBusiness::UserBusiness(std::shared_ptr<SessionManager> sessionManager, std::shared_ptr<UserData> userData,
                           std::shared_ptr<VerifyCodeData> verifyCodeData,
                           std::shared_ptr<biterpc::SvcChannels> serviceChannels,
                           const std::string& notifyServiceName, const std::string& dbServiceName)
    : _sessionManager(std::move(sessionManager)),
      _verifyCodeData(std::move(verifyCodeData)),
      _serviceChannels(std::move(serviceChannels)),
      _dbServiceName(dbServiceName),
      _notifyServiceName(notifyServiceName),
      _userData(std::move(userData)) {
    // 核心依赖必须可用；验证码数据层和通知信道依赖在调用对应接口时检查。
    if (!_sessionManager || !_userData) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
}

bool UserBusiness::isNicknameUnique(const std::string& nickname) {
    //1.拒绝空昵称、全普通空格和控制字符，先按 UTF-8 每码点最多四字节限制输入规模
    bool valid = !nickname.empty() && nickname.size() <= MAX_NICKNAME_CHARACTERS * 4
        && !hasControlCharacter(nickname)
        && nickname.find_first_not_of(' ') != std::string::npos;
    //2.解码 UTF-8 后按码点计数，让中文和其他多字节字符与 VARCHAR 字符数限制一致
    if (valid) {
        try {
            // 项目采用 C++17，转换只用于校验 UTF-8 及计数字符，避免把中文按字节长度限制。
            std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> converter;
            // converted() 给出实际消费的字节数，要求消费全部输入，避免接受末尾截断的 UTF-8 字符。
            valid = converter.from_bytes(nickname).size() <= MAX_NICKNAME_CHARACTERS
                && converter.converted() == nickname.size();
        } catch (const std::range_error&) {
            // 非法或无法转换的 UTF-8 属于输入错误，不把转换库的异常直接暴露给调用方。
            valid = false;
        }
    }
    //3.格式不合格时抛出参数异常；格式合格后才会进入昵称唯一性查询
    if (!valid) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //4.先缓存后数据库查询，optional 有值表示已有用户，因此取反得到是否可注册
    return !getUserByNickname(nickname).has_value();
}

bool UserBusiness::isEmailUnique(const std::string& email) {
    //1.先校验邮箱格式，避免把非法邮箱当作可注册邮箱
    validateEmail(email);
    //2.按邮箱索引查询，未找到用户时返回可注册
    return !getUserByEmail(email).has_value();
}

std::string UserBusiness::registerUser(const std::string& nickname, const std::string& password,
                                       const std::string& email) {
    //1.校验注册参数及昵称、邮箱唯一性
    validateEmail(email);
    if (password.empty() || password.size() > MAX_PASSWORD_BYTES || password.find('\0') != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    if (!isNicknameUnique(nickname)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_NICKNAME_EXISTS);
    }
    // 邮箱格式在本方法入口已检查，直接查询占用情况。
    if (getUserByEmail(email)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_EMAIL_EXISTS);
    }
    //2.生成用户ID并计算密码哈希
    UserInfo userInfo;
    userInfo._userId = chat2Data::Utils::uuid();
    userInfo._nickname = nickname;
    userInfo._email = email;
    userInfo._password = hashPassword(password);
    userInfo._status = UserStatus::OFFLINE;
    //3.保存新用户到数据库，提交成功后立即回填三个用户缓存入口
    // 数据库唯一约束是并发注册的最终裁决，预检查通过并不意味着后续写入一定成功。
    _userData->saveUser(userInfo);
    _userData->updateUserCache(userInfo);
    INF("用户注册完成: userId={}", userInfo._userId);
    return userInfo._userId;
}

std::string UserBusiness::passwordLogin(const std::string& username, const std::string& password) {
    //1.统一校验登录输入，后面的密码比较只处理已校验的原文和存储哈希
    if (username.empty() || username.size() > MAX_EMAIL_BYTES || hasControlCharacter(username)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    if (password.empty() || password.size() > MAX_PASSWORD_BYTES || password.find('\0') != std::string::npos) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //2.优先通过昵称查询用户，未找到时通过邮箱查询
    auto user = getUserByNickname(username);
    if (!user) {
        user = getUserByEmail(username);
    }
    //3.校验用户密码
    // 昵称匹配后仅验证该账号，不能在密码错误时再切换到同名邮箱账号。
    if (!user || !verifyPassword(password, user->_password)) {
        WRN("{}", "用户名或密码校验失败");
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_PASSWORD_MISMATCH);
    }
    //4.创建新的登录会话
    const auto sessionId = _sessionManager->createSession(user->_userId);
    //5.更新 MySQL 在线状态并删除用户旧缓存，供后续读取按需回填
    try {
        refreshStatus(user->_userId);
    } catch (...) {
        // 新会话之后的步骤失败时撤销本次会话；补偿失败不覆盖最初的登录异常。
        try {
            _sessionManager->deleteSession(sessionId);
            refreshStatus(user->_userId);
        } catch (const chat2Data::Chat2DataException&) {
            ERR("{}", "密码登录失败后撤销会话或恢复在线状态失败");
        }
        throw;
    }
    INF("用户密码登录完成: userId={}", user->_userId);
    return sessionId;
}

std::string UserBusiness::getVerifyCode(const std::string& email) {
    //1.校验邮箱及验证码、通知信道依赖
    validateEmail(email);
    if (!_verifyCodeData || !_serviceChannels) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }

    //2.先取得通知信道，无可用节点时不创建新的验证码记录
    auto channel = _serviceChannels->getNode(_notifyServiceName);
    if (!channel) {
        ERR("没有可用的通知服务节点: service={}", _notifyServiceName);
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }

    //3.生成验证码记录ID和六位数字验证码
    VerifyCodeInfo codeInfo;
    codeInfo._codeId = chat2Data::Utils::uuid();
    // 数字码重载直接返回六位字符串，保留 000123 等前导零，不转换为整数。
    codeInfo._code = biteutil::Random::code(VERIFY_CODE_LENGTH);

    //4.绑定邮箱和创建时间，先保存验证码到 Redis，再提交邮件任务
    codeInfo._email = email;
    // system_clock 的纪元时间通过 duration_cast 换算成验证码记录约定的 Unix 整秒。
    codeInfo._createdAt = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    _verifyCodeData->saveVerifyCode(codeInfo);

    //5.Stub 借用局部共享信道，同步等待通知服务入队；记录 ID 同时作为内部请求的关联 ID
    chat2Data::notifyService::NotifyService_Stub stub(channel.get());
    chat2Data::notifyService::SendVerifyCodeRequest request;
    request.set_request_id(codeInfo._codeId);
    request.set_email(codeInfo._email);
    request.set_code(codeInfo._code);
    chat2Data::notifyService::SendVerifyCodeResponse response;
    brpc::Controller controller;
    // 只约束本次调用，不修改共享信道；超时可能已经入队，禁用重试以免重复发信。
    controller.set_timeout_ms(NOTIFY_RPC_TIMEOUT_MS);
    controller.set_max_retry(0);
    stub.SendVerifyCode(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        ERR("调用通知服务失败: service={}, codeId={}, reason={}",
            _notifyServiceName, codeInfo._codeId, controller.ErrorText());
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_BUSINESS_ERROR);
    }
    if (response.error_code() != static_cast<int>(chat2Data::ErrorCode::SUCCESS)) {
        WRN("通知服务未接收验证码邮件任务: codeId={}, errorCode={}",
            codeInfo._codeId, response.error_code());
        throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(response.error_code()));
    }

    //6.仅在缓存成功且通知服务已接收任务后返回 ID，验证码正文不写入日志或响应
    INF("验证码已保存，通知服务已接收邮件任务: codeId={}", codeInfo._codeId);
    return codeInfo._codeId;
}

std::string UserBusiness::verifyCodeLogin(const std::string& email, const std::string& verifyCode,
                                          const std::string& codeId) {
    //1.校验邮箱、验证码格式及数据层依赖
    validateEmail(email);
    if (!_verifyCodeData || codeId.empty() || verifyCode.size() != VERIFY_CODE_LENGTH
        || !std::all_of(verifyCode.begin(), verifyCode.end(), [](unsigned char digit) {
            return digit >= '0' && digit <= '9';
        })) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //2.获取验证码并检测邮箱绑定、有效期和验证码正文
    const auto code = _verifyCodeData->getVerifyCodeById(codeId);
    // 与 Redis 记录的 createdAt 使用相同秒级单位，避免拿毫秒直接比较五分钟期限。
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    // Redis TTL 负责物理失效，创建时间校验还会拒绝未来记录及已超过五分钟的记录。
    // CRYPTO_memcmp 返回 0 表示正文一致；只有长度相同才比较，避免越界并减少时间信息泄露。
    if (!code || code->_email != email || code->_code.size() != VERIFY_CODE_LENGTH
        || code->_createdAt > now || now - code->_createdAt >= VERIFY_CODE_TTL_SECONDS
        || CRYPTO_memcmp(code->_code.data(), verifyCode.data(), VERIFY_CODE_LENGTH) != 0) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_VERIFY_CODE_INVALID);
    }
    //3.通过邮箱获取已注册用户
    const auto user = getUserByEmail(email);
    if (!user) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_NOT_FOUND);
    }
    //4.原子删除已校验的验证码
    // Redis++ 的 del 返回实际删除数量；即使多个请求同时通过校验，也只有删除成功的请求能创建会话。
    if (!_verifyCodeData->deleteVerifyCode(codeId)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_VERIFY_CODE_INVALID);
    }
    //5.创建新的登录会话
    // 验证码已删除，后续步骤失败时不恢复缓存，调用方需要重新获取。
    const auto sessionId = _sessionManager->createSession(user->_userId);
    //6.更新 MySQL 在线状态并删除用户旧缓存
    try {
        refreshStatus(user->_userId);
    } catch (...) {
        try {
            _sessionManager->deleteSession(sessionId);
            refreshStatus(user->_userId);
        } catch (const chat2Data::Chat2DataException&) {
            ERR("{}", "验证码登录失败后撤销会话或恢复在线状态失败");
        }
        throw;
    }
    INF("用户验证码登录完成: userId={}", user->_userId);
    return sessionId;
}

void UserBusiness::sessionLogin(const std::string& sessionId) {
    if (sessionId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //1.通过已有会话获取所属用户ID，会话缺失时由会话管理器抛出异常
    const auto userId = _sessionManager->getUserId(sessionId);
    //2.先查询用户缓存，未命中再查 MySQL 并回填
    const auto user = getUserById(userId);
    if (!user) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_NOT_FOUND);
    }
    //3.依据已有会话恢复在线状态，更新 MySQL 后删除用户旧缓存
    // 此入口负责登录恢复，因此不能在更新前要求用户已经为 ONLINE，也不创建新的会话。
    refreshStatus(userId);
    INF("用户会话登录完成: userId={}", userId);
}

void UserBusiness::logout(const std::string& sessionId) {
    if (sessionId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //1.从待退出的会话取得用户 ID，重复退出时可能已经查不到会话
    std::string userId;
    try {
        userId = _sessionManager->getUserId(sessionId);
    } catch (const chat2Data::Chat2DataException& error) {
        // 会话已不存在属于重复退出；数据库、Redis 等真实故障仍向上传播，不能静默当作成功。
        if (error.getErrorCode() != chat2Data::ErrorCode::USER_SESSION_INVALID) {
            throw;
        }
    }

    //2.先让数据库子服务清理连接，再删除登录会话
    // 如果先删会话，清理失败后再次退出就无法通过 sessionId 找回用户 ID。
    if (!userId.empty() && !_dbServiceName.empty()) {
        deleteUserAllConn(userId);
    }

    //3.删除本次退出的会话及缓存，再根据剩余会话更新在线状态
    _sessionManager->deleteSession(sessionId);
    if (!userId.empty()) {
        refreshStatus(userId);
    }
    INF("{}", "用户退出登录完成");
}

PublicUserInfo UserBusiness::getUserInfo(const std::string& sessionId, const std::string& userId) {
    if (sessionId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //1.通过会话获取所属用户ID，检测是否访问本人信息
    const auto ownerId = _sessionManager->getUserId(sessionId);
    if (!userId.empty() && userId != ownerId) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_ACCESS_DENIED);
    }
    //2.获取用户信息
    const auto user = getUserById(ownerId);
    if (!user) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_NOT_FOUND);
    }
    //3.只返回协议规定的公开字段，避免把内部密码哈希和在线状态传给接口层
    PublicUserInfo userInfo;
    userInfo._userId = user->_userId;
    userInfo._nickname = user->_nickname;
    userInfo._email = user->_email;
    return userInfo;
}

bool UserBusiness::isSessionValid(const std::string& sessionId, std::string& userId) {
    userId.clear();
    if (sessionId.empty()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_INVALID_ARGUMENT);
    }
    //1.复用会话管理器检查会话存在性和用户在线状态
    if (!_sessionManager->isSessionValid(sessionId)) {
        return false;
    }

    //2.仅为有效会话查询归属；两次调用间若发生退出，异常交由 RPC 层封装，不返回空用户的有效会话
    userId = _sessionManager->getUserId(sessionId);
    return true;
}

void UserBusiness::deleteUserAllConn(const std::string& userId) {
    //1.从服务发现维护的信道中选择一个可用的数据库服务节点
    if (!_serviceChannels) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }
    const std::shared_ptr<brpc::Channel> channel = _serviceChannels->getNode(_dbServiceName);
    if (!channel) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }

    //2.按用户 ID 一次清理该用户的全部连接，具体的连接和副表由数据库子服务管理
    chat2Data::DatabaseService::DeleteUserAllConnRequest request;
    request.set_request_id(chat2Data::Utils::uuid());
    request.set_user_id(userId);
    chat2Data::DatabaseService::DeleteUserAllConnResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(DB_RPC_TIMEOUT_MS);
    // 超时时服务端可能还在清理，关闭自动重试，避免同时发出两次清理请求。
    controller.set_max_retry(0);
    chat2Data::DatabaseService::DatabaseService_Stub stub(channel.get());
    stub.DeleteUserAllConn(&controller, &request, &response, nullptr);

    //3.通信失败时无法确认清理结果。收到响应后还要检查数据库服务是否清理成功
    if (controller.Failed()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_RPC_ERROR);
    }
    if (response.error_code() != 0) {
        throw chat2Data::Chat2DataException(static_cast<chat2Data::ErrorCode>(response.error_code()));
    }
}

std::optional<UserInfo> UserBusiness::getUserById(const std::string& userId) {
    //1.先读取用户 ID 缓存，命中时直接返回，不延长原 TTL
    auto userInfo = _userData->getUserByIdFromCache(userId);
    if (userInfo) {
        return userInfo;
    }

    //2.缓存未命中时查询 MySQL
    userInfo = _userData->getUserById(userId);

    //3.查询到用户后回填三个缓存索引
    if (userInfo) {
        _userData->updateUserCache(*userInfo);
    }
    return userInfo;
}

std::optional<UserInfo> UserBusiness::getUserByNickname(const std::string& nickname) {
    //1.先读取昵称缓存，命中时直接返回，不延长原 TTL
    auto userInfo = _userData->getUserByNicknameFromCache(nickname);
    if (userInfo) {
        return userInfo;
    }

    //2.缓存未命中时查询 MySQL
    userInfo = _userData->getUserByNickname(nickname);

    //3.查询到用户后回填三个缓存索引
    if (userInfo) {
        _userData->updateUserCache(*userInfo);
    }
    return userInfo;
}

std::optional<UserInfo> UserBusiness::getUserByEmail(const std::string& email) {
    //1.先读取邮箱缓存，命中时直接返回，不延长原 TTL
    auto userInfo = _userData->getUserByEmailFromCache(email);
    if (userInfo) {
        return userInfo;
    }

    //2.缓存未命中时查询 MySQL
    userInfo = _userData->getUserByEmail(email);

    //3.查询到用户后回填三个缓存索引
    if (userInfo) {
        _userData->updateUserCache(*userInfo);
    }
    return userInfo;
}

void UserBusiness::refreshStatus(const std::string& userId) {
    //1.从 MySQL 确认用户仍存在，取得删除缓存所需的 ID、昵称及邮箱
    const auto user = _userData->getUserById(userId);
    if (!user) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_NOT_FOUND);
    }
    //2.复用保存入口同步在线状态；true 要求在用户行锁内按实际会话计算，保留当前数据库资料
    _userData->saveUser(*user, true);
    //3.提交后删除 ID、昵称、邮箱三个旧缓存，使后续读取能够获得新的在线状态
    try {
        _userData->deleteUserCache(*user);
    } catch (const chat2Data::Chat2DataException&) {
        // DB 状态已经提交，需明确告知调用方这是缓存删除失败，不能解释成数据库未发生变化。
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::USER_CACHE_INVALIDATION_ERROR);
    }
}

}  // namespace userService
