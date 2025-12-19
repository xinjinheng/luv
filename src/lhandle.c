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
#include "lhandle.h"

static luv_handle_t* luv_setup_handle(lua_State* L, luv_ctx_t* ctx) {
  luv_handle_t* data;
  const uv_handle_t* handle;
  void *udata;

  if (!(udata = lua_touserdata(L, -1))) {
    luaL_error(L, "NULL userdata");
    return NULL;
  }
  handle = *(uv_handle_t**)udata;
  luaL_checktype(L, -1, LUA_TUSERDATA);

  data = (luv_handle_t*)malloc(sizeof(*data));
  if (!data) luaL_error(L, "Can't allocate luv handle");

  #define XX(uc, lc) case UV_##uc: \
    luaL_getmetatable(L, "uv_"#lc); \
    break;
  switch (handle->type) {
    UV_HANDLE_TYPE_MAP(XX)
    default:
      free(data);
      luaL_error(L, "Unknown handle type");
      return NULL;
  }
  #undef XX

  lua_setmetatable(L, -2);

  lua_pushvalue(L, -1);

  data->ref = luaL_ref(L, LUA_REGISTRYINDEX);
  data->callbacks[0] = LUA_NOREF;
  data->callbacks[1] = LUA_NOREF;
  data->ctx = ctx;
  data->extra = NULL;
  data->extra_gc = NULL;
  data->status = LUV_HANDLE_INITIALIZED; /* 设置初始状态为已初始化 */
  data->requests = NULL; /* 初始化关联请求链表为空 */

  // record data in ht_ref
  lua_rawgeti(L, LUA_REGISTRYINDEX, ctx->ht_ref);
  lua_pushboolean(L, 1);
  lua_rawsetp(L, -2, data);
  lua_pop(L, 1);

  return data;
}

static void luv_check_callback(lua_State* L, luv_handle_t* data, luv_callback_id id, int index) {
  luv_check_callable(L, index);
  luaL_unref(L, LUA_REGISTRYINDEX, data->callbacks[id]);
  lua_pushvalue(L, index);
  data->callbacks[id] = luaL_ref(L, LUA_REGISTRYINDEX);
}

static int luv_traceback (lua_State *L) {
  if (!lua_isstring(L, 1))  /* 'message' not a string? */
    return 1;  /* keep it intact */
  lua_pushglobaltable(L);
  lua_getfield(L, -1, "debug");
  lua_remove(L, -2);
  if (!lua_istable(L, -1)) {
    lua_pop(L, 1);
    return 1;
  }
  lua_getfield(L, -1, "traceback");
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 2);
    return 1;
  }
  lua_pushvalue(L, 1);  /* pass error message */
  lua_pushinteger(L, 2);  /* skip this function and traceback */
  lua_call(L, 2, 1);  /* call debug.traceback */
  return 1;
}

static void luv_call_callback(lua_State* L, luv_handle_t* data, luv_callback_id id, int nargs) {
  // 检查数据结构是否有效，防止访问已回收对象
  if (!data) {
    lua_pop(L, nargs);
    return;
  }
  
  // 检查句柄状态，已关闭或释放的句柄不再处理回调
  if (data->status == LUV_HANDLE_CLOSED || data->status == LUV_HANDLE_CLOSING) {
    lua_pop(L, nargs);
    return;
  }
  
  luv_ctx_t* ctx = data->ctx;
  int ref = data->callbacks[id];
  
  if (ref == LUA_NOREF) {
    lua_pop(L, nargs);
    return;
  }
  
  // 获取回调函数
  lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
  
  // 验证回调函数是否仍然有效
  if (!lua_isfunction(L, -1) && !luv_is_callable(L, -1)) {
    // 回调不再有效，清理并返回
    lua_pop(L, nargs + 1); // 弹出无效回调和参数
    return;
  }
  
  // 将回调函数移动到参数前面
  if (nargs) {
    lua_insert(L, -1 - nargs);
  }
  
  // 使用受保护的调用执行回调，并确保错误不会中断整个事件循环
  ctx->cb_pcall(L, nargs, 0, LUVF_CALLBACK_NOEXIT);
}

static void luv_unref_handle(lua_State* L, luv_handle_t* data) {
  if (!data) return;
  
  // 设置句柄状态为关闭中
  data->status = LUV_HANDLE_CLOSING;
  
  // 清理所有关联的请求
  luv_req_node_t* current = data->requests;
  luv_req_node_t* next;
  while (current) {
    next = current->next;
    // 标记关联的请求为取消状态
    ((luv_req_t*)current->req)->status = LUV_REQ_CANCELED;
    free(current);
    current = next;
  }
  data->requests = NULL;
  
  // 设置句柄状态为已关闭
  data->status = LUV_HANDLE_CLOSED;
  
  // 清理引用
  luaL_unref(L, LUA_REGISTRYINDEX, data->ref);
  data->ref = LUA_NOREF;
  luaL_unref(L, LUA_REGISTRYINDEX, data->callbacks[0]);
  luaL_unref(L, LUA_REGISTRYINDEX, data->callbacks[1]);
}

/* 将请求关联到句柄 */
static int luv_associate_req_with_handle(luv_handle_t* handle_data, void* req) {
  if (!handle_data || !req) return 0;
  
  luv_req_node_t* node = (luv_req_node_t*)malloc(sizeof(luv_req_node_t));
  if (!node) return 0; /* 内存分配失败，返回0表示失败 */
  
  node->req = req;
  node->next = handle_data->requests;
  handle_data->requests = node;
  
  return 1; /* 关联成功，返回1 */
}

/* 从句柄中移除关联的请求 */
static void luv_disassociate_req_from_handle(luv_handle_t* handle_data, void* req) {
  if (!handle_data || !req) return;
  
  luv_req_node_t** current = &handle_data->requests;
  while (*current) {
    if ((*current)->req == req) {
      luv_req_node_t* temp = *current;
      *current = temp->next;
      free(temp);
      break;
    }
    current = &(*current)->next;
  }
}

static void luv_find_handle(lua_State* L, luv_handle_t* data) {
  lua_rawgeti(L, LUA_REGISTRYINDEX, data->ref);
}
