#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

#include <bite_scaffold/json_util.h>

#include "databaseSchema.h"
#include "errorHandler.h"
#include "sqlValidator.h"

namespace databaseService {

bool MySQLConfig::validConfig() const {
    //1.检查必填字段、端口范围、超时秒数和连接池预留范围，数据库名复用统一名称规则
    if (_host.empty() || _user.empty() || _charset.empty() || _port == 0 || _port > 65535
        || _minPoolSize > _maxPoolSize || _maxPoolSize == 0 || _connectTimeoutSeconds == 0
        || _readTimeoutSeconds == 0 || _writeTimeoutSeconds == 0
        || !SQLValidator::isValidDatabaseName(_database)) {
        return false;
    }

    //2.客户端接口以空字符结尾读取这些字段，拒绝内部空字符，避免配置只被读取一部分。
    for (const std::string& value : {_host, _user, _password, _charset}) {
        if (value.find('\0') != std::string::npos) {
            return false;
        }
    }

    //3.扩展项只允许压缩开关和本地套接字路径，拒绝未知选项，避免拼写错误被静默忽略
    for (const auto& option : _options) {
        if (option.first == "compress") {
            if (option.second != "0" && option.second != "1") {
                return false;
            }
        } else if (option.first == "unixSocket") {
            if (option.second.empty() || option.second.find('\0') != std::string::npos) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

bool SQLiteConfig::validConfig() const {
    return !_filePath.empty() && _filePath.find('\0') == std::string::npos;
}

PreparedParam::PreparedParam() = default;
PreparedParam::PreparedParam(std::nullptr_t) {}
PreparedParam::PreparedParam(int value) : PreparedParam(static_cast<long long>(value)) {}
PreparedParam::PreparedParam(unsigned int value) : PreparedParam(static_cast<unsigned long long>(value)) {}
PreparedParam::PreparedParam(long value) : PreparedParam(static_cast<long long>(value)) {}
PreparedParam::PreparedParam(unsigned long value) : PreparedParam(static_cast<unsigned long long>(value)) {}
PreparedParam::PreparedParam(long long value) : _type(ParamType::INT), _intValue(value) {}

PreparedParam::PreparedParam(unsigned long long value) : _type(ParamType::INT) {
    // 项目统一使用有符号 64 位整数，超出范围直接上报，不能截断或改变数值后继续绑定。
    if (value > static_cast<unsigned long long>(std::numeric_limits<std::int64_t>::max())) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _intValue = static_cast<std::int64_t>(value);
}

PreparedParam::PreparedParam(double value) : _type(ParamType::DOUBLE), _doubleValue(value) {
    // 只保存有限值，使数据库绑定和 JSON 输出使用相同的数据范围。
    if (!std::isfinite(value)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
}

PreparedParam::PreparedParam(bool value) : _type(ParamType::BOOL), _boolValue(value) {}
PreparedParam::PreparedParam(const std::string& value) : _type(ParamType::STRING), _stringValue(value) {}
PreparedParam::PreparedParam(const char* value) : PreparedParam() {
    if (value) {
        _type = ParamType::STRING;
        _stringValue = value;
    }
}

ParamType PreparedParam::getType() const noexcept { return _type; }
bool PreparedParam::isNull() const noexcept { return _type == ParamType::NULL_VALUE; }

std::int64_t PreparedParam::asInt() const {
    //1.直接读取整数，布尔值转换为 0/1，浮点值确认范围后再截去小数部分
    if (_type == ParamType::INT) {
        return _intValue;
    }
    if (_type == ParamType::BOOL) {
        return _boolValue ? 1 : 0;
    }
    if (_type == ParamType::DOUBLE) {
        // ldexp(1.0, 63) 精确构造 2^63；double 无法精确表示 INT64_MAX，因此采用上界不包含的检查。
        const double upperBound = std::ldexp(1.0, 63);
        return _doubleValue >= -upperBound && _doubleValue < upperBound
            ? static_cast<std::int64_t>(_doubleValue) : 0;
    }
    //2.字符串使用固定地区规则解析，std::ws 消耗末尾空白，确认已到结尾才接受整个转换。
    if (_type == ParamType::STRING) {
        std::istringstream input(_stringValue);
        input.imbue(std::locale::classic());
        std::int64_t value = 0;
        if ((input >> value) && (input >> std::ws).eof()) {
            return value;
        }
    }
    return 0;
}

double PreparedParam::asDouble() const {
    //1.已有数值直接转换，布尔值读取为 0.0 或 1.0
    if (_type == ParamType::DOUBLE) {
        return _doubleValue;
    }
    if (_type == ParamType::INT) {
        return static_cast<double>(_intValue);
    }
    if (_type == ParamType::BOOL) {
        return _boolValue ? 1.0 : 0.0;
    }
    //2.字符串必须完整解析且结果有限，其他内容返回默认值，原始单元格保持不变。
    if (_type == ParamType::STRING) {
        std::istringstream input(_stringValue);
        input.imbue(std::locale::classic());
        double value = 0.0;
        if ((input >> value) && (input >> std::ws).eof() && std::isfinite(value)) {
            return value;
        }
    }
    return 0.0;
}

std::string PreparedParam::asString() const {
    //1.字符串返回原文，整数和布尔值按固定文本形式输出，SQL NULL 最后返回空串
    if (_type == ParamType::STRING) {
        return _stringValue;
    }
    if (_type == ParamType::INT) {
        return std::to_string(_intValue);
    }
    if (_type == ParamType::BOOL) {
        return _boolValue ? "true" : "false";
    }
    //2.浮点数使用固定地区规则和足够往返解析的有效位数，避免输出受小数点地区设置影响。
    if (_type == ParamType::DOUBLE) {
        std::ostringstream output;
        output.imbue(std::locale::classic());
        output << std::setprecision(std::numeric_limits<double>::max_digits10) << _doubleValue;
        return output.str();
    }
    return "";
}

bool PreparedParam::asBool() const {
    //1.布尔值直接读取，数值按是否非零判断
    if (_type == ParamType::BOOL) {
        return _boolValue;
    }
    if (_type == ParamType::INT) {
        return _intValue != 0;
    }
    if (_type == ParamType::DOUBLE) {
        return _doubleValue != 0.0;
    }
    //2.字符串先去首尾空白并转为 ASCII 小写，只有 true 和 1 视为真，其余内容视为假。
    if (_type == ParamType::STRING) {
        std::string value = SQLValidator::trim(_stringValue);
        for (auto& character : value) {
            if (character >= 'A' && character <= 'Z') {
                character = static_cast<char>(character - 'A' + 'a');
            }
        }
        return value == "true" || value == "1";
    }
    return false;
}

std::size_t QueryResult::getColumnCount() const noexcept { return _columnNames.size(); }
std::size_t QueryResult::getRowCount() const noexcept { return _rows.size(); }
bool QueryResult::isSuccess() const noexcept { return _success; }
const std::string& QueryResult::getError() const noexcept { return _error; }

const ResultRow& QueryResult::getRow(std::size_t index) const {
    if (index >= _rows.size()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    return _rows[index];
}

std::string QueryResult::toJson() const {
    //1.确认每个列名都有对应类型，再组织执行状态和列信息，避免输出不一致的结果结构
    if (_columnNames.size() != _columnTypes.size()) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_JSON_ERROR);
    }
    Json::Value result(Json::objectValue);
    result["success"] = _success;
    result["error"] = _error;
    result["affectedRows"] = Json::UInt64(_affectedRows);
    result["columns"] = Json::Value(Json::arrayValue);
    result["rows"] = Json::Value(Json::arrayValue);
    for (std::size_t index = 0; index < _columnNames.size(); ++index) {
        Json::Value column(Json::objectValue);
        column["name"] = _columnNames[index];
        column["type"] = _columnTypes[index];
        result["columns"].append(column);
    }
    //2.每行必须与列数量一致；逐个按 ParamType 写入 JSON，NULL、数字、字符串和布尔值分别保存。
    for (const auto& row : _rows) {
        if (row.size() != _columnNames.size()) {
            throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_JSON_ERROR);
        }
        Json::Value cells(Json::arrayValue);
        for (const auto& cell : row) {
            switch (cell.getType()) {
                case ParamType::NULL_VALUE: cells.append(Json::Value()); break;
                case ParamType::INT: cells.append(Json::Int64(cell.asInt())); break;
                case ParamType::DOUBLE: cells.append(cell.asDouble()); break;
                case ParamType::STRING: cells.append(cell.asString()); break;
                case ParamType::BOOL: cells.append(cell.asBool()); break;
            }
        }
        result["rows"].append(cells);
    }

    //3.复用脚手架 serialize 接口写入输出字符串，返回 false 时统一抛 DB_JSON_ERROR
    std::string output;
    if (!bitejson::serialize(result, &output)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_JSON_ERROR);
    }
    return output;
}

}  // namespace databaseService
