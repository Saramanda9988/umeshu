#pragma once

#ifdef METAL_TEST
#define RENDER_TEST METAL_TEST
#define TEST_BACKEND "metal"
#define TEST_BACKEND_ID UMESHU_DXMT_BACKEND_METAL_DIRECT
void record_metal_frame(uint32_t hash, const uint8_t* corner, const uint8_t* center);
#else
#define RENDER_TEST main
#define TEST_BACKEND "mock"
#define TEST_BACKEND_ID UMESHU_DXMT_BACKEND_MOCK
#endif
