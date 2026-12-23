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

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include <fuzzer/FuzzedDataProvider.h>

#include "resmgr_fuzzer.h"

#include "index_fuzz_util.h"
#include "locale_matcher.h"
#include "ohresmgr.h"
#include "raw_dir.h"
#include "raw_file.h"
#include "raw_file_manager.h"
#include "res_config.h"
#include "res_config_impl.h"
#include "res_locale.h"
#include "resource_manager.h"
#include "resource_manager_ext_mgr.h"
#include "system_resource_manager.h"
#include "theme_pack_config.h"
#include "theme_pack_manager.h"
#include "theme_pack_resource.h"
#include "theme_skin_ref.h"
#include "utils/common.h"
#include "utils/psue_manager.h"
#include "utils/utils.h"

namespace ResMgr = OHOS::Global::Resource;

struct NativeResourceManager {
    std::shared_ptr<ResMgr::ResourceManager> resManager;
};

namespace {
using namespace OHOS::Global::Resource;

// Decoded layout: version byte, operation byte, text bytes, then a little-endian uint32_t value.
constexpr size_t CONTROL_HEADER_SIZE = 2;
constexpr size_t VERSION_CONTROL_INDEX = 0;
constexpr size_t OPERATION_CONTROL_INDEX = 1;
constexpr size_t VERSION_COUNT = 2;
constexpr size_t ENCODED_SCRIPT_LENGTH = 4;
constexpr size_t MIN_ENCODE_LANGUAGE_LENGTH = 3;
constexpr size_t MAX_INPUT_TEXT_LENGTH = 64;
constexpr uint32_t MAX_QUANTITY = 102;
constexpr uint32_t MAX_DENSITY = 641;
constexpr uint32_t MAX_MCC_MNC = 1000;
constexpr uint32_t PSUE_LEVEL_COUNT = 4;
constexpr uint32_t NORMAL_ICON_TYPE = 0;
constexpr size_t RAW_FILE_BUFFER_SIZE = 32;
constexpr int64_t RAW_FILE_READ_LENGTH = 4;
constexpr int64_t INVALID_READ_LENGTH = -1;
constexpr int MAX_RAW_DIR_ENTRIES = 16;
constexpr int INVALID_RAW_INDEX = -1;
constexpr int32_t THEME_USER_ID = 100;
constexpr mode_t THEME_DIR_MODE = 0700;
const std::string THEME_TEST_ROOT = "/data/test/resmgr_index_fuzz/resmgr_theme";
const std::string THEME_BUNDLE_NAME = "ohos.global.test.all";
const std::string THEME_MODULE_NAME = "entry";

struct ResultStats {
    uint64_t succeeded = 0;
    uint64_t failed = 0;
};
ResultStats g_resultStats;

void RecordResult(RState state)
{
    if (state == ResMgr::SUCCESS) {
        ++g_resultStats.succeeded;
    } else {
        ++g_resultStats.failed;
    }
}

void RecordResult(bool success)
{
    if (success) {
        ++g_resultStats.succeeded;
    } else {
        ++g_resultStats.failed;
    }
}

void RecordValue(uint64_t value)
{
    RecordResult(value != 0);
}

void RecordResult(ResourceManager_ErrorCode state)
{
    RecordResult(state == ::SUCCESS);
}

void RecordNativeString(ResourceManager_ErrorCode state, char *&value)
{
    RecordResult(state);
    if (value != nullptr) {
        free(value);
        value = nullptr;
    }
}

void RecordNativeMedia(ResourceManager_ErrorCode state, uint8_t *&value)
{
    RecordResult(state);
    if (value != nullptr) {
        free(value);
        value = nullptr;
    }
}

void RecordNativeArray(ResourceManager_ErrorCode state, char **value, uint32_t length)
{
    RecordResult(state);
    if (value != nullptr) {
        RecordResult(OH_ResourceManager_ReleaseStringArray(&value, length));
    }
}

NativeResourceManager CreateNativeManager(ResourceManager &manager)
{
    // Match the native UT wrapper: the caller retains ownership until every native handle is closed.
    std::shared_ptr<ResourceManager> nonOwningManager(&manager, [](ResourceManager *) {});
    return NativeResourceManager{nonOwningManager};
}

// Fixtures are process-scoped, while mutable ResourceManager instances are created afresh for each input.
struct ResourceContext {
    std::string v1Path;
    std::string v2Path;
    std::string overlayV1Path;
    std::string overlayV2Path;
    std::vector<std::string> themeFiles;
    std::vector<std::string> themeDirectories;
    bool initialized = false;

