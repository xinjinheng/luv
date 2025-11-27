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
#include "util.h"
#include <stdlib.h>
#include <string.h>

/* 超时管理实现 */
static luv_timeout_t* luv_create_timeout(uv_loop_t* loop, uv_req_t* req, uv_handle_t* handle, uint64_t timeout) {
  if (timeout == 0) {
    return NULL;  /* 不设置超时 */
  }
  
  luv_timeout_t* timeout_obj = (luv_timeout_t*)malloc(sizeof(luv_timeout_t));
  if (timeout_obj == NULL) {
    return NULL;
  }
  
  memset(timeout_obj, 0, sizeof(luv_timeout_t));
  timeout_obj->req = req;
  timeout_obj->handle = handle;
  timeout_obj->timed_out = 0;
  
  /* 初始化定时器 */
  int ret = uv_timer_init(loop, &timeout_obj->timer);
  if (ret != 0) {
    free(timeout_obj);
    return NULL;
  }
  
  /* 设置定时器数据 */
  timeout_obj->timer.data = timeout_obj;
  
  /* 启动定时器 */
  ret = uv_timer_start(&timeout_obj->timer, luv_timeout_cb, timeout, 0);
  if (ret != 0) {
    uv_close((uv_handle_t*)&timeout_obj->timer, NULL);
    free(timeout_obj);
    return NULL;
  }
  
  return timeout_obj;
}

static void luv_timeout_cb(uv_timer_t* timer) {
  luv_timeout_t* timeout_obj = (luv_timeout_t*)timer->data;
  if (timeout_obj == NULL) {
    return;
  }
  
  timeout_obj->timed_out = 1;
  
  /* 取消请求 */
  if (timeout_obj->req != NULL) {
    uv_cancel(timeout_obj->req);
  }
  
  /* 关闭句柄（如果需要） */
  if (timeout_obj->handle != NULL && !uv_is_closing(timeout_obj->handle)) {
    uv_close(timeout_obj->handle, NULL);
  }
  
  /* 清理超时对象 */
  free(timeout_obj);
}

static void luv_cancel_timeout(luv_timeout_t* timeout) {
  if (timeout == NULL) {
    return;
  }
  
  /* 停止定时器 */
  uv_timer_stop(&timeout->timer);
  
  /* 关闭定时器句柄 */
  uv_close((uv_handle_t*)&timeout->timer, NULL);
  
  /* 清理超时对象 */
  free(timeout);
}

static int luv_loop_close(lua_State* L) {
  int ret = uv_loop_close(luv_loop(L));
  if (ret < 0) return luv_error(L, ret);
  luv_set_loop(L, NULL);
  lua_pushinteger(L, ret);
  return 1;
}

// These are the same order as uv_run_mode which also starts at 0
static const char *const luv_runmodes[] = {
  "default", "once", "nowait", NULL
};

static int luv_run(lua_State* L) {
  int mode = luaL_checkoption(L, 1, "default", luv_runmodes);
  luv_ctx_t* ctx = luv_context(L);
  if (ctx->mode != -1) {
    lua_pushnil(L);
    lua_pushstring(L, "loop already running");
    return 2;
  }
  
  /* 初始化资源泄漏检测器 */
  #if LUV_DEBUG
  luv_leak_detector_init();
  #endif
  
  ctx->mode = mode;
  int ret = uv_run(ctx->loop, (uv_run_mode)mode);
  ctx->mode = -1;
  
  /* 检查资源泄漏 */
  #if LUV_DEBUG
  int has_leaks;
  lua_pushcfunction(L, luv_debug_check_leaks);
  int result = lua_pcall(L, 0, 2, 0);
  if (result == 0) {
    has_leaks = lua_toboolean(L, -2);
    if (has_leaks) {
      fprintf(stderr, "Warning: Resource leaks detected!\n");
      /* 打印泄漏信息 */
      lua_pushnil(L);
      while (lua_next(L, -2) != 0) {
        fprintf(stderr, "Leaked handle: %s at %p\n", 
                lua_tostring(L, -2), 
                (void*)lua_touserdata(L, -1));
        lua_pop(L, 1);
      }
    }
  }
  lua_pop(L, 2);
  #endif
  
  if (ret < 0) return luv_error(L, ret);
  lua_pushboolean(L, ret);
  return 1;
}

