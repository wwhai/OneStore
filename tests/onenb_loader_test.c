#include "onenb_loader.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

typedef struct {
    void (*function)(void *);
    void *argument;
    bool active;
    bool running;
    bool stopped;
    bool done;
} os_test_task_t;

static os_test_task_t os_test_task;
static unsigned os_test_started, os_test_unloaded, os_test_worker, os_test_timer;
static unsigned os_test_registered, os_test_unregistered;
static uint32_t os_test_time;
static const os_pal_t *os_test_real_pal;
static size_t os_test_allocations, os_test_exec_allocations;
static int os_test_fail_after = -1;

static bool os_test_fail_allocation(void)
{
    if (os_test_fail_after == 0) return true;
    if (os_test_fail_after > 0) os_test_fail_after--;
    return false;
}

static void *os_test_alloc(size_t size)
{
    void *result;
    if (os_test_fail_allocation()) return NULL;
    result = os_test_real_pal->mem_alloc(size);
    if (result != NULL) os_test_allocations++;
    return result;
}

static void os_test_free(void *pointer)
{
    if (pointer != NULL) os_test_allocations--;
    os_test_real_pal->mem_free(pointer);
}

static void *os_test_alloc_exec(size_t size)
{
    void *result;
    if (os_test_fail_allocation()) return NULL;
    result = os_test_real_pal->mem_alloc_exec(size);
    if (result != NULL) os_test_exec_allocations++;
    return result;
}

static void *os_test_alloc_exec_near(size_t size, const void *anchor, size_t distance)
{
    void *result;
    if (os_test_fail_allocation()) return NULL;
    result = os_test_real_pal->mem_alloc_exec_near(size, anchor, distance);
    if (result != NULL) os_test_exec_allocations++;
    return result;
}

static void os_test_free_exec(void *pointer)
{
    if (pointer != NULL) os_test_exec_allocations--;
    os_test_real_pal->mem_free_exec(pointer);
}

static int os_test_gpio_read(int pin) { return pin == 4 ? 7 : OS_ERR_INVALID_ARG; }

static int os_test_gpio_write(int pin, int value)
{
    if (pin == 4 && value == 1) os_test_started++;
    else if (pin == 4 && value == 0) os_test_unloaded++;
    else if (pin == 5 && value == 1) os_test_worker++;
    else if (pin == 6 && value == 1) os_test_timer++;
    else return OS_ERR_INVALID_ARG;
    return OS_OK;
}

static int os_test_task_create(void (*function)(void *), const char *name,
                               uint32_t stack, int priority, void *argument, void **out)
{
    if (os_test_task.active || function == NULL || name == NULL ||
        stack != 1024 || priority != 1 || out == NULL) return OS_ERR_INVALID_ARG;
    memset(&os_test_task, 0, sizeof(os_test_task));
    os_test_task.function = function;
    os_test_task.argument = argument;
    os_test_task.active = true;
    *out = &os_test_task;
    return OS_OK;
}

static int os_test_task_stop(void *handle)
{
    if (handle != &os_test_task || !os_test_task.active) return OS_ERR_INVALID_ARG;
    os_test_task.stopped = true;
    return OS_OK;
}

static bool os_test_task_stop_requested(void)
{
    return os_test_task.running && os_test_task.stopped;
}

static int os_test_task_join(void *handle, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (handle != &os_test_task || !os_test_task.active) return OS_ERR_INVALID_ARG;
    if (!os_test_task.done) return OS_ERR_BUSY;
    os_test_task.active = false;
    return OS_OK;
}

static void os_test_run_task(void)
{
    os_test_task.running = true;
    os_test_task.function(os_test_task.argument);
    os_test_task.running = false;
    os_test_task.done = true;
}

static uint32_t os_test_clock(void) { return os_test_time; }

static int os_test_register(void *user, const char *name, const one_lua_module_t *module)
{
    (void)user;
    if (strcmp(name, "probe") || module == NULL || module[0].func == NULL ||
        strcmp(module[0].name, "run") || module[1].name != NULL) return OS_ERR_INVALID_ARG;
    os_test_registered++;
    return OS_OK;
}

static int os_test_unregister(void *user, const char *name)
{
    (void)user;
    if (strcmp(name, "probe")) return OS_ERR_INVALID_ARG;
    os_test_unregistered++;
    return OS_OK;
}

