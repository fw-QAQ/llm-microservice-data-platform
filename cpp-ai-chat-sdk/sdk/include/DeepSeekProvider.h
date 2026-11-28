
#pragma once

#include "ILLMProvider.h"

namespace ai_chat_sdk {

class DeepSeekProvider : public ILLMProvider {
public:
    bool initModel(
        const std::map<std::string, std::string>& model_config
    ) override;

    bool isAvailable() override;

    std::string getModelName() const override;

    std::string getModelDesc() const override;

    std::string sendMessage(
        const std::vector<Message>& messages,
        const std::map<std::string, std::string>& request_param
    ) override;

    std::string sendMessageStream(
        const std::vector<Message>& messages,
        const std::map<std::string, std::string>& request_param,
        std::function<void(const std::string&, bool)> callback
    ) override;

private:
    // 实际请求体使用初始化时选择的模型名，兼容未传 model_name 的原调用方。
    std::string modelName = "deepseek-flash";
};

} // namespace ai_chat_sdk
