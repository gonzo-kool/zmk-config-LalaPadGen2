if(CONFIG_LALAPAD_CRASHREC)
  zephyr_library()
  zephyr_library_sources(crashrec.c)
  # RAM の先頭側に記録領域を置く(ブートローダーが使う 0x20008000 付近より手前)
  zephyr_linker_sources(RAM_SECTIONS crashrec.ld)
  # 記録されたアドレスを関数名に直せるよう、シンボル一覧をビルドログに出す
  set_property(GLOBAL APPEND PROPERTY extra_post_build_commands
    COMMAND ${CMAKE_NM} -n --defined-only ${KERNEL_ELF_NAME})
endif()
if(CONFIG_LALAPAD_CRASHREC)
  # 解析用: 停止した関数の逆アセンブルをビルドログに出す
  set_property(GLOBAL APPEND PROPERTY extra_post_build_commands
    COMMAND ${CMAKE_OBJDUMP} -dl --no-show-raw-insn --start-address=0x61814 --stop-address=0x61a40 ${KERNEL_ELF_NAME})
endif()
