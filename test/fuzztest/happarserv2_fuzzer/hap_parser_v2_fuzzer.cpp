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

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <fuzzer/FuzzedDataProvider.h>

#include "hap_parser_v2.h"
#include "index_fuzz_util.h"
#include "utils/errors.h"

namespace {
using namespace OHOS::Global::Resource;

constexpr size_t MAX_LAZY_RESOURCES_PER_INPUT = 4;
constexpr size_t MAX_VALUES_PER_RESOURCE = 2;
constexpr size_t CONTROL_HEADER_SIZE = 1;
constexpr uint8_t SYSTEM_RESOURCE_FLAG = 0x04;
constexpr uint8_t OVERLAY_RESOURCE_FLAG = 0x08;

enum StaticParserType : uint8_t {
    PARSE_STRING = 0,
    PARSE_STRING_ARRAY,
    PARSE_RES_INFO,
    PARSE_CONFIG_ITEM,
    STATIC_PARSER_COUNT
};

void FuzzStaticParsers(uint8_t control, std::vector<uint8_t> &input)
{
    const uint8_t parserType = control % STATIC_PARSER_COUNT;
    uint32_t offset = 0;
    switch (parserType) {
        case PARSE_STRING: {
            std::string stringValue;
            if (HapParserV2::ParseString(offset, stringValue, input.size(), input.data()) != OK) {
                return;
            }
            break;
        }
        case PARSE_STRING_ARRAY: {
            std::vector<std::string> arrayValue;
            if (HapParserV2::ParseStringArray(offset, arrayValue, input.size(), input.data()) != OK) {
                return;
            }
            break;
        }
        case PARSE_RES_INFO: {
            ResInfo resInfo;
            if (HapParserV2::ParseResInfo(offset, resInfo, input.size(), input.data()) != OK) {
                return;
            }
            break;
        }
        case PARSE_CONFIG_ITEM: {
            ConfigItem configItem;
            if (HapParserV2::ParseConfigItem(offset, configItem, input.size(), input.data()) != OK) {
                return;
            }
            break;
        }
        default:
            return;
    }
}

void ConsumeIdValues(const std::shared_ptr<IdValues> &idValues)
{
    if (idValues == nullptr) {
        return;
    }
    size_t valueCount = 0;
    for (const auto &value : idValues->GetLimitPathsConst()) {
        if (value != nullptr) {
            std::shared_ptr<IdItem> idItem = value->GetIdItem();
            if (idItem != nullptr) {
                idItem.reset();
            }
        }
        ++valueCount;
        if (valueCount >= MAX_VALUES_PER_RESOURCE) {
            break;
        }
    }
}

void ConsumeLazyResources(const std::shared_ptr<HapResource> &resource)
{
    const auto mapping = resource->BuildNameTypeIdMapping();
    size_t resourceCount = 0;
    bool queryById = true;
    for (const auto &nameItem : mapping) {
        for (const auto &typeItem : nameItem.second) {
            if (queryById) {
                ConsumeIdValues(resource->GetIdValues(typeItem.second));
            } else {
                ConsumeIdValues(resource->GetIdValuesByName(nameItem.first, typeItem.first));
            }
            queryById = !queryById;
            ++resourceCount;
            if (resourceCount >= MAX_LAZY_RESOURCES_PER_INPUT) {
                return;
            }
        }
    }
}

void HapParserV2FuzzTest(uint8_t control, std::vector<uint8_t> &input)
{
    FuzzStaticParsers(control, input);

    std::string path;
    if (!Fuzz::CreateIndexFuzzFile(input.data(), input.size(), path)) {
        return;
    }
    {
        HapParserV2 parser;
        if (parser.Init(path.c_str())) {
            const bool isSystem = (control & SYSTEM_RESOURCE_FLAG) != 0;
            const bool isOverlay = (control & OVERLAY_RESOURCE_FLAG) != 0;
            std::shared_ptr<HapResource> resource = parser.GetHapResource(path.c_str(), isSystem, isOverlay);
            if (resource != nullptr) {
                ConsumeLazyResources(resource);
            }
        }
    }
    Fuzz::RemoveFuzzFile(path);
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (data == nullptr || size > OHOS::Global::Resource::Fuzz::MAX_FUZZ_TEXT_INPUT_SIZE) {
        return 0;
    }
    FuzzedDataProvider fdp(data, size);
    const std::vector<uint8_t> encodedInput = fdp.ConsumeRemainingBytes<uint8_t>();
    std::vector<uint8_t> normalizedInput;
    if (!OHOS::Global::Resource::Fuzz::NormalizeCorpusInput(encodedInput, normalizedInput)) {
        return 0;
    }
    FuzzedDataProvider decodedFdp(normalizedInput.data(), normalizedInput.size());
    const std::vector<uint8_t> controlBytes = decodedFdp.ConsumeBytes<uint8_t>(CONTROL_HEADER_SIZE);
    if (controlBytes.size() != CONTROL_HEADER_SIZE) {
        return 0;
    }
    const uint8_t control = controlBytes.front();
    std::vector<uint8_t> input = decodedFdp.ConsumeRemainingBytes<uint8_t>();
    HapParserV2FuzzTest(control, input);
    return 0;
}
