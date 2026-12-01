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

#include "hap_parser_v1.h"
#include "index_fuzz_util.h"

namespace {
constexpr bool LOAD_ALL_QUALIFIERS = true;
constexpr bool IS_SYSTEM_RESOURCE = false;
constexpr bool IS_OVERLAY_RESOURCE = false;

void HapParserV1FuzzTest(const std::vector<uint8_t> &input)
{
    using namespace OHOS::Global::Resource;
    std::string path;
    if (!Fuzz::CreateIndexFuzzFile(input.data(), input.size(), path)) {
        return;
    }

    {
        std::shared_ptr<ResConfigImpl> defaultConfig;
        // Load all qualifiers so that parsing coverage does not depend on the host
        // device configuration.
        HapParserV1 parser(defaultConfig, SELECT_ALL, LOAD_ALL_QUALIFIERS);
        if (parser.Init(path.c_str())) {
            std::shared_ptr<HapResource> resource =
                parser.GetHapResource(path.c_str(), IS_SYSTEM_RESOURCE, IS_OVERLAY_RESOURCE);
            if (resource != nullptr) {
                resource.reset();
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
    const std::vector<uint8_t> input = decodedFdp.ConsumeRemainingBytes<uint8_t>();
    HapParserV1FuzzTest(input);
    return 0;
}
