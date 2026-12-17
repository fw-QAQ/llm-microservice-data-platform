#pragma once

#include <string>
#include <unordered_map>

namespace aiService {

// 每次模型调用独占一份模板，按原文中的占位符填入问题、表结构或查询结果。
class PromptTemplate {
public:
    /** @brief 复制原始模板。普通 JSON 大括号和换行保持原样。 */
    explicit PromptTemplate(const std::string& promptTemplate);
    /** @brief 保存不带大括号的变量名和对应值。同名变量以最后一次赋值为准。 */
    void setVariable(const std::string& name, const std::string& value);
    /** @brief 按当前变量生成提示词，未赋值的占位符原样保留，变量值中的占位符不再展开。 */
    std::string getPrompt() const;

private:
    std::string _promptTemplate;  // 原始模板，每次生成提示词都从这里读取。
    std::unordered_map<std::string, std::string> _variables;  // 变量名及对应的实际内容。
};

}  // namespace aiService
