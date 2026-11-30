#include "os_lua_rt.h"
#include "os_lua_internal.h"
#include "one_api.h"
#include "onenb_image.h"
#include "os_pal_sdl.h"
#include "input.h"

#include <SDL.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#define os_test_rmdir _rmdir
#define os_test_pid _getpid
#else
#include <unistd.h>
#define os_test_rmdir rmdir
#define os_test_pid getpid
#endif

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static const char manifest[] =
    "{\"id\":\"demo\",\"name\":\"Demo\",\"version\":\"1.0.0\",\"build\":1,"
    "\"category\":\"tools\",\"type\":\"app\",\"summary\":\"Demo\","
    "\"description\":\"A demo\",\"size\":4,\"publisher\":{\"id\":\"pub\"},"
    "\"updated\":1,\"created\":1,\"min_sdk\":\"1.0.0\","
    "\"arch\":[\"x86_64\"],\"permissions\":[]}";

static const char network_manifest[] =
    "{\"id\":\"demo\",\"name\":\"Demo\",\"version\":\"1.0.0\",\"build\":1,"
    "\"category\":\"tools\",\"type\":\"app\",\"summary\":\"Demo\","
    "\"description\":\"A demo\",\"size\":4,\"publisher\":{\"id\":\"pub\"},"
    "\"updated\":1,\"created\":1,\"min_sdk\":\"1.0.0\","
    "\"arch\":[\"x86_64\"],\"permissions\":[\"net\"]}";

static const os_pal_t *tracked_pal;
static size_t tracked_allocations;
static bool os_test_fail_allocations;
static lua_State *os_test_native_lua;
static const os_pal_t *os_test_native_pal;
static void *os_test_native_context;
static unsigned os_test_native_calls;
static bool os_test_native_matches;
static bool os_test_elf_error_called;
static char os_test_elf_log_text[256];

typedef struct {
    one_api_t *api;
    lua_State *lua;
    SDL_atomic_t result;
} os_test_lua_task_t;

static void ONENB_CALL os_test_lua_from_task(void *arg)
{
    os_test_lua_task_t *task = (os_test_lua_task_t *)arg;
    SDL_AtomicSet(&task->result, task->api->lua_gettop(task->lua));
}

static void os_test_elf_log(int level, const char *tag, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(os_test_elf_log_text, sizeof(os_test_elf_log_text), format, args);
    va_end(args);
    os_test_elf_error_called = level == 0 && !strcmp(tag, "OneNB") &&
        os_test_native_pal->thread_context_get() == os_test_native_context;
}

static int ONENB_CALL os_test_native_callback(lua_State *lua)
{
    os_test_native_calls++;
    os_test_native_matches = lua == os_test_native_lua &&
                             os_test_native_pal->thread_context_get() == os_test_native_context;
    if (lua_toboolean(lua, 1)) return luaL_error(lua, "native callback failure");
    return 0;
}

static void *tracked_alloc(size_t size)
{
    void *result;
    if (os_test_fail_allocations) return NULL;
    result = tracked_pal->mem_alloc(size);
    if (result != NULL) tracked_allocations++;
    return result;
}

static void tracked_free(void *ptr)
{
    if (ptr != NULL) tracked_allocations--;
    tracked_pal->mem_free(ptr);
}

static const char script[] =
    "local helper = require('helper')\n"
    "assert(helper == 'sandbox')\n"
    "assert(require('math').floor(1.8) == 1)\n"
    "assert(io == nil and package == nil and debug == nil and loadfile == nil)\n"
    "assert(not pcall(os.fs.write, '../escape', 'x'))\n"
    "assert(not pcall(os.net.http_get, 'http://localhost', function() end))\n"
    "local voltage, adc_error = os.adc.read()\n"
    "assert(voltage == nil and adc_error == 'permission denied')\n"
    "local app = {}\n"
    "function app:onStart(ctx)\n"
    "  assert(ctx.id == 'demo')\n"
    "  self.label = os.ui.label({text='Hello', x=1, y=2})\n"
    "  local parent = os.ui.container({x=0, y=20, width=100, height=60})\n"
    "  os.ui.button({parent=parent, text='OK'})\n"
    "  os.ui.set_text(self.label, 'Updated')\n"
    "  os.ui.set_pos(self.label, 3, 4)\n"
    "  assert(not pcall(os.ui.set_pos, self.label, 32768, 0))\n"
    "  assert(os.fs.write('nested/value.txt', 'started'))\n"
    "  os.timer.start(10, function() assert(os.fs.write('timer.txt', helper)) end)\n"
    "  local t = os.timer.start(1, function() error('cancel failed') end)\n"
    "  os.timer.cancel(t)\n"
    "end\n"
    "function app:onLoop(dt) assert(dt == 5) end\n"
    "function app:onTouch(x,y,event) assert(os.fs.write('touch.txt', event)) end\n"
    "function app:onKey(key) assert(os.fs.write('key.txt', key)) end\n"
    "function app:onStop() assert(os.fs.write('stop.txt', 'stopped')) end\n"
    "return app\n";