    ~ResourceContext()
    {
        for (const std::string &path : themeFiles) {
            Fuzz::RemoveFuzzFile(path);
        }
        for (auto it = themeDirectories.rbegin(); it != themeDirectories.rend(); ++it) {
            if (rmdir(it->c_str()) != 0 && errno != ENOENT) {
                perror("Failed to remove theme fixture directory");
            }
        }
        Fuzz::RemoveFuzzFile(overlayV1Path);
        Fuzz::RemoveFuzzFile(overlayV2Path);
        Fuzz::RemoveFuzzFile(v1Path);
        Fuzz::RemoveFuzzFile(v2Path);
    }
};

bool ReadFixture(const std::string &name, std::vector<uint8_t> &decoded)
{
    const std::vector<std::string> fixturePaths = {
        "/data/test/fixtures/fixtures/" + name,
        "/data/test/fixtures/" + name,
        "fixtures/" + name,
    };
    std::string fixturePath;
    for (const std::string &candidate : fixturePaths) {
        if (Utils::IsFileExist(candidate)) {
            fixturePath = candidate;
            break;
        }
    }
    if (fixturePath.empty()) {
        fprintf(stderr, "ResmgrFuzzTest: fixture not found: %s\n", name.c_str());
        return false;
    }
    std::ifstream input(fixturePath, std::ios::binary);
    if (!input.good()) {
        fprintf(stderr, "ResmgrFuzzTest: fixture open failed: %s\n", fixturePath.c_str());
        return false;
    }
    std::vector<uint8_t> encoded((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const bool decodedResult = Fuzz::NormalizeCorpusInput(encoded, decoded);
    if (!decodedResult) {
        fprintf(stderr, "ResmgrFuzzTest: fixture decode failed: %s\n", fixturePath.c_str());
    }
    return decodedResult;
}

bool LoadFixture(const std::string &name, std::string &path)
{
    std::vector<uint8_t> decoded;
    if (!ReadFixture(name, decoded)) {
        return false;
    }
    return Fuzz::CreateRawHapFuzzFile(decoded.data(), decoded.size(), path);
}

bool CreateThemeDirectory(ResourceContext &context, const std::string &relativePath)
{
    const std::string path = relativePath.empty() ? THEME_TEST_ROOT : THEME_TEST_ROOT + "/" + relativePath;
    if (mkdir(path.c_str(), THEME_DIR_MODE) != 0 && errno != EEXIST) {
        RecordResult(false);
        return false;
    }
    context.themeDirectories.push_back(path);
    RecordResult(true);
    return true;
}

bool CreateThemeFile(ResourceContext &context, const std::string &fixtureName, const std::string &relativePath)
{
    std::vector<uint8_t> decoded;
    if (!ReadFixture(fixtureName, decoded)) {
        return false;
    }
    const std::string path = THEME_TEST_ROOT + "/" + relativePath;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output.good()) {
        RecordResult(false);
        return false;
    }
    context.themeFiles.push_back(path);
    if (!decoded.empty()) {
        output.write(reinterpret_cast<const char *>(decoded.data()), static_cast<std::streamsize>(decoded.size()));
    }
    output.close();
    const bool success = output.good();
    RecordResult(success);
    return success;
}

bool InitializeThemeFixtures(ResourceContext &context)
{
    const std::vector<std::string> directories = {
        "",
        "skin",
        "skin/ohos.global.test.all",
        "skin/ohos.global.test.all/entry",
        "skin/ohos.global.test.all/entry/base",
        "skin/ohos.global.test.all/entry/base/element",
        "skin/ohos.global.test.all/entry/base/media",
        "icons",
        "icons/ohos.global.test.all",
        "icons/ohos.global.test.all/entry",
        "icons/ohos.global.test.all/entry/ohos.global.test.all.EntryAbility",
        "icons/other_icons",
        "icons/dynamic_icons",
        "icons/dynamic_icons/ohos.global.test.all",
    };
    for (const std::string &directory : directories) {
        if (!CreateThemeDirectory(context, directory)) {
            return false;
        }
    }

    const std::vector<std::pair<std::string, std::string>> files = {
        {"theme_pattern_json", "skin/ohos.global.test.all/entry/base/element/pattern.json"},
        {"theme_missing_value_json", "skin/ohos.global.test.all/entry/base/element/missing_value.json"},
        {"theme_foreground_png", "skin/ohos.global.test.all/entry/base/media/foreground.png"},
        {"theme_foreground_png", "icons/ohos.global.test.all/entry/foreground.png"},
        {"theme_background_png", "icons/ohos.global.test.all/entry/background.png"},
        {"theme_foreground_png",
            "icons/ohos.global.test.all/entry/ohos.global.test.all.EntryAbility/foreground.png"},
        {"theme_foreground_png", "icons/other_icons/other.png"},
        {"theme_foreground_png", "icons/dynamic_icons/ohos.global.test.all/dynamic_only.png"},
    };
    for (const auto &file : files) {
        if (!CreateThemeFile(context, file.first, file.second)) {
            return false;
        }
    }
    return true;
}

void RunSystemExtensionOperations(const std::string &inputText, uint32_t fuzzId);

std::shared_ptr<ResourceManager> CreateLoadedManager(const std::string &path)
{
    ResConfigImpl config;
    if (config.SetLocaleInfo("en", nullptr, "US") != ResMgr::SUCCESS) {
        return nullptr;
    }
    config.SetDeviceType(DEVICE_PHONE);
    config.SetColorMode(ResMgr::LIGHT);
    config.SetDirection(ResMgr::DIRECTION_VERTICAL);
    std::shared_ptr<ResourceManager> manager(CreateResourceManager(false));
    if (manager == nullptr) {
        return nullptr;
    }
    manager->bundleInfo = std::make_pair(THEME_BUNDLE_NAME, THEME_MODULE_NAME);
    manager->userId = THEME_USER_ID;
    if (!manager->AddResource(path.c_str())) {
        return nullptr;
    }
    if (manager->UpdateResConfig(config) != ResMgr::SUCCESS) {
        return nullptr;
    }
    return manager;
}

bool InitializeContext(ResourceContext &context)
{
    if (!LoadFixture("all_hap", context.v1Path) ||
        !LoadFixture("new_module_hap", context.v2Path) ||
        !LoadFixture("overlay_v1_hap", context.overlayV1Path) ||
        !LoadFixture("overlay_v2_hap", context.overlayV2Path) ||
        !InitializeThemeFixtures(context)) {
        return false;
    }

    std::shared_ptr<ResourceManager> v1 = CreateLoadedManager(context.v1Path);
    std::shared_ptr<ResourceManager> v2 = CreateLoadedManager(context.v2Path);
    context.initialized = v1 != nullptr && v2 != nullptr;
    if (context.initialized) {
        RunSystemExtensionOperations("no_such_extension", 0);
    }
    return context.initialized;
}

ResourceContext &GetResourceContext()
{
    static ResourceContext context;
    static bool attempted = false;
    if (!attempted) {
        context.initialized = InitializeContext(context);
        const char *state = context.initialized ? "succeeded" : "failed";
        fprintf(stderr, "ResmgrFuzzTest: fixture initialization %s\n", state);
        attempted = true;
    }
    return context;
}

uint32_t ResolveId(ResourceManager &manager, const char *typeName, uint32_t fallback)
{
    uint32_t id = fallback;
    if (manager.GetResId(typeName, id) != ResMgr::SUCCESS) {
        return fallback;
    }
    return id;
}

void RunStringOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId)
{
    uint32_t id = ResolveId(manager, "app.string.app_name", fuzzId);
    std::string output;
    RecordResult(manager.GetStringById(id, output));
    RecordResult(manager.GetStringByName("app_name", output));
    RecordResult(manager.GetStringByName(inputText.c_str(), output));

    std::vector<std::tuple<ResourceManager::NapiValueType, std::string>> params;
    params.emplace_back(ResourceManager::NapiValueType::NAPI_STRING, inputText);
    RecordResult(manager.GetStringFormatById(id, output, params));
    RecordResult(manager.GetStringFormatByName("app_name", output, params));

    uint32_t nativeId = 0;
    RState nativeState = manager.GetResId("app.string.app_name", nativeId);
    RecordResult(nativeState);
    if (nativeState == ResMgr::SUCCESS) {
        NativeResourceManager nativeManager = CreateNativeManager(manager);
        char *nativeOutput = nullptr;
        RecordNativeString(OH_ResourceManager_GetString(&nativeManager, nativeId, &nativeOutput), nativeOutput);
        RecordNativeString(OH_ResourceManager_GetStringByName(&nativeManager, "app_name", &nativeOutput),
            nativeOutput);
    }
}

void RunArrayPatternOperations(ResourceManager &manager, uint32_t fuzzId)
{
    uint32_t arrayId = ResolveId(manager, "app.strarray.size", fuzzId);
    uint32_t patternId = ResolveId(manager, "app.pattern.child", fuzzId);
    std::vector<std::string> arrayValue;
    std::map<std::string, std::string> patternValue;
    std::map<std::string, ResourceManager::ResData> dataValue;
    RecordResult(manager.GetStringArrayById(arrayId, arrayValue));
    RecordResult(manager.GetStringArrayByName("size", arrayValue));
    RecordResult(manager.GetPatternById(patternId, patternValue));
    RecordResult(manager.GetPatternByName("child", patternValue));
    RecordResult(manager.GetPatternDataById(patternId, dataValue));
    RecordResult(manager.GetPatternDataByName("child", dataValue));

    NativeResourceManager nativeManager = CreateNativeManager(manager);
    char **nativeArray = nullptr;
    uint32_t nativeLength = 0;
    RecordNativeArray(OH_ResourceManager_GetStringArray(&nativeManager, arrayId, &nativeArray, &nativeLength),
        nativeArray, nativeLength);
    RecordNativeArray(OH_ResourceManager_GetStringArrayByName(&nativeManager, "size", &nativeArray, &nativeLength),
        nativeArray, nativeLength);
}

void RunPluralThemeOperations(ResourceManager &manager, uint32_t fuzzId)
{
    uint32_t pluralId = ResolveId(manager, "app.plural.eat_apple", fuzzId);
    uint32_t themeId = ResolveId(manager, "app.theme.app_theme", fuzzId);
    int quantity = static_cast<int>(fuzzId % MAX_QUANTITY);
    std::string output;
    std::map<std::string, std::string> themeValue;
    std::map<std::string, ResourceManager::ResData> dataValue;
    RecordResult(manager.GetPluralStringById(pluralId, quantity, output));
    RecordResult(manager.GetPluralStringByName("eat_apple", quantity, output));
    RecordResult(manager.GetThemeById(themeId, themeValue));
    RecordResult(manager.GetThemeByName("app_theme", themeValue));
    RecordResult(manager.GetThemeDataById(themeId, dataValue));
    RecordResult(manager.GetThemeDataByName("app_theme", dataValue));

    ResourceManager::Quantity quantityValue;
    quantityValue.isInteger = true;
    quantityValue.intValue = quantity;
    std::vector<std::tuple<ResourceManager::NapiValueType, std::string>> params;
    RecordResult(manager.GetFormatPluralStringById(output, pluralId, quantityValue, params));
    RecordResult(manager.GetFormatPluralStringByName(output, "eat_apple", quantityValue, params));

    uint32_t nativePluralId = 0;
    RState nativeState = manager.GetResId("app.plural.eat_apple", nativePluralId);
    RecordResult(nativeState);
    if (nativeState == ResMgr::SUCCESS) {
        NativeResourceManager nativeManager = CreateNativeManager(manager);
        char *nativeOutput = nullptr;
        RecordNativeString(OH_ResourceManager_GetPluralString(&nativeManager, nativePluralId, quantity,
            &nativeOutput), nativeOutput);
        RecordNativeString(OH_ResourceManager_GetPluralStringByName(&nativeManager, "eat_apple", quantity,
            &nativeOutput), nativeOutput);
        RecordNativeString(OH_ResourceManager_GetIntPluralString(&nativeManager, nativePluralId, quantity,
            &nativeOutput, quantity), nativeOutput);
        RecordNativeString(OH_ResourceManager_GetIntPluralStringByName(&nativeManager, "eat_apple", quantity,
            &nativeOutput, quantity), nativeOutput);
        RecordNativeString(OH_ResourceManager_GetDoublePluralString(&nativeManager, nativePluralId,
            static_cast<double>(quantity), &nativeOutput, quantity), nativeOutput);
        RecordNativeString(OH_ResourceManager_GetDoublePluralStringByName(&nativeManager, "eat_apple",
            static_cast<double>(quantity), &nativeOutput, quantity), nativeOutput);
    }
}

void RunNumericOperations(ResourceManager &manager, uint32_t fuzzId)
{
    uint32_t booleanId = ResolveId(manager, "app.boolean.boolean_1", fuzzId);
    uint32_t integerId = ResolveId(manager, "app.integer.integer_1", fuzzId);
    uint32_t floatId = ResolveId(manager, "app.float.width_appBar_backButton_touchTarget", fuzzId);
    uint32_t intArrayId = ResolveId(manager, "app.intarray.intarray_1", fuzzId);
    uint32_t colorId = ResolveId(manager, "app.color.color_aboutPage_title_primary", fuzzId);
    uint32_t symbolId = ResolveId(manager, "app.symbol.test_symbol", fuzzId);
    bool booleanValue = false;
    int integerValue = 0;
    float floatValue = 0.0f;
    uint32_t colorValue = 0;
    uint32_t symbolValue = 0;
    std::string unit;
    std::vector<int> intArrayValue;
    RecordResult(manager.GetBooleanById(booleanId, booleanValue));
    RecordResult(manager.GetBooleanByName("boolean_1", booleanValue));
    RecordResult(manager.GetIntegerById(integerId, integerValue));
    RecordResult(manager.GetIntegerByName("integer_1", integerValue));
    RecordResult(manager.GetFloatById(floatId, floatValue, unit));
    RecordResult(manager.GetFloatByName("width_appBar_backButton_touchTarget", floatValue, unit));
    RecordResult(manager.GetIntArrayById(intArrayId, intArrayValue));
    RecordResult(manager.GetIntArrayByName("intarray_1", intArrayValue));
    RecordResult(manager.GetColorById(colorId, colorValue));
    RecordResult(manager.GetColorByName("color_aboutPage_title_primary", colorValue));
    RecordResult(manager.GetSymbolById(symbolId, symbolValue));
    RecordResult(manager.GetSymbolByName("test_symbol", symbolValue));

    NativeResourceManager nativeManager = CreateNativeManager(manager);
    RecordResult(OH_ResourceManager_GetInt(&nativeManager, integerId, &integerValue));
    RecordResult(OH_ResourceManager_GetIntByName(&nativeManager, "integer_1", &integerValue));
    RecordResult(OH_ResourceManager_GetFloat(&nativeManager, floatId, &floatValue));
    RecordResult(OH_ResourceManager_GetFloatByName(&nativeManager, "width_appBar_backButton_touchTarget",
        &floatValue));
    RecordResult(OH_ResourceManager_GetBool(&nativeManager, booleanId, &booleanValue));
    RecordResult(OH_ResourceManager_GetBoolByName(&nativeManager, "boolean_1", &booleanValue));
    RecordResult(OH_ResourceManager_GetColor(&nativeManager, colorId, &colorValue));
    RecordResult(OH_ResourceManager_GetColorByName(&nativeManager, "color_aboutPage_title_primary", &colorValue));
    RecordResult(OH_ResourceManager_GetSymbol(&nativeManager, symbolId, &symbolValue));
    RecordResult(OH_ResourceManager_GetSymbolByName(&nativeManager, "test_symbol", &symbolValue));
}

void RunMediaProfileOperations(ResourceManager &manager, uint32_t fuzzId)
{
    uint32_t mediaId = ResolveId(manager, "app.media.icon1", fuzzId);
    uint32_t profileId = ResolveId(manager, "app.profile.test_profile", fuzzId);
    uint32_t density = fuzzId % MAX_DENSITY;
    std::string output;
    std::unique_ptr<uint8_t[]> data;
    size_t length = 0;
    RecordResult(manager.GetMediaById(mediaId, output, density));
    RecordResult(manager.GetMediaByName("icon1", output, density));
    RecordResult(manager.GetMediaDataById(mediaId, length, data, density));
    RecordResult(manager.GetMediaDataByName("icon1", length, data, density));
    RecordResult(manager.GetMediaBase64DataById(mediaId, output, density));
    RecordResult(manager.GetMediaBase64DataByName("icon1", output, density));
    RecordResult(manager.GetProfileById(profileId, output));
    RecordResult(manager.GetProfileByName("test_profile", output));
    RecordResult(manager.GetProfileDataById(profileId, length, data));
    RecordResult(manager.GetProfileDataByName("test_profile", length, data));

    std::tuple<std::string, size_t, std::string> drawableInfo;
    RecordResult(manager.GetDrawableInfoById(mediaId, drawableInfo, data, NORMAL_ICON_TYPE, density));
    RecordResult(manager.GetDrawableInfoByName("icon1", drawableInfo, data, NORMAL_ICON_TYPE, density));

    NativeResourceManager nativeManager = CreateNativeManager(manager);
    uint8_t *nativeData = nullptr;
    uint64_t nativeLength = 0;
    char *nativeBase64 = nullptr;
    RecordNativeMedia(OH_ResourceManager_GetMediaData(&nativeManager, mediaId, &nativeData, &nativeLength, density),
        nativeData);
    RecordNativeMedia(OH_ResourceManager_GetMedia(&nativeManager, mediaId, &nativeData, &nativeLength, density),
        nativeData);
    RecordNativeMedia(OH_ResourceManager_GetMediaDataByName(&nativeManager, "icon1", &nativeData, &nativeLength,
        density), nativeData);
    RecordNativeMedia(OH_ResourceManager_GetMediaByName(&nativeManager, "icon1", &nativeData, &nativeLength, density),
        nativeData);
    RecordNativeString(OH_ResourceManager_GetMediaBase64Data(&nativeManager, mediaId, &nativeBase64, &nativeLength,
        density), nativeBase64);
    RecordNativeString(OH_ResourceManager_GetMediaBase64(&nativeManager, mediaId, &nativeBase64, &nativeLength,
        density), nativeBase64);
    RecordNativeString(OH_ResourceManager_GetMediaBase64DataByName(&nativeManager, "icon1", &nativeBase64,
        &nativeLength, density), nativeBase64);
    RecordNativeString(OH_ResourceManager_GetMediaBase64ByName(&nativeManager, "icon1", &nativeBase64,
        &nativeLength, density), nativeBase64);
}

void RunNativeRawDirOperations(const NativeResourceManager &nativeManager, const std::string &inputText)
{
    RawDir *rawDir = OH_ResourceManager_OpenRawDir(&nativeManager, "");
    RecordResult(rawDir != nullptr);
    if (rawDir != nullptr) {
        int count = OH_ResourceManager_GetRawFileCount(rawDir);
        RecordValue(static_cast<uint64_t>(count));
        for (int index = 0; index < count && index < MAX_RAW_DIR_ENTRIES; ++index) {
            RecordResult(OH_ResourceManager_GetRawFileName(rawDir, index) != nullptr);
        }
        RecordResult(OH_ResourceManager_GetRawFileName(rawDir, INVALID_RAW_INDEX) == nullptr);
        RecordResult(OH_ResourceManager_GetRawFileName(rawDir, count) == nullptr);
        OH_ResourceManager_CloseRawDir(rawDir);
    }

    RawDir *fuzzDir = OH_ResourceManager_OpenRawDir(&nativeManager, inputText.c_str());
    RecordResult(fuzzDir != nullptr);
    if (fuzzDir != nullptr) {
        OH_ResourceManager_CloseRawDir(fuzzDir);
    }
    RecordResult(OH_ResourceManager_OpenRawDir(nullptr, "") == nullptr);
    OH_ResourceManager_CloseRawDir(nullptr);
}

void RunNativeRawFileOperations(const NativeResourceManager &nativeManager, const std::string &inputText)
{
    RawFile *rawFile = OH_ResourceManager_OpenRawFile(&nativeManager, "test_rawfile.txt");
    RecordResult(rawFile != nullptr);
    if (rawFile != nullptr) {
        RecordValue(static_cast<uint64_t>(OH_ResourceManager_GetRawFileSize(rawFile)));
        std::vector<char> buffer(RAW_FILE_BUFFER_SIZE, 0);
        RecordResult(OH_ResourceManager_ReadRawFile(rawFile, nullptr, buffer.size()) == 0);
        RecordResult(OH_ResourceManager_ReadRawFile(rawFile, buffer.data(), buffer.size()) > 0);
        RecordResult(OH_ResourceManager_SeekRawFile(rawFile, 0, SEEK_SET) == 0);
        RecordResult(OH_ResourceManager_GetRawFileOffset(rawFile) == 0);
        RecordValue(static_cast<uint64_t>(OH_ResourceManager_GetRawFileRemainingLength(rawFile)));

        RawFileDescriptor descriptor = {};
        bool result = OH_ResourceManager_GetRawFileDescriptorData(rawFile, &descriptor);
        RecordResult(result);
        if (result) {
            RecordResult(OH_ResourceManager_ReleaseRawFileDescriptorData(&descriptor));
        }
        RawFileDescriptor legacyDescriptor = {};
        result = OH_ResourceManager_GetRawFileDescriptor(rawFile, legacyDescriptor);
        RecordResult(result);
        if (result) {
            RecordResult(OH_ResourceManager_ReleaseRawFileDescriptor(legacyDescriptor));
        }
        OH_ResourceManager_CloseRawFile(rawFile);
    }

    RawFile *fuzzFile = OH_ResourceManager_OpenRawFile(&nativeManager, inputText.c_str());
    RecordResult(fuzzFile != nullptr);
    if (fuzzFile != nullptr) {
        OH_ResourceManager_CloseRawFile(fuzzFile);
    }
    OH_ResourceManager_CloseRawFile(nullptr);
}

void RunNativeRawFile64Operations(const NativeResourceManager &nativeManager, const std::string &inputText)
{
    RawFile64 *rawFile = OH_ResourceManager_OpenRawFile64(&nativeManager, "test_rawfile.txt");
    RecordResult(rawFile != nullptr);
    if (rawFile != nullptr) {
        RecordValue(static_cast<uint64_t>(OH_ResourceManager_GetRawFileSize64(rawFile)));
        std::vector<char> buffer(RAW_FILE_BUFFER_SIZE, 0);
        RecordResult(OH_ResourceManager_ReadRawFile64(rawFile, buffer.data(), INVALID_READ_LENGTH) == 0);
        RecordResult(OH_ResourceManager_ReadRawFile64(rawFile, buffer.data(), RAW_FILE_READ_LENGTH) > 0);
        RecordValue(static_cast<uint64_t>(OH_ResourceManager_GetRawFileOffset64(rawFile)));
        RecordValue(static_cast<uint64_t>(OH_ResourceManager_GetRawFileRemainingLength64(rawFile)));
        RecordResult(OH_ResourceManager_SeekRawFile64(rawFile, 0, SEEK_SET) == 0);
        RawFileDescriptor64 descriptor = {};
        bool result = OH_ResourceManager_GetRawFileDescriptor64(rawFile, &descriptor);
        RecordResult(result);
        if (result) {
            RecordResult(OH_ResourceManager_ReleaseRawFileDescriptor64(&descriptor));
        }
        OH_ResourceManager_CloseRawFile64(rawFile);
    }

    RawFile64 *fuzzFile = OH_ResourceManager_OpenRawFile64(&nativeManager, inputText.c_str());
    RecordResult(fuzzFile != nullptr);
    if (fuzzFile != nullptr) {
        OH_ResourceManager_CloseRawFile64(fuzzFile);
    }
    OH_ResourceManager_CloseRawFile64(nullptr);
}

void RunRawFileOperations(ResourceManager &manager, const std::string &inputText)
{
    size_t length = 0;
    std::unique_ptr<uint8_t[]> data;
    ResourceManager::RawFileDescriptor descriptor = {};
    std::string output;
    std::vector<std::string> fileList;
    bool isDirectory = false;
    RecordResult(manager.GetRawFileFromHap("test_rawfile.txt", length, data));
    RecordResult(manager.GetRawFileFromHap(inputText.c_str(), length, data));
    RecordResult(manager.GetRawFileDescriptorFromHap("test_rawfile.txt", descriptor));
    RecordResult(manager.CloseRawFileDescriptor("test_rawfile.txt"));
    RState state = manager.GetRawFdNdkFromHap("test_rawfile.txt", descriptor);
    RecordResult(state);
    if (state == ResMgr::SUCCESS && descriptor.fd >= 0) {
        RecordResult(close(descriptor.fd) == 0);
        descriptor.fd = -1;
    }
    RecordResult(manager.GetRawFilePathByName("test_rawfile.txt", output));
    RecordResult(manager.IsRawDirFromHap(inputText, isDirectory));
    RecordResult(manager.GetRawFileList(inputText, fileList));

    NativeResourceManager nativeManager = CreateNativeManager(manager);
    RecordResult(OH_ResourceManager_IsRawDir(&nativeManager, inputText.c_str()));
    RunNativeRawDirOperations(nativeManager, inputText);
    RunNativeRawFileOperations(nativeManager, inputText);
    RunNativeRawFile64Operations(nativeManager, inputText);
    RecordResult(OH_ResourceManager_InitNativeResourceManager(nullptr, nullptr) == nullptr);
    OH_ResourceManager_ReleaseNativeResourceManager(nullptr);
    NativeResourceManager *heapManager = new (std::nothrow) NativeResourceManager{nativeManager.resManager};
    RecordResult(heapManager != nullptr);
    if (heapManager != nullptr) {
        OH_ResourceManager_ReleaseNativeResourceManager(heapManager);
    }
}

void RunResourceMetadataOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId,
    const std::string &hapPath)
{
    uint32_t id = fuzzId;
    RecordResult(manager.GetResId("app.string.app_name", id));
    RecordResult(manager.GetResId(inputText, id));
    std::string output;
    RecordResult(manager.GetResName(id, output));
    std::vector<std::string> locales;
    manager.GetLocales(locales, true);
    RecordValue(locales.size());
    RecordValue(manager.GetResourceLimitKeys());
    std::string hapPathCopy = hapPath;
    RecordResult(manager.IsLoadHap(hapPathCopy));
}

