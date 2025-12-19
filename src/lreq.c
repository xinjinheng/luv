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


static int luv_check_continuation(lua_State* L, int index) {
  if (lua_isnoneornil(L, index)) return LUA_NOREF;
  luv_check_callable(L, index);
  lua_pushvalue(L, index);
  return luaL_ref(L, LUA_REGISTRYINDEX);
}

// Store a lua callback in a luv_req for the continuation.
// The uv_req_t is assumed to be at the top of the stack
static luv_req_t* luv_setup_req_with_mt(lua_State* L, luv_ctx_t* ctx, int cb_ref, const char* mt_name) {
  luv_req_t* data;

  luaL_checktype(L, -1, LUA_TUSERDATA);

  data = (luv_req_t*)malloc(sizeof(*data));
  if (!data) luaL_error(L, "Problem allocating luv request");

  luaL_getmetatable(L, mt_name);
  lua_setmetatable(L, -2);

  lua_pushvalue(L, -1);
  data->req_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  data->callback_ref = cb_ref;
  data->data_ref = LUA_NOREF;
  data->ctx = ctx;
  data->data = NULL;
  data->status = LUV_REQ_INITIALIZED; /* 设置初始状态为已初始化 */
  data->handle = NULL; /* 初始化关联句柄为空 */

  return data;
}

static luv_req_t* luv_setup_req(lua_State* L, luv_ctx_t* ctx, int cb_ref) {
  return luv_setup_req_with_mt(L, ctx, cb_ref, "uv_req");
}


static void luv_fulfill_req(lua_State* L, luv_req_t* data, int nargs) {
  // 检查数据结构是否有效，防止访问已回收对象
  if (!data || data->callback_ref == LUA_NOREF) {
    lua_pop(L, nargs);
    return;
  }
  
  // 检查请求状态，已完成、取消或释放的请求不再处理
  if (data->status == LUV_REQ_COMPLETED || 
      data->status == LUV_REQ_CANCELED || 
      data->status == LUV_REQ_RELEASED) {
    lua_pop(L, nargs);
    return;
  }
  
  // 检查关联句柄状态，如果句柄已关闭或释放，则不再处理请求
  if (data->handle) {
    luv_handle_t* handle_data = ((uv_handle_t*)data->handle)->data;
    if (handle_data && (handle_data->status == LUV_HANDLE_CLOSED || 
                         handle_data->status == LUV_HANDLE_CLOSING)) {
      lua_pop(L, nargs);
      return;
    }
  }
  
  // 设置请求状态为已完成
  data->status = LUV_REQ_COMPLETED;
  
  // 确保回调函数仍然有效
  lua_rawgeti(L, LUA_REGISTRYINDEX, data->callback_ref);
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
  // 我们使用LUVF_CALLBACK_NOEXIT标志来防止内存错误时退出
  data->ctx->cb_pcall(L, nargs, 0, LUVF_CALLBACK_NOEXIT);
}

static void luv_cleanup_req(lua_State* L, luv_req_t* data) {
  if (!data) return; // 防止空指针访问
  
  // 检查请求状态，已释放的请求不再重复清理
  if (data->status == LUV_REQ_RELEASED) {
    return;
  }
  
  // 设置请求状态为已释放
  data->status = LUV_REQ_RELEASED;
  
  // 从句柄中移除关联的请求
  if (data->handle) {
    luv_handle_t* handle_data = ((uv_handle_t*)data->handle)->data;
    if (handle_data) {
      luv_disassociate_req_from_handle(handle_data, data->handle);
    }
  }
  
  int i;
  
  // 释放所有Lua引用
  if (data->req_ref != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, data->req_ref);
    data->req_ref = LUA_NOREF; // 标记为已释放
  }
  
  if (data->callback_ref != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, data->callback_ref);
    data->callback_ref = LUA_NOREF; // 标记为已释放
  }
  
  if (data->data_ref == LUV_REQ_MULTIREF) {
    for (i = 0; ((int*)(data->data))[i] != LUA_NOREF; i++) {
      luaL_unref(L, LUA_REGISTRYINDEX, ((int*)(data->data))[i]);
    }
  }
  else if (data->data_ref != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, data->data_ref);
    data->data_ref = LUA_NOREF; // 标记为已释放
  }
  
  // 释放额外数据
  if (data->data) {
    free(data->data);
    data->data = NULL;
  }
  
  // 最后释放数据结构本身
  free(data);
}

// 关联请求与句柄
void luv_set_req_handle(luv_req_t* req, void* handle) {
  if (!req) return;
  
  // 如果已经关联了其他句柄，先解除关联
  if (req->handle && req->handle != handle) {
    luv_disassociate_req_from_handle((luv_handle_t*)((uv_handle_t*)req->handle)->data, req);
  }
  
  req->handle = handle;
  
  // 如果句柄不为空，关联到句柄
  if (handle) {
    if (!luv_associate_req_with_handle((luv_handle_t*)((uv_handle_t*)handle)->data, req)) {
      // 关联失败，设置句柄为空
      req->handle = NULL;
    }
  }
}

// 设置请求为运行状态
void luv_set_req_running(luv_req_t* req) {
  if (req) {
    req->status = LUV_REQ_RUNNING;
  }
}

// 设置请求为取消状态
void luv_set_req_canceled(luv_req_t* req) {
  if (req) {
    req->status = LUV_REQ_CANCELED;
  }
}
