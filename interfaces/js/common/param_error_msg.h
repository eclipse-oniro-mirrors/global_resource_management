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

#ifndef OHOS_RESOURCE_MANAGER_PARAM_ERROR_MSG_H
#define OHOS_RESOURCE_MANAGER_PARAM_ERROR_MSG_H

#include <string>

namespace OHOS {
namespace Global {
namespace Resource {
// 401 message builders. Pure string concatenation, no napi dependency.
namespace ParamErrorMsg {
inline constexpr const char* PARAM_ERROR_PREFIX = "Parameter error. ";
inline constexpr const char* TYPE_NUMBER = "number";
inline constexpr const char* TYPE_STRING = "string";
inline constexpr const char* TYPE_BOOLEAN = "boolean";
inline constexpr const char* TYPE_OBJECT = "object";
inline constexpr const char* TYPE_ARRAY = "Array";
inline constexpr const char* TYPE_RESOURCE = "Resource";
inline constexpr const char* TYPE_NUMBER_OR_RESOURCE = "number | Resource";

// Each Build* returns only the detail part; caller prepends PARAM_ERROR_PREFIX.
// Never add %s to ErrorCodeToMsg: runtime lookup defeats compile-time format checks.

// 1. Incorrect parameter count.
inline std::string BuildParamCountError(size_t expectCount, size_t actualCount)
{
    return "Incorrect parameter count. Expected: " + std::to_string(expectCount) +
        ", Actual: " + std::to_string(actualCount);
}

// 2. Top-level parameter type mismatch (non-object).
inline std::string BuildParamTypeError(size_t index, const std::string &expectedType, const std::string &actualType)
{
    return "Param[" + std::to_string(index) + "] type mismatch. Expected: " + expectedType + ", Actual: " + actualType;
}

// 3. Top-level required parameter is missing (null or undefined).
inline std::string BuildParamRequiredError(size_t index)
{
    return "Param[" + std::to_string(index) + "] is required, cannot be null or undefined";
}

// 4. Type mismatch of a property inside an object parameter.
inline std::string BuildObjPropertyTypeError(size_t index, const std::string &propertyName,
    const std::string &expectedType, const std::string &actualType)
{
    return "Param[" + std::to_string(index) + "]." + propertyName + " type mismatch. Expected: " + expectedType +
        ", Actual: " + actualType;
}

// 5. Required property inside an object parameter is missing (null or undefined).
inline std::string BuildObjPropertyRequiredError(size_t index, const std::string &propertyName)
{
    return "Param[" + std::to_string(index) + "]." + propertyName + " is required, cannot be null or undefined";
}

// 6. Value is invalid or out of range (not a type mismatch).
inline std::string BuildObjPropertyValueError(size_t index, const std::string &propertyName, const std::string &reason)
{
    return "Param[" + std::to_string(index) + "]." + propertyName + " value invalid: " + reason;
}

// 7. Value exceeds limit.
inline std::string BuildObjPropertyLimitError(size_t index, const std::string &propertyName, size_t limit)
{
    return "Param[" + std::to_string(index) + "]." + propertyName + " length exceeds limit: " + std::to_string(limit);
}

// 8. Internal error (not a parameter error).
inline std::string BuildInternalError(const std::string &reason)
{
    return "Internal Error: " + reason;
}
} // namespace ParamErrorMsg
} // namespace Resource
} // namespace Global
} // namespace OHOS
#endif // OHOS_RESOURCE_MANAGER_PARAM_ERROR_MSG_H