void PopulateResConfig(ResConfig &config, uint32_t fuzzId)
{
    RecordResult(config.SetLocaleInfo("zh", nullptr, "CN"));
    config.SetDeviceType(fuzzId % VERSION_COUNT == 0 ? DEVICE_PHONE : DEVICE_TABLET);
    config.SetDirection(fuzzId % VERSION_COUNT == 0 ? ResMgr::DIRECTION_VERTICAL : ResMgr::DIRECTION_HORIZONTAL);
    config.SetColorMode(fuzzId % VERSION_COUNT == 0 ? ResMgr::LIGHT : ResMgr::DARK);
    config.SetInputDevice(fuzzId % VERSION_COUNT == 0 ? INPUTDEVICE_NOT_SET : INPUTDEVICE_POINTINGDEVICE);
    config.SetScreenDensity(static_cast<float>(fuzzId % MAX_DENSITY));
    config.SetScreenDensityDpi(fuzzId % VERSION_COUNT == 0 ? SCREEN_DENSITY_LDPI : SCREEN_DENSITY_XLDPI);
    config.SetMcc(fuzzId % MAX_MCC_MNC);
    config.SetMnc(fuzzId % MAX_MCC_MNC);
    config.SetThemeId(fuzzId % VERSION_COUNT);
    config.SetThemeIcon(fuzzId % VERSION_COUNT);
    config.SetThemeSkin(fuzzId % VERSION_COUNT);
}

