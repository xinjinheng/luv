/*
 *  Copyright 2024 The Luvit Authors. All Rights Reserved.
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

// 分布式事务状态枚举
typedef enum {
  LUV_TX_STATE_INIT = 0,
  LUV_TX_STATE_PREPARE = 1,
  LUV_TX_STATE_COMMIT = 2,
  LUV_TX_STATE_ROLLBACK = 3,
  LUV_TX_STATE_COMPENSATE = 4,
  LUV_TX_STATE_FINISH = 5
} luv_tx_state_t;

// 分布式事务上下文
typedef struct {
  char* tx_id;                    // 事务ID
  luv_tx_state_t state;           // 事务状态
  uv_loop_t* loop;                // 事件循环
  lua_State* L;                   // Lua状态机
  luv_ctx_t* ctx;                 // luv上下文
  uv_timer_t* timeout_timer;      // 超时定时器
  int timeout;                    // 超时时间(ms)
  int retry_count;                // 重试次数
  int max_retries;                // 最大重试次数
  char* coordinator_addr;         // 协调器地址
  int coordinator_port;           // 协调器端口
  uv_tcp_t* coordinator_conn;     // 协调器连接
  lua_ref_t tx_callback;          // 事务完成回调
  lua_ref_t prepare_callback;     // 准备阶段回调
  lua_ref_t commit_callback;      // 提交阶段回调
  lua_ref_t rollback_callback;    // 回滚阶段回调
  lua_ref_t compensate_callback;  // 补偿阶段回调
  uv_mutex_t mutex;               // 互斥锁
  uv_cond_t cond;                 // 条件变量
  int ref_count;                  // 引用计数
  void* user_data;                // 用户数据
} luv_tx_ctx_t;

// 事务日志条目
typedef struct {
  char* tx_id;                    // 事务ID
  luv_tx_state_t state;           // 事务状态
  char* resource_id;              // 资源ID
  char* operation;                // 操作类型
  char* data;                     // 操作数据
  char* compensate_data;          // 补偿数据
  uint64_t timestamp;             // 时间戳
  int ref_count;                  // 引用计数
  uv_mutex_t mutex;               // 互斥锁
} luv_tx_log_entry_t;

// 创建事务日志条目
static luv_tx_log_entry_t* luv_tx_log_entry_create(const char* tx_id, luv_tx_state_t state, const char* resource_id, const char* operation, const char* data, const char* compensate_data) {
  luv_tx_log_entry_t* log_entry = (luv_tx_log_entry_t*)malloc(sizeof(luv_tx_log_entry_t));
  if (log_entry == NULL) {
    return NULL;
  }
  memset(log_entry, 0, sizeof(luv_tx_log_entry_t));
  log_entry->tx_id = strdup(tx_id);
  log_entry->state = state;
  log_entry->resource_id = resource_id != NULL ? strdup(resource_id) : NULL;
  log_entry->operation = operation != NULL ? strdup(operation) : NULL;
  log_entry->data = data != NULL ? strdup(data) : NULL;
  log_entry->compensate_data = compensate_data != NULL ? strdup(compensate_data) : NULL;
  log_entry->timestamp = uv_now(uv_default_loop());
  log_entry->ref_count = 1;
  uv_mutex_init(&log_entry->mutex);
  return log_entry;
}

// 释放事务日志条目
static void luv_tx_log_entry_free(luv_tx_log_entry_t* log_entry) {
  if (log_entry == NULL) {
    return;
  }
  uv_mutex_destroy(&log_entry->mutex);
  if (log_entry->tx_id != NULL) {
    free(log_entry->tx_id);
  }
  if (log_entry->resource_id != NULL) {
    free(log_entry->resource_id);
  }
  if (log_entry->operation != NULL) {
    free(log_entry->operation);
  }
  if (log_entry->data != NULL) {
    free(log_entry->data);
  }
  if (log_entry->compensate_data != NULL) {
    free(log_entry->compensate_data);
  }
  free(log_entry);
}

// 增加事务日志条目引用计数
static void luv_tx_log_entry_ref(luv_tx_log_entry_t* log_entry) {
  if (log_entry == NULL) {
    return;
  }
  uv_mutex_lock(&log_entry->mutex);
  log_entry->ref_count++;
  uv_mutex_unlock(&log_entry->mutex);
}

// 减少事务日志条目引用计数
static void luv_tx_log_entry_unref(luv_tx_log_entry_t* log_entry) {
  if (log_entry == NULL) {
    return;
  }
  uv_mutex_lock(&log_entry->mutex);
  log_entry->ref_count--;
  int ref_count = log_entry->ref_count;
  uv_mutex_unlock(&log_entry->mutex);
  if (ref_count == 0) {
    luv_tx_log_entry_free(log_entry);
  }
}

// 异步写入事务日志
static void luv_tx_log_write_cb(uv_fs_t* req) {
  luv_req_t* data = (luv_req_t*)req->data;
  lua_State* L = data->ctx->L;
  int status = req->result;
  if (status < 0) {
    luv_error(L, status);
  } else {
    lua_pushinteger(L, status);
  }
  luv_fulfill_req(L, data, 1);
  luv_cleanup_req(L, data);
  uv_fs_req_cleanup(req);
  free(req);
}

// 写入事务日志
static int luv_tx_log_write(lua_State* L, luv_tx_manager_t* tx_manager, luv_tx_log_entry_t* log_entry) {
  if (tx_manager == NULL || log_entry == NULL) {
    return luv_error(L, UV_EINVAL);
  }
  // 格式化日志条目
  char* log_str = NULL;
  int ret = asprintf(&log_str, "{\"tx_id\":\"%s\",\"state\":%d,\"resource_id\":\"%s\",\"operation\":\"%s\",\"data\":\"%s\",\"compensate_data\":\"%s\",\"timestamp\":%llu}\n",
    log_entry->tx_id, log_entry->state, log_entry->resource_id, log_entry->operation, log_entry->data, log_entry->compensate_data, (unsigned long long)log_entry->timestamp);
  if (ret < 0) {
    return luv_error(L, UV_ENOMEM);
  }
  // 创建文件系统请求
  uv_fs_t* req = (uv_fs_t*)malloc(sizeof(uv_fs_t));
  if (req == NULL) {
    free(log_str);
    return luv_error(L, UV_ENOMEM);
  }
  // 设置请求数据
  int ref = luv_check_continuation(L, -1);
  luv_req_t* req_data = luv_setup_req(L, tx_manager->ctx, ref);
  req->data = req_data;
  // 异步写入日志文件
  ret = uv_fs_write(tx_manager->loop, req, tx_manager->log_file, log_str, strlen(log_str), -1, luv_tx_log_write_cb);
  free(log_str);
  if (ret < 0) {
    uv_fs_req_cleanup(req);
    free(req);
    return luv_error(L, ret);
  }
  return 1;
}

// 异步刷新事务日志
static void luv_tx_log_flush_cb(uv_fs_t* req) {
  luv_req_t* data = (luv_req_t*)req->data;
  lua_State* L = data->ctx->L;
  int status = req->result;
  if (status < 0) {
    luv_error(L, status);
  } else {
    lua_pushinteger(L, status);
  }
  luv_fulfill_req(L, data, 1);
  luv_cleanup_req(L, data);
  uv_fs_req_cleanup(req);
  free(req);
}

// 刷新事务日志
static int luv_tx_log_flush(lua_State* L, luv_tx_manager_t* tx_manager) {
  if (tx_manager == NULL) {
    return luv_error(L, UV_EINVAL);
  }
  // 创建文件系统请求
  uv_fs_t* req = (uv_fs_t*)malloc(sizeof(uv_fs_t));
  if (req == NULL) {
    return luv_error(L, UV_ENOMEM);
  }
  // 设置请求数据
  int ref = luv_check_continuation(L, -1);
  luv_req_t* req_data = luv_setup_req(L, tx_manager->ctx, ref);
  req->data = req_data;
  // 异步刷新日志文件
  int ret = uv_fs_fsync(tx_manager->loop, req, tx_manager->log_file, luv_tx_log_flush_cb);
  if (ret < 0) {
    uv_fs_req_cleanup(req);
    free(req);
    return luv_error(L, ret);
  }
  return 1;
}

// 事务管理器
typedef struct {
  uv_loop_t* loop;                // 事件循环
  lua_State* L;                   // Lua状态机
  luv_ctx_t* ctx;                 // luv上下文
  uv_tcp_t* server;               // 事务管理器服务器
  int port;                       // 监听端口
  uv_mutex_t mutex;               // 互斥锁
  uv_rwlock_t rwlock;             // 读写锁
  lua_Integer next_tx_id;         // 下一个事务ID
  uv_rwlock_t tx_map_lock;        // 事务映射锁
  khash_t(tx_map)* tx_map;        // 事务映射
  uv_rwlock_t resource_map_lock;  // 资源映射锁
  khash_t(resource_map)* resource_map;  // 资源映射
  uv_rwlock_t log_map_lock;       // 日志映射锁
  khash_t(log_map)* log_map;      // 日志映射
  uv_timer_t* log_flush_timer;    // 日志刷新定时器
  int log_flush_interval;         // 日志刷新间隔(ms)
  char* log_file_path;            // 日志文件路径
  uv_file log_file;               // 日志文件句柄
  int log_file_mode;              // 日志文件模式
  int log_file_flags;             // 日志文件标志
} luv_tx_manager_t;

// 资源管理器
typedef struct {
  uv_loop_t* loop;                // 事件循环
  lua_State* L;                   // Lua状态机
  luv_ctx_t* ctx;                 // luv上下文
  uv_tcp_t* server;               // 资源管理器服务器
  int port;                       // 监听端口
  uv_mutex_t mutex;               // 互斥锁
  uv_rwlock_t rwlock;             // 读写锁
  char* resource_id;              // 资源ID
  char* resource_type;            // 资源类型
  uv_rwlock_t resource_data_lock; // 资源数据锁
  void* resource_data;            // 资源数据
  uv_rwlock_t tx_map_lock;        // 事务映射锁
  khash_t(tx_map)* tx_map;        // 事务映射
  uv_rwlock_t log_map_lock;       // 日志映射锁
  khash_t(log_map)* log_map;      // 日志映射
  uv_timer_t* log_flush_timer;    // 日志刷新定时器
  int log_flush_interval;         // 日志刷新间隔(ms)
  char* log_file_path;            // 日志文件路径
  uv_file log_file;               // 日志文件句柄
  int log_file_mode;              // 日志文件模式
  int log_file_flags;             // 日志文件标志
} luv_tx_resource_manager_t;

// 协调器
typedef struct {
  uv_loop_t* loop;                // 事件循环
  lua_State* L;                   // Lua状态机
  luv_ctx_t* ctx;                 // luv上下文
  uv_tcp_t* server;               // 协调器服务器
  int port;                       // 监听端口
  uv_mutex_t mutex;               // 互斥锁
  uv_rwlock_t rwlock;             // 读写锁
  lua_Integer next_tx_id;         // 下一个事务ID
  uv_rwlock_t tx_map_lock;        // 事务映射锁
  khash_t(tx_map)* tx_map;        // 事务映射
  uv_rwlock_t participant_map_lock;  // 参与者映射锁
  khash_t(participant_map)* participant_map;  // 参与者映射
  uv_rwlock_t log_map_lock;       // 日志映射锁
  khash_t(log_map)* log_map;      // 日志映射
  uv_timer_t* log_flush_timer;    // 日志刷新定时器
  int log_flush_interval;         // 日志刷新间隔(ms)
  char* log_file_path;            // 日志文件路径
  uv_file log_file;               // 日志文件句柄
  int log_file_mode;              // 日志文件模式
  int log_file_flags;             // 日志文件标志
  int quorum_size;                // 法定人数
  int timeout;                    // 超时时间(ms)
  int max_retries;                // 最大重试次数
} luv_tx_coordinator_t;

// 初始化事务上下文
static luv_tx_ctx_t* luv_tx_ctx_init(lua_State* L, luv_ctx_t* ctx, uv_loop_t* loop) {
  luv_tx_ctx_t* tx_ctx = (luv_tx_ctx_t*)malloc(sizeof(luv_tx_ctx_t));
  if (tx_ctx == NULL) {
    return NULL;
  }
  memset(tx_ctx, 0, sizeof(luv_tx_ctx_t));
  tx_ctx->L = L;
  tx_ctx->ctx = ctx;
  tx_ctx->loop = loop;
  tx_ctx->state = LUV_TX_STATE_INIT;
  tx_ctx->timeout = 30000;  // 默认超时时间30秒
  tx_ctx->max_retries = 3;  // 默认最大重试次数3次
  tx_ctx->ref_count = 1;
  uv_mutex_init(&tx_ctx->mutex);
  uv_cond_init(&tx_ctx->cond);
  return tx_ctx;
}

// 释放事务上下文
static void luv_tx_ctx_free(luv_tx_ctx_t* tx_ctx) {
  if (tx_ctx == NULL) {
    return;
  }
  if (tx_ctx->tx_id != NULL) {
    free(tx_ctx->tx_id);
  }
  if (tx_ctx->timeout_timer != NULL) {
    uv_timer_stop(tx_ctx->timeout_timer);
    uv_close((uv_handle_t*)tx_ctx->timeout_timer, NULL);
    free(tx_ctx->timeout_timer);
  }
  if (tx_ctx->coordinator_addr != NULL) {
    free(tx_ctx->coordinator_addr);
  }
  if (tx_ctx->coordinator_conn != NULL) {
    uv_close((uv_handle_t*)tx_ctx->coordinator_conn, NULL);
    free(tx_ctx->coordinator_conn);
  }
  uv_mutex_destroy(&tx_ctx->mutex);
  uv_cond_destroy(&tx_ctx->cond);
  free(tx_ctx);
}

// 初始化事务管理器
static luv_tx_manager_t* luv_tx_manager_init(lua_State* L, luv_ctx_t* ctx, uv_loop_t* loop) {
  luv_tx_manager_t* tx_manager = (luv_tx_manager_t*)malloc(sizeof(luv_tx_manager_t));
  if (tx_manager == NULL) {
    return NULL;
  }
  memset(tx_manager, 0, sizeof(luv_tx_manager_t));
  tx_manager->L = L;
  tx_manager->ctx = ctx;
  tx_manager->loop = loop;
  tx_manager->next_tx_id = 1;
  tx_manager->log_flush_interval = 1000;  // 默认日志刷新间隔1秒
  uv_mutex_init(&tx_manager->mutex);
  uv_rwlock_init(&tx_manager->rwlock);
  uv_rwlock_init(&tx_manager->tx_map_lock);
  uv_rwlock_init(&tx_manager->resource_map_lock);
  uv_rwlock_init(&tx_manager->log_map_lock);
  return tx_manager;
}

// 释放事务管理器
static void luv_tx_manager_free(luv_tx_manager_t* tx_manager) {
  if (tx_manager == NULL) {
    return;
  }
  if (tx_manager->server != NULL) {
    uv_close((uv_handle_t*)tx_manager->server, NULL);
    free(tx_manager->server);
  }
  if (tx_manager->log_file_path != NULL) {
    free(tx_manager->log_file_path);
  }
  if (tx_manager->log_file != UV_INVALID_HANDLE) {
    uv_fs_close(tx_manager->L, NULL, tx_manager->log_file, NULL);
  }
  uv_mutex_destroy(&tx_manager->mutex);
  uv_rwlock_destroy(&tx_manager->rwlock);
  uv_rwlock_destroy(&tx_manager->tx_map_lock);
  uv_rwlock_destroy(&tx_manager->resource_map_lock);
  uv_rwlock_destroy(&tx_manager->log_map_lock);
  free(tx_manager);
}

// 初始化资源管理器
static luv_tx_resource_manager_t* luv_tx_resource_manager_init(lua_State* L, luv_ctx_t* ctx, uv_loop_t* loop) {
  luv_tx_resource_manager_t* resource_manager = (luv_tx_resource_manager_t*)malloc(sizeof(luv_tx_resource_manager_t));
  if (resource_manager == NULL) {
    return NULL;
  }
  memset(resource_manager, 0, sizeof(luv_tx_resource_manager_t));
  resource_manager->L = L;
  resource_manager->ctx = ctx;
  resource_manager->loop = loop;
  resource_manager->log_flush_interval = 1000;  // 默认日志刷新间隔1秒
  uv_mutex_init(&resource_manager->mutex);
  uv_rwlock_init(&resource_manager->rwlock);
  uv_rwlock_init(&resource_manager->resource_data_lock);
  uv_rwlock_init(&resource_manager->tx_map_lock);
  uv_rwlock_init(&resource_manager->log_map_lock);
  return resource_manager;
}

// 释放资源管理器
static void luv_tx_resource_manager_free(luv_tx_resource_manager_t* resource_manager) {
  if (resource_manager == NULL) {
    return;
  }
  if (resource_manager->server != NULL) {
    uv_close((uv_handle_t*)resource_manager->server, NULL);
    free(resource_manager->server);
  }
  if (resource_manager->resource_id != NULL) {
    free(resource_manager->resource_id);
  }
  if (resource_manager->resource_type != NULL) {
    free(resource_manager->resource_type);
  }
  if (resource_manager->log_file_path != NULL) {
    free(resource_manager->log_file_path);
  }
  if (resource_manager->log_file != UV_INVALID_HANDLE) {
    uv_fs_close(resource_manager->L, NULL, resource_manager->log_file, NULL);
  }
  uv_mutex_destroy(&resource_manager->mutex);
  uv_rwlock_destroy(&resource_manager->rwlock);
  uv_rwlock_destroy(&resource_manager->resource_data_lock);
  uv_rwlock_destroy(&resource_manager->tx_map_lock);
  uv_rwlock_destroy(&resource_manager->log_map_lock);
  free(resource_manager);
}

// 初始化协调器
static luv_tx_coordinator_t* luv_tx_coordinator_init(lua_State* L, luv_ctx_t* ctx, uv_loop_t* loop) {
  luv_tx_coordinator_t* coordinator = (luv_tx_coordinator_t*)malloc(sizeof(luv_tx_coordinator_t));
  if (coordinator == NULL) {
    return NULL;
  }
  memset(coordinator, 0, sizeof(luv_tx_coordinator_t));
  coordinator->L = L;
  coordinator->ctx = ctx;
  coordinator->loop = loop;
  coordinator->next_tx_id = 1;
  coordinator->quorum_size = 1;
  coordinator->timeout = 30000;  // 默认超时时间30秒
  coordinator->max_retries = 3;  // 默认最大重试次数3次
  coordinator->log_flush_interval = 1000;  // 默认日志刷新间隔1秒
  uv_mutex_init(&coordinator->mutex);
  uv_rwlock_init(&coordinator->rwlock);
  uv_rwlock_init(&coordinator->tx_map_lock);
  uv_rwlock_init(&coordinator->participant_map_lock);
  uv_rwlock_init(&coordinator->log_map_lock);
  return coordinator;
}

// 释放协调器
static void luv_tx_coordinator_free(luv_tx_coordinator_t* coordinator) {
  if (coordinator == NULL) {
    return;
  }
  if (coordinator->server != NULL) {
    uv_close((uv_handle_t*)coordinator->server, NULL);
    free(coordinator->server);
  }
  if (coordinator->log_file_path != NULL) {
    free(coordinator->log_file_path);
  }
  if (coordinator->log_file != UV_INVALID_HANDLE) {
    uv_fs_close(coordinator->L, NULL, coordinator->log_file, NULL);
  }
  uv_mutex_destroy(&coordinator->mutex);
  uv_rwlock_destroy(&coordinator->rwlock);
  uv_rwlock_destroy(&coordinator->tx_map_lock);
  uv_rwlock_destroy(&coordinator->participant_map_lock);
  uv_rwlock_destroy(&coordinator->log_map_lock);
  free(coordinator);
}

// 创建事务上下文
static int luv_new_transaction(lua_State* L) {
  luv_ctx_t* ctx = luv_context(L);
  uv_loop_t* loop = luv_loop(L);
  luv_tx_ctx_t* tx_ctx = luv_tx_ctx_init(L, ctx, loop);
  if (tx_ctx == NULL) {
    return luv_error(L, UV_ENOMEM);
  }
  // 将事务上下文存储在Lua用户数据中
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_newuserdata(L, sizeof(luv_tx_ctx_t*));
  *userdata = tx_ctx;
  // 设置元表
  luaL_getmetatable(L, "uv_transaction");
  lua_setmetatable(L, -2);
  return 1;
}

// 设置事务超时时间
static int luv_transaction_set_timeout(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  int timeout = luaL_checkinteger(L, 2);
  tx_ctx->timeout = timeout;
  lua_pushinteger(L, timeout);
  return 1;
}

// 设置事务最大重试次数
static int luv_transaction_set_max_retries(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  int max_retries = luaL_checkinteger(L, 2);
  tx_ctx->max_retries = max_retries;
  lua_pushinteger(L, max_retries);
  return 1;
}

// 设置协调器地址
static int luv_transaction_set_coordinator(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  const char* addr = luaL_checkstring(L, 2);
  int port = luaL_checkinteger(L, 3);
  if (tx_ctx->coordinator_addr != NULL) {
    free(tx_ctx->coordinator_addr);
  }
  tx_ctx->coordinator_addr = strdup(addr);
  tx_ctx->coordinator_port = port;
  lua_pushboolean(L, 1);
  return 1;
}

// 设置准备阶段回调
static int luv_transaction_set_prepare_callback(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  luaL_checktype(L, 2, LUA_TFUNCTION);
  // 释放旧的回调
  if (tx_ctx->prepare_callback != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, tx_ctx->prepare_callback);
  }
  // 注册新的回调
  lua_pushvalue(L, 2);
  tx_ctx->prepare_callback = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_pushboolean(L, 1);
  return 1;
}

// 设置提交阶段回调
static int luv_transaction_set_commit_callback(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  luaL_checktype(L, 2, LUA_TFUNCTION);
  // 释放旧的回调
  if (tx_ctx->commit_callback != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, tx_ctx->commit_callback);
  }
  // 注册新的回调
  lua_pushvalue(L, 2);
  tx_ctx->commit_callback = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_pushboolean(L, 1);
  return 1;
}

// 设置回滚阶段回调
static int luv_transaction_set_rollback_callback(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  luaL_checktype(L, 2, LUA_TFUNCTION);
  // 释放旧的回调
  if (tx_ctx->rollback_callback != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, tx_ctx->rollback_callback);
  }
  // 注册新的回调
  lua_pushvalue(L, 2);
  tx_ctx->rollback_callback = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_pushboolean(L, 1);
  return 1;
}

// 设置补偿阶段回调
static int luv_transaction_set_compensate_callback(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  luaL_checktype(L, 2, LUA_TFUNCTION);
  // 释放旧的回调
  if (tx_ctx->compensate_callback != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, tx_ctx->compensate_callback);
  }
  // 注册新的回调
  lua_pushvalue(L, 2);
  tx_ctx->compensate_callback = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_pushboolean(L, 1);
  return 1;
}

// 开始事务
static int luv_transaction_begin(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  // TODO: 实现事务开始逻辑
  lua_pushboolean(L, 1);
  return 1;
}

// 提交事务
static int luv_transaction_commit(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  // TODO: 实现事务提交逻辑
  lua_pushboolean(L, 1);
  return 1;
}

// 回滚事务
static int luv_transaction_rollback(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  // TODO: 实现事务回滚逻辑
  lua_pushboolean(L, 1);
  return 1;
}

// 事务上下文垃圾回收
static int luv_transaction_gc(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  luv_tx_ctx_free(tx_ctx);
  return 0;
}

// 事务上下文字符串表示
static int luv_transaction_tostring(lua_State* L) {
  luv_tx_ctx_t** userdata = (luv_tx_ctx_t**)luv_checkudata(L, 1, "uv_transaction");
  luv_tx_ctx_t* tx_ctx = *userdata;
  lua_pushfstring(L, "uv_transaction_t: %p", tx_ctx);
  return 1;
}

// 事务管理器方法列表
static const luaL_Reg luv_transaction_methods[] = {
  {"set_timeout", luv_transaction_set_timeout},
  {"set_max_retries", luv_transaction_set_max_retries},
  {"set_coordinator", luv_transaction_set_coordinator},
  {"set_prepare_callback", luv_transaction_set_prepare_callback},
  {"set_commit_callback", luv_transaction_set_commit_callback},
  {"set_rollback_callback", luv_transaction_set_rollback_callback},
  {"set_compensate_callback", luv_transaction_set_compensate_callback},
  {"begin", luv_transaction_begin},
  {"commit", luv_transaction_commit},
  {"rollback", luv_transaction_rollback},
  {NULL, NULL}
};

// 初始化分布式事务模块
void luv_distributed_transaction_init(lua_State* L) {
  // 创建事务上下文元表
  luaL_newmetatable(L, "uv_transaction");
  lua_pushcfunction(L, luv_transaction_gc);
  lua_setfield(L, -2, "__gc");
  lua_pushcfunction(L, luv_transaction_tostring);
  lua_setfield(L, -2, "__tostring");
  lua_newtable(L);
  luaL_setfuncs(L, luv_transaction_methods, 0);
  lua_setfield(L, -2, "__index");
  lua_pop(L, 1);
}

// 注册分布式事务模块函数
static const luaL_Reg luv_distributed_transaction_functions[] = {
  {"new_transaction", luv_new_transaction},
  {NULL, NULL}
};

// 模块入口
LUALIB_API int luaopen_luv_distributed_transaction(lua_State* L) {
  luv_distributed_transaction_init(L);
  luaL_newlib(L, luv_distributed_transaction_functions);
  return 1;
}
