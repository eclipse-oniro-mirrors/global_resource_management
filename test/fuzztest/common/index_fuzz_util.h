/*
 * Copyright (c) 2026 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef TEST_FUZZTEST_INDEX_FUZZ_UTIL_H
#define TEST_FUZZTEST_INDEX_FUZZ_UTIL_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace OHOS {
namespace Global {
namespace Resource {
namespace Fuzz {
// Keep one input bounded so that malformed offsets and counts cannot amplify
// harness-side work.
constexpr size_t MAX_FUZZ_INDEX_SIZE = 128 * 1024;
// Hex text needs up to two characters per byte, plus comments, magic and line breaks.
constexpr size_t MAX_FUZZ_TEXT_INPUT_SIZE = MAX_FUZZ_INDEX_SIZE * 3;

bool NormalizeCorpusInput(const std::vector<uint8_t> &input, std::vector<uint8_t> &output);
bool CreateIndexFuzzFile(const uint8_t *data, size_t size, std::string &path);
bool CreateRawHapFuzzFile(const uint8_t *data, size_t size, std::string &path);
bool CreateHapFuzzFile(const uint8_t *data, size_t size, std::string &path);
void RemoveFuzzFile(const std::string &path);
} // namespace Fuzz
} // namespace Resource
} // namespace Global
} // namespace OHOS

#endif // TEST_FUZZTEST_INDEX_FUZZ_UTIL_H
