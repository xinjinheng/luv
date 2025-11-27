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
#include "private.h"
#include "luv.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void luv_stack_dump(lua_State* L, const char* name) {
  int i, l;
  fprintf(stderr, "\nAPI STACK DUMP %p %d: %s\n", L, lua_status(L), name);
  for (i = 1, l = lua_gettop(L); i <= l; i++) {
    int type = lua_type(L, i);
    switch (type) {
      case LUA_TSTRING:
        fprintf(stderr, "  %d %s \"%s\"\n", i, lua_typename(L, type), lua_tostring(L, i));
        break;
      case LUA_TNUMBER:
        fprintf(stderr, "  %d %s %ld\n", i, lua_typename(L, type), (long int) lua_tointeger(L, i));
        break;
      case LUA_TUSERDATA:
        fprintf(stderr, "  %d %s %p\n", i, lua_typename(L, type), lua_touserdata(L, i));
        break;
      default:
        fprintf(stderr, "  %d %s\n", i, lua_typename(L, type));
        break;
    }
  }
  assert(l == lua_gettop(L));
}

/* 错误处理增强函数 */
LUALIB_API const char* luv_err_name(int status) {
  switch (status) {
    case UV_EINVAL_HANDLE:
      return "EINVAL_HANDLE";
    case UV_ETIMEDOUT_NET:
      return "ETIMEDOUT_NET";
    case UV_ENULLPTR:
      return "ENULLPTR";
    case UV_ELEAK:
      return "ELEAK";
    default:
      return uv_err_name(status);
  }
}

LUALIB_API const char* luv_strerror(int status) {
  switch (status) {
    case UV_EINVAL_HANDLE:
      return "Invalid handle";
    case UV_ETIMEDOUT_NET:
      return "Network operation timed out";
    case UV_ENULLPTR:
      return "Null pointer reference";
    case UV_ELEAK:
      return "Resource leak detected";
    default:
      return uv_strerror(status);
  }
}

static int luv_error_with_stack(lua_State* L, int status, const char* file, int line) {
  assert(status < 0);
  lua_pushnil(L);
  lua_pushfstring(L, "%s: %s (at %s:%d)", luv_err_name(status), luv_strerror(status), file, line);
  lua_pushstring(L, luv_err_name(status));
  
  /* 添加调用栈信息 */
  lua_pushstring(L, "stack");
  lua_getglobal(L, "debug");
  lua_getfield(L, -1, "traceback");
  lua_remove(L, -2);
  lua_pushstring(L, "");  /* 错误消息 */
  lua_pushinteger(L, 2);  /* 跳过当前函数和traceback */
  lua_call(L, 2, 1);
  lua_settable(L, -3);
  
  return 3;
}

/* 内存分配重试函数 */
LUALIB_API void* luv_malloc_with_retry(size_t size, int max_retries) {
  void* ptr = NULL;
  int retries = 0;
  
  while (retries < max_retries) {
    ptr = malloc(size);
    if (ptr != NULL) {
      break;
    }
    
    /* 等待一段时间后重试 */
    usleep(1000);  /* 1毫秒 */
    retries++;
  }
  
  return ptr;
}

/* 超时管理函数 */
LUALIB_API uint64_t luv_get_default_network_timeout(void) {
  const char* env_timeout = getenv("LUV_NETWORK_TIMEOUT");
  if (env_timeout != NULL) {
    char* endptr;
    uint64_t timeout = strtoull(env_timeout, &endptr, 10);
    if (*endptr == '\0' && timeout > 0) {
      return timeout;
    }
  }
  
  return LUV_DEFAULT_NETWORK_TIMEOUT;
}

static int luv_result(lua_State* L, int status) {
  if (status < 0) return luv_error(L, status);
  lua_pushinteger(L, status);
  return 1;
}

static void luv_status(lua_State* L, int status) {
  if (status < 0) {
    lua_pushstring(L, uv_err_name(status));
  }
  else {
    lua_pushnil(L);
  }
}

static int luv_is_callable(lua_State* L, int index) {
  if (luaL_getmetafield(L, index, "__call") != LUA_TNIL) {
    // getmetatable(x).__call must be a function for x() to work
    int callable = lua_isfunction(L, -1);
    lua_pop(L, 1);
    return callable;
  }
  return lua_isfunction(L, index);
}

static void luv_check_callable(lua_State* L, int index) {
  if (luv_is_callable(L, index))
    return;
  else
    luv_arg_type_error(L, index, "function or callable table expected, got %s");
}

static int luv_arg_type_error(lua_State* L, int index, const char* fmt) {
  const char *msg;
  const char *typearg;  /* name for the type of the actual argument */
  if (luaL_getmetafield(L, index, "__name") == LUA_TSTRING)
    typearg = lua_tostring(L, -1);  /* use the given type name */
  else if (lua_type(L, index) == LUA_TLIGHTUSERDATA)
    typearg = "light userdata";  /* special name for messages */
  else
    typearg = luaL_typename(L, index);  /* standard name */
  msg = lua_pushfstring(L, fmt, typearg);
  return luaL_argerror(L, index, msg);
}

#if LUV_UV_VERSION_GEQ(1, 10, 0)
static int luv_translate_sys_error(lua_State* L) {
  int status = luaL_checkinteger(L, 1);
  status = uv_translate_sys_error(status);
  if (status < 0) {
    luv_error(L, status);
    lua_remove(L, -3);
    return 2;
  }
  return 0;
}
#endif

static int luv_optboolean(lua_State*L, int idx, int val) {
  idx = lua_absindex(L, idx);
  luaL_argcheck(L, lua_isboolean(L, idx) || lua_isnoneornil(L, idx), idx, "Expected boolean or nil");

  if (lua_isboolean(L, idx))
    val = lua_toboolean(L, idx);
  return val;
}
