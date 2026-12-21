/*
 * Copyright (c) 2022-2023 Huawei Device Co., Ltd.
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

#include "raw_file_manager.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <securec.h>
#include <unistd.h>

#include "raw_dir.h"
#include "raw_file.h"
#include "resource_manager.h"
#include "resource_manager_addon.h"
#include "resource_manager_impl.h"
#include "utils/utils.h"
#include "hilog_wrapper.h"

#ifdef __WINNT__
#include <shlwapi.h>
#include <windows.h>
#endif

using namespace OHOS::Global::Resource;

std::mutex g_rawDirMutex;
std::mutex g_rawFileMutex;
std::mutex g_rawFile64Mutex;
struct NativeResourceManager {
    std::shared_ptr<ResourceManager> resManager = nullptr;
};

struct FileNameCache {
    std::vector<std::string> names;
};

struct RawDir {
    std::shared_ptr<ResourceManager> resManager = nullptr;
    struct FileNameCache fileNameCache;
};

struct ActualOffset {
    int64_t offset;
    explicit ActualOffset() : offset(0) {}
};

struct RawFile {
    const std::string filePath;
    int64_t offset;
    int64_t length;
    FILE* pf;
    uint8_t* buffer;
    const NativeResourceManager *resMgr;
    std::unique_ptr<ActualOffset> actualOffset;

    explicit RawFile(const std::string &path) : filePath(path), offset(0), length(0),
        pf(nullptr), buffer(nullptr), resMgr(nullptr), actualOffset(std::make_unique<ActualOffset>()) {}

    ~RawFile()
    {
        if (buffer != nullptr) {
            delete[] buffer;
            buffer = nullptr;
        }
        if (pf != nullptr) {
            fclose(pf);
            pf = nullptr;
        }
    }

    bool open()
    {
        pf = std::fopen(filePath.c_str(), "rb");
        return pf != nullptr;
    }
};

NativeResourceManager *OH_ResourceManager_InitNativeResourceManager(napi_env env, napi_value jsResMgr)
{
    if (env == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "InitNativeResourceManager invalid param: env is null");
        return nullptr;
    }
    if (jsResMgr == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "InitNativeResourceManager invalid param: jsResMgr is null");
        return nullptr;
    }
    napi_valuetype valueType;
    napi_status status = napi_typeof(env, jsResMgr, &valueType);
    if (status != napi_ok) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "InitNativeResourceManager get jsResMgr type failed");
        return nullptr;
    }
    if (valueType != napi_object) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "InitNativeResourceManager invalid jsResMgr: not an object");
        return nullptr;
    }
    std::shared_ptr<ResourceManagerAddon> *addonPtr = nullptr;
    status = napi_unwrap(env, jsResMgr, reinterpret_cast<void **>(&addonPtr));
    if (status != napi_ok) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "InitNativeResourceManager unwrap native resourcemanager failed");
        return nullptr;
    }
    if (addonPtr == nullptr || *addonPtr == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "InitNativeResourceManager unwrap failed: addon is null");
        return nullptr;
    }
    std::unique_ptr<NativeResourceManager> result = std::make_unique<NativeResourceManager>();
    result->resManager = (*addonPtr)->GetResMgr();
    return result.release();
}

void OH_ResourceManager_ReleaseNativeResourceManager(NativeResourceManager *resMgr)
{
    if (resMgr != nullptr) {
        delete resMgr;
        resMgr = nullptr;
    }
}

static bool IsLoadHap(const NativeResourceManager *mgr, std::string &hapPath)
{
    return mgr->resManager->IsLoadHap(hapPath) == RState::SUCCESS ? true : false;
}

RawDir *LoadRawDirFromHap(const NativeResourceManager *mgr, const std::string dirName)
{
    std::unique_ptr<RawDir> result = std::make_unique<RawDir>();
    RState state = mgr->resManager->GetRawFileList(dirName, result->fileNameCache.names);
    if (state != RState::SUCCESS) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "OpenRawDir get file list failed: dirName is invalid or not found");
        return nullptr;
    }
    return result.release();
}

static RawDir *LoadRawDirFromResourcePaths(const NativeResourceManager *mgr, const char *dirName)
{
    ResourceManagerImpl* impl = static_cast<ResourceManagerImpl *>(mgr->resManager.get());
    std::string tempName = dirName;
    const std::string rawFileDirName = tempName.empty() ? "rawfile" : "rawfile/";
    if (tempName.length() < rawFileDirName.length() ||
        (tempName.compare(0, rawFileDirName.length(), rawFileDirName) != 0)) {
        tempName = rawFileDirName + tempName;
    }
    std::unique_ptr<RawDir> result = std::make_unique<RawDir>();
    std::vector<std::string> resourcesPaths = impl->GetResourcePaths();
    for (auto iter = resourcesPaths.begin(); iter != resourcesPaths.end(); iter++) {
        std::string currentPath = *iter + tempName;
        char resolvedPath[PATH_MAX] = {0};
        Utils::CanonicalizePath(currentPath.c_str(), resolvedPath, PATH_MAX);
        std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(resolvedPath), closedir);
        if (dir == nullptr) {
            RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "OpenRawDir opendir failed, errno=%{public}d", errno);
            continue;
        }
        struct dirent *dirp = readdir(dir.get());
        while (dirp != nullptr) {
            if (std::strcmp(dirp->d_name, ".") == 0 ||
                std::strcmp(dirp->d_name, "..") == 0) {
                dirp = readdir(dir.get());
                continue;
            }
            if (dirp->d_type == DT_REG || dirp->d_type == DT_DIR) {
                result->fileNameCache.names.push_back(tempName + "/" + dirp->d_name);
            }

            dirp = readdir(dir.get());
        }
    }
    return result.release();
}

RawDir *OH_ResourceManager_OpenRawDir(const NativeResourceManager *mgr, const char *dirName)
{
    std::lock_guard<std::mutex> lock(g_rawDirMutex);
    if (mgr == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawDir invalid param: mgr is null");
        return nullptr;
    }
    if (dirName == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawDir invalid param: dirName is null");
        return nullptr;
    }
    if (mgr->resManager == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawDir invalid param: mgr->resManager is null");
        return nullptr;
    }
    std::string hapPath;
    if (IsLoadHap(mgr, hapPath)) {
        return LoadRawDirFromHap(mgr, dirName);
    }
    return LoadRawDirFromResourcePaths(mgr, dirName);
}

RawFile *LoadRawFileFromHap(const NativeResourceManager *mgr, const char *fileName, const std::string hapPath)
{
    size_t len;
    std::unique_ptr<uint8_t[]> tmpBuf;
    RState state = mgr->resManager->GetRawFileFromHap(fileName, len, tmpBuf);
    if (state != SUCCESS) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "OpenRawFile get rawfile failed: fileName is invalid or not found");
        return nullptr;
    }
    if (tmpBuf == nullptr) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "OpenRawFile get rawfile failed: buffer is null");
        return nullptr;
    }
    auto result = std::make_unique<RawFile>(fileName);
    result->buffer = tmpBuf.release();
    if (result->buffer == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile get rawfile failed: buffer is null");
        return nullptr;
    }
    FILE* zipFile = fopen(hapPath.c_str(), "r");
    if (!zipFile) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile open hap failed, errno=%{public}d", errno);
        return nullptr;
    }
    result->pf = zipFile;
    result->length = static_cast<long>(len);
    result->resMgr = mgr;
    return result.release();
}

RawFile *OH_ResourceManager_OpenRawFile(const NativeResourceManager *mgr, const char *fileName)
{
    std::lock_guard<std::mutex> lock(g_rawFileMutex);
    if (mgr == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile invalid param: mgr is null");
        return nullptr;
    }
    if (fileName == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile invalid param: fileName is null");
        return nullptr;
    }
    if (mgr->resManager == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile invalid param: mgr->resManager is null");
        return nullptr;
    }

    std::string hapPath;
    if (IsLoadHap(mgr, hapPath)) {
        return LoadRawFileFromHap(mgr, fileName, hapPath);
    }

    std::string filePath;
    RState state = mgr->resManager->GetRawFilePathByName(fileName, filePath);
    if (state != SUCCESS) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile get path failed: fileName is invalid or not found");
        return nullptr;
    }
    auto result = std::make_unique<RawFile>(filePath);
    if (!result->open()) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile open failed, errno=%{public}d", errno);
        return nullptr;
    }

    std::fseek(result->pf, 0, SEEK_END);
    long len = ftell(result->pf);
    if (len < 0) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "failed to tell raw file size, errno=%{public}d", errno);
        return nullptr;
    }
    result->length = static_cast<int64_t>(len);
    std::fseek(result->pf, 0, SEEK_SET);
    return result.release();
}

int OH_ResourceManager_GetRawFileCount(RawDir *rawDir)
{
    std::lock_guard<std::mutex> lock(g_rawDirMutex);
    if (rawDir == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileCount invalid param: rawDir is null");
        return 0;
    }
    return rawDir->fileNameCache.names.size();
}

const char *OH_ResourceManager_GetRawFileName(RawDir *rawDir, int index)
{
    std::lock_guard<std::mutex> lock(g_rawDirMutex);
    if (rawDir == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileName invalid param: rawDir is null");
        return nullptr;
    }
    if (index < 0) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileName invalid param: index=%{public}d < 0", index);
        return nullptr;
    }
    uint32_t rawFileCount = rawDir->fileNameCache.names.size();
    if (rawFileCount == 0 || index >= static_cast<int>(rawFileCount)) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "GetRawFileName index out of range, index=%{public}d, count=%{public}u",
            index, rawFileCount);
        return nullptr;
    }
    return rawDir->fileNameCache.names[index].c_str();
}

void OH_ResourceManager_CloseRawDir(RawDir *rawDir)
{
    std::lock_guard<std::mutex> lock(g_rawDirMutex);
    if (rawDir != nullptr) {
        delete rawDir;
        rawDir = nullptr;
    }
}

int OH_ResourceManager_ReadRawFile(const RawFile *rawFile, void *buf, size_t length)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->actualOffset == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile invalid param: actualOffset is null");
        return 0;
    }
    if (buf == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile invalid param: buf is null");
        return 0;
    }
    if (length == 0) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "ReadRawFile zero length");
        return 0;
    }
    if (rawFile->buffer != nullptr) {
        size_t len = static_cast<size_t>(OH_ResourceManager_GetRawFileRemainingLength(rawFile));
        if (length > len) {
            length = len;
        }
        int ret = memcpy_s(buf, length, rawFile->buffer + rawFile->actualOffset->offset, length);
        if (ret != 0) {
            RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile failed to copy to buf");
            return 0;
        }
        rawFile->actualOffset->offset += static_cast<int64_t>(length);
        return static_cast<int>(length);
    } else {
        return std::fread(buf, 1, length, rawFile->pf);
    }
}

int OH_ResourceManager_SeekRawFile(const RawFile *rawFile, long offset, int whence)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile invalid param: rawFile is null");
        return -1;
    }
    if (rawFile->actualOffset == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile invalid param: actualOffset is null");
        return -1;
    }
    if (whence == SEEK_SET && offset < 0) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile invalid offset=%{public}ld for SEEK_SET", offset);
        return -1;
    }
    if (abs(offset) > rawFile->length) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile offset out of range, offset=%{public}ld, len=%{public}lld",
            offset, static_cast<long long>(rawFile->length));
        return -1;
    }

    int origin = 0;
    int64_t prevOffset = rawFile->actualOffset->offset;
    switch (whence) {
        case SEEK_SET:
            origin = SEEK_SET;
            rawFile->actualOffset->offset = offset;
            break;
        case SEEK_CUR:
            origin = SEEK_CUR;
            rawFile->actualOffset->offset = rawFile->actualOffset->offset + offset;
            break;
        case SEEK_END:
            origin = SEEK_END;
            rawFile->actualOffset->offset = rawFile->length + offset;
            break;
        default:
            RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile invalid whence=%{public}d", whence);
            return -1;
    }

    if (rawFile->actualOffset->offset < 0 || rawFile->actualOffset->offset > rawFile->length) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile new offset out of range, pos=%{public}lld, len=%{public}lld",
            static_cast<long long>(rawFile->actualOffset->offset), static_cast<long long>(rawFile->length));
        rawFile->actualOffset->offset = prevOffset;
        return -1;
    }

    return std::fseek(rawFile->pf, rawFile->actualOffset->offset, origin);
}

long OH_ResourceManager_GetRawFileSize(RawFile *rawFile)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileSize invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->actualOffset == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileSize invalid param: actualOffset is null");
        return 0;
    }

    return static_cast<long>(rawFile->length);
}

long OH_ResourceManager_GetRawFileRemainingLength(const RawFile *rawFile)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileRemainingLength invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->actualOffset == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileRemainingLength invalid param: actualOffset is null");
        return 0;
    }
    if (rawFile->actualOffset->offset < 0 || rawFile->length < rawFile->actualOffset->offset) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG,
            "GetRawFileRemainingLength invalid offset, pos=%{public}lld, len=%{public}lld",
            static_cast<long long>(rawFile->actualOffset->offset), static_cast<long long>(rawFile->length));
        return 0;
    }

    return static_cast<long>(rawFile->length - rawFile->actualOffset->offset);
}

void OH_ResourceManager_CloseRawFile(RawFile *rawFile)
{
    std::lock_guard<std::mutex> lock(g_rawFileMutex);
    if (rawFile != nullptr) {
        delete rawFile;
        rawFile = nullptr;
    }
}

long OH_ResourceManager_GetRawFileOffset(const RawFile *rawFile)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileOffset invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->actualOffset == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileOffset invalid param: actualOffset is null");
        return 0;
    }
    return static_cast<long>(rawFile->actualOffset->offset);
}

static bool GetRawFileDescriptorFromHap(const RawFile *rawFile, RawFileDescriptor &descriptor)
{
    ResourceManager::RawFileDescriptor resMgrDescriptor;
    if (rawFile->resMgr->resManager == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor failed: rawFile->resMgr->resManager is null");
        return false;
    }
    if (rawFile->filePath == "") {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor failed: rawFile->filePath is empty");
        return false;
    }
    RState state = rawFile->resMgr->resManager->GetRawFdNdkFromHap(rawFile->filePath, resMgrDescriptor);
    if (state != SUCCESS) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor failed: rawFile->filePath is invalid or not found");
        return false;
    }
    descriptor.fd = resMgrDescriptor.fd;
    descriptor.length = static_cast<long>(resMgrDescriptor.length);
    descriptor.start = static_cast<long>(resMgrDescriptor.offset);
    return true;
}

bool OH_ResourceManager_GetRawFileDescriptor(const RawFile *rawFile, RawFileDescriptor &descriptor)
{
    return OH_ResourceManager_GetRawFileDescriptorData(rawFile, &descriptor);
}

bool OH_ResourceManager_GetRawFileDescriptorData(const RawFile *rawFile, RawFileDescriptor *descriptor)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptorData invalid param: rawFile is null");
        return false;
    }
    if (rawFile->actualOffset == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptorData invalid param: actualOffset is null");
        return false;
    }
    if (descriptor == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptorData invalid param: descriptor is null");
        return false;
    }
    if (rawFile->resMgr != nullptr) {
        return GetRawFileDescriptorFromHap(rawFile, *descriptor);
    }
    char paths[PATH_MAX] = {0};
#ifdef __WINNT__
    if (!PathCanonicalizeA(paths, rawFile->filePath.c_str())) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptorData PathCanonicalizeA failed");
    }
#else
    if (realpath(rawFile->filePath.c_str(), paths) == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptorData realpath failed, errno=%{public}d", errno);
    }
#endif
    int fd = open(paths, O_RDONLY);
    if (fd > 0) {
        descriptor->fd = fd;
        descriptor->length = static_cast<long>(rawFile->length);
        descriptor->start = static_cast<long>(rawFile->actualOffset->offset);
    } else {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptorData open failed, errno=%{public}d", errno);
        return false;
    }
    return true;
}

bool OH_ResourceManager_ReleaseRawFileDescriptor(const RawFileDescriptor &descriptor)
{
    return OH_ResourceManager_ReleaseRawFileDescriptorData(&descriptor);
}

bool OH_ResourceManager_ReleaseRawFileDescriptorData(const RawFileDescriptor *descriptor)
{
    if (descriptor == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReleaseRawFileDescriptorData invalid param: descriptor is null");
        return false;
    }
    if (descriptor->fd > 0) {
        return close(descriptor->fd) == 0;
    }
    return true;
}

struct Raw {
    const std::string filePath;
    int64_t offset; // offset base on the rawfile
    int64_t length;
    int64_t start; // offset base on the Hap
    FILE* pf;
    const NativeResourceManager *resMgr;

    explicit Raw(const std::string &path) : filePath(path), offset(0), length(0), start(0),
        pf(nullptr), resMgr(nullptr) {}

    ~Raw()
    {
        if (pf != nullptr) {
            fclose(pf);
            pf = nullptr;
        }
    }

    bool open()
    {
        pf = std::fopen(filePath.c_str(), "rb");
        return pf != nullptr;
    }
};

struct RawFile64 {
    std::unique_ptr<Raw> raw;
    explicit RawFile64(std::unique_ptr<Raw> raw) : raw(std::move(raw)) {}
};

RawFile64 *LoadRawFileFromHap64(const NativeResourceManager *mgr, const char *fileName, const std::string hapPath)
{
    ResourceManager::RawFileDescriptor resMgrDescriptor;
    RState state = mgr->resManager->GetRawFdNdkFromHap(fileName, resMgrDescriptor);
    if (state != SUCCESS) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "OpenRawFile64 get rawfile failed: fileName is invalid or not found");
        return nullptr;
    }
    auto result = std::make_unique<Raw>(fileName);
    result->pf = fdopen(resMgrDescriptor.fd, "rb");
    if (result->pf == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile64 fdopen failed, errno=%{public}d", errno);
        if (resMgrDescriptor.fd > 0) {
            close(resMgrDescriptor.fd);
            resMgrDescriptor.fd = 0;
        }
        return nullptr;
    }
    result->length = resMgrDescriptor.length;
    result->start = resMgrDescriptor.offset;
    result->resMgr = mgr;
    std::fseek(result->pf, result->start, SEEK_SET);
    return new RawFile64(std::move(result));
}

RawFile64 *OH_ResourceManager_OpenRawFile64(const NativeResourceManager *mgr, const char *fileName)
{
    std::lock_guard<std::mutex> lock(g_rawFile64Mutex);
    if (mgr == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile64 invalid param: mgr is null");
        return nullptr;
    }
    if (fileName == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile64 invalid param: fileName is null");
        return nullptr;
    }
    if (mgr->resManager == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile64 invalid param: mgr->resManager is null");
        return nullptr;
    }

    std::string hapPath;
    if (IsLoadHap(mgr, hapPath)) {
        return LoadRawFileFromHap64(mgr, fileName, hapPath);
    }
    std::string filePath;
    RState state = mgr->resManager->GetRawFilePathByName(fileName, filePath);
    if (state != SUCCESS) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile64 get path failed: fileName is invalid or not found");
        return nullptr;
    }
    auto result = std::make_unique<Raw>(filePath);
    if (!result->open()) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "OpenRawFile64 open failed, errno=%{public}d", errno);
        return nullptr;
    }

    std::fseek(result->pf, 0, SEEK_END);
    long len = ftell(result->pf);
    if (len < 0) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "failed to tell raw file size, errno=%{public}d", errno);
        return nullptr;
    }
    result->length = static_cast<int64_t>(len);
    std::fseek(result->pf, 0, SEEK_SET);
    return new RawFile64(std::move(result));
}

int64_t OH_ResourceManager_ReadRawFile64(const RawFile64 *rawFile, void *buf, int64_t length)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile64 invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->raw == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile64 invalid param: raw is null");
        return 0;
    }
    if (buf == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile64 invalid param: buf is null");
        return 0;
    }
    if (length < 0) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile64 invalid param: length=%{public}lld < 0",
            static_cast<long long>(length));
        return 0;
    }
    if (length == 0) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "ReadRawFile64 zero length");
        return 0;
    }
    int64_t len = OH_ResourceManager_GetRawFileRemainingLength64(rawFile);
    if (length > len) {
        length = len;
    }
    if (length == 0) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "ReadRawFile64 no remaining data");
        return 0;
    }
    size_t ret = std::fread(buf, 1, length, rawFile->raw->pf);
    if (ret == 0) {
        if (std::ferror(rawFile->raw->pf) != 0) {
            RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReadRawFile64 fread failed");
        } else {
            RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "ReadRawFile64 reached EOF");
        }
        return 0;
    }
    rawFile->raw->offset += length;
    return static_cast<int64_t>(ret);
}

int OH_ResourceManager_SeekRawFile64(const RawFile64 *rawFile, int64_t offset, int whence)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile64 invalid param: rawFile is null");
        return -1;
    }
    if (rawFile->raw == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile64 invalid param: raw is null");
        return -1;
    }
    if (whence == SEEK_SET && offset < 0) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile64 invalid offset=%{public}lld for SEEK_SET",
            static_cast<long long>(offset));
        return -1;
    }
    if (abs(offset) > rawFile->raw->length) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile64 offset out of range, offset=%{public}lld, len=%{public}lld",
            static_cast<long long>(offset), static_cast<long long>(rawFile->raw->length));
        return -1;
    }

    int origin = 0;
    int64_t actualOffset = 0;
    int64_t prevOffset = rawFile->raw->offset;
    switch (whence) {
        case SEEK_SET:
            origin = SEEK_SET;
            rawFile->raw->offset = offset;
            actualOffset = rawFile->raw->start + offset;
            break;
        case SEEK_CUR:
            origin = SEEK_CUR;
            rawFile->raw->offset = rawFile->raw->offset + offset;
            actualOffset = offset;
            break;
        case SEEK_END:
            origin = SEEK_SET;
            rawFile->raw->offset = rawFile->raw->length + offset;
            actualOffset = rawFile->raw->start + rawFile->raw->length + offset;
            break;
        default:
            RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile64 invalid whence=%{public}d", whence);
            return -1;
    }

    if (rawFile->raw->offset < 0 || rawFile->raw->offset > rawFile->raw->length) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "SeekRawFile64 new offset out of range, pos=%{public}lld, len=%{public}lld",
            static_cast<long long>(rawFile->raw->offset), static_cast<long long>(rawFile->raw->length));
        rawFile->raw->offset = prevOffset;
        return -1;
    }

    return std::fseek(rawFile->raw->pf, actualOffset, origin);
}

int64_t OH_ResourceManager_GetRawFileSize64(RawFile64 *rawFile)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileSize64 invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->raw == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileSize64 invalid param: raw is null");
        return 0;
    }

    return rawFile->raw->length;
}

int64_t OH_ResourceManager_GetRawFileRemainingLength64(const RawFile64 *rawFile)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileRemainingLength64 invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->raw == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileRemainingLength64 invalid param: raw is null");
        return 0;
    }
    if (rawFile->raw->offset < 0 || rawFile->raw->length < rawFile->raw->offset) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG,
            "GetRawFileRemainingLength64 invalid offset, pos=%{public}lld, len=%{public}lld",
            static_cast<long long>(rawFile->raw->offset), static_cast<long long>(rawFile->raw->length));
        return 0;
    }

    return rawFile->raw->length - rawFile->raw->offset;
}

void OH_ResourceManager_CloseRawFile64(RawFile64 *rawFile)
{
    std::lock_guard<std::mutex> lock(g_rawFile64Mutex);
    if (rawFile != nullptr) {
        delete rawFile;
        rawFile = nullptr;
    }
}

int64_t OH_ResourceManager_GetRawFileOffset64(const RawFile64 *rawFile)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileOffset64 invalid param: rawFile is null");
        return 0;
    }
    if (rawFile->raw == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileOffset64 invalid param: raw is null");
        return 0;
    }
    return rawFile->raw->offset;
}

static bool GetRawFileDescriptorFromHap64(const RawFile64 *rawFile, RawFileDescriptor64 *descriptor)
{
    ResourceManager::RawFileDescriptor resMgrDescriptor;
    if (rawFile->raw->resMgr->resManager == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 failed: rawFile->raw->resMgr->resManager is null");
        return false;
    }
    RState state = rawFile->raw->resMgr->resManager->GetRawFdNdkFromHap(rawFile->raw->filePath, resMgrDescriptor);
    if (state != SUCCESS) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG,
            "GetRawFileDescriptor64 failed: rawFile->raw->filePath is invalid or not found");
        return false;
    }
    descriptor->fd = resMgrDescriptor.fd;
    descriptor->length = resMgrDescriptor.length;
    descriptor->start = resMgrDescriptor.offset;
    return true;
}

bool OH_ResourceManager_GetRawFileDescriptor64(const RawFile64 *rawFile, RawFileDescriptor64 *descriptor)
{
    if (rawFile == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 invalid param: rawFile is null");
        return false;
    }
    if (rawFile->raw == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 invalid param: raw is null");
        return false;
    }
    if (descriptor == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 invalid param: descriptor is null");
        return false;
    }
    if (rawFile->raw->resMgr != nullptr) {
        return GetRawFileDescriptorFromHap64(rawFile, descriptor);
    }
    char paths[PATH_MAX] = {0};
#ifdef __WINNT__
    if (!PathCanonicalizeA(paths, rawFile->raw->filePath.c_str())) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 PathCanonicalizeA failed");
        return false;
    }
#else
    if (realpath(rawFile->raw->filePath.c_str(), paths) == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 realpath failed, errno=%{public}d", errno);
        return false;
    }
#endif
    int fd = open(paths, O_RDONLY);
    if (fd > 0) {
        descriptor->fd = fd;
        descriptor->length = rawFile->raw->length;
        descriptor->start = rawFile->raw->offset;
    } else {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "GetRawFileDescriptor64 open failed, errno=%{public}d", errno);
        return false;
    }
    return true;
}

bool OH_ResourceManager_ReleaseRawFileDescriptor64(const RawFileDescriptor64 *descriptor)
{
    if (descriptor == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "ReleaseRawFileDescriptor64 invalid param: descriptor is null");
        return false;
    }
    if (descriptor->fd > 0) {
        return close(descriptor->fd) == 0;
    }
    return true;
}

bool OH_ResourceManager_IsRawDir(const NativeResourceManager *mgr, const char *path)
{
    bool result = false;
    if (mgr == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "IsRawDir invalid param: mgr is null");
        return result;
    }
    if (path == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "IsRawDir invalid param: path is null");
        return result;
    }
    if (mgr->resManager == nullptr) {
        RESMGR_HILOGE(RESMGR_RAWFILE_TAG, "IsRawDir invalid param: mgr->resManager is null");
        return result;
    }
    RState state = mgr->resManager->IsRawDirFromHap(path, result);
    if (state != SUCCESS) {
        RESMGR_HILOGD(RESMGR_RAWFILE_TAG, "IsRawDir failed: path is invalid or not found");
        return result;
    }
    return result;
}