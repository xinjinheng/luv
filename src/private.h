#ifndef LUV_PRIVATE_H
#define LUV_PRIVATE_H

#include <lua.h>
#if (LUA_VERSION_NUM < 503)
#include "compat-5.3.h"
#endif

#include "lhandle.h"
#include "lreq.h"
#include "lthreadpool.h"
#include "luv.h"
#include "util.h"

/* 条件编译开关 */
#ifndef LUV_ENABLE_STRICT_CHECKS
#define LUV_ENABLE_STRICT_CHECKS 1
#endif

#ifndef LUV_DEBUG
#define LUV_DEBUG 0
#endif

/* 新增错误码定义 */
#define UV_EINVAL_HANDLE (UV__ERRNO_MAX + 1)  /* 无效的句柄 */
#define UV_ETIMEDOUT_NET (UV__ERRNO_MAX + 2)  /* 网络操作超时 */
#define UV_ENULLPTR      (UV__ERRNO_MAX + 3)  /* 空指针引用 */
#define UV_ELEAK         (UV__ERRNO_MAX + 4)  /* 资源泄漏 */

/* 魔数定义 */
#define LUV_HANDLE_MAGIC 0x4C555648  /* 'LUVH' */
#define LUV_REQ_MAGIC    0x4C555652  /* 'LUVR' */

/* 超时相关定义 */
#ifndef LUV_DEFAULT_NETWORK_TIMEOUT
#define LUV_DEFAULT_NETWORK_TIMEOUT 30000  /* 默认30秒 */
#endif

/* 资源泄漏检测结构 */
#if LUV_DEBUG
typedef struct {
  uv_handle_t* handle;
  uv_handle_type type;
  uint64_t create_time;
  char* operation_trace;
  int ref_count;
} luv_leak_detector_entry_t;

typedef struct {
  luv_leak_detector_entry_t* entries;
  size_t count;
  size_t capacity;
} luv_leak_detector_t;

/* 全局泄漏检测器 */
extern luv_leak_detector_t* luv_global_leak_detector;
#endif

/* 超时控制结构 */
typedef struct {
  uv_timer_t timer;
  uv_req_t* req;
  uv_handle_t* handle;
  int timed_out;
} luv_timeout_t;

/* 空指针防护和魔数校验函数 */
#if LUV_ENABLE_STRICT_CHECKS
static int luv_validate_handle(lua_State* L, uv_handle_t* handle);
static int luv_validate_req(lua_State* L, uv_req_t* req);
static void luv_set_handle_magic(luv_handle_t* data);
static void luv_set_req_magic(luv_req_t* data);
#endif

/* 超时管理函数 */
static luv_timeout_t* luv_create_timeout(uv_loop_t* loop, uv_req_t* req, uv_handle_t* handle, uint64_t timeout);
static void luv_timeout_cb(uv_timer_t* timer);
static void luv_cancel_timeout(luv_timeout_t* timeout);

/* 线程池资源控制函数 */
void luv_set_thread_pool_max_size(int size);
int luv_get_current_thread_count();

/* 资源泄漏检测函数 */
#if LUV_DEBUG
static void luv_leak_detector_init(void);
static void luv_leak_detector_cleanup(void);
static void luv_leak_detector_add(uv_handle_t* handle);
static void luv_leak_detector_remove(uv_handle_t* handle);
static void luv_leak_detector_increment_ref(uv_handle_t* handle);
static void luv_leak_detector_decrement_ref(uv_handle_t* handle);
static int luv_debug_list_handles(lua_State* L);
static int luv_debug_check_leaks(lua_State* L);
#endif

/* 错误处理增强函数 */
static int luv_error_with_stack(lua_State* L, int status, const char* file, int line);
#define luv_error(L, status) luv_error_with_stack(L, status, __FILE__, __LINE__)

/* 内存分配重试函数 */
static void* luv_malloc_with_retry(size_t size, int max_retries);

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#endif

/* From stream.c */
static uv_stream_t* luv_check_stream(lua_State* L, int index);
static void luv_alloc_cb(uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf);

/* From lhandle.c */
/* Traceback for lua_pcall */
static int luv_traceback (lua_State *L);

/* Setup the handle at the top of the stack */
static luv_handle_t* luv_setup_handle(lua_State* L, luv_ctx_t* ctx);

