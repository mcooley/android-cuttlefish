/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "cuttlefish/host/libs/gpu/vaapi_loader.h"

#include <dlfcn.h>

#include "absl/base/attributes.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

struct VaapiLibrary {
  void* libva_handle = nullptr;
  void* libva_drm_handle = nullptr;
  VaapiFunctions funcs{};
};

template <typename Fn>
Result<void> LoadSym(void* handle, const char* name, Fn* out) {
  void* sym = dlsym(handle, name);
  CF_EXPECT_NE(sym, nullptr, "Missing VAAPI symbol " << name);
  *out = reinterpret_cast<Fn>(sym);
  return {};
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VaapiLibrary> LoadVaapi() {
  VaapiLibrary lib;
  lib.libva_handle = dlopen("libva.so.2", RTLD_LAZY | RTLD_LOCAL);
  if (!lib.libva_handle) {
    lib.libva_handle = dlopen("libva.so", RTLD_LAZY | RTLD_LOCAL);
  }
  CF_EXPECT_NE(lib.libva_handle, nullptr,
               "libva.so.2 not available: " << dlerror());

  lib.libva_drm_handle = dlopen("libva-drm.so.2", RTLD_LAZY | RTLD_LOCAL);
  if (!lib.libva_drm_handle) {
    lib.libva_drm_handle = dlopen("libva-drm.so", RTLD_LAZY | RTLD_LOCAL);
  }
  CF_EXPECT_NE(lib.libva_drm_handle, nullptr,
               "libva-drm.so.2 not available: " << dlerror());

  CF_EXPECT(LoadSym(lib.libva_drm_handle, "vaGetDisplayDRM",
                    &lib.funcs.vaGetDisplayDRM));

  CF_EXPECT(LoadSym(lib.libva_handle, "vaInitialize", &lib.funcs.vaInitialize));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaTerminate", &lib.funcs.vaTerminate));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaErrorStr", &lib.funcs.vaErrorStr));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaQueryVendorString",
                    &lib.funcs.vaQueryVendorString));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaMaxNumEntrypoints",
                    &lib.funcs.vaMaxNumEntrypoints));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaQueryConfigEntrypoints",
                    &lib.funcs.vaQueryConfigEntrypoints));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaGetConfigAttributes",
                    &lib.funcs.vaGetConfigAttributes));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaCreateConfig",
                    &lib.funcs.vaCreateConfig));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaDestroyConfig",
                    &lib.funcs.vaDestroyConfig));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaCreateSurfaces",
                    &lib.funcs.vaCreateSurfaces));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaDestroySurfaces",
                    &lib.funcs.vaDestroySurfaces));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaCreateContext",
                    &lib.funcs.vaCreateContext));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaDestroyContext",
                    &lib.funcs.vaDestroyContext));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaCreateBuffer",
                    &lib.funcs.vaCreateBuffer));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaDestroyBuffer",
                    &lib.funcs.vaDestroyBuffer));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaMapBuffer", &lib.funcs.vaMapBuffer));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaUnmapBuffer",
                    &lib.funcs.vaUnmapBuffer));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaBeginPicture",
                    &lib.funcs.vaBeginPicture));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaRenderPicture",
                    &lib.funcs.vaRenderPicture));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaEndPicture", &lib.funcs.vaEndPicture));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaSyncSurface",
                    &lib.funcs.vaSyncSurface));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaDeriveImage",
                    &lib.funcs.vaDeriveImage));
  CF_EXPECT(LoadSym(lib.libva_handle, "vaDestroyImage",
                    &lib.funcs.vaDestroyImage));

  return lib;
}

}  // namespace

Result<const VaapiFunctions*> TryLoadVaapi() {
  static Result<VaapiLibrary> cached = LoadVaapi();
  if (!cached.has_value()) {
    return CF_ERR(cached.error());
  }
  return &(cached.value().funcs);
}

}  // namespace cuttlefish
