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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if LUV_DEBUG
/* 资源泄漏检测器 */
luv_leak_detector_t* luv_global_leak_detector = NULL;

static void luv_leak_detector_init(void) {
  if (luv_global_leak_detector == NULL) {
    luv_global_leak_detector = (luv_leak_detector_t*)malloc(sizeof(luv_leak_detector_t));
    if (luv_global_leak_detector != NULL) {
      memset(luv_global_leak_detector, 0, sizeof(luv_leak_detector_t));
      luv_global_leak_detector->capacity = 100;
      luv_global_leak_detector->entries = (luv_leak_detector_entry_t*)malloc(
        sizeof(luv_leak_detector_entry_t) * luv_global_leak_detector->capacity
      );
    }
  }
}

static void luv_leak_detector_cleanup(void) {
  if (luv_global_leak_detector != NULL) {
    for (size_t i = 0; i < luv_global_leak_detector->count; i++) {
      free(luv_global_leak_detector->entries[i].operation_trace);
    }
    free(luv_global_leak_detector->entries);
    free(luv_global_leak_detector);
    luv_global_leak_detector = NULL;
  }
}

static void luv_leak_detector_add(uv_handle_t* handle) {
  if (luv_global_leak_detector == NULL) {
    luv_leak_detector_init();
  }
  
  if (luv_global_leak_detector != NULL) {
    if (luv_global_leak_detector->count >= luv_global_leak_detector->capacity) {
      luv_global_leak_detector->capacity *= 2;
      luv_global_leak_detector->entries = (luv_leak_detector_entry_t*)realloc(
        luv_global_leak_detector->entries,
        sizeof(luv_leak_detector_entry_t) * luv_global_leak_detector->capacity
      );
    }
    
    luv_leak_detector_entry_t* entry = &luv_global_leak_detector->entries[luv_global_leak_detector->count++];
    entry->handle = handle;
    entry->type = handle->type;
    entry->create_time = uv_now(handle->loop);
    entry->operation_trace = strdup("Created");
    entry->ref_count = 1;
  }
}

static void luv_leak_detector_remove(uv_handle_t* handle) {
  if (luv_global_leak_detector != NULL) {
    for (size_t i = 0; i < luv_global_leak_detector->count; i++) {
      if (luv_global_leak_detector->entries[i].handle == handle) {
        free(luv_global_leak_detector->entries[i].operation_trace);
        luv_global_leak_detector->entries[i] = luv_global_leak_detector->entries[--luv_global_leak_detector->count];
        break;
      }
    }
  }
}

static void luv_leak_detector_increment_ref(uv_handle_t* handle) {
  if (luv_global_leak_detector != NULL) {
    for (size_t i = 0; i < luv_global_leak_detector->count; i++) {
      if (luv_global_leak_detector->entries[i].handle == handle) {
        luv_global_leak_detector->entries[i].ref_count++;
        break;
      }
    }
  }
}

static void luv_leak_detector_decrement_ref(uv_handle_t* handle) {
  if (luv_global_leak_detector != NULL) {
    for (size_t i = 0; i < luv_global_leak_detector->count; i++) {
      if (luv_global_leak_detector->entries[i].handle == handle) {
        luv_global_leak_detector->entries[i].ref_count--;
        break;
      }
    }
  }
}

/* 调试接口实现 */
LUALIB_API int luv_debug_list_handles(lua_State* L) {
  luv_ctx_t* ctx = luv_context(L);
  uv_loop_t* loop = ctx->loop;
  
  lua_newtable(L);
  int table_index = lua_gettop(L);
  
  uv_walk(loop, [](uv_handle_t* handle, void* arg) {
    lua_State* L = (lua_State*)arg;
    luv_handle_t* data = (luv_handle_t*)handle->data;
    
    lua_pushinteger(L, lua_rawlen(L, -1) + 1);
    lua_newtable(L);
    
    // 基本信息
    lua_pushstring(L, "type");
    lua_pushstring(L, uv_handle_type_name(handle->type));
    lua_settable(L, -3);
    
    lua_pushstring(L, "active");
    lua_pushboolean(L, uv_is_active(handle));
    lua_settable(L, -3);
    
    lua_pushstring(L, "closing");
    lua_pushboolean(L, uv_is_closing(handle));
    lua_settable(L, -3);
    
    lua_pushstring(L, "address");
    lua_pushfstring(L, "%p", handle);
    lua_settable(L, -3);
    
    // 引用计数信息
    if (data != NULL) {
      lua_pushstring(L, "ref_count");
      lua_pushinteger(L, data->ref_count);
      lua_settable(L, -3);
    }
    
    // 泄漏检测器信息
    if (luv_global_leak_detector != NULL) {
      for (size_t i = 0; i < luv_global_leak_detector->count; i++) {
        if (luv_global_leak_detector->entries[i].handle == handle) {
          luv_leak_detector_entry_t* entry = &luv_global_leak_detector->entries[i];
          
          lua_pushstring(L, "create_time");
          lua_pushinteger(L, entry->create_time);
          lua_settable(L, -3);
          
          lua_pushstring(L, "operation_trace");
          lua_pushstring(L, entry->operation_trace);
          lua_settable(L, -3);
          
          break;
        }
      }
    }
    
    lua_settable(L, -3);
  }, L);
  
  return 1;
}

