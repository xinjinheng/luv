/*
 *  Copyright 2014 The Luvit Authors. All Rights Reserved.
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 */
#ifndef LUV_UTIL_H
#define LUV_UTIL_H

#include "luv.h"

#define LUV_UV_VERSION_GEQ(major, minor, patch) \
  (((major)<<16 | (minor)<<8 | (patch)) <= UV_VERSION_HEX)

#define LUV_UV_VERSION_LEQ(major, minor, patch) \
  (((major)<<16 | (minor)<<8 | (patch)) >= UV_VERSION_HEX)

void luv_stack_dump(lua_State* L, const char* name);

/* 错误处理增强函数 */
const char* luv_err_name(int status);
const char* luv_strerror(int status);

/* 内存分配重试函数 */
void* luv_malloc_with_retry(size_t size, int max_retries);

/* 超时管理函数 */
uint64_t luv_get_default_network_timeout(void);

/* 资源泄漏检测函数 */
#if LUV_DEBUG
void luv_leak_detector_init(void);
void luv_leak_detector_cleanup(void);
#endif

#endif
