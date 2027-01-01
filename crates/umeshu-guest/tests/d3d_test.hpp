// The two bridges implement the same wire operations with distinct prefixes.
#pragma once

#ifdef TEST_DXMT
#include "umeshu_dxmt_abi.h"
#include "umeshu_dxmt_d3d11_defs.h"
#include "umeshu_dxmt_d3d9_abi.h"
#include "umeshu_dxmt_d3d10_abi.h"
#include "umeshu_dxmt_d3d8_abi.h"
#define OP(name) UMESHU_DXMT_OP_##name
#define TEST_BACKEND "UMESHU_DXMT_NATIVE_BACKEND"
using Ping = umeshu_dxmt_ping_info_params_t;
using Ref = umeshu_dxmt_ref_params_t;
constexpr auto test_version = UMESHU_DXMT_ABI_VERSION;
#else
#include "umeshu_dxvk_abi.h"
#include "umeshu_dxvk_d3d11_defs.h"
#include "umeshu_dxvk_d3d9_abi.h"
#include "umeshu_dxvk_d3d10_abi.h"
#include "umeshu_dxvk_d3d8_abi.h"
#define OP(name) UMESHU_DXVK_OP_##name
#define TEST_BACKEND "UMESHU_DXVK_NATIVE_BACKEND"
using Ping = umeshu_dxvk_ping_info_params_t;
using Ref = umeshu_dxvk_ref_params_t;
constexpr auto test_version = UMESHU_DXVK_ABI_VERSION;
#endif
#include "wine_unix_entry.hpp"
#include "../include/umeshu_guest_bridge.hpp"
