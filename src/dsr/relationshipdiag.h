#pragma once

#include "fpsu_buildcfg.h"
#include <cstdint>

#if FPSU_DIAGNOSTICS
void relationship_diagnostics_install(uint8_t* image, void* (*allocate_near)(uint8_t*), bool on_demand,
                                      bool observe_stock_launch = false,
                                      const char* (*install_rejection)(const uint8_t*) = nullptr);
void relationship_offline_launch(bool offline);
void relationship_diagnostics_present();
#endif