bool RunUpdateResConfigOperations(ResourceManager &manager, uint32_t fuzzId)
{
    std::unique_ptr<ResConfig> config(CreateResConfig());
    std::unique_ptr<ResConfig> defaultConfig(CreateDefaultResConfig());
    if (config == nullptr || defaultConfig == nullptr) {
        return false;
    }
    PopulateResConfig(*config, fuzzId);
    RecordResult(defaultConfig->Copy(*config, true));
    RecordResult(manager.UpdateResConfig(*defaultConfig));
    manager.GetResConfig(*config);
    uint32_t id = 0;
    RecordResult(manager.GetResId("app.string.app_name", id));
    RecordResult(manager.GetResConfigById(id, *config));
    RecordResult(manager.GetResConfigByName("app_name", ResType::STRING, *config));
    RecordValue(config->GetMcc());
    RecordValue(config->GetMnc());
    RecordValue(static_cast<uint32_t>(config->ConvertDensity(config->GetScreenDensity())));
    return true;
}

void RunNativeConfigurationOperations(ResourceManager &manager)
{
    NativeResourceManager nativeManager = CreateNativeManager(manager);
    char **nativeLocales = nullptr;
    uint32_t nativeLength = 0;
    RecordNativeArray(OH_ResourceManager_GetLocales(&nativeManager, &nativeLocales, &nativeLength, false),
        nativeLocales, nativeLength);
    ResourceManager_Configuration configuration = {};
    RecordResult(OH_ResourceManager_GetConfiguration(&nativeManager, &configuration));
    RecordResult(OH_ResourceManager_ReleaseConfiguration(&configuration));
    configuration = {};
    RecordResult(OH_ResourceManager_GetResourceConfiguration(&nativeManager, &configuration));
    RecordResult(OH_ResourceManager_ReleaseConfiguration(&configuration));
    RecordResult(OH_ResourceManager_ReleaseConfiguration(nullptr));
}

