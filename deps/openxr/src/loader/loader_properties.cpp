// Copyright (c) 2017-2026 The Khronos Group Inc.
//
// SPDX-License-Identifier: Apache-2.0 OR MIT
//

#include "loader_properties.hpp"
#include <platform_utils.hpp>

#include <string>

namespace LoaderProperty {

std::string Get(const std::string& name) { return PlatformUtilsGetEnv(name.c_str()); }

std::string GetSecure(const std::string& name) { return PlatformUtilsGetSecureEnv(name.c_str()); }

bool IsSet(const std::string& name) { return PlatformUtilsGetEnvSet(name.c_str()); }

}  // namespace LoaderProperty
