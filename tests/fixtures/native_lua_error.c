#include "onenb.h"

static const one_api_t *os_test_api;

int ONENB_CALL esnb_main(one_api_t *api, const char *args)
{
    if (api == 0 || args != 0) return 1;
    os_test_api = api;
    return 0;
}

int ONENB_CALL esnb_lua(struct lua_State *lua)
{
    int valid_integer, valid_number;
    int32_t integer;
    float number;
    const char *text;
    size_t len;
    os_test_api->log(0, "ELF %ld %lld %d %u %04x %.2f %.*s %%",
                     5000000000L, -5000000001LL, -7, 42U, 255U, 3.25, 3, "abcdef");
    integer = os_test_api->lua_tointegerx(lua, 1, &valid_integer);
    number = os_test_api->lua_tonumberx(lua, 2, &valid_number);
    text = os_test_api->lua_tolstring(lua, 3, &len);
    if (os_test_api->lua_gettop(lua) != 4 || !valid_integer || !valid_number ||
        text == 0 || !os_test_api->lua_toboolean(lua, 4) ||
        !os_test_api->lua_checkstack(lua, 8)) {
        os_test_api->lua_settop(lua, 0);
        os_test_api->lua_pushlstring(lua, "ELF callback failure", 20);
        return os_test_api->lua_error(lua);
    }
    if (os_test_api->lua_type(lua, 3) != ONE_LUA_TSTRING) return 0;
    os_test_api->lua_createtable(lua, 0, 1);
    os_test_api->lua_pushinteger(lua, integer);
    os_test_api->lua_setfield(lua, -2, "value");
    if (os_test_api->lua_getfield(lua, -1, "value") != ONE_LUA_TNUMBER) return 0;
    os_test_api->lua_settop(lua, -2);
    os_test_api->lua_pushinteger(lua, integer * 2);
    os_test_api->lua_pushnumber(lua, number * 2.0f);
    os_test_api->lua_pushlstring(lua, text, len);
    os_test_api->lua_pushboolean(lua, 1);
    os_test_api->lua_pushnil(lua);
    return 6;
}