LUALIB_API int luv_debug_check_leaks(lua_State* L) {
  if (luv_global_leak_detector == NULL) {
    lua_pushnil(L);
    return 1;
  }
  
  lua_newtable(L);
  int table_index = lua_gettop(L);
  
  size_t leak_count = 0;
  for (size_t i = 0; i < luv_global_leak_detector->count; i++) {
    luv_leak_detector_entry_t* entry = &luv_global_leak_detector->entries[i];
    
    // 检查是否为泄漏的资源
    if (entry->ref_count > 0 && !uv_is_closing(entry->handle)) {
      leak_count++;
      
      lua_pushinteger(L, leak_count);
      lua_newtable(L);
      
      lua_pushstring(L, "type");
      lua_pushstring(L, uv_handle_type_name(entry->type));
      lua_settable(L, -3);
      
      lua_pushstring(L, "address");
      lua_pushfstring(L, "%p", entry->handle);
      lua_settable(L, -3);
      
      lua_pushstring(L, "create_time");
      lua_pushinteger(L, entry->create_time);
      lua_settable(L, -3);
      
      lua_pushstring(L, "ref_count");
      lua_pushinteger(L, entry->ref_count);
      lua_settable(L, -3);
      
      lua_pushstring(L, "operation_trace");
      lua_pushstring(L, entry->operation_trace);
      lua_settable(L, -3);
      
      lua_settable(L, -3);
    }
  }
  
  return 1;
}
#endif

static void* luv_newuserdata(lua_State* L, size_t sz) {
  void* handle = malloc(sz);
  if (handle) {
    *(void**)lua_newuserdata(L, sizeof(void*)) = handle;
  }
  return handle;
}

static void* luv_checkudata(lua_State* L, int ud, const char* tname) {
  return *(void**) luaL_checkudata(L, ud, tname);
}

static uv_handle_t* luv_check_handle(lua_State* L, int index) {
  int isHandle;
  uv_handle_t* handle;
  void *udata;
  // check if input is a userdata
  udata = lua_touserdata(L, index);
  if (!udata) goto fail;
  // "uv_handle" in the registry is a table structured like so:
  // {
  //   [<uv_aync metatable>] = true,
  //   [<uv_check metatable>] = true,
  //   ...
  // }
  // so to check that the value at the index is a "uv_handle",
  // we get its metatable and check that we get `true` back
  // when looking the metatable up in the "uv_handle" table.
  lua_getfield(L, LUA_REGISTRYINDEX, "uv_handle");
  isHandle = lua_getmetatable(L, index < 0 ? index - 1 : index);
  if (!isHandle) goto fail;
  lua_rawget(L, -2);
  isHandle = lua_toboolean(L, -1);
  lua_pop(L, 2);
  if (!isHandle) goto fail;
  // cast the userdata to uv_handle_t
  handle = *(uv_handle_t**)udata;
  if (!handle) goto fail;
  if (!handle->data) goto fail;
  
  // 空指针和魔数校验
  #if LUV_ENABLE_STRICT_CHECKS
  if (luv_validate_handle(L, handle) != 0) {
    return NULL;
  }
  #endif
  
  return handle;

  fail: luaL_argerror(L, index, "Expected uv_handle userdata");
  return NULL;
}

// Show the libuv type instead of generic "userdata"
static int luv_handle_tostring(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  switch (handle->type) {
#define XX(uc, lc) case UV_##uc: lua_pushfstring(L, "uv_"#lc"_t: %p", handle); break;
  UV_HANDLE_TYPE_MAP(XX)
#undef XX
    default: lua_pushfstring(L, "uv_handle_t: %p", handle); break;
  }
  return 1;
}

static int luv_is_active(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  int ret = uv_is_active(handle);
  if (ret < 0) return luv_error(L, ret);
  lua_pushboolean(L, ret);
  return 1;
}

static int luv_is_closing(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  int ret = uv_is_closing(handle);
  if (ret < 0) return luv_error(L, ret);
  lua_pushboolean(L, ret);
  return 1;
}

static void luv_handle_free(uv_handle_t* handle);

static void luv_close_cb(uv_handle_t* handle) {
  lua_State* L;
  luv_handle_t* data = (luv_handle_t*)handle->data;
  if (!data) return;
  L = data->ctx->L;
  if(data->ref > 0) {
    luv_call_callback(L, data, LUV_CLOSED, 0);
    luv_unref_handle(L, data);
  } else {
    luv_handle_free(handle);
  }
}

