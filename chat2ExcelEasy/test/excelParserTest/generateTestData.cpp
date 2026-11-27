#include <OpenXLSX/OpenXLSX.hpp>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

/** 生成单工作表的学生成绩样例，第一行为列头，后续六行为数据。 */
void createSingleWorksheetFile(const std::filesystem::path& filePath) {
    OpenXLSX::XLDocument document;
    document.create(filePath.string(), OpenXLSX::XLDoNotOverwrite);
    auto worksheet = document.workbook().worksheet("Sheet1");
    worksheet.setName("学生成绩");

    const std::vector<std::string> headers{"姓名", "年龄", "性别", "成绩"};
    for (std::size_t column = 0; column < headers.size(); ++column) {
        worksheet.cell(1, static_cast<std::uint16_t>(column + 1)).value() =
            headers[column];
    }

    const std::vector<std::string> names{"张三", "李四", "王五", "张六", "王二", "赵三"};
    const std::vector<int> scores{90, 85, 95, 88, 92, 88};
    const std::vector<std::string> genders{"男", "女", "男", "女", "男", "女"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        const auto row = static_cast<std::uint32_t>(index + 2);
        worksheet.cell(row, 1).value() = names[index];
        worksheet.cell(row, 2).value() = static_cast<int>(index + 18);
        worksheet.cell(row, 3).value() = genders[index];
        worksheet.cell(row, 4).value() = scores[index];
    }
    document.save();
}

/** 生成包含普通数据、稀疏数据、特殊文本、空表及基础类型的多工作表样例。 */
void createMultipleWorksheetFile(const std::filesystem::path& filePath) {
    OpenXLSX::XLDocument document;
    document.create(filePath.string(), OpenXLSX::XLDoNotOverwrite);
    auto workbook = document.workbook();
    auto overview = workbook.worksheet("Sheet1");
    overview.setName("说明");
    overview.cell("A1").value() = "内容";
    overview.cell("A2").value() = "ExcelParser 多工作表测试";

    for (const auto& name : {"销售数据", "Sparse", "特殊文本", "空表", "Types"}) {
        workbook.addWorksheet(name);
    }

    auto sales = workbook.worksheet("销售数据");
    sales.cell("A1").value() = "商品";
    sales.cell("B1").value() = "数量";
    sales.cell("C1").value() = "单价";
    sales.cell("D1").value() = "在售";
    sales.cell("A2").value() = "键盘";
    sales.cell("B2").value() = 2;
    sales.cell("C2").value() = 99.5;
    sales.cell("D2").value() = true;
    sales.cell("A3").value() = "鼠标";
    sales.cell("B3").value() = 3;
    sales.cell("C3").value() = 0.125;
    sales.cell("D3").value() = false;

    auto sparse = workbook.worksheet("Sparse");
    sparse.cell("A1").value() = "head";
    sparse.cell("E4").value() = 9;

    auto special = workbook.worksheet("特殊文本");
    special.cell("A1").value() = "姓名,备注";
    special.cell("B1").value() = "引号\"";
    special.cell("C1").value() = "换\n行";
    special.cell("A2").value() = "张三";
    special.cell("B2").value() = "0";

    auto types = workbook.worksheet("Types");
    types.cell("A1").value() = std::int64_t{9007199254740993LL};
    types.cell("B1").value() = 95.5;
    types.cell("C1").value() = true;
    types.cell("D1").value() = false;
    types.cell("E1").value() = std::numeric_limits<double>::infinity();
    types.cell("F1").formula() = "1+1";
    types.cell("G1").value() = 0.1;
    types.cell("H1").value() = 0.0000001;
    types.cell("I1").value() = -0.125;

    document.save();
}

} // namespace

/**
 * 只生成测试输入文件，调用方式为 excel_parser_test_data <输出目录>。
 * 生成过程使用 OpenXLSX，文件已存在时拒绝覆盖。
 */
int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: excel_parser_test_data <output-directory>\n";
        return 1;
    }
    try {
        const std::filesystem::path directory(argv[1]);
        std::filesystem::create_directories(directory);
        const auto singleFile = directory / "single_worksheet.xlsx";
        const auto multipleFile = directory / "multiple_worksheets.xlsx";
        if (std::filesystem::exists(singleFile) ||
            std::filesystem::exists(multipleFile)) {
            throw std::runtime_error("Sample files already exist");
        }

        createSingleWorksheetFile(singleFile);
        createMultipleWorksheetFile(multipleFile);
        std::cout << "Generated: " << singleFile << '\n'
                  << "Generated: " << multipleFile << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Cannot create sample workbooks: " << error.what() << '\n';
        return 1;
    }
}