void RunResConfigOperations(const std::string &inputText, uint32_t fuzzId);

void RunMetadataConfigOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId,
    const std::string &hapPath)
{
    RunResourceMetadataOperations(manager, inputText, fuzzId, hapPath);
    if (!RunUpdateResConfigOperations(manager, fuzzId)) {
        return;
    }
    std::unique_ptr<ResConfig> fuzzConfig(CreateResConfig());
    if (fuzzConfig != nullptr) {
        RecordResult(fuzzConfig->SetLocaleInfo(inputText.c_str()));
        RecordResult(manager.UpdateResConfig(*fuzzConfig));
    }
    RunResConfigOperations(inputText, fuzzId);
    RunNativeConfigurationOperations(manager);
}

void PopulateConfigComparisonSet(const std::shared_ptr<ResConfigImpl> &current,
    const std::shared_ptr<ResConfigImpl> &other, const std::shared_ptr<ResConfigImpl> &request, uint32_t fuzzId)
{
    RecordResult(current->SetLocaleInfo("zh", "Hans", "CN"));
    RecordResult(other->SetLocaleInfo("en", "Latn", "US"));
    RecordResult(request->SetLocaleInfo("zh", nullptr, "CN"));
    current->SetDeviceType(DEVICE_PHONE);
    current->SetDirection(ResMgr::DIRECTION_HORIZONTAL);
    current->SetColorMode(ResMgr::DARK);
    current->SetMcc(fuzzId % MAX_MCC_MNC);
    current->SetMnc((fuzzId + 1) % MAX_MCC_MNC);
    current->SetScreenDensity(SCREEN_DENSITY_XXXLDPI);
    current->SetInputDevice(INPUTDEVICE_POINTINGDEVICE);
    current->SetAppColorMode(true);
    current->SetAppDarkRes(true);
    other->SetDeviceType(DEVICE_TABLET);
    other->SetDirection(ResMgr::DIRECTION_VERTICAL);
    other->SetColorMode(ResMgr::LIGHT);
    other->SetScreenDensity(SCREEN_DENSITY_XLDPI);
    request->SetDeviceType(DEVICE_PHONE);
    request->SetDirection(ResMgr::DIRECTION_HORIZONTAL);
    request->SetColorMode(ResMgr::DARK);
    request->SetMcc(fuzzId % MAX_MCC_MNC);
    request->SetMnc((fuzzId + 1) % MAX_MCC_MNC);
    request->SetScreenDensity(SCREEN_DENSITY_XXLDPI);
    request->SetInputDevice(INPUTDEVICE_POINTINGDEVICE);
    request->SetAppColorMode(true);
    request->SetAppDarkRes(true);
}

void RunConfigMatchOperations(const std::shared_ptr<ResConfigImpl> &current,
    const std::shared_ptr<ResConfigImpl> &other, const std::shared_ptr<ResConfigImpl> &request, uint32_t fuzzId)
{
    uint32_t density = fuzzId % MAX_DENSITY;
    RecordResult(current->IsMoreSuitable(other, request, density));
    RecordResult(other->IsMoreSuitable(current, request, density));
    RecordResult(current->Match(request, true));
    RecordResult(current->Match(request, false));
    RecordResult(other->Match(request, true));
    RecordResult(current->MatchLocal(*request));
}

void RunConfigCopyAndDisplayOperations(const std::shared_ptr<ResConfigImpl> &current,
    const std::shared_ptr<ResConfigImpl> &other, const std::string &inputText)
{
#ifdef SUPPORT_GRAPHICS
    icu::Locale preferredLocale("zh", "CN");
    RecordResult(current->SetPreferredLocaleInfo(preferredLocale));
#endif
    RecordResult(other->Copy(*current));
    RecordResult(other->CopyLocaleAndPreferredLocale(*current));
    current->CompleteScript();
    RecordResult(current->IsCompletedScript());
    RecordResult(current->isLocaleInfoSet());
    RecordValue(current->ToString().size());
    RecordValue(current->GetDeviceTypeStr().size());
    RecordValue(current->GetScreenDensityStr().size());
    RecordValue(ResConfigImpl::GetCurrentDeviceType().size());
    RecordValue(ResConfigImpl::GetAppSupportDeviceTypes().size());
    RecordResult(ResConfigImpl::ParseDeviceTypeStr(inputText) != DEVICE_NOT_SET);
    RecordResult(ResConfigImpl::ParseDeviceTypeStr("phone") == DEVICE_PHONE);
    RecordResult(current->GetAppColorMode());
    RecordResult(current->GetAppDarkRes());
    RecordValue(current->GetInputDevice());
    ResConfigImpl defaultConfig;
    RecordResult(defaultConfig.IsInvalidResConfig());
}

