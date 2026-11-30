#include "os_pal_sdl.h"
#include "onenb.h"
#include "os_store.h"

#include <SDL.h>
#include <monocypher-ed25519.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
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

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t position;
    size_t chunk_size;
    bool fail;
} os_test_stream_t;

static int os_test_stream_read(void *user, uint8_t *data, size_t capacity, size_t *len)
{
    os_test_stream_t *stream = (os_test_stream_t *)user;
    size_t count = stream->size - stream->position;
    if (stream->fail) return OS_ERR_IO;
    if (count > capacity) count = capacity;
    if (count > stream->chunk_size) count = stream->chunk_size;
    memcpy(data, stream->data + stream->position, count);
    stream->position += count;
    *len = count;
    return OS_OK;
}

static int os_test_fs(const os_pal_t *pal)
{
    uint8_t *data = NULL, chunk[4];
    size_t len, count;
    void *handle = NULL;
    CHECK(pal->fs_mkdir("/store/data") == OS_OK);
    CHECK(pal->fs_write("/store/data/file", (const uint8_t *)"abc", 3) == OS_OK);
    CHECK(pal->fs_append("/store/data/file", (const uint8_t *)"de", 2) == OS_OK);
    CHECK(pal->fs_read("/store/data/file", &data, &len) == OS_OK);
    CHECK(len == 5 && !memcmp(data, "abcde", 5));
    pal->mem_free(data);
    CHECK(pal->fs_open_read("/store/data/file", &handle) == OS_OK);
    CHECK(pal->fs_read_chunk(handle, chunk, sizeof(chunk), &count) == OS_OK);
    CHECK(count == 4 && !memcmp(chunk, "abcd", 4));
    CHECK(pal->fs_read_chunk(handle, chunk, sizeof(chunk), &count) == OS_OK);
    CHECK(count == 1 && chunk[0] == 'e');
    CHECK(pal->fs_close_read(handle) == OS_OK);
    CHECK(pal->fs_write("/store/data/../escape", NULL, 0) != OS_OK);
    CHECK(pal->fs_rename("/store/data/file", "/store/data/renamed") == OS_OK);
    CHECK(pal->fs_delete("/store/data/renamed") == OS_OK);
    CHECK(pal->fs_delete("/store/data") == OS_OK);
    CHECK(pal->fs_delete("/store") == OS_OK);
    return 0;
}

static int os_test_gpio(const os_pal_t *pal)
{
    CHECK(pal->native_gpio_config != NULL && pal->native_gpio_write != NULL &&
          pal->native_gpio_read != NULL);
    CHECK(pal->native_gpio_read(7) == OS_ERR_NOT_INITIALIZED);
    CHECK(pal->native_gpio_config(-1, ONE_GPIO_OUTPUT) == OS_ERR_INVALID_ARG);
    CHECK(pal->native_gpio_config(7, 99) == OS_ERR_INVALID_ARG);
    CHECK(pal->native_gpio_config(7, ONE_GPIO_OUTPUT) == OS_OK);
    CHECK(pal->native_gpio_write(7, 1) == OS_OK && pal->native_gpio_read(7) == 1);
    CHECK(pal->native_gpio_write(7, 2) == OS_ERR_INVALID_ARG);
    CHECK(pal->native_gpio_config(7, ONE_GPIO_INPUT) == OS_OK);
    CHECK(pal->native_gpio_write(7, 0) == OS_ERR_PERMISSION);
    return 0;
}

static int os_test_exec_near(const os_pal_t *pal)
{
    uint8_t source[4] = { 0xc3, 0, 0, 0 };
    void *data = pal->mem_alloc(4096);
    void *code;
    uintptr_t distance;
    CHECK(data != NULL && pal->mem_alloc_exec_near != NULL);
    code = pal->mem_alloc_exec_near(4096, data, 0x3fffffffu);
    CHECK(code != NULL);
    distance = (uintptr_t)code >= (uintptr_t)data
        ? (uintptr_t)code - (uintptr_t)data : (uintptr_t)data - (uintptr_t)code;
    CHECK(distance <= 0x3fffffffu);
    CHECK(pal->mem_write_exec(code, 4096, source, sizeof(source)) == OS_OK);
    pal->mem_free_exec(code);
    CHECK(pal->mem_alloc_exec_near(4096, data, 0) == NULL);
    pal->mem_free(data);
    return 0;
}

