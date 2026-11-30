static volatile int os_test_bias = 5;

typedef struct {
    void *(*mem_alloc)(__SIZE_TYPE__ size);
    void (*mem_free)(void *ptr);
} os_test_api_t;

int esnb_main(os_test_api_t *api, const char *args)
{
    void *allocation;
    if (api == 0 || args != 0) return 1;
    allocation = api->mem_alloc(37);
    if (allocation == 0) return 2;
    api->mem_free(allocation);
    return 0;
}

int esnb_add(int left, int right)
{
    return left * 10 + right + os_test_bias;
}