static int luv_loop_mode(lua_State* L) {
  luv_ctx_t* ctx = luv_context(L);
  if (ctx->mode == -1) {
    lua_pushnil(L);
  } else {
    lua_pushstring(L, luv_runmodes[ctx->mode]);
  }
  return 1;
}

static int luv_loop_alive(lua_State* L) {
  int ret = uv_loop_alive(luv_loop(L));
  if (ret < 0) return luv_error(L, ret);
  lua_pushboolean(L, ret);
  return 1;
}

static int luv_stop(lua_State* L) {
  uv_stop(luv_loop(L));
  return 0;
}

static int luv_backend_fd(lua_State* L) {
  int ret = uv_backend_fd(luv_loop(L));
  // -1 is returned when there is no backend fd (like on Windows)
  if (ret == -1)
    lua_pushnil(L);
  else
    lua_pushinteger(L, ret);
  return 1;
}

static int luv_backend_timeout(lua_State* L) {
  int ret = uv_backend_timeout(luv_loop(L));
  lua_pushinteger(L, ret);
  return 1;
}

static int luv_now(lua_State* L) {
  uint64_t now = uv_now(luv_loop(L));
  lua_pushinteger(L, now);
  return 1;
}

static int luv_update_time(lua_State* L) {
  uv_update_time(luv_loop(L));
  return 0;
}

static void luv_walk_cb(uv_handle_t* handle, void* arg) {
  luv_ctx_t* ctx = (luv_ctx_t*)arg;
  lua_State* L = ctx->L;
  luv_handle_t* data = (luv_handle_t*)handle->data;

  // Skip foreign handles (shared event loop)
  lua_rawgeti(L, LUA_REGISTRYINDEX, ctx->ht_ref);
  lua_rawgetp(L, -1, data);
  if (lua_isnil(L, -1)) {
    lua_pop(L, 2);
    return;
  }

  // Sanity check
  // Most invalid values are large and refs are small, 0x1000000 is arbitrary.
  assert(data && data->ref < 0x1000000);

  lua_pushvalue(L, 1);           // Copy the function
  luv_find_handle(L, data);      // Get the userdata
  data->ctx->cb_pcall(L, 1, 0, 0);  // Call the function
}

static int luv_walk(lua_State* L) {
  luv_ctx_t* ctx = luv_context(L);
  luaL_checktype(L, 1, LUA_TFUNCTION);
  uv_walk(luv_loop(L), luv_walk_cb, ctx);
  return 0;
}

#if LUV_UV_VERSION_GEQ(1, 0, 2)
static const char *const luv_loop_configure_options[] = {
  "block_signal",
#if LUV_UV_VERSION_GEQ(1, 39, 0)
  "metrics_idle_time",
#endif
  "network_timeout",  /* 新增：全局网络超时配置 */
  NULL
};

static int luv_loop_configure(lua_State* L) {
  uv_loop_t* loop = luv_loop(L);
  uv_loop_option option = 0;
  int ret = 0;
  switch (luaL_checkoption(L, 1, NULL, luv_loop_configure_options)) {
  case 0: option = UV_LOOP_BLOCK_SIGNAL; break;
#if LUV_UV_VERSION_GEQ(1, 39, 0)
  case 1: option = UV_METRICS_IDLE_TIME; break;
#endif
  case 2: /* network_timeout */
    {
      uint64_t timeout = luaL_checkinteger(L, 2);
      if (timeout < 0) {
        luaL_argerror(L, 2, "network_timeout must be non-negative");
        return 0;
      }
      
      /* 存储全局网络超时设置 */
      char timeout_str[20];
      snprintf(timeout_str, sizeof(timeout_str), "%llu", (unsigned long long)timeout);
      setenv("LUV_NETWORK_TIMEOUT", timeout_str, 1);
      
      ret = 0;
    }
    break;
  default: break; /* unreachable */
  }
  
  if (option != 0) {
    if (option == UV_LOOP_BLOCK_SIGNAL) {
      // lua_isstring checks for string or number
      int signal;
      luaL_argcheck(L, lua_isstring(L, 2), 2, "block_signal option: expected signal as string or number");
      signal = luv_parse_signal(L, 2);
      ret = uv_loop_configure(loop, UV_LOOP_BLOCK_SIGNAL, signal);
    } else {
      ret = uv_loop_configure(loop, option);
    }
  }
  
  return luv_result(L, ret);
}
#endif
