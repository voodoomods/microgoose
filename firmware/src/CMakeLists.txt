# The Goose program, compiled to C by `microgoose` (microgoose/core.py). Its main() becomes goose_main().
idf_component_register(SRCS "app.c" "mg_fs_image.c" "mg_config.c" REQUIRES microgoose)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Dmain=goose_main -DGS_STACK_GAP=64 -w
    -Wno-error=incompatible-pointer-types)