void RunConfigIcuOperations(const std::shared_ptr<ResConfigImpl> &current)
{
#ifdef SUPPORT_GRAPHICS
    icu::Locale locale("zh", "CN");
    RecordResult(current->SetLocaleInfo(locale));
    RecordResult(current->SetPreferredLocaleInfo(locale));
    RecordResult(current->GetLocaleInfo() != nullptr);
    RecordResult(current->GetPreferredLocaleInfo() != nullptr);
    RecordResult(current->GetResPreferredLocale() != nullptr);
#endif
}

void RunResConfigOperations(const std::string &inputText, uint32_t fuzzId)
{
    std::shared_ptr<ResConfigImpl> current = std::make_shared<ResConfigImpl>();
    std::shared_ptr<ResConfigImpl> other = std::make_shared<ResConfigImpl>();
    std::shared_ptr<ResConfigImpl> request = std::make_shared<ResConfigImpl>();
    if (current == nullptr || other == nullptr || request == nullptr) {
        return;
    }
    PopulateConfigComparisonSet(current, other, request, fuzzId);
    RunConfigMatchOperations(current, other, request, fuzzId);
    RunConfigCopyAndDisplayOperations(current, other, inputText);
    RunConfigIcuOperations(current);
}

void RunOverlayOperations(ResourceManager &manager, const std::string &inputText, const std::string &path,
    const std::string &overlayPath)
{
    RecordResult(manager.AddResource(inputText.c_str()));
    const std::vector<std::string> emptyOverlayPaths;
    RecordResult(manager.RemoveResource(inputText, emptyOverlayPaths));
    RecordResult(manager.AddAppOverlay(inputText));
    RecordResult(manager.RemoveAppOverlay(inputText));

    std::vector<std::string> overlayPaths = {overlayPath};
    RecordResult(manager.AddResource(path, overlayPaths));
    RecordResult(manager.AddResource(path, overlayPaths));
    RecordResult(manager.RemoveResource(path, overlayPaths));
    RecordResult(manager.AddAppOverlay(overlayPath));
    RecordResult(manager.RemoveAppOverlay(overlayPath));
    NativeResourceManager nativeManager = CreateNativeManager(manager);
    RecordResult(OH_ResourceManager_AddResource(&nativeManager, overlayPath.c_str()));
    RecordResult(OH_ResourceManager_RemoveResource(&nativeManager, overlayPath.c_str()));
    RecordResult(manager.AddPatchResource(path.c_str(), "testPatch"));
    RecordResult(manager.AddPatchResource(path.c_str(), ""));
    RecordResult(manager.AddPatchResource(nullptr, "testPatch"));
}

void RunOverrideOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId,
    const std::string &path)
{
    std::shared_ptr<ResConfigImpl> config = std::make_shared<ResConfigImpl>();
    if (config == nullptr) {
        return;
    }
    RecordResult(config->SetLocaleInfo("zh", nullptr, "CN"));
    config->SetMcc(fuzzId % MAX_MCC_MNC);
    config->SetMnc(fuzzId % MAX_MCC_MNC);
    config->SetDeviceType(DEVICE_PHONE);
    config->SetColorMode(ResMgr::DARK);
    std::shared_ptr<ResourceManager> overrideManager = manager.GetOverrideResourceManager(config);
    if (overrideManager != nullptr) {
        RecordResult(overrideManager->AddResource(path.c_str()));
    }
    RecordResult(manager.UpdateOverrideResConfig(*config));
    manager.GetOverrideResConfig(*config);
}

void RunScriptDecodingOperation(uint32_t fuzzId)
{
    std::string decodedScript(ENCODED_SCRIPT_LENGTH, '\0');
    Utils::DecodeScript(fuzzId, decodedScript.data());
    RecordValue(decodedScript.size());
}

void RunLocaleMatcherOperations(const std::string &inputText)
{
    RState state = ResMgr::SUCCESS;
    std::unique_ptr<ResLocale> current(ResLocale::BuildFromString(inputText.c_str(), DASH_SEP, state));
    std::unique_ptr<ResLocale> other(ResLocale::BuildFromParts("en", "Latn", "US", state));
    if (current != nullptr && other != nullptr) {
        RecordResult(LocaleMatcher::Normalize(current.get()));
        RecordResult(LocaleMatcher::Match(current.get(), other.get()));
        RecordValue(LocaleMatcher::IsMoreSuitable(current.get(), other.get(), other.get()));
        RecordValue(LocaleMatcher::IsMoreSpecificThan(current.get(), other.get()));
        ResLocale copied;
        RecordResult(copied.Copy(other.get()));
        RecordResult(copied.Copy(nullptr));
        RecordValue(Utils::StrLen(copied.GetLanguage()));
        RecordValue(Utils::StrLen(copied.GetScript()));
        RecordValue(Utils::StrLen(copied.GetRegion()));
    }
    RecordResult(LocaleMatcher::IsLanguageTag(inputText.c_str(), static_cast<int32_t>(inputText.size())));
    RecordResult(LocaleMatcher::IsScriptTag(inputText.c_str(), static_cast<int32_t>(inputText.size())));
    RecordResult(LocaleMatcher::IsRegionTag(inputText.c_str(), static_cast<int32_t>(inputText.size())));
    std::vector<std::string> candidates = {inputText, "en", "en-US", "zh-CN"};
    std::vector<std::string> sorted;
    FindAndSort(inputText, candidates, sorted);
    RecordValue(sorted.size());
}

void RunSysDefaultLocaleOperation(const std::string &inputText)
{
#ifdef SUPPORT_GRAPHICS
    RState state = ResMgr::SUCCESS;
    std::unique_ptr<icu::Locale> previousLocale;
    if (GetSysDefault() != nullptr) {
        previousLocale = std::make_unique<icu::Locale>(*GetSysDefault());
    }
    std::unique_ptr<icu::Locale> locale(BuildFromString(inputText.c_str(), DASH_SEP, state));
    // The public API cannot restore a null process default, so leave that initial state untouched.
    if (locale != nullptr && previousLocale != nullptr) {
        UpdateSysDefault(*locale, false);
        RecordResult(GetSysDefault() != nullptr);
    }
    if (previousLocale != nullptr) {
        UpdateSysDefault(*previousLocale, false);
    }
#endif
}

void RunStringUtilsConversionOperations(const std::string &inputText, uint32_t fuzzId)
{
    RecordResult(Utils::IsAlphaString(inputText.c_str(), static_cast<int32_t>(inputText.size())));
    RecordResult(Utils::IsNumericString(inputText.c_str(), static_cast<int32_t>(inputText.size())));
    RecordResult(Utils::IsStrEmpty(inputText.c_str()));
    RecordValue(Utils::StrLen(inputText.c_str()));
    RecordValue(Utils::EncodeLanguage(nullptr));
    RecordValue(Utils::EncodeRegion(nullptr));
    if (inputText.size() >= MIN_ENCODE_LANGUAGE_LENGTH) {
        RecordValue(Utils::EncodeLanguage(inputText.c_str()));
        RecordValue(Utils::EncodeRegion(inputText.c_str()));
        RecordValue(Utils::EncodeLocale(inputText.c_str(), nullptr, "US"));
    }
    RecordValue(Utils::EncodeScript(inputText.c_str()));
    int integerValue = 0;
    unsigned long unsignedValue = 0;
    double doubleValue = 0.0;
    uint32_t colorValue = 0;
    RecordResult(Utils::convertToInteger(inputText, integerValue));
    RecordResult(Utils::convertToUnsignedLong(inputText, unsignedValue));
    RecordResult(Utils::convertToDouble(inputText, doubleValue));
    RecordResult(Utils::ConvertColorToUInt32(inputText.c_str(), colorValue));
    RecordResult(Utils::endWithTail(inputText, ".hap"));
    RecordResult(Utils::ContainsTail(inputText, Utils::tailSet));
    RecordResult(Utils::IsSystemPath(inputText));
    RecordResult(Utils::IsSystemResource(fuzzId));
}

