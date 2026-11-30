idf_component_register(SRCS "main.c" "demo.c" "pal/lcd.c" "pal/scale.c"
    INCLUDE_DIRS "." "pal" "${ONESTORE_ROOT}/core"
    REQUIRES OneStore driver esp_timer)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)
