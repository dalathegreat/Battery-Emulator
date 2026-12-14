Import("env")

# sdkconfig.be_size.defaults enables CONFIG_LIBC_NEWLIB_NANO_FORMAT. The hybrid
# IDF pass links its own test image with IDF's nano specs, but the Arduino link
# afterwards doesn't add them, so libesp_libc's references to _printf_float /
# _scanf_float (newlib-nano) would stay undefined. Add the specs only to the
# Arduino pass; giving them twice makes gcc fail ("rename spec 'link'").
if env.subst("$ARDUINO_LIB_COMPILE_FLAG") != "Build":
    env.Append(LINKFLAGS=["--specs=nano.specs"])
