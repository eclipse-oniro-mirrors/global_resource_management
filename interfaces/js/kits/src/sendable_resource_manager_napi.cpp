/*
 * Copyright (c) 2024 Huawei Device Co., Ltd.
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
#include "rstate.h"
#include "napi/native_api.h"
#include "napi/native_node_api.h"
#include "native_engine.h"
#include "hilog_wrapper.h"
#include "param_error_msg.h"
#include "napi_type_utils.h"

namespace OHOS {
namespace Global {
namespace Resource {
using namespace ParamErrorMsg;
constexpr uint32_t MAX_PARAMS_LEN = 1024 * 1024;
constexpr size_t CREATOR_PROP_TYPE_INDEX = 4;
#define GET_PARAMS(env, info, num)    \
    size_t argc = num;                \
    napi_value argv[num] = {nullptr}; \
    napi_value thisVar = nullptr;     \
    void *data = nullptr;             \
    napi_get_cb_info(env, info, &argc, argv, &thisVar, &data)

static void NapiThrow(napi_env env, int32_t errCode)
{
    napi_value code = nullptr;
    napi_create_string_latin1(env, std::to_string(errCode).c_str(), NAPI_AUTO_LENGTH, &code);

    napi_value message = nullptr;
    std::string errMsg = "Parameter error.";
    napi_create_string_latin1(env, errMsg.c_str(), NAPI_AUTO_LENGTH, &message);
    if (message != nullptr) {
        napi_value error = nullptr;
        napi_create_error(env, code, message, &error);
        napi_throw(env, error);
    }
}

static napi_value GetObjectProperty(napi_env env, napi_value obj, const char *propertyName,
    napi_valuetype expectedType, std::string &errMsg)
{
    napi_value propValue = nullptr;
    napi_valuetype propType = napi_undefined;
    if (napi_get_named_property(env, obj, propertyName, &propValue) != napi_ok ||
        napi_typeof(env, propValue, &propType) != napi_ok) {
        errMsg = BuildObjPropertyRequiredError(0, propertyName);
        return nullptr;
    }
    if (propType == napi_undefined || propType == napi_null) {
        errMsg = BuildObjPropertyRequiredError(0, propertyName);
        return nullptr;
    }
    if (expectedType != napi_undefined && propType != expectedType) {
        errMsg = BuildObjPropertyTypeError(0, propertyName, NapiTypeToString(expectedType), NapiTypeToString(propType));
        return nullptr;
    }
    return propValue;
}

static bool GetResourceProp(napi_env env, napi_callback_info info, std::vector<napi_value> &props, std::string &errMsg)
{
    GET_PARAMS(env, info, 1);
    if (argc == 0) {
        errMsg = BuildParamCountError(1, argc);
        return false;
    }
    napi_valuetype valueType = napi_valuetype::napi_undefined;
    napi_typeof(env, argv[0], &valueType);
    if (valueType == napi_undefined || valueType == napi_null) {
        errMsg = BuildParamRequiredError(0);
        return false;
    }
    if (valueType != napi_object) {
        errMsg = BuildParamTypeError(0, TYPE_RESOURCE, NapiTypeToString(valueType));
        return false;
    }

    napi_value bundleName = GetObjectProperty(env, argv[0], "bundleName", napi_string, errMsg);
    if (bundleName == nullptr) {
        return false;
    }
    napi_value moduleName = GetObjectProperty(env, argv[0], "moduleName", napi_string, errMsg);
    if (moduleName == nullptr) {
        return false;
    }
    napi_value id = GetObjectProperty(env, argv[0], "id", napi_number, errMsg);
    if (id == nullptr) {
        return false;
    }

    napi_value params = nullptr;
    if (napi_get_named_property(env, argv[0], "params", &params) != napi_ok) {
        errMsg = BuildObjPropertyRequiredError(0, "params");
        return false;
    }
    napi_value type = nullptr;
    if (napi_get_named_property(env, argv[0], "type", &type) != napi_ok) {
        errMsg = BuildObjPropertyRequiredError(0, "type");
        return false;
    }
    props.emplace_back(bundleName);
    props.emplace_back(moduleName);
    props.emplace_back(id);
    props.emplace_back(params);
    props.emplace_back(type);
    return true;
}

static void SetParamsErrorMsg(std::string &errMsg, napi_valuetype paramsType)
{
    errMsg = BuildObjPropertyTypeError(0, "params", TYPE_ARRAY, NapiTypeToString(paramsType));
}

static bool GetArrayParams(napi_env env, napi_value params, napi_value *newParams, uint32_t len, std::string &errMsg)
{
    napi_value jsValue = nullptr;
    for (uint32_t i = 0; i < len; i++) {
        if (napi_get_element(env, params, i, &jsValue) != napi_ok ||
            napi_set_element(env, *(newParams), i, jsValue) != napi_ok) {
            errMsg = "Failed to set params element";
            RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s", errMsg.c_str());
            return false;
        }
    }
    return true;
}

static bool GetParams(napi_env env, napi_value params, napi_value *newParams, bool isSendable, std::string &errMsg)
{
    bool isArray = false;
    uint32_t len = 0;
    napi_value length = nullptr;
    napi_valuetype paramsType = napi_undefined;
    if (napi_typeof(env, params, &paramsType) != napi_ok) {
        errMsg = "Failed to get params type";
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s", errMsg.c_str());
        return false;
    }
    if (paramsType == napi_undefined) {
        return true;
    }
    if (napi_is_array(env, params, &isArray) != napi_ok) {
        errMsg = "Failed to check params type";
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s", errMsg.c_str());
        return false;
    }
    if (!isArray) {
        SetParamsErrorMsg(errMsg, paramsType);
        return false;
    }
    if (napi_get_named_property(env, params, "length", &length) != napi_ok ||
        napi_get_value_uint32(env, length, &len) != napi_ok) {
        errMsg = "Failed to get params length";
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s", errMsg.c_str());
        return false;
    }
    if (len > MAX_PARAMS_LEN) {
        errMsg = BuildObjPropertyLimitError(0, "params", MAX_PARAMS_LEN);
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s", errMsg.c_str());
        return false;
    }
    napi_status status;
    if (isSendable) {
        status = napi_create_sendable_array_with_length(env, len, newParams);
    } else {
        status = napi_create_array_with_length(env, len, newParams);
    }
    if (status != napi_ok) {
        errMsg = "Failed to create params array";
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s, status = %{public}d", errMsg.c_str(), status);
        return false;
    }
    return GetArrayParams(env, params, newParams, len, errMsg);
}

static bool CheckTypeProperty(napi_env env, napi_value type, napi_property_descriptor *creator, std::string &errMsg)
{
    napi_valuetype valueType = napi_undefined;
    if (napi_typeof(env, type, &valueType) != napi_ok) {
        errMsg = "Failed to get type property type";
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s", errMsg.c_str());
        return false;
    }
    if (valueType != napi_undefined) {
        if (valueType != napi_number) {
            errMsg = BuildObjPropertyTypeError(0, "type", TYPE_NUMBER, NapiTypeToString(valueType));
            return false;
        }
        creator[CREATOR_PROP_TYPE_INDEX] = DECLARE_NAPI_DEFAULT_PROPERTY("type", type);
    }
    return true;
}

static napi_value CreateResourceObject(napi_env env, napi_property_descriptor *creatorProp, size_t propCount,
    bool isSendable, std::string &errMsg)
{
    napi_value result = nullptr;
    napi_status status;
    if (isSendable) {
        status = napi_create_sendable_object_with_properties(env, propCount, creatorProp, &result);
    } else {
        status = napi_create_object_with_properties(env, &result, propCount, creatorProp);
    }
    if (status != napi_ok) {
        errMsg = "Failed to create resource object";
        RESMGR_HILOGE(RESMGR_JS_TAG, "%{public}s, status = %{public}d", errMsg.c_str(), status);
        return nullptr;
    }
    return result;
}

static napi_value InstanceResource(napi_env env, napi_callback_info info, bool isSendable, std::string &errMsg)
{
    std::vector<napi_value> props;
    if (!GetResourceProp(env, info, props, errMsg)) {
        return nullptr;
    }
    napi_property_descriptor creatorProp[5] = { // array len
        DECLARE_NAPI_DEFAULT_PROPERTY("bundleName", props[0]),
        DECLARE_NAPI_DEFAULT_PROPERTY("moduleName", props[1]),
        DECLARE_NAPI_DEFAULT_PROPERTY("id", props[2]),
        DECLARE_NAPI_INSTANCE_GENERIC_PROPERTY("params"),
        DECLARE_NAPI_INSTANCE_GENERIC_PROPERTY("type"),
    };

    napi_value newParams = nullptr;
    if (!GetParams(env, props[3], &newParams, isSendable, errMsg)) { // index 3
        return nullptr;
    }
    if (newParams != nullptr) {
        creatorProp[3] = DECLARE_NAPI_DEFAULT_PROPERTY("params", newParams); // index 3
    }

    if (!CheckTypeProperty(env, props[4], creatorProp, errMsg)) { // index 4
        return nullptr;
    }

    return CreateResourceObject(env, creatorProp, sizeof(creatorProp) / sizeof(creatorProp[0]), isSendable, errMsg);
}

static napi_value ResourceToSendableResource(napi_env env, napi_callback_info info)
{
    std::string errMsg;
    napi_value result = InstanceResource(env, info, true, errMsg);
    if (result == nullptr) {
        if (errMsg.empty()) {
            NapiThrow(env, ERROR_CODE_INVALID_INPUT_PARAMETER);
        } else {
            NapiThrowParamError(env, errMsg);
        }
        return nullptr;
    }
    return result;
}

static napi_value SendableResourceToResource(napi_env env, napi_callback_info info)
{
    std::string errMsg;
    napi_value result = InstanceResource(env, info, false, errMsg);
    if (result == nullptr) {
        if (errMsg.empty()) {
            NapiThrow(env, ERROR_CODE_INVALID_INPUT_PARAMETER);
        } else {
            NapiThrowParamError(env, errMsg);
        }
        return nullptr;
    }
    return result;
}

static napi_value SendableResourceManagerInit(napi_env env, napi_value exports)
{
    napi_property_descriptor functionProp[] = {
        DECLARE_NAPI_FUNCTION("resourceToSendableResource", ResourceToSendableResource),
        DECLARE_NAPI_FUNCTION("sendableResourceToResource", SendableResourceToResource),
    };

    napi_status status = napi_define_properties(env, exports, sizeof(functionProp) / sizeof(functionProp[0]),
        functionProp);
    if (status != napi_ok) {
        RESMGR_HILOGE(RESMGR_JS_TAG, "Failed to set function at init");
        return nullptr;
    }

    return exports;
}

static napi_module g_sendableResourceManagerModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = SendableResourceManagerInit,
    .nm_modname = "sendableResourceManager",
    .nm_priv = nullptr,
    .reserved = {0}
};

extern "C" __attribute__((constructor)) void ResMgrRegister()
{
    napi_module_register(&g_sendableResourceManagerModule);
}
} // namespace Resource
} // namespace Global
} // namespace OHOS