void RunPsueOperations(const std::string &inputText, uint32_t fuzzId)
{
    PsueManager psueManager;
    std::string converted;
    RecordValue(psueManager.Convert(inputText, converted).size());
    RecordValue(converted.size());
    psueManager.SetFakeLocaleLevel(static_cast<int>(fuzzId % PSUE_LEVEL_COUNT));
    RecordResult(psueManager.IsAsciiString(inputText));
    RecordValue(psueManager.BidirectionConvert(converted).size());
}

void RunLocaleUtilsOperations(const std::string &inputText, uint32_t fuzzId)
{
    RunLocaleMatcherOperations(inputText);
    RunSysDefaultLocaleOperation(inputText);
    RunStringUtilsConversionOperations(inputText, fuzzId);
    RunPsueOperations(inputText, fuzzId);
}

void RunThemeConfigOperations(uint32_t fuzzId)
{
    std::shared_ptr<ThemeConfig> base = std::make_shared<ThemeConfig>();
    std::shared_ptr<ThemeConfig> dark = std::make_shared<ThemeConfig>();
    std::shared_ptr<ThemeConfig> horizontal = std::make_shared<ThemeConfig>();
    if (base == nullptr || dark == nullptr || horizontal == nullptr) {
        return;
    }
    dark->SetThemeColorMode(ResMgr::DARK);
    horizontal->SetThemeDirection(ResMgr::DIRECTION_HORIZONTAL);
    ResConfigImpl request;
    RecordResult(request.SetLocaleInfo("en", nullptr, "US"));
    request.SetColorMode(fuzzId % VERSION_COUNT == 0 ? ResMgr::DARK : ResMgr::LIGHT);
    request.SetDirection(ResMgr::DIRECTION_HORIZONTAL);
    request.SetAppColorMode(true);
    request.SetAppDarkRes(true);
    RecordResult(ThemeConfig::Match(nullptr, request));
    RecordResult(ThemeConfig::Match(base, request));
    RecordResult(ThemeConfig::Match(dark, request));
    RecordResult(ThemeConfig::Match(horizontal, request));
    RecordResult(base->BestMatch(dark, request));
    RecordResult(base->BestMatch(horizontal, request));
    RecordResult(dark->BestMatch(horizontal, request));
}

void RunResourceManagerThemeOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId)
{
    RecordValue(manager.GetThemeMask().size());
    RecordResult(manager.HasIconInTheme(THEME_BUNDLE_NAME));
    RecordResult(manager.HasIconInTheme(inputText));
    uint32_t themedColor = 0;
    float themedFloat = 0.0f;
    std::string unit;
    RecordResult(manager.GetColorByName("base_only", themedColor));
    RecordResult(manager.GetFloatByName("card_margin_end", themedFloat, unit));

    const uint32_t density = fuzzId % MAX_DENSITY;
    std::pair<std::unique_ptr<uint8_t[]>, size_t> foreground;
    std::pair<std::unique_ptr<uint8_t[]>, size_t> background;
    RecordResult(manager.GetThemeIcons(fuzzId, foreground, background, density));
    RecordResult(manager.GetThemeIcons(fuzzId, foreground, background, density, inputText));
    RecordResult(manager.GetDynamicIcon("dynamic_only", foreground, density));
    RecordResult(manager.GetDynamicIcon(inputText, foreground, density));

    std::unique_ptr<uint8_t[]> data;
    size_t length = 0;
    RecordResult(manager.GetOtherIconsInfo("other", data, length, false));
    RecordResult(manager.GetOtherIconsInfo("other", data, length, false));
    RecordResult(manager.GetOtherIconsInfo(inputText, data, length, false));
}

std::shared_ptr<ThemeBundleResource> RunThemeSkinOperations(const std::shared_ptr<ThemePackManager> &themeManager,
    ResourceManager &manager, const std::string &inputText)
{
    const std::pair<std::string, std::string> bundleInfo(THEME_BUNDLE_NAME, THEME_MODULE_NAME);
    ResConfigImpl config;
    RecordResult(config.SetLocaleInfo("en", nullptr, "US"));
    config.SetColorMode(ResMgr::DARK);
    config.SetDirection(ResMgr::DIRECTION_HORIZONTAL);
    config.SetAppColorMode(true);
    config.SetAppDarkRes(true);
    const std::string skinRoot = THEME_TEST_ROOT + "/skin/" + THEME_BUNDLE_NAME;
    // ThemePackManager keeps weak skin references; retain the container until all queries are complete.
    std::shared_ptr<ThemeBundleResource> holder = themeManager->LoadThemeSkinResource(THEME_BUNDLE_NAME,
        THEME_MODULE_NAME, {skinRoot}, THEME_USER_ID);
    RecordResult(holder != nullptr);
    if (holder != nullptr) {
        RecordResult(holder->resource != nullptr);
        static_cast<ResourceManagerImpl *>(&manager)->InitSkinRef(holder);
    }
    std::shared_ptr<ThemeBundleResource> cachedHolder = themeManager->LoadThemeBundleSkinResource(THEME_BUNDLE_NAME,
        THEME_USER_ID);
    RecordResult(cachedHolder == holder);
    cachedHolder.reset();
    RecordValue(themeManager->GetThemeResource(bundleInfo, ResType::COLOR, "base_only", config,
        THEME_USER_ID).size());
    RecordValue(themeManager->GetThemeResource(bundleInfo, ResType::FLOAT, "card_margin_end", config,
        THEME_USER_ID).size());
    RecordValue(themeManager->GetThemeResource(bundleInfo, ResType::MEDIA, "foreground", config,
        THEME_USER_ID).size());
    RecordValue(themeManager->GetThemeResource(bundleInfo, ResType::COLOR, inputText, config,
        THEME_USER_ID).size());
    {
        ThemeSkinRef skinRef;
        skinRef.Bind(THEME_USER_ID, THEME_BUNDLE_NAME);
        skinRef.Assign(holder);
        skinRef.Load();
    }
    return holder;
}

void RunThemeIconOperations(const std::shared_ptr<ThemePackManager> &themeManager, ResourceManager &manager,
    const std::string &inputText, uint32_t fuzzId)
{
    const std::pair<std::string, std::string> bundleInfo(THEME_BUNDLE_NAME, THEME_MODULE_NAME);
    const std::string iconRoot = THEME_TEST_ROOT + "/icons/" + THEME_BUNDLE_NAME;
    const std::string otherIconRoot = THEME_TEST_ROOT + "/icons/other_icons";
    const std::string dynamicIconRoot = THEME_TEST_ROOT + "/icons/dynamic_icons";
    themeManager->LoadThemeIconsResource(THEME_BUNDLE_NAME, THEME_MODULE_NAME,
        {iconRoot, otherIconRoot, dynamicIconRoot}, THEME_USER_ID);
    RunResourceManagerThemeOperations(manager, inputText, fuzzId);
    RecordValue(themeManager->FindThemeIconResource(bundleInfo, "foreground", THEME_USER_ID).size());
    RecordValue(themeManager->FindThemeIconResource(bundleInfo, "foreground", THEME_USER_ID,
        "ohos.global.test.all.EntryAbility").size());
    RecordValue(themeManager->FindThemeIconResource(bundleInfo, "dynamic_only", THEME_USER_ID).size());
    RecordValue(themeManager->FindThemeIconResource(bundleInfo, inputText, THEME_USER_ID).size());
    RecordResult(themeManager->HasIconInTheme(THEME_BUNDLE_NAME, THEME_USER_ID));
    std::unique_ptr<uint8_t[]> iconData;
    size_t iconLength = 0;
    RecordResult(themeManager->GetOtherIconsInfo("other", iconData, iconLength, false, THEME_USER_ID));
    RecordResult(themeManager->GetThemeIconFromCache("other_icons_other", iconData, iconLength, THEME_USER_ID));
    RecordResult(themeManager->GetOtherIconsInfo(inputText, iconData, iconLength, false, THEME_USER_ID));
    RecordResult(themeManager->GetOtherIconsInfo("icon_mask", iconData, iconLength, true, THEME_USER_ID));
    RecordResult(themeManager->GetHighlightIconInfo("icon_highlightstroke", iconData, iconLength, true,
        THEME_USER_ID));
}