static int os_test_crypto(const os_pal_t *pal)
{
    static const uint8_t public_key[32] = {
        0xd7,0x5a,0x98,0x01,0x82,0xb1,0x0a,0xb7,0xd5,0x4b,0xfe,0xd3,0xc9,0x64,0x07,0x3a,
        0x0e,0xe1,0x72,0xf3,0xda,0xa6,0x23,0x25,0xaf,0x02,0x1a,0x68,0xf7,0x07,0x51,0x1a
    };
    uint8_t signature[64] = {
        0xe5,0x56,0x43,0x00,0xc3,0x60,0xac,0x72,0x90,0x86,0xe2,0xcc,0x80,0x6e,0x82,0x8a,
        0x84,0x87,0x7f,0x1e,0xb8,0xe5,0xd9,0x74,0xd8,0x73,0xe0,0x65,0x22,0x49,0x01,0x55,
        0x5f,0xb8,0x82,0x15,0x90,0xa3,0x3b,0xac,0xc6,0x1e,0x39,0x70,0x1c,0xf9,0xb4,0x6b,
        0xd2,0x5b,0xf5,0xf0,0x59,0x5b,0xbe,0x24,0x65,0x51,0x41,0x43,0x8e,0x7a,0x10,0x0b
    };
    uint8_t seed[32] = { 7 }, generated_key[32], secret[64], message[1025];
    os_test_stream_t stream = { (const uint8_t *)"", 0, 0, 1, false };
    size_t i;
    CHECK(pal->ed25519_verify(public_key, (const uint8_t *)"", 0, signature) == 0);
    CHECK(pal->ed25519_verify_stream != NULL);
    CHECK(pal->ed25519_verify_stream(public_key, signature, os_test_stream_read, &stream) ==
          OS_OK);
    signature[0] ^= 1;
    CHECK(pal->ed25519_verify(public_key, (const uint8_t *)"", 0, signature) != 0);
    stream.position = 0;
    CHECK(pal->ed25519_verify_stream(public_key, signature, os_test_stream_read, &stream) ==
          OS_ERR_SIGNATURE);
    crypto_ed25519_key_pair(secret, generated_key, seed);
    for (i = 0; i < sizeof(message); i++) message[i] = (uint8_t)i;
    crypto_ed25519_sign(signature, secret, message, sizeof(message));
    stream.data = message;
    stream.size = sizeof(message);
    for (i = 1; i <= 257; i = i * 2 + 1) {
        stream.position = 0;
        stream.chunk_size = i;
        CHECK(pal->ed25519_verify_stream(generated_key, signature,
                                         os_test_stream_read, &stream) == OS_OK);
    }
    message[500] ^= 1;
    stream.position = 0;
    CHECK(pal->ed25519_verify_stream(generated_key, signature, os_test_stream_read, &stream) ==
          OS_ERR_SIGNATURE);
    stream.fail = true;
    CHECK(pal->ed25519_verify_stream(generated_key, signature, os_test_stream_read, &stream) ==
          OS_ERR_IO);
    return 0;
}

typedef struct {
    const os_pal_t *pal;
    SDL_atomic_t started;
    SDL_atomic_t cancelled;
    SDL_atomic_t allow_exit;
} os_test_task_t;

static void os_test_task(void *user)
{
    os_test_task_t *task = (os_test_task_t *)user;
    SDL_AtomicSet(&task->started, 1);
    while (!task->pal->task_stop_requested()) SDL_Delay(1);
    SDL_AtomicSet(&task->cancelled, 1);
    while (!SDL_AtomicGet(&task->allow_exit)) SDL_Delay(1);
}

static int os_test_tracked_task(const os_pal_t *pal)
{
    os_test_task_t task;
    void *handle = NULL;
    uint32_t start;
    memset(&task, 0, sizeof(task));
    task.pal = pal;
    CHECK(pal->task_create_tracked != NULL && pal->task_request_stop != NULL &&
          pal->task_stop_requested != NULL && pal->task_join != NULL);
    CHECK(!pal->task_stop_requested());
    CHECK(pal->task_create_tracked(os_test_task, "tracked", 0, 1, &task,
                                   &handle) == OS_ERR_INVALID_ARG);
    CHECK(handle == NULL);
    CHECK(pal->task_create_tracked(os_test_task, "tracked", 65536, 1, &task,
                                   &handle) == OS_OK);
    CHECK(handle != NULL);
    start = SDL_GetTicks();
    while (!SDL_AtomicGet(&task.started) && SDL_GetTicks() - start < 2000) SDL_Delay(1);
    CHECK(SDL_AtomicGet(&task.started));
    CHECK(pal->task_join(handle, 0) == OS_ERR_BUSY);
    CHECK(pal->task_request_stop(handle) == OS_OK);
    start = SDL_GetTicks();
    while (!SDL_AtomicGet(&task.cancelled) && SDL_GetTicks() - start < 2000) SDL_Delay(1);
    CHECK(SDL_AtomicGet(&task.cancelled));
    CHECK(pal->task_join(handle, 0) == OS_ERR_BUSY);
    SDL_AtomicSet(&task.allow_exit, 1);
    CHECK(pal->task_join(handle, 2000) == OS_OK);
    return 0;
}

