set(srcs
    "src/DHT_c.c")

set(includes "include")

idf_component_register(SRCS "${srcs}"
                       INCLUDE_DIRS ${includes}
                       REQUIRES driver lcd_st7789)