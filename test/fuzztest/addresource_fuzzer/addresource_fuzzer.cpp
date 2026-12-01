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

#include "index_fuzz_util.h"
#include "resource_manager.h"

namespace {
constexpr uint8_t HAP_INPUT_FLAG = 0x01;
constexpr uint8_t SELECT_STRING_FLAG = 0x02;
constexpr uint8_t RAW_HAP_INPUT_FLAG = 0x04;
constexpr uint8_t FORCE_RELOAD_FLAG = 0x08;
constexpr uint8_t OVERLAY_OVERLOAD_FLAG = 0x10;
constexpr uint8_t WITH_OVERLAY_FLAG = 0x20;
constexpr uint32_t TEST_RESOURCE_ID = 0x01000000;
constexpr size_t CONTROL_HEADER_SIZE = 1;
constexpr size_t FUZZ_INPUT_PART_COUNT = 2;

void QueryLoadedResource(OHOS::Global::Resource::ResourceManager &resourceManager)
{
    using OHOS::Global::Resource::SUCCESS;
    std::string stringValue;
    if (resourceManager.GetStringById(TEST_RESOURCE_ID, stringValue) != SUCCESS) {
        return;
    }

    std::vector<std::string> arrayValue;
    if (resourceManager.GetStringArrayById(TEST_RESOURCE_ID, arrayValue) != SUCCESS) {
        return;
    }
}

bool CreateInputFile(uint8_t control, const std::vector<uint8_t> &input, std::string &path)
{
    using namespace OHOS::Global::Resource;
    if ((control & RAW_HAP_INPUT_FLAG) != 0) {
        return Fuzz::CreateRawHapFuzzFile(input.data(), input.size(), path);
    }
    if ((control & HAP_INPUT_FLAG) != 0) {
        return Fuzz::CreateHapFuzzFile(input.data(), input.size(), path);
    }
    return Fuzz::CreateIndexFuzzFile(input.data(), input.size(), path);
}

void AddResourceFuzzTest(uint8_t control, const std::vector<uint8_t> &indexData,
    const std::vector<uint8_t> &overlayData)
{
    using namespace OHOS::Global::Resource;
    const bool useOverlayOverload = (control & OVERLAY_OVERLOAD_FLAG) != 0;
    const bool hasOverlay = useOverlayOverload && (control & WITH_OVERLAY_FLAG) != 0;

    std::string path;
    if (!CreateInputFile(control, indexData, path)) {
        return;
    }

    std::string overlayPath;
    if (hasOverlay && !CreateInputFile(control, overlayData, overlayPath)) {
        Fuzz::RemoveFuzzFile(path);
        return;
    }

    {
        std::unique_ptr<ResourceManager> resourceManager(CreateResourceManager());
        if (resourceManager != nullptr) {
            bool added = false;
            if (useOverlayOverload) {
                std::vector<std::string> overlayPaths;
                if (hasOverlay) {
                    overlayPaths.push_back(overlayPath);
                }
                added = resourceManager->AddResource(path, overlayPaths);
            } else {
                const uint32_t selectedTypes = (control & SELECT_STRING_FLAG) != 0 ? SELECT_STRING : SELECT_ALL;
                const bool forceReload = (control & FORCE_RELOAD_FLAG) != 0;
                added = resourceManager->AddResource(path.c_str(), selectedTypes, forceReload);
            }
            if (added) {
                // Keep lazy parsing bounded and leave cleanup to the outer scope.
                QueryLoadedResource(*resourceManager);
            }
        }
    }
    Fuzz::RemoveFuzzFile(overlayPath);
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

    const bool splitInput = (control & OVERLAY_OVERLOAD_FLAG) != 0 && (control & WITH_OVERLAY_FLAG) != 0;
    std::vector<uint8_t> overlayData;
    std::vector<uint8_t> indexData;
    if (splitInput) {
        const size_t targetSize = decodedFdp.remaining_bytes() / FUZZ_INPUT_PART_COUNT;
        indexData = decodedFdp.ConsumeBytes<uint8_t>(targetSize);
        overlayData = decodedFdp.ConsumeRemainingBytes<uint8_t>();
        if (indexData.empty() || overlayData.empty()) {
            return 0;
        }
    } else {
        indexData = decodedFdp.ConsumeRemainingBytes<uint8_t>();
    }
    AddResourceFuzzTest(control, indexData, overlayData);
    return 0;
}
