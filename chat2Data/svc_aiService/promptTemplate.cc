#include "promptTemplate.h"

namespace aiService {

PromptTemplate::PromptTemplate(const std::string& promptTemplate)
    : _promptTemplate(promptTemplate) {
}

void PromptTemplate::setVariable(const std::string& name, const std::string& value) {
    _variables[name] = value;
}

std::string PromptTemplate::getPrompt() const {
    //1.只扫描原始模板。遇到 JSON 中的 {"示例":"{input}"} 时，从最近的左大括号识别变量。
    std::string prompt;
    prompt.reserve(_promptTemplate.size());
    std::size_t start = std::string::npos;
    std::size_t pos = 0;  // 下一段待复制的原文起点。
    for (std::size_t i = 0; i < _promptTemplate.size(); ++i) {
        if (_promptTemplate[i] == '{') {
            start = i;
        } else if (_promptTemplate[i] == '}' && start != std::string::npos) {
            //2.只替换已赋值的变量。直接追加变量值，避免把单元格里的 {user_input} 再次展开。
            const std::string name = _promptTemplate.substr(start + 1, i - start - 1);
            const std::unordered_map<std::string, std::string>::const_iterator variable = _variables.find(name);
            if (variable != _variables.end()) {
                prompt.append(_promptTemplate, pos, start - pos);
                prompt += variable->second;
                pos = i + 1;
            }
            start = std::string::npos;
        }
    }

    //3.追加最后一次替换之后的原文。没有匹配时会保留整个模板。
    prompt.append(_promptTemplate, pos);
    return prompt;
}

}  // namespace aiService
