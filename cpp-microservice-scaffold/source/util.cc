#include "util.h"
#include <random>
#include <stdexcept>

namespace biteutil {

void STR::split(const std::string &str, const std::string &sep,
                std::vector<std::string> &result) {

  if (str.empty() || sep.empty()) {
    return;
  }

  result.clear();

  auto pos = 0;
  auto end = str.find(sep, pos);
  while (end != std::string::npos) {
    if (end > pos) {
      result.push_back(str.substr(pos, end - pos));
    }
    pos = end + sep.size();
    end = str.find(sep, pos);
  }

  if (pos < str.size()) {
    result.push_back(str.substr(pos));
  }
}
std::string Random::code() {

  std::random_device rd;
  std::seed_seq seed{rd(), rd(), rd(), rd()};
  std::mt19937_64 engine(seed);

  std::uniform_int_distribution<int> dist(0, 15);

  const std::string chars = "0123456789abcdef";


  std::string ret ="";
  for(int i = 0;i < 32;i++)
  {
    int index = dist(engine);
    char c = chars[index];
    ret.push_back(c);
  }

  return ret;
}


std::string Random::code(std::size_t length) {
    if (length == 0) {
        throw std::invalid_argument("numeric code length must be positive");
    }
    // 每次调用使用独立的引擎状态，随机设备提供多份种子，支持多个 RPC 工作线程并发生成。
    std::random_device source;
    std::seed_seq seed{source(), source(), source(), source()};
    std::mt19937_64 engine(seed);
    // 分布的上下界都包含在结果中；直接均匀抽取数字，避免随机数取模带来的分布偏差。
    std::uniform_int_distribution<int> distribution(0, 9);
    std::string result(length, '0');
    for (auto& digit : result) {
        digit = static_cast<char>('0' + distribution(engine));
    }
    return result;
}

} // namespace biteutil