static int luv_close(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  if (uv_is_closing(handle)) {
    luaL_error(L, "handle %p is already closing", handle);
  }
  if (!lua_isnoneornil(L, 2)) {
    luv_check_callback(L, (luv_handle_t*)handle->data, LUV_CLOSED, 2);
  }
  uv_close(handle, luv_close_cb);
  return 0;
}

static void luv_handle_free(uv_handle_t* handle) {
  luv_handle_t* data = (luv_handle_t*)handle->data;
  if (data) {
    luv_ctx_t* ctx = data->ctx;
    lua_State* L = ctx->L;
    // release handle in ht_ref
    lua_rawgeti(L, LUA_REGISTRYINDEX, ctx->ht_ref);
    lua_pushnil(L);
    lua_rawsetp(L, -2, data);
    lua_pop(L, 1);

    if (data->extra_gc)
      data->extra_gc(data->extra);
    free(data);
  }
  
  /* 从资源泄漏检测器中移除 */
  #if LUV_DEBUG
  luv_leak_detector_remove(handle);
  #endif
  
  free(handle);
}

static int luv_handle_gc(lua_State* L) {
  uv_handle_t** udata = (uv_handle_t**)lua_touserdata(L, 1);
  uv_handle_t* handle = *udata;
  luv_handle_t* data = (luv_handle_t*)handle->data;

  // Only cleanup if the handle hasn't been cleaned up yet.
  if (data->ref == LUA_NOREF) {
    if (!uv_is_closing(handle)) {
      // If the handle is not closed yet, close it first before freeing memory.
      uv_close(handle, luv_handle_free);
    }
    else {
      // Otherwise, free the memory right away.
      luv_handle_free(handle);
    }
    // Mark as cleaned up by wiping the dangling pointer.
    *udata = NULL;
  } else {
    // os.exit maybe cause gc before close_cb
    // use LUA_REFNIL to tell close_cb to free memory.
    data->ref = LUA_REFNIL;
  }

  return 0;
}

static int luv_ref(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  if (handle == NULL) {
    return 0;
  }
  
  uv_ref(handle);
  
  /* 增加引用计数 */
  luv_handle_t* data = (luv_handle_t*)handle->data;
  if (data != NULL) {
    data->ref_count++;
    
    /* 更新资源泄漏检测器 */
    #if LUV_DEBUG
    luv_leak_detector_increment_ref(handle);
    #endif
  }
  
  return 0;
}

static int luv_unref(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  if (handle == NULL) {
    return 0;
  }
  
  uv_unref(handle);
  
  /* 减少引用计数 */
  luv_handle_t* data = (luv_handle_t*)handle->data;
  if (data != NULL) {
    data->ref_count--;
    
    /* 更新资源泄漏检测器 */
    #if LUV_DEBUG
    luv_leak_detector_decrement_ref(handle);
    #endif
    
    /* 引用计数归零时自动清理 */
    if (data->ref_count <= 0 && !uv_is_closing(handle)) {
      uv_close(handle, luv_handle_free);
    }
  }
  
  return 0;
}

static int luv_has_ref(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  int ret = uv_has_ref(handle);
  if (ret < 0) return luv_error(L, ret);
  lua_pushboolean(L, ret);
  return 1;
}

static int luv_send_buffer_size(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  int value = luaL_optinteger(L, 2, 0);
  int ret;
  if (value == 0) { // get
    ret = uv_send_buffer_size(handle, &value);
    if (ret < 0) return luv_error(L, ret);
    lua_pushinteger(L, value);
    return 1;
  } else { // set
    ret = uv_send_buffer_size(handle, &value);
    return luv_result(L, ret);
  }
}

static int luv_recv_buffer_size(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  int value = luaL_optinteger(L, 2, 0);
  int ret;
  if (value == 0) { // get
    ret = uv_recv_buffer_size(handle, &value);
    if (ret < 0) return luv_error(L, ret);
    lua_pushinteger(L, value);
    return 1;
  } else { // set
    ret = uv_recv_buffer_size(handle, &value);
    return luv_result(L, ret);
  }
}

static int luv_fileno(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  uv_os_fd_t fd;
  int ret = uv_fileno(handle, &fd);
  if (ret < 0) return luv_error(L, ret);
  lua_pushinteger(L, (LUA_INTEGER)(ptrdiff_t)fd);
  return 1;
}

#if LUV_UV_VERSION_GEQ(1, 19, 0)
static int luv_handle_get_type(lua_State* L) {
  uv_handle_t* handle = luv_check_handle(L, 1);
  uv_handle_type type = uv_handle_get_type(handle);
  const char* type_name = uv_handle_type_name(type);
  lua_pushstring(L, type_name);
  lua_pushinteger(L, type);
  return 2;
}
#endif