void RunThemeUpdateOperations(const std::shared_ptr<ThemePackManager> &themeManager, uint32_t fuzzId)
{
    RecordResult(themeManager->UpdateThemeId(fuzzId % VERSION_COUNT, THEME_USER_ID));
    RecordResult(themeManager->UpdateThemeIcon(fuzzId % VERSION_COUNT, THEME_USER_ID));
    RecordResult(themeManager->UpdateThemeSkin(fuzzId % VERSION_COUNT, THEME_USER_ID));
    RecordValue(themeManager->ReplaceUserIdInPath("/data/test/<currentUserId>/theme", THEME_USER_ID).size());
    RecordValue(themeManager->GetMask(THEME_USER_ID).size());
    const std::string iconRoot = THEME_TEST_ROOT + "/icons/" + THEME_BUNDLE_NAME;
    RecordValue(themeManager->GetLogPath(iconRoot, THEME_USER_ID).size());
}

void CleanupThemePackOperations(const std::shared_ptr<ThemePackManager> &themeManager,
    std::shared_ptr<ThemeBundleResource> &holder)
{
    themeManager->LoadThemeIconsResource(THEME_BUNDLE_NAME, THEME_MODULE_NAME, {}, THEME_USER_ID);
    std::shared_ptr<ThemeBundleResource> cleared = themeManager->LoadThemeSkinResource(THEME_BUNDLE_NAME,
        THEME_MODULE_NAME, {}, THEME_USER_ID);
    RecordResult(cleared == nullptr);
    themeManager->RemoveThemeBundleSkinResource(THEME_BUNDLE_NAME, THEME_USER_ID);
    holder.reset();
    themeManager->RemoveThemeBundleSkinResource(THEME_BUNDLE_NAME, THEME_USER_ID);
}

void RunThemePackOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId)
{
    std::shared_ptr<ThemePackManager> themeManager = ThemePackManager::GetThemePackManager();
    RecordResult(themeManager != nullptr);
    if (themeManager == nullptr) {
        return;
    }
    RecordResult(themeManager->IsFirstLoadResource(THEME_USER_ID));
    std::shared_ptr<ThemeBundleResource> holder = RunThemeSkinOperations(themeManager, manager, inputText);
    RunThemeIconOperations(themeManager, manager, inputText, fuzzId);
    RunThemeUpdateOperations(themeManager, fuzzId);
    CleanupThemePackOperations(themeManager, holder);
}

void RunBrandThemeOperations(ResourceManager &manager, const std::string &inputText, uint32_t fuzzId)
{
    RecordResult(manager.SetBrandColor(inputText));
    RecordResult(manager.SetBrandColor("#FF112233"));
    RecordValue(manager.GetBrandColor().size());
    RunThemeConfigOperations(fuzzId);
    RunThemePackOperations(manager, inputText, fuzzId);
}

void RunSystemExtensionOperations(const std::string &inputText, uint32_t fuzzId)
{
    RecordResult(SystemResourceManager::GetSystemResourceManager() != nullptr);
    RecordResult(SystemResourceManager::GetSystemResourceManagerNoSandBox() != nullptr);
    std::shared_ptr<ResourceManagerImpl> systemManager = SystemResourceManager::CreateSysResourceManager();
    RecordResult(systemManager != nullptr);
    RecordResult(SystemResourceManager::AddSystemResource(nullptr));

    ResConfigImpl config;
    config.SetAppDarkRes(fuzzId % VERSION_COUNT != 0);
    SystemResourceManager::UpdateSysResConfig(config, true);
    const std::vector<std::string> overlayPaths;
    std::shared_ptr<ResourceManager> invalidManager = CreateResourceManager("", THEME_MODULE_NAME, inputText,
        overlayPaths, config, 0, THEME_USER_ID);
    RecordResult(invalidManager == nullptr);

    std::shared_ptr<ResourceManager> extension;
    ResourceManagerExtMgr extensionManager;
    RecordResult(extensionManager.Init(extension, inputText, static_cast<int32_t>(fuzzId),
        static_cast<int32_t>(fuzzId)));
}

enum CoverageOperation {
    OP_STRING = 0,
    OP_ARRAY_PATTERN,
    OP_PLURAL_THEME,
    OP_NUMERIC,
    OP_MEDIA_PROFILE,
    OP_RAWFILE,
    OP_METADATA_CONFIG,
    OP_OVERLAY,
    OP_LOCALE_UTILS,
    OP_BRAND_THEME,
    OP_COUNT
};

void RunCoverageOperation(ResourceContext &context, bool useV2, uint8_t operation, FuzzedDataProvider &fdp)
{
    if (!context.initialized) {
        return;
    }
    // FuzzedDataProvider consumes integers from the tail, so read the value before consuming the text.
    const uint32_t fuzzId = fdp.ConsumeIntegral<uint32_t>();
    const std::string inputText = fdp.ConsumeRandomLengthString(MAX_INPUT_TEXT_LENGTH);
    const std::string &path = useV2 ? context.v2Path : context.v1Path;
    const std::string &overlayPath = useV2 ? context.overlayV2Path : context.overlayV1Path;
    std::shared_ptr<ResourceManager> manager = CreateLoadedManager(path);
    if (manager == nullptr) {
        return;
    }

    switch (operation % OP_COUNT) {
        case OP_STRING:
            return RunStringOperations(*manager, inputText, fuzzId);
        case OP_ARRAY_PATTERN:
            return RunArrayPatternOperations(*manager, fuzzId);
        case OP_PLURAL_THEME:
            return RunPluralThemeOperations(*manager, fuzzId);
        case OP_NUMERIC:
            return RunNumericOperations(*manager, fuzzId);
        case OP_MEDIA_PROFILE:
            return RunMediaProfileOperations(*manager, fuzzId);
        case OP_RAWFILE:
            return RunRawFileOperations(*manager, inputText);
        case OP_METADATA_CONFIG:
            RunMetadataConfigOperations(*manager, inputText, fuzzId, path);
            return RunOverrideOperations(*manager, inputText, fuzzId, path);
        case OP_OVERLAY:
            return RunOverlayOperations(*manager, inputText, path, overlayPath);
        case OP_LOCALE_UTILS:
            RunLocaleUtilsOperations(inputText, fuzzId);
            return RunScriptDecodingOperation(fuzzId);
        case OP_BRAND_THEME:
            return RunBrandThemeOperations(*manager, inputText, fuzzId);
        default:
            return;
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (data == nullptr || size < CONTROL_HEADER_SIZE) {
        return 0;
    }
    FuzzedDataProvider fdp(data, size);
    // Initial files are copyright-bearing hex text; non-text inputs retain raw passthrough compatibility.
    const std::vector<uint8_t> input = fdp.ConsumeRemainingBytes<uint8_t>();
    std::vector<uint8_t> normalized;
    if (!Fuzz::NormalizeCorpusInput(input, normalized) || normalized.size() < CONTROL_HEADER_SIZE) {
        return 0;
    }
    FuzzedDataProvider normalizedFdp(normalized.data(), normalized.size());
    const std::vector<uint8_t> control = normalizedFdp.ConsumeBytes<uint8_t>(CONTROL_HEADER_SIZE);
    if (control.size() != CONTROL_HEADER_SIZE) {
        return 0;
    }
    const bool useV2 = control[VERSION_CONTROL_INDEX] % VERSION_COUNT != 0;
    const uint8_t operation = control[OPERATION_CONTROL_INDEX] % OP_COUNT;
    RunCoverageOperation(GetResourceContext(), useV2, operation, normalizedFdp);
    return 0;
}
