#include "chat2ExcelServer.h"

#include <gtest/gtest.h>

#include <string>

// 输入中文文件名、多行工作表和问题，验证模板结构与参数填充，预期保留所有必需章节和原文。
TEST(PromptTemplateTest, PreservesRequiredSectionsAndInsertsArguments) {
    Chat2ExcelServer server;
    const std::string filename = u8"学生成绩.xlsx";
    const std::string data = u8"worksheet1: 计算机1班\n姓名,成绩\n张三,90\n";
    const std::string question = u8"请给出成绩排名。";
    const auto prompt = server.buildPrompt(filename, data, question);

    EXPECT_EQ(prompt.find(u8"## 角色定义\n"), 0U);
    const auto title = prompt.find(u8"### 标题\n");
    const auto analysis = prompt.find(u8"### 分析结果\n");
    const auto insights = prompt.find(u8"### 数据洞察\n");
    const auto summary = prompt.find(u8"### 总结与建议\n");
    ASSERT_NE(title, std::string::npos);
    ASSERT_NE(analysis, std::string::npos);
    ASSERT_NE(insights, std::string::npos);
    ASSERT_NE(summary, std::string::npos);
    EXPECT_LT(title, analysis);
    EXPECT_LT(analysis, insights);
    EXPECT_LT(insights, summary);
    EXPECT_NE(prompt.find(u8"- 直接输出分析结果，以“已经为您完成分析，结果如下：”开头\n"), std::string::npos);
    EXPECT_NE(prompt.find(u8"- 所有数据必须从提供的Excel内容中提取计算\n"), std::string::npos);
    EXPECT_NE(prompt.find(u8"- 回答必须使用中文\n"), std::string::npos);
    EXPECT_NE(prompt.find(u8"excel文件名:" + filename + "\n\n"), std::string::npos);
    EXPECT_NE(prompt.find(u8"excel文件内容:" + data + "\n\n## 用户问题\n"), std::string::npos);
    const auto ending = u8"用户输入:" + question + "\n";
    ASSERT_GE(prompt.size(), ending.size());
    EXPECT_EQ(prompt.substr(prompt.size() - ending.size()), ending);
    EXPECT_EQ(prompt.find("{filename}"), std::string::npos);
    EXPECT_EQ(prompt.find("{excelData}"), std::string::npos);
    EXPECT_EQ(prompt.find("{userQuestion}"), std::string::npos);
}

// 输入含占位符和特殊字符的参数，验证只替换模板中的标记，预期参数内容及入参保持原样。
TEST(PromptTemplateTest, DoesNotRecursivelyReplaceTokensInsideArguments) {
    Chat2ExcelServer server;
    const std::string filename = "{excelData}-{userQuestion}.xlsx";
    const std::string data = "column,value\n{filename},{userQuestion}\n";
    const std::string question = "Keep {filename}, {excelData}, {userQuestion} and $1 \\ literal.";
    const auto prompt = server.buildPrompt(filename, data, question);
    EXPECT_NE(prompt.find(u8"excel文件名:" + filename + "\n\n"), std::string::npos);
    EXPECT_NE(prompt.find(u8"excel文件内容:" + data + "\n\n## 用户问题\n"), std::string::npos);
    EXPECT_NE(prompt.find(u8"用户输入:" + question + "\n"), std::string::npos);
    EXPECT_EQ(filename, "{excelData}-{userQuestion}.xlsx");
    EXPECT_EQ(data, "column,value\n{filename},{userQuestion}\n");
}

// 输入三个空字符串，验证空值填充，预期模板结构完整且模板占位符全部消失。
TEST(PromptTemplateTest, EmptyArgumentsLeaveTemplateStructureIntact) {
    Chat2ExcelServer server;
    const auto prompt = server.buildPrompt("", "", "");
    const std::string expectedEnding = u8"## 数据上下文\nexcel文件名:\n\nexcel文件内容:\n\n## 用户问题\n用户输入:\n";
    ASSERT_GE(prompt.size(), expectedEnding.size());
    EXPECT_EQ(prompt.substr(prompt.size() - expectedEnding.size()), expectedEnding);
    EXPECT_EQ(prompt.find("{filename}"), std::string::npos);
    EXPECT_EQ(prompt.find("{excelData}"), std::string::npos);
    EXPECT_EQ(prompt.find("{userQuestion}"), std::string::npos);
}
