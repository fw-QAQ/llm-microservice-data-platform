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
    //1.先排除缺少必填项或超出范围的配置。这里不发起网络连接，账号能否登录由 connect() 确认
    if (_host.empty() || _user.empty() || _charset.empty() || _port == 0 || _port > 65535
        || _minPoolSize > _maxPoolSize || _maxPoolSize == 0 || _connectTimeoutSeconds == 0
        || _readTimeoutSeconds == 0 || _writeTimeoutSeconds == 0
        || !SQLValidator::isValidDatabaseName(_database)) {
        return false;
    }

    //2.MySQL 客户端遇到空字符就停止读取。若地址或密码中间含有空字符，实际使用的内容会比配置短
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
    // SQLite 接口也用空字符判断路径结尾。这里只检查路径文本，文件权限和内容由打开时的探测确认。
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
    // 无符号整数可能比有符号 64 位整数的上限更大。先检查范围，避免转换后变成负数。
    if (value > static_cast<unsigned long long>(std::numeric_limits<std::int64_t>::max())) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_INVALID_ARGUMENT);
    }
    _intValue = static_cast<std::int64_t>(value);
}

PreparedParam::PreparedParam(double value) : _type(ParamType::DOUBLE), _doubleValue(value) {
    // NaN 和无穷值无法按普通 JSON 数字返回。在保存参数时就拒绝，避免数据库写入和采样结果不一致。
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
        // double 无法精确表示最大的 64 位有符号整数。用 ldexp 算出能精确表示的 2 的 63 次方作为上界。
        // 最小值恰好是负的 2 的 63 次方，可以取到下界，不能取到上界。
        const double upperBound = std::ldexp(1.0, 63);
        return _doubleValue >= -upperBound && _doubleValue < upperBound
            ? static_cast<std::int64_t>(_doubleValue) : 0;
    }
    //2.按固定格式读取字符串。std::ws 跳过末尾空白后还要检查是否读完，例如 12abc 不能当成 12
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
    //2.字符串必须能完整转成有限的浮点数。失败时返回默认值，保留原始文本供其他读取方式使用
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
    //1.按字符串协议转换单元格。SQL NULL 和空字符串在这里都会变成空串，需要区分时应先调用 isNull()
    if (_type == ParamType::STRING) {
        return _stringValue;
    }
    if (_type == ParamType::INT) {
        return std::to_string(_intValue);
    }
    if (_type == ParamType::BOOL) {
        return _boolValue ? "true" : "false";
    }
    //2.统一小数点写法并保留足够的有效数字，避免同一个值在不同机器上输出不同，或转回数字时丢失精度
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
    //1.列名和类型按下标配对。先检查数量是否相同，避免给某一列配错类型或缺少类型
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
    //2.每行按表头顺序写入 JSON。按单元格原始类型分别处理，让数字 0、字符串 "0" 和 null 保持区别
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

    //3.把完整结果交给脚手架序列化。返回 false 时抛出 DB_JSON_ERROR，避免调用方误把失败当成空表
    std::string output;
    if (!bitejson::serialize(result, &output)) {
        throw chat2Data::Chat2DataException(chat2Data::ErrorCode::DB_JSON_ERROR);
    }
    return output;
}

}  // namespace databaseService
