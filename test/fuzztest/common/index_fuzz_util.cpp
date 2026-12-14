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

#include "index_fuzz_util.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zip.h>

namespace OHOS {
namespace Global {
namespace Resource {
namespace Fuzz {
namespace {
constexpr const char *FUZZ_FILE_DIR = "/data/test/resmgr_index_fuzz";
constexpr mode_t FUZZ_DIR_MODE = 0700;
constexpr uInt ZIP_EMPTY_EXTRA_FIELD_SIZE = 0;
constexpr int ZIP_STORED_METHOD = 0;
constexpr const char *STAGE_MODULE_JSON = "{\"module\":{\"name\":\"entry\",\"type\":\"entry\",\"srcEntry\":\"./ets/"
                                          "Application/AbilityStage\"}}";
constexpr const char *HEX_CORPUS_MAGIC = "RESMGR_HEX_V1";
constexpr size_t HEX_DIGITS_PER_BYTE = 2;
constexpr uint8_t HEX_NIBBLE_SHIFT = 4;
constexpr uint8_t HEX_LETTER_BASE = 10;

bool TryParseHexDigit(char digit, uint8_t &value)
{
    if (digit >= '0' && digit <= '9') {
        value = static_cast<uint8_t>(digit - '0');
        return true;
    }
    if (digit >= 'a' && digit <= 'f') {
        value = static_cast<uint8_t>(digit - 'a' + HEX_LETTER_BASE);
        return true;
    }
    if (digit >= 'A' && digit <= 'F') {
        value = static_cast<uint8_t>(digit - 'A' + HEX_LETTER_BASE);
        return true;
    }
    return false;
}

bool IsCommentOrBlank(const std::string &line)
{
    const size_t first = line.find_first_not_of(" \t\r");
    return first == std::string::npos || line[first] == '#';
}

bool FindHexPayload(const std::string &text, size_t &payloadOffset)
{
    size_t lineStart = 0;
    while (lineStart < text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = text.size();
        }
        std::string line = text.substr(lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line == HEX_CORPUS_MAGIC) {
            payloadOffset = lineEnd < text.size() ? lineEnd + 1 : lineEnd;
            return true;
        }
        if (!IsCommentOrBlank(line)) {
            return false;
        }
        if (lineEnd == text.size()) {
            break;
        }
        lineStart = lineEnd + 1;
    }
    return false;
}

bool CreateUniqueFile(const std::string &suffix, std::string &path, int &fd)
{
    if (mkdir(FUZZ_FILE_DIR, FUZZ_DIR_MODE) != 0 && errno != EEXIST) {
        return false;
    }

    std::string pattern = std::string(FUZZ_FILE_DIR) + "/input_XXXXXX" + suffix;
    std::vector<char> filePath(pattern.begin(), pattern.end());
    filePath.push_back('\0');
    fd = mkstemps(filePath.data(), static_cast<int>(suffix.size()));
    if (fd < 0) {
        return false;
    }
    path = filePath.data();
    return true;
}

bool WriteAll(int fd, const uint8_t *data, size_t size)
{
    size_t written = 0;
    while (written < size) {
        ssize_t ret = write(fd, data + written, size - written);
        if (ret < 0 && errno == EINTR) {
            continue;
        }
        if (ret <= 0) {
            return false;
        }
        written += static_cast<size_t>(ret);
    }
    return true;
}

bool WriteZipEntry(zipFile file, const char *entryName, const uint8_t *data, size_t size)
{
    if (size > UINT_MAX) {
        return false;
    }
    zip_fileinfo info = {};
    // Stored entries avoid compression overhead and allow V2 to exercise its HAP mmap path.
    if (zipOpenNewFileInZip(file, entryName, &info, nullptr, ZIP_EMPTY_EXTRA_FIELD_SIZE,
        nullptr, ZIP_EMPTY_EXTRA_FIELD_SIZE, nullptr, ZIP_STORED_METHOD, Z_NO_COMPRESSION) != ZIP_OK) {
        return false;
    }
    bool result = true;
    if (size > 0 && zipWriteInFileInZip(file, data, static_cast<unsigned int>(size)) != ZIP_OK) {
        result = false;
    }
    if (zipCloseFileInZip(file) != ZIP_OK) {
        result = false;
    }
    return result;
}

bool CreateFuzzFile(const uint8_t *data, size_t size, const std::string &suffix, std::string &path)
{
    if ((data == nullptr && size > 0) || size > MAX_FUZZ_INDEX_SIZE) {
        return false;
    }

    int fd = -1;
    if (!CreateUniqueFile(suffix, path, fd)) {
        return false;
    }
    bool result = WriteAll(fd, data, size);
    if (close(fd) != 0) {
        result = false;
    }
    if (!result) {
        RemoveFuzzFile(path);
        path.clear();
    }
    return result;
}
} // namespace

bool NormalizeCorpusInput(const std::vector<uint8_t> &input, std::vector<uint8_t> &output)
{
    output.clear();
    if (input.empty()) {
        return true;
    }
    if (input.size() > MAX_FUZZ_TEXT_INPUT_SIZE) {
        return false;
    }

    const std::string text(input.begin(), input.end());
    size_t payloadOffset = 0;
    if (!FindHexPayload(text, payloadOffset)) {
        if (input.size() > MAX_FUZZ_INDEX_SIZE) {
            return false;
        }
        output.assign(input.begin(), input.end());
        return true;
    }

    std::vector<uint8_t> digits;
    digits.reserve(text.size() - payloadOffset);
    for (size_t i = payloadOffset; i < text.size(); ++i) {
        const char current = text[i];
        if (current == ' ' || current == '\t' || current == '\r' || current == '\n') {
            continue;
        }
        uint8_t digit = 0;
        if (!TryParseHexDigit(current, digit)) {
            return false;
        }
        digits.push_back(digit);
    }

    if (digits.size() % HEX_DIGITS_PER_BYTE != 0 ||
        digits.size() / HEX_DIGITS_PER_BYTE > MAX_FUZZ_INDEX_SIZE) {
        return false;
    }
    output.reserve(digits.size() / HEX_DIGITS_PER_BYTE);
    for (size_t i = 0; i < digits.size(); i += HEX_DIGITS_PER_BYTE) {
        const uint8_t value = static_cast<uint8_t>(
            (digits[i] << HEX_NIBBLE_SHIFT) | digits[i + 1]);
        output.push_back(value);
    }
    return true;
}

bool CreateIndexFuzzFile(const uint8_t *data, size_t size, std::string &path)
{
    return CreateFuzzFile(data, size, ".index", path);
}

bool CreateRawHapFuzzFile(const uint8_t *data, size_t size, std::string &path)
{
    return CreateFuzzFile(data, size, ".hap", path);
}

bool CreateHapFuzzFile(const uint8_t *data, size_t size, std::string &path)
{
    if ((data == nullptr && size > 0) || size > MAX_FUZZ_INDEX_SIZE) {
        return false;
    }

    int fd = -1;
    if (!CreateUniqueFile(".hap", path, fd)) {
        return false;
    }
    if (close(fd) != 0) {
        RemoveFuzzFile(path);
        path.clear();
        return false;
    }

    zipFile file = zipOpen(path.c_str(), APPEND_STATUS_CREATE);
    if (file == nullptr) {
        RemoveFuzzFile(path);
        path.clear();
        return false;
    }

    const auto *moduleData = reinterpret_cast<const uint8_t *>(STAGE_MODULE_JSON);
    bool result = WriteZipEntry(file, "module.json", moduleData, std::char_traits<char>::length(STAGE_MODULE_JSON));
    if (result) {
        result = WriteZipEntry(file, "resources.index", data, size);
    }
    if (zipClose(file, nullptr) != ZIP_OK) {
        result = false;
    }
    if (!result) {
        RemoveFuzzFile(path);
        path.clear();
    }
    return result;
}

void RemoveFuzzFile(const std::string &path)
{
    if (path.empty()) {
        return;
    }
    if (unlink(path.c_str()) != 0) {
        perror("Failed to remove fuzz file");
    }
}
} // namespace Fuzz
} // namespace Resource
} // namespace Global
} // namespace OHOS