/* Store a lua callback in a luv_handle for future callbacks.
   Either replace an existing callback by id or append a new one at the end.
*/
static void luv_check_callback(lua_State* L, luv_handle_t* data, luv_callback_id id, int index);

/* Lookup a function and call it with nargs
   If there is no such function, pop the args.
*/
static void luv_call_callback(lua_State* L, luv_handle_t* data, luv_callback_id id, int nargs);

/* Push a userdata on the stack from a handle */
static void luv_find_handle(lua_State* L, luv_handle_t* data);

/* Unref the handle from the lua world, allowing it to GC */
static void luv_unref_handle(lua_State* L, luv_handle_t* data);

/* From lreq.c */
/* Used in the top of a setup function to check the arg
   and ref the callback to an integer.
*/
static int luv_check_continuation(lua_State* L, int index);

/* setup a luv_req_t.  The userdata is assumed to be at the
   top of the stack.
*/
static luv_req_t* luv_setup_req(lua_State* L, luv_ctx_t* ctx, int ref);
static luv_req_t* luv_setup_req_with_mt(lua_State* L, luv_ctx_t* ctx, int ref, const char* mt_name);
static void luv_fulfill_req(lua_State* L, luv_req_t* data, int nargs);
static void luv_cleanup_req(lua_State* L, luv_req_t* data);

/* From handle.c */
static void* luv_checkudata(lua_State* L, int ud, const char* tname);
static void* luv_newuserdata(lua_State* L, size_t sz);


/* From misc.c */
static void luv_prep_buf(lua_State *L, int idx, uv_buf_t *pbuf);
static uv_buf_t* luv_prep_bufs(lua_State* L, int index, size_t *count, int **refs);
static uv_buf_t* luv_check_bufs(lua_State* L, int index, size_t *count, luv_req_t* req_data);
static uv_buf_t* luv_check_bufs_noref(lua_State* L, int index, size_t *count);

/* From tcp.c */
static void parse_sockaddr(lua_State* L, struct sockaddr_storage* address);
static void luv_connect_cb(uv_connect_t* req, int status);

/* From fs.c */
static void luv_push_stats_table(lua_State* L, const uv_stat_t* s);

/* From constants.c */
static int luv_af_string_to_num(const char* string);
static const char* luv_af_num_to_string(const int num);
static int luv_sock_string_to_num(const char* string);
static const char* luv_sock_num_to_string(const int num);
static int luv_sig_string_to_num(const char* string);
static const char* luv_sig_num_to_string(const int num);
static int luv_proto_string_to_num(const char* string);
static const char* luv_proto_num_to_string(int num);

/* From util.c */
// Push a Libuv error code onto the Lua stack
static int luv_error(lua_State* L, int status);

// Common error handling pattern for binding uv functions that only return success/error.
// If the binding returns a value other than success/error, this function should not be used.
static int luv_result(lua_State* L, int status);

// Push the error name onto the stack if status is an error code,
// or push nil onto the stack if it's not an error code
static void luv_status(lua_State* L, int status);

// Return true if the object is a function or a callable table
static int luv_is_callable(lua_State* L, int index);

// Check if the argument is callable and throw an error if it's not
static void luv_check_callable(lua_State* L, int index);

// Throw an argument error formatted with the type name of the value at the argument's index
// Example: luv_arg_type_error(L, 1, "expected number or table, got %s");
static int luv_arg_type_error(lua_State* L, int index, const char* fmt);

static int luv_optboolean(lua_State*L, int idx, int defaultval);

/* From thread.c */
static lua_State* luv_thread_acquire_vm(void);

/* From process.c */
static int luv_parse_signal(lua_State* L, int slot);

/* From work.c */
static int luv_thread_dumped(lua_State* L, int idx);
static const char* luv_getmtname(lua_State *L, int idx);
static int luv_thread_arg_set(lua_State* L, luv_thread_arg_t* args, int idx, int top, int flags);
static int luv_thread_arg_push(lua_State* L, luv_thread_arg_t* args, int flags);
static void luv_thread_arg_clear(lua_State* L, luv_thread_arg_t* args, int flags);
static int luv_thread_arg_error(lua_State* L);

static luv_acquire_vm acquire_vm_cb = NULL;
static luv_release_vm release_vm_cb = NULL;

#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#endif
