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

#ifndef OHOS_RESOURCE_MANAGER_NAPI_TYPE_UTILS_H
#define OHOS_RESOURCE_MANAGER_NAPI_TYPE_UTILS_H

#include <string>
#include <unordered_map>
#include "napi/native_api.h"
#include "rstate.h"
#include "param_error_msg.h"

namespace OHOS {
namespace Global {
namespace Resource {
using namespace ParamErrorMsg;
inline const std::unordered_map<napi_valuetype, std::string> NAPI_TYPE_NAMES = {
    {napi_undefined, "undefined"},
    {napi_null, "null"},
    {napi_boolean, "boolean"},
    {napi_number, "number"},
    {napi_string, "string"},
    {napi_symbol, "symbol"},
    {napi_object, "object"},
    {napi_function, "function"},
    {napi_external, "external"},
    {napi_bigint, "bigint"},
};

// Maps napi_valuetype to the type name used in 401 error messages.
inline std::string NapiTypeToString(napi_valuetype type)
{
    auto it = NAPI_TYPE_NAMES.find(type);
    return it != NAPI_TYPE_NAMES.end() ? it->second : "unknown";
}

// Throws 401 with "Parameter error. " + detail. Pure concatenation, no vsnprintf.
inline void NapiThrowParamError(napi_env env, const std::string &detail)
{
    std::string fullMsg = PARAM_ERROR_PREFIX + detail;
    napi_value code = nullptr;
    napi_create_string_latin1(env, std::to_string(ERROR_CODE_INVALID_INPUT_PARAMETER).c_str(), NAPI_AUTO_LENGTH, &code);
    napi_value message = nullptr;
    napi_create_string_latin1(env, fullMsg.c_str(), NAPI_AUTO_LENGTH, &message);
    napi_value error = nullptr;
    napi_create_error(env, code, message, &error);
    if (error != nullptr) {
        napi_throw(env, error);
    }
}
} // namespace Resource
} // namespace Global
} // namespace OHOS
#endif // OHOS_RESOURCE_MANAGER_NAPI_TYPE_UTILS_H
