#pragma once

#include <string>

namespace hmcsm {

// 计算文件或内存数据的 SHA-256（十六进制小写）。
std::string sha256_file(const std::string& path);
std::string sha256_bytes(const std::string& data);

}  // namespace hmcsm