int main(int argc, char **argv)
{
    static uint8_t bytes[65536];
    static uint8_t variant[65536];
    const char *permissions[] = { "mem_8k", "gpio", "timer", "task" };
    os_nb_loader_options_t options;
    os_nb_loader_t *loader = NULL;
    os_nb_library_t *library = NULL, *again = NULL;
    os_pal_t pal;
    uintptr_t address;
    int (ONENB_CALL *value)(void);
    size_t len, variant_len;
    FILE *file;
    int fail;
    CHECK(argc == 2);
#ifdef _WIN32
    CHECK(_setmode(_fileno(stdin), _O_BINARY) >= 0);
#endif
    len = fread(bytes, 1, sizeof(bytes), stdin);
    CHECK(len > 0 && !ferror(stdin) && feof(stdin));
    file = fopen(argv[1], "rb");
    CHECK(file != NULL);
    variant_len = fread(variant, 1, sizeof(variant), file);
    CHECK(variant_len > 0 && !ferror(file) && feof(file));
    CHECK(fclose(file) == 0);
    os_test_real_pal = os_pal_default();
    pal = *os_test_real_pal;
    pal.mem_alloc = os_test_alloc;
    pal.mem_free = os_test_free;
    pal.mem_alloc_exec = os_test_alloc_exec;
    pal.mem_alloc_exec_near = os_test_alloc_exec_near;
    pal.mem_free_exec = os_test_free_exec;
    pal.native_gpio_write = os_test_gpio_write;
    pal.native_gpio_read = os_test_gpio_read;
    pal.time_ms = os_test_clock;
    pal.task_create_tracked = os_test_task_create;
    pal.task_request_stop = os_test_task_stop;
    pal.task_stop_requested = os_test_task_stop_requested;
    pal.task_join = os_test_task_join;
    memset(&options, 0, sizeof(options));
    options.pal = &pal;
    options.pool_bytes = 6144 + 8192;
    options.register_module = os_test_register;
    options.unregister_module = os_test_unregister;

    CHECK(os_nb_loader_create(&options, &loader) == OS_OK);
    CHECK(os_nb_load(loader, bytes, len, permissions, 4, NULL, &library) == OS_ERR_SIGNATURE);
    CHECK(library == NULL && os_test_started == 0);
    CHECK(os_nb_loader_destroy(loader) == OS_OK);

    options.allow_unsigned = true;
    options.pool_bytes--;
    CHECK(os_nb_loader_create(&options, &loader) == OS_OK);
    CHECK(os_nb_load(loader, bytes, len, permissions, 1, NULL, &library) == OS_ERR_PERMISSION);
    CHECK(os_nb_load(loader, bytes, len, permissions, 4, NULL, &library) == OS_ERR_NO_MEMORY);
    CHECK(library == NULL && os_test_started == 0);
    CHECK(os_nb_loader_destroy(loader) == OS_OK);

    options.pool_bytes++;
    CHECK(os_nb_loader_create(&options, &loader) == OS_OK);
    CHECK(os_nb_load(loader, bytes, len, permissions, 4, NULL, &library) == OS_OK);
    CHECK(library != NULL && os_test_started == 1 && os_test_registered == 1);
    CHECK(os_nb_symbol(library, "esnb_value", &address) == OS_OK);
    CHECK(sizeof(value) == sizeof(address));
    memcpy(&value, &address, sizeof(value));
    CHECK(value() == 37);
    os_test_time = 5;
    CHECK(os_nb_poll(loader) == OS_OK && os_test_timer == 1);
    CHECK(os_nb_load(loader, bytes, len, permissions, 4, "!", &again) ==
          OS_ERR_ALREADY_EXISTS && again == NULL && os_test_started == 1);
    CHECK(os_nb_load(loader, variant, variant_len, permissions, 4, NULL, &again) ==
          OS_ERR_ALREADY_EXISTS && again == NULL && os_test_started == 1);
    CHECK(os_nb_load(loader, bytes, len, permissions, 4, NULL, &again) == OS_OK);
    CHECK(again == library && os_test_started == 1);
    CHECK(os_nb_retain(library) == OS_OK);
    CHECK(os_nb_release(library, 0) == OS_OK);
    CHECK(os_nb_release(again, 0) == OS_OK && os_test_unloaded == 0);
    CHECK(os_nb_release(library, 0) == OS_ERR_BUSY);
    CHECK(os_test_unloaded == 1 && os_test_task.stopped && os_test_unregistered == 0);
    CHECK(os_nb_retain(library) == OS_ERR_BUSY);
    CHECK(os_nb_loader_destroy(loader) == OS_ERR_BUSY);
    os_test_run_task();
    CHECK(os_test_worker == 1);
    CHECK(os_nb_release(library, 0) == OS_OK);
    CHECK(os_test_unloaded == 1 && os_test_unregistered == 1);
    CHECK(os_nb_loader_destroy(loader) == OS_OK);

    CHECK(os_nb_loader_create(&options, &loader) == OS_OK);
    CHECK(os_nb_load(loader, bytes, len, permissions, 4, "!", &library) == OS_ERR_BUSY);
    CHECK(library != NULL && os_test_started == 2 && os_test_unloaded == 2);
    CHECK(os_test_task.stopped && os_test_unregistered == 1);
    os_test_run_task();
    CHECK(os_nb_release(library, 0) == OS_OK);
    CHECK(os_test_worker == 2 && os_test_unloaded == 2 && os_test_unregistered == 2);
    CHECK(os_nb_loader_destroy(loader) == OS_OK);
    CHECK(os_test_allocations == 0 && os_test_exec_allocations == 0);

    CHECK(os_nb_loader_create(&options, &loader) == OS_OK);
    for (fail = 0; fail < 40; fail++) {
        os_err_t result;
        os_test_fail_after = fail;
        result = os_nb_load(loader, bytes, len, permissions, 4, NULL, &library);
        os_test_fail_after = -1;
        if (result == OS_OK) {
            CHECK(os_nb_release(library, 0) == OS_ERR_BUSY);
            os_test_run_task();
            CHECK(os_nb_release(library, 0) == OS_OK);
            break;
        }
        CHECK((result == OS_ERR_NO_MEMORY || result == OS_ERR_NATIVE) && library == NULL);
        CHECK(!os_test_task.active && os_test_allocations == 1 && os_test_exec_allocations == 0);
    }
    CHECK(fail > 5 && fail < 40);
    CHECK(os_nb_loader_destroy(loader) == OS_OK);
    CHECK(os_test_allocations == 0 && os_test_exec_allocations == 0);
    return 0;
}
