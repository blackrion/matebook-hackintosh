// SPDX-License-Identifier: MIT
#pragma once
namespace xe {
template<class Registry> bool publishVA(Registry &service, bool verified) {
    if (!verified) return true;
    if (!service.setProperty("IOVARendererID",0x01080001u,32)) return false;
    if (service.setProperty("IODVDBundleName","XeVADriver")) return true;
    service.removeProperty("IOVARendererID");
    return false;
}
}