typedef struct {
    const os_pal_t *pal;
    SDL_atomic_t started;
    SDL_atomic_t finish;
    int marker;
    bool isolated;
} os_test_context_t;

static void os_test_context_task(void *user)
{
    os_test_context_t *task = (os_test_context_t *)user;
    bool initial = task->pal->thread_context_get() == NULL;
    int set = task->pal->thread_context_set(&task->marker);
    SDL_AtomicSet(&task->started, 1);
    while (!SDL_AtomicGet(&task->finish)) SDL_Delay(1);
    task->isolated = initial && set == OS_OK &&
                     task->pal->thread_context_get() == &task->marker &&
                     task->pal->thread_context_set(NULL) == OS_OK &&
                     task->pal->thread_context_get() == NULL;
}

static int os_test_thread_context(const os_pal_t *pal)
{
    os_test_context_t task;
    void *handle = NULL;
    int outer, inner;
    uint32_t start;
    memset(&task, 0, sizeof(task));
    task.pal = pal;
    CHECK(pal->thread_context_get != NULL && pal->thread_context_set != NULL);
    CHECK(pal->thread_context_get() == NULL);
    CHECK(pal->thread_context_set(&outer) == OS_OK);
    CHECK(pal->task_create_tracked(os_test_context_task, "context", 65536, 1,
                                   &task, &handle) == OS_OK);
    start = SDL_GetTicks();
    while (!SDL_AtomicGet(&task.started) && SDL_GetTicks() - start < 2000) SDL_Delay(1);
    CHECK(SDL_AtomicGet(&task.started));
    CHECK(pal->thread_context_get() == &outer);
    CHECK(pal->thread_context_set(&inner) == OS_OK);
    CHECK(pal->thread_context_get() == &inner);
    CHECK(pal->thread_context_set(&outer) == OS_OK);
    SDL_AtomicSet(&task.finish, 1);
    CHECK(pal->task_join(handle, 2000) == OS_OK);
    CHECK(task.isolated && pal->thread_context_get() == &outer);
    CHECK(pal->thread_context_set(NULL) == OS_OK);
    CHECK(pal->thread_context_get() == NULL);
    return 0;
}

static int os_test_executable_memory(const os_pal_t *pal)
{
    static const uint8_t code[] = { 0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3 };
    void *memory;
    CHECK(pal->mem_alloc_exec != NULL && pal->mem_free_exec != NULL &&
          pal->mem_write_exec != NULL);
    memory = pal->mem_alloc_exec(8);
    CHECK(memory != NULL);
    CHECK(pal->mem_write_exec(memory, 4, code, sizeof(code)) == OS_ERR_INVALID_ARG);
    CHECK(pal->mem_write_exec((uint8_t *)memory + 1, 4, code, 4) == OS_ERR_INVALID_ARG);
    CHECK(pal->mem_write_exec(memory, 8, code, sizeof(code)) == OS_OK);
    CHECK(!memcmp(memory, code, sizeof(code)));
    CHECK(((const uint8_t *)memory)[6] == 0 && ((const uint8_t *)memory)[7] == 0);
    pal->mem_free_exec(memory);
    return 0;
}

int main(void)
{
    char root[64];
    const os_pal_t *pal;
    SDL_SetMainReady();
    CHECK(SDL_Init(SDL_INIT_TIMER) == 0);
    snprintf(root, sizeof(root), "pal-test-%ld", (long)os_test_pid());
    CHECK(os_pal_sdl_configure(root, true) == OS_OK);
    pal = os_pal_default();
    CHECK(pal != NULL);
    if (os_test_fs(pal) || os_test_gpio(pal) || os_test_exec_near(pal) ||
        os_test_crypto(pal) || os_test_tracked_task(pal) ||
        os_test_thread_context(pal) ||
        os_test_executable_memory(pal)) return 1;
    os_pal_sdl_shutdown();
    SDL_Quit();
    CHECK(os_test_rmdir(root) == 0);
    return 0;
}