static void display_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

static int immediate_task(void (*fn)(void *), const char *name,
                          uint32_t stack, int priority, void *arg)
{
    (void)name; (void)stack; (void)priority;
    fn(arg);
    return OS_OK;
}

static int mock_http(const char *url, http_resp_cb callback, void *user)
{
    static uint8_t large[24000];
    if (strstr(url, "error") != NULL) return OS_ERR_NETWORK;
    if (strstr(url, "empty") != NULL) return OS_OK;
    if (strstr(url, "large") != NULL) {
        memset(large, 'x', sizeof(large));
        return callback(large, sizeof(large), sizeof(large), user);
    }
    return callback((const uint8_t *)"hello", 5, 5, user);
}

static int file_equals(const os_pal_t *pal, const char *path, const char *expected)
{
    uint8_t *data = NULL;
    size_t len = 0;
    int ok = pal->fs_read(path, &data, &len) == OS_OK &&
             len == strlen(expected) && !memcmp(data, expected, len);
    pal->mem_free(data);
    return ok;
}

int main(int argc, char **argv)
{
    char root[64];
    const os_pal_t *pal;
    os_lua_rt_t *rt;
    static lv_color_t pixels[320 * 10];
    static lv_disp_draw_buf_t draw;
    static lv_disp_drv_t driver;
    const char *bad_script = "return {\n invalid\n";
    const char *native_script =
        "local helper = require('helper')\n"
        "return {onLoop = function(self, dt)\n"
        "  if dt == 1 then self.saved = require('probe').check; self.saved()\n"
        "  elseif dt == 2 then\n"
        "    assert(not pcall(self.saved)); assert(not pcall(require, 'probe'))\n"
        "  elseif dt == 3 then\n"
        "    self.current = require('probe').check\n"
        "    assert(self.current ~= self.saved); self.current()\n"
        "  elseif dt == 4 then\n"
        "    assert(not pcall(self.current)); require('probe').check()\n"
        "  elseif dt == 5 then assert(require('helper') == helper)\n"
        "  elseif dt == 6 then assert(not pcall(require('probe').check, true))\n"
        "  elseif dt == 7 then\n"
        "    local m = require('mapped')\n"
        "    local t, i, n, s, b, z = m.check(7, 1.5, 'x\\0y', true)\n"
        "    assert(t.value == 7 and i == 14 and n == 3 and s == 'x\\0y' and b and z == nil)\n"
        "    local ok, err = pcall(m.check, 'bad', 1.5, 'x', true)\n"
        "    assert(not ok and string.find(err, 'ELF callback failure', 1, true))\n"
        "  end\n"
        "end}";
    const one_lua_module_t native_module[] = {
        { "check", os_test_native_callback }, { NULL, NULL }
    };
    const char *metatable_script =
        "return setmetatable({}, {__index = function() error('metatable failed') end})";
    const char *network_script =
        "return {onStart = function(self)\n"
        "  os.net.http_get('http://test/ok', function(body,err)\n"
        "    assert(body == 'hello' and err == nil); assert(os.fs.write('net.txt',body))\n"
        "  end)\n"
        "  os.net.http_get('http://test/empty', function(body,err)\n"
        "    assert(body == '' and err == nil); assert(os.fs.write('empty.txt','ok'))\n"
        "  end)\n"
        "  os.net.http_get('http://test/error', function(body,err)\n"
        "    assert(body == nil and err ~= nil); assert(os.fs.write('error.txt',err))\n"
        "  end)\n"
        "  os.net.http_get('http://test/ok', function(body,err)\n"
        "    assert(body == 'hello' and err == nil); assert(os.fs.write('limit.txt','ok'))\n"
        "  end)\n"
        "  assert(not pcall(os.net.http_get, 'http://test/ok', function() end))\n"
        "end}";
    const char *oom_script =
        "local keep = {}\n"
        "return {onStart = function(self)\n"
        "  os.net.http_get('http://test/large', function(body,err) error('unexpected') end)\n"
        "  while true do\n"
        "    local ok = pcall(function() keep[#keep+1] = string.rep('x', 1024) .. #keep end)\n"
        "    if not ok then break end\n"
        "  end\n"
        "end, onKey = function(self, key) end}";
    const char *oom_read_script =
        "local keep = {}\n"
        "return {onStart = function(self)\n"
        "  while true do\n"
        "    local ok = pcall(function() keep[#keep+1] = string.rep('x', 1024) .. #keep end)\n"
        "    if not ok then break end\n"
        "  end\n"
        "  if pcall(os.fs.read, 'large.txt') then error('read should fail') end\n"
        "end}";
    os_pal_t mock_pal;
    int native_context, caller_context;
    os_nb_image_t *mapped_image = NULL;
    static char large_key[24001];
    static uint8_t large_manifest[32u * 1024u + 1];
    static const struct { SDL_Keycode code; const char *name; } keys[] = {
        { SDLK_UP, "up" }, { SDLK_w, "up" }, { SDLK_DOWN, "down" }, { SDLK_s, "down" },
        { SDLK_LEFT, "left" }, { SDLK_a, "left" }, { SDLK_RIGHT, "right" },
        { SDLK_d, "right" }, { SDLK_ESCAPE, "back" }, { SDLK_SPACE, "ok" }
    };
    size_t i;
    CHECK(argc == 1 || (argc == 2 && !strcmp(argv[1], "--native")));
    SDL_SetMainReady();
    CHECK(SDL_Init(SDL_INIT_TIMER) == 0);
    snprintf(root, sizeof(root), "lua-test-%ld", (long)os_test_pid());
    CHECK(os_pal_sdl_configure(root, true) == OS_OK);
    pal = os_pal_default();
    CHECK(pal->fs_mkdir("/store/apps/demo/data") == OS_OK);
    memcpy(large_manifest, manifest, strlen(manifest));
    memset(large_manifest + strlen(manifest), ' ', sizeof(large_manifest) - strlen(manifest));
    CHECK(pal->fs_write("/store/apps/demo/manifest.json", large_manifest,
                        sizeof(large_manifest) - 1) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)script, strlen(script)) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/helper.lua",
                        (const uint8_t *)"return 'package'", 16) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/data/helper.lua",
                        (const uint8_t *)"return 'sandbox'", 16) == OS_OK);
    lv_init();
    lv_disp_draw_buf_init(&draw, pixels, NULL, 320 * 10);
    lv_disp_drv_init(&driver);
    driver.hor_res = 320;
    driver.ver_res = 240;
    driver.flush_cb = display_flush;
    driver.draw_buf = &draw;
    CHECK(lv_disp_drv_register(&driver) != NULL);
    rt = os_rt_create(pal, lv_scr_act(), 0);
    CHECK(rt != NULL);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    CHECK(os_rt_running(rt));
    lv_obj_update_layout(rt->root);
    CHECK(lv_obj_get_x(lv_obj_get_child(rt->root, 0)) == 3);
    CHECK(lv_obj_get_y(lv_obj_get_child(rt->root, 0)) == 4);
    CHECK(file_equals(pal, "/store/apps/demo/data/nested/value.txt", "started"));
    os_rt_loop(rt, 5);
    CHECK(!pal->fs_exists("/store/apps/demo/data/timer.txt"));
    os_rt_loop(rt, 5);
    CHECK(file_equals(pal, "/store/apps/demo/data/timer.txt", "sandbox"));
    os_rt_touch(rt, 3, 4, onesim_touch_name(SDL_MOUSEBUTTONDOWN));
    CHECK(file_equals(pal, "/store/apps/demo/data/touch.txt", "down"));
    os_rt_touch(rt, 3, 4, onesim_touch_name(SDL_MOUSEMOTION));
    CHECK(file_equals(pal, "/store/apps/demo/data/touch.txt", "move"));
    os_rt_touch(rt, 3, 4, onesim_touch_name(SDL_MOUSEBUTTONUP));
    CHECK(file_equals(pal, "/store/apps/demo/data/touch.txt", "up"));
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        os_rt_key(rt, onesim_key_name(keys[i].code));
        CHECK(file_equals(pal, "/store/apps/demo/data/key.txt", keys[i].name));
    }
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(!os_rt_running(rt));
    CHECK(file_equals(pal, "/store/apps/demo/data/stop.txt", "stopped"));
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)native_script, strlen(native_script)) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    os_test_native_lua = rt->lua;
    os_test_native_pal = pal;
    os_test_native_context = &native_context;
    if (ONENB_CALL_SUPPORTED) {
        CHECK(pal->thread_context_set(&native_context) == OS_OK);
        CHECK(os_rt_register_module(rt, "probe", native_module) == OS_OK);
        CHECK(pal->thread_context_set(&caller_context) == OS_OK);
        CHECK(os_rt_register_owned_module(rt, "probe", native_module) == OS_ERR_ALREADY_EXISTS);
        CHECK(os_rt_unregister_owned_module(rt, "probe") == OS_ERR_PERMISSION);
        os_rt_loop(rt, 1);
        CHECK(os_test_native_calls == 1 && os_test_native_matches);
        CHECK(pal->thread_context_get() == &caller_context);
        CHECK(os_rt_error(rt)[0] == '\0');
        CHECK(os_rt_unregister_module(rt, "probe") == OS_OK);
        os_rt_loop(rt, 2);
        CHECK(os_test_native_calls == 1);
        CHECK(os_rt_error(rt)[0] == '\0');
        CHECK(pal->thread_context_set(&native_context) == OS_OK);
        CHECK(os_rt_register_module(rt, "probe", native_module) == OS_OK);
        CHECK(pal->thread_context_set(&caller_context) == OS_OK);
        os_rt_loop(rt, 3);
        CHECK(os_test_native_calls == 2 && os_test_native_matches);
        CHECK(os_rt_error(rt)[0] == '\0');
        CHECK(pal->thread_context_set(&native_context) == OS_OK);
        CHECK(os_rt_register_module(rt, "probe", native_module) == OS_OK);
        CHECK(pal->thread_context_set(&caller_context) == OS_OK);
        os_rt_loop(rt, 4);
        CHECK(os_test_native_calls == 3 && os_test_native_matches);
        CHECK(os_rt_error(rt)[0] == '\0');
        CHECK(os_rt_register_module(rt, "helper", native_module) == OS_OK);
        CHECK(os_rt_unregister_module(rt, "helper") == OS_OK);
        os_rt_loop(rt, 5);
        CHECK(os_rt_error(rt)[0] == '\0');
        os_rt_loop(rt, 6);
        CHECK(os_test_native_calls == 4 && os_test_native_matches);
        CHECK(pal->thread_context_get() == &caller_context);
        CHECK(os_rt_error(rt)[0] == '\0');
        CHECK(pal->thread_context_set(NULL) == OS_OK);
        if (argc == 2) {
            static uint8_t image_bytes[65536];
            const char *permissions[] = { "lua", "task" };
            size_t image_len;
            uintptr_t entry_address = 0, callback_address = 0;
            int (ONENB_CALL *entry)(one_api_t *, const char *);
            one_api_t *api;
            os_pal_t custom_pal = *pal;
            os_nb_context_t *context = NULL, *denied = NULL;
            os_nb_context_options_t context_options = {
                .pal = &custom_pal, .permissions = permissions, .permission_count = 2,
                .lua = rt->lua, .task_stack_limit = 65536
            };
            os_test_lua_task_t task;
            void *previous;
            uint32_t started;
            one_lua_module_t mapped_module[] = { { "check", NULL }, { NULL, NULL } };
            os_nb_image_options_t options = {
                .pal = pal, .allow_unsigned = true, .pool_remaining = 65536
            };
#ifdef _WIN32
            CHECK(_setmode(_fileno(stdin), _O_BINARY) >= 0);
#endif
            image_len = fread(image_bytes, 1, sizeof(image_bytes), stdin);
            CHECK(image_len > 0 && !ferror(stdin) && feof(stdin));
            CHECK(os_nb_image_open(&options, image_bytes, image_len, &mapped_image) == OS_OK);
            CHECK(os_nb_image_symbol(mapped_image, "esnb_main", &entry_address) == OS_OK);
            CHECK(os_nb_image_symbol(mapped_image, "esnb_lua", &callback_address) == OS_OK);
            CHECK(sizeof(entry) == sizeof(entry_address) &&
                  sizeof(mapped_module[0].func) == sizeof(callback_address));
            custom_pal.log = os_test_elf_log;
            CHECK(os_nb_context_create(&context_options, &context) == OS_OK);
            api = os_nb_context_api(context);
            os_lua_populate_native_api(api);
            memcpy(&entry, &entry_address, sizeof(entry));
            memcpy(&mapped_module[0].func, &callback_address, sizeof(callback_address));
            CHECK(os_nb_context_enter(context, &previous) == OS_OK);
            os_test_native_context = pal->thread_context_get();
            CHECK(entry(api, NULL) == 0);
            CHECK(os_rt_register_owned_module(rt, "mapped", mapped_module) == OS_OK);
            CHECK(os_nb_context_restore(context, previous) == OS_OK);
            CHECK(pal->thread_context_set(&caller_context) == OS_OK);
            os_rt_loop(rt, 7);
            CHECK(os_test_elf_error_called);
            CHECK(!strcmp(os_test_elf_log_text,
                          "ELF 5000000000 -5000000001 -7 42 00ff 3.25 abc %"));
            CHECK(pal->thread_context_get() == &caller_context);
            CHECK(os_rt_error(rt)[0] == '\0');
            CHECK(os_rt_unregister_module(rt, "mapped") == OS_OK);
            task.api = api;
            task.lua = rt->lua;
            SDL_AtomicSet(&task.result, 1);
            CHECK(os_nb_context_enter(context, &previous) == OS_OK);
            CHECK(api->task_spawn(os_test_lua_from_task, &task, 65536, 1, "lua-test") == OS_OK);
            CHECK(os_nb_context_restore(context, previous) == OS_OK);
            started = SDL_GetTicks();
            while (SDL_AtomicGet(&task.result) == 1 && SDL_GetTicks() - started < 2000)
                SDL_Delay(1);
            CHECK(SDL_AtomicGet(&task.result) == OS_ERR_PERMISSION);
            CHECK(os_nb_context_destroy(context, 2000) == OS_OK);

            context_options.permissions = NULL;
            context_options.permission_count = 0;
            CHECK(os_nb_context_create(&context_options, &denied) == OS_OK);
            api = os_nb_context_api(denied);
            os_lua_populate_native_api(api);
            CHECK(os_nb_context_enter(denied, &previous) == OS_OK);
            started = (uint32_t)lua_gettop(rt->lua);
            CHECK(api->lua_gettop(rt->lua) == OS_ERR_PERMISSION);
            api->lua_pushinteger(rt->lua, 123);
            CHECK((uint32_t)lua_gettop(rt->lua) == started);
            CHECK(os_nb_context_restore(denied, previous) == OS_OK);
            CHECK(os_nb_context_destroy(denied, 0) == OS_OK);
            CHECK(pal->thread_context_set(NULL) == OS_OK);
        }
    } else {
        CHECK(argc == 1);
        CHECK(os_rt_register_module(rt, "probe", native_module) == OS_ERR_UNSUPPORTED);
    }
    CHECK(os_rt_stop(rt) == OS_OK);
    os_nb_image_close(mapped_image);
    CHECK(pal->fs_write("/store/apps/demo/manifest.json", large_manifest,
                        sizeof(large_manifest)) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_LIMIT);
    CHECK(pal->fs_write("/store/apps/demo/manifest.json",
                        (const uint8_t *)manifest, strlen(manifest)) == OS_OK);
    CHECK(pal->fs_mkdir("/store/apps/demo/libs/x86_64") == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/libs/x86_64/test.onenb", NULL, 0) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_BAD_FORMAT);
    CHECK(!os_rt_running(rt));
    CHECK(pal->fs_delete("/store/apps/demo/libs/x86_64/test.onenb") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/libs/x86_64") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/libs") == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)bad_script, strlen(bad_script)) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_LUA);
    CHECK(strstr(os_rt_error(rt), "app.lua:") != NULL);
    CHECK(!os_rt_running(rt));
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)metatable_script, strlen(metatable_script)) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_LUA);
    CHECK(strstr(os_rt_error(rt), "metatable failed") != NULL);
    CHECK(!os_rt_running(rt));
    CHECK(os_rt_destroy(rt) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/manifest.json",
                        (const uint8_t *)network_manifest, strlen(network_manifest)) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)network_script, strlen(network_script)) == OS_OK);
    mock_pal = *pal;
    mock_pal.task_create = immediate_task;
    mock_pal.http_get = mock_http;
    rt = os_rt_create(&mock_pal, lv_scr_act(), 0);
    CHECK(rt != NULL);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    os_rt_loop(rt, 1);
    CHECK(os_rt_error(rt)[0] == '\0');
    CHECK(file_equals(pal, "/store/apps/demo/data/net.txt", "hello"));
    CHECK(file_equals(pal, "/store/apps/demo/data/empty.txt", "ok"));
    CHECK(file_equals(pal, "/store/apps/demo/data/error.txt", "network error"));
    CHECK(file_equals(pal, "/store/apps/demo/data/limit.txt", "ok"));
    CHECK(os_rt_destroy(rt) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)oom_script, strlen(oom_script)) == OS_OK);
    rt = os_rt_create(&mock_pal, lv_scr_act(), 48u * 1024u);
    CHECK(rt != NULL);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    os_rt_loop(rt, 1);
    CHECK(os_rt_error(rt)[0] != '\0');
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(!os_rt_running(rt));
    CHECK(os_rt_destroy(rt) == OS_OK);
    rt = os_rt_create(&mock_pal, lv_scr_act(), 48u * 1024u);
    CHECK(rt != NULL);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    memset(large_key, 'x', sizeof(large_key) - 1);
    os_rt_key(rt, large_key);
    CHECK(os_rt_error(rt)[0] != '\0');
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(!os_rt_running(rt));
    CHECK(os_rt_destroy(rt) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/data/large.txt",
                        (const uint8_t *)large_key, sizeof(large_key) - 1) == OS_OK);
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)oom_read_script, strlen(oom_read_script)) == OS_OK);
    tracked_pal = pal;
    mock_pal.mem_alloc = tracked_alloc;
    mock_pal.mem_free = tracked_free;
    tracked_allocations = 0;
    rt = os_rt_create(&mock_pal, lv_scr_act(), 48u * 1024u);
    CHECK(rt != NULL);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    CHECK(os_rt_destroy(rt) == OS_OK);
    CHECK(tracked_allocations == 0);
    CHECK(pal->fs_write("/store/apps/demo/app.lua",
                        (const uint8_t *)native_script, strlen(native_script)) == OS_OK);
    rt = os_rt_create(&mock_pal, lv_scr_act(), 48u * 1024u);
    CHECK(rt != NULL);
    CHECK(os_rt_start(rt, "demo") == OS_OK);
    os_test_fail_allocations = true;
    if (ONENB_CALL_SUPPORTED)
        CHECK(os_rt_register_module(rt, "probe", native_module) == OS_ERR_LUA);
    else
        CHECK(os_rt_register_module(rt, "probe", native_module) == OS_ERR_UNSUPPORTED);
    os_test_fail_allocations = false;
    CHECK(os_rt_destroy(rt) == OS_OK);
    CHECK(tracked_allocations == 0);
    CHECK(pal->fs_delete("/store/apps/demo/data/large.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/net.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/empty.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/error.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/limit.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/nested/value.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/nested") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/helper.lua") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/timer.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/touch.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/key.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data/stop.txt") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/data") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/helper.lua") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/app.lua") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo/manifest.json") == OS_OK);
    CHECK(pal->fs_delete("/store/apps/demo") == OS_OK);
    CHECK(pal->fs_delete("/store/apps") == OS_OK);
    CHECK(pal->fs_delete("/store") == OS_OK);
    os_pal_sdl_shutdown();
    SDL_Quit();
    CHECK(os_test_rmdir(root) == 0);
    return 0;
}
